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
#include <cvc/state/state_exec/process_snapshot.h> // encode_state_entries
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cvc::ariadne {

namespace se = cvc::state_exec;

std::string encode_move_snapshot(cvc::state &node, const std::vector<std::string> &skip) {
  return se::encode_state_entries(node, skip);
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
  se::decode_state_entries(bytes, into, "a move's snapshot");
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
