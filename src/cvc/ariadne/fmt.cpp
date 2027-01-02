// fmt.cpp — `ari fmt` (fmt.h): a document's programs written again, or converted between
// s-expressions and clew, in place in its text (docs/CLEW.md, "Converting a file"; T1-5b).

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/fmt.h>
#include <cvc/state/state_exec/parser.h>  // parse_error, text_dialect
#include <cvc/state/state_exec/printer.h> // convert_source
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif
#if defined(_WIN32)
#include <fcntl.h> // _O_BINARY: --stdout writes the file's own line breaks
#include <io.h>
#endif

namespace cvc::ariadne {
namespace {

#ifdef CVC_ARIADNE_HAVE_YAML
namespace se = cvc::state_exec;
constexpr std::size_t npos = std::string::npos;

// `s` without its trailing line breaks, and those line breaks.
std::string_view without_breaks(std::string_view s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
    s.remove_suffix(1);
  return s;
}
std::string trailing_breaks(std::string_view s) {
  return std::string(s.substr(without_breaks(s).size()));
}

// The text's lines: where each starts, its text without its line break, and its indentation.
struct line_table {
  const std::string &text;
  std::vector<std::size_t> starts{0};
  explicit line_table(const std::string &t) : text(t) {
    for (std::size_t i = 0; i + 1 < t.size(); ++i)
      if (t[i] == '\n')
        starts.push_back(i + 1);
  }
  std::size_t size() const { return text.empty() ? 0 : starts.size(); }
  // Where line `l` ends, after its line break.
  std::size_t end(std::size_t l) const {
    return l + 1 < starts.size() ? starts[l + 1] : text.size();
  }
  std::string_view body(std::size_t l) const {
    return without_breaks(std::string_view(text).substr(starts[l], end(l) - starts[l]));
  }
  std::size_t indent(std::size_t l) const {
    const std::string_view b = body(l);
    std::size_t n = 0;
    while (n < b.size() && b[n] == ' ')
      ++n;
    return n;
  }
  bool blank(std::size_t l) const {
    return body(l).find_first_not_of(" \t") == std::string_view::npos;
  }
  bool has_break(std::size_t l) const { return end(l) > starts[l] && text[end(l) - 1] == '\n'; }
};

// One text fmt writes again: a program block's, or one tagged !clew.
struct field {
  YAML::Node node;
  se::text_dialect from, to;
  bool drop_tag = false;    // its !clew goes (fmt_to::sexp)
  std::string intended;     // what YAML must read it as, once written
  bool rewritten = false;   // its text changes
  std::size_t mark_pos = 0; // its node's place in the original, by which the check finds it
};

struct edit {
  std::size_t begin, end;
  std::string with;
};

const char *dialect_name(se::text_dialect d) {
  return d == se::text_dialect::clew ? "clew" : "sexp";
}

std::string kind_of(const YAML::Node &n) {
  switch (n.Type()) {
  case YAML::NodeType::Scalar:
    return "text";
  case YAML::NodeType::Sequence:
    return "list";
  case YAML::NodeType::Map:
    return "map";
  case YAML::NodeType::Null:
    return "null";
  default:
    return "nothing";
  }
}

// Whether YAML reads `s`, written plain as a map's value (in a flow collection with `flow`), as
// the plain text `s`.
bool plain_reads_back(const std::string &s, bool flow) {
  if (s.empty() || (flow && s.find_first_of(",[]{}") != std::string::npos))
    return false;
  try {
    const YAML::Node n = YAML::Load("k: " + s + "\n");
    const YAML::Node v = n["k"];
    return v.IsScalar() && v.Tag() == "?" && v.Scalar() == s;
  } catch (const std::exception &) {
    return false;
  }
}

std::string single_quoted(const std::string &s) {
  std::string out = "'";
  for (char c : s) {
    out += c;
    if (c == '\'')
      out += '\'';
  }
  return out + "'";
}

std::string double_quoted(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    if (c == '\t') {
      out += "\\t";
      continue;
    }
    out += c;
  }
  return out + "\"";
}

// The document's check (fmt.h): `b`, the result as YAML reads it, is `a`, the original, but for
// the texts written again (by their place in the original), the dropped tags and the root's dsl:.
struct checker {
  const std::map<std::size_t, const field *> &written;
  std::string why;

  bool same(const YAML::Node &a, const YAML::Node &b, const std::string &path, int depth,
            bool root) {
    if (depth > 512) {
      why = path + ": too deep to check";
      return false;
    }
    if (a.Type() != b.Type()) {
      why = path + ": a " + kind_of(a) + " became a " + kind_of(b);
      return false;
    }
    const YAML::Mark m = a.Mark();
    const auto w = m.is_null() ? written.end() : written.find(static_cast<std::size_t>(m.pos));
    if (a.IsScalar() && w != written.end()) {
      const field &f = *w->second;
      if (b.Scalar() != f.intended) {
        why = path + ": its text is not what it was written as";
        return false;
      }
      const bool generic = a.Tag() == "?" || a.Tag() == "!";
      if ((f.drop_tag || generic) ? !(b.Tag() == "?" || b.Tag() == "!") : b.Tag() != a.Tag()) {
        why = path + ": its tag " + a.Tag() + " became " + b.Tag();
        return false;
      }
      return true;
    }
    if (a.Tag() != b.Tag()) {
      why = path + ": its tag " + a.Tag() + " became " + b.Tag();
      return false;
    }
    if (a.IsScalar()) {
      if (a.Scalar() != b.Scalar()) {
        why = path + ": its text changed";
        return false;
      }
      return true;
    }
    if (a.IsSequence()) {
      if (a.size() != b.size()) {
        why = path + ": a list of " + std::to_string(a.size()) + " became one of " +
              std::to_string(b.size());
        return false;
      }
      for (std::size_t i = 0; i < a.size(); ++i)
        if (!same(a[i], b[i], path + "[" + std::to_string(i) + "]", depth + 1, false))
          return false;
      return true;
    }
    if (a.IsMap()) {
      std::vector<std::pair<YAML::Node, YAML::Node>> ea, eb;
      for (const auto &kv : a)
        if (!(root && kv.first.IsScalar() && kv.first.Scalar() == "dsl"))
          ea.emplace_back(kv.first, kv.second);
      for (const auto &kv : b)
        if (!(root && kv.first.IsScalar() && kv.first.Scalar() == "dsl"))
          eb.emplace_back(kv.first, kv.second);
      if (ea.size() != eb.size()) {
        why = path + ": a map of " + std::to_string(ea.size()) + " keys became one of " +
              std::to_string(eb.size());
        return false;
      }
      for (std::size_t i = 0; i < ea.size(); ++i) {
        const std::string key = ea[i].first.IsScalar() ? ea[i].first.Scalar() : "?";
        const std::string at = path.empty() ? key : path + "." + key;
        if (!same(ea[i].first, eb[i].first, at + " (its key)", depth + 1, false) ||
            !same(ea[i].second, eb[i].second, at, depth + 1, false))
          return false;
      }
      return true;
    }
    return true;
  }
};

fmt_result format_yaml(const std::string &text, const fmt_options &opts, const std::string &name) {
  fmt_result r;
  r.text = text;
  YAML::Node doc;
  try {
    doc = YAML::Load(text);
  } catch (const YAML::Exception &e) {
    r.error = name + ": its YAML does not parse: " + e.what();
    return r;
  }
  const YAML::Node &root = doc;
  if (!root.IsMap()) {
    r.error = name + ": not an .ari document: its top level is not a map";
    return r;
  }
  const line_table lines(text);
  const std::string eol = text.find("\r\n") != npos ? "\r\n" : "\n";
  const auto at = [&](const YAML::Mark &m) {
    return name + ":" + std::to_string(m.line + 1) + ":" + std::to_string(m.column + 1);
  };
  // A node's place in the text, by its line and column (as doc_coverage reads it).
  const auto place = [&](const YAML::Mark &m) -> std::size_t {
    if (m.is_null() || m.line < 0 || static_cast<std::size_t>(m.line) >= lines.size())
      return npos;
    const std::size_t p =
        lines.starts[static_cast<std::size_t>(m.line)] + static_cast<std::size_t>(m.column);
    return p < text.size() ? p : npos;
  };

  // The dsl: the document is in (docs/CLEW.md), as the loader reads it.
  std::string how = "sexp";
  bool has_dsl = false;
  YAML::Node dsl_value;
  std::vector<YAML::Node> keys; // the root's keys, in order
  for (const auto &kv : root) {
    keys.push_back(kv.first);
    if (kv.first.IsScalar() && kv.first.Scalar() == "dsl") {
      has_dsl = true;
      dsl_value = kv.second;
    }
  }
  if (has_dsl) {
    how = dsl_value.IsScalar() ? dsl_value.Scalar() : std::string();
    if (how != "sexp" && how != "clew") {
      r.error = at(dsl_value.Mark()) + ": dsl: is sexp or clew, not " +
                (dsl_value.IsScalar() ? "'" + how + "'" : "a " + kind_of(dsl_value));
      return r;
    }
  }
  const bool doc_clew = how == "clew";

  // The texts: each program block's and each handler's (the loader's read_clew_fields), then each
  // tagged !clew.
  std::vector<field> fields;
  std::set<std::size_t> seen;
  const auto add = [&](const YAML::Node &t, bool program) {
    if (!t.IsScalar() || t.Mark().is_null() ||
        !seen.insert(static_cast<std::size_t>(t.Mark().pos)).second)
      return;
    field f;
    f.node = t;
    f.mark_pos = static_cast<std::size_t>(t.Mark().pos);
    const bool tagged = t.Tag() == "!clew";
    f.from = tagged || (program && doc_clew) ? se::text_dialect::clew : se::text_dialect::sexp;
    switch (opts.to) {
    case fmt_to::keep:
      f.to = f.from;
      break;
    case fmt_to::sexp:
      f.to = se::text_dialect::sexp;
      f.drop_tag = tagged;
      break;
    case fmt_to::clew:
      f.to = program || tagged ? se::text_dialect::clew : f.from;
      break;
    }
    fields.push_back(std::move(f));
  };
  for (const char *block : kClewProgramBlocks) {
    const YAML::Node b = root[block];
    if (!b)
      continue;
    if (b.IsScalar()) {
      add(b, true);
    } else if (b.IsMap()) {
      for (const auto &kv : b)
        add(kv.second, true);
    } else if (b.IsSequence()) {
      for (const auto &c : b)
        add(c, true);
    }
  }
  // Each widget's, menu's, key's and scene node's handlers and predicates, as the loader reads
  // them.
  for_each_clew_handler(root, [&](const YAML::Node &t) { add(t, true); });
  // The code in each test: a test map's run:, a step's run: and a wait's expression.
  for_each_clew_test_field(root, [&](const YAML::Node &t) { add(t, true); });
  {
    std::set<std::size_t> walked;
    std::vector<YAML::Node> todo{root};
    while (!todo.empty()) {
      const YAML::Node n = todo.back();
      todo.pop_back();
      if (!n.IsDefined())
        continue;
      if (const YAML::Mark m = n.Mark();
          !m.is_null() && !walked.insert(static_cast<std::size_t>(m.pos)).second)
        continue;
      if (n.IsScalar() && n.Tag() == "!clew")
        add(n, false);
      if (n.IsMap()) {
        for (const auto &kv : n)
          todo.push_back(kv.second);
      } else if (n.IsSequence()) {
        for (const auto &c : n)
          todo.push_back(c);
      }
    }
  }

  std::vector<edit> edits;
  const auto refuse = [&](const field &f, const std::string &why) {
    r.refused.push_back(at(f.node.Mark()) + ": " + why);
  };
  const auto convert = [&](const field &f, const std::string &old, std::size_t width,
                           std::string &out) {
    se::print_options po;
    po.dialect = f.to;
    po.width = width;
    try {
      out = se::convert_source(old, f.from, po);
      return true;
    } catch (const se::parse_error &e) {
      refuse(f, std::string("does not read as ") + dialect_name(f.from) + ", at line " +
                    std::to_string(e.line()) + ", column " + std::to_string(e.col()) +
                    " of its text: " + e.what());
    } catch (const std::exception &e) {
      refuse(f, std::string("could not be written in ") + dialect_name(f.to) + ": " + e.what());
    }
    return false;
  };
  const auto width_at = [&](std::size_t column) {
    return std::max<std::size_t>(40, opts.width > column ? opts.width - column : 0);
  };
  // `s`'s lines, each `indent` spaces in (an empty line stays empty), each ending in eol.
  const auto block_lines = [&](std::string_view s, std::size_t indent) {
    std::string out;
    std::size_t from = 0;
    while (from <= s.size()) {
      std::size_t to = s.find('\n', from);
      if (to == std::string_view::npos)
        to = s.size();
      std::string_view line = s.substr(from, to - from);
      if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
      if (!line.empty())
        out.append(indent, ' ').append(line);
      out += eol;
      from = to + 1;
    }
    return out;
  };

  for (field &f : fields) {
    const std::string old = f.node.Scalar();
    std::size_t i = place(f.node.Mark());
    if (i == npos) {
      refuse(f, "its place in the text is unknown");
      continue;
    }
    // A tag and an anchor come before the text's indicator, on its line.
    std::size_t tag_begin = npos, tag_end = npos;
    while (i < text.size() && (text[i] == '!' || text[i] == '&')) {
      const std::size_t s = i;
      while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\n' &&
             text[i] != '\r')
        ++i;
      const bool is_tag = text[s] == '!';
      while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
        ++i;
      if (is_tag) {
        tag_begin = s;
        tag_end = i;
      }
    }
    if (i >= text.size() || text[i] == '\n' || text[i] == '\r' || text[i] == '#') {
      refuse(f, "its tag is on a line of its own: write the text on the tag's line");
      continue;
    }
    if (f.drop_tag && tag_begin == npos) {
      refuse(f, "its !clew tag is not where YAML read it");
      continue;
    }
    if (old.find_first_not_of(" \t\r\n") == std::string::npos) {
      if (f.drop_tag) {
        f.intended = old;
        f.rewritten = true;
        edits.push_back({tag_begin, tag_end, ""});
      }
      continue;
    }
    const std::size_t line = static_cast<std::size_t>(
        std::upper_bound(lines.starts.begin(), lines.starts.end(), i) - lines.starts.begin() - 1);
    const std::size_t column = i - lines.starts[line];
    const char c = text[i];
    std::vector<edit> mine;
    if (f.drop_tag)
      mine.push_back({tag_begin, tag_end, ""});

    if (c == '>') {
      refuse(f, "a folded block (>): write it as a literal block (|) to format it");
      continue;
    }
    if (c == '|') {
      bool explicit_indent = false;
      std::size_t j = i + 1;
      while (j < text.size() &&
             (text[j] == '-' || text[j] == '+' || (text[j] >= '0' && text[j] <= '9'))) {
        explicit_indent = explicit_indent || (text[j] >= '0' && text[j] <= '9');
        ++j;
      }
      if (explicit_indent) {
        refuse(f, "a block with an explicit indentation indicator");
        continue;
      }
      // Its lines: from the next, those indented as far as its first that is not blank.
      std::size_t indent = npos, last = npos;
      for (std::size_t l = line + 1; l < lines.size(); ++l) {
        if (lines.blank(l))
          continue;
        const std::size_t n = lines.indent(l);
        if (indent == npos)
          indent = n;
        else if (n < indent)
          break;
        last = l;
      }
      std::string found;
      if (last != npos)
        for (std::size_t l = line + 1; l <= last; ++l) {
          const std::string_view b = lines.body(l);
          if (b.size() > indent)
            found.append(b.substr(indent));
          found += '\n';
        }
      if (last == npos || indent == 0 || without_breaks(found) != without_breaks(old)) {
        refuse(f, "its block's lines are not where YAML read them");
        continue;
      }
      std::string out;
      if (!convert(f, old, width_at(indent), out))
        continue;
      const std::string_view now = without_breaks(out);
      if (now.empty())
        continue;
      if (now != without_breaks(old)) {
        // The line break after the last line stays where it is.
        mine.push_back({lines.starts[line + 1], lines.starts[last] + lines.body(last).size(),
                        std::string(without_breaks(block_lines(now, indent)))});
        f.rewritten = true;
      }
      f.intended = std::string(now) + trailing_breaks(old);
    } else {
      // A text on one line: its end there, and whether it is in a flow collection.
      std::size_t e = npos;
      if (c == '\'' || c == '"') {
        for (std::size_t j = i + 1; j < text.size() && text[j] != '\n'; ++j) {
          if (c == '"' && text[j] == '\\') {
            ++j;
            continue;
          }
          if (text[j] == c) {
            if (c == '\'' && j + 1 < text.size() && text[j + 1] == '\'') {
              ++j;
              continue;
            }
            e = j + 1;
            break;
          }
        }
        if (e == npos) {
          refuse(f, "a quoted text over several lines: write it as a literal block (|)");
          continue;
        }
      } else {
        if (text.compare(i, old.size(), old) != 0) {
          refuse(f, "a plain text over several lines: write it as a literal block (|)");
          continue;
        }
        e = i + old.size();
      }
      const std::string_view rest = [&] {
        std::string_view s = lines.body(line).substr(e - lines.starts[line]);
        const std::size_t k = s.find_first_not_of(" \t");
        return k == std::string_view::npos ? std::string_view() : s.substr(k);
      }();
      const bool flow = !rest.empty() && (rest[0] == ',' || rest[0] == ']' || rest[0] == '}');
      if (!rest.empty() && rest[0] != '#' && !flow) {
        refuse(f, "its text is not where YAML read it");
        continue;
      }
      std::string out;
      if (!convert(f, old, width_at(column), out))
        continue;
      std::string now(without_breaks(out));
      if (now.empty())
        continue;
      if (now.find('\n') == std::string::npos) {
        if (now != old) {
          const std::string with = c == '\''                     ? single_quoted(now)
                                   : c == '"'                    ? double_quoted(now)
                                   : plain_reads_back(now, flow) ? now
                                                                 : single_quoted(now);
          mine.push_back({i, e, with});
          f.rewritten = true;
        }
        f.intended = now;
      } else {
        if (flow) {
          refuse(f, "its text, now over several lines, is in a flow collection ({...} or "
                    "[...]): write it as a literal block (|)");
          continue;
        }
        // A literal block, 2 columns in from its key (past any `- `).
        std::size_t k = lines.starts[line];
        while (k < text.size() && text[k] == ' ')
          ++k;
        while (k + 1 < text.size() && text[k] == '-' && text[k + 1] == ' ') {
          ++k;
          while (k < text.size() && text[k] == ' ')
            ++k;
        }
        const std::size_t indent = (std::min(k, i) - lines.starts[line]) + 2;
        if (!convert(f, old, width_at(indent), out))
          continue;
        now = std::string(without_breaks(out));
        mine.push_back({i, e, "|"});
        const std::size_t after = lines.end(line);
        mine.push_back({after, after,
                        (lines.has_break(line) ? std::string() : eol) + block_lines(now, indent)});
        f.rewritten = true;
        f.intended = now + "\n";
      }
    }
    if (f.drop_tag)
      f.rewritten = true;
    for (edit &m : mine)
      edits.push_back(std::move(m));
  }

  if (!r.refused.empty() && opts.to != fmt_to::keep) {
    r.error = name + ": not converted: " + std::to_string(r.refused.size()) +
              (r.refused.size() == 1 ? " text" : " texts") +
              " could not be, and a text left as it is would read in the wrong dialect";
    return r;
  }

  // The dsl: line.
  const auto value_span = [&](const YAML::Node &v, std::size_t &b, std::size_t &e) {
    b = place(v.Mark());
    if (b == npos)
      return false;
    const std::string s = v.Scalar();
    const std::size_t quote = text[b] == '"' || text[b] == '\'' ? 1 : 0;
    if (text.compare(b + quote, s.size(), s) != 0)
      return false;
    e = b + s.size() + 2 * quote;
    return true;
  };
  if (opts.to == fmt_to::clew && how != "clew") {
    if (has_dsl) {
      std::size_t b, e;
      if (!value_span(dsl_value, b, e)) {
        r.error = at(dsl_value.Mark()) + ": its dsl: value is not where YAML read it";
        return r;
      }
      edits.push_back({b, e, "clew"});
    } else if (root.Style() == YAML::EmitterStyle::Flow || keys.empty()) {
      r.error = name + ": a document written as one flow map ({...}) gets no dsl: line";
      return r;
    } else {
      std::size_t meta = npos;
      for (std::size_t k = 0; k < keys.size(); ++k)
        if (keys[k].IsScalar() && keys[k].Scalar() == "meta")
          meta = k;
      std::size_t insert;
      if (meta != npos) {
        const std::size_t from = static_cast<std::size_t>(keys[meta].Mark().line);
        const std::size_t next = meta + 1 < keys.size()
                                     ? static_cast<std::size_t>(keys[meta + 1].Mark().line)
                                     : lines.size();
        std::size_t after = from;
        for (std::size_t l = from + 1; l < next && l < lines.size(); ++l)
          if (!lines.blank(l) && lines.indent(l) > 0)
            after = l;
        insert = lines.end(after);
        edits.push_back(
            {insert, insert, (lines.has_break(after) ? std::string() : eol) + "dsl: clew" + eol});
      } else {
        insert = lines.starts[static_cast<std::size_t>(keys.front().Mark().line)];
        edits.push_back({insert, insert, "dsl: clew" + eol});
      }
    }
  }
  if (opts.to == fmt_to::sexp && how == "clew") {
    const std::size_t l = static_cast<std::size_t>(dsl_value.Mark().line);
    std::string_view b = lines.body(l);
    while (!b.empty() && (b.back() == ' ' || b.back() == '\t'))
      b.remove_suffix(1);
    if (b == "dsl: clew") {
      edits.push_back({lines.starts[l], lines.end(l), ""});
    } else {
      std::size_t vb, ve;
      if (!value_span(dsl_value, vb, ve)) {
        r.error = at(dsl_value.Mark()) + ": its dsl: value is not where YAML read it";
        return r;
      }
      edits.push_back({vb, ve, "sexp"});
    }
  }

  if (edits.empty())
    return r;
  std::stable_sort(edits.begin(), edits.end(),
                   [](const edit &a, const edit &b) { return a.begin < b.begin; });
  std::string out;
  std::size_t from = 0;
  for (const edit &e : edits) {
    if (e.begin < from || e.end < e.begin) {
      r.error = name + ": two of its edits overlap (an fmt bug)";
      return r;
    }
    out.append(text, from, e.begin - from).append(e.with);
    from = e.end;
  }
  out.append(text, from, npos);

  // The check.
  YAML::Node back;
  try {
    back = YAML::Load(out);
  } catch (const YAML::Exception &e) {
    r.error = name + ": formatted, it would not parse as YAML (" + e.what() + "): left as it is";
    return r;
  }
  std::map<std::size_t, const field *> written;
  for (const field &f : fields)
    if (!f.intended.empty() || f.rewritten)
      written.emplace(f.mark_pos, &f);
  checker check{written, {}};
  if (!back.IsMap() || !check.same(root, back, "", 0, true)) {
    r.error = name + ": formatted, it would read differently (" +
              (check.why.empty() ? std::string("its top level") : check.why) + "): left as it is";
    return r;
  }
  const YAML::Node &back_root = back;
  const YAML::Node dsl_after = back_root["dsl"];
  const std::string now_how = dsl_after && dsl_after.IsScalar() ? dsl_after.Scalar() : "";
  const bool dsl_ok = opts.to == fmt_to::clew   ? now_how == "clew"
                      : opts.to == fmt_to::sexp ? (now_how.empty() || now_how == "sexp")
                                                : now_how == (has_dsl ? how : std::string());
  if (!dsl_ok) {
    r.error = name + ": formatted, its dsl: would be '" + now_how + "': left as it is";
    return r;
  }
  r.text = std::move(out);
  r.changed = r.text != text;
  return r;
}
#endif // CVC_ARIADNE_HAVE_YAML

} // namespace

fmt_result format_document(const std::string &text, const fmt_options &opts,
                           const std::string &name) {
#ifdef CVC_ARIADNE_HAVE_YAML
  return format_yaml(text, opts, name);
#else
  (void)opts;
  fmt_result r;
  r.text = text;
  r.error = name + ": this libcvc was built without yaml-cpp, which fmt needs";
  return r;
#endif
}

int fmt_command(const std::vector<std::string> &args, const std::string &program) {
  const auto usage = [&program](int code) {
    std::fprintf(
        code ? stderr : stdout,
        "usage: %s fmt [--to sexp|clew] [--check] [--stdout] [--width N] FILE...\n"
        "\n"
        "Writes the programs of each .ari document again, in place: the program blocks\n"
        "(functions, init, on_tick, on_key, on_pointer, on_signal, each test of tests:),\n"
        "the code in its tests (a test map's run:, a step's run: and a wait:'s\n"
        "expression), the handlers and predicates of its widgets, menus, keys and scene\n"
        "nodes (on, on_click, visible_when, ...), and each text tagged !clew. Their ;\n"
        "comments are kept, and nothing else in the file changes. Without --to each is\n"
        "written in the dialect it is in.\n"
        "\n"
        "  --to clew   write the programs in clew, and add dsl: clew\n"
        "  --to sexp   write every program in s-expressions: dsl: clew and !clew tags go\n"
        "  --check     write nothing; name each file that would change (exits 1 if any)\n"
        "  --stdout    write the one file's result to standard output\n"
        "  --width N   the file's columns (default 100)\n"
        "\n"
        "A text fmt cannot place (a folded block, a quoted text over several lines) is left\n"
        "as written and named; converting, it leaves the whole file as written. Exits 0, 1\n"
        "when a file failed, had a text left as written, or (--check) would change, 2 for\n"
        "a bad command line. docs/CLEW.md, \"Converting a file\".\n",
        program.c_str());
    return code;
  };
  fmt_options o;
  bool check = false, to_stdout = false;
  std::vector<std::string> files;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    const auto value = [&](const char *flag, std::string &v) {
      const std::string eq = std::string(flag) + "=";
      if (a.rfind(eq, 0) == 0) {
        v = a.substr(eq.size());
        return true;
      }
      if (a == flag && i + 1 < args.size()) {
        v = args[++i];
        return true;
      }
      return false;
    };
    std::string v;
    if (a == "-h" || a == "--help") {
      return usage(0);
    } else if (a == "--check") {
      check = true;
    } else if (a == "--stdout") {
      to_stdout = true;
    } else if (value("--to", v)) {
      if (v == "sexp") {
        o.to = fmt_to::sexp;
      } else if (v == "clew") {
        o.to = fmt_to::clew;
      } else {
        std::fprintf(stderr, "%s fmt: --to is sexp or clew, not '%s'\n", program.c_str(),
                     v.c_str());
        return 2;
      }
    } else if (value("--width", v)) {
      char *end = nullptr;
      const long n = std::strtol(v.c_str(), &end, 10);
      if (v.empty() || *end || n < 1) {
        std::fprintf(stderr, "%s fmt: --width is a number of columns, not '%s'\n", program.c_str(),
                     v.c_str());
        return 2;
      }
      o.width = static_cast<std::size_t>(n);
    } else if (a == "--") {
      files.insert(files.end(), args.begin() + static_cast<std::ptrdiff_t>(i) + 1, args.end());
      break;
    } else if (a.size() > 1 && a[0] == '-') {
      std::fprintf(stderr, "%s fmt: unknown flag '%s'\n", program.c_str(), a.c_str());
      return usage(2);
    } else {
      files.push_back(a);
    }
  }
  if (files.empty())
    return usage(2);
  if (to_stdout && (files.size() != 1 || check)) {
    std::fprintf(stderr, "%s fmt: --stdout takes one file, without --check\n", program.c_str());
    return 2;
  }
  int status = 0;
  for (const std::string &file : files) {
    std::ifstream in(std::filesystem::path(file), std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "%s fmt: %s: cannot read it\n", program.c_str(), file.c_str());
      status = 1;
      continue;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const fmt_result r = format_document(text, o, file);
    for (const std::string &why : r.refused)
      std::fprintf(stderr, "%s fmt: %s: left as written\n", program.c_str(), why.c_str());
    if (!r.refused.empty())
      status = 1;
    if (!r.error.empty()) {
      std::fprintf(stderr, "%s fmt: %s\n", program.c_str(), r.error.c_str());
      status = 1;
      continue;
    }
    if (to_stdout) {
#if defined(_WIN32)
      std::fflush(stdout);
      _setmode(_fileno(stdout), _O_BINARY);
#endif
      std::fwrite(r.text.data(), 1, r.text.size(), stdout);
      continue;
    }
    if (!r.changed)
      continue;
    if (check) {
      std::printf("%s: would change\n", file.c_str());
      status = 1;
      continue;
    }
    // Written beside it, then over it.
    const std::filesystem::path target(file);
    std::filesystem::path tmp = target;
    tmp += ".fmt-tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      out.write(r.text.data(), static_cast<std::streamsize>(r.text.size()));
      if (!out) {
        std::fprintf(stderr, "%s fmt: %s: cannot write it\n", program.c_str(), file.c_str());
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        status = 1;
        continue;
      }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
      std::fprintf(stderr, "%s fmt: %s: cannot write it: %s\n", program.c_str(), file.c_str(),
                   ec.message().c_str());
      std::filesystem::remove(tmp, ec);
      status = 1;
      continue;
    }
    std::printf("%s: written\n", file.c_str());
  }
  return status;
}

} // namespace cvc::ariadne
