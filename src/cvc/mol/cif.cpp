/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol's CIF reader (cif.h): a tokenizer over the file's lines and the grammar of data blocks,
// items and loops above it, written here from CIF 1.1's syntax
// (https://www.iucr.org/resources/cif/spec/version1.1/cifsyntax).

#include <cvc/mol/cif.h>
#include <istream>
#include <utility>

namespace cvc {
namespace mol {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f'; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = lower(c);
  return out;
}

// Whether `word` begins with `prefix` (lower case), ignoring case.
bool begins(std::string_view word, std::string_view prefix) {
  if (word.size() < prefix.size())
    return false;
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (lower(word[i]) != prefix[i])
      return false;
  return true;
}

// A value as an error message quotes it: its first 40 characters.
std::string quote(const std::string &s) {
  return "'" + (s.size() > 40 ? s.substr(0, 40) + "..." : s) + "'";
}

struct token {
  enum class kind { end, tag, value, data, loop, save, skip };
  kind type = kind::end;
  cif_value value; // a value's text, a tag (lower case) or a data block's name
};

// The file's tokens, one at a time, a line read only when the last is used up.
class tokenizer {
public:
  tokenizer(std::istream &in, const std::string &name) : _in(in), _name(name) {}

  std::size_t line() const { return _n; }
  std::string where(std::size_t line) const { return _name + ":" + std::to_string(line); }

  // The next token into `t` (its value's text reused), or kind::end after the last.
  void next(token &t) {
    t.value.quoted = false;
    for (;;) {
      if (!_have && !read_line()) {
        t.type = token::kind::end;
        t.value.text.clear();
        t.value.line = _n;
        return;
      }
      while (_pos < _line.size() && is_space(_line[_pos]))
        ++_pos;
      if (_pos == _line.size()) {
        _have = false;
        continue;
      }
      const char c = _line[_pos];
      t.value.line = _n;
      if (c == ';' && _pos == 0) {
        text_field(t);
        return;
      }
      if (c == '#') { // a comment, to the line's end
        _have = false;
        continue;
      }
      if (c == '\'' || c == '"') {
        quoted(t, c);
        return;
      }
      std::size_t end = _pos;
      while (end < _line.size() && !is_space(_line[end]))
        ++end;
      const std::string_view word = std::string_view(_line).substr(_pos, end - _pos);
      _pos = end;
      if (word.front() == '_') {
        t.type = token::kind::tag;
        t.value.text = lower(word);
      } else if (begins(word, "data_")) {
        t.type = token::kind::data;
        t.value.text.assign(word.substr(5));
      } else if (word.size() == 5 && begins(word, "loop_")) {
        t.type = token::kind::loop;
      } else if (begins(word, "save_")) {
        t.type = token::kind::save;
      } else if ((word.size() == 7 && begins(word, "global_")) ||
                 (word.size() == 5 && begins(word, "stop_"))) {
        t.type = token::kind::skip;
      } else {
        t.type = token::kind::value;
        t.value.text.assign(word);
      }
      return;
    }
  }

private:
  bool read_line() {
    if (!std::getline(_in, _line)) {
      if (_in.bad())
        throw cif_error(_name + ": can't read it");
      return false;
    }
    ++_n;
    if (!_line.empty() && _line.back() == '\r')
      _line.pop_back();
    _pos = 0;
    _have = true;
    return true;
  }

  // A value in quotes `q`: up to the same quote followed by whitespace or the line's end.
  void quoted(token &t, char q) {
    for (std::size_t i = _pos + 1; i < _line.size(); ++i) {
      if (_line[i] == q && (i + 1 == _line.size() || is_space(_line[i + 1]))) {
        t.type = token::kind::value;
        t.value.text.assign(_line, _pos + 1, i - _pos - 1);
        t.value.quoted = true;
        _pos = i + 1;
        return;
      }
    }
    throw cif_error(where(_n) + ": the value " + quote(_line.substr(_pos)) + " has no closing " +
                    (q == '\'' ? "'" : "\"") + " on its line");
  }

  // A text field: from this line's ; to the next line beginning with ;, its lines joined by '\n'.
  // The text after the opening ; is the first line, when there is any.
  void text_field(token &t) {
    const std::size_t first = _n;
    std::string &text = t.value.text;
    text.assign(_line, 1, std::string::npos);
    bool started = false;
    for (char c : text)
      started = started || !is_space(c);
    if (!started)
      text.clear();
    for (;;) {
      if (!read_line())
        throw cif_error(where(first) + ": the text field begun here has no closing ';' line");
      if (!_line.empty() && _line.front() == ';') {
        _pos = 1; // what follows the closing ; is read as tokens
        break;
      }
      if (started)
        text += '\n';
      text += _line;
      started = true;
    }
    t.type = token::kind::value;
    t.value.quoted = true;
    t.value.line = first;
  }

  std::istream &_in;
  const std::string &_name;
  std::string _line;
  std::size_t _n = 0;   // the line read last, counting from 1
  std::size_t _pos = 0; // where in it the next token begins
  bool _have = false;   // whether _line has more to read
};

} // namespace

bool cif_handler::block(const std::string &) { return true; }
void cif_handler::item(const std::string &, const cif_value &) {}
void cif_handler::loop(const std::vector<std::string> &) {}
void cif_handler::row(const std::vector<cif_value> &) {}
void cif_handler::end_loop() {}

void parse_cif(std::istream &in, cif_handler &h, const std::string &name) {
  tokenizer tok(in, name);
  token t;
  bool in_block = false;
  std::string tag;          // an item's tag, waiting for its value
  std::size_t tag_line = 0; // the line it is on
  bool in_loop = false;     // reading a loop's tags (no values yet) or values
  bool loop_values = false; // reading its values
  std::size_t loop_line = 0;
  std::vector<std::string> tags; // the loop's
  std::vector<cif_value> row;    // its row being filled
  std::size_t column = 0;        // the next value's place in it

  const auto no_value = [&] {
    if (!tag.empty())
      throw cif_error(tok.where(tag_line) + ": the tag " + tag + " has no value");
  };
  const auto end_loop = [&] {
    if (!in_loop)
      return;
    if (tags.empty())
      throw cif_error(tok.where(loop_line) + ": the loop_ begun here has no tags");
    if (column != 0)
      throw cif_error(tok.where(loop_line) + ": the loop_ begun here has " +
                      std::to_string(tags.size()) + " tags, and its values end " +
                      std::to_string(column) + " into a row");
    if (!loop_values)
      h.loop(tags); // a loop with no rows
    h.end_loop();
    in_loop = false;
  };
  const auto before_block = [&](const std::string &what) {
    return cif_error(tok.where(tok.line()) + ": " + what + " comes before any data_ block");
  };

  for (;;) {
    tok.next(t);
    switch (t.type) {
    case token::kind::end:
      no_value();
      end_loop();
      return;
    case token::kind::data:
      no_value();
      end_loop();
      if (!h.block(t.value.text))
        return;
      in_block = true;
      break;
    case token::kind::loop:
      if (!in_block)
        throw before_block("a loop_");
      no_value();
      end_loop();
      in_loop = true;
      loop_values = false;
      loop_line = t.value.line;
      tags.clear();
      column = 0;
      break;
    case token::kind::save:
    case token::kind::skip:
      no_value();
      end_loop();
      break;
    case token::kind::tag:
      if (!in_block)
        throw before_block("the tag " + t.value.text);
      if (in_loop && !loop_values) {
        tags.push_back(t.value.text);
        break;
      }
      end_loop();
      no_value();
      tag = t.value.text;
      tag_line = t.value.line;
      break;
    case token::kind::value:
      if (!in_block)
        throw before_block("the value " + quote(t.value.text));
      if (in_loop) {
        if (tags.empty())
          throw cif_error(tok.where(loop_line) + ": the loop_ begun here has no tags");
        if (!loop_values) {
          loop_values = true;
          h.loop(tags);
          row.resize(tags.size());
        }
        std::swap(row[column], t.value);
        if (++column == tags.size()) {
          h.row(row);
          column = 0;
        }
      } else if (!tag.empty()) {
        h.item(tag, t.value);
        tag.clear();
      } else {
        throw cif_error(tok.where(t.value.line) + ": the value " + quote(t.value.text) +
                        " has no tag");
      }
      break;
    }
  }
}

// ---- tables ----

namespace {

// A tag's category and item: "_atom_site.cartn_x" is "atom_site" and "cartn_x".
std::pair<std::string, std::string> split_tag(const std::string &tag) {
  const std::size_t dot = tag.find('.');
  if (dot == std::string::npos)
    return {tag.substr(1), std::string()};
  return {tag.substr(1, dot - 1), tag.substr(dot + 1)};
}

class table_reader : public cif_handler {
public:
  std::vector<cif_table> tables;

  bool block(const std::string &) override { return ++_blocks == 1; }

  void item(const std::string &tag, const cif_value &value) override {
    auto [category, item] = split_tag(tag);
    // Consecutive items of a category make one table; an item given again begins another.
    if (!_single || tables.back().category != category || tables.back().column(item) >= 0) {
      tables.push_back({std::move(category), {}, {std::vector<cif_value>()}});
      _single = true;
    }
    cif_table &t = tables.back();
    t.items.push_back(std::move(item));
    t.rows.front().push_back(value);
  }

  void loop(const std::vector<std::string> &tags) override {
    _single = false;
    cif_table t;
    t.category = split_tag(tags.front()).first;
    for (const std::string &tag : tags)
      t.items.push_back(split_tag(tag).second);
    tables.push_back(std::move(t));
  }

  void row(const std::vector<cif_value> &values) override { tables.back().rows.push_back(values); }

private:
  int _blocks = 0;
  bool _single = false; // whether the last table is items' (outside a loop)
};

} // namespace

int cif_table::column(std::string_view item) const {
  for (std::size_t i = 0; i < items.size(); ++i)
    if (items[i] == item)
      return static_cast<int>(i);
  return -1;
}

std::vector<cif_table> read_cif_tables(std::istream &in, const std::string &name) {
  table_reader r;
  parse_cif(in, r, name);
  return std::move(r.tables);
}

} // namespace mol
} // namespace cvc
