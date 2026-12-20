/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Runtime's half of Kind::Table (private to the Ariadne core): the sort value's format
// ("name", "-name", ""), what a click on a header makes of it, and the header row. The rows are
// the walk's (ariadne.cpp, WalkFrame::Op::TableRows), since their cells are widgets it draws.

#ifndef CVC_ARIADNE_TABLE_EMIT_H
#define CVC_ARIADNE_TABLE_EMIT_H

#include <cstddef>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/widget.h>
#include <functional>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// Which way the sort value `sort` sorts by `key`: 1 ascending ("key"), -1 descending ("-key"), 0
// not by it (another key, none, or an empty `key`).
int table_sort_dir(const std::string &sort, const std::string &key);

// The sort after a click on the header of the column that sorts by `key`: descending when it was
// that column ascending, else that column ascending.
std::string table_sort_after_click(const std::string &sort, const std::string &key);

struct TableHeaderContext {
  cvc::app &app;
  Backend &backend;
  std::string sort_path; // the sort's state path (the table's bind, resolved)
  std::string sort;      // its value this frame
  std::function<void(const std::string &)> enqueue; // the table's on:, after a change
};

// The header row of a table's `columns` (its own, or this frame's from state): a cell per column
// (Backend::grid_next_cell, then table_header), inside the grid the caller opened. A click on a
// sortable header writes the next sort to ctx.sort_path (and ctx.sort), then enqueues `on` (the
// table's on:). True when a click changed the sort.
bool emit_table_header(TableHeaderContext &ctx, const std::vector<TableColumn> &columns,
                       const std::string &on);

// ---- columns from state (columns: {bind: key}) -------------------------------------------------

// The most columns a table reads from state; past them, `capped` is set and the rest are dropped.
constexpr std::size_t kMaxStateColumns = 1024;

// A table's columns from state: column j is the node at `<path>.<j>`, for j = 0, 1, ... while it
// exists. Its `label`, `width` (as a col_widths entry takes it) and `sort` children are the
// column's; with no `label` child, its own value is its label. `path` is absolute, as read_node
// takes it.
std::vector<TableColumn> table_columns_at(cvc::app &app, const std::string &path, bool &capped);

// The labels of `columns`, one a line: the columns a bound table's persisted widths
// (tree.<id>.columns) were drawn for, kept at tree.<id>.column_labels.
std::string table_column_labels(const std::vector<TableColumn> &columns);

// A short text that changes with `columns`' count, labels and widths: a bound table's grid's
// backend id carries it, so a backend draws another set of columns as a grid of its own, its
// widths seeded afresh, where the widths it keeps for a grid (ImGui's table, a terminal's
// dragged seams) would be the old columns'.
std::string table_column_set_key(const std::vector<TableColumn> &columns);

// ---- selection (a table's rows, a tree's nodes) ------------------------------------------------

// The keys a selection's text holds: one a line, blank lines dropped ("" : none).
std::vector<std::string> selection_keys(const std::string &text);
// The text that holds `keys`: one a line.
std::string selection_text(const std::vector<std::string> &keys);

// A click on item `at` of `order` (every item's key, in the order shown) with Ctrl / Shift held,
// applied to the selected `keys` as `mode` selects. `anchor` is where a Shift range starts: a
// plain or a Ctrl click moves it to the item, a Shift click keeps it (an anchor not shown is the
// item). Single: the item alone (Ctrl on the selected item: none). Multi: the item alone; Ctrl
// toggles it; Shift takes the range from the anchor to it, and Ctrl+Shift adds the range. True
// when the selection changed.
bool selection_click(SelectMode mode, const std::vector<std::string> &order, int at, bool ctrl,
                     bool shift, std::vector<std::string> &keys, std::string &anchor);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TABLE_EMIT_H
