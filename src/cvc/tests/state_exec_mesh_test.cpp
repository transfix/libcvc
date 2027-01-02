/// @file state_exec_mesh_test.cpp
/// @brief Meshes as values of the DSL (mesh_value.h, phase V2): views of a mesh's arrays, read and
/// written in place with copy-on-write an array at a time, the mesh.* functions, and what a mesh
/// counts for, in both evaluators; and what each crossing (the state tree, an async call, a
/// message, a snapshot, a move between groups) makes of a mesh and of a view of one.

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/mesh_value.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::state_exec;
using namespace std::chrono_literals;

namespace {

using geom = cvc::geometry;
using mesh_ptr = std::shared_ptr<const geom>;

const data_object_ptr &object_of(const value_t &v) { return std::get<data_object_ptr>(v.v); }

mesh_ptr held_by(const value_t &v) { return boost::any_cast<mesh_ptr>(object_of(v)->payload); }

// Two triangles on the unit square in z = 0, colored per point, points[i] = ((i & 1), (i >> 1), 0).
std::shared_ptr<geom> a_square(cvc::app &app) {
  auto g = std::make_shared<geom>(app);
  for (int i = 0; i < 4; ++i) {
    g->points().push_back(geom::point_t{{double(i & 1), double(i >> 1), 0.0}});
    g->colors().push_back(geom::color_t{{0.25 * i, 0.5, 1.0}});
  }
  g->tris().push_back(geom::tri_t{{0, 1, 3}});
  g->tris().push_back(geom::tri_t{{0, 3, 2}});
  return g;
}

class MeshValueTest : public ::testing::TestWithParam<bool> {
protected:
  cvc::app app;
  scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    ictx.sched = &sched;
    ictx.root = &root();
    ictx.tracker = &tracker;
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  cvc::state &root() { return cvc::state::instance(app); }

  value_t eval(const value_t &program) {
    if (GetParam()) {
      stackless_evaluator ev(env);
      return ev.evaluate(program, env);
    }
    evaluator ev(env);
    return ev.evaluate(program, env);
  }
  value_t run(const std::string &script) { return eval(parse(script)); }
  // `script`, a clew program: its last line's value.
  std::string clew(const std::string &script) {
    parse_options opts;
    opts.dialect = text_dialect::clew;
    value_t last;
    for (const value_t &form : parse_all(script, opts))
      last = eval(form);
    return to_string(last);
  }
  std::string text_of(const std::string &script) { return to_string(run(script)); }
  // "Class: message" of what `script` throws, or "no error".
  std::string error_of(const std::string &script) {
    try {
      run(script);
    } catch (const dsl_exception &e) {
      return e.what();
    } catch (const dsl_error &e) {
      return e.class_name() + ": " + e.what();
    } catch (const std::exception &e) {
      return std::string("?: ") + e.what();
    }
    return "no error";
  }

  // Parks a_square at `path`.
  mesh_ptr park(const std::string &path) {
    mesh_ptr held = a_square(app);
    root()(path).data(boost::any(held));
    return held;
  }
  // The mesh the program's variable `name` holds.
  mesh_ptr held(const std::string &name) { return held_by(*env->lookup(name)); }
};

INSTANTIATE_TEST_SUITE_P(BothEvaluators, MeshValueTest, ::testing::Bool(),
                         [](const auto &info) { return info.param ? "stackless" : "recursive"; });

#define EXPECT_ERROR(script, cls, phrase)                                                          \
  do {                                                                                             \
    const std::string got = error_of(script);                                                      \
    EXPECT_EQ(got.rfind(std::string(cls) + ":", 0), 0u) << (script) << " => " << got;              \
    EXPECT_NE(got.find(phrase), std::string::npos) << (script) << " => " << got;                   \
  } while (0)

} // namespace

// --- m["points"][i] ----------------------------------------------------------------------------

TEST_P(MeshValueTest, AnArrayIsReadThroughAView) {
  park("m");
  run("(begin (set m (state-data-get \"m\")) (set p m[\"points\"]))");
  EXPECT_EQ(text_of("(list (type-of m) (type-of p) (length p) (length m[\"tris\"]))"),
            "(\"mesh\" \"mesh-view\" 4 2)");
  EXPECT_EQ(text_of("p"), "#<mesh-view points 4>");
  EXPECT_EQ(text_of("(list p[3] p[3, 1] p[3][0] m[\"points\"][1] m[\"points\", 1, 0])"),
            "((1 1 0) 1 1 (1 0 0) 1)")
      << "chained and grouped indices are the same";
  EXPECT_EQ(text_of("(list m[\"tris\"][1] m[\"tris\"][1, 1] m[\"colors\"][1, 0])"),
            "((0 3 2) 3 0.25)");
  EXPECT_EQ(text_of("(list (type-of p[0, 0]) (type-of m[\"tris\"][0, 0]) (type-of p[0]))"),
            "(\"float\" \"int\" \"list\")");
  EXPECT_EQ(text_of("(list (length m[\"normals\"]) (length m[\"materials\"]))"), "(0 0)");
  EXPECT_EQ(text_of("(at (dict \"m\" (list m)) \"m\" 0 \"points\" 2 1)"), "1")
      << "inside other containers";
  EXPECT_EQ(text_of("(list (= m[\"points\"] p) (= m[\"points\"] m[\"colors\"]) "
                    "(= p (at (mesh.copy m) \"points\")))"),
            "(#t #f #f)")
      << "two views are equal when they are of one array of one mesh";
}

TEST_P(MeshValueTest, APointReadIsACopy) {
  park("m");
  EXPECT_EQ(text_of("(begin (set m (state-data-get \"m\")) (set q m[\"points\"][3]) "
                    "(<- q[0] 9) (list q m[\"points\"][3]))"),
            "((9 1 0) (1 1 0))");
}

TEST_P(MeshValueTest, AnEntryIsWrittenInPlace) {
  park("m");
  run("(begin (set m (state-data-get \"m\")) (set w m) (set p m[\"points\"]))");
  EXPECT_EQ(text_of("(<- m[\"points\"][0] (list 5 6.5 7))"), "(5 6.5 7)") << "<- gives the value";
  EXPECT_EQ(text_of("(list p[0] w[\"points\"][0])"), "((5 6.5 7) (5 6.5 7))")
      << "a view and an alias show the write";
  EXPECT_EQ(text_of("(begin (<- m[\"points\"][0, 0] 1.5) (<- p[0][1] 2) (<- p[0, 2] 3) p[0])"),
            "(1.5 2 3)");
  EXPECT_EQ(text_of("(begin (<- m[\"tris\"][0] (list 3 2 1)) (<- m[\"tris\"][1, 0] 1) "
                    "(list m[\"tris\"][0] m[\"tris\"][1]))"),
            "((3 2 1) (1 3 2))");
  EXPECT_EQ(text_of("(list p[0, 0]++ ++p[0, 0] p[0, 0]-- p[0, 0])"), "(1.5 3.5 3.5 2.5)");
  EXPECT_EQ(text_of("(list ++m[\"tris\"][0, 2] m[\"tris\"][0])"), "(2 (3 2 2))");
  // Chained brackets are one place, so they reach the mesh and not a copy of its point.
  EXPECT_EQ(text_of("(begin (<- m[\"points\"][1][2] 8) p[1][2]++ (<- ms (list m)) "
                    "(<- ms[0][\"points\"][1][0] 4) m[\"points\"][1])"),
            "(4 0 9)");
  EXPECT_EQ(text_of("(begin (defun lift (view i) (<- view[i, 2] 4)) (lift p 3) m[\"points\"][3])"),
            "(1 1 4)");
}

TEST_P(MeshValueTest, EveryArrayReadsAndTakesItsOwnEntries) {
  run("(begin (set m (mesh.new)) (mesh.add m \"points\" (list 0 0 0)) "
      "(mesh.add m \"points\" (list 1 0 0)))");
  struct array_case {
    const char *name, *entry, *text;
  };
  const array_case cases[] = {
      {"points", "(list 1 2 3)", "(1 2 3)"},
      {"normals", "(list 0 0 1.5)", "(0 0 1.5)"},
      {"colors", "(list 0.5 0 1)", "(0.5 0 1)"},
      {"tangents", "(list 1 0 0 -1)", "(1 0 0 -1)"},
      {"uvs", "(list 0.25 1)", "(0.25 1)"},
      {"curvatures", "(list 0.5 -0.5)", "(0.5 -0.5)"},
      {"functions", "2.5", "2.5"},
      {"boundary", "#t", "#t"},
      {"lines", "(list 0 1)", "(0 1)"},
      {"tris", "(list 0 1 1)", "(0 1 1)"},
      {"quads", "(list 0 1 1 0)", "(0 1 1 0)"},
      {"tets", "(list 0 1 0 1)", "(0 1 0 1)"},
      {"hexs", "(list 0 1 0 1 0 1 0 1)", "(0 1 0 1 0 1 0 1)"},
      {"materials", "65535", "65535"},
  };
  for (const array_case &c : cases) {
    const std::string view = std::string("m[\"") + c.name + "\"]";
    const std::string before = text_of("(length " + view + ")");
    EXPECT_EQ(text_of(std::string("(mesh.add m \"") + c.name + "\" " + c.entry + ")"), before)
        << "gives the new entry's index";
    EXPECT_EQ(text_of(view + "[" + before + "]"), c.text) << c.name;
    EXPECT_EQ(text_of("(begin (<- " + view + "[" + before + "] " + c.entry + ") " + view + "[" +
                      before + "])"),
              c.text)
        << c.name;
    EXPECT_EQ(text_of(std::string("(mesh.count m \"") + c.name + "\")"),
              text_of("(length " + view + ")"));
    EXPECT_ERROR("(<- " + view + "[0] \"1\")", "ValueError", std::string("\"") + c.name + "\" ");
    EXPECT_ERROR("(<- " + view + "[0] nil)", "ValueError", "not nil");
  }
  EXPECT_EQ(text_of("m"), "#<mesh 3 points 1 line 1 tri 1 quad 1 tet 1 hex>");
}

TEST_P(MeshValueTest, AnIndexNamesAnArrayAnEntryAndANumber) {
  park("m");
  run("(set m (state-data-get \"m\"))");
  for (const char *at : {"m[\"verts\"]", "m[\"verts\"][0]", "(<- m[\"verts\"][0] 1)",
                         "(mesh.count m \"verts\")", "(mesh.add m \"verts\" 1)"})
    EXPECT_ERROR(at, "ValueError",
                 "a mesh's array is points, normals, colors, tangents, uvs, curvatures, functions, "
                 "boundary, lines, tris, quads, tets, hexs or materials, not \"verts\"");
  for (const char *at : {"m[0]", "m[0, 1]", "m[nil]", "(<- m[0] 1)"})
    EXPECT_ERROR(at, "TypeError", "a mesh is indexed by the name of one of its arrays");
  for (const char *at : {"m[\"points\"][4]", "m[\"points\"][-1]", "m[\"points\"][4, 0]",
                         "(<- m[\"points\"][4] (list 0 0 0))", "(<- m[\"points\"][4, 0] 0)",
                         "m[\"points\"][4, 0]++", "m[\"normals\"][0]"})
    EXPECT_ERROR(at, "IndexError", "no entry");
  for (const char *at : {"m[\"points\"][0, 3]", "m[\"points\"][0, -1]",
                         "(<- m[\"points\"][0, 3] 1)", "m[\"tris\"][0, 3]"})
    EXPECT_ERROR(at, "IndexError", "has 3 numbers, and no number");
  for (const char *at : {"m[\"points\"][0.0]", "m[\"points\"][\"0\"]", "m[\"points\"][0, nil]",
                         "(<- m[\"points\"][0.0] (list 0 0 0))"})
    EXPECT_ERROR(at, "TypeError", "takes an int index");
  EXPECT_ERROR("m[\"points\"][0, 0, 0]", "TypeError", "takes one or two indices, got 3");
  EXPECT_ERROR("(begin (mesh.fill m \"functions\" 1) m[\"functions\"][0, 0])", "TypeError",
               "takes one index, got 2");
  EXPECT_ERROR("m[\"points\"]++", "TypeError", "is an array, not a number");
  EXPECT_ERROR("m[\"points\"][0]++", "TypeError", "not a number");
}

TEST_P(MeshValueTest, AnElementNamesPointsTheMeshHas) {
  park("m");
  run("(set m (state-data-get \"m\"))");
  for (const char *bad :
       {"(<- m[\"tris\"][0] (list 0 1 4))", "(<- m[\"tris\"][0, 0] -1)", "(<- m[\"tris\"][0, 0] 4)",
        "(mesh.add m \"lines\" (list 0 4))", "(<- m[\"quads\"] (list (list 0 1 2 4)))"})
    EXPECT_ERROR(bad, "ValueError", "which a mesh of 4 points hasn't got");
  for (const char *bad : {"(<- m[\"tris\"][0] (list 0 1))", "(<- m[\"tris\"][0] (list 0 1 2 3))",
                          "(<- m[\"tris\"][0] 1)"})
    EXPECT_ERROR(bad, "ValueError", "\"tris\" takes a list of 3 points' indices, not ");
  EXPECT_ERROR("(<- m[\"tris\"][0] (list 0 1 2.0))", "ValueError",
               "\"tris\" takes the index of a point, an int, not the float 2");
  EXPECT_ERROR("(++ (at m \"tris\" 0 2) )", "ValueError", "names point 4");
  EXPECT_EQ(text_of("m[\"tris\"][0]"), "(0 1 3)") << "nothing was written";
  // What a host made isn't checked when it is read.
  auto bad = a_square(app);
  bad->tris()[0] = geom::tri_t{{0, 1, std::numeric_limits<std::uint64_t>::max()}};
  bad->tris()[1] = geom::tri_t{{0, 1, 77}};
  root()("bad").data(boost::any(mesh_ptr(bad)));
  run("(set bad (state-data-get \"bad\"))");
  EXPECT_EQ(text_of("bad[\"tris\"][1]"), "(0 1 77)");
  EXPECT_ERROR("bad[\"tris\"][0]", "ValueError",
               "vertex 18446744073709551615 is past the largest int");
  EXPECT_EQ(text_of("(begin (mesh.compute-normals bad) (length bad[\"normals\"]))"), "4")
      << "and such an element is passed over";
}

TEST_P(MeshValueTest, AFloatTakesNumbersOnly) {
  park("m");
  run("(set m (state-data-get \"m\"))");
  EXPECT_EQ(text_of("(begin (<- m[\"points\"][0, 0] 0.1) m[\"points\"][0, 0])"), "0.1");
  for (const char *bad : {"\"1.5\"", "#t", "nil", "(list 1)"})
    EXPECT_ERROR(std::string("(<- m[\"points\"][0, 0] ") + bad + ")", "ValueError",
                 "\"points\" takes an int or a float, not ");
  EXPECT_ERROR("(<- m[\"points\"][0] (list 1 2))", "ValueError",
               "\"points\" takes a list of 3 numbers, not one of 2");
  EXPECT_ERROR("(<- m[\"points\"][0] (list 1 2 \"3\"))", "ValueError", "not a string");
  run("(begin (mesh.fill m \"materials\" 1) (mesh.fill m \"boundary\" #f))");
  for (const char *bad : {"-1", "65536", "1.0"})
    EXPECT_ERROR(std::string("(<- m[\"materials\"][0] ") + bad + ")", "ValueError",
                 "\"materials\" takes an int from 0 to 65535, not ");
  EXPECT_ERROR("(<- m[\"boundary\"][0] 1)", "ValueError", "\"boundary\" takes a bool, not 1");
}

// --- a whole array -----------------------------------------------------------------------------

TEST_P(MeshValueTest, AListReplacesAnArray) {
  const mesh_ptr parked = park("m");
  run("(begin (set m (state-data-get \"m\")) (set c m[\"colors\"]))");
  EXPECT_EQ(text_of("(<- m[\"colors\"] (list (list 1 0 0) (list 0 1 0)))"), "((1 0 0) (0 1 0))");
  EXPECT_EQ(text_of("(list (length c) c[1])"), "(2 (0 1 0))") << "a view shows it";
  EXPECT_EQ(text_of("(begin (<- m[\"colors\"] (list)) (length m[\"colors\"]))"), "0");
  EXPECT_EQ(parked->const_colors().size(), 4u);
  EXPECT_EQ(text_of("(begin (<- m[\"tris\"] (list (list 1 2 3))) m)"), "#<mesh 4 points 1 tri>");
  EXPECT_ERROR("(<- m[\"colors\"] 1)", "ValueError", "\"colors\" takes a list of its entries");
  EXPECT_ERROR("(<- m[\"colors\"] m[\"points\"])", "ValueError", "not a mesh-view");
  EXPECT_ERROR("(<- m[\"points\"] (list (list 0 0 0) (list 1 0 0) (list 2 0 0) 1))", "ValueError",
               "a list of 3 numbers");
  EXPECT_EQ(text_of("(length m[\"points\"])"), "4") << "nothing was written";
}

TEST_P(MeshValueTest, PointsOutlastTheElementsThatNameThem) {
  park("m");
  run("(set m (state-data-get \"m\"))");
  EXPECT_ERROR("(<- m[\"points\"] (list (list 0 0 0)))", "ValueError",
               "\"points\" can't get shorter (4 to 1) until they are empty");
  EXPECT_EQ(text_of("(begin (<- m[\"points\"] (list (list 0 0 0) (list 1 0 0) (list 0 1 0) "
                    "(list 1 1 0) (list 2 2 2))) (length m[\"points\"]))"),
            "5");
  EXPECT_EQ(text_of("(begin (<- m[\"tris\"] (list)) (<- m[\"points\"] (list (list 7 7 7))) m)"),
            "#<mesh 1 point>");
}

// --- in place, with copy-on-write (DV1) --------------------------------------------------------

TEST_P(MeshValueTest, AWriteCopiesOnlyTheArrayItChanges) {
  const mesh_ptr parked = park("m");
  run("(begin (set m (state-data-get \"m\")) (set again (state-data-get \"m\")))");
  EXPECT_EQ(held("m"), parked) << "shared, not copied";
  EXPECT_EQ(text_of("(begin (<- m[\"points\"][0, 0] 99) "
                    "(list m[\"points\"][0, 0] again[\"points\"][0, 0]))"),
            "(99 0)");
  EXPECT_EQ(parked->const_points()[0][0], 0.0);
  EXPECT_EQ(boost::any_cast<mesh_ptr>(root()("m").data()), parked);
  const mesh_ptr mine = held("m");
  EXPECT_NE(mine, parked);
  EXPECT_NE(mine->points_ptr(), parked->points_ptr());
  EXPECT_EQ(mine->colors_ptr(), parked->colors_ptr()) << "another array stays shared";
  EXPECT_EQ(&mine->const_tris(), &parked->const_tris());
}

TEST_P(MeshValueTest, TheCopyIsMadeOnce) {
  park("m");
  run("(begin (set m (state-data-get \"m\")) (<- m[\"points\"][0, 0] 1))");
  const geom *shell = held("m").get();
  const auto *points = &held("m")->const_points();
  run("(begin (<- m[\"points\"][1, 0] 2) (<- m[\"points\"][2] (list 1 1 1)) "
      "(<- m[\"colors\"][0, 0] 1))");
  EXPECT_EQ(held("m").get(), shell);
  EXPECT_EQ(&held("m")->const_points(), points) << "later writes go in place";
  // A copy shares every array until one of the two writes it.
  EXPECT_EQ(text_of("(begin (set n (mesh.copy m)) (<- n[\"points\"][0, 0] 5) "
                    "(<- m[\"colors\"][0, 0] 0.5) (list m[\"points\"][0, 0] n[\"points\"][0, 0] "
                    "m[\"colors\"][0, 0] n[\"colors\"][0, 0]))"),
            "(1 5 0.5 1)");
  EXPECT_EQ(&held("m")->const_tris(), &held("n")->const_tris());
}

TEST_P(MeshValueTest, AFailedWriteCopiesNothing) {
  const mesh_ptr parked = park("m");
  run("(set m (state-data-get \"m\"))");
  EXPECT_ERROR("(<- m[\"points\"][0, 0] \"x\")", "ValueError", "not a string");
  EXPECT_ERROR("(<- m[\"points\"][9, 0] 1)", "IndexError", "no entry 9");
  EXPECT_ERROR("(<- m[\"tris\"][0, 0] 9)", "ValueError", "names point 9");
  EXPECT_ERROR("(mesh.add m \"tris\" (list 0 1 9))", "ValueError", "names point 9");
  EXPECT_ERROR("(mesh.fill m \"colors\" 1)", "ValueError", "a list of 3 numbers");
  EXPECT_EQ(held("m"), parked);
}

TEST_P(MeshValueTest, AStoredMeshIsTheProgramsOnlyUntilItIsStored) {
  park("m");
  run("(begin (set m (state-data-get \"m\")) (<- m[\"points\"][0, 0] 1) (state-data-set \"n\" m) "
      "(state-data-set \"both\" (list m m[\"points\"])) (<- m[\"points\"][0, 0] 2))");
  EXPECT_EQ(text_of("(list m[\"points\"][0, 0] (at (state-data-get \"n\") \"points\" 0 0))"),
            "(2 1)");
  EXPECT_EQ(text_of("(begin (set b (state-data-get \"both\")) (<- b[1, 0, 0] 5) "
                    "(list b[0, \"points\", 0, 0] "
                    "(at (state-data-get \"both\") 0 \"points\" 0 0)))"),
            "(5 1)")
      << "a view read back is of the mesh beside it, apart from the stored one";
  EXPECT_EQ(text_of("(begin (state-data-set \"p\" m[\"points\"]) (set p (state-data-get \"p\")) "
                    "(<- p[0, 0] 8) (list (type-of p) p[0, 0] m[\"points\"][0, 0] "
                    "(at (state-data-get \"p\") 0 0)))"),
            "(\"mesh-view\" 8 2 2)")
      << "a view stored alone keeps a mesh of its own";
}

// --- the mesh.* functions ----------------------------------------------------------------------

TEST_P(MeshValueTest, AMeshIsBuiltFromNothing) {
  EXPECT_EQ(clew("m <- (mesh.new)\n"
                 "for y (collections.range 2)\n"
                 "  for x (collections.range 3)\n"
                 "    mesh.add m \"points\" (list x y 0)\n"
                 "for i (collections.range 2)\n"
                 "  mesh.add m \"tris\" (list i {i + 1} {i + 3})\n"
                 "  mesh.add m \"tris\" (list {i + 1} {i + 4} {i + 3})\n"
                 "mesh.compute-normals m\n"
                 "list m (length m[\"normals\"]) m[\"normals\"][4] m[\"tris\"][3]\n"),
            "(#<mesh 6 points 4 tris> 6 (0 0 1) (2 5 4))");
  EXPECT_ERROR("(mesh.new 1)", "TypeError", "mesh.new: expected 0 arguments, got 1");
}

TEST_P(MeshValueTest, AddGrowsAnArrayInPlace) {
  run("(begin (set m (mesh.new)) (for i (collections.range 1000) (mesh.add m \"points\" (list i 0 "
      "0))))");
  EXPECT_EQ(text_of("(list (length m[\"points\"]) m[\"points\"][999, 0] m[\"points\"][0, 0])"),
            "(1000 999 0)");
  const auto &points = held("m")->const_points();
  EXPECT_GE(points.capacity(), 1000u);
  EXPECT_LE(points.capacity(), 2048u);
  EXPECT_ERROR("(mesh.add m \"points\")", "TypeError", "mesh.add: expected 3 arguments, got 2");
  EXPECT_ERROR("(mesh.add m[\"points\"] \"points\" (list 0 0 0))", "TypeError",
               "expected a mesh, got mesh-view");
}

TEST_P(MeshValueTest, FillGivesEachPointOrFaceOne) {
  const mesh_ptr parked = park("m");
  run("(set m (state-data-get \"m\"))");
  EXPECT_EQ(text_of("(begin (mesh.fill m \"colors\" (list 1 0 0)) (mesh.fill m \"functions\" 2) "
                    "(mesh.fill m \"materials\" 3) (mesh.fill m \"boundary\" #t) "
                    "(list (length m[\"colors\"]) m[\"colors\"][3] (length m[\"functions\"]) "
                    "m[\"functions\"][3] (length m[\"materials\"]) m[\"materials\"][1] "
                    "(length m[\"boundary\"]) m[\"boundary\"][2]))"),
            "(4 (1 0 0) 4 2 2 3 4 #t)");
  EXPECT_EQ(text_of("(= (mesh.fill m \"colors\" (list 0 0 0)) m)"), "#t") << "gives the mesh";
  EXPECT_EQ(parked->const_colors()[3][0], 0.75);
  for (const char *name : {"points", "tris", "lines", "hexs"})
    EXPECT_ERROR(std::string("(mesh.fill m \"") + name + "\" (list 0 0 0))", "ValueError",
                 std::string("\"") + name + "\" is the mesh itself");
}

TEST_P(MeshValueTest, NormalsAreTheGeometrysOwn) {
  auto g = a_square(app);
  // A fold, a quad and a point of no face.
  g->points()[3] = geom::point_t{{1.0, 1.0, 0.75}};
  g->points().push_back(geom::point_t{{2.0, 0.0, -1.0}});
  g->points().push_back(geom::point_t{{2.0, 1.0, 3.0}});
  g->points().push_back(geom::point_t{{9.0, 9.0, 9.0}});
  g->quads().push_back(geom::quad_t{{1, 4, 5, 3}});
  root()("m").data(boost::any(mesh_ptr(g)));
  run("(begin (set m (state-data-get \"m\")) (set same (mesh.compute-normals m)))");
  EXPECT_EQ(text_of("(= same m)"), "#t") << "gives the mesh";
  EXPECT_TRUE(g->const_normals().empty());
  geom want(*g);
  want.compute_normals();
  const mesh_ptr mine = held("m");
  const auto &got = mine->const_normals();
  ASSERT_EQ(got.size(), want.const_normals().size());
  for (std::size_t i = 0; i < got.size(); ++i)
    for (int k = 0; k < 3; ++k)
      EXPECT_DOUBLE_EQ(got[i][k], want.const_normals()[i][k]) << i << ", " << k;
}

TEST_P(MeshValueTest, ExtentsAreTheBoxOfThePoints) {
  park("m");
  EXPECT_EQ(text_of("(begin (set m (state-data-get \"m\")) (mesh.extents m))"), "(0 0 0 1 1 0)");
  EXPECT_EQ(text_of("(begin (<- m[\"points\"][0] (list -1 5 2)) (mesh.extents m))"),
            "(-1 0 0 1 5 2)")
      << "after a write too";
  EXPECT_ERROR("(mesh.extents (mesh.new))", "ValueError", "the mesh has no points");
}

TEST_P(MeshValueTest, MergeAddsEveryArray) {
  const mesh_ptr parked = park("m");
  run("(begin (set m (state-data-get \"m\")) (set n (state-data-get \"m\")) "
      "(<- n[\"points\"][0] (list 9 9 9)) (mesh.add n \"lines\" (list 0 1)) "
      "(mesh.fill n \"materials\" 7))");
  EXPECT_EQ(text_of("(= (mesh.merge m n) m)"), "#t") << "gives the first";
  EXPECT_EQ(text_of("(list m (length m[\"colors\"]) m[\"points\"][4] m[\"tris\"][2] "
                    "m[\"tris\"][3] m[\"lines\"][0] m[\"colors\"][7, 0])"),
            "(#<mesh 8 points 1 line 4 tris> 8 (9 9 9) (4 5 7) (4 7 6) (4 5) 0.75)");
  EXPECT_EQ(text_of("(begin (set f m[\"materials\"]) (list (length f) f[0] f[1] f[2] f[3]))"),
            "(4 0 0 7 7)")
      << "a mesh without materials counts as material 0";
  EXPECT_EQ(text_of("n"), "#<mesh 4 points 1 line 2 tris>");
  EXPECT_EQ(parked->num_points(), 4u);
  // With itself, and with several.
  EXPECT_EQ(text_of("(begin (set s (state-data-get \"m\")) (mesh.merge s s s) "
                    "(list s s[\"tris\"][5]))"),
            "(#<mesh 12 points 6 tris> (8 11 10))");
  EXPECT_EQ(text_of("(begin (set e (mesh.new)) (<- n[\"colors\"] (list)) (mesh.merge e n) e)"),
            "#<mesh 4 points 1 line 2 tris>");
  EXPECT_ERROR("(mesh.merge m)", "TypeError", "expected a mesh and the meshes to add to it");
  EXPECT_ERROR("(mesh.merge m 1)", "TypeError", "expected a mesh, got int");
}

TEST_P(MeshValueTest, MergePutsTrianglesMaterialsBeforeQuads) {
  run("(begin (defun piece (a b) (set m (mesh.new)) "
      "(for i (collections.range 4) (mesh.add m \"points\" (list i 0 0))) "
      "(mesh.add m \"tris\" (list 0 1 2)) (mesh.add m \"quads\" (list 0 1 2 3)) "
      "(<- m[\"materials\"] (list a b)) m) (set a (piece 1 2)) (set b (piece 3 4)) "
      "(mesh.merge a b) (set f a[\"materials\"]))");
  EXPECT_EQ(text_of("(list f[0] f[1] f[2] f[3] a[\"quads\"][1])"), "(1 3 2 4 (4 5 6 7))");
}

TEST_P(MeshValueTest, MergeRefusesAnAttributeOnlyOneSideHas) {
  const mesh_ptr parked = park("m");
  run("(begin (set m (state-data-get \"m\")) (set n (state-data-get \"m\")) "
      "(<- n[\"colors\"] (list)))");
  const char *why = "either every mesh has a \"colors\" entry for each of its points, or none";
  EXPECT_ERROR("(mesh.merge m n)", "ValueError", why);
  EXPECT_ERROR("(mesh.merge n m)", "ValueError", why);
  EXPECT_EQ(held("m"), parked) << "nothing was changed";
  // Too few is refused as none is, on both sides.
  run("(begin (mesh.add n \"colors\" (list 0 0 0)) (set k (mesh.copy n)))");
  EXPECT_ERROR("(mesh.merge n k)", "ValueError", why);
  // The ways on: fill it, or drop it.
  EXPECT_EQ(text_of("(begin (mesh.fill n \"colors\" (list 1 1 1)) "
                    "(length (at (mesh.merge m n) \"colors\")))"),
            "8");
  EXPECT_EQ(text_of("(begin (<- m[\"colors\"] (list)) (<- k[\"colors\"] (list)) "
                    "(list (mesh.merge m k) (length m[\"colors\"])))"),
            "(#<mesh 12 points 6 tris> 0)");
}

TEST_P(MeshValueTest, AMeshIsDrawnAsWhatItIsMadeOf) {
  run("(begin (defun points () (set m (mesh.new)) "
      "(for i (collections.range 8) (mesh.add m \"points\" (list i 0 0))) m) "
      "(set s (points)) (mesh.add s \"tris\" (list 0 1 2)) (mesh.add s \"quads\" (list 0 1 2 3)) "
      "(set q (points)) (mesh.add q \"quads\" (list 0 1 2 3)) "
      "(set x (points)) (<- x[\"tets\"] (list (list 0 1 2 3))) "
      "(set h (points)) (mesh.add h \"hexs\" (list 0 1 2 3 4 5 6 7)) "
      "(set g (mesh.merge (mesh.new) h)))");
  EXPECT_EQ(held("s")->get_geometry_type(), geom::SURFACE_TRI);
  EXPECT_EQ(held("q")->get_geometry_type(), geom::SURFACE_QUAD);
  EXPECT_EQ(held("x")->get_geometry_type(), geom::VOLUME_TET);
  EXPECT_EQ(held("h")->get_geometry_type(), geom::VOLUME_HEX);
  EXPECT_EQ(held("g")->get_geometry_type(), geom::VOLUME_HEX);
}

TEST_P(MeshValueTest, EveryFunctionNeedsAMesh) {
  for (const char *call :
       {"(mesh.count 1 \"points\")", "(mesh.add \"m\" \"points\" (list 0 0 0))",
        "(mesh.fill nil \"colors\" (list 0 0 0))", "(mesh.copy (list))", "(mesh.compute-normals 1)",
        "(mesh.extents 1)", "(mesh.merge 1 2)", "(mesh.copy (volume.new (list 1 1 1) \"int\"))"})
    EXPECT_ERROR(call, "TypeError", "expected a mesh, got ");
  EXPECT_ERROR("(mesh.count (mesh.new) 1)", "TypeError", "the name of one of its arrays");
  EXPECT_ERROR("(length (mesh.new))", "TypeError", "a mesh's array (m[\"points\"])");
  EXPECT_ERROR("(volume.dims (mesh.new))", "TypeError", "expected a volume, got mesh");
  EXPECT_ERROR("(at 1 0)", "TypeError", "a mesh the name of one of its arrays");
}

// A geometry algorithm written in the language: what V2 is for.
TEST_P(MeshValueTest, ASmoothingIsAProgram) {
  EXPECT_EQ(clew("defun smooth (m)\n"
                 "  p <- m[\"points\"]\n"
                 "  n <- length p\n"
                 "  sum <- (list)\n"
                 "  count <- (list)\n"
                 "  for i (collections.range n)\n"
                 "    append sum (list 0 0 0)\n"
                 "    append count 0\n"
                 "  for e (collections.range (length m[\"lines\"]))\n"
                 "    line <- m[\"lines\"][e]\n"
                 "    for side (collections.range 2)\n"
                 "      a <- line[side]\n"
                 "      b <- line[1 - side]\n"
                 "      count[a]++\n"
                 "      for k (collections.range 3)\n"
                 "        sum[a, k] <- sum[a, k] + p[b, k]\n"
                 "  for i (collections.range n)\n"
                 "    for k (collections.range 3)\n"
                 "      p[i, k] <- sum[i, k] / count[i]\n"
                 "  m\n"
                 "m <- (mesh.new)\n"
                 "for i (collections.range 3)\n"
                 "  mesh.add m \"points\" (list i {i * i} 0)\n"
                 "mesh.add m \"lines\" (list 0 1)\n"
                 "mesh.add m \"lines\" (list 1 2)\n"
                 "smooth m\n"
                 "list m[\"points\"][0] m[\"points\"][1] m[\"points\"][2]\n"),
            "((1 1 0) (1 2 0) (1 1 0))");
}

// --- memory (DV4) ------------------------------------------------------------------------------

namespace {

// `script` in a scheduler over `app`'s tree, under `opts`: "Class: message" of the exception that
// ended it, "killed", or its result.
std::string outcome(cvc::app &app, const std::string &script, const execute_options &opts,
                    std::size_t step_nodes = 0, std::size_t max_alloc = 16 << 20) {
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.defaults.data.step_nodes").value(std::to_string(step_nodes));
  root("state_exec.defaults.limits.max_alloc_bytes").value(std::to_string(max_alloc));
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  intrinsics_context ctx;
  ctx.sched = &sched;
  ctx.root = &root;
  execute_options o = opts;
  o.env = builtins::make_default_environment();
  register_intrinsics(o.env, &ctx);
  const int pid = sched.execute(script, o);
  sched.run();
  if (const auto r = sched.get_result(pid))
    return to_string(*r);
  const auto info = sched.get_process_info(pid);
  if (!info)
    return "no process";
  if (info->status == process_status::killed)
    return "killed";
  return info->exit_error.value_or("no error");
}

// Parks a mesh of `points` points, each with a color, at `path`.
mesh_ptr park_points(cvc::app &app, const std::string &path, std::size_t points) {
  auto g = std::make_shared<geom>(app);
  g->points().resize(points, geom::point_t{{1.0, 2.0, 3.0}});
  g->colors().resize(points, geom::color_t{{0.0, 0.0, 0.0}});
  mesh_ptr held = std::move(g);
  cvc::state::instance(app)(path).data(boost::any(held));
  return held;
}

} // namespace

TEST(MeshMemory, EachArrayIsCheckedBeforeItIsMade) {
  cvc::app app;
  constexpr std::size_t points = 10000, bytes = points * 24;
  park_points(app, "m", points);
  std::size_t limit = bytes;
  const auto got = [&](const std::string &s) { return outcome(app, s, {}, 0, limit); };
  const std::string write = "(begin (set m (state-data-get \"m\")) (<- m[\"points\"][0, 0] 5) "
                            "m[\"points\"][0, 0])";
  EXPECT_EQ(got(write), "5") << "the one array, not the mesh";
  limit = bytes - 1;
  EXPECT_EQ(got("(at (state-data-get \"m\") \"points\" 9 2)"), "3") << "reading makes no copy";
  EXPECT_EQ(got("(mesh.copy (state-data-get \"m\"))"), "#<mesh 10000 points>");
  EXPECT_EQ(got("(begin (set m (state-data-get \"m\")) (mesh.fill m \"uvs\" (list 0 0)) "
                "(length m[\"uvs\"]))"),
            "10000")
      << "16 bytes a point";
  for (const std::string &over :
       {write, std::string("(mesh.fill (state-data-get \"m\") \"normals\" (list 0 0 1))"),
        std::string("(mesh.compute-normals (state-data-get \"m\"))"),
        std::string("(mesh.add (state-data-get \"m\") \"points\" (list 0 0 0))"),
        std::string("(mesh.merge (state-data-get \"m\") (state-data-get \"m\"))")})
    EXPECT_NE(got(over).find("allocation limit"), std::string::npos) << over << " => " << got(over);
}

// Adding goes up to the limit: the room made ahead is never what is refused.
TEST(MeshMemory, AddFillsTheAllocationLimit) {
  cvc::app app;
  const std::string script = "(begin (set m (mesh.new)) (set n 0) "
                             "(try (while #t (mesh.add m \"points\" (list n 0 0)) n++) "
                             "(catch (MemoryError e) n)))";
  EXPECT_EQ(outcome(app, script, {}, 0, 24 * 100), "100");
}

TEST(MeshMemory, KeptMeshesCountAgainstMaxMemory) {
  cvc::app app;
  park_points(app, "m", 2000); // 48000 bytes an array
  execute_options opts;
  opts.max_memory = 1 << 20;
  const std::string kept =
      outcome(app,
              "(begin (set keep (list)) (for i (range 60) (set m (state-data-get \"m\")) "
              "(<- m[\"points\"][0, 0] i) (append keep m)) (length keep))",
              opts);
  EXPECT_TRUE(kept == "killed" || kept.find("allocation limit") != std::string::npos) << kept;
  EXPECT_EQ(outcome(app,
                    "(begin (for i (range 60) (set m (state-data-get \"m\")) "
                    "(<- m[\"points\"][0, 0] i)) m[\"points\"][0, 0])",
                    opts),
            "59")
      << "one kept at a time fits";
}

namespace {

process proc_holding(std::vector<std::pair<std::string, value_t>> bindings) {
  auto env = builtins::make_default_environment();
  for (auto &[name, v] : bindings)
    env->set(name, std::move(v));
  process p;
  p.state.global_env = std::move(env);
  return p;
}

// `script`'s value, over `app`'s tree, in an environment dropped with this call.
value_t made(cvc::app &app, const std::string &script) {
  scheduler sched;
  intrinsics_context ctx;
  ctx.sched = &sched;
  ctx.root = &cvc::state::instance(app);
  auto env = builtins::make_default_environment();
  register_intrinsics(env, &ctx);
  stackless_evaluator ev(env);
  return ev.evaluate_script(script);
}

} // namespace

TEST(MeshMemory, AMeshsShareIsTheArraysMadeForIt) {
  cvc::app app;
  constexpr std::size_t points = 10000, bytes = points * 24;
  park_points(app, "m", points);
  const process empty = proc_holding({});
  const auto share = [&](const std::string &script) {
    const process p = proc_holding({{"v", made(app, script)}});
    return measure_heap_share(p) - measure_heap_share(empty);
  };
  const std::string get = "(begin (set m (state-data-get \"m\")) ";
  EXPECT_LT(share(get + "m)"), 1024u) << "only read: the host's";
  const std::size_t one = share(get + "(<- m[\"points\"][0, 0] 1) m)");
  EXPECT_GE(one, bytes) << "the array written, and it alone";
  EXPECT_LT(one, bytes + 1024);
  const std::size_t two = share(get + "(<- m[\"points\"][0, 0] 1) (<- m[\"colors\"][0, 0] 1) m)");
  EXPECT_GE(two, 2 * bytes);
  EXPECT_LT(two, 2 * bytes + 1024);
  // A copy shares the array until one of the two writes it: counted once between them, and so
  // when they part over another.
  const std::size_t pair =
      share(get + "(<- m[\"points\"][0, 0] 1) (set n (mesh.copy m)) (list m n))");
  EXPECT_GE(pair, bytes);
  EXPECT_LT(pair, bytes + 2048);
  const std::size_t parted = share(get + "(<- m[\"points\"][0, 0] 1) (set n (mesh.copy m)) "
                                         "(<- n[\"colors\"][0, 0] 1) (list m n))");
  EXPECT_GE(parted, 2 * bytes);
  EXPECT_LT(parted, 2 * bytes + 2048);
  // A view holds its mesh.
  const std::size_t view = share(get + "(<- m[\"points\"][0, 0] 1) m[\"colors\"])");
  EXPECT_GE(view, bytes);
  EXPECT_LT(view, bytes + 1024);
}

// --- sliced work -------------------------------------------------------------------------------

TEST(MeshSlices, LongWorkIsSplitAcrossSteps) {
  cvc::app app;
  auto g = std::make_shared<geom>(app);
  for (int i = 0; i < 300; ++i) {
    g->points().push_back(geom::point_t{{double(i % 20), double(i / 20), double(i % 7)}});
    g->boundary().push_back(i % 3 == 0);
  }
  for (std::uint64_t i = 0; i + 21 < 300; ++i) {
    g->tris().push_back(geom::tri_t{{i, i + 1, i + 20}});
    g->quads().push_back(geom::quad_t{{i, i + 1, i + 21, i + 20}});
  }
  cvc::state::instance(app)("m").data(boost::any(mesh_ptr(g)));
  // Every function that walks an array, at one node a step and at none (all at once).
  const std::string script =
      "(begin (set m (state-data-get \"m\")) (set out (list (mesh.extents m))) "
      "(<- m[\"points\"][299] (list 50 60 70)) (append out (mesh.extents m)) "
      "(mesh.compute-normals m) (append out (length m[\"normals\"])) "
      "(mesh.fill m \"materials\" 2) (<- m[\"boundary\"][1] #t) (set n (mesh.copy m)) "
      "(mesh.merge m n) (append out m[\"points\"][599]) (append out m[\"quads\"][557]) "
      "(append out (list (length m[\"materials\"]) m[\"boundary\"][300] m[\"boundary\"][301] "
      "m[\"boundary\"][302])) (<- n[\"uvs\"] (collections.map (collections.range 50) "
      "(lambda (i) (list i 0)))) (append out n[\"uvs\"][49]) out)";
  const std::string want = "((0 0 0 19 14 6) (0 0 0 50 60 70) 300 (50 60 70) (578 579 599 598) "
                           "(1116 #t #t #f) (49 0))";
  EXPECT_EQ(outcome(app, script, {}, 0), want);
  EXPECT_EQ(outcome(app, script, {}, 1), want);
  EXPECT_EQ(outcome(app, script, {}, 7), want);
  // Sliced, the work is steps of the program's own, so its step limit covers it.
  park_points(app, "big", 20000);
  execute_options few;
  few.max_steps = 100;
  const std::string walk = "(mesh.extents (state-data-get \"big\"))";
  EXPECT_EQ(outcome(app, walk, few, 0), "(1 2 3 1 2 3)");
  EXPECT_EQ(outcome(app, walk, few, 1), "killed");
}

// Two processes of one group share a mesh (a fork shares what its parent holds). While one waits
// on the slices of its first write's copy, the other writes: neither write is lost.
TEST(MeshSlices, TwoWritersOfOneMeshKeepBothWrites) {
  cvc::app app;
  park_points(app, "m", 400);
  EXPECT_EQ(outcome(app,
                    "(begin (set m (state-data-get \"m\")) (<- m[\"points\"][0, 0] 0) "
                    "(state-data-set \"n\" m) (set child (fork)) "
                    "(for i (range 50) m[\"points\"][0, 0]++) (if (= child 0) "
                    "(begin (<- m[\"points\"][1, 0] 7) (mesh.add m \"points\" (list 8 8 8)) "
                    "(state-set \"done\" 1)) "
                    "(begin (while (not (state-exists \"done\")) nil) "
                    "(list m[\"points\"][0, 0] m[\"points\"][1, 0] m[\"points\"][400, 0]))))",
                    {}, 1),
            "(100 7 8)");
  // A merge is made again from the mesh as the other process left it.
  EXPECT_EQ(outcome(app,
                    "(begin (set m (state-data-get \"m\")) (set o (state-data-get \"m\")) "
                    "(set child (fork)) (if (= child 0) "
                    "(begin (<- m[\"points\"][3, 0] 7) (state-set \"wrote\" 1)) "
                    "(begin (mesh.merge m o) (while (not (state-exists \"wrote\")) nil) "
                    "(list m m[\"points\"][3, 0] m[\"points\"][403, 0]))))",
                    {}, 1),
            "(#<mesh 800 points> 7 1)");
}

// --- crossings: each gives the value an object of its own --------------------------------------

namespace {

value_t a_mesh(cvc::app &app) {
  cvc::state::instance(app)("square").data(boost::any(mesh_ptr(a_square(app))));
  return made(app, "(begin (set m (state-data-get \"square\")) (<- m[\"points\"][0, 0] 5) m)");
}

const data_object_ptr &mesh_of(const value_t &view) { return view_of(*object_of(view))->mesh; }

} // namespace

TEST(MeshCrossings, EveryCopyHasAnObjectOfItsOwn) {
  cvc::app app;
  const value_t m = a_mesh(app);
  const value_t points = make_view(object_of(m), geom::POINTS);
  // The view first, so that what it is of is met through it.
  const value_t holder = make_list({points, m, make_dict({{"p", points}})});
  for (const copy_mode mode : {copy_mode::share, copy_mode::isolate, copy_mode::store}) {
    const auto job = make_copy_job(holder, mode, "test");
    const value_t copy = run_to_completion(nullptr, *job);
    const auto &items = *std::get<list_ptr>(copy.v);
    const value_t &nested = std::get<dict_ptr>(items[2].v)->front().second;
    EXPECT_NE(object_of(items[1]), object_of(m)) << "an object of its own";
    EXPECT_EQ(mesh_of(items[0]), object_of(items[1])) << "the copy's view is of the copy's mesh";
    EXPECT_EQ(object_of(items[0]), object_of(nested)) << "one, reached twice";
    EXPECT_EQ(held_by(items[1]), held_by(m)) << "the arrays are shared until a write";
    EXPECT_EQ(object_of(items[1])->type_name, "cvc::geometry");
    EXPECT_EQ(to_string(items[0]), "#<mesh-view points 4>");
  }
  // A view alone takes its mesh along.
  const auto alone = make_copy_job(points);
  const value_t copy = run_to_completion(nullptr, *alone);
  EXPECT_NE(mesh_of(copy), object_of(m));
  EXPECT_EQ(held_by(value_t(mesh_of(copy))), held_by(m));
  EXPECT_TRUE(needs_own_copy(points));
  EXPECT_NE(mesh_of(value_t(own_object(object_of(points)))), object_of(m));
}

// What a message to another group carries (exec_router.cpp).
TEST(MeshCrossings, AnEnvelopeKeepsAViewWithItsMesh) {
  cvc::app app;
  const value_t m = a_mesh(app);
  const value_t points = make_view(object_of(m), geom::POINTS);
  for (const value_t &msg : {make_list({points, m, points}), make_list({m, points, points})}) {
    const value_t copy = detail::copy_envelope(msg);
    const auto &items = *std::get<list_ptr>(copy.v);
    const bool first = view_of(*object_of(items[0])) != nullptr;
    const value_t &view = items[first ? 0 : 1], &mesh = items[first ? 1 : 0];
    EXPECT_NE(object_of(mesh), object_of(m));
    EXPECT_EQ(mesh_of(view), object_of(mesh));
    EXPECT_EQ(object_of(items[2]), object_of(view));
    EXPECT_EQ(held_by(mesh), held_by(m));
  }
  EXPECT_NE(mesh_of(detail::copy_envelope(points)), object_of(m)) << "and one sent alone";
}

// A kernel reads its argument on another thread while the program writes the mesh it passed.
TEST(MeshCrossings, AKernelReadsTheMeshAsItWasPassed) {
  cvc::app app;
  app.computePool();
  cvc::state::instance(app)("square").data(boost::any(mesh_ptr(a_square(app))));
  std::atomic<bool> release{false};
  async_scheduler sched;
  sched.set_watch_root(&cvc::state::instance(app));
  async_host host(sched, &app);
  intrinsics_context ctx;
  ctx.sched = &sched;
  ctx.root = &cvc::state::instance(app);
  execute_options opts;
  opts.env = builtins::make_default_environment();
  register_intrinsics(opts.env, &ctx);
  register_async_fn(opts.env, host, "sum", [&release](std::span<const value_t> a) -> async_kernel {
    return [&release, v = object_of(a[0])](async_call &) -> value_t {
      const auto end = std::chrono::steady_clock::now() + 60s;
      double sum = 0;
      do { // reads all along, the program's writes at the same time
        sum = 0;
        const auto held = boost::any_cast<mesh_ptr>(v->payload);
        for (const auto &p : held->const_points())
          sum += p[0] + p[1] + p[2];
        sum += held->max_point()[0];
      } while (!release && std::chrono::steady_clock::now() < end);
      return value_t(sum);
    };
  });
  builtins::register_fn(opts.env, "release", [&release](std::span<const value_t>) {
    release = true;
    return nil_value();
  });
  const int pid = sched.execute(
      std::string("(begin (set m (state-data-get \"square\")) (<- m[\"points\"][3, 2] 2) "
                  "(set f (sum-async m)) (set p m[\"points\"]) "
                  "(for i (range 200) (<- p[i % 4, 0] i) (mesh.extents m)) (release) "
                  "(list (await f) p[3, 0]))"),
      opts);
  const auto end = std::chrono::steady_clock::now() + 60s;
  while (!is_finished(sched.get_process_info(pid)->status) &&
         std::chrono::steady_clock::now() < end) {
    sched.drain_ingress();
    sched.sync_run(100000, 0.02);
    std::this_thread::sleep_for(1ms);
  }
  const auto got = sched.get_result(pid);
  release = true;
  host.shutdown(); // before the scheduler it posts to
  ASSERT_TRUE(got) << sched.get_process_info(pid)->exit_error.value_or("still running");
  EXPECT_EQ(to_string(*got), "(7 199)");
}

TEST(MeshCrossings, ASnapshotKeepsAliases) {
  cvc::app app;
  const value_t m = a_mesh(app);
  const value_t points = make_view(object_of(m), geom::POINTS);
  cvc::state &root = cvc::state::instance(app);
  {
    encode_value(root("snap"), make_list({m, points, m, points}));
    const value_t back = decode_value(root("snap"));
    const auto &items = *std::get<list_ptr>(back.v);
    EXPECT_EQ(object_of(items[0]), object_of(items[2])) << "one mesh, held twice";
    EXPECT_EQ(object_of(items[1]), object_of(items[3])) << "one view, held twice";
    EXPECT_EQ(mesh_of(items[1]), object_of(items[0])) << "of that mesh";
    EXPECT_NE(object_of(items[0]), object_of(m));
    EXPECT_EQ(to_string(back), "(#<mesh 4 points 2 tris> #<mesh-view points 4> "
                               "#<mesh 4 points 2 tris> #<mesh-view points 4>)");
  }
  {
    // The view first: the mesh is written with it.
    encode_value(root("snap2"), make_list({points, m}));
    const value_t back = decode_value(root("snap2"));
    const auto &items = *std::get<list_ptr>(back.v);
    EXPECT_EQ(mesh_of(items[0]), object_of(items[1]));
  }
  {
    encode_value(root("snap3"), points);
    EXPECT_EQ(to_string(decode_value(root("snap3"))), "#<mesh-view points 4>");
    // What lost the mesh's payload gives a view of nothing, as it gives a mesh of nothing.
    root("snap3")("__mesh__").data(boost::any());
    EXPECT_EQ(to_string(decode_value(root("snap3"))), "<data_object:mesh-view>");
    root("snap3")("__array__").value(std::string("verts"));
    EXPECT_THROW(decode_value(root("snap3")), std::runtime_error);
  }
}

// Between a guest or a sandbox and its host (value_cbor.h).
TEST(MeshCrossings, AHandleIsAnObjectOfItsOwn) {
  struct one_handle final : cbor_handles {
    data_object_ptr obj;
    std::uint64_t put(const data_object_ptr &o) override {
      obj = o;
      return 7;
    }
    data_object_ptr get(std::uint64_t) const override { return obj; }
  } handles;
  cvc::app app;
  const value_t m = a_mesh(app);
  cbor_options opts;
  opts.handles = &handles;
  for (const value_t &v : {m, value_t(make_view(object_of(m), geom::POINTS))}) {
    const std::string text = encode_cbor(v, opts);
    EXPECT_NE(handles.obj, object_of(v));
    const value_t back = decode_cbor(text, opts);
    EXPECT_NE(object_of(back), handles.obj);
    EXPECT_EQ(to_string(back), to_string(v));
    if (view_of(*object_of(v)))
      EXPECT_NE(mesh_of(back), object_of(m));
  }
}

// A mesh held by a process outside the moving group is shared, as a list is, whether either holds
// it or a view of it: the group stays.
TEST(MeshCrossings, AMeshHeldOutsideKeepsAGroupFromMoving) {
  cvc::app app;
  auto base = builtins::make_default_environment();
  base->frozen = true;
  const auto proc = [&](int pid, value_t v) {
    auto p = make_process();
    p->pid = pid;
    auto env = environment::extend(base);
    env->set("v", std::move(v));
    p->state.global_env = std::move(env);
    return p;
  };
  const auto view = [](const value_t &m) { return value_t(make_view(object_of(m), geom::TRIS)); };
  struct pair_case {
    bool mine, theirs; // whether each holds a view, and not the mesh
    const char *path;
  };
  for (const pair_case &c :
       {pair_case{false, false, "global_env.v"}, pair_case{false, true, "global_env.v"},
        pair_case{true, false, "global_env.v.(mesh)"},
        pair_case{true, true, "global_env.v.(mesh)"}}) {
    value_t m = a_mesh(app);
    const auto p = proc(1, c.mine ? view(m) : m), q = proc(2, c.theirs ? view(m) : m);
    m = nil_value();
    const process *both[] = {p.get(), q.get()}, *one[] = {p.get()}, *other[] = {q.get()};
    EXPECT_TRUE(check_isolated(both)) << "held by the members only";
    isolation_options reach;
    reach.how = isolation_options::mode::reach;
    reach.outsiders = other;
    for (const isolation_options &o : {isolation_options{}, reach}) {
      const isolation_report r = check_isolated(one, o);
      EXPECT_EQ(r.what, isolation_report::verdict::shared) << r.message();
      EXPECT_STREQ(r.kind, "mesh") << c.path;
      EXPECT_EQ(r.path, c.path);
    }
  }
}
