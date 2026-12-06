/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Runtime's half of Kind::Tree (private to the Ariadne core): the visible nodes, read from the
// children of the tree's root key as repeat: {children: key} reads them, an open node's children
// following it (a closed node's are never listed, only counted), handed to the backend as a
// TreeView; then what the user did, written back: the open nodes to tree.<id>.expanded, the
// selection to its key (table_emit.h's selection_click), and the handlers queued with the node.

#ifndef CVC_ARIADNE_TREE_EMIT_H
#define CVC_ARIADNE_TREE_EMIT_H

#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/widget.h>
#include <cvc/state/state_exec/types.h> // value_t, the event dict's values
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// An `event` dict's fields, as a handler's program gets them.
using EventValues = std::vector<std::pair<std::string, cvc::state_exec::value_t>>;

struct TreeContext {
  cvc::app &app;
  Backend &backend;
  std::string root;           // the root key's absolute state path ("" : the app's root)
  std::string bind;           // the root as the document wrote it: a node's `path` starts there
  std::string selection_path; // where the selection is kept (absolute)
  std::string expanded_path;  // tree.<id>.expanded (absolute)
  std::string id;             // the tree's identity, handed to Backend::tree
  std::string &anchor;        // where a Shift range starts (the Runtime keeps it per instance)
  std::function<void(const std::string &, EventValues)> fire; // queue a handler with its event
  std::function<void(const std::string &)> warn_once;         // a de-duplicated diagnostic
  // Out: the node a context menu was asked for on this frame (its event fields), else the first
  // selected node's, else a node's fields with nothing in them.
  EventValues menu_node;
};

// The most visible nodes a tree lists; the rest are not shown (and a warning says so).
constexpr std::size_t kMaxTreeNodes = 10000;

// A node's `event` fields: `key` (its path under the root), `path` (its state path as the document
// names it, the tree's bind and the key; state-get takes it), `name` (the key's last part) and
// `depth` (0 for a child of the root). An empty key is no node: depth -1.
EventValues tree_node_fields(const std::string &bind, const std::string &key);

// Draw tree `w` (Backend::tree) and act on what the user did.
void emit_tree(TreeContext &ctx, const Widget &w);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TREE_EMIT_H
