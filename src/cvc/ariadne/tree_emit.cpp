/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "tree_emit.h"

#include "table_emit.h" // selection_keys, selection_text, selection_click

#include <algorithm>
#include <cstdint>
#include <cvc/ariadne/bind.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <exception>
#include <string>
#include <unordered_set>
#include <vector>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

namespace {

// The value at `path` as text ("" when there is no such node), through a link hole as reads go.
std::string read_string(cvc::app &app, const std::string &path) {
  try {
    cvc::state *n = read_node(app, path);
    return n ? n->value() : std::string();
  } catch (const std::exception &) {
    return std::string();
  }
}

// `key` under `base`, joined as state paths are ("" is the root on either side).
std::string under(const std::string &base, const std::string &key) {
  if (base.empty())
    return key;
  if (key.empty())
    return base;
  return base + cvc::state::SEPARATOR + key;
}

// A node's state path as the document names it: the tree's bind and the key. A bind of "/" is the
// app's root, so its nodes are "/<key>".
std::string named_path(const std::string &bind, const std::string &key) {
  if (key.empty())
    return bind;
  if (bind.empty())
    return key;
  if (bind == "/")
    return "/" + key;
  return bind + cvc::state::SEPARATOR + key;
}

// The children of the node at `path` that are nodes of the tree, in name order: all but its label
// field. Empty when it has none or there is no such node.
std::vector<std::string> node_children(cvc::app &app, const std::string &path,
                                       const std::string &field,
                                       const std::function<void(const std::string &)> &warn) {
  std::vector<std::string> names;
  try {
    if (cvc::state *n = read_node(app, path))
      names = n->childNames();
  } catch (const std::exception &e) {
    warn("ari: tree: " + path + ": " + e.what());
  }
  if (!field.empty())
    names.erase(std::remove(names.begin(), names.end(), field), names.end());
  return names;
}

// Whether the node at `path` has children that are nodes of the tree, without listing them.
bool has_node_children(cvc::app &app, const std::string &path, const std::string &field) {
  try {
    cvc::state *n = read_node(app, path);
    if (!n)
      return false;
    const std::size_t count = n->numChildren();
    if (count == 0)
      return false;
    if (field.empty() || count > 1)
      return true;
    return read_node(app, under(path, field)) == nullptr; // its one child is not the label field
  } catch (...) {
    return false;
  }
}

} // namespace

EventValues tree_node_fields(const std::string &bind, const std::string &key) {
  EventValues f;
  const std::size_t dot = key.rfind(cvc::state::SEPARATOR[0]);
  const std::int64_t depth =
      key.empty() ? -1 : static_cast<std::int64_t>(std::count(key.begin(), key.end(), '.'));
  f.emplace_back("key", se::value_t(key));
  f.emplace_back("path", se::value_t(key.empty() ? std::string() : named_path(bind, key)));
  f.emplace_back("name", se::value_t(dot == std::string::npos ? key : key.substr(dot + 1)));
  f.emplace_back("depth", se::value_t(depth));
  return f;
}

// The default tree: each node a button of its indent, its mark ("[+] " closed, "[-] " open, four
// spaces for a leaf) and its text, drawn chosen while it is selected. A click selects it; on a
// branch already selected it opens or closes it instead.
TreeEvent Backend::tree(const char *label, const char *id, const TreeView &view) {
  (void)id;
  TreeEvent e;
  if (label && *label)
    text_line(label);
  for (std::size_t i = 0; i < view.nodes.size(); ++i) {
    const TreeNodeView &n = view.nodes[i];
    push_id(n.id.c_str());
    std::string line(static_cast<std::size_t>(std::max(0, n.depth)) * 2, ' ');
    line += n.branch ? (n.open ? "[-] " : "[+] ") : "    ";
    line += n.label;
    ButtonLook look;
    look.selected = n.selected;
    if (button_with(line.c_str(), look)) {
      if (n.branch && (n.selected || !view.select))
        e.toggled = static_cast<int>(i);
      else
        e.clicked = static_cast<int>(i);
    }
    pop_id();
  }
  if (view.nodes.empty() && !view.empty.empty())
    text_line(view.empty.c_str());
  return e;
}

void emit_tree(TreeContext &ctx, const Widget &w) {
  if (!w.tree)
    return;
  const TreeSpec &spec = *w.tree;
  const SelectMode mode = spec.select.mode;
  std::vector<std::string> open_keys = selection_keys(read_string(ctx.app, ctx.expanded_path));
  const std::unordered_set<std::string> open(open_keys.begin(), open_keys.end());
  std::vector<std::string> sel = selection_keys(read_string(ctx.app, ctx.selection_path));
  const std::unordered_set<std::string> selected(sel.begin(), sel.end());

  TreeView view;
  view.select = mode != SelectMode::None;
  view.multi = mode == SelectMode::Multi;
  view.rows = spec.rows;
  view.empty = spec.empty;
  // Depth first, each node's children after it, without recursing: a stack of the nodes still to
  // list, the next one on top. Only an open node's children are listed; a closed one's are only
  // counted, to know whether it opens.
  struct Pending {
    std::string key;
    int depth;
  };
  std::vector<Pending> todo;
  {
    std::vector<std::string> top = node_children(ctx.app, ctx.root, spec.field, ctx.warn_once);
    for (auto it = top.rbegin(); it != top.rend(); ++it)
      todo.push_back({*it, 0});
  }
  bool capped = false;
  while (!todo.empty()) {
    if (view.nodes.size() >= kMaxTreeNodes) {
      capped = true;
      break;
    }
    Pending p = std::move(todo.back());
    todo.pop_back();
    const std::string path = under(ctx.root, p.key);
    TreeNodeView n;
    n.id = p.key;
    n.depth = p.depth;
    const std::size_t dot = p.key.rfind(cvc::state::SEPARATOR[0]);
    n.label = dot == std::string::npos ? p.key : p.key.substr(dot + 1);
    if (!spec.field.empty()) {
      const std::string text = read_string(ctx.app, under(path, spec.field));
      if (!text.empty())
        n.label = text;
    }
    const bool deeper = spec.depth <= 0 || p.depth + 1 < spec.depth;
    n.open = deeper && open.count(p.key) != 0;
    if (n.open) {
      std::vector<std::string> kids = node_children(ctx.app, path, spec.field, ctx.warn_once);
      n.branch = !kids.empty();
      for (auto it = kids.rbegin(); it != kids.rend(); ++it)
        todo.push_back({under(p.key, *it), p.depth + 1});
    } else {
      n.branch = deeper && has_node_children(ctx.app, path, spec.field);
    }
    n.open = n.open && n.branch;
    n.selected = selected.count(p.key) != 0;
    view.nodes.push_back(std::move(n));
  }
  if (capped)
    ctx.warn_once("ari: tree '" + ctx.id + "' shows its first " + std::to_string(kMaxTreeNodes) +
                  " nodes — close some to see the rest");

  const TreeEvent e = ctx.backend.tree(w.label.c_str(), ctx.id.c_str(), view);
  const int count = static_cast<int>(view.nodes.size());
  const auto valid = [count](int i) { return i >= 0 && i < count; };
  const auto fields = [&](int i) {
    return tree_node_fields(ctx.bind, view.nodes[static_cast<std::size_t>(i)].id);
  };

  // Open or close a node: its key in or out of the open set. Opening one runs on_expand, which may
  // fill in its children before the next frame lists them.
  if (valid(e.toggled) && view.nodes[static_cast<std::size_t>(e.toggled)].branch) {
    const TreeNodeView &n = view.nodes[static_cast<std::size_t>(e.toggled)];
    if (n.open)
      open_keys.erase(std::remove(open_keys.begin(), open_keys.end(), n.id), open_keys.end());
    else
      open_keys.push_back(n.id);
    write<std::string>(ctx.app, ctx.expanded_path, selection_text(open_keys));
    if (!n.open && !spec.on_expand.empty())
      ctx.fire(spec.on_expand, fields(e.toggled));
  }

  std::vector<std::string> order;
  order.reserve(view.nodes.size());
  for (const TreeNodeView &n : view.nodes)
    order.push_back(n.id);
  int acted = -1;
  bool changed = false;
  if (valid(e.clicked)) {
    changed = selection_click(mode, order, e.clicked, e.ctrl, e.shift, sel, ctx.anchor);
    acted = e.clicked;
  }
  // A menu asked for on a node that is not selected selects it alone first, so the menu acts on
  // what is selected.
  if (valid(e.context)) {
    if (!view.nodes[static_cast<std::size_t>(e.context)].selected && !changed) {
      changed = selection_click(mode, order, e.context, false, false, sel, ctx.anchor);
      acted = e.context;
    }
    ctx.menu_node = fields(e.context);
  } else if (!sel.empty()) {
    ctx.menu_node = tree_node_fields(ctx.bind, sel.front());
  } else {
    ctx.menu_node = tree_node_fields(ctx.bind, std::string());
  }
  if (changed) {
    write<std::string>(ctx.app, ctx.selection_path, selection_text(sel));
    if (!spec.select.on_select.empty())
      ctx.fire(spec.select.on_select, fields(acted));
  }
  if (valid(e.activated) && !spec.select.on_activate.empty())
    ctx.fire(spec.select.on_activate, fields(e.activated));
}

} // namespace ariadne
} // namespace cvc
