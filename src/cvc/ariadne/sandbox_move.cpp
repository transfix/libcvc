/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_move.cpp — moving a running application out (docs/roadmap/ARIADNE_SHELL_SH17.md 4.14,
// SH17f): the snapshot's bytes and the moved-away pids' forwarder. The move itself is the
// Runtime's (ariadne.cpp) and the sandbox process's (sandbox_programs.cpp).

#include <algorithm>
#include <cvc/ariadne/sandbox.h> // kSandboxStateNodes
#include <cvc/ariadne/sandbox_move.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cvc::ariadne {

namespace se = cvc::state_exec;

namespace {

// The data type a host object's node names (the codec writes it beside the payload), if any.
std::string data_type_of(cvc::state &holder) {
  try {
    if (cvc::state *t = holder.findDescendant("__data_type__"))
      return t->value();
  } catch (const std::exception &) {
  }
  return std::string();
}

} // namespace

std::string encode_move_snapshot(cvc::state &node, const std::vector<std::string> &skip) {
  std::vector<se::value_t> entries;
  // Pre-order, each entry [parent index, name, value]; the root is entry 0, its parent -1.
  struct Item {
    cvc::state *node;
    std::int64_t parent;
    std::string name;
  };
  std::vector<Item> todo{{&node, -1, std::string()}};
  while (!todo.empty()) {
    Item it = std::move(todo.back());
    todo.pop_back();
    if (!it.node->data().empty()) {
      const std::string type = data_type_of(*it.node);
      throw std::runtime_error("it holds a host object" +
                               (type.empty() ? std::string() : " (" + type + ")") +
                               ", which cannot cross to another process");
    }
    const std::int64_t index = static_cast<std::int64_t>(entries.size());
    entries.push_back(se::make_list(
        {se::value_t(it.parent), se::value_t(it.name), se::value_t(it.node->value())}));
    const std::vector<std::string> kids = it.node->childNames();
    for (auto k = kids.rbegin(); k != kids.rend(); ++k) // the stack pops them in order
      if (index == 0 && std::find(skip.begin(), skip.end(), *k) != skip.end())
        continue;
      else if (cvc::state *child = it.node->findDescendant(*k))
        todo.push_back({child, index, *k});
  }
  return se::encode_cbor(se::make_list(std::move(entries)));
}

std::string move_state_refusal(cvc::state &top, const std::vector<std::string> &skip) {
  std::size_t nodes = 0;
  std::vector<cvc::state *> todo{&top};
  while (!todo.empty()) {
    cvc::state *n = todo.back();
    todo.pop_back();
    if (++nodes > kSandboxStateNodes)
      return "its state is past " + std::to_string(kSandboxStateNodes) + " nodes";
    if (!n->data().empty())
      return "it keeps data at " + n->fullName() +
             " (state-data-set's), which a move does not carry yet";
    for (const std::string &c : n->childNames())
      if (n == &top && std::find(skip.begin(), skip.end(), c) != skip.end())
        continue;
      else if (cvc::state *child = n->findDescendant(c); child && !child->isLink())
        todo.push_back(child);
  }
  return std::string();
}

void decode_move_snapshot(const std::string &bytes, cvc::state &into) {
  se::value_t all;
  try {
    all = se::decode_cbor(bytes);
  } catch (const std::invalid_argument &e) {
    throw std::runtime_error(std::string("a move's snapshot that is not CBOR: ") + e.what());
  }
  const auto *list = std::get_if<se::list_ptr>(&all.v);
  if (!list || !*list || (*list)->empty())
    throw std::runtime_error("a move's snapshot that is not a list of entries");
  std::vector<cvc::state *> nodes;
  nodes.reserve((*list)->size());
  for (const se::value_t &e : **list) {
    const auto *entry = std::get_if<se::list_ptr>(&e.v);
    if (!entry || !*entry || (*entry)->size() != 3)
      throw std::runtime_error("a move's snapshot with an entry that is not [parent, name, value]");
    const auto *parent = std::get_if<std::int64_t>(&(**entry)[0].v);
    const auto *name = std::get_if<std::string>(&(**entry)[1].v);
    const auto *value = std::get_if<std::string>(&(**entry)[2].v);
    if (!parent || !name || !value)
      throw std::runtime_error("a move's snapshot with an entry of the wrong types");
    cvc::state *n = nullptr;
    if (nodes.empty()) {
      if (*parent != -1)
        throw std::runtime_error("a move's snapshot whose first entry is not its root");
      n = &into;
    } else {
      if (*parent < 0 || static_cast<std::size_t>(*parent) >= nodes.size() || name->empty() ||
          name->find(cvc::state::SEPARATOR[0]) != std::string::npos)
        throw std::runtime_error("a move's snapshot with an entry out of place");
      n = &(*nodes[static_cast<std::size_t>(*parent)])(*name);
    }
    if (!value->empty())
      n->value(*value);
    nodes.push_back(n);
  }
}

namespace {

// Each app's moved places, and the forwarder installed once on its router: shared with that
// forwarder, which the router may call on any thread.
struct MovedPlaces {
  std::mutex m;
  std::map<std::string, MovedPlaceFn> places;
};

struct MovedPlacesSlot {
  static constexpr const char *app_slot = "cvc.ariadne.moved_places";
  std::shared_ptr<MovedPlaces> places = std::make_shared<MovedPlaces>();
  bool installed = false;
};

} // namespace

void set_moved_place(cvc::app &app, const std::string &place, MovedPlaceFn to) {
  MovedPlacesSlot &slot = app.slot<MovedPlacesSlot>();
  {
    std::lock_guard<std::mutex> lock(slot.places->m);
    slot.places->places[place] = std::move(to);
  }
  if (slot.installed)
    return;
  slot.installed = true;
  app.exec_router().set_moved_away_forwarder(
      [places = slot.places](const se::directory_entry &e, const se::control_cmd &c) {
        if (!e.moved)
          return false;
        MovedPlaceFn to;
        {
          std::lock_guard<std::mutex> lock(places->m);
          const auto it = places->places.find(e.moved->place);
          if (it == places->places.end())
            return false;
          to = it->second;
        }
        return to && to(e.moved->pid, c);
      });
}

void forget_moved_place(cvc::app &app, const std::string &place) {
  MovedPlacesSlot &slot = app.slot<MovedPlacesSlot>();
  {
    std::lock_guard<std::mutex> lock(slot.places->m);
    if (slot.places->places.erase(place) == 0)
      return;
  }
  app.exec_router().directory().forget_moved_away_to(place);
}

} // namespace cvc::ariadne
