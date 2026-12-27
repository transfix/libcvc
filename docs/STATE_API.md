# State API Reference

> **Scope: this document covers the LOCAL, in-process `cvc::state` API only.**
> It does not describe the distributed layer, which is a separate subsystem
> living alongside it: replication across processes and machines, cluster
> shards, transports (inproc / IPC / gRPC), leased subtree delegation,
> content-addressed blobs, link nodes, expiring state and out-of-band
> messaging. For those see
> [`roadmap/DISTRIBUTED_STATE_ROADMAP.md`](roadmap/DISTRIBUTED_STATE_ROADMAP.md)
> and `USAGE.md` §6 ("Distributed state").
>
> Two behaviours documented below do **not** currently cross a process
> boundary even when a cluster is running: `data()` payloads, and node
> metadata (`comment`, `hidden`, `readOnly`). Only value and child-structure
> changes are journaled for replication today — see the "Known gaps" section
> of the distributed roadmap.
>
> **Header location.** The state subsystem lives under `cvc/state/`: include
> `<cvc/state/state.h>`, `<cvc/state/state_object.h>`,
> `<cvc/state/state_exec/…>`, etc. It moved out of `cvc/core/` in libcvc 3.5.0;
> the old `<cvc/core/state*.h>`, `<cvc/core/distributed_state_session.h>` and
> `<cvc/core/state_exec/…>` paths no longer exist (a hard cutover — no
> forwarding headers were shipped) — see
> [`roadmap/STATE_DIR_LAYOUT_REFACTOR.md`](roadmap/STATE_DIR_LAYOUT_REFACTOR.md).

## Table of Contents

- [Overview](#overview)
- [Core Concepts](#core-concepts)
- [State Tree Structure](#state-tree-structure)
- [Basic Operations](#basic-operations)
  - [Creating and Accessing State Nodes](#creating-and-accessing-state-nodes)
  - [Value Operations](#value-operations)
  - [Data Operations](#data-operations)
  - [Property Management](#property-management)
- [Advanced Features](#advanced-features)
  - [Futures API](#futures-api)
  - [Signals and Callbacks](#signals-and-callbacks)
    - [Callback Safety](#callback-safety)
  - [Thread Safety](#thread-safety)
  - [State Serialization](#state-serialization)
  - [State Object Pattern](#state-object-pattern)
- [Complete API Reference](#complete-api-reference)
  - [Construction and Access](#construction-and-access)
  - [Value Methods](#value-methods)
  - [Data Methods](#data-methods)
  - [Property Methods](#property-methods)
  - [Tree Navigation](#tree-navigation)
  - [Pinned Lookups](#pinned-lookups)
  - [Paths Kept Resolved](#paths-kept-resolved)
  - [Futures Methods](#futures-methods)
  - [Serialization Methods](#serialization-methods)
- [Usage Examples](#usage-examples)
- [Exception Handling](#exception-handling)
- [Performance Considerations](#performance-considerations)
- [Testing](#testing)

## Overview

The `cvc::state` class provides a thread-safe, hierarchical key-value store with signal/slot notifications and futures-based async operations. It serves as the backbone for application state management in libcvc, supporting:

- **Hierarchical organization**: Dot-notation paths create tree structures
- **Type-safe storage**: Template methods with automatic conversion
- **Async notifications**: Signal/slot mechanism for value changes
- **Futures API**: Producer-consumer patterns and blocking waits
- **Property system**: Metadata and attributes per state node
- **Thread safety**: All operations protected by mutex locks
- **Serialization**: JSON import/export for persistence

### Per-app state roots

Each `cvc::app` owns its own state tree. Get the root with the
`app::root()` shorthand:

```cpp
cvc::app app;
cvc::state& root = app.root();
root("app.window.width").value(1920);
```

`app.root()` is exactly equivalent to `cvc::state::instance(app)` —
the second spelling is also fine if it reads better in your
context, e.g. inside templates that already accept an `app&`.

The examples in this document assume `cvc::app app;` is in scope
and use either `app.root()` or `cvc::state::instance(app)` as the
root accessor. Earlier versions of libcvc exposed the root through
a global `cvcstate` macro / `state::instance()` zero-arg singleton;
those have been removed — every caller must now reach the root
through its owning `app`.

## Core Concepts

### State Tree

State nodes are organized in a hierarchical tree structure using dot-notation paths:

```
root
├── app
│   ├── window
│   │   ├── width (value: 1920)
│   │   └── height (value: 1080)
│   └── theme (value: "dark")
└── data
    ├── volume.filename (value: "scan.rawiv")
    └── geometry.mesh (data: geometry object)
```

### Values vs Data

- **Values**: Convertible types (int, double, string) - stored internally as strings
- **Data**: Arbitrary C++ objects stored as `boost::any` - no automatic conversion

### Signals

State nodes emit signals when values/data change, enabling reactive programming:

```cpp
state::instance(app)("sensor.temperature").valueChanged.connect([](std::string val) {
    std::cout << "Temperature: " << val << std::endl;
});
```

## State Tree Structure

### Path Syntax

```cpp
// Dot notation creates parent nodes automatically
state::instance(app)("level1.level2.level3.key");

// Equivalent to:
//   state::instance(app)("level1")
//     .child("level2")
//     .child("level3")
//     .child("key")
```

### Automatic Node Creation

```cpp
// Setting a deep path creates all intermediate nodes
state::instance(app)("new.path.to.value").value(42);

// Creates hierarchy:
//   root -> new -> path -> to -> value
```

## Basic Operations

### Creating and Accessing State Nodes

```cpp
#include <cvc/state/state.h>

// Global convenience function creates/accesses nodes
state s1 = state::instance(app)("app.window.width");

// Direct construction
state s2("app.window.height");

// Access via parent
state parent = state::instance(app)("app.window");
state child = parent.child("title");
```

### Value Operations

```cpp
// Set value (converted to string internally)
state::instance(app)("count").value(42);
state::instance(app)("ratio").value(3.14159);
state::instance(app)("name").value(std::string("libcvc"));

// Get value with type conversion
int count = state::instance(app)("count").value<int>();
double ratio = state::instance(app)("ratio").value<double>();
std::string name = state::instance(app)("name").value<std::string>();

// Check if value exists
if (state::instance(app)("optional.key").initialized()) {
    int val = state::instance(app)("optional.key").value<int>();
}

// Get raw string value
std::string raw = state::instance(app)("count").value();  // "42"
```

**Type names.** Each value carries the name of the type it was written as (`valueTypeName()`).
- A typed write sets the value and its type name together, under one hold of the node's mutex:
  `value<T>(v)` (the type is `dataTypeName<T>()`: `int`, `double`, `bool` ...) or
  `valueWithType(text, type)`. A change of type alone is a change: it fires `valueChanged` and the
  parent's `childChanged` once, and replication carries the new type to peers.
- `value(text)` makes the type name `std::string`, and `value(text, false)` keeps the one the node
  had. For both, an equal text is no change, whatever the type name: nothing is written and
  nothing fires. A string literal or `const char *` passed to `value<T>` is text, as here.
- `valueTypeName(type)` alone sets the name without a signal, so watchers and peers never hear of
  it. Ordinary code uses a typed write instead.

```cpp
state &n = state::instance(app)("count");
n.value(42);                          // "42", int
n.value(std::string("42"));           // equal text: no change, still int
n.valueWithType("42", "std::string"); // the type alone changes: one valueChanged, peers follow
```

**Atomic updates.** Three members compare, or compute, and assign under one hold of the node's
mutex. Another thread's write can't land between the read and the write. They back the DSL's
`state-cas`, `state-swap` and `state-incr` (docs/STATE_EXEC_LOCKS.md, section 4.4).

```cpp
state &owner = state::instance(app)("jobs.j7.owner");
bool claimed = owner.compareAndSetValue("", "worker-3");  // true when it was "", now "worker-3"
std::string before = owner.exchangeValue("worker-4");      // "worker-3"

// f runs under the node's mutex: it must not touch the node. If f throws, the node is unchanged.
std::string hits = state::instance(app)("stats.hits").updateValue([](const std::string &old) {
  return std::to_string((old.empty() ? 0 : std::stoll(old)) + 1);
});
```

- **Signals.** A write that changes the value fires `valueChanged` and the parent's `childChanged`
  once, after the lock is released. A new value equal to the old one succeeds without writing and
  fires nothing. A changed value's type name becomes `std::string`.
- **Type rules.** Each member has an overload that takes a `value_type_rule` as its last
  argument: a changed value's type name is then `rule(old type name, new value)`, decided under
  the same hold of the mutex. The DSL passes `state_exec::atomic_value_type`, which keeps a type
  the new value still fits, so an `int` counter stays an `int` after `state-incr`. The rule runs
  under the node's mutex, so it must not touch the node, and an exception from it leaves the
  node unchanged.
- **Value forms.** `compareAndSetValue` and `exchangeValue` with a rule also take each text as a
  `value_form`: `form(old type name)` gives the text to compare or store, worked out under the same
  hold of the mutex, so it reads the type the update replaces. The DSL's `state-cas` and
  `state-swap` pass one for a bool: `1` or `0` on a bool node, which so stays a bool, and `true` or
  `false` on any other. Like a rule, a form must not touch the node, and an exception from it
  leaves the node unchanged.
- **Links.** These members write the node a read through a transparent link sees. A writable
  transparent link writes its target, as `value(v)` does, and refuses as it does when a link on
  its chain does not write through (`resolveWriteLink`). A transparent link that is not
  writable, or that can't be resolved, throws `read_only_error` instead of taking the write on the
  link node (where `value(v)` would write it). An opaque link is its own node.
- **Read-only nodes** throw `read_only_error`.
- **pycvc** wraps `compareAndSetValue` and `exchangeValue`, without a rule. `updateValue` and the
  overloads with a rule take C++ functions, so they are not wrapped.

### Data Operations

```cpp
// Store arbitrary C++ objects
struct Config {
    int width, height;
    std::string theme;
};

Config cfg{1920, 1080, "dark"};
state::instance(app)("app.config").data(cfg);

// Retrieve with exact type match
try {
    Config loaded = state::instance(app)("app.config").data<Config>();
} catch (const cvc::type_conversion_error& e) {
    std::cerr << "Type mismatch: " << e.what() << std::endl;
}

// Check if data exists
if (state::instance(app)("app.config").has_data()) {
    Config cfg = state::instance(app)("app.config").data<Config>();
}
```

### Property Management

```cpp
// Set property (metadata for state node)
state::instance(app)("value").property("units", "meters");
state::instance(app)("value").property("min", "0.0");
state::instance(app)("value").property("max", "100.0");

// Get property
std::string units = state::instance(app)("value").property("units");

// Check if property exists
if (state::instance(app)("value").has_property("units")) {
    // Property exists
}

// Get all property keys
std::vector<std::string> keys = state::instance(app)("value").property_keys();
```

Properties are named metadata strings beside the comment, for other applications to read: a
recommended `min` and `max`, a `unit`, and so on. They are not the value and do not constrain it.

- `property(key)` of a key that is not set is `""`.
- Setting a property to `""` removes it.
- `propertyChanged` fires with the key.
- Setting a property does not initialize the node.
- `reset()` clears a node's properties.
- They replicate like the comment, as a `set_property` mutation (the key in `type_name`, the
  value in `string_value`), and they travel in snapshots: in-process, over IPC (in a trailer
  that older peers skip) and over gRPC (`SnapshotEntry.properties`).
- Python reaches them on `State` as `property`, `has_property` and `property_keys`.

## Advanced Features

### Futures API

The futures API enables async/await-style programming with state values, providing blocking waits, timeout support, callbacks, and future objects for advanced control. This enables producer-consumer patterns and async message passing through the state tree.

**Key Features:**
- **Blocking waits**: Wait indefinitely for a value to be set
- **Timeout support**: Wait with configurable timeout
- **Callbacks**: Register callbacks that fire when values change
- **Type-safe**: Fully templated with type conversion
- **Thread-safe**: All operations use proper synchronization

#### Blocking Waits

```cpp
// Wait indefinitely for a value to be set
int result = state::instance(app)("computation.result").wait_for_value<int>();

// Wait with timeout (throws timeout_error on timeout)
double value = state::instance(app)("sensor.reading")
    .wait_for_value<double>(boost::chrono::seconds(5));

// Wait for data object
MyStruct data = state::instance(app)("queue.item").wait_for_data<MyStruct>();
```

#### Value Callbacks

```cpp
// Register callback that fires when value changes
int current = state::instance(app)("counter").value<int>([](int newValue) {
    std::cout << "Counter changed to: " << newValue << std::endl;
});

// Callback fires asynchronously whenever counter is updated
state::instance(app)("counter").value(current + 1);  // Triggers callback
```

#### Future Objects

The `value_future<T>()` method returns a `state_future<T>` object for advanced control:

```cpp
// Get a future object for advanced control
auto future = state::instance(app)("async.result").value_future<std::string>();

// Non-blocking check
if (future.is_ready()) {
    std::string val = future.get();
}

// Wait with timeout
if (future.wait_for(boost::chrono::milliseconds(500))) {
    std::string val = future.get();
} else {
    std::cout << "Still waiting..." << std::endl;
}

// Get with timeout (throws on timeout)
std::string val = future.get_for(boost::chrono::seconds(10));

// Block indefinitely
std::string val = future.get();
```

#### Producer-Consumer Pattern

```cpp
// Consumer thread waits for producer
boost::thread consumer([]() {
    // Blocks until producer sets the value
    int result = state::instance(app)("work.result").wait_for_value<int>();
    std::cout << "Got result: " << result << std::endl;
});

// Producer thread does work and sets result
boost::thread producer([]() {
    int result = do_expensive_computation();
    state::instance(app)("work.result").value(result);
});

consumer.join();
producer.join();
```

#### Multiple Consumers

```cpp
// Multiple threads can wait on the same state value
std::vector<boost::thread> consumers;

for (int i = 0; i < 5; ++i) {
    consumers.emplace_back([i]() {
        // All threads will be notified when value is set
        int value = state::instance(app)("broadcast.value").wait_for_value<int>();
        std::cout << "Consumer " << i << " got: " << value << std::endl;
    });
}

// Producer sets value once - all consumers wake up
boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
state::instance(app)("broadcast.value").value(42);

for (auto& t : consumers) {
    t.join();
}
```

#### Comparison with Traditional Approaches

**Before (inefficient polling):**
```cpp
// Inefficient busy-wait polling
while (!state::instance(app)("key").initialized()) {
    boost::this_thread::sleep_for(boost::chrono::milliseconds(10));
}
int val = state::instance(app)("key").value<int>();
```

**After (efficient futures):**
```cpp
// Efficient blocking wait with condition variables
int val = state::instance(app)("key").wait_for_value<int>();
```

#### Futures Implementation Details

**Synchronization:**
- Uses `boost::condition_variable` for blocking waits
- Uses `boost::signals2` for callbacks
- All operations are protected by mutex locks
- Supports multiple waiters on the same state node

**Exception Safety:**
- Timeout operations throw `cvc::timeout_error` with descriptive messages
- `timeout_error` inherits from `cvc::exception` (which inherits from `boost::exception`)
- Type conversion errors in callbacks are silently caught
- Move semantics for `state_future` prevent accidental copies

**Performance:**
- Callbacks execute in the thread that modifies the state
- Futures wake all waiting threads when value changes
- Minimal overhead when features are not used
- Condition variables efficiently wait without busy-spinning

### Signals and Callbacks

State nodes emit signals when values/data/properties change:

```cpp
// Connect to value change signal
state::instance(app)("config.theme").valueChanged.connect([](std::string newTheme) {
    applyTheme(newTheme);
});

// Connect to data change signal
state::instance(app)("mesh.data").dataChanged.connect([]() {
    // Data changed - reload mesh
    cvc::geometry mesh = state::instance(app)("mesh.data").data<cvc::geometry>();
    renderMesh(mesh);
});

// Connect to property change signal
state::instance(app)("slider").propertyChanged.connect([](std::string key, std::string value) {
    std::cout << "Property '" << key << "' = " << value << std::endl;
});

// Signals use boost::signals2 - thread-safe and multi-subscriber
```

#### Callback Safety

Callbacks that modify state can create cascading chains or infinite loops if not carefully designed. Here are common pitfalls and safe patterns to avoid them.

##### Common Pitfalls

**1. Infinite Callback Loops**

Two states that listen to each other create an infinite loop:

```cpp
// ❌ DANGEROUS: Infinite loop
auto connA = state::instance(app)("nodeA").valueChanged.connect([]() {
    state::instance(app)("nodeB").value("trigger");  // Triggers nodeB's callback
});

auto connB = state::instance(app)("nodeB").valueChanged.connect([]() {
    state::instance(app)("nodeA").value("trigger");  // Triggers nodeA's callback → LOOP!
});

state::instance(app)("nodeA").value("start");  // Stack overflow or hang!
```

**2. Deep Callback Chains**

Long chains can exhaust stack space (typically >100-1000 levels):

```cpp
// ⚠️ RISKY: Deep chain without limits
for (int i = 0; i < 1000; ++i) {
    std::string current = "node" + std::to_string(i);
    std::string next = "node" + std::to_string(i + 1);
    
    state::instance(app)(current).valueChanged.connect([next, i]() {
        state::instance(app)(next).value(i);  // Each callback triggers the next
    });
}
```

**3. Uncontrolled Cascade Effects**

Exponential fan-out can cause performance issues:

```cpp
// ⚠️ RISKY: Exponential callback explosion
state::instance(app)("parent").valueChanged.connect([]() {
    for (int i = 0; i < 100; ++i) {
        state::instance(app)("child" + std::to_string(i)).value(i);
        // If each child also triggers more callbacks...
    }
});
```

##### Safe Patterns

**Pattern 1: Iteration Counter Guard**

Limit recursive calls with counters:

```cpp
// ✅ SAFE: Counter prevents infinite loops
std::atomic<int> nodeA_count(0);
std::atomic<int> nodeB_count(0);
const int MAX_ITERATIONS = 10;

auto connA = state::instance(app)("nodeA").valueChanged.connect([&nodeA_count]() {
    int count = nodeA_count.fetch_add(1);
    if (count < MAX_ITERATIONS) {
        state::instance(app)("nodeB").value(count);
    }
});

auto connB = state::instance(app)("nodeB").valueChanged.connect([&nodeB_count]() {
    int count = nodeB_count.fetch_add(1);
    if (count < MAX_ITERATIONS) {
        state::instance(app)("nodeA").value(count);
    }
});
```

**Pattern 2: Processing Flag (Re-entry Prevention)**

Use atomic flags to prevent re-entry:

```cpp
// ✅ SAFE: Processing flag prevents re-entry
struct GuardedCallback {
    std::atomic<bool> processing{false};
    
    void operator()(const std::string& trigger_key) {
        // Try to acquire processing flag
        bool expected = false;
        if (!processing.compare_exchange_strong(expected, true)) {
            return;  // Already processing, skip to prevent loop
        }
        
        state::instance(app)(trigger_key).value("update");
        processing.store(false);
    }
};

GuardedCallback guardA, guardB;
state::instance(app)("nodeA").valueChanged.connect([&guardA]() { guardA("nodeB"); });
state::instance(app)("nodeB").valueChanged.connect([&guardB]() { guardB("nodeA"); });
```

**Pattern 3: Change Detection Guard**

Only trigger when values actually change:

```cpp
// ✅ SAFE: Only trigger on actual changes
struct ChangeDetector {
    std::string last_value;
    boost::mutex mutex;
    
    bool hasChanged(const std::string& new_value) {
        boost::lock_guard<boost::mutex> lock(mutex);
        if (last_value == new_value) return false;
        last_value = new_value;
        return true;
    }
};

ChangeDetector detector;
state::instance(app)("watched").valueChanged.connect([&detector]() {
    std::string value = state::instance(app)("watched").value();
    if (detector.hasChanged(value)) {
        state::instance(app)("dependent").value(value);
    }
});
```

**Pattern 4: Depth Tracking**

Monitor and limit call stack depth:

```cpp
// ✅ SAFE: Depth tracking prevents stack overflow
thread_local int callback_depth = 0;
const int MAX_CALLBACK_DEPTH = 50;

struct DepthGuard {
    bool exceeded = false;
    
    DepthGuard() {
        if (++callback_depth > MAX_CALLBACK_DEPTH) {
            exceeded = true;
            --callback_depth;
        }
    }
    
    ~DepthGuard() {
        if (!exceeded) --callback_depth;
    }
};

state::instance(app)("node").valueChanged.connect([]() {
    DepthGuard guard;
    if (guard.exceeded) {
        std::cerr << "Warning: Max callback depth exceeded!\n";
        return;
    }
    processCallback();
});
```

**Pattern 5: Async Operations**

Break recursion using thread pools:

```cpp
// ✅ SAFE: Async breaks the call stack
state::instance(app)("nodeA").valueChanged.connect([]() {
    app.thread("worker", []() {
        state::instance(app)("nodeB").value("update");
    });
});
```

##### Design Guidelines

1. **Avoid Circular Dependencies**: Design state relationships as directed acyclic graphs (DAGs)
2. **Use Convergent Callbacks**: Design callbacks that converge to stable states
3. **Make Callbacks Idempotent**: Same input should produce same result when called multiple times
4. **Document Callback Chains**: Comment expected sequences and max depth
5. **Monitor Performance**: Track callback execution in production code

##### Recommended Limits

Based on testing with `PerformanceCallbackChains`:

- **Linear chains**: Safe up to ~100 levels
- **Fan-out factor**: Keep below 50 children per callback when those children have callbacks
- **Iteration limits**: Set to 10-20 for mutually triggering callbacks
- **Concurrent callbacks**: Tested safe with 1000+ simultaneous callbacks

##### Example: Safe Validation Pipeline

```cpp
class ValidationPipeline {
private:
    std::atomic<bool> validating{false};
    std::vector<boost::signals2::connection> connections;
    
public:
    void setup() {
        // Step 1: Input → Validation (with re-entry guard)
        connections.push_back(
            state::instance(app)("pipeline.input").valueChanged.connect([this]() {
                bool expected = false;
                if (!validating.compare_exchange_strong(expected, true)) {
                    return;  // Already validating
                }
                
                std::string input = state::instance(app)("pipeline.input").value();
                bool valid = validateInput(input);
                state::instance(app)("pipeline.valid").value(valid);
                validating.store(false);
            })
        );
        
        // Step 2: Validation → Processing (conditional, no loop back)
        connections.push_back(
            state::instance(app)("pipeline.valid").valueChanged.connect([]() {
                bool valid = state::instance(app)("pipeline.valid").value<bool>();
                if (valid) {
                    std::string input = state::instance(app)("pipeline.input").value();
                    std::string processed = processInput(input);
                    state::instance(app)("pipeline.output").value(processed);
                }
            })
        );
        
        // Step 3: Output → UI Update (terminal, no further callbacks)
        connections.push_back(
            state::instance(app)("pipeline.output").valueChanged.connect([]() {
                std::string output = state::instance(app)("pipeline.output").value();
                updateUI(output);  // Terminal: no further state changes
            })
        );
    }
    
    ~ValidationPipeline() {
        for (auto& conn : connections) conn.disconnect();
    }
};
```

This pipeline is safe because:
- ✅ Re-entry guard prevents loops
- ✅ DAG structure (input → valid → output)
- ✅ Terminal callbacks don't trigger further changes
- ✅ Conditional execution prevents unnecessary chains

### Thread Safety

All `cvc::state` operations are thread-safe via mutex protection. A bare `state&` or `state*` does
not keep its node alive, though: on a thread that a sweep or a delete could run against, hold the
node through the [pinned lookups](#pinned-lookups).

```cpp
// Multiple threads can safely access the same state
boost::thread t1([](){ state::instance(app)("shared").value(1); });
boost::thread t2([](){ state::instance(app)("shared").value(2); });
boost::thread t3([](){ int v = state::instance(app)("shared").value<int>(); });

t1.join(); t2.join(); t3.join();

// Futures enable producer-consumer patterns
boost::thread producer([](){ 
    state::instance(app)("result").value(compute()); 
});
boost::thread consumer([](){ 
    int result = state::instance(app)("result").wait_for_value<int>(); 
});
```

#### Thread Safety in Async Callbacks

**Important:** When using `state_object<T>` or connecting to signals, callbacks execute in **separate threads** spawned asynchronously. This design has an important implication for reading state values within callbacks.

##### The Race Condition

The template method `value<T>(const T& v)` updates state in two steps:

1. Convert value to string: `std::string str_value = boost::lexical_cast<std::string>(v)`
2. Acquire lock and atomically update `_valueTypeName` and `_value`
3. Release lock and fire signals

However, before December 2025, there was a race condition where `_valueTypeName` and `_value` were updated in separate lock scopes:

```cpp
// OLD CODE (had race condition):
template <class T> state& value(const T& v) {
  {
    boost::mutex::scoped_lock lock(_mutex);
    _valueTypeName = app.dataTypeName<T>();
  }  // Lock released here - RACE WINDOW!
  return value(boost::lexical_cast<std::string>(v), false);
}
```

This created a window where async callbacks could read:
- `_valueTypeName` = "int" (new type)
- `_value` = "false" (old string value from previous bool)

When the callback tried `value<int>()`, which does `boost::lexical_cast<int>("false")`, it would throw `boost::bad_lexical_cast`.

##### The Fix (December 2025)

The template method now updates both fields atomically under a single lock:

```cpp
// CURRENT CODE (atomic update):
template <class T> state& value(const T& v) {
  std::string str_value = boost::lexical_cast<std::string>(v);
  
  {
    boost::mutex::scoped_lock lock(_mutex);
    if(_value == str_value) return *this; // Early return if unchanged
    
    _valueTypeName = app.dataTypeName<T>();
    _value = str_value;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
    _valueCondition.notify_all();
  }
  
  valueChanged();
  if(parent()) parent()->childChanged(fullName());
  return *this;
}
```

**Key improvements:**
1. ✅ `_valueTypeName` and `_value` updated atomically in single lock scope
2. ✅ Early return for unchanged values (preserves `_lastMod` semantics)
3. ✅ Lexical cast performed before taking lock (avoid holding lock during conversion)
4. ✅ Condition variable notification for futures API

##### Best Practices for Async Callbacks

Even with the atomic fix, defensive coding in callbacks is recommended:

```cpp
class MyObject : public state_object<MyObject> {
protected:
    virtual void handleStateChanged(const std::string& childState) override {
        if (childState.find("counter") != std::string::npos) {
            try {
                // Defensive: catch any unexpected conversion errors
                int value = getState("counter").value<int>();
                processValue(value);
            } catch (const boost::bad_lexical_cast& e) {
                // Log and handle gracefully
                app.log(1, "Warning: Failed to convert counter value");
            }
        }
    }
};
```

**Why defensive coding is still valuable:**
- Handles edge cases during rapid state changes
- Graceful degradation if future refactoring introduces issues
- Better error messages for debugging
- Prevents crashes in production code

##### Testing Async Callback Safety

The test suite includes specific tests for this scenario:

```cpp
TEST(StateTest, StateObjectAsyncHandlers) {
  ConfigurationObject config;
  
  int initialCount = config.resizeCount.load();
  
  // Rapid changes that previously triggered race condition
  for (int i = 0; i < 10; ++i) {
    config.getState("width").value(1920 + i * 100);
  }
  
  // Wait for async handlers to complete
  boost::this_thread::sleep_for(boost::chrono::milliseconds(1000));
  
  // Verify handlers executed without crashes
  int finalCount = config.resizeCount.load();
  EXPECT_GT(finalCount, initialCount);
}
```

This test rapidly changes integer values, which previously would cause `bad_lexical_cast` exceptions in the async handlers. The fix ensures all handlers can safely read the updated values.

### State Serialization

```cpp
// Export state tree to JSON string
std::string json = state::instance(app).dump();

// Import from JSON (merges with existing state)
state::instance(app).read(json_string);

// Serialization preserves:
// - Value data (as strings)
// - Properties (key-value pairs)
// - Tree hierarchy

// Note: Data objects (boost::any) are NOT serialized
```

### State Object Pattern

The `cvc::state_object<T>` template class provides a convenient base class for objects that want to store their member data in the state tree. This enables automatic state monitoring, easy persistence, and external control of object state.

**Key Features:**
- **Automatic state registration**: Each instance gets a unique state path based on class name and memory address
- **Change notifications**: `handleStateChanged()` callback fires when any child state changes
- **Thread-safe updates**: State changes trigger async handlers in separate threads
- **Easy access**: Convenient `getState()` and `stateName()` helper methods
- **Type registration**: Automatically registers the class type with the bound `cvc::app`

#### Basic Usage

```cpp
#include <cvc/state/state_object.h>

// Inherit from state_object<YourClass>
class Configuration : public state_object<Configuration> {
public:
    Configuration() {
        // Initialize default values
        getState("width").value(1920);
        getState("height").value(1080);
        getState("fullscreen").value(false);
    }
    
protected:
    // Override to handle state changes
    virtual void handleStateChanged(const std::string& childState) override {
        if (childState == "width" || childState == "height") {
            resizeWindow(
                getState("width").value<int>(),
                getState("height").value<int>()
            );
        } else if (childState == "fullscreen") {
            setFullscreen(getState("fullscreen").value<bool>());
        }
    }
    
private:
    void resizeWindow(int w, int h) { /* ... */ }
    void setFullscreen(bool fs) { /* ... */ }
};
```

#### External State Access

Other parts of your application can access and modify object state using the generated state path:

```cpp
Configuration* config = new Configuration();

// State path format: <TypeName>/<InstanceAddress>/<ChildState>
// Example: "Configuration/0x7f8a1c000a10/width"

// Access via the object
config->getState("width").value(2560);  // Triggers handleStateChanged()

// Or access globally if you know the path
std::string path = config->stateName("width");
state::instance(app)(path).value(2560);  // Same effect
```

#### Monitoring Object State

The state tree integration makes it easy to monitor and log state changes:

```cpp
class DataProcessor : public state_object<DataProcessor> {
public:
    DataProcessor() {
        // Set up properties
        getState("status").value("idle");
        getState("progress").value(0.0);
        getState("error_count").value(0);
    }
    
    void processData(const std::vector<double>& data) {
        getState("status").value("processing");
        
        for (size_t i = 0; i < data.size(); ++i) {
            try {
                processItem(data[i]);
                getState("progress").value(
                    static_cast<double>(i) / data.size()
                );
            } catch (const std::exception& e) {
                int count = getState("error_count").value<int>();
                getState("error_count").value(count + 1);
            }
        }
        
        getState("status").value("complete");
        getState("progress").value(1.0);
    }
    
protected:
    virtual void handleStateChanged(const std::string& childState) override {
        // Log all state changes
        app.log(2, str(boost::format("DataProcessor: %s = %s") 
            % childState 
            % getState(childState).value()));
            
        // React to specific changes
        if (childState == "error_count") {
            int errors = getState("error_count").value<int>();
            if (errors > 10) {
                app.log(0, "Too many errors, halting processing");
                // Take corrective action
            }
        }
    }
    
private:
    void processItem(double value) { /* ... */ }
};
```

#### Multi-threaded State Updates

State changes automatically spawn threads for `handleStateChanged()`, making the pattern safe for concurrent updates:

```cpp
class Renderer : public state_object<Renderer> {
public:
    Renderer() {
        getState("camera.position").value("0,0,10");
        getState("camera.target").value("0,0,0");
        getState("render_mode").value("solid");
    }
    
protected:
    virtual void handleStateChanged(const std::string& childState) override {
        // This runs in a separate thread for each state change
        // Safe to perform expensive operations here
        
        if (childState.find("camera.") == 0) {
            updateCameraFromState();
            requestRedraw();
        } else if (childState == "render_mode") {
            std::string mode = getState("render_mode").value();
            setRenderMode(mode);
            requestRedraw();
        }
    }
    
private:
    void updateCameraFromState() {
        // Parse and update camera
        std::string pos = getState("camera.position").value();
        std::string target = getState("camera.target").value();
        // ... apply to camera
    }
    
    void setRenderMode(const std::string& mode) { /* ... */ }
    void requestRedraw() { /* ... */ }
};

// Multiple threads can safely update the renderer's state
boost::thread t1([&renderer]() {
    renderer.getState("camera.position").value("5,5,5");
});

boost::thread t2([&renderer]() {
    renderer.getState("render_mode").value("wireframe");
});

t1.join();
t2.join();
// Both state changes trigger handleStateChanged() in separate threads
```

#### Persistence and Serialization

Since state_object integrates with the state tree, persistence is automatic:

```cpp
class AppSettings : public state_object<AppSettings> {
public:
    void loadDefaults() {
        getState("window.width").value(1920);
        getState("window.height").value(1080);
        getState("theme").value("dark");
        getState("language").value("en");
    }
    
    void save(const std::string& filename) {
        // Export this object's state subtree to JSON
        std::string json = getState().dump();
        std::ofstream file(filename);
        file << json;
    }
    
    void load(const std::string& filename) {
        std::ifstream file(filename);
        std::string json((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
        getState().read(json);
        // handleStateChanged() will be called for each restored value
    }
    
protected:
    virtual void handleStateChanged(const std::string& childState) override {
        // React to loaded settings
        if (childState == "theme") {
            applyTheme(getState("theme").value());
        }
    }
};
```

#### State Object API

The `state_object<T>` template provides these methods:

**Constructor:**
- Registers the type with the bound `cvc::app`
- Sets up automatic state change monitoring
- Each instance gets a unique state path: `<TypeName>/<InstanceAddress>`

**Protected Methods:**
```cpp
// Override to handle state changes
virtual void handleStateChanged(const std::string& childState);
```

**Public Methods:**
```cpp
// Get state path for this instance (with optional child)
std::string stateName(const std::string& childState = std::string()) const;

// Access state tree for this instance
state& getState(const std::string& s = std::string()) const;
```

**Destructor:**
- Disconnects state change monitoring
- State tree data persists until explicitly cleared

#### Implementation Notes

**Thread Safety:**
- Each `handleStateChanged()` call runs in its own thread
- Thread name format: `<statePath>_stateChanged`
- Non-blocking: state modifications return immediately
- Multiple simultaneous state changes spawn multiple handler threads

**State Path Format:**
```
<TypeName>/<InstanceAddress>/<ChildState>
Example: Configuration/0x7f8a1c000a10/window.width
```

**Performance Considerations:**
- Keep `handleStateChanged()` implementations lightweight
- Heavy operations are fine (they run in separate threads)
- Avoid modifying the same state from within `handleStateChanged()` (potential recursion)

**Best Practices:**
1. Initialize default state values in constructor
2. Use `handleStateChanged()` to react to external modifications
3. Use child state paths for logical grouping (e.g., "window.width", "window.height")
4. Add logging in `handleStateChanged()` for debugging
5. Use state properties for metadata (units, ranges, descriptions)
6. Use batching for multiple related state changes (see below)
7. Use `waitForHandlers()` instead of arbitrary sleeps in tests

### State Change Batching

The `state_object` template supports **batching** of state changes to prevent thread floods when multiple values are modified rapidly. Without batching, each state change spawns a new handler thread immediately.

#### The Problem

```cpp
ConfigurationObject config;

// Each change spawns a separate handler thread immediately
config.getState("width").value(1024);   // Thread 1 spawns
config.getState("width").value(1280);   // Thread 2 spawns
config.getState("width").value(1920);   // Thread 3 spawns
config.getState("height").value(768);   // Thread 4 spawns
config.getState("height").value(1080);  // Thread 5 spawns

// Result: 5 handler threads, even though we only care about final values!
```

**Issues:**
- **Thread flood**: Hundreds of threads for rapid UI updates
- **Race conditions**: Handlers may execute out of order
- **Resource waste**: Processing intermediate values we don't need
- **Unpredictable timing**: Hard to know when handlers complete

#### The Solution: `state_change_batch_scope`

```cpp
ConfigurationObject config;

{
    state_change_batch_scope<ConfigurationObject> batch(config);
    
    config.getState("width").value(1024);   // Queued
    config.getState("width").value(1280);   // Replaces previous
    config.getState("width").value(1920);   // Replaces previous
    config.getState("height").value(768);   // Queued
    config.getState("height").value(1080);  // Replaces previous
    
} // Scope ends: Only 2 threads spawn (one for width, one for height)

config.waitForHandlers(); // Wait for completion
```

**Benefits:**
- ✅ Only 2 threads instead of 5
- ✅ Handlers see final values, not intermediate ones
- ✅ Deterministic ordering with explicit flush points
- ✅ `waitForHandlers()` provides clean synchronization

#### Batching API

**RAII Scope (Recommended):**
```cpp
template <class This>
class state_change_batch_scope
{
public:
    explicit state_change_batch_scope(state_object<This>& obj);
    ~state_change_batch_scope();  // Auto-flushes
    void flush();  // Manual flush before scope ends
};
```

**Manual Batching:**
```cpp
// state_object<T> methods
void beginBatch();           // Start batching
void endBatch();             // Flush pending changes
void waitForHandlers();      // Wait for all handlers to complete
```

#### Usage Patterns

**1. Basic RAII Pattern (Recommended):**
```cpp
void updateWindowSize(ConfigurationObject& config, int w, int h) {
    state_change_batch_scope<ConfigurationObject> batch(config);
    config.getState("width").value(w);
    config.getState("height").value(h);
} // Handlers spawn here

config.waitForHandlers();
```

**2. Manual Flush:**
```cpp
{
    state_change_batch_scope<ConfigurationObject> batch(config);
    config.getState("width").value(1920);
    config.getState("height").value(1080);
    
    batch.flush();              // Spawn handlers NOW
    config.waitForHandlers();   // Wait for completion
    
    // More changes won't spawn (already flushed)
    config.getState("width").value(2560);
}
```

**3. Nested Batching:**
```cpp
{
    state_change_batch_scope<ConfigurationObject> outer(config);
    config.getState("width").value(800);
    
    {
        state_change_batch_scope<ConfigurationObject> inner(config);
        config.getState("width").value(1024);
        config.getState("height").value(768);
    } // Inner ends, outer still active - no handlers yet
    
    config.getState("width").value(1920); // Final value
} // Outer ends - NOW handlers spawn
```

**4. Rapid Updates (UI/Animation):**
```cpp
void animateResize(ConfigurationObject& config) {
    state_change_batch_scope<ConfigurationObject> batch(config);
    
    for (int i = 0; i < 100; ++i) {
        config.getState("width").value(1920 + i);
        config.getState("height").value(1080 + i);
    }
    // Without batching: 200 threads!
    // With batching: 2 threads (final width and height)
}
```

#### When to Use Batching

**✅ Use batching when:**
1. Multiple related changes happen at once (window resize, config loading)
2. Rapid updates from user input or animation
3. Loading/restoring state from files
4. Testing - eliminates arbitrary sleeps, provides deterministic timing

**❌ Don't use batching when:**
1. Single isolated change - no benefit
2. Changes need immediate processing

#### Performance Impact

**Without Batching (100 width updates):**
- Threads spawned: 100
- Time: ~500-1000ms
- Memory: 100 thread stacks

**With Batching (100 width updates):**
- Threads spawned: 1
- Time: ~5-10ms
- Memory: 1 thread stack

**Result: ~100x fewer threads, ~100x faster**

#### Thread Safety

- Each `state_object` has its own independent batch queue
- Multiple threads can batch changes to different objects simultaneously
- Nested batching is thread-safe within a single object
- `waitForHandlers()` is thread-safe from any thread

#### Migration from Arbitrary Sleeps

**Before:**
```cpp
TEST(MyTest, ConfigChanges) {
    ConfigurationObject config;
    config.getState("width").value(1920);
    
    // Arbitrary sleep - fragile on slow systems
    boost::this_thread::sleep_for(boost::chrono::milliseconds(500));
    
    EXPECT_EQ(config.lastWidth, 1920);
}
```

**After:**
```cpp
TEST(MyTest, ConfigChanges) {
    ConfigurationObject config;
    
    {
        state_change_batch_scope<ConfigurationObject> batch(config);
        config.getState("width").value(1920);
    }
    
    config.waitForHandlers(); // Deterministic!
    EXPECT_EQ(config.lastWidth, 1920);
}
```

**Benefits:**
- ✅ No arbitrary timeouts
- ✅ Works on slow/fast machines
- ✅ Deterministic behavior
- ✅ Faster test execution

#### Implementation Details

The batching mechanism uses:
- **`std::set<std::string>`** for pending changes (automatic deduplication)
- **Batch depth counter** for nested scope support
- **Mutex protection** for thread-safe queue access

Changes are queued by full state path:
```cpp
config.getState("width").value(1024);  // Queues "This.0x12345.width"
config.getState("width").value(1920);  // Replaces (same key in set)
```

### State Locking - Exclusive Access Coordination

#### Overview

The `state_lock_scope<T>` template provides RAII-based exclusive access coordination for state objects. When a thread acquires a lock on a state object, other threads attempting to acquire the same lock will block until it's released.

**Important**: This is a **cooperative coordination mechanism**, not enforced access control. Direct state modifications without acquiring the lock are still possible. It's designed for threads that need to coordinate exclusive access to a state object.

#### The Problem

Multiple threads modifying the same state object can lead to:
- **Interleaved modifications**: Thread A's multi-step update interrupted by Thread B
- **Race conditions**: Unpredictable ordering of state changes
- **Inconsistent state**: Partial updates visible to other threads

Example problematic scenario:
```cpp
// Thread 1: Multi-step configuration
config.getState("width").value(1920);
config.getState("height").value(1080);
config.getState("aspect_ratio").value(16.0/9.0);

// Thread 2: Concurrent modification
config.getState("width").value(1024);  // Interleaves!

// Result: Inconsistent state (1024x1080 with 16:9 ratio)
```

#### The Solution: `state_lock_scope`

Use RAII to coordinate exclusive access:

```cpp
void Thread1() {
    state_lock_scope<ConfigurationObject> lock(config);
    
    // Exclusive access - Thread 2 will block
    config.getState("width").value(1920);
    config.getState("height").value(1080);
    config.getState("aspect_ratio").value(16.0/9.0);
}  // Lock released here

void Thread2() {
    state_lock_scope<ConfigurationObject> lock(config);
    
    // Blocks until Thread1 releases lock
    config.getState("width").value(1024);
    config.getState("height").value(768);
}
```

#### API Reference

```cpp
template<class This>
class state_lock_scope
{
public:
    // Constructor - acquires lock
    explicit state_lock_scope(state_object<This>& obj);
    
    // Destructor - releases lock automatically
    ~state_lock_scope();
    
    // Manual unlock (can't re-lock)
    void unlock();
    
    // Non-copyable, non-movable
    state_lock_scope(const state_lock_scope&) = delete;
    state_lock_scope& operator=(const state_lock_scope&) = delete;
};
```

#### Usage Patterns

**Pattern 1: Basic Exclusive Access**

Coordinate multi-step state updates:

```cpp
void updateConfiguration(ConfigurationObject& config, int w, int h) {
    state_lock_scope<ConfigurationObject> lock(config);
    
    config.getState("width").value(w);
    config.getState("height").value(h);
    config.getState("aspect_ratio").value(static_cast<double>(w) / h);
    config.getState("last_update").value(getCurrentTime());
}
```

**Pattern 2: Critical Sections**

Protect read-modify-write sequences:

```cpp
void incrementCounter(ConfigurationObject& config) {
    state_lock_scope<ConfigurationObject> lock(config);
    
    int current = config.getState("counter").value<int>();
    config.getState("counter").value(current + 1);
}
```

**Pattern 3: Early Unlock**

Release lock before expensive operations:

```cpp
void processWithLock(ConfigurationObject& config) {
    state_lock_scope<ConfigurationObject> lock(config);
    
    // Critical section
    std::string data = config.getState("data").value();
    config.getState("status").value("processing");
    
    lock.unlock();  // Release early
    
    // Non-critical work (no lock needed)
    std::string result = expensiveComputation(data);
    
    // Need lock again? Create new scope
    {
        state_lock_scope<ConfigurationObject> lock2(config);
        config.getState("result").value(result);
    }
}
```

**Pattern 4: Combining with Batching**

Use both batching and locking for optimal performance:

```cpp
void bulkUpdate(ConfigurationObject& config, std::vector<int> values) {
    state_lock_scope<ConfigurationObject> lock(config);
    state_change_batch_scope<ConfigurationObject> batch(config);
    
    // Exclusive access + deduplication
    for (int val : values) {
        config.getState("value").value(val);
        config.getState("timestamp").value(getTime());
    }
    
}  // Batch flushes, then lock releases
```

#### Lock Hierarchy and Parent Access

**Important**: Locking a child state does **NOT** block access to parent state objects.

```cpp
ConfigurationObject config;
StateObject<int>& childState = config.getState("child");

// Thread 1: Locks child
state_lock_scope<StateObject<int>> lock(childState);
childState.value(42);

// Thread 2: Can still access parent (NOT blocked)
config.getState("other_child").value(100);  // ✅ Works fine
```

This design allows fine-grained locking without blocking unrelated state modifications.

#### Coordination Model

`state_lock_scope` is a **coordination primitive**, not an enforcement mechanism:

✅ **What it does:**
- Blocks other threads from acquiring the lock
- Provides mutual exclusion between cooperating threads
- Guarantees serialized access for threads using locks

❌ **What it doesn't do:**
- Prevent direct state access without a lock
- Enforce access control at the API level
- Block `getState()` or `value()` calls from other threads

**Example:**

```cpp
// Thread 1: Holds lock
state_lock_scope<ConfigurationObject> lock(config);
config.getState("width").value(1920);

// Thread 2: Also uses lock - BLOCKS
state_lock_scope<ConfigurationObject> lock2(config);  // Waits for Thread 1

// Thread 3: Direct access - NOT BLOCKED
config.getState("height").value(1080);  // ⚠️ No coordination
```

**Design rationale**: Enforcing locks in `getState()` caused deadlocks due to signal callbacks and re-entrant patterns. The coordination model provides synchronization for threads that need it while maintaining flexibility.

#### Thread Safety Guarantees

- **Lock acquisition**: Thread-safe via internal mutex
- **Lock release**: Automatic in destructor (exception-safe)
- **Multiple locks**: Different state objects can be locked independently
- **Nested scopes**: Same thread can nest locks (but consider refactoring)

#### Best Practices

1. **Keep critical sections short**: Hold locks only as long as needed
2. **Avoid blocking operations**: Don't do I/O or sleep while holding lock
3. **Document locking requirements**: Comment which functions expect locks
4. **Consistent locking**: If one thread uses lock, all should
5. **Combine with batching**: Use both for complex multi-state updates
6. **Consider deadlock**: Don't acquire multiple locks without careful ordering

#### Testing Patterns

**Verify exclusive access:**

```cpp
TEST(StateTest, ExclusiveAccess) {
    ConfigurationObject config;
    std::atomic<bool> holder_finished(false);
    
    boost::thread t1([&]() {
        state_lock_scope<ConfigurationObject> lock(config);
        boost::this_thread::sleep_for(boost::chrono::milliseconds(50));
        holder_finished.store(true);
    });
    
    boost::thread t2([&]() {
        boost::this_thread::sleep_for(boost::chrono::milliseconds(10));
        state_lock_scope<ConfigurationObject> lock(config);
        EXPECT_TRUE(holder_finished.load());  // t1 must be done
    });
    
    t1.join();
    t2.join();
}
```

**Use `waitForHandlers()` for deterministic tests:**

```cpp
TEST(StateTest, LockWithWait) {
    ConfigurationObject config;
    
    {
        state_lock_scope<ConfigurationObject> lock(config);
        config.getState("value").value(42);
    }
    
    config.waitForHandlers();  // Wait for signal handlers
    EXPECT_EQ(config.lastValue, 42);
}
```

## Complete API Reference

### Construction and Access

```cpp
// Per-app root accessor (preferred call-site spelling)
namespace cvc {
  state& app::root();                     // member shorthand
  state& state::instance(app& ctx);       // free-form equivalent
}
// Then use the functor form for child paths:
app.root()("level1.level2.key");
cvc::state::instance(app)("level1.level2.key");

// Direct construction
state(const std::string& name = std::string());

// Copy semantics (shallow copy - same node)
state(const state& s);
state& operator=(const state& s);
```

### Value Methods

```cpp
// Get raw string value
std::string value() const;

// Get typed value
template<class T>
T value() const;

// Get value with callback
template<class T>
T value(const boost::function<void(T)>& callback);

// Set value
template<class T>
void value(const T& val);

// Wait for value (futures API)
template<class T>
T wait_for_value(boost::chrono::milliseconds timeout = boost::chrono::milliseconds(0));

// Get value future
template<class T>
state_future<T> value_future();

// Check if initialized
bool initialized() const;
```

### Data Methods

```cpp
// Get data (internal boost::any)
boost::any data() const;

// Get typed data (throws type_conversion_error on mismatch)
template<class T>
T data();

// Get data with callback
template<class T>
T data(const boost::function<void(T)>& callback);

// Set data
void data(const boost::any& d);

// Wait for data (futures API)
template<class T>
T wait_for_data(boost::chrono::milliseconds timeout = boost::chrono::milliseconds(0));

// Check if data exists
bool has_data() const;
```

### Property Methods

```cpp
// Get property value
std::string property(const std::string& key) const;

// Set property
void property(const std::string& key, const std::string& val);

// Check if property exists
bool has_property(const std::string& key) const;

// Get all property keys
std::vector<std::string> property_keys() const;
```

### Tree Navigation

```cpp
// Get child node
state child(const std::string& name);

// Get parent node
state parent();

// Get node name
std::string name() const;

// Get full path
std::string path() const;

// Get all children
std::vector<state> children();

// Walk a path that may pass through transparent links (below)
state *findThroughLinks(const std::string &path, std::size_t hop_budget = 64);
state &childThroughLinks(const std::string &path, bool refuse_read_only = false,
                         std::size_t hop_budget = 64);
```

`findDescendant` and `operator()` walk physical children, so with `hole` linked to `s`,
`root.findDescendant("hole.a")` is the link node's own child, not `s.a`. The two walks above
follow a transparent link on every hop of the path, which is how an Ariadne `link:` hole grants a
subtree (ARIADNE.md §7.4). Opaque links are never followed.

- `findThroughLinks` is the read view and creates nothing. Each hop that lands on a resolvable
  transparent link continues at its target, the last hop included. A broken or cyclic link is
  walked as the plain node it is. Returns `nullptr` when a segment is absent.
- `childThroughLinks` is the write view and creates what is missing, like `operator()`. A
  writable transparent link continues at its target (`read_only_error` when it can't be
  resolved, or when its chain passes a link that is not itself a writable transparent one, as
  `value(v)` refuses: `resolveWriteLink`). A read-only one continues at the link node's own
  children, so the write stays local, or throws `read_only_error` with `refuse_read_only`. The
  last hop is not followed: `value(v)` and `data(d)` decide for a link node themselves.

### Pinned Lookups

`findDescendant`, `operator()`, `findThroughLinks` and `childThroughLinks` return a bare `state*`
or `state&`, which does not keep the node alive: a `sweepExpired()` or a `removeChild()` on another
thread can free it under the caller. The owning lookups return the child map's `state_ptr`
(`boost::shared_ptr<state>`) instead, so while the caller holds it (or a `state::handle` wrapping
it) another thread can only unlink the node, never free it. Use them wherever a node is used on a
thread that a sweep or a delete could run against: a compute-pool worker resolving `state://`, a
state_exec program on a pool worker (`docs/STATE_EXEC_THREADED.md` 4.8).

```cpp
// The node `path` names, or null when a segment is absent; and create-or-get, like operator().
state_ptr findDescendantShared(const std::string &path, std::vector<state_ptr> *pins = nullptr);
state_ptr sharedChild(const std::string &childname = std::string(),
                      std::vector<state_ptr> *pins = nullptr);

// The same for a caller that already holds this node as `self` (start-pinned).
state_ptr findDescendantShared(const state_ptr &self, const std::string &path,
                               std::vector<state_ptr> *pins = nullptr);
state_ptr sharedChild(const state_ptr &self, const std::string &childname,
                      std::vector<state_ptr> *pins = nullptr);

// The pinned forms of the walks through transparent links (Tree Navigation).
state_ptr findThroughLinksShared(const std::string &path, std::vector<state_ptr> *pins = nullptr,
                                 std::size_t hop_budget = 64);
state_ptr childThroughLinksShared(const std::string &path, bool refuse_read_only = false,
                                  std::vector<state_ptr> *pins = nullptr,
                                  std::size_t hop_budget = 64);

// Unlink the direct child `name` now.
bool removeChild(const std::string &name);

// A movable handle that reads like a node while it pins it.
state::handle h(node.sharedChild("a.b"));
h->value("x");                            // a.b stays alive for h's lifetime
```

- **What a pin covers.** The returned pointer pins the node's own storage (value, data, children,
  mutex), not its ancestors. `value(v)` and `data(d)` walk the node's parent chain (`fullName()`,
  the parent's `childChanged`), so a caller that will write the node passes `pins`, which collects
  an owning pointer for every node on the path: for `findDescendantShared(path)` and
  `sharedChild(name)`, from the root's child down to the node; for the start-pinned and
  through-links forms, from this node's child down to the result, plus, on a hop through a link,
  that link's own `target_pins`. A read through the getters that walk no parent needs no `pins`.
  `fullName()` and `parentName()` on a node pinned alone, whose ancestor was swept meanwhile, are
  unsafe; `state::normalize_path` gives a canonical path without walking.
- **Start-pinned forms** (state_exec Stage 0). `self` is the caller's own hold on this node (an
  intrinsics context's chroot pins, a watch's root), and what an empty path returns. The walk
  takes no reference on this node, so a lookup leaves its use count alone, and it does not pin it
  in `pins` either: the caller holds the start.
- **`findThroughLinksShared` and `childThroughLinksShared`** (state_exec Stage 0) walk exactly as
  `findThroughLinks` and `childThroughLinks` do, holding every hop as they go, and return the node a
  read (or a write) lands on. The start node is not pinned, except for an empty path, which returns
  it.
- **`removeChild(name)`** (state_exec Stage 0) erases the direct child `name` from this node's
  children and emits `childChanged(name)` once, never `expiring`; it returns false when there is no
  such child. The subtree is freed when the last pin on it goes, on that thread. The caller keeps
  this node's ancestor chain pinned. state_exec's `state-delete` and pycvc's `state_remove` use it,
  so they unlink one node and sweep nothing else.
- **`cvc::pin_vector`** (`state.h`; C++ only) is a `std::vector<boost::shared_ptr<state>>` that
  drops its pins from the back, leaf first, when it goes, is cleared, or is assigned over (the old
  pins first). A chain of pins is kept top first, so each node then dies with its ancestors alive,
  which a `destroyed()` slot that walks the parent needs. It derives from the vector, so a caller
  can pass one as `pins`; `link_resolution::target_pins` and `intrinsics_context::root_pins` are
  `pin_vector`s, and the structs holding them stay aggregates.

### Paths Kept Resolved

Every lookup by path walks from the app's root: the root through the app's data map under a named
mutex, then a lock and a map search per segment. A reader or writer of the same keys every frame
(a world's telemetry, a scene's bound values) keeps them resolved instead.

```cpp
// The shape of this node's tree: a count shared by all of its nodes. It moves when a node is made
// in the tree or taken out of it (removeChild, sweepExpired, reset(false)), or a link in it is
// set, cleared, or changes its mode or writability. Value and data writes never move it.
std::uint64_t structureEpoch() const;

// <cvc/state/state_key.h>: a path resolved once and walked again only after the epoch moved.
// physical (the default): find() as findDescendant, get() as operator().
cvc::state_key k(ctx, "physics.stats.tick");
// through_links: find() as findThroughLinks, get() as childThroughLinks.
cvc::state_key b(ctx, "ui.show", cvc::state_key::view::through_links);
k.get().value(std::to_string(tick)); // made when absent, like operator()
if (cvc::state *s = b.find())        // nullptr while the path has no node
  show = s->value() == "1";
```

- **What the epoch promises.** While it holds still, every path resolves to the node it resolved
  to before, through links or not: a path gets a node, loses one or resolves elsewhere only by a
  node being made or taken out, or a link changing. A cached miss is therefore as good as a cached
  hit. A subtree taken out keeps counting with the tree it left.
- **A key pins what it resolved**: the node and every hop to it, in `pin_vector`s, as the pinned
  walks do, and it lets the node go before its ancestors. A node taken out of the tree is let go at
  the key's next look, which walks the path again; a write after that lands where a reader looks.
- **One owner's.** A key is not for use from two threads at once; the nodes it hands out are as
  thread-safe as any. A tree whose shape changes every frame (a node made each frame) makes every
  key walk again each frame: no slower than a lookup by path.
- cvc::ariadne's `bind_key(ctx, path)` makes a through-links key for a bind path, and `read_or`,
  `read_bool_or` and `write` take one. Scene `visible:`, `opacity:`, clip `offset:`, `repeat:`
  counts, ribbons' and links' sources and bound numbers, the scene clock's keys, a SceneWorld's
  `physics.stats.*` and its vehicles' `entities.*` and pose keys are all kept this way.

### Futures Methods

The futures API provides async/await-style functionality:

- `wait_for_value<T>(timeout)` - Block until value is set (with optional timeout)
- `wait_for_data<T>(timeout)` - Block until data is set (with optional timeout)
- `value_future<T>()` - Get future object for advanced control with `is_ready()`, `wait_for()`, `get()`, `get_for()`
- `value<T>(callback)` - Get value and register callback for changes
- `data<T>(callback)` - Get data and register callback for changes

See the [Futures API](#futures-api) section above for detailed examples and patterns.

### Serialization Methods

```cpp
// Export to JSON string
std::string dump() const;

// Import from JSON string
void read(const std::string& json);
```

## Usage Examples

### Configuration Management

```cpp
void loadConfig() {
    // Set default configuration
    state::instance(app)("app.window.width").value(1920);
    state::instance(app)("app.window.height").value(1080);
    state::instance(app)("app.theme").value("dark");
    
    // Add metadata
    state::instance(app)("app.window.width").property("min", "640");
    state::instance(app)("app.window.width").property("max", "3840");
    
    // Monitor changes
    state::instance(app)("app.theme").valueChanged.connect([](std::string theme) {
        applyTheme(theme);
    });
}

void saveConfig() {
    std::string json = state::instance(app)("app").dump();
    writeFile("config.json", json);
}

void restoreConfig() {
    std::string json = readFile("config.json");
    state::instance(app)("app").read(json);
}
```

### Data Pipeline

```cpp
// Stage 1: Load data
void loadStage() {
    cvc::volume vol("input.rawiv");
    state::instance(app)("pipeline.input").data(vol);
}

// Stage 2: Process (waits for stage 1)
void processStage() {
    cvc::volume input = state::instance(app)("pipeline.input")
        .wait_for_data<cvc::volume>(boost::chrono::seconds(30));
    
    input.bilateral_filter(5.0, 0.1);
    state::instance(app)("pipeline.filtered").data(input);
}

// Stage 3: Output (waits for stage 2)
void outputStage() {
    cvc::volume result = state::instance(app)("pipeline.filtered")
        .wait_for_data<cvc::volume>(boost::chrono::seconds(30));
    
    result.write("output.rawiv");
    state::instance(app)("pipeline.complete").value(true);
}
```

### Real-time Monitoring

```cpp
class TemperatureMonitor {
    std::atomic<bool> running_{true};
    boost::thread monitor_thread_;
    
public:
    TemperatureMonitor() {
        // Set up monitoring with callback
        state::instance(app)("sensor.temperature").value<double>([this](double temp) {
            if (temp > 100.0) {
                std::cerr << "ALERT: High temperature: " << temp << std::endl;
                state::instance(app)("alarm.triggered").value(true);
            }
        });
        
        // Monitoring thread
        monitor_thread_ = boost::thread([this]() {
            while (running_) {
                try {
                    // Wait for temperature reading
                    double temp = state::instance(app)("sensor.reading")
                        .wait_for_value<double>(boost::chrono::seconds(1));
                    
                    // Update display
                    state::instance(app)("sensor.temperature").value(temp);
                    
                } catch (const cvc::timeout_error&) {
                    // No reading yet, keep waiting
                }
            }
        });
    }
    
    ~TemperatureMonitor() {
        running_ = false;
        monitor_thread_.join();
    }
};
```

### Request-Response Pattern

```cpp
class AsyncServer {
    std::atomic<bool> running_{true};
    boost::thread server_thread_;
    
public:
    AsyncServer() {
        server_thread_ = boost::thread([this]() {
            while (running_) {
                try {
                    // Wait for request
                    std::string request = state::instance(app)("server.request")
                        .wait_for_value<std::string>(boost::chrono::seconds(1));
                    
                    // Process and respond
                    std::string response = processRequest(request);
                    state::instance(app)("server.response").value(response);
                    
                } catch (const cvc::timeout_error&) {
                    // No request, keep waiting
                }
            }
        });
    }
    
    std::string makeRequest(const std::string& req) {
        state::instance(app)("server.request").value(req);
        return state::instance(app)("server.response")
            .wait_for_value<std::string>(boost::chrono::seconds(10));
    }
};
```

## Exception Handling

### Type Conversion Errors

```cpp
// Setting an int value
state::instance(app)("number").value(42);

// Attempting wrong type conversion throws type_conversion_error
try {
    // This will throw because "42" cannot be cast to Config
    Config cfg = state::instance(app)("number").data<Config>();
} catch (const cvc::type_conversion_error& e) {
    std::cerr << "Conversion failed: " << e.what() << std::endl;
    // Output: "Conversion failed: cvc::type_conversion_error exception: 
    //          Failed to cast data to requested type: ..."
}
```

### Timeout Errors

```cpp
// Wait with timeout
try {
    int value = state::instance(app)("slow.computation")
        .wait_for_value<int>(boost::chrono::milliseconds(100));
} catch (const cvc::timeout_error& e) {
    std::cerr << "Timeout: " << e.what() << std::endl;
    // Output: "Timeout: cvc::timeout_error exception: 
    //          Timeout waiting for value at path 'slow.computation'"
}
```

### Exception Hierarchy

```cpp
cvc::exception (inherits from boost::exception)
├── cvc::type_conversion_error   // Data/value type mismatches
├── cvc::timeout_error           // Futures timeout exceeded
├── cvc::read_error              // File I/O errors
└── ... (other CVC exceptions)
```

## Performance Considerations

### Value vs Data

- **Values**: Stored as strings, involve conversion overhead
- **Data**: Stored as `boost::any`, zero conversion for exact type matches
- Use **values** for simple types (int, double, string)
- Use **data** for complex objects (geometry, volumes, custom structs)

### Callback Performance

- Callbacks execute in the thread that modifies the state
- Keep callbacks short and non-blocking
- For expensive operations, trigger async work instead:

```cpp
state::instance(app)("trigger").valueChanged.connect([](std::string val) {
    // Launch async processing instead of blocking
    boost::thread([val]() {
        expensiveOperation(val);
    }).detach();
});
```

### Locking Strategy

- All operations use mutex locks (no lock-free operations)
- Futures use condition variables for efficient blocking
- Avoid holding state references across long operations

### Memory Considerations

- State nodes use `boost::shared_ptr` - automatic cleanup
- Data objects stored in `boost::any` - copy semantics
- Large objects should use shared_ptr internally:

```cpp
// Efficient: Shares data via shared_ptr
struct VolumeRef {
    boost::shared_ptr<cvc::volume> vol;
};
state::instance(app)("volume").data(VolumeRef{vol_ptr});
```

## Testing

The state API includes comprehensive test coverage:

### Test Suites

- **128 State Tests** (100% passing)
  - Basic value get/set operations
  - Data get/set with type conversion
  - Property management
  - Tree navigation and hierarchy
  - Signals and callbacks
  - Futures API (11 dedicated tests)
  - Thread safety and concurrent access
  - Serialization (JSON dump/read)

### Coverage Metrics

From `TESTING_COVERAGE.md`:
- **state.cpp**: 92.75% line coverage (243/262 lines)
- **state.h**: 94.7% function coverage (355/375 functions)

### Key Test Scenarios

```cpp
// Thread safety test
TEST(StateTest, ConcurrentAccess) {
    std::vector<boost::thread> threads;
    for (int i = 0; i < 10; i++) {
        threads.emplace_back([i]() {
            state::instance(app)("concurrent.value").value(i);
            int val = state::instance(app)("concurrent.value").value<int>();
        });
    }
    for (auto& t : threads) t.join();
}

// Futures test
TEST(StateTest, FuturesBlocking) {
    boost::thread producer([]() {
        boost::this_thread::sleep_for(boost::chrono::milliseconds(100));
        state::instance(app)("future.value").value(42);
    });
    
    int result = state::instance(app)("future.value").wait_for_value<int>();
    EXPECT_EQ(42, result);
    producer.join();
}

// Type conversion error test
TEST(StateTest, TypeConversionError) {
    state::instance(app)("test").value(42);
    EXPECT_THROW(
        state::instance(app)("test").data<std::vector<int>>(),
        cvc::type_conversion_error
    );
}
```

### Running Tests

```bash
# Run all state tests
./build/bin/state_test

# Run specific test
./build/bin/state_test --gtest_filter=StateTest.TypeConversionError

# Run futures tests
./build/bin/state_test --gtest_filter=*Futures*
```

## See Also

- **[../README.md](../README.md)** - Project overview and quick start
- **[TESTING_COVERAGE.md](TESTING_COVERAGE.md)** - Test coverage metrics
