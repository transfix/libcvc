/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "table_emit.h"

#include <algorithm>
#include <cvc/ariadne/bind.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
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
  if (mode == SelectMode::None || at < 0 || at >= static_cast<int>(order.size()))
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

bool emit_table_header(TableHeaderContext &ctx, const Widget &w) {
  if (!w.table)
    return false;
  bool changed = false;
  for (const TableColumn &c : w.table->columns) {
    ctx.backend.grid_next_cell();
    const bool sortable = !c.sort.empty();
    const int dir = table_sort_dir(ctx.sort, c.sort);
    if (!ctx.backend.table_header(c.label, dir, sortable) || !sortable)
      continue;
    ctx.sort = table_sort_after_click(ctx.sort, c.sort);
    write<std::string>(ctx.app, ctx.sort_path, ctx.sort);
    changed = true;
    if (!w.on.empty() && ctx.enqueue) // after the write, so the handler sees the new sort
      ctx.enqueue(w.on);
  }
  return changed;
}

} // namespace ariadne
} // namespace cvc
