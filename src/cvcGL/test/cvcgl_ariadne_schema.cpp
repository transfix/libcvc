/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/ARIADNE.md §14.5: every scene node type cvcGL registers has its entry in the .ari schema
// (n_<type>, which node_typed dispatches to), and so does the custom widget type its basics
// bundle registers (labeled, w_<type>): a new type without one fails here, as a new loader key
// without its entry fails ariadne_schema_test. Headless: nothing here opens a window or a GL
// context.

#include <cstdio>
#include <cvc/ariadne/loader.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/bundles.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <string>
#include <vector>

namespace {
int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok)
    ++failures;
}

// Whether the schema text has the definition `name` (a key of $defs, written "name": {).
bool has_def(const std::string &schema, const std::string &name) {
  return schema.find("\"" + name + "\": {") != std::string::npos;
}
} // namespace

int main() {
  cvc::app app;
  cvc::gl::ariadne::register_gl_basics(app); // the node types, and the labeled widget
  cvc::gl::ariadne::register_streaming(app); // type: stream
  const std::string schema = cvc::ariadne::ari_schema_json();
  const std::vector<std::string> types = cvc::gl::ariadne::scene_node_types(app);
  chk(types.size() >= 15, "cvcGL registered its node types (" + std::to_string(types.size()) + ")");
  for (const std::string &t : types)
    chk(has_def(schema, "n_" + t), "node type " + t + " has its schema entry n_" + t);
  chk(has_def(schema, "w_labeled"), "widget type labeled has its schema entry w_labeled");
  if (failures)
    std::printf("%d failed: a node or widget type without its entry in "
                "src/cvc/ariadne/schema/ari.v1.schema.json (docs/ARIADNE.md §14.5)\n",
                failures);
  return failures ? 1 : 0;
}
