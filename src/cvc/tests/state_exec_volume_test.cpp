/// @file state_exec_volume_test.cpp
/// @brief Volumes as values of the DSL (volume_value.h, phase V1): v[x, y, z] read and written, in
/// place with copy-on-write, the volume.* functions, and what a volume counts for, in both
/// evaluators; and what each crossing (the state tree, an async call, a message, a snapshot, a
/// move between groups) makes of one.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/volume/volume.h>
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

using volume_ptr = std::shared_ptr<const cvc::volume>;

const data_object_ptr &object_of(const value_t &v) { return std::get<data_object_ptr>(v.v); }

volume_ptr held_by(const value_t &v) { return boost::any_cast<volume_ptr>(object_of(v)->payload); }

class VolumeValueTest : public ::testing::TestWithParam<bool> {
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

  // Parks a new 4x3x2 volume of `type` at `path`, voxel (x, y, z) being x + 4y + 12z.
  volume_ptr park(const std::string &path, cvc::data_type type = cvc::Float) {
    auto v = std::make_shared<cvc::volume>(app, cvc::dimension(4, 3, 2), type,
                                           cvc::bounding_box(0, 0, 0, 3, 2, 1));
    for (std::uint64_t i = 0; i < 24; ++i)
      (*v)(i, static_cast<double>(i));
    volume_ptr held = std::move(v);
    root()(path).data(boost::any(held));
    return held;
  }
};

INSTANTIATE_TEST_SUITE_P(BothEvaluators, VolumeValueTest, ::testing::Bool(),
                         [](const auto &info) { return info.param ? "stackless" : "recursive"; });

#define EXPECT_ERROR(script, cls, phrase)                                                          \
  do {                                                                                             \
    const std::string got = error_of(script);                                                      \
    EXPECT_EQ(got.rfind(std::string(cls) + ":", 0), 0u) << (script) << " => " << got;              \
    EXPECT_NE(got.find(phrase), std::string::npos) << (script) << " => " << got;                   \
  } while (0)

} // namespace

// --- v[x, y, z] --------------------------------------------------------------------------------

TEST_P(VolumeValueTest, AVoxelIsReadByItsIndex) {
  park("f");
  park("b", cvc::UChar);
  run("(begin (set f (state-data-get \"f\")) (set b (state-data-get \"b\")))");
  EXPECT_EQ(text_of("(list f[0, 0, 0] f[1, 0, 0] f[0, 1, 0] f[0, 0, 1] f[3, 2, 1])"),
            "(0 1 4 12 23)")
      << "x varies fastest; a float volume reads floats";
  EXPECT_EQ(text_of("(list b[0, 0, 0] b[3, 2, 1])"), "(0 23)") << "an integer volume reads ints";
  EXPECT_EQ(text_of("(list (type-of f[1, 0, 0]) (type-of b[1, 0, 0]))"), "(\"float\" \"int\")");
  EXPECT_EQ(text_of("(at f 1 2 1)"), "21");
  EXPECT_EQ(text_of("(begin (set i 2) f[i, i - 1, i / 2 == 1.0 && 1])"), "18")
      << "a part is any expression";
  // Inside other containers.
  EXPECT_EQ(text_of("(begin (set vs (list 0 (dict \"v\" b))) vs[1, \"v\", 2, 0, 1])"), "14");
}

TEST_P(VolumeValueTest, AVoxelIsWrittenInPlace) {
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 4 3 2) \"float\")) (<- v[1, 2, 1] 2.5))"),
            "2.5")
      << "<- gives the value";
  EXPECT_EQ(text_of("v[1, 2, 1]"), "2.5");
  EXPECT_EQ(text_of("(begin (<- (at v 0 0 0) 3) v[0, 0, 0])"), "3")
      << "a float volume takes an int";
  EXPECT_EQ(text_of("(begin (set w v) (<- w[0, 0, 0] 9) v[0, 0, 0])"), "9")
      << "an alias is the same volume";
  EXPECT_EQ(text_of("(begin (defun poke (x) (<- x[1, 0, 0] 7)) (poke v) v[1, 0, 0])"), "7")
      << "and so is an argument";
  EXPECT_EQ(text_of("(begin (<- (get-attr (dict \"v\" v) \"v\")[2, 0, 0] 8) v[2, 0, 0])"), "8");
  EXPECT_EQ(text_of("(list v[1, 2, 1]++ ++v[1, 2, 1] v[1, 2, 1]-- v[1, 2, 1])"),
            "(2.5 4.5 4.5 3.5)");
  EXPECT_EQ(text_of("(begin (set b (volume.new (list 2 2 2) \"unsigned char\")) b[1, 1, 1]++ "
                    "b[1, 1, 1]++ b[1, 1, 1])"),
            "2");
}

TEST_P(VolumeValueTest, ClewReadsAndWritesVoxels) {
  EXPECT_EQ(clew("v <- volume.new (list 4 4 4) \"float\"\n"
                 "for z (collections.range 4)\n"
                 "  for y (collections.range 4)\n"
                 "    for x (collections.range 4)\n"
                 "      v[x, y, z] <- x + y * 10 + z * 100\n"
                 "v[3, 2, 1]++\n"
                 "list v[3, 2, 1] v[0, 3, 3]\n"),
            "(124 330)");
}

TEST_P(VolumeValueTest, AnIndexIsThreeIntsInRange) {
  park("v");
  run("(set v (state-data-get \"v\"))");
  for (const char *at : {"v[4, 0, 0]", "v[0, 3, 0]", "v[0, 0, 2]", "v[-1, 0, 0]",
                         "(<- v[4, 0, 0] 1)", "(<- v[0, -1, 0] 1)", "v[0, 0, 2]++"})
    EXPECT_ERROR(at, "IndexError", "is outside a 4x3x2 volume");
  for (const char *at : {"v[0]", "v[0, 0]", "v[0, 0, 0, 0]", "(<- v[0, 0] 1)", "(<- v[0] 1)",
                         "(<- v[0, 0, 0, 0] 1)", "v[0, 0]++"})
    EXPECT_ERROR(at, "TypeError", "a volume takes three ints, v[x, y, z]");
  for (const char *at : {"v[0.0, 0, 0]", "v[0, \"0\", 0]", "(<- v[0, 0, nil] 1)"})
    EXPECT_ERROR(at, "TypeError", "a volume takes three ints, v[x, y, z]");
  EXPECT_EQ(text_of("(list v[0, 0, 0] v[3, 2, 1])"), "(0 23)") << "nothing was written";
}

TEST_P(VolumeValueTest, AnIntegerVolumeTakesOnlyIntsInItsRange) {
  struct type_case {
    const char *type, *lo, *hi, *below, *above;
  };
  const type_case cases[] = {
      {"unsigned char", "0", "255", "-1", "256"},
      {"unsigned short", "0", "65535", "-1", "65536"},
      {"unsigned int", "0", "4294967295", "-1", "4294967296"},
      {"char", "-128", "127", "-129", "128"},
      {"int", "-2147483648", "2147483647", "-2147483649", "2147483648"},
  };
  for (const type_case &c : cases) {
    run(std::string("(set v (volume.new (list 2 1 1) \"") + c.type + "\"))");
    EXPECT_EQ(text_of(std::string("(begin (<- v[0, 0, 0] ") + c.lo + ") (<- v[1, 0, 0] " + c.hi +
                      ") (list v[0, 0, 0] v[1, 0, 0] (volume.min v) (volume.max v)))"),
              std::string("(") + c.lo + " " + c.hi + " " + c.lo + " " + c.hi + ")")
        << c.type;
    const std::string range = std::string("takes an int from ") + c.lo + " to " + c.hi + ", not ";
    for (const char *bad : {c.below, c.above})
      EXPECT_ERROR(std::string("(<- v[0, 0, 0] ") + bad + ")", "ValueError", range + bad);
    EXPECT_ERROR("(<- v[0, 0, 0] 1.0)", "ValueError", range + "the float 1");
    EXPECT_ERROR("(<- v[0, 0, 0] 2.5)", "ValueError", range + "the float 2.5");
    EXPECT_ERROR("(<- v[0, 0, 0] \"1\")", "ValueError", range + "a string");
    EXPECT_ERROR("(<- v[0, 0, 0] #t)", "ValueError", range + "a bool");
    EXPECT_ERROR("(<- v[0, 0, 0] nil)", "ValueError", range + "nil");
    EXPECT_ERROR("v[1, 0, 0]++", "ValueError", range + c.above);
    EXPECT_EQ(text_of("(list v[0, 0, 0] v[1, 0, 0])"), std::string("(") + c.lo + " " + c.hi + ")")
        << "neither clamped nor wrapped";
  }
  // 64 bits: exact past 2^53, where a double isn't.
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 2 1 1) \"int64\")) "
                    "(<- v[0, 0, 0] 9007199254740993) (<- v[1, 0, 0] -9223372036854775807) "
                    "(list v[0, 0, 0] (volume.max v) (volume.min v)))"),
            "(9007199254740993 9007199254740993 -9223372036854775807)");
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 2 1 1) \"uint64\")) "
                    "(<- v[0, 0, 0] 9223372036854775807) v[0, 0, 0])"),
            "9223372036854775807");
  EXPECT_ERROR("(<- v[0, 0, 0] -1)", "ValueError", "not -1");
}

TEST_P(VolumeValueTest, AVoxelTooLargeForAnIntIsAnError) {
  auto big = std::make_shared<cvc::volume>(app, cvc::dimension(1, 1, 1), cvc::UInt64);
  *reinterpret_cast<cvc::uint64 *>(**big) = std::numeric_limits<cvc::uint64>::max();
  root()("v").data(boost::any(volume_ptr(big)));
  run("(set v (state-data-get \"v\"))");
  EXPECT_ERROR("v[0, 0, 0]", "ValueError", "18446744073709551615 is past the largest int");
  EXPECT_ERROR("(volume.max v)", "ValueError", "18446744073709551615 is past the largest int");
}

TEST_P(VolumeValueTest, AFloatVolumeTakesNumbersOnly) {
  for (const char *type : {"float", "double"}) {
    run(std::string("(set v (volume.new (list 2 2 2) \"") + type + "\"))");
    EXPECT_EQ(text_of("(begin (<- v[0, 0, 0] 0.5) (<- v[1, 0, 0] -2) (list v[0, 0, 0] "
                      "v[1, 0, 0]))"),
              "(0.5 -2)");
    for (const char *bad : {"\"1.5\"", "#t", "nil", "(list 1)"})
      EXPECT_ERROR(std::string("(<- v[0, 0, 0] ") + bad + ")", "ValueError",
                   std::string("a volume of ") + type + " takes an int or a float, not ");
  }
  EXPECT_EQ(text_of("(begin (<- v[0, 0, 0] 0.1) v[0, 0, 0])"), "0.1") << "a double, exactly";
}

// --- in place, with copy-on-write (DV1) --------------------------------------------------------

TEST_P(VolumeValueTest, AVolumeReadFromStateIsCopiedOnTheFirstWrite) {
  const volume_ptr parked = park("v");
  run("(begin (set v (state-data-get \"v\")) (set again (state-data-get \"v\")) (set w v))");
  EXPECT_EQ(held_by(*env->lookup("v")), parked) << "shared, not copied";
  EXPECT_EQ(text_of("(begin (<- v[0, 0, 0] 99) (list v[0, 0, 0] w[0, 0, 0] again[0, 0, 0]))"),
            "(99 99 0)")
      << "the program's own changed, its alias with it; another read of the node did not";
  EXPECT_EQ((*parked)(0, 0, 0), 0.0) << "nor did the stored one";
  EXPECT_EQ(boost::any_cast<volume_ptr>(root()("v").data()), parked);
  // The copy is made once, whole: later writes go in place, and it keeps the box.
  const cvc::volume *copy = held_by(*env->lookup("v")).get();
  EXPECT_EQ(text_of("(begin (<- v[1, 0, 0] 98) (list v[1, 0, 0] v[3, 2, 1] (volume.box v)))"),
            "(98 23 (0 0 0 3 2 1))");
  EXPECT_EQ(held_by(*env->lookup("v")).get(), copy);
}

TEST_P(VolumeValueTest, AFailedWriteCopiesNothing) {
  const volume_ptr parked = park("v", cvc::UChar);
  run("(set v (state-data-get \"v\"))");
  EXPECT_ERROR("(<- v[0, 0, 0] 256)", "ValueError", "not 256");
  EXPECT_ERROR("(<- v[9, 0, 0] 1)", "IndexError", "outside");
  EXPECT_ERROR("v[0, 0, 0]--", "ValueError", "not -1");
  EXPECT_EQ(held_by(*env->lookup("v")), parked);
}

TEST_P(VolumeValueTest, AStoredVolumeIsTheProgramsOnlyUntilItIsStored) {
  run("(begin (set v (volume.new (list 2 2 2) \"int\")) (<- v[0, 0, 0] 1) "
      "(state-data-set \"v\" v) (state-data-set \"vs\" (list v v)) (<- v[0, 0, 0] 2))");
  EXPECT_EQ(text_of("(list v[0, 0, 0] (at (state-data-get \"v\") 0 0 0))"), "(2 1)");
  // A value that holds it twice holds it twice when read back, apart from the stored one.
  EXPECT_EQ(text_of("(begin (set vs (state-data-get \"vs\")) (<- vs[0, 1, 1, 1] 5) "
                    "(list vs[1, 1, 1, 1] vs[1, 0, 0, 0] (at (state-data-get \"vs\") 0 1 1 1)))"),
            "(5 1 0)");
}

TEST_P(VolumeValueTest, ACopyIsIndependent) {
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 2 2 2) \"int\")) (<- v[0, 0, 0] 1) "
                    "(set w (volume.copy v)) (<- v[0, 0, 0] 2) (<- w[1, 0, 0] 3) "
                    "(list v[0, 0, 0] v[1, 0, 0] w[0, 0, 0] w[1, 0, 0]))"),
            "(2 0 1 3)");
}

// --- the volume.* functions --------------------------------------------------------------------

TEST_P(VolumeValueTest, NewMakesAZeroedVolume) {
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 4 3 2) \"unsigned short\")) v)"),
            "#<volume 4x3x2 unsigned short>");
  EXPECT_EQ(text_of("(list (type-of v) (volume.dims v) (volume.type v) (volume.box v) "
                    "(volume.min v) (volume.max v))"),
            "(\"volume\" (4 3 2) \"unsigned short\" (-0.5 -0.5 -0.5 0.5 0.5 0.5) 0 0)");
  EXPECT_EQ(text_of("(begin (set v (volume.new (list 5 3 1) \"double\" (list 0 0 0 2 1 7))) "
                    "(list (volume.box v) (volume.spacing v)))"),
            "((0 0 0 2 1 7) (0.5 0.5 0))");
  for (const char *dims : {"(list 4 3)", "(list 4 3 0)", "(list 4 3 -1)", "(list 1048577 1 1)",
                           "(list 1048576 1048576 2)"})
    EXPECT_ERROR(std::string("(volume.new ") + dims + " \"float\")", "ValueError", "volume.new: ");
  for (const char *dims : {"64", "(list 4 3 2.0)", "(list 4 \"3\" 2)"})
    EXPECT_ERROR(std::string("(volume.new ") + dims + " \"float\")", "TypeError", "volume.new: ");
  EXPECT_ERROR("(volume.new (list 2 2 2) \"half\")", "ValueError",
               "unsigned char, unsigned short, unsigned int, float, double, uint64, char, int or "
               "int64, not \"half\"");
  EXPECT_ERROR("(volume.new (list 2 2 2) 4)", "TypeError", "volume.new: ");
  EXPECT_ERROR("(volume.new (list 2 2 2))", "TypeError", "volume.new: ");
  for (const char *box :
       {"(list 0 0 0 1 1)", "(list 1 0 0 0 1 1)", "(list 0 0 0 1 1 (float \"inf\"))"})
    EXPECT_ERROR(std::string("(volume.new (list 2 2 2) \"float\" ") + box + ")", "ValueError",
                 "volume.new: ");
}

TEST_P(VolumeValueTest, SetBoxMovesOnlyTheProgramsVolume) {
  const volume_ptr parked = park("v");
  EXPECT_EQ(text_of("(begin (set v (state-data-get \"v\")) (set w v) "
                    "(volume.set-box v (list 0 0 0 6 6 6)) (list (volume.box w) "
                    "(volume.spacing v)))"),
            "((0 0 0 6 6 6) (2 3 6))");
  EXPECT_EQ(parked->XMax(), 3.0);
  EXPECT_EQ(held_by(*env->lookup("v"))->data_ptr(), parked->data_ptr()) << "no voxel was copied";
  EXPECT_EQ(text_of("(begin (<- v[0, 0, 0] 5) (list v[0, 0, 0] (volume.box v)))"),
            "(5 (0 0 0 6 6 6))");
  EXPECT_EQ((*parked)(0, 0, 0), 0.0);
  EXPECT_ERROR("(volume.set-box v (list 0 0 0 -1 1 1))", "ValueError", "volume.set-box: ");
}

TEST_P(VolumeValueTest, MinAndMaxFollowEveryWrite) {
  park("v");
  EXPECT_EQ(text_of("(begin (set v (state-data-get \"v\")) (list (volume.min v) (volume.max v)))"),
            "(0 23)");
  EXPECT_EQ(text_of("(begin (<- v[3, 2, 1] -4) (<- v[0, 0, 0] 50) "
                    "(list (volume.min v) (volume.max v)))"),
            "(-4 50)");
}

TEST_P(VolumeValueTest, FillSetsEveryVoxel) {
  const volume_ptr parked = park("v");
  EXPECT_EQ(text_of("(begin (set v (state-data-get \"v\")) (set w v) (volume.fill v 2.5) "
                    "(list (volume.min w) (volume.max w) (volume.box w)))"),
            "(2.5 2.5 (0 0 0 3 2 1))");
  EXPECT_EQ((*parked)(3, 2, 1), 23.0);
  EXPECT_EQ(text_of("(= (volume.fill v 1) v)"), "#t") << "gives the volume";
  EXPECT_ERROR("(volume.fill (volume.new (list 2 2 2) \"char\") 200)", "ValueError",
               "takes an int from -128 to 127, not 200");
}

TEST_P(VolumeValueTest, SampleInterpolatesInTheBox) {
  park("v");
  EXPECT_EQ(text_of("(begin (set v (state-data-get \"v\")) (list (volume.sample v 1 1 1) "
                    "(volume.sample v 0.5 0 0) (volume.sample v 1.5 0.5 0.5) "
                    "(volume.sample v 3 2 1)))"),
            "(17 0.5 9.5 23)");
  EXPECT_ERROR("(volume.sample v 3.5 0 0)", "ValueError", "outside the volume's box");
  EXPECT_ERROR("(volume.sample v \"1\" 0 0)", "TypeError", "volume.sample: ");
  // One voxel thick on an axis: the point's place on that axis changes nothing.
  EXPECT_EQ(text_of("(begin (set s (volume.new (list 3 3 1) \"float\" (list 0 0 0 2 2 1))) "
                    "(<- s[1, 1, 0] 4) (list (volume.sample s 1 1 0) (volume.sample s 1 1 0.25) "
                    "(volume.sample s 0.5 1 1)))"),
            "(4 4 2)");
}

TEST_P(VolumeValueTest, SubCopiesARegionWithItsPlace) {
  const volume_ptr parked = park("v");
  EXPECT_EQ(text_of("(begin (set v (state-data-get \"v\")) "
                    "(set s (volume.sub v (list 1 1 0) (list 2 2 2))) "
                    "(list (volume.dims s) (volume.box s) (volume.to-list s)))"),
            "((2 2 2) (1 1 0 2 2 1) (5 6 9 10 17 18 21 22))");
  EXPECT_EQ(text_of("(begin (<- s[0, 0, 0] 0) v[1, 1, 0])"), "5") << "a volume of its own";
  EXPECT_ERROR("(volume.sub v (list 3 0 0) (list 2 1 1))", "IndexError", "4x3x2 volume");
  EXPECT_ERROR("(volume.sub v (list -1 0 0) (list 2 1 1))", "IndexError", "4x3x2 volume");
  EXPECT_ERROR("(volume.sub v (list 0 0 0) (list 0 1 1))", "ValueError", "volume.sub: ");
}

TEST_P(VolumeValueTest, ListsGoBothWays) {
  EXPECT_EQ(text_of("(begin (set v (volume.from-list (list 3 2 1) \"char\" (list 1 2 3 -4 5 6))) "
                    "(list v[2, 0, 0] v[0, 1, 0] (volume.to-list v)))"),
            "(3 -4 (1 2 3 -4 5 6))");
  EXPECT_EQ(text_of("(volume.box (volume.from-list (list 1 1 2) \"float\" (list 1 2.5) "
                    "(list 0 0 0 1 1 1)))"),
            "(0 0 0 1 1 1)");
  EXPECT_ERROR("(volume.from-list (list 2 2 2) \"char\" (list 1 2))", "ValueError",
               "8 voxels, got a list of 2");
  EXPECT_ERROR("(volume.from-list (list 2 1 1) \"char\" (list 1 200))", "ValueError",
               "takes an int from -128 to 127, not 200");
}

TEST_P(VolumeValueTest, EveryFunctionNeedsAVolume) {
  for (const char *call :
       {"(volume.dims 1)", "(volume.type \"v\")", "(volume.box nil)", "(volume.spacing (list))",
        "(volume.set-box 1 (list 0 0 0 1 1 1))", "(volume.min 1)", "(volume.max 1)",
        "(volume.copy 1)", "(volume.fill 1 0)", "(volume.sample 1 0 0 0)",
        "(volume.sub 1 (list 0 0 0) (list 1 1 1))", "(volume.to-list 1)"})
    EXPECT_ERROR(call, "TypeError", "expected a volume, got ");
  EXPECT_ERROR("(volume.dims)", "TypeError", "volume.dims: ");
}

// A filter written in the language: what V1 is for.
TEST_P(VolumeValueTest, AFilterIsAProgram) {
  EXPECT_EQ(clew("defun blur-x (v)\n"
                 "  out <- volume.copy v\n"
                 "  d <- volume.dims v\n"
                 "  for z (collections.range d[2])\n"
                 "    for y (collections.range d[1])\n"
                 "      for x (collections.range 1 {d[0] - 1})\n"
                 "        out[x, y, z] <- {v[x - 1, y, z] + v[x, y, z] + v[x + 1, y, z]} / 3\n"
                 "  out\n"
                 "v <- volume.from-list (list 5 1 1) \"float\" (list 0 0 3 0 0)\n"
                 "list (volume.to-list (blur-x v)) (volume.to-list v)\n"),
            "((0 1 1 1 0) (0 0 3 0 0))");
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

} // namespace

TEST(VolumeMemory, EachBufferIsCheckedBeforeItIsMade) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("big").data(boost::any(
      volume_ptr(std::make_shared<cvc::volume>(app, cvc::dimension(64, 64, 64), cvc::Float))));
  std::size_t limit = 1 << 20; // a 64x64x64 float volume is exactly this many bytes
  const auto got = [&](const std::string &s) { return outcome(app, s, {}, 0, limit); };
  EXPECT_EQ(got("(volume.type (volume.new (list 64 64 64) \"float\"))"), "\"float\"");
  for (const char *over :
       {"(volume.new (list 64 64 65) \"float\")", "(volume.new (list 1048576 1048576 1) \"float\")",
        "(volume.to-list (state-data-get \"big\"))"})
    EXPECT_NE(got(over).find("allocation limit"), std::string::npos) << over << " => " << got(over);
  limit = (1 << 20) - 1;
  EXPECT_EQ(got("(at (state-data-get \"big\") 1 1 1)"), "0") << "reading makes no copy";
  EXPECT_EQ(got("(volume.type (volume.copy (state-data-get \"big\")))"), "\"float\"")
      << "nor does volume.copy, until one of the two is written";
  for (const char *over : {"(begin (set v (state-data-get \"big\")) (<- v[0, 0, 0] 1))",
                           "(volume.fill (state-data-get \"big\") 1)",
                           "(volume.sub (state-data-get \"big\") (list 0 0 0) (list 64 64 64))"})
    EXPECT_NE(got(over).find("allocation limit"), std::string::npos) << over << " => " << got(over);
}

TEST(VolumeMemory, KeptVolumesCountAgainstMaxMemory) {
  cvc::app app;
  execute_options opts;
  opts.max_memory = 1 << 20;
  // 40 volumes of 64 KiB: two and a half times the budget.
  const std::string kept =
      outcome(app,
              "(begin (set keep (list)) (for i (range 40) (append keep "
              "(volume.new (list 64 64 16) \"unsigned char\"))) (length keep))",
              opts);
  EXPECT_TRUE(kept == "killed" || kept.find("allocation limit") != std::string::npos) << kept;
  EXPECT_EQ(outcome(app,
                    "(begin (for i (range 40) (set v (volume.new (list 64 64 16) "
                    "\"unsigned char\"))) (volume.dims v))",
                    opts),
            "(64 64 16)")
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

TEST(VolumeMemory, AVolumesShareIsItsBuffer) {
  cvc::app app;
  constexpr std::size_t bytes = 32 * 32 * 32 * 4;
  const process empty = proc_holding({});
  const auto share = [&](const process &p) {
    return measure_heap_share(p) - measure_heap_share(empty);
  };
  {
    const process p = proc_holding({{"v", made(app, "(volume.new (list 32 32 32) \"float\")")}});
    EXPECT_GE(share(p), bytes);
    EXPECT_LT(share(p), bytes + 1024);
  }
  {
    // A copy shares the buffer until one of the two is written: counted once between them.
    value_t pair = made(app, "(begin (set v (volume.new (list 32 32 32) \"float\")) "
                             "(list v (volume.copy v)))");
    const process p = proc_holding({{"vs", std::move(pair)}});
    EXPECT_GE(share(p), bytes);
    EXPECT_LT(share(p), bytes + 2048);
  }
  {
    // Nor does setting one's box part them: two volumes over one buffer.
    value_t pair = made(app, "(begin (set v (volume.new (list 32 32 32) \"float\")) "
                             "(set w (volume.copy v)) (volume.set-box w (list 0 0 0 1 1 1)) "
                             "(list v w))");
    const process p = proc_holding({{"vs", std::move(pair)}});
    EXPECT_GE(share(p), bytes);
    EXPECT_LT(share(p), bytes + 2048);
  }
  {
    value_t pair = made(app, "(begin (set v (volume.new (list 32 32 32) \"float\")) "
                             "(set w (volume.copy v)) (<- w[0, 0, 0] 1) (list v w))");
    const process p = proc_holding({{"vs", std::move(pair)}});
    EXPECT_GE(share(p), 2 * bytes);
  }
  // Read from state: not the program's, until it writes to it.
  cvc::state::instance(app)("v").data(boost::any(
      volume_ptr(std::make_shared<cvc::volume>(app, cvc::dimension(32, 32, 32), cvc::Float))));
  {
    const process p = proc_holding({{"v", made(app, "(state-data-get \"v\")")}});
    EXPECT_LT(share(p), 1024u);
  }
  {
    const process p = proc_holding(
        {{"v", made(app, "(begin (set v (state-data-get \"v\")) (<- v[0, 0, 0] 1) v)")}});
    EXPECT_GE(share(p), bytes);
  }
}

// --- sliced work -------------------------------------------------------------------------------

TEST(VolumeSlices, LongWorkIsSplitAcrossSteps) {
  cvc::app app;
  auto v = std::make_shared<cvc::volume>(app, cvc::dimension(32, 32, 8), cvc::UShort);
  for (std::uint64_t i = 0; i < 32 * 32 * 8; ++i)
    (*v)(i, static_cast<double>(i));
  cvc::state::instance(app)("v").data(boost::any(volume_ptr(v)));
  // Every function that walks a buffer, at one node a step and at none (all at once).
  const std::string script =
      "(begin (set v (state-data-get \"v\")) (set out (list (volume.min v) (volume.max v))) "
      "(<- v[0, 0, 0] 9000) (append out (volume.max v)) (append out v[0, 0, 0]++) "
      "(set s (volume.sub v (list 30 31 6) (list 2 1 2))) (append out (volume.to-list s)) "
      "(append out (volume.to-list (volume.from-list (list 3 1 1) \"int\" (list 7 8 9)))) "
      "(set n (volume.new (list 16 16 4) \"double\")) (volume.fill n 1.5) "
      "(append out (volume.min n)) (append out (volume.max n)) out)";
  const std::string want = "(0 8191 9000 9000 (7166 7167 8190 8191) (7 8 9) 1.5 1.5)";
  EXPECT_EQ(outcome(app, script, {}, 0), want);
  EXPECT_EQ(outcome(app, script, {}, 1), want);
  EXPECT_EQ(outcome(app, script, {}, 7), want);
  // Sliced, the work is steps of the program's own, so its step limit covers it.
  execute_options few;
  few.max_steps = 100;
  EXPECT_EQ(outcome(app, "(volume.type (volume.new (list 64 64 64) \"float\"))", few, 0),
            "\"float\"");
  EXPECT_EQ(outcome(app, "(volume.type (volume.new (list 64 64 64) \"float\"))", few, 1), "killed");
}

// Two processes of one group share a volume (a fork shares what its parent holds). While one
// waits on the slices of its first write's copy, the other writes: neither write is lost.
TEST(VolumeSlices, TwoWritersOfOneVolumeKeepBothWrites) {
  cvc::app app;
  cvc::state::instance(app)("v").data(boost::any(
      volume_ptr(std::make_shared<cvc::volume>(app, cvc::dimension(32, 32, 4), cvc::Int))));
  EXPECT_EQ(outcome(app,
                    "(begin (set v (state-data-get \"v\")) (set child (fork)) "
                    "(for i (range 50) v[0, 0, 0]++) (if (= child 0) "
                    "(begin (<- v[1, 0, 0] 7) (state-set \"done\" 1)) "
                    "(begin (while (not (state-exists \"done\")) nil) "
                    "(list v[0, 0, 0] v[1, 0, 0]))))",
                    {}, 1),
            "(100 7)");
}

// --- crossings: each gives the value an object of its own --------------------------------------

namespace {

value_t a_volume(cvc::app &app) {
  return made(app, "(begin (set v (volume.new (list 2 2 2) \"int\")) (<- v[0, 0, 0] 1) v)");
}

} // namespace

TEST(VolumeCrossings, EveryCopyHasAnObjectOfItsOwn) {
  cvc::app app;
  const value_t v = a_volume(app);
  const value_t holder = make_list({v, make_dict({{"v", v}})});
  for (const copy_mode mode : {copy_mode::share, copy_mode::isolate, copy_mode::store}) {
    const auto job = make_copy_job(holder, mode, "test");
    const value_t copy = run_to_completion(nullptr, *job);
    const auto &items = *std::get<list_ptr>(copy.v);
    const value_t &nested = std::get<dict_ptr>(items[1].v)->front().second;
    EXPECT_NE(object_of(items[0]), object_of(v)) << "an object of its own";
    EXPECT_EQ(object_of(items[0]), object_of(nested)) << "one, reached twice";
    EXPECT_EQ(held_by(items[0]), held_by(v)) << "the voxels are shared until a write";
    EXPECT_EQ(object_of(items[0])->type_name, "cvc::volume");
  }
  const auto root_copy = make_copy_job(v);
  EXPECT_NE(object_of(run_to_completion(nullptr, *root_copy)), object_of(v));
}

// A kernel reads its argument on another thread while the program writes the volume it passed.
TEST(VolumeCrossings, AKernelReadsTheVolumeAsItWasPassed) {
  cvc::app app;
  app.computePool();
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
        const auto held = boost::any_cast<volume_ptr>(v->payload);
        for (std::uint64_t i = 0; i < 8; ++i)
          sum += (*held)(i);
      } while (!release && std::chrono::steady_clock::now() < end);
      return value_t(sum);
    };
  });
  builtins::register_fn(opts.env, "release", [&release](std::span<const value_t>) {
    release = true;
    return nil_value();
  });
  const int pid = sched.execute(
      std::string("(begin (set v (volume.from-list (list 2 2 2) \"int\" (list 1 1 1 1 1 1 1 1))) "
                  "(set f (sum-async v)) (for i (range 200) (<- v[i % 2, 1, 1] i)) (release) "
                  "(list (await f) v[0, 1, 1] v[1, 1, 1]))"),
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
  EXPECT_EQ(to_string(*got), "(8 198 199)");
}

TEST(VolumeCrossings, ASnapshotKeepsAliases) {
  cvc::app app;
  const value_t v = a_volume(app);
  cvc::state &node = cvc::state::instance(app)("snap");
  encode_value(node, make_list({v, v}));
  const value_t back = decode_value(node);
  const auto &items = *std::get<list_ptr>(back.v);
  EXPECT_EQ(object_of(items[0]), object_of(items[1])) << "one volume, held twice";
  EXPECT_NE(object_of(items[0]), object_of(v));
  EXPECT_EQ(to_string(back), "(#<volume 2x2x2 int> #<volume 2x2x2 int>)");
}

// Between a guest or a sandbox and its host (value_cbor.h).
TEST(VolumeCrossings, AHandleIsAnObjectOfItsOwn) {
  struct one_handle final : cbor_handles {
    data_object_ptr obj;
    std::uint64_t put(const data_object_ptr &o) override {
      obj = o;
      return 7;
    }
    data_object_ptr get(std::uint64_t) const override { return obj; }
  } handles;
  cvc::app app;
  const value_t v = a_volume(app);
  cbor_options opts;
  opts.handles = &handles;
  const std::string text = encode_cbor(v, opts);
  EXPECT_NE(handles.obj, object_of(v));
  EXPECT_EQ(held_by(value_t(handles.obj)), held_by(v));
  const value_t back = decode_cbor(text, opts);
  EXPECT_NE(object_of(back), handles.obj);
  EXPECT_EQ(held_by(back), held_by(v));
}

// A volume held by a process outside the moving group is shared, as a list is: the group stays.
TEST(VolumeCrossings, AVolumeHeldOutsideKeepsAGroupFromMoving) {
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
  value_t v = a_volume(app);
  const auto p = proc(1, v), q = proc(2, v);
  v = nil_value();
  const process *both[] = {p.get(), q.get()}, *one[] = {p.get()}, *other[] = {q.get()};
  EXPECT_TRUE(check_isolated(both)) << "held by the members only";
  isolation_options reach;
  reach.how = isolation_options::mode::reach;
  reach.outsiders = other;
  for (const isolation_options &o : {isolation_options{}, reach}) {
    const isolation_report r = check_isolated(one, o);
    EXPECT_EQ(r.what, isolation_report::verdict::shared) << r.message();
    EXPECT_STREQ(r.kind, "volume");
    EXPECT_EQ(r.path, "global_env.v");
  }
}
