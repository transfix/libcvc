# Application Framework API (cvc::app)

*Reference for the `cvc::app` context object — the data, properties,
threads, and named-mutex hub used throughout libcvc.*

## Table of Contents

- [Overview](#overview)
- [Quick Start](#quick-start)
- [Constructing an App](#constructing-an-app)
- [Data Management](#data-management)
  - [Basic Data Operations](#basic-data-operations)
  - [Type-Safe Data Access](#type-safe-data-access)
  - [Querying Data by Type](#querying-data-by-type)
  - [Batch Data Operations](#batch-data-operations)
  - [List-Based Data Access](#list-based-data-access)
- [Property Management](#property-management)
  - [Basic Property Operations](#basic-property-operations)
  - [Type Conversion](#type-conversion)
  - [List Properties](#list-properties)
  - [Property-to-Data Bridge](#property-to-data-bridge)
  - [Persistence](#persistence)
- [Thread Management](#thread-management)
  - [Starting Threads](#starting-threads)
  - [Thread Progress Tracking](#thread-progress-tracking)
  - [Thread Information](#thread-information)
  - [Thread Lifecycle Helpers](#thread-lifecycle-helpers)
  - [Waiting for Threads](#waiting-for-threads)
- [Mutex Management](#mutex-management)
  - [Named Mutexes](#named-mutexes)
  - [Scoped Locks](#scoped-locks)
  - [Mutex Debugging](#mutex-debugging)
- [Program Execution (state_exec)](#program-execution-state_exec)
  - [Continuous mode](#continuous-mode)
  - [Messaging and control across groups](#messaging-and-control-across-groups)
  - [Spawn sets](#spawn-sets)
  - [The kernel pools](#the-kernel-pools)
  - [Ariadne hosts and the frame pump](#ariadne-hosts-and-the-frame-pump)
- [Type Registration](#type-registration)
  - [Registering Type Names](#registering-type-names)
  - [Registering Type Enums](#registering-type-enums)
- [Signals and Observers](#signals-and-observers)
- [Utilities](#utilities)
- [Design Patterns](#design-patterns)
- [Thread Safety](#thread-safety)
- [Complete Examples](#complete-examples)
- [Best Practices](#best-practices)

## Overview

`cvc::app` is a **constructible context object** that bundles the
state libcvc components share among themselves:

- **Data objects** — type-safe storage via `boost::any`
- **Properties** — string-keyed configuration values with `lexical_cast` shortcuts
- **Threads** — lifecycle management with progress reporting and an optional priority pool
- **Named mutexes** — process-wide resource locks identified by string name
- **Signals** — `boost::signals2` change notifications on the four maps above

Construct as many `cvc::app` instances as you need — typically one
per logical application or per test fixture — and pass references
into the components that should share state.

```cpp
cvc::app app;          // default-constructed: registers libcvc's built-in types
// ... or, for a stripped-down instance (e.g. tests):
cvc::app bare(cvc::no_init_t{});
```

> **History.** Earlier versions of libcvc exposed `cvc::app` as a
> process-wide singleton accessed via `app::instance()` and the
> `cvcapp` macro. Both have been removed; `cvc::app` is now
> exclusively constructed by callers and passed as `cvc::app& ctx`.
> The RAII helpers `thread_info`, `thread_feedback`, and
> `scoped_lock` all take a leading `app& ctx` parameter for this
> reason.

**Key characteristics:**
- Thread-safe with fine-grained locking
- Type-agnostic data storage via `boost::any`
- Optional human-readable type name registration
- Change notification via `boost::signals2`
- Progress tracking and an optional priority thread pool
- Named-mutex system for cross-thread resource locks

## Quick Start

```cpp
#include <cvc/core/app.h>

cvc::app app;   // your application's context object

// Store data
app.data("volume", myVolume);
app.data("geometry", myGeometry);

// Retrieve data
auto vol  = app.data<cvc::volume>("volume");
auto geom = app.data<cvc::geometry>("geometry");

// Set properties (lexical_cast shortcut for non-string types)
app.properties("window.width", 1920);
app.properties("window.height", 1080);
app.properties("render.quality", "high");

// Get properties
int width            = app.properties<int>("window.width");
std::string quality  = app.properties("render.quality");

// Start a background thread; pass `app` to the RAII helper so it
// reports into this app's thread map.
app.startThread("loader", [&app]() {
    cvc::thread_feedback feedback(app, "Loading data...");
    app.threadProgress(0.5);
    // ... more work ...
    app.threadProgress(1.0);
});

// Named mutex for file access
{
    cvc::scoped_lock lock(app, "output.dat", "Writing results");
    writeFile("output.dat", results);
}
```

Throughout the rest of this document, `app` denotes a `cvc::app`
instance you have constructed (as in the snippet above).

## Constructing an App

```cpp
namespace cvc {
  struct no_init_t {};            // tag type for the bare overload

  class app {
  public:
    app();                        // registers libcvc's built-in data types
    explicit app(no_init_t);      // skips type registration
    ~app();
    // ... (rest of the API documented below)
  };
}
```

### Default construction

```cpp
cvc::app app;
```

Registers libcvc's built-in C++ → human-readable type-name
mappings (`cvc::volume`, `cvc::geometry`, the scalar types, etc.)
and installs the default file-format handlers into this app's own tables
(see [File handlers](#file-handlers)).

### Bare construction (tests, lightweight callers)

```cpp
cvc::app bare(cvc::no_init_t{});
```

Skips type registration and default-handler installation: its handler
tables start empty (`register_default_volume_handlers(bare)` and the
other `register_default_*` functions fill them). Useful in unit tests
that exercise just the data map or property store.

### File handlers

Each app owns the handlers that read and write files, one table per kind
of data, each a `cvc::file_handler_registry` (`<cvc/core/file_handler_registry.h>`):

| Table | Used by | Built-in handlers |
|---|---|---|
| `app.volume_handlers()` | `readVolumeFile`, `writeVolumeFile`, `volume_file_info` | rawiv, rawv, mrc, vtk, spider, null, hdf5 (`.cvc`) |
| `app.geometry_handlers()` | `read_geometry(app, file)`, `write_geometry(app, geo, file)`, `geometry::read` / `write` | off, cvc raw, the embedded bunny, Assimp's formats |
| `app.model_handlers()` | `read_model(app, file)`, `write_model(app, model, file)` | Assimp |
| `app.image_handlers()` | `read_image(app, file)`, `write_image(app, img, file)`, `image::load` / `save` | stb, ImageMagick |

A model a file reads (`cvc::model`, `<cvc/model/model.h>`) keeps the file's scene graph
in `model::nodes`: each node's name, its transform relative to its parent (row-major
4x4), the meshes it draws and its children. `model::instances()` lists every drawn copy
of a mesh with its transform into the model's space, and `merged()`, `extents()`, the
flattening geometry handler and `lod::partition_model` place each copy by it. So a glTF,
FBX or DAE file that positions its meshes through node transforms reads as it was
authored, and a mesh several nodes draw appears once for each; a mirroring transform
rewinds the copy's triangles. A model without nodes (one built in code) draws each mesh
once, as it is. The model stays in the file's own axes and units: assimp's turn of a
Z-up Collada or FBX file to Y-up, and its Collada unit scaling, are off, and readers turn
a model themselves (a glTF file is +Y up). `write_model` writes the tree back.

The constructor registers the built-in handlers once, in this app only: two
apps never see each other's handlers, and making an app changes no other app's
tables (there is no process-wide table; VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3).
A handler is added with `insert()`, after those already there and only if no
handler with its `id()` is registered, and taken out with `remove()`:

```cpp
cvc::app app;
app.geometry_handlers().insert(boost::make_shared<my_geometry_io>());
cvc::geometry g = cvc::read_geometry(app, "part.mine");
```

Every member locks, and lookups return copies of the handler pointers, so a
handler runs outside the table's lock.

### Lifetime

`cvc::app` is move-only-ish (the copy constructor is private).
Construct one at the scope that owns it (`main`, a test fixture, a
cluster-node `cvcsrv` instance) and pass references downward.

## Data Management

The data map stores arbitrary typed objects using `boost::any`, providing type-safe storage and retrieval.

### Basic Data Operations

#### data() - Get All Data

```cpp
data_map data();
```

Returns a copy of the entire data map.

```cpp
data_map allData = app.data();
for (const auto& pair : allData) {
    std::cout << pair.first << std::endl;
}
```

#### data(key) - Get Single Value

```cpp
boost::any data(const std::string& key);
```

Returns the raw `boost::any` value for the given key.

```cpp
boost::any rawValue = app.data("volume");
```

#### data(key, value) - Set Single Value

```cpp
void data(const std::string& key, const boost::any& value);
```

Stores a value in the data map. Fires `dataChanged` signal.

```cpp
app.data("volume", myVolume);
app.data("count", 42);
app.data("name", std::string("MyApp"));
```

#### data(map) - Batch Set

```cpp
void data(const data_map& map);
```

Merges all entries from the input map into the data map.

```cpp
data_map batch;
batch["volume1"] = vol1;
batch["volume2"] = vol2;
app.data(batch);
```

### Type-Safe Data Access

#### data\<T\>(key) - Get Typed Value

```cpp
template<class T>
T data(const std::string& key);
```

Returns the value cast to type `T`. Throws `boost::bad_any_cast` if type doesn't match.

```cpp
auto vol = app.data<cvc::volume>("myVolume");
int count = app.data<int>("iteration");
std::string name = app.data<std::string>("projectName");
```

#### isData\<T\>(key) - Type Check

```cpp
template<class T>
bool isData(const std::string& key);
```

Returns `true` if the key exists and can be cast to type `T`.

```cpp
if (app.isData<cvc::volume>("volume")) {
    auto vol = app.data<cvc::volume>("volume");
    processVolume(vol);
}
```

### Querying Data by Type

#### data\<T\>() - Get All Keys of Type

```cpp
template<class T>
std::vector<std::string> data();
```

Returns all keys that contain data of type `T`.

```cpp
// Find all volumes in the data map
std::vector<std::string> volumeKeys = app.data<cvc::volume>();

for (const auto& key : volumeKeys) {
    auto vol = app.data<cvc::volume>(key);
    std::cout << "Volume: " << key << " - " 
              << vol.XDim() << "x" << vol.YDim() << "x" << vol.ZDim() 
              << std::endl;
}
```

#### data\<T\>(keys) - Get Multiple Objects

```cpp
template<class T>
std::vector<T> data(const std::vector<std::string>& keys);
```

Returns a vector of objects corresponding to the given keys.

```cpp
std::vector<std::string> keys = {"vol1", "vol2", "vol3"};
std::vector<cvc::volume> volumes = app.data<cvc::volume>(keys);
```

### Batch Data Operations

#### data(keys, objects) - Set Multiple

```cpp
template<class Object>
void data(const std::vector<std::string>& keys, 
          const std::vector<Object>& v);
```

Sets multiple data entries from parallel arrays.

```cpp
std::vector<std::string> keys = {"result1", "result2", "result3"};
std::vector<cvc::volume> results = computeResults();
app.data(keys, results);
```

#### data(keys, value) - Duplicate Value

```cpp
template<class T>
void data(const std::vector<std::string>& keys, const T& value);
```

Sets the same value for all specified keys.

```cpp
std::vector<std::string> layers = {"layer1", "layer2", "layer3"};
app.data(layers, defaultVolume);
```

### List-Based Data Access

#### listData\<T\>(keylist) - Parse Comma-Separated List

```cpp
template<class T>
std::vector<T> listData(const std::string& keylist);
```

Parses a comma-separated list of keys and returns corresponding objects.

```cpp
// Property contains: "volume1, volume2, volume3"
app.properties("input.volumes", "volume1, volume2, volume3");

// Retrieve all volumes in one call
auto volumes = app.listData<cvc::volume>(
    app.properties("input.volumes")
);
```

**List Separators:** Configured via `system.list_separators` property (default: `,`)

## Property Management

Properties are string key-value pairs for configuration and settings.

### Basic Property Operations

#### properties() - Get All

```cpp
property_map properties();
```

Returns a copy of all properties.

```cpp
property_map props = app.properties();
for (const auto& pair : props) {
    std::cout << pair.first << " = " << pair.second << std::endl;
}
```

#### properties(key) - Get Value

```cpp
std::string properties(const std::string& key);
```

Returns the property value as a string.

```cpp
std::string quality = app.properties("render.quality");
std::string outputPath = app.properties("output.path");
```

#### properties(key, val) - Set Value (String)

```cpp
void properties(const std::string& key, const std::string& val);
```

Sets a property value. Fires `propertiesChanged` signal.

```cpp
app.properties("render.quality", "high");
app.properties("output.format", "rawiv");
```

#### properties(map) - Set Multiple

```cpp
void properties(const property_map& map);
```

Replaces all properties with the given map.

```cpp
property_map config;
config["window.width"] = "1920";
config["window.height"] = "1080";
app.properties(config);
```

#### addProperties(map) - Merge Properties

```cpp
void addProperties(const property_map& map);
```

Merges properties without clearing existing ones.

```cpp
property_map additional;
additional["plugin.path"] = "/usr/local/plugins";
app.addProperties(additional);
```

#### hasProperty(key) - Check Existence

```cpp
bool hasProperty(const std::string& key);
```

Returns `true` if the property exists.

```cpp
if (app.hasProperty("output.path")) {
    std::string path = app.properties("output.path");
}
```

### Type Conversion

#### properties\<T\>(key, val) - Set with Conversion

```cpp
template<class T>
void properties(const std::string& key, const T& val);
```

Converts value to string using `boost::lexical_cast` before storing.

```cpp
app.properties("window.width", 1920);
app.properties("threshold", 0.5);
app.properties("iterations", 100);
app.properties("enabled", true);
```

#### properties\<T\>(key) - Get with Conversion

```cpp
template<class T>
T properties(const std::string& key);
```

Converts string property to type `T` using `boost::lexical_cast`. Returns default-constructed `T()` if property doesn't exist.

```cpp
int width = app.properties<int>("window.width");
double threshold = app.properties<double>("threshold");
bool enabled = app.properties<bool>("enabled");
```

### List Properties

#### listProperty(key, unique) - Parse to Strings

```cpp
std::vector<std::string> listProperty(const std::string& key, 
                                      bool uniqueElements = false);
```

Parses a comma-separated property value into a vector of strings.

```cpp
// Property: "input.files" = "data1.rawiv, data2.rawiv, data3.rawiv"
auto files = app.listProperty("input.files");
// files = {"data1.rawiv", "data2.rawiv", "data3.rawiv"}

// With unique elements
app.properties("layers", "layer1, layer2, layer1, layer3");
auto uniqueLayers = app.listProperty("layers", true);
// uniqueLayers = {"layer1", "layer2", "layer3"}
```

#### listProperty\<T\>(key, unique) - Parse with Type Conversion

```cpp
template<class T>
std::vector<T> listProperty(const std::string& key,
                            bool uniqueElements = false);
```

Parses and converts each element to type `T`.

```cpp
// Property: "thresholds" = "0.1, 0.5, 0.9"
auto thresholds = app.listProperty<double>("thresholds");
// thresholds = {0.1, 0.5, 0.9}

// Property: "resolutions" = "64, 128, 256, 512"
auto sizes = app.listProperty<int>("resolutions");
// sizes = {64, 128, 256, 512}
```

#### listPropertyAppend(key, val) - Add to List

```cpp
void listPropertyAppend(const std::string& key, const std::string& val);
```

Appends a value to a comma-separated list property.

```cpp
app.properties("recent.files", "file1.dat");
app.listPropertyAppend("recent.files", "file2.dat");
app.listPropertyAppend("recent.files", "file3.dat");
// "recent.files" = "file1.dat, file2.dat, file3.dat"
```

#### listPropertyRemove(key, val) - Remove from List

```cpp
void listPropertyRemove(const std::string& key, const std::string& val);
```

Removes a value from a comma-separated list property.

```cpp
app.listPropertyRemove("recent.files", "file2.dat");
// "recent.files" = "file1.dat, file3.dat"
```

### Property-to-Data Bridge

#### propertyData\<T\>(propKey, unique) - Property → Data Lookup

```cpp
template<class T>
std::vector<T> propertyData(const std::string& propKey,
                            bool uniqueElements = false);
```

Reads a comma-separated list from a property, treats each item as a data key, and returns the corresponding objects.

```cpp
// Store volumes in data map
app.data("input1", volume1);
app.data("input2", volume2);
app.data("input3", volume3);

// Configure which volumes to process via property
app.properties("pipeline.inputs", "input1, input2, input3");

// Retrieve all input volumes in one call
auto inputs = app.propertyData<cvc::volume>("pipeline.inputs");
// inputs = {volume1, volume2, volume3}

// Process them
for (auto& vol : inputs) {
    processVolume(vol);
}
```

### Persistence

#### readPropertyMap(path) - Load Properties

```cpp
void readPropertyMap(const std::string& path);
```

Loads properties from a file (INI or JSON format via Boost.PropertyTree).

```cpp
app.readPropertyMap("config.ini");
app.readPropertyMap("settings.json");
```

#### writePropertyMap(path) - Save Properties

```cpp
void writePropertyMap(const std::string& path);
```

Saves all properties to a file.

```cpp
app.writePropertyMap("config.ini");
app.writePropertyMap("settings.json");
```

## Thread Management

The app class provides built-in thread management with progress tracking and lifecycle helpers.

### Starting Threads

#### startThread(key, functor, wait)

```cpp
template<class T>
void startThread(const std::string& key, const T& t, bool wait = true);
```

Starts a new thread running the given functor.

**Parameters:**
- `key` - Unique identifier for this thread
- `t` - Functor with `operator()` (lambda, function object, etc.)
- `wait` - If `true` and a thread with this key exists, wait for it to finish before starting new one

```cpp
// Simple thread
app.startThread("worker", []() {
    std::cout << "Working..." << std::endl;
});

// Thread with captured data
auto processData = [&volume]() {
    thread_feedback feedback("Processing volume...");
    // Long operation
    app.threadProgress(0.5);
    // More work
    app.threadProgress(1.0);
};
app.startThread("processor", processData);

// Don't wait for existing thread (generates unique key)
app.startThread("task", task, false); // Creates "task.1", "task.2", etc.
```

### Thread Progress Tracking

#### threadProgress() - Get Current Progress

```cpp
double threadProgress(const std::string& key = std::string());
```

Returns progress (0.0 to 1.0) for the specified thread, or current thread if key is empty.

```cpp
double progress = app.threadProgress("loader");
std::cout << "Loading: " << (progress * 100) << "%" << std::endl;
```

#### threadProgress(progress) - Set Progress

```cpp
void threadProgress(double progress); // 0.0 - 1.0
void threadProgress(const std::string& key, double progress);
```

Sets progress for current thread or specified thread.

```cpp
// In a thread
for (int i = 0; i < 100; i++) {
    processItem(i);
    app.threadProgress(i / 100.0);
}
```

#### finishThreadProgress(key) - Mark Complete

```cpp
void finishThreadProgress(const std::string& key = std::string());
```

Sets progress to 1.0 for the thread.

```cpp
app.finishThreadProgress(); // Current thread
```

### Thread Information

#### threadInfo(key, info) - Set Status String

```cpp
void threadInfo(const std::string& key, const std::string& infostr);
std::string threadInfo(const std::string& key = std::string());
```

Associates a status string with a thread for monitoring.

```cpp
app.threadInfo("loader", "Loading file 1 of 10");
// Later
app.threadInfo("loader", "Parsing data...");

// Query status
std::string status = app.threadInfo("loader");
```

#### thisThreadInfo() - Convenience Wrappers

```cpp
void thisThreadInfo(const std::string& infostr);
std::string thisThreadInfo();
```

Shorthand for current thread.

```cpp
app.thisThreadInfo("Initializing...");
```

### Thread Lifecycle Helpers

#### thread_feedback - RAII Progress Management

```cpp
class thread_feedback {
public:
    thread_feedback(app& ctx, const std::string& key = "");
    ~thread_feedback();
};
```

Automatically manages thread lifecycle:
- Constructor: sets progress to 0.0 in the bound app's thread map.
- Destructor: marks the thread "completed" and finishes its progress entry.

```cpp
void workerThread(cvc::app& app) {
    cvc::thread_feedback feedback(app, "Processing data");

    for (int i = 0; i < 100; i++) {
        processItem(i);
        app.threadProgress(i / 100.0);
        app.thisThreadInfo("Processing item " + std::to_string(i));
    }
    // Automatic cleanup on scope exit.
}

app.startThread("worker", [&app]{ workerThread(app); });
```

#### thread_info - RAII Info Stack

```cpp
class thread_info {
public:
    thread_info(app& ctx, const std::string& info = "running");
    ~thread_info();
};
```

Saves and restores thread info/progress when entering/exiting scopes.

```cpp
void outerFunction(cvc::app& app) {
    cvc::thread_info info(app, "Outer function");
    app.threadProgress(0.2);

    {
        cvc::thread_info innerInfo(app, "Inner function");
        app.threadProgress(0.5);
        // Do work.
    } // Progress and info restored to 0.2, "Outer function"
    
    app.threadProgress(0.8);
}
```

### Waiting for Threads

#### wait() / wait_for_threads()

```cpp
void wait(); // Non-static convenience wrapper
static void wait_for_threads(); // Static version
```

Blocks until all threads complete. Useful for cleanup or shutdown.

```cpp
// Start multiple threads
app.startThread("worker1", task1);
app.startThread("worker2", task2);
app.startThread("worker3", task3);

// Wait for all to complete
app.wait();

std::cout << "All workers finished" << std::endl;
```

### Thread Utilities

#### threads() - Get All Threads

```cpp
thread_map threads();
```

Returns map of all active threads.

```cpp
thread_map active = app.threads();
std::cout << "Active threads: " << active.size() << std::endl;
```

#### hasThread(key) - Check Existence

```cpp
bool hasThread(const std::string& key);
```

Returns `true` if thread exists.

```cpp
if (app.hasThread("loader")) {
    std::cout << "Loader is running" << std::endl;
}
```

#### removeThread(key) - Manual Removal

```cpp
void removeThread(const std::string& key);
```

Removes thread from tracking (doesn't stop the thread).

#### uniqueThreadKey(hint) - Generate Unique Key

```cpp
std::string uniqueThreadKey(const std::string& hint = std::string());
```

Generates a unique thread key based on a hint.

```cpp
std::string key = app.uniqueThreadKey("worker");
// Returns "worker.1", "worker.2", etc.
```

## Mutex Management

Named mutex system for coordinating access to resources.

### Named Mutexes

#### mutex(name) - Get Mutex

```cpp
mutex_ptr mutex(const std::string& name);
```

Returns a shared pointer to the named mutex, creating it if necessary.

```cpp
auto fileMutex = app.mutex("output.dat");
boost::mutex::scoped_lock lock(*fileMutex);
// Exclusive access
writeToFile("output.dat", data);
```

### Scoped Locks

#### scoped_lock - RAII Lock with Info

```cpp
class scoped_lock {
public:
    scoped_lock(app& ctx,
                const std::string& name,
                const std::string& info = std::string());
    ~scoped_lock();
};
```

Acquires the named mutex from `ctx.mutex(name)` on construction and
releases it on destruction. The current thread key is automatically
prepended to the `info` string registered via `mutexInfo`, so the
mutex's debug record identifies the holder.

```cpp
// Simple usage
{
    cvc::scoped_lock lock(app, "database");
    updateDatabase();   // exclusive access
} // lock released

// With description for debugging
{
    cvc::scoped_lock lock(app, "output.vti", "Writing volume");
    volume.write("output.vti");
}
```

**Typedef** (in `namespace cvc`):
```cpp
typedef app::scoped_lock scoped_lock;
```

### Mutex Debugging

#### mutexInfo(name, info) - Set Debug Info

```cpp
void mutexInfo(const std::string& name, const std::string& in);
std::string mutexInfo(const std::string& name);
```

Associates debug information with a mutex to track who holds it.

```cpp
// Set manually
app.mutexInfo("file.dat", "Thread 5: Writing results");

// Query (useful for debugging deadlocks)
std::string holder = app.mutexInfo("file.dat");
std::cout << "Lock held by: " << holder << std::endl;
```

**Note:** `scoped_lock` automatically sets this to `"<threadKey>: <info>"`

## Program Execution (state_exec)

These members connect an app to state_exec programs. Each is built at its first call.
[STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md#which-scheduler-runs-a-program)
says which host and lane runs on which scheduler, and
[STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12 designs the pool and its groups.

- `exec_scheduler()`: the app's one `async_scheduler`, group 0. Ariadne's actions and residents,
  `AppRuntime`'s verbs and the app's posting hosts (sliced tasks, net and stream intrinsics) run
  on it, one timeline for every document, except an isolated document's, which run in its own
  group ([below](#ariadne-hosts-and-the-frame-pump)). Building it reads `state_exec.policy` and
  `state_exec.process_class`, and makes the lock manager below if nothing has yet. It has its own
  cycle registry and `math.random` stream, which it binds whichever thread drives it, and draws its
  pids from `exec_pid_source()`.
- `exec_async_host()`: the async host for `exec_scheduler()`, which it builds first. An async
  function registered with it parks its calling process while the kernel runs on the app's
  kernel pools ([below](#the-kernel-pools)).
- `lock_manager()`: the `with-lock` table that `exec_scheduler()`, Ariadne's `init:` lane,
  pycvc's `Exec`s and every `exec_group` built on the app share. Made at the first call to it, to
  `exec_scheduler()`, to `exec_pool()` asking for threads, or by building an `exec_group` on the
  app, which fixes its mode from `state_exec.locks.threading`.
- `exec_pool()` and `exec_pool(const pool_options &)` (`<cvc/core/exec_pool.h>`): the app's one pool
  of execution groups, which pumps `exec_group`s fork-join on persistent workers and the calling
  thread (Ariadne's frame groups from Stage 1b, pycvc's `ExecPool`, a host's own groups), or, for
  the groups a host attaches, continuously ([below](#continuous-mode)). It is built at the first
  call, under its own mutex: from the `pool_options` that call gives, else from the tree's
  `state_exec.threads` (a whole number or `auto`; the `CVC_EXEC_THREADS` environment variable
  overrides it), `state_exec.cpu_set` (`performance` or `all`), `state_exec.deterministic`, and,
  since threaded execution's S2c, `state_exec.groups.priority_weights` and `state_exec.worker_class`
  (below). Only `exec_pool()` reads the tree: `exec_pool(opts)`, and pycvc's `ExecPool(threads=N)`,
  take their options as given, with none of the tree's keys merged in. Options apply only when the
  call builds the pool: once it is built, a call keeps it, and one giving different options
  (`threads`, `placement`, `deterministic`, `inline_below`, `priority_weights` or `worker_class`)
  logs that they were not applied. An `exec_pool(opts)` asking for threads above 0 before anything
  has made `lock_manager()` makes the manager shared, for this app only. Workers pump only over a
  shared manager: if the manager is already single (building an `exec_group` on the app makes it, in
  a C++ host without `state_exec.threads`, and logs so once), the pool is built with 0 threads and a
  log line says why; and every pool pumps a group on a single manager on its calling thread only.
  With 0 threads, or in a build without threads, every pump runs on the calling thread. The pool's
  clamps (`hardware_concurrency() - 1`, the affinity mask) and any worker that failed to start are
  logged once.
  - `pool_options::priority_weights` (`state_exec.groups.priority_weights`: `true`, `1`, `on`,
    `yes`, or `false`, `0`, `off`, `no`; anything else is logged and `false` used; off by default):
    under a priority policy a pump advances its group's virtual time by its seconds times 1024 over
    the weight of the group's best runnable priority (Linux's nice weights: 1024 at 0, 110 at 10,
    9548 at -10), so a group with better work gets the larger share of the workers, and a threaded
    `pump_all` breaks its ties by the better best runnable priority. Round-robin groups keep 1024.
    The default stays off until the `prio.groups_weighted` bench gate passes on a quiet machine
    ([STATE_EXEC_BENCH.md](STATE_EXEC_BENCH.md)).
  - `pool_options::worker_class` (`state_exec.worker_class`: `background`, `utility` or `normal`;
    anything else is logged and `normal` used): the thread class
    ([THREAD_POOL.md](THREAD_POOL.md), "Thread Classes") each worker applies once as it starts,
    after the process class. The calling thread keeps its own. With a class other than `normal`
    the build logs once that the workers run at it, or on how many of them the OS refused it.
- `exec_pool_probe()`: the pool if it has been built, else null. It never builds it.
- `exec_scheduler_probe()`: group 0 if it has been built, else null. It never builds it (a host
  that drains group 0 only once it exists, as pycvc's `ExecPool.run_all` does).
- `exec_router()`: the app's router and pid directory (`<cvc/state/state_exec/exec_router.h>`,
  threaded execution's S2b; [below](#messaging-and-control-across-groups)), made with group 0's
  state at its first call and kept until the app goes. `exec_scheduler()` registers group 0 with
  it, and each `exec_group` built on the app its channel prefixes.
- `exec_pump_frame()`: one frame's pump of the app's groups, on the host thread, outside a pump:
  a single `exec_pool().pump_all` with a 0.1 s deadline from its entry and Ariadne's budget (200000
  steps and 0.1 s per group) over every registered frame group, with group 0 (`exec_scheduler()`,
  once it is built and holds a live process or has anything posted to it; never built here)
  pumped first on the calling thread as a host-affinity group: its token taken, `drain_ingress`,
  `wake_awaiting` and `sync_run_steps`. The token is taken in a try: while another thread holds it
  (`ExecPool.run_all` draining group 0, `kill_owner` draining it inline) group 0 waits for the next
  frame. A frame group the deadline skipped last frame starts before group 0 whenever
  the calling thread pumps it, so a busy group 0 delays it by one frame at most. In deterministic
  mode (the pool's, or with no pool the tree's `state_exec.deterministic` and
  `CVC_EXEC_DETERMINISTIC`) group 0 is pumped with steps only and no deadline, and its
  `math.random` stream is seeded from the name "group0". With no frame group registered it builds
  no pool and pumps group 0 alone. Then `exec_pump_generation()` advances: the count of
  `exec_pump_frame()` calls that have finished, which Ariadne's `drain_end()` reads (Stage 1b) to
  skip its own pump in a frame the host already pumped.
- `cvc::pump_exec_frame(sched, lanes, max_steps, max_time)` (`<cvc/core/async_lane.h>`) is a
  different thing: one frame of one scheduler (`run_deferred()` on the lanes given, then
  `wake_awaiting`, one unconditional `sync_step` and `sync_run`), with a render-loop budget of 20000
  steps and 3 ms by default. The cvcGL tests drive `exec_scheduler()` with it. It pumps no group,
  goes through no pool and does not advance `exec_pump_generation()`; the scheduler binds its own
  registry and stream all the same.
- `register_frame_group(group)`: have every `exec_pump_frame()` pump `group` until the returned
  `frame_group_handle` is reset or destroyed. The handle is movable, not copyable. The group must
  outlive it: destroy the handle first, on the host thread, outside a pump.
- `exec_pid_source()`: the pids `exec_scheduler()` and every `exec_group` built with this app draw
  from, so none repeats app-wide. It is made with group 0's state, counting from 1, so the app
  scheduler's first pid is 1, as before.

A value posted to a group's scheduler (`group.sched().post_message(channel, value)`) is moved in:
the host hands it over and keeps no reference to it, and never posts one compound value (a list or
dict) to two groups. The handle is copied, not the list, so a list the host keeps and changes, or
posts again, is shared with a group a worker may be pumping: a data race in a release build, which
nothing checks in this stage. Post a fresh value each time, or a string. `exec_group::execute` of a
`value_t` copies the value's lists and dicts itself.

Settings are read once, so a host sets them before the first call to any of these:

```cpp
cvc::app app;
app.root()("state_exec.policy").value("priority_rr");
app.root()("state_exec.locks.threading").value("shared");
cvc::state_exec::async_scheduler &sched = app.exec_scheduler(); // reads both now
```

A host that pumps its own groups on the app's pool gives its pool options first, so the lock
manager is made shared:

```cpp
cvc::app app;
cvc::pool_options po;
po.threads = cvc::pool_options::auto_threads;  // the performance cores less one
cvc::exec_pool &pool = app.exec_pool(po);      // makes the lock manager shared, for this app

cvc::state_exec::exec_group::options o;
o.name = "sim";
o.app = &app;
cvc::state_exec::exec_group sim(std::move(o)); // its scheduler, host, registry and stream
cvc::frame_group_handle h = app.register_frame_group(sim);
for (;;) {
  // ... events, posts to sim.sched() ...
  app.exec_pump_frame();                       // group 0 and `sim`, one pump_all, 0.1 s at most
  // ... read results, render ...
}
```

### Continuous mode

A C++ host that wants its groups pumped whenever they have work, with no frame barrier, attaches
them to the pool (threaded execution's S2a; [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.4,
4.9, 4.12). The thread that calls `attach` is the group's **attaching thread**, its host thread
from then on:

- `pool.attach(group)`: from now on the pool's workers pump the group whenever it has work (a
  message, a completed async call, a lock grant, a timer), one pump at a time on the pool's budget
  (`pool_options::pump_steps`, 20000 steps, and `pump_seconds`, 2 ms). A `group_affinity::host`
  group, a group on a single lock manager, and every group of a pool with no workers or in
  deterministic mode are pumped by the attaching thread alone, in `pump_host`. `attach` refuses
  (`std::logic_error`) a group attached already, one a `pump_all` holds, and one whose scheduler
  has a wake notifier installed; `pump_all` refuses an attached group.
- `pool.with_group(group, fn)`: how the host touches an attached group's scheduler (submit, read
  process info, kill, reap), since a worker may pump it at any time. `fn` runs on this thread under
  the group's token, once a pump in progress has ended, and the group is woken after it, since what
  `fn` did posts nothing. `group.execute(...)` called outside `with_group` runs under it by itself.
  Posts (`group.sched().post_message`, `post_control`) need no token, and wake the group.
- `pool.pump_host(max_seconds)` and `pool.wait_for_work(seconds)`, the host loop: `pump_host` runs
  this thread's host queue (the `host_proxied` bodies of its groups, and the `on_complete`
  callbacks of those a worker pumped), then pumps the groups only it pumps, and never blocks;
  `wait_for_work` blocks until there is work for `pump_host`, or `seconds` passed, running the
  queue meanwhile. An exception a body or callback threw is rethrown from them. Keep calling them:
  a worker whose process waits for a host body (a `host_proxied` call that cannot park) waits until
  this thread runs it, and is logged after 10 ms.
- `pool.take_failed()`: this thread's groups whose pump failed (a C++ exception escaped it, and
  their processes were killed with "internal error"), each once, detached and logged.
  `wait_for_work` counts one as work until it is taken, so call it in the loop.
- `pool.detach(group)`: no worker touches the group once it returns, its queued bodies and
  callbacks have run on this thread, and it is an ordinary group again, which `pump_all` takes.
  Detach what you attached before the attaching thread exits (nothing checks it, and `~exec_pool`
  asserts that nothing is attached), or destroy the group attached, on its attaching thread: its
  destructor leaves the pool first.
- What would wait for itself is refused: `detach` from inside the group's own pump (a native or
  callback of a group this thread pumps) or its own waiting body, and `with_group` inside its own
  waiting body, throw `std::logic_error`; destroying a group inside `with_group`, a host body or a
  waiting body of it aborts.
- `pool.attached(group)` asks from any thread; `pool.stats()` adds continuous mode's counters
  (`wakes`, `timer_wakes`, `requeues`, `parks`, `empty_wakes`, `moves`, `host_pumps`,
  `long_host_waits`, `attached`, `active_workers`).

```cpp
cvc::app app;
cvc::pool_options po;
po.threads = 4;
cvc::exec_pool &pool = app.exec_pool(po);  // first: the lock manager is shared

cvc::state_exec::exec_group::options o;
o.name = "sim";
o.app = &app;
cvc::state_exec::exec_group sim(std::move(o));
bool done = false;
pool.attach(sim);                          // this thread is sim's attaching thread
pool.with_group(sim, [&] {                 // under sim's token: a worker may pump it at any time
  cvc::state_exec::execute_options eo;
  eo.on_complete = [&done](cvc::state_exec::value_t) { done = true; }; // runs on this thread
  sim.execute(std::string("(begin (defun fib (n) (if (< n 2) n "
                          "(+ (fib (- n 1)) (fib (- n 2))))) (fib 25))"),
              eo);
});
while (!done) {
  if (!pool.pump_host(0.002))              // bodies and callbacks, then groups only it pumps
    pool.wait_for_work(0.016);             // until work comes, or the next frame is due
  for (cvc::state_exec::exec_group *g : pool.take_failed())
    (void)g;                               // failed and detached: log it, destroy or resubmit
  // ... events: pool.with_group(sim, [&] { /* read, submit, kill, reap */ });
}
pool.detach(sim);                          // before this thread exits
```

An `on_complete` runs only when a process terminates normally; one that fails or is killed calls
none. A host that must hear of every end gives the process an `execute_options::on_end` (called on
every end, on the thread that ends it: a worker inside the group's pump, or this thread for its own
kill) that calls `pool.run_on_host(group, fn)`: from a worker pumping the group it queues `fn` for
the attaching thread, which wakes its `wait_for_work`; anywhere else `fn` runs at once. pycvc's
`ExecPool(..., mode="continuous")` is a host of this kind: its `run_all` thread attaches the pooled
groups for each batch, marks each program's end this way, and wakes from another thread's `close()`
through a `query` control posted to each group, whose pump queues an entry the same way
([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12, "Continuous `ExecPool`").

### Messaging and control across groups

Since threaded execution's S2b ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.5, 4.6) the
groups of an app exchange messages and control each other's processes through the app's router.
A group is the home of the channel keys under its `exec_group::options::channel_prefixes` (an
isolated Ariadne document's group its prefix, a pooled pycvc `Exec` its chroot), registered when it
is built; group 0 is the home of every key no prefix covers. While a group other than group 0 has
a prefix, a program's `msg-send` on a key homed elsewhere goes to the home, and a `msg-recv` parks
and subscribes there; a `#` key never moves. With no prefix registered nothing changes, and a group
with no prefix keeps every key no prefix covers, as before.

The pool's calls (`app.exec_pool()`, which is built with the app; any thread):

- `pool.post_message(channel, value)`: post on `channel`, a resolved key (no chroot is applied), to
  its home group. False when the home refused it: its ingress already holds
  `state_exec.groups.ingress_cap` posts and sends not yet drained (65536 by default, 0 for none).
  The value is moved in, as any post's.
- `pool.post_control(pid, cmd)`: `cmd` (`kill`, `pause`, `resume`, `signal` or `set_priority`, a
  host's, unchecked) to the group `pid` is in. True when that group took it, and its `done` is then
  called once, where it is applied; false, `done` never called, for a pid the app does not know or a
  group being destroyed. It never blocks.
- `pool.kill_owner(owner)`: kill every process of `owner` in every group of the app, group 0
  included, and return once every group has done it. The groups this thread may pump are drained
  here; the others are waited for, this thread servicing its host queue meanwhile. Not from inside a
  pump, a host body or a callback of the pool, nor from a `done` or `on_end` that the wait of a
  `kill_owner` or `move` runs in its drain of an unattached group (`std::logic_error`, before
  anything is posted). Since S3b it closes `owner`'s gate for the call, so a `spawn-isolated` child
  or a moved process of `owner` still on its way to a group is refused or killed where it lands, and
  it returns only once none is in flight: no child is made after it returns. A target no thread
  drives would stall that wait; after 10 s with nothing landing the call logs it and returns, with
  the gate open again ([below](#spawn-sets)).
- `pool.info(pid)`: the process's row as its group last published it (`published_process`: pid,
  name, owner, uid, scope, parent pid, status, priorities, floor, locks held, what it waits on,
  steps, run seconds and memory, the last three up to 100 ms old), or `nullopt` for a pid the app
  does not know or one not published since it was made. A group publishes at the end of each run
  loop.
- `pool.move(pid, to)` (threaded execution's S3c): move a movable process to `to`, another group
  of its spawn set ([below](#spawn-sets)), with its pid, state, inbox and lock holds, adding no
  step ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.15). It posts a move to the group the
  process is in and waits for the verdict, draining that group here when this thread may (as
  `kill_owner` does) and else waiting for it while servicing this thread's host queue. True once
  the process is on its way to `to` (which kills it on arrival if its owner is being torn down).
  False, posting nothing, for a pid the app does not know or in
  group 0, or a `to` that is not another group of the process's spawn set; false after the post
  when the process can't move now (parked, a call in flight, a watch, shared values, a lock wait,
  not movable, ...; counted in its group's `move_counters().moves_refused`) or its group is torn
  down first. While it waits it follows the pid: the group the app's directory names for it (its
  group, or the one it went on to meanwhile) is drained or waited for in turn, and the wait ends
  with false when that group is a failed attached group (its pump threw), or when the source
  has failed and the directory names none. Not from inside a pump, a host body or a callback of
  the pool, the process's own group's pump, or a `done` or `on_end` that the wait of a
  `kill_owner` or `move` runs in its drain of an unattached group (`std::logic_error`, before
  anything is posted).
- `pool.post_move(pid, to, done)`: the same move, posted without waiting, from any thread. True
  when the process's group took it, and `done` (if set) is then called once with the verdict, by
  the group that applies or refuses the move (the process's group, or the group the move is
  forwarded to after the process went on), or with false by a group's destructor. False, `done`
  never called, for what `move` refuses before posting, and for a post refused on the way (the
  group, or one the process went on to, being torn down).

`async_scheduler::post_message` returns `bool` too: false, posting nothing, past the cap (or while
the scheduler is destroyed). With the router on it forwards a key homed in another group there,
so a post to `exec_scheduler()` on an isolated document's channel reaches the document (one hop
more than a post to its group). A program's `kill`, `pause` and `resume` reach a process in
another group only when it has the program's own, non-empty, owner (`#t` for "requested"); a
program with an owner sees only its owner's processes in its own group too, and owner `""` (a
plain host's programs) has no rights across groups.

```cpp
cvc::exec_pool &pool = app.exec_pool();
const bool posted =                           // false: its home's ingress is full
    pool.post_message("docs.d1.inbox", cvc::state_exec::value_t(std::string("hello")));
cvc::state_exec::control_cmd cmd;
cmd.what = cvc::state_exec::control_cmd::kind::pause;
pool.post_control(pid, std::move(cmd));       // to whichever group runs pid
pool.kill_owner("ari#3:docs.d1");             // before freeing what its contexts point at
if (auto row = pool.info(pid))
  std::cout << row->name << ' ' << row->steps << '\n';
```

### Spawn sets

A program's `(spawn-isolated script [name] [priority] [args])` runs its child in a group of its
own, with a copy of `args` and a fresh env, when the program's owner has a **spawn set**
(`cvc::spawn_set`, `<cvc/core/spawn_set.h>`; threaded execution's S3b;
[STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12, 4.15). A host makes one for an owner when
it opts in, and owns it: Ariadne for an isolated document at `ariadne.exec.spawn_groups`
([ARIADNE.md](ARIADNE.md) 2.5), pycvc for each pooled `Exec` at `ExecPool(spawn_groups=k)`, and a
C++ host by constructing one. Without a set the child runs in the caller's own scheduler, with the
same results, and the first such spawn of each scheduler is logged.

- `spawn_set(app, owner, options)`, on the host thread: makes `options.groups` execution groups at
  once (0: the pool's threads, at least 1), each named `<owner>.spawn.<i>`, with `owner` as its
  owner tag, `any` affinity, no channel prefix and `island` false, so a key no prefix covers goes
  to group 0; and registers the set under `owner` in `exec_router()`. One set per owner (a second
  throws `std::logic_error`); owner `""` throws `std::invalid_argument`. The pool still owns no
  group: destroy the set before the app.
- `options.how`, how the host drives the groups, so `host_proxied` bodies and deferred callbacks
  run on its thread: `drive::frame` registers each as a frame group (`exec_pump_frame()` pumps
  them); `drive::listed` leaves them to the host's own `pump_all` (`groups()` lists them in
  creation order); `drive::attached` attaches them to the pool on the constructing thread, which
  services them (`service()`, or its own `pump_host` and `wait_for_work`). At 0 threads every
  group is pumped on the host thread: the same semantics, no parallelism.
- `options.context`: how a child's context is made, on a view of its parent's (the target group's
  `sched`, `host` and `tracker`; no `document` unless the scope says
  `document_scope::shared_across_threads()`). Unset, the parent's own `spawn_context` is used on the
  view, else `make_spawn_context()`'s default. A child is created movable only when that context
  says so (`spawn_setup::movable`: `make_spawn_context()` over its own base with no
  `after_register`, or with `spawn_flags{true}`, the host's promise that its bindings capture no
  scheduler, host or group). `options.host_family` puts the groups in a host family
  ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.9).
- Placement: the group with the fewest live processes, ties by creation order; the child's pid is
  drawn from `exec_pid_source()` by the caller, and the child is created at the target's next
  drain. Its frame account is its own. Its channel keys resolve under its parent's chroot, so they
  reach the parent only when the parent's group is the home of that chroot (a channel prefix
  covering it) or the parent runs in group 0.
- `spawn(script, opts, args)`: the host's own child, placed the same way, chrooted at
  `opts.root_path`, with `args` (nil: none) copied. A group's drain applies every spawn entry
  queued at it, uncapped and not bounded by the pump's budget, so a host that calls `spawn` from
  threads of its own while the groups are driven paces itself. `ended(pid)`: the row of one of
  its last 1024 ended children (`inspect` reads it too). `owner()`, `closed()`.
- The set reaps nothing: an ended child stays in its group's table, with its env, until the host
  reaps it between pumps (Ariadne's sweep and pycvc's batch do) or the set goes.
- Moves (S3c): `pool.move(pid, g)` and `pool.post_move` move a movable child to another group `g` of
  its set, never outside it. With `pool_options::force_process_move` (or
  `CVC_EXEC_FORCE_PROCESS_MOVE=1`, a test aid) the pool moves them itself: every 10th pump of a
  group of a set of two or more groups, its movable ready children go on to the next group of the
  set, round robin (`pool_stats::forced_moves`). A move adds no step to the moved child and leaves
  it as it was. Two forced runs in deterministic mode agree with each other; at threads 0 outside it
  they agree but for `math.random`'s draws, whose streams are then seeded from `std::random_device`
  (unless a group is given a seed), forced or not. A forced run can differ from an unforced one
  wherever a result depends on the schedule: `math.random` draws from the stream of the group that
  runs the call (seeded from the group's name in deterministic mode), so a moved child, and every
  process sharing either group's stream, draws other numbers; and a move changes the schedule, so
  what can differ between pool sizes can differ here: the arrival order across senders, a lock
  wait's steps (a section that waits takes 2 more) and where a host-timed signal lands.
  `pool_options::force_move` (`CVC_EXEC_FORCE_MOVE=1`) is apart: it gives each pump to another
  thread and moves no process.
- `~spawn_set()`, on the host thread, outside a pump of its groups: closes the set (a spawn then
  raises `RuntimeError`), waits for the placements in flight, unregisters it, stops driving its
  groups, and destroys them, each killing and reaping its children. It kills nothing of the owner
  outside its own groups: call `pool.kill_owner(owner)` first when every process of the owner must
  go. `retire()` does all but the last step now, so a host can make a new set for the owner at
  once and destroy the old one later.

```cpp
cvc::app app;
cvc::pool_options po;
po.threads = 4;
cvc::exec_pool &pool = app.exec_pool(po);       // first: the lock manager is shared

cvc::state_exec::exec_group::options o;         // the parent's group, the home of its chroot
o.name = o.owner = "sim";
o.app = &app;
o.channel_prefixes = {"sim"};
cvc::state_exec::exec_group sim(std::move(o));
// ... sim's programs run over an env whose intrinsics are registered against a context chrooted
// at "sim" (apply_chroot), with sched = &sim.sched() and spawn_context = make_spawn_context()
cvc::spawn_set::options so;
so.groups = 4;
so.how = cvc::spawn_set::drive::listed;
cvc::spawn_set kids(app, "sim", std::move(so)); // after sim: goes first
std::vector<cvc::state_exec::exec_group *> all{&sim};
for (cvc::state_exec::exec_group *g : kids.groups())
  all.push_back(g);
// ... submit the parent to sim (owner "sim"); each round:
pool.pump_all(all, budget, deadline);           // the parent and its spawn-isolated children
```

### The kernel pools

An async function's kernel (`executor::background()`, the default) runs on the app's kernel pools
(`trySubmitKernel`; [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.9). Until this app's exec
pool is built with workers, that is the background pool (`submitPooled`'s persistent workers),
for every kernel, as before. Once it has workers the pools split, for the app's life:

- `background_cpu`, max(1, cores - exec workers) persistent workers of its own, started together
  when its first kernel comes, runs every kernel but an I/O call's, in priority order and FIFO
  within one, so CPU-bound kernels and the exec workers fill the cores without oversubscribing
  them;
- the background pool, `background_io` then, keeps its size and its other tasks, and runs the
  kernels of I/O calls (`async_options::io`, set by the net and room calls) and `compute_async`'s
  blocking jobs.

`setThreadPoolSize` ([THREAD_POOL.md](THREAD_POOL.md)) then sizes `background_io` only, and
`getActiveThreadCount()` and `getPendingThreadCount()` count its tasks only;
`backgroundCpuPoolSize()` is `background_cpu`'s size (0 until the split), and `kernelPoolHere()`
says which pool the calling thread works for. `wait_for_threads()` and `~app` interrupt and wait
for `background_cpu`'s tasks as they do the background pool's. A pool built apart from the app's,
and an app whose pool has no workers, never split the kernel pools.

### Ariadne hosts and the frame pump

An Ariadne document's programs run on `exec_scheduler()`, or on an execution group of the
document's own when the app tree's `ariadne.exec.isolate_documents` isolates it
([ARIADNE.md](ARIADNE.md) 2.5). Its Runtime (`<cvc/ariadne/ariadne.h>`) and `AppRuntime`
(`<cvc/ariadne/app_runtime.h>`) meet the frame pump here:

- `Runtime::drain()` is `drain_begin()` then `drain_end()`. `drain_begin()` is the frame's host
  work (the queued events and key bindings, the actions and residents submitted, the frame's tick
  posted) and notes `exec_pump_generation()`. `drain_end()` pumps the document's scheduler (group
  0 a bounded slice, when the document used it, anything lives on it or anything is posted to it,
  under its token, left for the next drain while another thread holds it; the document's group, if
  it has one, through `exec_pool().pump_all`, 200000 steps and a 0.1 s deadline) unless
  `exec_pump_generation()` moved since this Runtime's `drain_begin()`, that is, unless the host
  called `exec_pump_frame()` in between; then it sweeps what finished. `drain_end()` alone runs
  `drain_begin()` first.
- `AppRuntime::drain_begin()` and `drain_end()` are the Runtime's, with the scene work, the
  warnings and the frame hooks after `drain_end()`; `AppRuntime::drain()` is both.
- **A host with several documents** calls `drain_begin()` on each, `exec_pump_frame()` once, then
  `drain_end()` on each: group 0 is pumped once a frame (its budget 200000 steps a frame, not one
  per document, and an await crosses one frame), every isolated document's group, which its
  Runtime registered as a frame group, is pumped in the same `pump_all`, and each `drain_end()`
  only sweeps. A host does that or calls `drain()` on each, not both: `drain()` beside
  `exec_pump_frame()` pumps a document's group twice a frame. `cvc::pump_exec_frame` is no
  substitute: it does not advance `exec_pump_generation()`, so every `drain_end()` would pump
  again. A host with one document keeps calling `drain()`.
- **Workers.** For an isolated document to run on a worker, the pool needs workers and a shared
  lock manager: give the pool options before anything calls `exec_scheduler()` or
  `lock_manager()` (an `AppRuntime`'s `load()`, its verb registrations and `enable_net` build the
  scheduler), or set `state_exec.threads` in the tree.
- `AppRuntime::declare_thread_affine_prefix(prefix)` declares that a subscriber the host connected
  at or under `prefix` must run on the host thread; an isolated document whose prefix is at, above
  or under a declared one is then pumped on the host thread (`Runtime::declare_thread_affine_prefix`
  underneath). Call it before `load()`; a later call has the placement decided again.
- `AppRuntime::use_script_engine(engine)` keeps an isolated document on the host thread
  (`Runtime::require_host_thread`): an engine's activations run its language inline in their
  steps. Call it before `load()`, as a scripting host's `attach` does.
- `AppRuntime::wait_idle()` waits, without cancelling anything, until no async kernel of the
  document is queued or running: on `exec_async_host()`, and on its group's host when the document
  is isolated. It reads the group the document is in now (`Runtime::current_group()`) and decides
  nothing, so it never builds, moves or destroys the document's group (it may build group 0, as
  `exec_async_host()` does, though `load()` has built it already). `AppRuntime::idle()` counts the
  group's calls and runnable processes the same way. Both also count the kernels still running in
  a group a move retired (`Runtime::retired_calls_in_flight()`, `wait_retired_calls()`): `idle()`
  is false while one runs and `wait_idle()` waits for it, so a host that waits before letting go
  of what its async functions use waits for those too; a later `drain_begin` destroys the retired
  group once they end. Host thread, outside a frame.
- **Groups beside the document's** (threaded Stage 3; [ARIADNE.md](ARIADNE.md) 2.5): an isolated
  `any` document gets `ariadne.exec.parallel_actions` action groups (S3d), listed by
  `Runtime::action_groups()`, and a spawn set of `ariadne.exec.spawn_groups` groups for its
  `spawn-isolated` children (S3b, [above](#spawn-sets)), listed by `Runtime::spawn_groups()`. Both
  read the groups as they are, as `current_group()` does, and decide nothing. They are frame groups
  of the app, so `exec_pump_frame()` pumps them, and `drain()`'s own pump lists them too.
  `AppRuntime::idle()` counts their calls in flight, runnable processes and pending messages, and,
  with either kind, a message still pending at the document's group or group 0; `wait_idle()`
  waits for their hosts' kernels. The document's teardown calls the pool's `kill_owner` of the
  Runtime's owner when it has either kind, and a move does when it has a spawn set.
- Every one of these, like `load()`, `set_root()`, the `set_*_program` calls, `post_input`,
  `post_signal` and the destructors, is a host-thread call made outside a pump: never from a
  native, a callback or a host verb that the app's pool runs (`run_program` only queues, so it may
  be called from inside one). Tearing a Runtime down, or moving its document out of its group,
  while a `pump_all` of the app's pool holds that group is refused in every build, from any thread
  (printed and logged, then the process aborts); a document in group 0, or one whose group no pump
  holds, is not refused.
- **Registrations.** An `AppRuntime`'s verbs and functions, and providers
  (`register_action_intrinsics`), are registered before `load()` or before the first frame. One
  registered once the document's programs run moves an isolated document only the first time
  nothing of it runs (no live action, resident, mount tick or spawned child), at the latest at its
  next restart (a load, `set_root` or a lane's program); until then a late `host_only` name is a
  `NameError` in its `any` group (logged once).

```cpp
cvc::app app;
cvc::pool_options po;
po.threads = cvc::pool_options::auto_threads;
app.exec_pool(po);                                        // first: the lock manager is shared
app.root()("ariadne.exec.isolate_documents").value("1");
std::vector<std::unique_ptr<cvc::ariadne::AppRuntime>> docs;
for (int i = 0; i < 4; ++i) {
  docs.push_back(std::make_unique<cvc::ariadne::AppRuntime>(app, "docs.d" + std::to_string(i)));
  docs.back()->load(path);                                // decides where the document runs
}
for (;;) {
  for (auto &d : docs) d->drain_begin();
  app.exec_pump_frame();                                  // group 0 once, and each document's group
  for (auto &d : docs) d->drain_end();
  // ... render each document ...
}
```

## Type Registration

Register human-readable names and enums for C++ types.

### Registering Type Names

#### registerDataType\<T\>(name) - Register Name

```cpp
template<class T>
void registerDataType(const std::string& datatypename);
```

Associates a friendly name with a C++ type.

```cpp
app.registerDataType<cvc::volume>("Volume");
app.registerDataType<cvc::geometry>("Geometry");
app.registerDataType<std::vector<double>>("DoubleVector");
```

**Macro Shorthand:**
```cpp
#define registerDataType(type) registerDataType<type>(#type)

// Usage
app.registerDataType(volume);      // Registers as "volume"
app.registerDataType(geometry);    // Registers as "geometry"
```

#### dataTypeName(key) - Get Name from Key

```cpp
std::string dataTypeName(const std::string& key);
```

Returns the registered name for the type of data at the key.

```cpp
app.data("myVol", volume);
std::string type = app.dataTypeName("myVol");
// type = "Volume" (if registered)
```

#### dataTypeName\<T\>() - Get Name from Type

```cpp
template<class T>
std::string dataTypeName();
```

Returns the registered name for type `T`.

```cpp
std::string volTypeName = app.dataTypeName<cvc::volume>();
// volTypeName = "Volume"
```

#### dataTypeName(any) - Get Name from boost::any

```cpp
std::string dataTypeName(const boost::any& d);
```

Returns the registered name for a `boost::any` value.

```cpp
boost::any data = myVolume;
std::string name = app.dataTypeName(data);
```

### Registering Type Enums

#### registerDataType\<T\>(enum) - Register Enum

```cpp
template<class T>
void registerDataType(data_type dt);
```

Associates a `data_type` enum value with a C++ type.

```cpp
app.registerDataType<cvc::volume>(cvc::VolumeData);
app.registerDataType<cvc::geometry>(cvc::GeometryData);
```

#### dataType(key) - Get Enum from Key

```cpp
data_type dataType(const std::string& key);
```

Returns the enum for the type of data at the key.

```cpp
data_type type = app.dataType("myVolume");
if (type == cvc::VolumeData) {
    // Handle volume
}
```

#### dataType\<T\>() - Get Enum from Type

```cpp
template<class T>
data_type dataType();
```

Returns the registered enum for type `T`.

```cpp
data_type volType = app.dataType<cvc::volume>();
// volType = cvc::VolumeData
```

## Signals and Observers

Monitor changes to the app state using Boost.Signals2.

### Available Signals

```cpp
map_change_signal dataChanged;       // Fired when data map changes
map_change_signal propertiesChanged; // Fired when properties change
map_change_signal threadsChanged;    // Fired when thread map changes
map_change_signal mutexesChanged;    // Fired when mutex map changes
```

### Connecting to Signals

```cpp
// Monitor data changes
app.dataChanged.connect([](const std::string& key) {
    std::cout << "Data changed: " << key << std::endl;
});

// Monitor property changes
app.propertiesChanged.connect([](const std::string& key) {
    std::cout << "Property changed: " << key << std::endl;
});

// Monitor thread lifecycle
app.threadsChanged.connect([](const std::string& key) {
    if (app.hasThread(key)) {
        double progress = app.threadProgress(key);
        std::cout << key << ": " << (progress * 100) << "%" << std::endl;
    }
});
```

## Utilities

### listify - String ↔ Vector Conversion

#### listify(string) - Parse List

```cpp
std::vector<std::string> listify(const std::string& keylist);
```

Parses a comma-separated string into a vector.

```cpp
auto items = app.listify("item1, item2, item3");
// items = {"item1", "item2", "item3"}
```

#### listify(vector) - Join List

```cpp
std::string listify(const std::vector<std::string>& keys);
```

Joins a vector into a comma-separated string.

```cpp
std::vector<std::string> items = {"a", "b", "c"};
std::string list = app.listify(items);
// list = "a, b, c"
```

### sleep - Cross-Platform Delay

```cpp
void sleep(double ms);
```

Sleeps for the specified milliseconds.

```cpp
app.sleep(100); // Sleep 100ms
```

### log - Logging Output

```cpp
void log(unsigned int level, const std::string& buf);
```

Outputs a log message at the specified level.

```cpp
app.log(0, "Info: Application started");
app.log(1, "Warning: Low memory");
app.log(2, "Error: Failed to load file");
```

## Design Patterns

### Configuration Management Pattern

```cpp
// Load configuration
app.readPropertyMap("config.ini");

// Access throughout application
int width = app.properties<int>("window.width");
std::string theme = app.properties("ui.theme");

// Save modified configuration
app.writePropertyMap("config.ini");
```

### Data Pipeline Pattern

```cpp
// Stage 1: Load data
app.data("input", loadVolume("data.rawiv"));

// Stage 2: Process
auto input = app.data<cvc::volume>("input");
auto processed = applyFilter(input);
app.data("filtered", processed);

// Stage 3: Save results
auto result = app.data<cvc::volume>("filtered");
result.write("output.rawiv");
```

### Progress Monitoring Pattern

```cpp
// GUI thread
void updateProgressBar() {
    if (app.hasThread("processor")) {
        double progress = app.threadProgress("processor");
        std::string info = app.threadInfo("processor");
        
        progressBar->setValue(progress * 100);
        statusLabel->setText(info);
    }
}

// Worker thread
app.startThread("processor", []() {
    thread_feedback feedback("Processing...");
    
    for (int i = 0; i < 100; i++) {
        app.thisThreadInfo("Processing item " + std::to_string(i));
        app.threadProgress(i / 100.0);
        processItem(i);
    }
});
```

### Resource Lock Pattern

```cpp
// Multiple threads accessing same file
void writeResults(const std::string& filename, const Results& r) {
    scoped_lock lock(filename, "Writing results");
    std::ofstream out(filename, std::ios::app);
    out << r.toString() << std::endl;
}

// Called from multiple threads safely
app.startThread("worker1", [&]() {
    writeResults("output.txt", results1);
});
app.startThread("worker2", [&]() {
    writeResults("output.txt", results2);
});
```

### Observable Data Pattern

```cpp
// Setup observer
app.dataChanged.connect([](const std::string& key) {
    if (key == "volume") {
        auto vol = app.data<cvc::volume>(key);
        updateVisualization(vol);
    }
});

// Any code that modifies data triggers update
app.data("volume", newVolume);  // Observer fires automatically
```

## Thread Safety

### Thread-Safe Operations

✅ **All public methods are thread-safe** with fine-grained locking:

```cpp
// Safe from multiple threads
app.data("key1", value1);  // Thread 1
app.data("key2", value2);  // Thread 2
app.properties("prop", val); // Thread 3
```

### Interruption Points

All operations check for thread interruption:

```cpp
app.startThread("worker", []() {
    try {
        for (int i = 0; i < 1000; i++) {
            boost::this_thread::interruption_point();
            // Work
        }
    } catch (boost::thread_interrupted&) {
        // Clean shutdown
    }
});

// Later, from another thread
auto thread = app.threads("worker");
thread->interrupt(); // Cooperative cancellation
```

### Signal Deadlock Prevention

Signals are fired **outside of lock scopes** to prevent deadlocks when observers access the app.

```cpp
// Safe: Observer can access app without deadlock
app.dataChanged.connect([](const std::string& key) {
    // Can safely call app methods here
    auto val = app.data(key);
    app.properties("last.modified", key);
});
```

## Complete Examples

The examples below assume an `app` of type `cvc::app&` is reachable
from the surrounding scope (a function parameter, a class member,
or a local variable created with `cvc::app app;`). Any thread
function or lambda that uses it should capture it by reference
(e.g. `[&app]`).

### Example 1: Volume Processing Pipeline

```cpp
#include <cvc/core/app.h>
#include <cvc/volume/volume.h>

void processingPipeline() {
    // Register types
    app.registerDataType<cvc::volume>("Volume");
    
    // Load configuration
    app.readPropertyMap("pipeline.ini");
    
    // Get input files from config
    auto inputFiles = app.listProperty("pipeline.inputs");
    
    // Load all volumes
    for (size_t i = 0; i < inputFiles.size(); i++) {
        auto key = "input" + std::to_string(i);
        app.data(key, cvc::volume(inputFiles[i]));
    }
    
    // Process each volume in parallel
    auto volumeKeys = app.data<cvc::volume>();
    for (const auto& key : volumeKeys) {
        app.startThread("process_" + key, [key]() {
            thread_feedback feedback("Processing " + key);
            
            auto vol = app.data<cvc::volume>(key);
            
            app.thisThreadInfo("Applying bilateral filter...");
            vol.bilateralFilter(2.0, 0.1);
            app.threadProgress(0.5);
            
            app.thisThreadInfo("Saving result...");
            vol.write("processed_" + key + ".rawiv");
            app.threadProgress(1.0);
        });
    }
    
    // Wait for all processing to complete
    app.wait();
    
    std::cout << "Pipeline complete" << std::endl;
}
```

### Example 2: Multi-threaded Data Processing

```cpp
void parallelProcessing() {
    // Prepare data
    std::vector<cvc::volume> inputs = loadInputs();
    
    // Store in app
    for (size_t i = 0; i < inputs.size(); i++) {
        app.data("input" + std::to_string(i), inputs[i]);
    }
    
    // Process in parallel
    for (size_t i = 0; i < inputs.size(); i++) {
        std::string key = "input" + std::to_string(i);
        app.startThread("worker" + std::to_string(i), [key, i]() {
            thread_feedback feedback;
            
            auto vol = app.data<cvc::volume>(key);
            
            for (int step = 0; step < 10; step++) {
                app.thisThreadInfo("Step " + std::to_string(step));
                app.threadProgress(step / 10.0);
                
                processStep(vol, step);
                
                app.sleep(100); // Simulate work
            }
            
            app.data("output" + std::to_string(i), vol);
        });
    }
    
    // Monitor progress
    while (app.threads().size() > 0) {
        std::cout << "Active threads: " << app.threads().size() << std::endl;
        app.sleep(500);
    }
    
    // Collect results
    auto outputs = app.data<cvc::volume>();
    std::cout << "Processed " << outputs.size() << " volumes" << std::endl;
}
```

### Example 3: Configuration-Driven Application

```cpp
class MyApplication {
public:
    void initialize() {
        // Register types
        app.registerDataType<cvc::volume>("Volume");
        app.registerDataType<cvc::geometry>("Geometry");
        
        // Load configuration
        app.readPropertyMap("myapp.ini");
        
        // Setup from configuration
        int width = app.properties<int>("window.width");
        int height = app.properties<int>("window.height");
        std::string theme = app.properties("ui.theme");
        
        createWindow(width, height, theme);
        
        // Load recent files
        auto recentFiles = app.listProperty("recent.files");
        populateRecentMenu(recentFiles);
        
        // Monitor configuration changes
        app.propertiesChanged.connect([this](const std::string& key) {
            if (key == "ui.theme") {
                applyTheme(app.properties("ui.theme"));
            }
        });
    }
    
    void loadFile(const std::string& path) {
        app.startThread("loader", [this, path]() {
            thread_feedback feedback("Loading file");
            
            app.thisThreadInfo("Reading file: " + path);
            auto vol = cvc::volume(path);
            app.threadProgress(0.5);
            
            app.thisThreadInfo("Updating display");
            app.data("current.volume", vol);
            app.threadProgress(1.0);
            
            // Update recent files
            app.listPropertyAppend("recent.files", path);
        });
    }
    
    void shutdown() {
        // Wait for pending operations
        app.wait();
        
        // Save configuration
        app.writePropertyMap("myapp.ini");
    }
};
```

### Example 4: Thread-Safe File Access

```cpp
void multiThreadedFileWriter() {
    std::vector<std::string> workers = {"A", "B", "C", "D"};
    
    for (const auto& name : workers) {
        app.startThread("writer_" + name, [name]() {
            thread_feedback feedback("Writer " + name);
            
            for (int i = 0; i < 10; i++) {
                // Acquire lock before writing
                {
                    scoped_lock lock("output.log", 
                                   "Writer " + name + " iteration " + std::to_string(i));
                    
                    std::ofstream out("output.log", std::ios::app);
                    out << "Writer " << name << " - Iteration " << i << std::endl;
                }
                
                app.threadProgress(i / 10.0);
                app.sleep(100);
            }
        });
    }
    
    app.wait();
    std::cout << "All writes complete" << std::endl;
}
```

## Best Practices

### 1. Always Use thread_feedback for Long Operations

```cpp
// Good
app.startThread("worker", []() {
    thread_feedback feedback("Working");
    // Automatic progress initialization and cleanup
});

// Avoid
app.startThread("worker", []() {
    // Manual progress management (error-prone)
});
```

### 2. Use Descriptive Keys

```cpp
// Good
app.data("user.preferences.volume1", vol);
app.properties("render.quality.high", "true");

// Avoid
app.data("v1", vol);
app.properties("q", "true");
```

### 3. Leverage Type Registration

```cpp
// Register early in main()
app.registerDataType<cvc::volume>("Volume");
app.registerDataType<cvc::geometry>("Geometry");

// Now get nice names
std::string type = app.dataTypeName("myVolume");
// type = "Volume" instead of mangled C++ name
```

### 4. Use Properties for Configuration

```cpp
// Good - easy to modify without recompiling
app.properties("iterations", 100);
app.writePropertyMap("config.ini");

// Avoid - hardcoded
const int ITERATIONS = 100;
```

### 5. Monitor Thread Progress

```cpp
// Good
app.startThread("processor", []() {
    thread_feedback feedback("Processing");
    for (int i = 0; i < 100; i++) {
        app.threadProgress(i / 100.0);
        app.thisThreadInfo("Processing item " + std::to_string(i));
        // work
    }
});

// Avoid - no progress feedback
app.startThread("processor", []() {
    // User has no idea what's happening
});
```

### 6. Use scoped_lock for Resource Access

```cpp
// Good - automatic lock management
{
    scoped_lock lock("resource", "Operation X");
    accessResource();
}

// Avoid - manual lock management
auto m = app.mutex("resource");
m->lock();
accessResource();
m->unlock(); // Easy to forget!
```

### 7. Handle Thread Interruption

```cpp
// Good
app.startThread("worker", []() {
    try {
        for (int i = 0; i < 1000; i++) {
            boost::this_thread::interruption_point();
            // work
        }
    } catch (boost::thread_interrupted&) {
        cleanup();
    }
});

// Can safely interrupt
app.threads("worker")->interrupt();
```

### 8. Use Signals for Loose Coupling

```cpp
// Good - Observer pattern
app.dataChanged.connect([](const std::string& key) {
    if (key.find("volume.") == 0) {
        updateVisualization();
    }
});

// Avoid - Tight coupling
void setVolume(const cvc::volume& vol) {
    app.data("volume", vol);
    updateVisualization(); // Hard-coded dependency
}
```

---

**Full Documentation:**
- [State API (cvc::state)](STATE_API.md)
- [Testing Guide](TESTING.md)
- [SDF Library](SDF_LIBRARY.md)
