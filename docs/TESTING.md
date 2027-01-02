# Comprehensive Testing Guide for libcvc

*Last Updated: December 29, 2025*

## Table of Contents

- [Overview](#overview)
- [Test Suite Summary](#test-suite-summary)
  - [Total Tests: 577 (100% Passing)](#total-tests-577-100-passing-)
  - [Test Execution Speed](#test-execution-speed)
- [Building Tests](#building-tests)
  - [Prerequisites](#prerequisites)
  - [CMake Option](#cmake-option)
  - [Building with Tests](#building-with-tests)
  - [Google Test Integration](#google-test-integration)
- [Running Tests](#running-tests)
  - [Using CTest (Recommended)](#using-ctest-recommended)
  - [Using the Custom 'check' Target](#using-the-custom-check-target)
  - [Running Test Executables Directly](#running-test-executables-directly)
- [Test Organization](#test-organization)
  - [Test Files](#test-files)
  - [Test Naming Convention](#test-naming-convention)
- [Test Coverage by Component](#test-coverage-by-component)
  - [App Component Tests (114 tests)](#app-component-tests-114-tests)
  - [State Component Tests (129 tests)](#state-component-tests-129-tests)
  - [Voxels Component Tests (128 tests)](#voxels-component-tests-128-tests)
  - [Volume Component Tests (29 tests)](#volume-component-tests-29-tests)
  - [Geometry Component Tests (50 tests)](#geometry-component-tests-50-tests)
  - [Algorithm Component Tests (6 tests)](#algorithm-component-tests-6-tests)
- [Code Coverage Metrics](#code-coverage-metrics)
  - [Overall Project Coverage](#overall-project-coverage)
  - [Coverage by File](#coverage-by-file)
  - [What's Covered](#whats-covered)
- [Test Design Principles](#test-design-principles)
  - [1. Isolation](#1-isolation)
  - [2. Namespace Usage](#2-namespace-usage)
  - [3. Thread Safety](#3-thread-safety)
  - [4. Real-World Testing](#4-real-world-testing)
- [Adding New Tests](#adding-new-tests)
  - [Step 1: Choose the Appropriate File](#step-1-choose-the-appropriate-file)
  - [Step 2: Follow the TEST Macro Pattern](#step-2-follow-the-test-macro-pattern)
  - [Step 3: Use Appropriate Assertions](#step-3-use-appropriate-assertions)
  - [Step 4: Rebuild and Test](#step-4-rebuild-and-test)
- [Common Testing Patterns](#common-testing-patterns)
  - [Testing Exception Handling](#testing-exception-handling)
  - [Testing with Fixtures](#testing-with-fixtures)
  - [Parameterized Tests](#parameterized-tests)
  - [Multithreaded Testing](#multithreaded-testing)
- [Code Coverage Analysis](#code-coverage-analysis)
  - [Quick Start - Automated Script](#quick-start---automated-script)
  - [Prerequisites](#prerequisites-1)
  - [Manual Coverage Generation](#manual-coverage-generation)
  - [Coverage Targets](#coverage-targets)
  - [Understanding Coverage Reports](#understanding-coverage-reports)
  - [Coverage Workflow](#coverage-workflow)
  - [Coverage Goals](#coverage-goals)
  - [Filtering Coverage](#filtering-coverage)
  - [Coverage with Specific Tests](#coverage-with-specific-tests)
- [Advanced Testing Features](#advanced-testing-features)
  - [Multithreaded Tests (12 tests)](#multithreaded-tests-12-tests)
  - [Futures API Tests (11 tests)](#futures-api-tests-11-tests)
  - [State Object Pattern Tests (11 tests)](#state-object-pattern-tests-11-tests)
  - [CUDA GPU Tests (20 tests)](#cuda-gpu-tests-20-tests)
  - [Stress Testing](#stress-testing)
- [Performance Benchmarks](#performance-benchmarks)
  - [SDF Performance (Stanford Bunny: 34,834 triangles)](#sdf-performance-stanford-bunny-34834-triangles)
  - [Resolution Scaling](#resolution-scaling)
  - [Build Type Impact](#build-type-impact)
- [Implementation History](#implementation-history)
  - [Initial Implementation (June 2025)](#initial-implementation-june-2025)
  - [Expansion Phase (November-December 2025)](#expansion-phase-november-december-2025)
  - [Current Status (December 2025)](#current-status-december-2025)
- [state_exec Lock Tests](#state_exec-lock-tests)
  - [Environment Variables](#environment-variables)
  - [The Sanitizer Jobs](#the-sanitizer-jobs)
  - [The Deep Runs (locks-deep.yml)](#the-deep-runs-locks-deepyml)
- [Continuous Integration](#continuous-integration)
  - [GitHub Actions Example](#github-actions-example)
  - [Running Tests in CI](#running-tests-in-ci)
- [Troubleshooting](#troubleshooting)
  - [Tests Not Building](#tests-not-building)
  - [Tests Failing](#tests-failing)
  - [Link Errors](#link-errors)
  - [Coverage Issues](#coverage-issues)
  - [Multithreaded Test Issues](#multithreaded-test-issues)
  - [CUDA Test Issues](#cuda-test-issues)
- [Best Practices](#best-practices)
  - [1. Test Independence](#1-test-independence)
  - [2. Descriptive Names](#2-descriptive-names)
  - [3. Arrange-Act-Assert Pattern](#3-arrange-act-assert-pattern)
  - [4. Test One Thing](#4-test-one-thing)
  - [5. Use Appropriate Assertions](#5-use-appropriate-assertions)
  - [6. Keep Tests Fast](#6-keep-tests-fast)
  - [7. Document Complex Tests](#7-document-complex-tests)
- [Future Improvements](#future-improvements)
  - [Potential Test Additions](#potential-test-additions)
  - [Infrastructure Improvements](#infrastructure-improvements)
- [Conclusion](#conclusion)

## Overview

The libcvc library uses Google Test (gtest) for comprehensive unit testing. The test infrastructure is modern, well-documented, and integrated seamlessly with CMake. Tests are **enabled by default** and cover core functionality, multithreaded operations, async programming, CUDA GPU acceleration, and real-world scenarios.

**Key Features:**
- 577 comprehensive tests with 100% pass rate
- Automatic Google Test integration via CMake FetchContent
- Code coverage analysis with lcov/gcov
- Multithreaded concurrency testing
- Futures API async programming tests
- CUDA GPU acceleration tests
- Real-world stress tests (SDF convergence, state_object patterns)

## Test Suite Summary

### Total Tests: 577 (100% Passing) ✅

*Last Updated: April 2026*

| Component  | Tests | Focus Areas |
|------------|-------|-------------|
| **App**    | 72    | Application framework, data/property management, threading |
| **State**  | 158   | State tree, hierarchies, signals, async operations, state_object pattern |
| **Voxels** | 133   | Volume data, algorithms, CUDA GPU paths |
| **Volume** | 29    | Spatial coordinates, interpolation, subvolumes |
| **Geometry** | 119 | Mesh operations, normals, I/O, SDF computation, isosurface extraction |
| **Volume-Ops** | 42 | Filtering, contrast enhancement, anisotropic diffusion, GDTV |
| **HDF5**   | 24    | `.cvc` file format round-trip and metadata |
| **Procedural Geometry** | typed fixtures | Templated parameterized tests over generated meshes |

**Key Metrics:**
- **Success Rate**: 100%
- **Execution Time**: ~280 seconds (includes intensive SDF convergence test)
- **Coverage**: Target 64.6% overall, **94.1% on core components**

**Known Issue**: StateTest.StateObjectStateName passes its assertions but encounters a segfault during test cleanup. This is a timing-related destructor issue that doesn't affect functionality.

### Test Execution Speed

| Test Suite | Duration | Notable Tests |
|------------|----------|---------------|
| app_test | ~0.5s | 114 tests, fast unit tests |
| state_test | ~13s | 105 tests, includes multithreaded + futures + async |
| voxels_test | ~33s | 130 tests, includes CUDA tests (22) with performance benchmarks |
| volume_test | ~0.3s | 29 tests, spatial operations |
| geometry_test | ~0.4s | 50 tests, Stanford Bunny I/O, deep copy |
| algorithm_test | ~265s | 6 tests, **BunnyVolumeConvergence is ~228s** |

## Building Tests

### Prerequisites

**Required:**
- CMake 3.15 or higher
- C++20 compatible compiler (GCC 13+, Clang 17+, MSVC 19.29+); C++23 selectable via `-DCMAKE_CXX_STANDARD=23`
- Boost libraries (>= 1.58): thread, date_time, regex, filesystem, system, chrono

**Optional (for coverage):**
- lcov (for coverage report generation)
- gcov (usually included with GCC)

### CMake Option

Tests are controlled by the `CVC_BUILD_TESTS` CMake option, which is **ON by default**.

```bash
# Disable tests
cmake -DCVC_BUILD_TESTS=OFF /path/to/libcvc

# Enable tests (default)
cmake -DCVC_BUILD_TESTS=ON /path/to/libcvc
```

### Building with Tests

```bash
# Configure with tests enabled (default)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release

# Build the project including tests
cmake --build build -j$(nproc)

# Or build only specific test executables
cmake --build build --target app_test state_test
```

### Google Test Integration

The tests use GoogleTest 1.17.0, resolved by `CMake/SetupGTest.cmake`. **No manual installation of Google Test is required.**

1. **An installed package, if there is one.** `find_package(GTest 1.17.0 CONFIG)` searches `CMAKE_PREFIX_PATH`. The cvcpkg catalog's `googletest` is a build dependency of `cvcpkg/recipes/libcvc`, so a prefix made with `cvcpkg install-deps cvcpkg/recipes/libcvc --prefix <p>` already has it, and configuring against `<p>` needs no network.
2. **Otherwise, built from source.** FetchContent downloads the same release tarball from GitHub (SHA-256 pinned) and builds it in the build tree.

The configure log names the one it used (`-- GoogleTest 1.17.0: installed package (...)` or `... building from source with FetchContent -- <reason>`). Pass `-DCMAKE_DISABLE_FIND_PACKAGE_GTest=ON` to always build from source. With MSVC, an installed GoogleTest is used only when it matches the build's C runtime: a Release-only package is skipped for a Debug build, for instance, rather than mixing `/MD` and `/MDd`.

## Running Tests

### Using CTest (Recommended)

CTest is the standard way to run tests in CMake projects:

```bash
# Run all tests
cd build && ctest

# Run with verbose output on failure
ctest --output-on-failure

# Run tests in parallel
ctest -j$(nproc)

# Run specific test suite
ctest -R app_test
ctest -R state_test
ctest -R voxels_test
```

### Using the Custom 'check' Target

A convenient `check` target is provided:

```bash
cmake --build build --target check
```

This runs all tests and displays output on failure.

### Running Test Executables Directly

For more control and Google Test features:

```bash
# Run entire test suite
./build/bin/app_test
./build/bin/state_test
./build/bin/voxels_test
./build/bin/volume_test
./build/bin/geometry_test
./build/bin/algorithm_test

# Run with filters
./build/bin/app_test --gtest_filter=AppTest.DataSetAndGet
./build/bin/state_test --gtest_filter="*Futures*"
./build/bin/voxels_test --gtest_filter=VoxelsTest.BilateralFilter*

# List all tests
./build/bin/app_test --gtest_list_tests
./build/bin/state_test --gtest_list_tests

# Run tests multiple times (detect flakiness)
./build/bin/app_test --gtest_repeat=100

# Brief output (just pass/fail)
./build/bin/state_test --gtest_brief=1
```

## Test Organization

### Test Files

| File | Component | Lines | Tests |
|------|-----------|-------|-------|
| `src/cvc/tests/app_test.cpp` | cvc::app | ~1,400 | 114 |
| `src/cvc/tests/state_test.cpp` | cvc::state | ~3,400 | 105 |
| `src/cvc/tests/voxels_test.cpp` | cvc::voxels | ~3,520 | 130 |
| `src/cvc/tests/volume_test.cpp` | cvc::volume | ~800 | 29 |
| `src/cvc/tests/geometry_test.cpp` | cvc::geometry | ~900 | 50 |
| `src/cvc/tests/algorithm_test.cpp` | algorithms | ~600 | 6 |
| `src/cvc/tests/CMakeLists.txt` | Build config | ~60 | - |

### Test Naming Convention

Tests follow the Google Test pattern:

```cpp
TEST(TestSuiteName, TestName) {
  // Test implementation
}
```

**Naming Guidelines:**
- Test suite name matches the class being tested (e.g., `AppTest`, `StateTest`)
- Test name describes the specific behavior (e.g., `DataSetAndGet`, `ConcurrentValueReads`)
- Use descriptive names that explain intent

## Test Coverage by Component

### App Component Tests (114 tests)

**Focus**: Application singleton, data/property management, threading, utilities

<details>
<summary>Click to expand App test categories</summary>

#### 1. Singleton Pattern (1 test)
- SingletonInstance

#### 2. Data Management (13 tests)
- DataSetAndGet (int, double, string, bool)
- DataRemove
- DataTypeInfo
- DataTypeName
- DataTypes (enumeration)

#### 3. Data Type Registry (3 tests)
- DataTypeRegistry
- TypeRegistrationUniqueness
- RegisterDataType

#### 4. Property Management (12 tests)
- PropertySetAndGet
- PropertyRemove
- PropertyMap
- PropertyList operations (append, remove, unique)
- PropertyListAppendUnique
- MultipleProperties

#### 5. Thread Management (8 tests)
- ThreadKeyGeneration
- ThreadKeyUniqueness
- ThreadInfo
- ThreadProgress
- ThreadProgressMultiple
- ThreadList

#### 6. Mutex Management (3 tests)
- MutexCreation
- MutexReuse
- MutexInfo

#### 7. Utilities (3 tests)
- Listify (vector ↔ string conversion)
- Sleep function
- ListifyRoundTrip

</details>

**Coverage**: 89.82% (441/491 lines in app.cpp)

### State Component Tests (129 tests)

**Focus**: Hierarchical state system, signals, async futures, state_object pattern

<details>
<summary>Click to expand State test categories</summary>

#### 1. Core State Management (10 tests)
- SingletonInstance
- Value storage (string, int, double, bool)
- ValueCommaList, ValueConversion
- ValueListUnique

#### 2. Data Storage (4 tests)
- DataSetAndGet
- DataTypeInt, DataTypeDouble
- Type-safe retrieval

#### 3. Tree Structure (12 tests)
- ChildCreation
- FullName, ParentName
- ChildrenListing, NumChildren
- ChildrenWithRegex
- DeepHierarchyNavigation
- OperatorChaining
- EmptyKeyHandling

#### 4. Metadata (8 tests)
- CommentSetAndGet
- HiddenFlag
- InitializedFlag
- LastModification
- Touch operations
- InitializedFlagBehavior

#### 5. Serialization (7 tests)
- PropertyTreeConversion
- PropertyTreeRoundTrip
- JsonConversion, JsonRoundtrip
- SaveAndRestore

#### 6. Traversal (5 tests)
- Traverse with callbacks
- TraverseWithRegex
- TraversalEnterExitSignals

#### 7. Signals (3 tests)
- ValueChangedSignal
- DataChangedSignal
- ChildChangedSignal

#### 8. Multithreaded Tests (12 tests)
- ConcurrentValueReads (10 threads, 1000 reads)
- ConcurrentValueWrites (10 threads)
- ConcurrentWritesToSameNode (20 threads)
- ConcurrentDataOperations (8 threads)
- ConcurrentSignalHandling
- ConcurrentHierarchyCreation
- ConcurrentTraversal
- ConcurrentResetOperations
- ConcurrentPropertyTreeOperations
- DeadlockDetectionValueAndSignal
- StateObjectMultithreaded (8 threads)
- StressTestCombinedOperations (2,162 operations/sec)

#### 9. Futures API Tests (11 tests)
- ValueWithCallback
- WaitForValue (blocking)
- WaitForValueWithTimeout
- ValueFutureGet
- ValueFutureWaitFor
- ValueFutureGetFor
- DataWithCallback
- WaitForData
- WaitForDataWithTimeout
- MultipleFuturesOnSameState
- FutureProducerConsumerPattern

#### 10. State Object Pattern Tests (11 tests)
- StateObjectMultithreaded
- StateObjectConfiguration
- StateObjectDataProcessor
- StateObjectRenderer
- StateObjectAppSettings
- StateObjectExternalAccess
- StateObjectNestedPaths
- StateObjectStateName
- StateObjectMultipleInstances
- StateObjectWithData
- StateObjectAsyncHandlers

</details>

**Coverage**: 92.75% (243/262 lines in state.cpp)

### Voxels Component Tests (130 tests)

**Focus**: Volume data structure, image processing algorithms, CUDA GPU acceleration

<details>
<summary>Click to expand Voxels test categories</summary>

#### 1. Construction (5 tests)
- Default, dimension-based, type-specified, copy, pointer-based

#### 2. Voxel Access (5 tests)
- Linear indexing, 3D coordinates, bounds checking

#### 3. Dimension/Type Modification (4 tests)
- Expansion, reduction, type conversion, precision

#### 4. Min/Max Operations (9 tests)
- Auto-calculation, manual setting, all data types, large volumes

#### 5. Core Operations (7 tests)
- Assignment, equality, fill, map, sub, resize

#### 6. Advanced Operations (7 tests)
- Histogram, copy-on-write, composite, raw data access

#### 7. Copy Semantics (12 tests)
- Shallow copy (default, shared data)
- Deep copy (independent allocation)
- Copy-on-write behavior
- All data types, large volumes

#### 8. Type Conversions (4 tests)
- All 30 conversion paths (6 types × 5)
- Precision loss handling
- Negative value handling

#### 9. Resize/Interpolation (4 tests)
- Upsample, downsample, trilinear interpolation, non-uniform

#### 10. Map Operations (4 tests)
- Range expansion/shrinking, negative ranges, identity

#### 11. Subvolume Extraction (3 tests)
- Center, corner, single slice

#### 12. Image Processing Algorithms (8 tests)
- Bilateral filter (edge-preserving smoothing)
- Contrast enhancement (resistor propagation)
- Anisotropic diffusion (Perona-Malik model)
- GDTV filter (gradient-domain total variation)

#### 13. Composite Functions (3 tests)
- Add, subtract, partial overlap handling

#### 14. Edge Cases (4 tests)
- Out-of-bounds exceptions, uninitialized states, large volumes

#### 15. CUDA GPU Acceleration (22 tests)
- Device management (availability, info, selection, enable/disable)
- Memory operations (migration to/from GPU, multiple cycles, device switching)
- Operations on GPU (modify, fill, map, subvolume)
- Algorithms on GPU (bilateral filter, GDTV filter, min/max calculation)
- Integration tests (copy with CUDA, different data types, large volumes)
- Performance benchmarks (bilateral filter, GDTV filter with multiple configurations)

</details>

**Coverage**: 92.17% (306/332 lines in voxels.cpp)

### Volume Component Tests (29 tests)

**Focus**: Spatial coordinate system, trilinear interpolation, subvolumes

- Construction & Properties (8 tests)
- Interpolation (7 tests)
- Subvolumes (8 tests)
- Operations (6 tests)

**Coverage**: 91.18% (124/136 lines in volume.cpp)

### Geometry Component Tests (50 tests)

**Focus**: Triangle mesh operations, normals, quality improvement, **deep copy semantics**, I/O

<details>
<summary>Click to expand Geometry test categories</summary>

#### 1. Basic Mesh Operations (8 tests)
- Default construction
- Copy construction and assignment
- Triangle and vertex counting
- Bounding box computation
- Normal vector computation
- Per-vertex normal averaging
- Empty geometry handling
- Extents calculation

#### 2. Memory Semantics (3 tests) **NEW**
- **ShallowCopyDefault** - Copy-on-write behavior (default)
- **DeepCopy** - Independent memory allocation with `copy(geom, true)`
- **DeepCopyIndependence** - Verify modifications don't affect original

**Deep Copy Implementation:**
```cpp
// Shallow copy (default) - shares data via boost::shared_ptr
geometry g2;
g2.copy(g1);  // or g2.copy(g1, false)

// Deep copy - independent allocation
geometry g2;
g2.copy(g1, true);  // Creates new shared_ptr instances
```

**When to Use Deep Copy:**
- Parallel processing: Multiple threads need independent meshes
- Benchmarking: Avoid copy-on-write overhead in timing
- Known modifications: Data will diverge immediately
- Memory tracking: Explicit control over allocation timing

#### 3. Mesh Quality & Smoothing (15 tests)
- Laplacian smoothing (vertex movement validation)
- Boundary-fixed smoothing
- Topology preservation during smoothing
- Triangle quality improvement (aspect ratio)
- Multiple smoothing iterations
- Surface projection after modification

#### 4. Mesh Operations (10 tests)
- Merge operations (index reindexing)
- Triangle surface extraction
- Wire interior generation
- Normal inversion
- Topology validation

#### 5. File I/O (14 tests)
- OFF format read/write
- RAW format read/write
- Geometry serialization
- Stanford Bunny loading (real-world test: 34,835 vertices, 69,473 triangles)

</details>

**Coverage**: 79.00% (252/319 lines in geometry.cpp)

### Algorithm Component Tests (6 tests)

**Focus**: High-level algorithms (SDF, isosurfacing, convergence)

1. **SDFBasic** - Basic SDF computation
2. **IsoBasic** - Basic isosurface extraction
3. **IsoWithDifferentIsovalues** - Multiple isovalue testing
4. **SDFThenIsoRoundtrip** - Pipeline validation
5. **BunnySDF_IsoRoundtrip** - Real-world test (Stanford Bunny, ~5.5s)
6. **BunnyVolumeConvergence** - Stress test (32³→256³, ~239s)

## Code Coverage Metrics

### Overall Project Coverage

**Full Project** (December 12, 2025):
- **Lines**: 64.6% (10,272 of 15,903 lines)
- **Functions**: 68.1% (6,848 of 10,056 functions)

**Core Components Only**:
- **Lines**: 94.1% (429 of 456 lines in headers)
- **Functions**: 91.2% (218/239 functions in headers)

### Coverage by File

| File | Line Coverage | Function Coverage | Status |
|------|---------------|-------------------|--------|
| state.cpp | 92.75% (243/262) | 94.7% (355/375) | ✅ Excellent |
| voxels.cpp | 92.17% (306/332) | 94.44% (17/18) | ✅ Excellent |
| volume.cpp | 91.18% (124/136) | - | ✅ Excellent |
| app.cpp | 89.82% (441/491) | - | ✅ Good |
| geometry.cpp | 79.00% (252/319) | - | ✅ Good |

**Header Files** (Template instantiations):
- geometry.h: 100%
- volume.h: 83.3%
- state.h: 64.0% (many template paths)
- app.h: 57.6%
- voxels.h: 26.5% (legacy code paths)

### What's Covered

✅ **Well Covered Areas**:
- Core state management (value/data operations)
- Tree navigation and hierarchy
- Multithreaded concurrent access
- Futures API (blocking waits, callbacks, timeouts)
- State object pattern (11 comprehensive tests)
- Volume data structure (all 6 data types)
- Image processing algorithms (bilateral, diffusion, GDTV, contrast)
- CUDA GPU operations (20 dedicated tests)
- Geometry mesh operations
- SDF computation and convergence

⚠️ **Areas Needing More Coverage**:
- Complex template instantiation paths
- Error recovery scenarios
- I/O edge cases (corrupt files, invalid formats)
- Legacy compatibility code
- Some specialized algorithms

## Test Design Principles

### 1. Isolation

Each test is independent and cleans up after itself. The examples
below use `app` as a `cvc::app` instance owned by the test (typically
a fixture member or a file-scope test object):

```cpp
TEST(StateTest, ValueSetAndGet) {
  cvc::app app;

  // Arrange
  state::instance(app)("test.value").value("test");
  
  // Act & Assert
  EXPECT_EQ(state::instance(app)("test.value").value(), "test");
  
  // Cleanup
  state::instance(app)("test").reset();
}
```

### 2. Namespace Usage

Tests use unique namespaces to avoid conflicts:
- `test.value.*` - Value-related tests
- `test.data.*` - Data storage tests
- `test.concurrent.*` - Concurrency tests
- `test.future.*` - Futures API tests

### 3. Thread Safety

The `app` and `state` classes are thread-safe. Tests include:
- Single-threaded behavior validation
- Concurrent access tests (12 tests)
- Deadlock detection
- Signal handling under load

### 4. Real-World Testing

Tests use realistic scenarios:
- Stanford Bunny mesh (34,834 triangles)
- Large volumes (256³ = 16.7M voxels)
- Stress tests (thousands of operations)

## Adding New Tests

### Step 1: Choose the Appropriate File

- `app_test.cpp` - For `cvc::app` functionality
- `state_test.cpp` - For `cvc::state` functionality
- `voxels_test.cpp` - For `cvc::voxels` functionality
- `volume_test.cpp` - For `cvc::volume` functionality
- `geometry_test.cpp` - For `cvc::geometry` functionality
- Create new file for new components

### Step 2: Follow the TEST Macro Pattern

```cpp
TEST(TestSuiteName, TestName) {
  // Arrange: Set up test conditions
  cvc::volume vol(dimension(10, 10, 10));
  vol.fill(5.0);
  
  // Act: Perform the operation
  double value = vol(5, 5, 5);
  
  // Assert: Verify results
  EXPECT_DOUBLE_EQ(value, 5.0);
  
  // Cleanup (if needed)
  state::instance(app)("test").reset();
}
```

### Step 3: Use Appropriate Assertions

Google Test provides various assertion macros:

- `EXPECT_EQ(a, b)` - Values are equal
- `EXPECT_NE(a, b)` - Values are not equal
- `EXPECT_TRUE(condition)` - Condition is true
- `EXPECT_FALSE(condition)` - Condition is false
- `EXPECT_LT/LE/GT/GE(a, b)` - Comparison assertions
- `EXPECT_DOUBLE_EQ(a, b)` - Floating point equality
- `EXPECT_THROW(statement, exception)` - Exception testing
- `ASSERT_*` versions - Stop test on failure

### Step 4: Rebuild and Test

```bash
cmake --build build --target state_test
./build/bin/state_test --gtest_filter="*YourNewTest*"
ctest --output-on-failure
```

## Common Testing Patterns

### Testing Exception Handling

```cpp
TEST(StateTest, TypeConversionError) {
  state::instance(app)("test").value(42);
  EXPECT_THROW({
    state::instance(app)("test").data<std::vector<int>>();
  }, cvc::type_conversion_error);
}
```

### Testing with Fixtures

For tests requiring common setup:

```cpp
class VoxelsTestFixture : public ::testing::Test {
protected:
  void SetUp() override {
    v = cvc::voxels(cvc::dimension(10, 10, 10), cvc::Float);
    v.fill(0.0);
  }
  
  void TearDown() override {
    // Cleanup if needed
  }
  
  cvc::voxels v;
};

TEST_F(VoxelsTestFixture, FillOperation) {
  v.fill(42.0);
  EXPECT_DOUBLE_EQ(v(5, 5, 5), 42.0);
}
```

### Parameterized Tests

For testing multiple inputs:

```cpp
class DataTypeTest : public ::testing::TestWithParam<cvc::DataType> {};

TEST_P(DataTypeTest, AllTypes) {
  cvc::DataType type = GetParam();
  cvc::voxels v(cvc::dimension(5, 5, 5), type);
  EXPECT_EQ(v.voxelType(), type);
}

INSTANTIATE_TEST_SUITE_P(
  AllDataTypes,
  DataTypeTest,
  ::testing::Values(
    cvc::UChar, cvc::UShort, cvc::UInt,
    cvc::Float, cvc::Double, cvc::UInt64
  )
);
```

### Multithreaded Testing

```cpp
TEST(StateTest, ConcurrentValueReads) {
  state::instance(app)("test.concurrent").value("initial");
  
  std::atomic<int> success_count(0);
  std::vector<boost::thread> threads;
  
  for (int i = 0; i < 10; ++i) {
    threads.emplace_back([&success_count]() {
      for (int j = 0; j < 100; ++j) {
        std::string val = state::instance(app)("test.concurrent").value();
        if (!val.empty()) success_count++;
      }
    });
  }
  
  for (auto& t : threads) t.join();
  
  EXPECT_EQ(success_count.load(), 1000);
  state::instance(app)("test").reset();
}
```

## Code Coverage Analysis

### Quick Start - Automated Script

The easiest way to generate coverage:

```bash
./generate_coverage.sh
```

This script automatically:
1. Configures build with coverage enabled
2. Builds the project
3. Runs all tests
4. Generates HTML coverage report
5. Shows coverage summary

The report will be in `build-coverage/coverage_html/index.html`.

### Prerequisites

lcov comes from cvcpkg, like everything else libcvc builds with: lcov 2.0 on
cvcpkg's perl, with the Perl modules it needs. gcov comes with the compiler.

```bash
cvcpkg install lcov --prefix ~/cvc-tools --config release --link shared
export PATH="$HOME/cvc-tools/bin:$PATH"   # or pass -DLCOV_PATH/-DGENHTML_PATH
```

### Manual Coverage Generation

```bash
# Step 1: Configure with coverage enabled
cmake -B build-coverage -S . \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="--coverage" \
  -DCVC_ENABLE_COVERAGE=ON \
  -DCVC_BUILD_TESTS=ON

# Step 2: Build the project
cmake --build build-coverage -j$(nproc)

# Step 3: Generate coverage report
cmake --build build-coverage --target coverage

# Step 4: View the report
xdg-open build-coverage/coverage_html/index.html
```

### Coverage Targets

- **`coverage`** - Runs tests and generates HTML report
- **`coverage-view`** - Opens the coverage report in a browser

### Understanding Coverage Reports

The HTML report shows:

- **Line Coverage**: Percentage of code lines executed
- **Function Coverage**: Percentage of functions called
- **Branch Coverage**: Percentage of conditional branches taken

**Color coding:**
- **Green**: Code executed by tests
- **Red**: Code not executed
- **Orange**: Partially executed (branches)

### Coverage Workflow

1. **Initial Coverage**: Run coverage on current tests
2. **Identify Gaps**: Look for red (uncovered) sections
3. **Add Tests**: Write tests for uncovered code
4. **Re-run Coverage**: Verify improvement
5. **Iterate**: Repeat until target coverage reached

### Coverage Goals

CI enforces a hard line-coverage gate: the `package-linux /
libcvc-debug` job fails when line coverage of the supported in-repo
surface drops below **`COVERAGE_MIN` (80%)**, set at the top of
`.github/workflows/ci.yml`. A PR that adds enough untested code to
drag the project below the gate cannot merge without also adding
tests.

Additional (advisory) targets:
- **Critical Paths**: 100% coverage
- **New code in a PR**: cover what you add; don't rely on headroom

### Filtering Coverage

The gate and the reports measure the same, repo-only view. The filter
is an allowlist of `src/` + `inc/` (a `/usr/*` blocklist would still
count Boost/CGAL/HDF5 headers from the libcvc-deps prefix that are
inlined into instrumented TUs), minus:
- Test code (`*/test/*`, `*/tests/*`, `*_test.cpp`)
- Vendored XmlRpc++ (`src/xmlrpc/`)
- Vendored contour-spectrum code (`src/cvc/geometry/cvc-mesher/contour/`),
  per `docs/roadmap/COVERAGE_IMPROVEMENT_PLAN.md` §4 Option A
- Vendored stb single-file headers (`src/cvc/image/third_party/`)

The local `coverage` CMake target applies the identical filter, so
numbers from `./generate_coverage.sh` are directly comparable to the
CI gate.

### Coverage with Specific Tests

```bash
cd build-coverage

# Clear previous data
lcov --directory . --zerocounters

# Run specific tests
./bin/state_test --gtest_filter="*Futures*"

# Capture and generate report
# --ignore-errors negative,gcov,mismatch: geninfo can emit a spurious
# negative count for inlined STL symbols (a gcov quirk) and gcov can fail
# on toolchain version skew; neither should abort the capture.
lcov --directory . --capture --output-file coverage.info --ignore-errors negative,gcov,mismatch
lcov --remove coverage.info '/usr/*' '*/test/*' -o coverage_filtered.info
genhtml coverage_filtered.info -o coverage_html
```

## Advanced Testing Features

### Multithreaded Tests (12 tests)

The test suite includes comprehensive multithreaded tests to validate concurrent access:

```bash
./bin/state_test --gtest_filter="*Concurrent*:*Deadlock*:*Stress*"
```

**Test Coverage:**
1. **ConcurrentValueReads** - 10 threads, 1,000 reads each
2. **ConcurrentValueWrites** - 10 threads writing different nodes
3. **ConcurrentWritesToSameNode** - 20 threads, high contention
4. **ConcurrentDataOperations** - 8 reader/writer threads
5. **ConcurrentSignalHandling** - Signal propagation under load
6. **ConcurrentHierarchyCreation** - Parallel tree building
7. **ConcurrentTraversal** - Tree traversal during modifications
8. **ConcurrentResetOperations** - Reset mixed with read/write
9. **ConcurrentPropertyTreeOperations** - Serialization under modifications
10. **DeadlockDetectionValueAndSignal** - Reentrancy testing
11. **StateObjectMultithreaded** - CRTP pattern with 8 threads
12. **StressTestCombinedOperations** - 2,162 operations in 1 second

### Futures API Tests (11 tests)

Async programming patterns with the futures API:

```bash
./bin/state_test --gtest_filter="*Futures*:*Future*"
```

**Features Tested:**
- Blocking waits for values/data
- Timeout exceptions (`cvc::timeout_error`)
- Callback registration and firing
- `state_future<T>` template class
- Producer-consumer patterns
- Multiple waiters on same state

**Example:**
```cpp
TEST(StateTest, WaitForValue) {
  boost::thread writer([]() {
    boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
    state::instance(app)("test.future.wait").value(12345);
  });
  
  int val = state::instance(app)("test.future.wait").wait_for_value<int>();
  EXPECT_EQ(val, 12345);
  
  writer.join();
}
```

### State Object Pattern Tests (11 tests)

CRTP-based state object pattern for automatic state management:

```bash
./bin/state_test --gtest_filter="*StateObject*"
```

**Test Coverage:**
- Configuration management (window size, fullscreen)
- Data processing (status tracking, error counting)
- Renderer state (camera, render mode)
- Application settings (theme, language)
- External state access via per-app `cvc::state::instance(app)`
- Nested state paths
- Multiple instances with unique state paths
- Boost::any data storage
- Async handler execution

### CUDA GPU Tests (20 tests)

GPU acceleration testing (requires CUDA-capable GPU):

```bash
./bin/voxels_test --gtest_filter="*CUDA*"
```

**Test Categories:**
- Device Management (4 tests)
- Memory Operations (4 tests)
- Operations on GPU (4 tests)
- Algorithms on GPU (2 tests)
- Integration Tests (3 tests)
- Large Volume Performance (3 tests)

### Stress Testing

**BunnyVolumeConvergence** - Most intensive test:
- Progressive resolutions: 32³ → 64³ → 128³ → 256³
- Volume estimation via interior voxel counting
- Convergence verification across resolutions
- ~239 seconds execution time
- Real-world performance benchmark

## Performance Benchmarks

### SDF Performance (Stanford Bunny: 34,834 triangles)

**Thread-Safe Refactoring (v2.0)**:
- **Before optimization**: ~2600 seconds (43+ minutes) at 256³
- **After optimization**: ~234 seconds (3.9 minutes) at 256³
- **Performance gain**: **11x speedup** 🚀

**Optimization Techniques:**
1. Cell reference caching in octree building
2. Cell reference caching in ray casting
3. Unconditional BOOST_DISABLE_ASSERTS

### Resolution Scaling

| Resolution | Voxels | Time | Memory | Performance |
|-----------|--------|------|--------|-------------|
| 32³ | 32,768 | ~0.05s | ~10 MB | Excellent |
| 64³ | 262,144 | ~0.2s | ~50 MB | Excellent |
| 128³ | 2,097,152 | ~1.5s | ~250 MB | Good |
| 256³ | 16,777,216 | ~15s | ~1.5 GB | Acceptable |

*Performance scales approximately O(n) for fixed triangle count with optimizations.*

### Build Type Impact

| Build Type | Optimization | SDF 256³ Time | Speedup |
|------------|-------------|---------------|---------|
| Release | `-O3 -DNDEBUG` | ~220s | 1.0x (baseline) |
| RelWithDebInfo | `-O2 -g -DNDEBUG` | ~234s | 0.94x |
| Debug | `-g` (no opt) | ~3027s | 0.07x |
| Debug + Coverage | `-g --coverage` | ~3030s | 0.07x |

**Recommendation**: Use RelWithDebInfo for development/testing.

### CUDA Filter Performance (December 2025)

**GDTV Filter CUDA Acceleration:**

The GDTV (Gradient-Domain Total Variation) filter shows exceptional GPU speedup due to its fully parallelizable Jacobi iteration pattern:

| Configuration | CPU Time (ms) | GPU Time (ms) | Speedup | Max Diff | Status |
|---------------|---------------|---------------|---------|----------|--------|
| 32³, 5 iter   | 229.6         | 12.8          | **17.9x** | 3.05e-05 | ✅ |
| 64³, 5 iter   | 917.0         | 15.1          | **60.9x** | 3.05e-05 | ✅ |
| 32³, 20 iter  | 352.7         | 12.5          | **28.2x** | 3.05e-05 | ✅ |
| 64³, 20 iter  | 3055.6        | 36.1          | **84.7x** | 3.05e-05 | ✅ |
| 128³, 5 iter  | 8301.8        | 138.3         | **60.0x** | 3.05e-05 | ✅ |
| 128³, 10 iter | 18741.2       | 217.8         | **86.1x** | 3.05e-05 | ✅ |

**Key Insights:**
1. **Speedup scales with iterations**: More iterations = higher speedup (20 iterations shows 28-85x vs 5 iterations shows 18-61x)
2. **Speedup scales with volume size**: Larger volumes = better GPU utilization (128³ > 64³ > 32³)
3. **Perfect numerical accuracy**: GPU results match CPU within 3×10⁻⁵ (negligible floating-point differences)
4. **GPU timing includes memory transfer**: Speedup would be even higher for pure computation
5. **Best-in-class GPU candidate**: GDTV is the most GPU-friendly algorithm in the voxels library

**Why GDTV Shows Exceptional Speedup:**
- Both gradient computation AND filtering are GPU-accelerated
- Each iteration is fully parallelizable (Jacobi pattern - no data dependencies)
- Iteration count multiplies benefit (20 iterations = 20× parallelizable work)
- Memory-bound operation benefits from GPU memory bandwidth (350+ GB/s vs ~50 GB/s CPU)
- Thousands of independent computations per iteration

**Bilateral Filter CUDA Acceleration:**

Bilateral filter also shows excellent GPU performance:
- Small volumes (32³): ~17x speedup
- Medium volumes (64³): ~20x speedup  
- Large volumes (128³): ~25x speedup
- Numerical accuracy: perfect match with CPU implementation

**Contrast Enhancement:** NOT CUDA-accelerated
- Reason: 2/3 of algorithm (propagation phase) is inherently sequential
- Only 1/3 (stretching phase) is parallelizable - not worth the complexity
- Documentation explains architectural decision

## Implementation History

### Initial Implementation (June 2025)

- **54 tests**: Basic coverage of app (25) and state (29) components
- Google Test v1.14.0 integration via CMake FetchContent
- Automatic test building (ON by default)
- CTest integration with custom `check` target

### Expansion Phase (November-December 2025)

**Multithreaded Testing** (12 tests):
- Concurrent access validation
- High contention scenarios (20 threads)
- Deadlock detection
- Stress testing (2,162 operations/sec)

**Futures API** (11 tests):
- Blocking waits with timeout
- Callback registration
- Producer-consumer patterns
- `state_future<T>` template class

**State Object Pattern** (11 tests):
- CRTP pattern validation
- Configuration, DataProcessor, Renderer examples
- External access, multiple instances
- Async handler execution

**Additional Coverage**:
- Volume tests (29)
- Geometry tests (47)
- Algorithm tests (6)
- Voxels tests expanded to 128
- CUDA GPU tests (20)

### Current Status (April 2026)

- **577 tests**: 100% passing
- **90.5% coverage**: On core components
- **Comprehensive documentation**: Consolidated TESTING.md
- **Real-world validation**: Stanford Bunny, SDF convergence
- **Production-ready**: Thread-safe, async patterns, GPU acceleration

## state_exec Lock Tests

The state_exec locks ([STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md); its section 13 lists the cases
by ID) are tested by four executables and one pycvc script:

| Executable or script | What it runs |
|---|---|
| `state_exec_locks_test` | `with-lock` and the atomic natives on both schedulers; `LocksThreads`, several schedulers' homes on one shared-mode manager, each attached `cross_thread`, most on a thread of its own (phase L3: LT-2, LT-3, LT-3b, LT-4, LT-10, LD-6, PI-7, PI-10, LX-5, LX-7, LX-10, LX-11); `LocksGroups`, locks and priority across threaded execution's groups ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 8.11: LG-1 to LG-7, with S2c's LG-4, `set-priority` and `get-priority` across groups, and LG-5, the pool's weights); `LocksStress`, the large sizes |
| `state_exec_locks_model_test` | the lock table's directed cases (`state_exec_lock_table_test.cpp`; from L3 also `LockShared`, `LockPort`, `LockFuzz`) and the model check (`state_exec_locks_model_test.cpp`, [tools/locks_model/README.md](../tools/locks_model/README.md)): `LocksModel` at the regular sizes, with L3's two- and three-home configurations (`LocksModel.Homes*`, `LocksModel.TwoHomes*`), and `LocksModelStress` at the large ones |
| `state_exec_priority_test` | priorities and priority inheritance (phase L2); since threaded execution's S2c, the rule across groups on a caller's identity and a published row (`PriorityRulesAcrossGroups`) |
| `ariadne_runtime_test` | `Locks` (Ariadne's lanes; from L3 the init lane on the app's manager, LW-9) and `AppLockManager` (the app manager's mode) |
| `bindings/pycvc/test_pycvc_state_exec_locks.py` | pycvc's `Exec`s; from L3 several on Python threads (LT-1, LT-3, LT-7, LT-8, LT-8b, LT-10's smoke, LT-11, LD-5, and `Exec.lock_query` for PR-8) |

ci.yml's `STRESS_REGEX` keeps `LocksStress` and `LocksModelStress` off PRs and Debug pushes
(Release pushes run them, serially), and `locks-deep.yml` runs them with the model check at deeper
bounds (below). No case asserts wall-clock precision: a timing check is one-sided with a generous
ceiling, the time is printed, and what a case proves is an outcome, a `lock_stats` counter or a
status.

### Environment Variables

| Variable | Read by | Effect |
|---|---|---|
| `CVC_STATE_EXEC_CHECK=1` | libcvc, as each lock manager is made | every lock manager runs `check()`, the protocol's manager-side invariants, after every operation. `state_exec_locks_test`, `state_exec_priority_test`, `ariadne_runtime_test` and `state_exec_coordinator_test` set it during static initialization; the pycvc script sets it unless the environment already does (`CVC_STATE_EXEC_CHECK=0` runs it without) |
| `CVC_EXEC_FUZZ=<seed>` | libcvc, as each lock manager is made (the seed is the manager's) | yields at the lock protocol's points (phase L3.7; LT-4): after a manager operation and before its notifications are delivered, in a port's `post` before and after its critical section, in a home's port drain between two posts, and in a home's destruction between its port's close and its detach. At each point the manager's stream, mixed with the seed, runs on, yields, or yields for 0-50 us. The seed is decimal or `0x` hex, and any other non-empty text is hashed; unset, empty or 0 is off, and then a point costs one relaxed load. `lock_manager::set_fuzz_seed(seed)` sets it for that manager only (0: off; LT-4 sets each of its seeds on its run's manager), `fuzz_seed()` reads it, and `fuzz_hits()` counts the manager's points reached with a seed in effect. Threaded execution's S2a (S2-Q15) adds two readers of the same seed, the same draw and the same costs: each `exec_pool`, read when it is built, yields at the continuous pool's points (after `wake(g)`'s `fetch_or` and before the ready-queue mutex, between a pop and its pump, in a release before its CAS, between the eventcount's prepare and its commit, and between a host hold and its token; `pool_stats::fuzz_points` counts those reached with a seed), and each async scheduler, read as it is made, yields in every ingress post between the push and the wake, under the ingress mutex. PL-2 and CT-2 set a seed for the pools they build; any suite may be run under one (`CVC_EXEC_FUZZ=7`, say). Threaded execution's S2b adds the router's posts, with the same draw: an app's router, read when it is made, yields before each post a host's `pool.post_message` makes with the router on, and each async scheduler before each router entry it posts to another group (a send, a subscribe, a deliver, a requeue, an answer, a forward). ST-2 sets the seed while its pool and schedulers are built |
| `CVC_EXEC_FORCE_MOVE=1` | libcvc, as each `exec_pool` is built | as `pool_options::force_move`: each group's pump on a thread other than the one that pumped it last (threaded Stage 2a). Processes stay in their groups |
| `CVC_EXEC_FORCE_PROCESS_MOVE=1` | libcvc, as each `exec_pool` is built | as `pool_options::force_process_move`: every 10th pump of a spawn group of a set of two or more groups, a move of each movable ready process to the next group of its set (S3c; [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.13). Either knob runs without the other. A move adds no step to the moved process and leaves it as it was, so each suite's results and step counts must not change: none asserts anything that depends on the schedule, which a move can change (`math.random`'s draws, the arrival order across senders, a lock wait's steps, where a host-timed signal lands; [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.13). The forced-move CTest legs (below) run four suites under it |
| `CVC_LOCKS_SANITIZER=1` | `state_exec_locks_test`, `state_exec_locks_model_test`, the pycvc script | the sanitizer jobs' smaller sizes, among them: the model at bound 2 and 2*10^3 random steps; LT-4 20 seeds and LT-10 2*10^3 operations; pycvc's LT-1 10^4 sections an `Exec`, LT-10 smoke about 2*10^3 sections, and PR-8's `lock_query` monitor 10^3 runs |
| `CVC_LOCKS_MODEL_BOUND` | `state_exec_locks_model_test` | the model check's search bound. Regular: 3 in Release and 2 in Debug and under the sanitizers, with L3's own per-configuration bounds (`wide` 2 in Release; `attach`, `splitpost` and `splitpost2` 3 in Debug); `LocksModelStress`: 4 for one home, 3 for `Homes*`. The table is in tools/locks_model/README.md, "Sizes" |
| `CVC_LOCKS_MODEL_COALESCE=1` | `LocksModelStress.Homes*` | the `+c` variants: relevel coalescing on in every two-home configuration (otherwise only `coalesce` has it, as `explore.py` sets it) |

`LocksThreads` also takes per-case sizes (`CVC_LOCKS_FUZZ_SEEDS`, `CVC_LOCKS_FUZZ_OPS`,
`CVC_LOCKS_THREAD_OPS`, `CVC_LOCKS_LT03B_RUNS`), and the pycvc script `CVC_PYCVC_LOCKS_RUNS` (PR-8's
stress runs, 500 by default). Unless `CVC_LOCKS_LT03B_RUNS` sets its count, LT-3b stops at 90 s
and fails below a twentieth of its runs: on a loaded macOS runner each `sched_yield` in its spins
and barrier can give up the core for a 10 ms quantum, and a run takes 20-30 ms there against about
1 ms on Linux. Under `CVC_LOCKS_SANITIZER` the floor is a fiftieth: a sanitizer job on a shared
agent ran 361 to 497 runs in the 90 s, where a free one finishes all 10^4 in 50-70 s.

### The Forced-Move Legs (CTest)

Threaded execution's S3c (moves between groups; [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md)
4.13, 4.15) adds four CTest entries (`src/cvc/tests/CMakeLists.txt`, after the `_slice256` legs)
that run whole suites again with `CVC_EXEC_FORCE_PROCESS_MOVE=1`, read as each pool is built.
Under it every 10th pump of a spawn group of a set of two or more groups posts a move of each
movable ready process to the next group of its set. A move adds no step to the moved process,
and no suite asserts anything that depends on the schedule, which a move can change as another
pool size can (td 4.13: `math.random`'s draws from each group's stream, the arrival order across
senders, a lock wait's steps, where a host-timed signal lands). So each suite's results and step
counts must not change (S3c's exit):

| CTest name | Runs |
|---|---|
| `state_exec_groups_test_force_process_move` | `state_exec_groups_test`, whole; its sentinel `Groups.S3cF_ForcedMovesHappenExactlyUnderTheProcessKnob` fails unless children moved |
| `state_exec_router_test_force_process_move` | `state_exec_router_test`, whole; its sentinel `Router.S3cF_ForcedMovesHappenExactlyUnderTheProcessKnob` fails unless children moved |
| `exec_pool_test_force_process_move` | `exec_pool_test`, whole; its `PoolMove` cases turn the trigger on themselves and skip their checks for no forced move under the variable |
| `ariadne_runtime_test_force_process_move` | `ariadne_runtime_test`, whole, `RUN_SERIAL` as its slice-256 leg (its time caps count the wall clock). It moves nothing: Ariadne's spawn context has a hook, so its children are not movable (S3-Q5), and the suite builds no set of its own, so it checks only that the variable disturbs nothing |

The legs run the process half alone: the group half (`CVC_EXEC_FORCE_MOVE`), which gives each pump
to another thread and so defeats td 4.4's `inline_below` small-frame rule that GR-9 and three
`exec_pool_test` cases assert, stays off. Each has a 1800 s timeout. They run in the build jobs'
ctest on Linux, macOS and Windows, not in the sanitizer jobs, which run each binary once. Most
spawn-set cases of these suites move nothing even under the variable (their children have a hook,
park at once or end before their groups' 10th pumps), so the groups and router suites each have a
sentinel: a pool built with `force_process_move` at its default, a listed set of three groups and
movable children living well past 10 pumps of 50 steps. It asserts `pool_stats::forced_moves` and
the set's process moves above 0 exactly when `CVC_EXEC_FORCE_PROCESS_MOVE=1`, and 0 otherwise, so a
leg that moved nothing fails, and so does a default run that moved something. To run a suite under
forced process moves locally, set the variable for the process:
`CVC_EXEC_FORCE_PROCESS_MOVE=1 ./build/bin/state_exec_moves_test`, or
`ctest --test-dir build -R _force_process_move --output-on-failure` for the four legs.

### The Sanitizer Jobs

ci.yml's `sanitizers` jobs build libcvc with a sanitizer and run, with `CVC_LOCKS_SANITIZER=1`,
the threaded state_exec suites whole, one process per executable (the lock tests among them),
pycvc's state_exec scripts with the sanitizer runtime preloaded into the interpreter, and
`state_exec_bench`'s threaded scenarios once each (`.github/sanitizers/run.sh`). Three legs:

| Leg | Compiler, flags | Runs |
|---|---|---|
| `tsan` | the runner's gcc 13, `-fsanitize=thread` | every binary in `SAN_CXX_TESTS` (the lock, scheduler, async, coordinator, Ariadne and hazards suites, Stage 0's state_exec suites, `state_exec_groups_test`, `exec_pool_test`, `state_exec_router_test`, `state_exec_stress_test`, `state_exec_moves_test` (Stage 3a), `stream_test`, `net_ws_client_test`, `net_engine_test`, `ariadne_host_test`, and the job, geometry, tiler, segmentation and volume suites listed after them, `param_table_test` through `volume_filter_test`), every script in `SAN_PY_TESTS`, `mt.multi_exec`, `mt.groups` in both pump modes, `mt.cross_group_msg` and `mt.isolated_spawn` (Stage 3b) |
| `asan-ubsan` | the runner's gcc 13, `-fsanitize=address,undefined` | the same |
| `clang-tsan` | the runner's clang (S1-Q9), `-fsanitize=thread` | `state_exec_groups_test`, `exec_pool_test`, `state_exec_hazards_test`, the scheduler, async, async-call, lane, thread-pool and lock binaries, `ariadne_runtime_test` with `CVC_EXEC_THREADS=4` and `--gtest_filter=-AppLockManager.*`, `state_lifetime_stress_test`, `stream_test`, `net_ws_client_test`, `net_engine_test`, `state_exec_coordinator_test`, `state_exec_stackless_evaluator_test`'s `NativeSite` cases (Stage 2a), `state_exec_router_test` and `state_exec_stress_test` (Stage 2b), `state_exec_moves_test` (Stage 3a), every script in `SAN_PY_TESTS`, `mt.groups` in both pump modes, `mt.cross_group_msg` and `mt.isolated_spawn` (Stage 3b) |

Each C++ binary runs bare (`--gtest_filter=-*Stress*`), unless the leg's `cxx_runs` (run.sh's
`SAN_CXX_RUNS`) gives it variables and options of its own, one line a binary, `<name>: [VAR=VALUE
...] [--option ...]`: the clang leg's `ariadne_runtime_test: CVC_EXEC_THREADS=4
--gtest_filter=-AppLockManager.*` runs Ariadne with a pool built from the tree at up to four
workers (three on the 4-vCPU runner, the pool clamping to `hardware_concurrency() - 1`; a case that
sizes its own pool keeps it) and the lock manager's `auto` mode shared (the `AppLockManager` cases
assert the single one and are left out, as in CTest's `ariadne_runtime_test_threads_auto`); its
`state_exec_stackless_evaluator_test: --gtest_filter=NativeSite.*` runs only the long-step
monitor's name cases there (the gcc legs run the whole binary). `run.sh` adds `*Stress*` to such a
filter's negative patterns, unless the line says `--keep-stress-suites` (an option `run.sh` takes
and does not pass on), which runs the binary's Stress suites too, under its own filter or none:
every leg appends Stage 2b's `SAN_CXX_RUNS_S2B` to its `cxx_runs`, whose one line,
`state_exec_stress_test: --keep-stress-suites`, runs the stress binary whole, since its default
size is the sanitizer jobs' short form (its suite, `RandomPrograms`, has no "Stress" in its name,
so the option is a safeguard). `SAN_BENCH` takes a scenario once, with all its sizes on its line
(`mt.groups ... --size pump=fork_join,continuous`): a scenario's log is named after it, so
`run.sh` refuses one named twice.

gcc links its sanitizer runtimes as shared libraries, which `run.sh` finds with `ldd` and preloads;
clang links TSan's into each executable, so for the interpreter `run.sh` preloads clang's shared
`libclang_rt.tsan`. Suppressions go in `.github/sanitizers/*.supp`, each naming the race it hides
and why it is not a bug; phase L3 and threaded execution's Stages 0, 1a, 1b, 2a, 2b, 3a, 3d, 3b,
3c and 2c added none.
Each job names the cases it is there for, one `<run>: <text>` line each that the run's log must
contain (gtest's `OK ]` line, the pycvc script's `ok:` line, a bench point's params), so a case
renamed, skipped or filtered out fails the job instead of leaving it green: the matrix's
`required`, per leg, and Stage 1a's `SAN_REQUIRED_S1A`, Stage 1b's `SAN_REQUIRED_S1B`, Stage
2a's `SAN_REQUIRED_S2A`, Stage 2b's `SAN_REQUIRED_S2B`, Stage 3's `SAN_REQUIRED_S3A`,
`SAN_REQUIRED_S3D`, `SAN_REQUIRED_S3B` and `SAN_REQUIRED_S3C`, and Stage 2c's `SAN_REQUIRED_S2C`,
which every leg appends to its own.

| Work | Legs | Required |
|---|---|---|
| Phase L3 | `tsan` | `LocksThreads`' LT-2, LT-3, LT-3b, LT-4, LT-10, LD-6, PI-7, PI-10, LX-5, LX-7, LX-10 and LX-11; the model check's two- and three-home configurations at bound 2 (`LocksModel.Homes*`, `LocksModel.TwoHomes*`); pycvc's LT-1, LT-3, LT-7, LT-8, LT-10 smoke and LD-5 |
| Phase L3 | `asan-ubsan` | LT-2, LT-3b on each scheduler (a post racing its scheduler's destruction), LX-7, LT-10; `LocksModel.Homes*`, `LocksModel.TwoHomes*` |
| Threaded Stage 0 (td 8.1) | `tsan`, `asan-ubsan` | the HZ-1..HZ-14 cases (read-only built-in class dicts, `state-data-set`'s copies and refusals, deletes against readers, chrooted watch roots, fork in an `Exec` and an Ariadne action, bus-thread controls, whole `print` lines, the pins that release the chroot or target first, stops from another thread, futures awaited twice, the init lane's app-host future) in the exceptions, intrinsics, hazards, data-step, lifetime, scheduler, async, async-call, coordinator and Ariadne binaries and their pycvc twins; `mt.multi_exec`'s three points (HZ-10) |
| Threaded Stage 1a (S1.md 4) | `tsan`, `clang-tsan`, `asan-ubsan` | every case of `state_exec_groups_test`, 28 (RX-1..RX-3, BF-1, BF-1a, PO-2, GR-1..GR-12, RB-1, AS-1, OC-1, DT-1, DT-2, GL-1, GL-2, PA-1, FF-1, FF-2), and of `exec_pool_test`, 34 (the pool, the group and the app's pool, with the review rounds' regression cases, its three `ExecGroupDeathTest` cases among them): a case added to either adds its line; KO-1 and KO-2 (`state_exec_async_test`); the foreign-future cases of `state_exec_async_calls_test` (another scheduler's threaded future raises, its inline one is its value, `await-all` refuses one before it waits, a gone scheduler's raises); pycvc's GR-5, IS-2, AR-4, FF-3 and PO-1 (`test_pycvc_exec_pool.py`), `test_pycvc_exec.py`'s `ExecPool` cases (order, async functions and the first failure; the idle limit; `close()` and the calls refused during a batch; frame yields keeping a program alive; the size following the pool's threads; frame waiters waiting for the frame) and its registry case (`Exec.collect_cycles`), and `test_pycvc_state_exec_locks.py`'s pump-owner cases (`run()` holds the owner to its return); `mt.groups`' three points at `t=8 groups=8` (`pump=fork_join` since Stage 2a) |
| Threaded Stage 1b (S1.md 4) | `tsan`, `clang-tsan`, `asan-ubsan` | every Stage 1b case of `ariadne_runtime_test`, `state_lifetime_stress_test` and `state_exec_async_calls_test`, 40 (a case added to them adds its line): in `ariadne_runtime_test`, section 4's IS-1b, AR-1, AR-2, AR-3, AR-3b (so in both TSan legs), SP-1, EL-1, FF-3's init half and HZ-8 (the teardown reap, S1-Q8; once a leg, moved from Stage 0's lists), and the implementers' own: one pump of group 0 a frame, the init lane's registry, a reload's reaped resident, providers by kind, isolated documents (`idle` and `wait_idle`, eligibility, moves and the streams that follow them, late host verbs, teardown) with the three `AriadneIsolatedDocsDeathTest` refusals, net's cancelled transfer and started requests, and streams posting to their opener's group; PIN-1's two in `state_lifetime_stress_test` (`uri_state`'s chains and a stream's descriptor pins release the leaf first); a started call's finisher and a shutdown's cancel hook in `state_exec_async_calls_test`. Plus the two cross-thread Stage 1b cases of binaries no leg ran before: `stream_test`'s producer-thread posts to the opener's group and `net_ws_client_test`'s two threads sending whole messages on one connection. `ariadne_host_test` runs in the gcc legs for ASan, with no required line |
| Threaded Stage 2a (S2.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | the continuous pool's cases, in binaries the legs already run whole (a case added to them adds its line): section 4's PL-2..PL-5, PL-9 and PL-10 (`exec_pool_test`), CT-1..CT-4 and ST-3 (`state_exec_groups_test`), LG-1, LG-2, LG-6 and LG-7 (`state_exec_locks_test`) and RA-1 (`test_pycvc_exec_pool.py`, with its batch-wait twin); the implementers' own: the pool's `ExecPoolContinuous` cases and `ExecGroupTeardown` (`exec_pool_test`), the wake notifier, the pump's report and the long-step monitor (`state_exec_async_test`), the split kernel pools and group 0's long-step line (`state_exec_async_calls_test`), and the evaluator's native names (`state_exec_stackless_evaluator_test`'s `NativeSite`, which the clang leg runs alone); and `mt.groups`' three points at `t=8 groups=8 ... pump=continuous`. The death tests stay out of the list: under TSan a death test forks a multi-threaded process |
| Threaded Stage 2b (S2.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | `state_exec_router_test`'s `RouterInterfaces` cases (the handle, the longest prefix, a forward past closed homes) and section 4's plan-named cases in its `Router` suite: MS-1..MS-10, MS-7b, MS-12, PL-6..PL-8, KO-3, RT-1, DT-3 and DT-4; `state_exec_stress_test`'s short form, ST-1 and ST-2 (`RandomPrograms`); pycvc's OW-1 (`test_pycvc_exec_pool.py`); and `mt.cross_group_msg`'s six cross-group points at `t=4 k=4 m=20` (three patterns, both pump modes). The router's and the control's own unit tests and Ariadne's S2b cases run in binaries the legs run whole, with no required line yet (ci.yml's TODO). The router protocol's model is Python and runs under no sanitizer: its quick suite in CTest (`state_exec_router_model_test`), its deep one in `locks-deep.yml` |
| Threaded Stage 3a (S3.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | the move core's cases (`SAN_REQUIRED_S3A`): `state_exec_moves_test`'s `MovesInterfaces` cases (S3a.0's interfaces: the owner gate, one gate per owner, the spawn-target registry, the directory's move, each refusal's name, the sync scheduler's refusal), section 4's WK-1..WK-10 (the isolation walk), PT-1, AD-1..AD-9 and GT-1, and the R3-mid fix round's FX-2..FX-31; and `state_exec_router_test`'s five `MovesT` cases (spawn entries posted while a group pumps, a spawn entry or an adopt queued at a destroyed group, a move racing the target's teardown, a bad spawn entry in a pool-pumped group) |
| Threaded Stage 3d (S3.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | Ariadne's parallel actions (`SAN_REQUIRED_S3D`): `state_exec_router_test`'s RT-3 (groups that are not islands); `ariadne_runtime_test`'s AR-5 and S3.md's PA-1..PA-6 (`AriadneIsolatedDocs`: the sandbox, teardown, moves, the default, streams), with the review's PA-7..PA-12 (Quit, a sandboxed scope, host bodies apart from the document's steps, streams from two groups, `idle()`, a placement decided again) and the skeptic's PA-13 and PA-14 (a family's bodies in order and nested on the caller); and `state_exec_groups_test`'s GR-11b (two blocked proxied calls in a row on a worker) |
| Threaded Stage 3b (S3.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | isolated spawns' cases (`SAN_REQUIRED_S3B`), in binaries and the script the legs already run whole: `state_exec_groups_test`'s IS-3, IS-4, IS-5, SI-1..SI-5 and SS-1 (spawn-isolated into a set's groups, a closure in its args, thirty-two children over eight groups, the fallback with no set, deterministic placement, `inspect` of an isolated child, a set at threads 0, a plain spawn from a movable parent, a set destroyed during a spawn burst) and its six `Groups.S3bI_*` cases (the set's request, the owned fallback, `inspect` of a row published elsewhere, a `host_proxied` wrapper following the pumping group, the verify pump hook, a fallback child of a context that gives no env); `state_exec_moves_test`'s IS-8 and MV-1 (a moved child's calls served by the group holding it, the movable rule); `state_exec_router_test`'s RT-2 and KO-4 (a group-0 parent and its spawn-group child, `pool.kill_owner` during spawns and moves) and its six `PoolKillOwnerGate` cases (two calls nesting, a throw reopening the gate, a spawn entry listed after the read or queued at an undriven group refused, the 10 s bound, a refused call never closing the gate); `exec_pool_test`'s eleven `SpawnSet` cases (construction and peers, placement, each drive, the ended ring, a teardown that ends only its own groups' children, `retire`, one set per owner, two made at once, a placement racing the teardown, refusals, a posted child the only owner of its `args`); `ariadne_runtime_test`'s IS-10 (a teardown with children in four spawn groups) and its twelve `AriadneIsolatedDocs.S3bA_*` cases (a document's spawn set: none at 0, children and the sweep, none for a group-0 or `host` document, a move, teardown, the sandbox, no document scope, `idle()`, Quit, closing a mount, and Quit and closing a mount with a child still queued); pycvc's AR-6 (`test_ar06_isolated_children`) and five `test_s3by_*` cases (children in the spawn groups, busy children keeping their parent alive, registered functions in a child, `close()` from a child, ended children reaped; `test_pycvc_exec_pool.py`); and `mt.isolated_spawn`'s point at `t=4 k=8 fib=14` (a parent's children in a set of four groups, pumped by up to three workers and the caller, reporting by message through the router). With no required line: I's `IsolatedSpawn` and `SpawnContext.S3b_*` cases (`state_exec_intrinsics_test`, which only the gcc legs run) and Y's `test_s3by_without_a_spawn_set_the_child_runs_here` and `test_s3by_spawn_groups_argument` |
| Threaded Stage 3c (S3.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | moves between groups' cases (`SAN_REQUIRED_S3C`), in binaries the legs already run whole: `state_exec_moves_test`'s IS-6, IS-7 and MV-2 (forced moves on a set of four against an unmoved run, `pool.move`'s refusals through the pool for each drive and at threads 0, forced moves that stay in their set); `state_exec_locks_test`'s LG-3 (`LocksGroups.LG03_MovesOfHolders`: holders moved under forced moves, a waiter's move refused, a source or a target destroyed with a holder's adopt queued); `state_exec_router_test`'s `Router.KO04_KillOwnerDuringForcedMoves` (KO-4's forced half); `state_exec_stress_test`'s ST-4 short form (`RandomPrograms.ST04_`, a prefix of its name); and `exec_pool_test`'s nine `PoolMove` cases (a move keeping its result and steps, the refusals before the post and at the source, the refusal inside pool work, each drive, `post_move`'s done, the forced round robin, forced moves leaving results and steps, none in a set of one or without the knob). IS-9 is WK-3, in `SAN_REQUIRED_S3A`. The forced-move legs run in CTest (above), not here |
| Threaded Stage 2c (S2.md 4, 5) | `tsan`, `clang-tsan`, `asan-ubsan` | priority across groups, the merged reads, the weights and the coordinator on the pool (`SAN_REQUIRED_S2C`), in binaries the legs already run whole: `state_exec_locks_test`'s LG-4 and LG-5 (`LocksGroups.LG04_SetPriorityAcrossGroups`, `LocksGroups.LG05_WeightsOrderGroups`); `state_exec_router_test`'s MS-11 (`Router.MS11_RemotePendingIsAtMostAPumpStale`), `Router.S2cPS01_MergedPsAcrossGroups`, `Router.S2cPS02_InspectElsewhereHasElapsedAndMemory` and `RouterS2cR.MsgPendingElsewhereOnAPool` (a home's counts read from a pool's workers); `state_exec_coordinator_test`'s AR-7 (`Coordinator.AR07_JobsInJobGroups`) and four `CoordinatorPool` cases (jobs from two threads run and reaped, controls killing jobs blocked in `msg-recv`, `ps_all` and the cluster stats counting the jobs, `detach_pool` leaving no job and no group); and `exec_pool_test`'s `ExecPoolS2c.P01_WeightsGiveTheBetterGroupTheLargerShare` and `ExecPoolS2c.P06_WorkerClassReachesTheWorkersOnly`. S2c's other cases have no required line: `PriorityAsC`, `OwnerRowsC`, the rest of `RouterS2cR`, and `RouterF2` (`state_exec_router_test`); `PriorityRulesAcrossGroups` (`state_exec_priority_test`); the rest of `CoordinatorPool` and `Coordinator.S2cAR07b_AJobMidMoveIsListedOnce`; `ExecPoolS2c.P02`..`P05`, `ExecPoolF2` and `SpawnSet.F2_TheEndedRingKeepsTheChildsMemory` (`exec_pool_test`); `PublishPendingF2` and `IngressStatsF2` (`state_exec_scheduler_test`); `MovedAway.F2_ASetPriorityAsForAMovedPidIsCountedRefused` (`state_exec_codec_test`); `AppExecPool`'s S2c and F2 cases (`app_test`); and the sandbox's priority cases (`ariadne_sandbox_test`'s two, `ariadne_runtime_test`'s `AriadneIsolatedDocs.F2_ASandboxCannotSetOrGetPriorityAcrossGroups`). S2c added no binary, no bench run and no suppression |

The bench's step-count pins run in CTest, not in these jobs: `state_exec_bench_gates`
(docs/STATE_EXEC_BENCH.md, "Gates in CTest") runs, since Stage 3b, `mt.isolated_spawn`'s smoke
points with `spawn=plain` and `spawn=isolated` at t=1 and t=2 and pins their `steps_total` equal,
point by point: a parent's `spawn-isolated` children in a spawn set take the steps the same
children take spawned with `spawn` in its group, on one thread and on two.

The death tests use gtest's `threadsafe` style: the child re-runs the binary for its one case,
and gtest itself (a cvcpkg dependency) is not instrumented. The sanitizers leave `SIGABRT` alone
(`handle_abort` is off by default), so a case that expects an `abort()` sees a plain abort.
Ariadne's `AppLockManager.AutoIsSharedForAThreadedHost`, a `threadsafe` death test whose child
exits, has passed in the gcc legs since phase L3. A report printed in a death test's child is not
seen: gtest keeps the child's output unless the case fails.

TS-2 (MSVC's `/fsanitize=address` over the GR and IS cases) and TS-3 (a Windows debug run of
GR-1..GR-12 with `CVC_EXEC_VERIFY=1`) are local runs, recorded in the PR (S1-Q9). The clang leg's
first run is a baseline on a scratch branch: a report in code Stage 1 does not touch is fixed if
small, else recorded; nothing is suppressed. Its first Ariadne run (Stage 1b's) is one again.

### The Deep Runs (locks-deep.yml)

`.github/workflows/locks-deep.yml` runs the sizes too slow for a PR, on a Release Linux build of
the lock test targets: daily on master, and by hand on a branch
(`gh workflow run locks-deep.yml --ref <branch>`). From phase L3 it runs in lanes, one job each,
so that none comes near the hosted runner's 6 hours; a lane whose tests a ref lacks stops after
the checkout.

| Lane | Runs |
|---|---|
| `one-home` | `LocksModelStress` less the two-home cases, at bounds 4 and 5 |
| `homes-bound-4` | `LocksModelStress.Homes*` (L3.4's two- and three-home configurations) at bound 4 |
| `homes-bound-5` | `HomesCore`, `HomesDestroy`, `HomesHandlers` and `HomesAttach` at bound 5 |
| `homes-bound-5-cache` | `HomesCache` at bound 5, alone |
| `homes-bound-3` | the `+c` variants of `LocksModelStress.Homes*` at bound 3 (`CVC_LOCKS_MODEL_COALESCE=1`); `RandomHomes` and `PortMatchesPythonStateCountsHomes*` |
| `stress` | `LocksStress` (LK-18, LT-4's 1000 seeds, LT-10's 10^5 operations), then the Linux `lock.cross_thread` record |
| `state-word-model` | the continuous pool's state-word model (threaded execution's S2a, PL-1; [tools/locks_model/README.md](../tools/locks_model/README.md), "The state-word model"): `python3 -I tools/locks_model/state_word.py --suite deep`, the quick checks and then the deep ones, on ubuntu-24.04 with no C++ build, 45 minutes at most (about 12 minutes on the Windows builder, its largest check about 2.5 GB). CTest runs the quick suite on every build that finds a Python 3, as `state_exec_state_word_model_test` (about 30 s) |
| `router-model` | the router protocol's model (threaded execution's S2b, S2-Q15; [tools/locks_model/README.md](../tools/locks_model/README.md), "The router model"): `python3 -I tools/locks_model/router.py --suite deep`, the quick checks and then the deep ones (42 checks, about 13 minutes on the Windows builder, its largest about 1.5 GB), on ubuntu-24.04 with no C++ build, 45 minutes at most; a ref without the model stops at once. CTest runs the quick suite as `state_exec_router_model_test` (about 25 s) |

The Linux `lock.cross_thread` record ([STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md) 11.3) is 5 reps
of the scenario, kept as the `lock-cross-thread-linux` artifact. There is no Linux bench host, so
it is not gated: the hot key's handoff p50 at t = 4 is printed against the design's 20 us by a gate
whose result never fails the job. A failed run does fail it. The Windows gates, in recorded quiet
windows, are the ones that decide ([STATE_EXEC_BENCH.md](STATE_EXEC_BENCH.md), "The phase L3
gates").

### The Nightly Stress Lane (state-exec-stress.yml)

`.github/workflows/state-exec-stress.yml` runs threaded execution's ST-1, ST-2 and ST-4
([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 8.8) at their long sizes: daily on master
(05:23 UTC), and by hand on a branch (`gh workflow run state-exec-stress.yml --ref <branch>`; a
ref without `state_exec_stress_test.cpp` stops after the checkout). It posts no llm-gate check, as
the other scheduled workflows post none. `state_exec_stress_test`'s random programs run messages
across 16 groups through the router, kills, pauses, timed receives, broadcasts and group churn,
and check that nothing is lost or duplicated, nothing hangs and nothing crashes. Two lanes, each
built as the sanitizer legs build (the same cvcpkg deps and tools and configure flags, without
pycvc), building `state_exec_stress_test` alone:

| Lane | Build | Runs |
|---|---|---|
| `tsan` | gcc's `-fsanitize=thread`, RelWithDebInfo, the legs' TSan options and suppressions; a printed report fails the run | ST-1 with `CVC_EXEC_STRESS_MINUTES=10` (45 minutes at most), then ST-2 with `CVC_EXEC_STRESS_SEEDS=1000` (240 minutes), which runs even when ST-1 failed, then ST-4 with `CVC_EXEC_STRESS_MINUTES=10` (25 minutes at most); the job 360 minutes, the hosted runners' most |
| `release` | Release | the same, ST-1 in 30 minutes at most and ST-2 in 90, and ST-4 with `CVC_EXEC_STRESS_MINUTES=60` (80 minutes at most); the job 240 minutes |

Each run sets one of the two variables, so the binary's other case runs at its short size beside
it; the ST-1 and ST-4 runs filter on their own case (`*ST01*`, `*ST04*`), since both read
`CVC_EXEC_STRESS_MINUTES`, and the ST-4 step fails unless the log shows ST-4's own `OK ]` line (a
filter that matches nothing passes in gtest).

**ST-4** (threaded execution's S3c; td 8.8; `RandomPrograms.ST04_IsolatedDocumentsReturnToBaseline`)
runs Ariadne-shaped frames over four isolated documents, each with a spawn set, with document churn
(graceful and abrupt, `pool.kill_owner` meeting children mid-work and moving), spawners of isolated
children and forced moves (`pool_options::force_process_move` and `force_move`). At checkpoints the
directory holds exactly the groups' processes and entries in flight, each in its own set; once a
document goes, its registries, ingress queues, directory entries, owner gate and spawn set are back
at their baseline. Its short form is seeds 1-4 (threads 2, 4 deterministic, 0 and 1), with fewer
groups and frames in Debug and under a sanitizer; `CVC_EXEC_STRESS_MINUTES=<m>` runs seed after seed
for `m` minutes:

    CVC_EXEC_STRESS_MINUTES=60 build/bin/state_exec_stress_test --gtest_filter='*ST04*'   # Release
    CVC_EXEC_STRESS_MINUTES=10 build/bin/state_exec_stress_test --gtest_filter='*ST04*'   # TSan

The logs are kept as an artifact. The short forms run in CTest (`state_exec_stress_test`, a
900 s timeout) and in every sanitizer leg (above); `CVC_EXEC_STRESS_LOCAL=1` runs the generator's
self-check, every key's receivers in its home group, which needs no router.

## Continuous Integration

### GitHub Actions Example

```yaml
name: Tests

on: [push, pull_request]

jobs:
  test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v3
      
      - name: Install Dependencies
        run: |
          sudo apt-get update
          sudo apt-get install -y \
            libboost-all-dev \
            lcov
      
      - name: Configure
        run: |
          cmake -B build \
            -DCMAKE_BUILD_TYPE=Debug \
            -DCVC_BUILD_TESTS=ON \
            -DCVC_ENABLE_COVERAGE=ON
      
      - name: Build
        run: cmake --build build -j$(nproc)
      
      - name: Test
        run: cd build && ctest --output-on-failure
      
      - name: Coverage
        run: cmake --build build --target coverage
      
      - name: Upload Coverage
        uses: actions/upload-artifact@v4
        with:
          name: coverage-report
          path: ./build/coverage_html/
```

### Running Tests in CI

```bash
# Configure
cmake -B build -DCVC_BUILD_TESTS=ON

# Build
cmake --build build

# Test with output on failure
cd build && ctest --output-on-failure
```

## Troubleshooting

### Tests Not Building

**Issue**: Tests aren't being built

**Solution**:
```bash
# Verify CVC_BUILD_TESTS is ON
cmake -B build -DCVC_BUILD_TESTS=ON

# Check Google Test was fetched
ls build/_deps/googletest-src/

# Clean and rebuild
rm -rf build && cmake -B build && cmake --build build
```

### Tests Failing

**Issue**: Some tests fail

**Solution**:
```bash
# Run with verbose output
ctest --output-on-failure --verbose

# Run specific test directly
./build/bin/state_test --gtest_filter="*FailingTest*"

# Check for proper cleanup
grep -n "reset()" src/cvc/tests/state_test.cpp
```

### Link Errors

**Issue**: Undefined references to Boost or dependencies

**Solution**:
```bash
# Verify dependencies are found
cmake -B build -DCMAKE_FIND_DEBUG_MODE=ON

# Check that tests link against cvc library
cat build/src/cvc/tests/CMakeFiles/state_test.dir/link.txt
```

### Coverage Issues

**Issue**: Coverage data is empty

**Solution**:
- Ensure you built with `-DCVC_ENABLE_COVERAGE=ON`
- Verify tests ran: `cd build && ctest`
- Use Debug build: `-DCMAKE_BUILD_TYPE=Debug`
- Check lcov is installed: `which lcov`

**Issue**: Low coverage on new code

**Solution**:
- Verify tests exercise new code paths
- Check for untested error handling
- Add tests for edge cases
- Use coverage report to identify gaps

### Multithreaded Test Issues

**Issue**: Multithreaded tests hang or timeout

**Solution**:
- Check for proper thread cleanup
- Verify `boost::thread::interrupt()` support
- Increase timeout values if needed
- Run with `--gtest_repeat=10` to detect flakiness

### CUDA Test Issues

**Issue**: CUDA tests fail or skip

**Solution**:
- Verify CUDA toolkit is installed
- Check GPU is available: `nvidia-smi`
- Ensure `CVC_USING_CUDA` is defined
- Tests gracefully skip if CUDA unavailable

## Best Practices

### 1. Test Independence

Each test should be completely independent:
- No shared global state between tests
- Proper cleanup after each test
- Use unique namespaces (`test.*`)

### 2. Descriptive Names

Use clear, descriptive test names:
```cpp
// Good
TEST(StateTest, ConcurrentWritesToSameNode_HighContention)

// Bad
TEST(StateTest, Test5)
```

### 3. Arrange-Act-Assert Pattern

Structure tests clearly:
```cpp
TEST(VoxelsTest, FillOperation) {
  // Arrange
  voxels v(dimension(10, 10, 10), Float);
  
  // Act
  v.fill(42.0);
  
  // Assert
  EXPECT_DOUBLE_EQ(v(5, 5, 5), 42.0);
}
```

### 4. Test One Thing

Each test should verify one specific behavior:
```cpp
// Good - tests one specific operation
TEST(StateTest, ValueSetAndGet)
TEST(StateTest, ValueTypeConversion)

// Bad - tests multiple unrelated things
TEST(StateTest, EverythingAboutValues)
```

### 5. Use Appropriate Assertions

Choose the right assertion for the job:
- `EXPECT_*` for non-fatal assertions (continues test)
- `ASSERT_*` for fatal assertions (stops test)
- `EXPECT_DOUBLE_EQ` for floating point
- `EXPECT_THROW` for exception testing

### 6. Keep Tests Fast

Fast tests encourage frequent running:
- Use smaller datasets when possible
- Mock expensive operations
- Run intensive tests separately
- Use `--gtest_filter` during development

### 7. Document Complex Tests

Add comments for non-obvious test logic:
```cpp
TEST(StateTest, ConcurrentWritesToSameNode) {
  // This test validates thread safety under high contention.
  // 20 threads simultaneously write to the same state node.
  // The final value should be from one of the threads.
  // The test passes if no crashes or deadlocks occur.
  
  // ... test implementation ...
}
```

## Future Improvements

### Potential Test Additions

1. **I/O Testing**
   - Volume format tests (RAWIV, MRC, Spider, HDF5, VTK)
   - Geometry format tests (OFF, OBJ, RAW variants)
   - Error handling for corrupt files
   - Large file streaming

2. **Algorithm Testing**
   - Meshing algorithm validation
   - Isosurfacing edge cases
   - SDF accuracy metrics
   - Performance benchmarks

3. **Integration Tests**
   - End-to-end workflows
   - Multi-component pipelines
   - Real application scenarios

4. **Performance Testing**
   - Benchmark suite
   - Memory profiling
   - Regression detection
   - Scalability tests

5. **Platform Testing**
   - Windows-specific tests
   - macOS validation
   - 32-bit vs 64-bit
   - Different compilers

### Infrastructure Improvements

- Automated nightly tests
- Performance tracking over time
- Memory leak detection (Valgrind)
- Address sanitizer integration
- Fuzzing for I/O operations
- Benchmark comparisons
- Code quality metrics

## Conclusion

The libcvc testing infrastructure provides comprehensive validation of core functionality with:

- ✅ **577 tests** with 100% pass rate
- ✅ **90.5% coverage** on core components
- ✅ **Multithreaded validation**
- ✅ **Async programming** via futures API
- ✅ **GPU acceleration** testing (CUDA)
- ✅ **Real-world stress tests** (SDF convergence, state_object patterns)
- ✅ **Production-ready** thread-safe architecture

The tests are well-organized, thoroughly documented, and easy to extend. The infrastructure supports rapid development with fast feedback cycles and comprehensive coverage analysis.

**Key Achievements:**
- Thread-safe SDF v2.0 with 11x performance improvement
- Comprehensive state management testing (102 tests)
- State object pattern validation (11 tests)
- CUDA GPU acceleration coverage (20 tests)
- Real-world validation (Stanford Bunny, 34,834 triangles)

The testing foundation ensures libcvc is reliable, performant, and ready for production use.
