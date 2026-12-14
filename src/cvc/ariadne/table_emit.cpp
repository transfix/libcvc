/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "table_emit.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/bind.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <exception>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

int table_sort_dir(const std::string &sort, const std::string &key) {
  if (key.empty())
    return 0;
  if (sort == key)
    return 1;
  if (sort.size() == key.size() + 1 && sort.front() == '-' && sort.compare(1, key.size(), key) == 0)
    return -1;
  return 0;
}

std::string table_sort_after_click(const std::string &sort, const std::string &key) {
  return table_sort_dir(sort, key) == 1 ? "-" + key : key;
}

std::string table_header_text(const std::string &label, int dir, bool unicode) {
  if (dir > 0)
    return label + (unicode ? " \xE2\x96\xB2" : " ^"); // U+25B2
  if (dir < 0)
    return label + (unicode ? " \xE2\x96\xBC" : " v"); // U+25BC
  return label;
}

// The default header: its text as a line, and the click the backend reports on it.
bool Backend::table_header(const std::string &label, int dir, bool sortable) {
  text_line(table_header_text(label, dir, unicode_glyphs()).c_str());
  return sortable && item_clicked();
}

// The default row: a checkbox ahead of its first cell's widgets, ticked while the row is
// selected. A click on it is the row's, a toggle when many may be selected.
TableRowEvent Backend::begin_table_row(const char *id, int row, const TableRowOptions &o) {
  (void)id;
  (void)row;
  TableRowEvent e;
  if (!o.select)
    return e;
  const BoolEdit b = checkbox("##row", o.selected);
  if (b.committed) {
    e.clicked = true;
    e.ctrl = o.multi;
  }
  return e;
}

std::vector<std::string> selection_keys(const std::string &text) {
  std::vector<std::string> keys;
  std::size_t at = 0;
  while (at <= text.size()) {
    std::size_t nl = text.find('\n', at);
    if (nl == std::string::npos)
      nl = text.size();
    std::string k = text.substr(at, nl - at);
    if (!k.empty() && k.back() == '\r')
      k.pop_back();
    if (!k.empty())
      keys.push_back(std::move(k));
    at = nl + 1;
  }
  return keys;
}

std::string selection_text(const std::vector<std::string> &keys) {
  std::string out;
  for (const std::string &k : keys) {
    if (!out.empty())
      out += '\n';
    out += k;
  }
  return out;
}

bool selection_click(SelectMode mode, const std::vector<std::string> &order, int at, bool ctrl,
                     bool shift, std::vector<std::string> &keys, std::string &anchor) {
  if (mode == SelectMode::Off || at < 0 || at >= static_cast<int>(order.size()))
    return false;
  const std::string &item = order[static_cast<std::size_t>(at)];
  const std::vector<std::string> before = keys;
  const auto has = [&keys](const std::string &k) {
    return std::find(keys.begin(), keys.end(), k) != keys.end();
  };
  if (mode == SelectMode::Single) {
    if (ctrl && has(item))
      keys.clear();
    else
      keys = {item};
    anchor = item;
    return keys != before;
  }
  if (shift) {
    int from = at;
    for (int i = 0; i < static_cast<int>(order.size()); ++i)
      if (order[static_cast<std::size_t>(i)] == anchor) {
        from = i;
        break;
      }
    if (from == at)
      anchor = item;
    std::vector<std::string> range;
    for (int i = std::min(from, at); i <= std::max(from, at); ++i)
      range.push_back(order[static_cast<std::size_t>(i)]);
    if (!ctrl)
      keys.clear();
    for (std::string &k : range)
      if (!has(k))
        keys.push_back(std::move(k));
  } else if (ctrl) {
    const auto it = std::find(keys.begin(), keys.end(), item);
    if (it != keys.end())
      keys.erase(it);
    else
      keys.push_back(item);
    anchor = item;
  } else {
    keys = {item};
    anchor = item;
  }
  return keys != before;
}

bool emit_table_header(TableHeaderContext &ctx, const std::vector<TableColumn> &columns,
                       const std::string &on) {
  bool changed = false;
  for (const TableColumn &c : columns) {
    ctx.backend.grid_next_cell();
    const bool sortable = !c.sort.empty();
    const int dir = table_sort_dir(ctx.sort, c.sort);
    if (!ctx.backend.table_header(c.label, dir, sortable) || !sortable)
      continue;
    ctx.sort = table_sort_after_click(ctx.sort, c.sort);
    write<std::string>(ctx.app, ctx.sort_path, ctx.sort);
    changed = true;
    if (!on.empty() && ctx.enqueue) // after the write, so the handler sees the new sort
      ctx.enqueue(on);
  }
  return changed;
}

namespace {
// The value at `path` as text, "" where there is none (through a link hole, as reads go).
std::string value_at(cvc::app &app, const std::string &path) {
  try {
    cvc::state *n = read_node(app, path);
    return n ? n->value() : std::string();
  } catch (const std::exception &) {
    return std::string();
  }
}
} // namespace

std::vector<TableColumn> table_columns_at(cvc::app &app, const std::string &path, bool &capped) {
  std::vector<TableColumn> out;
  capped = false;
  const std::string sep = cvc::state::SEPARATOR;
  for (std::size_t j = 0;; ++j) {
    const std::string at = path + sep + std::to_string(j);
    cvc::state *n = nullptr;
    try {
      n = read_node(app, at);
    } catch (const std::exception &) {
    }
    if (!n)
      break;
    if (out.size() == kMaxStateColumns) {
      capped = true;
      break;
    }
    TableColumn c;
    cvc::state *label = nullptr;
    try {
      label = read_node(app, at + sep + "label");
    } catch (const std::exception &) {
    }
    c.label = label ? label->value() : value_at(app, at);
    const Extent e = extent_from_text(value_at(app, at + sep + "width"));
    c.width.unit = e.unit;
    c.width.value = e.value;
    c.sort = value_at(app, at + sep + "sort");
    out.push_back(std::move(c));
  }
  return out;
}

std::string table_column_labels(const std::vector<TableColumn> &columns) {
  std::string out;
  for (std::size_t j = 0; j < columns.size(); ++j)
    out += (j ? "\n" : "") + columns[j].label;
  return out;
}

std::string table_column_set_key(const std::vector<TableColumn> &columns) {
  // FNV-1a over each column's label, a mark, its width's unit and value, and an end mark (so the
  // labels "ab", "c" are not "a", "bc"). Used in this process only: another may differ.
  std::uint64_t h = 1469598103934665603ull;
  const auto mix = [&h](const void *data, std::size_t n) {
    const auto *p = static_cast<const unsigned char *>(data);
    for (std::size_t i = 0; i < n; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
  };
  for (const TableColumn &c : columns) {
    mix(c.label.data(), c.label.size());
    const unsigned char tag[2] = {0x1f, static_cast<unsigned char>(c.width.unit)};
    mix(tag, sizeof tag);
    mix(&c.width.value, sizeof c.width.value);
    const unsigned char end = 0x1e;
    mix(&end, 1);
  }
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

} // namespace ariadne
} // namespace cvc
