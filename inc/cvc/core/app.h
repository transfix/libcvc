/*
  Copyright 2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

/* $Id: App.h 5626 2012-05-23 22:07:11Z arand $ */

#ifndef __CVC_APP_H__
#define __CVC_APP_H__

#include <cvc/core/config.h>
#include <cvc/core/namespace.h>
#include <cvc/core/types.h>

#ifdef WIN32
// #include <pthread.h> // arand, fix mingw problem
#endif

#include <algorithm>
#include <atomic>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/any.hpp>
#include <boost/current_function.hpp>
#include <boost/foreach.hpp>
#include <boost/format.hpp>
#include <boost/function.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/shared_ptr.hpp>
#include <boost/signals2.hpp>
#include <boost/thread.hpp>
#include <boost/tuple/tuple.hpp>
#include <boost/utility.hpp>
#include <condition_variable>
#include <cstdint>
#include <functional> // compute_async: the fan-out kernel + completion callback
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <thread>
#include <typeinfo>
#include <utility>
#include <vector>

namespace cvc {

class thread_pool; // persistent-worker fork-join pool owned below (thread_pool.h)
class world_clock; // per-app simulation clock owned below (world_clock.h)
class world_units; // per-app unit base + display regime owned below (world_units.h)

class exec_pool;     // the app's pool of execution groups owned below (exec_pool.h)
struct pool_options; // its options (exec_pool.h)

// The app's file handlers (file_handler_registry.h), one table per kind of data.
template <class Handler> class file_handler_registry;
struct volume_file_io;   // volume_file_io.h
struct geometry_file_io; // geometry_file_io.h
struct model_file_io;    // model_file_io.h
class image_file_io;     // image.h

// --------
// cvc::app
// --------
// Purpose:
//   Main CVC Application class.  Used to keep track of all data objects
//   used by this application, as well as the properties of the applicaton.
//   The idea is that each CVC application with have their own application class
//   that inherits this class.  The creator of the App subclasses should provide
//   a static instance method to return a reference to the singleton object.
//   Another possible design choice would be for CVC applications to simply
//   use the existing App class and just use the data_map as a container for everything:
//   UI objects such as the application's main window as well as regular data objects
//   like Volumes and Geometry.
// ---- Change History ----
// 01/30/2011 -- Joe R. -- Creation.
// 02/06/2011 -- Joe R. -- Need to move the signal calls outside of the lock
//                         scopes because it would cause deadlocks if slots
//                         tried accessing the maps themselves.
// 02/10/2011 -- Joe R. -- Moved most inline code to App.cpp.
// 03/20/2011 -- Joe R. -- Added isData<> for convenience.
// 04/06/2011 -- Joe R. -- Added data<T>() and log()
// 04/18/2011 -- Joe R. -- Added propertyData<T>()
// 04/23/2011 -- Joe R. -- Added thread progress
// 04/29/2011 -- Joe R. -- Added listify and registerDataType
// 06/17/2011 -- Joe R. -- Copied Exceptions, Types, and a few other things from VolMagick
//                         Also added a new lookup table for mapping C++ types to DataType enums
// 07/15/2011 -- Joe R. -- Added mutex_map stuff.  Used to easily define mutexes on files.
// 07/29/2011 -- Joe R. -- Added another listProperty and added threadInfo stuff.
// 09/09/2011 -- Joe R. -- Removing _instanceMutex static member because we're now using a mutex
//                         wrapped in a helper class in app.cpp for the same usage.
// 10/07/2011 -- Joe R. -- Added dataType(std::string)
// 10/09/2011 -- Joe R. -- Added a new argument to startThread: 'wait'
// 12/16/2011 -- Joe R. -- Added save/load property map functions.
// 02/24/2012 -- Joe R. -- Moved wait_for_threads() to app.
// 03/31/3012 -- Joe R. -- Added boost::any dataTypeName().
// 01/12/2014 -- Joe R. -- Added sleep().

// Tag type for constructing an app without default type registration.
// Useful for test contexts or lightweight usage.
struct no_init_t {};

// Forward declaration so that app::root() can return a state reference
// without pulling in <cvc/state.h> (which itself includes <cvc/app.h>).
class state;

// Forward declaration so app::exec_scheduler() can return a reference without
// pulling the state_exec coroutine headers into everything that includes app.h.
namespace state_exec {
class async_scheduler;
class async_host;
class lock_manager;
class exec_group;
class exec_router;
} // namespace state_exec

class app;

// An exec_group registered as one of an app's frame groups (app::register_frame_group): every
// app::exec_pump_frame() pumps it until the handle is reset or destroyed. Movable, not copyable.
// Destroy it before the group, on the host thread, outside a pump.
class frame_group_handle {
public:
  frame_group_handle() = default;
  frame_group_handle(frame_group_handle &&other) noexcept;
  frame_group_handle &operator=(frame_group_handle &&other) noexcept;
  frame_group_handle(const frame_group_handle &) = delete;
  frame_group_handle &operator=(const frame_group_handle &) = delete;
  ~frame_group_handle();
  // Unregister the group now (nothing when empty).
  void reset() noexcept;
  explicit operator bool() const noexcept { return _app != nullptr; }

private:
  friend class app;
  frame_group_handle(app &a, cvc::state_exec::exec_group &group) noexcept
      : _app(&a), _group(&group) {}
  app *_app = nullptr;
  cvc::state_exec::exec_group *_group = nullptr;
};

class app {
  // ~app's hold on interruption (app.cpp), taken first thing in ~app. Declared before every other
  // member, so it is destroyed after all of them: an interrupt pending on the thread destroying
  // the app stays pending through the members' destructors too, and the caller has it.
  std::optional<boost::this_thread::disable_interruption> _teardownHold;

public:
  typedef boost::shared_ptr<app> app_ptr;

  // Construct an app with default type registration.
  app();

  // Construct an app without type registration (for tests/lightweight use).
  explicit app(no_init_t);

  // virtual ~app(); // arand: why virtual?
  ~app();

  // ***** Main API

  // Regular data access
  data_map data();
  boost::any data(const std::string &key);
  void data(const std::string &key, const boost::any &value);
  void data(const data_map &map);

  // Returns a nice name for the type of data referenced by the key
  // if it has been registered.
  std::string dataTypeName(const std::string &key);

  // Returns a nice name for the type of data if it has been registered
  template <class T> std::string dataTypeName() {
    boost::this_thread::interruption_point();
    boost::mutex::scoped_lock lock(_dataMutex);
    std::string rawname = typeid(T).name();
    if (_dataTypeNames.find(rawname) != _dataTypeNames.end())
      return _dataTypeNames[rawname];
    else
      return rawname;
  }

  // Returns a nice name for the type of boost::any data if it has been registered
  std::string dataTypeName(const boost::any &d);

  // Returns the enum of the type of data with key.  If not found or
  // type not registered with enum, it will return Undefined.
  data_type dataType(const std::string &key);

  // Returns a data_type for the C++ type if one is available
  template <class T> data_type dataType() {
    boost::this_thread::interruption_point();
    boost::mutex::scoped_lock lock(_dataMutex);
    std::string rawname = typeid(T).name();
    if (_dataTypeEnum.find(rawname) != _dataTypeEnum.end())
      return _dataTypeEnum[rawname];
    else
      return Undefined;
  }

  template <class T> T data(const std::string &key) { return boost::any_cast<T>(data(key)); }

  template <class T> bool isData(const std::string &key) {
    try {
      T val = data<T>(key);
    } catch (std::exception &e) {
      return false;
    }
    return true;
  }

  // Return a vector of keys containing each datum of type T
  template <class T> std::vector<std::string> data() {
    std::vector<std::string> keys;
    data_map map = data();
    BOOST_FOREACH (data_map::value_type val, map)
      if (isData<T>(val.first))
        keys.push_back(val.first);
    return keys;
  }

  // Return a vector of objects of type T given an input container of strings
  template <class T> std::vector<T> data(const std::vector<std::string> &keys) {
    std::vector<T> ret;
    data_map map = data();
    BOOST_FOREACH (std::string key, keys)
      if (isData<T>(key))
        ret.push_back(data<T>(key));
    return ret;
  }

  // For each key, copy a corresponding datum in the vector to the datamap
  template <class Object>
  void data(const std::vector<std::string> &keys, const std::vector<Object> &v) {
    if (keys.empty() || v.empty())
      return;
    for (size_t i = 0; i < keys.size() && i < v.size(); i++)
      data(keys[i], v[i]);
  }

  // Duplicate the value across all keys in the vector
  template <class T> void data(const std::vector<std::string> &keys, const T &value) {
    BOOST_FOREACH (std::string key, keys)
      data(key, value);
  }

  // Given a list of data keys as a comma separated list contained in a string,
  // returns a vector of objects of type T, each corresponding to a key in the list
  template <class T> std::vector<T> listData(const std::string &keylist) {
    using namespace std;
    using namespace boost;
    using namespace boost::algorithm;
    string separators = properties("system.list_separators");
    if (separators.empty())
      separators = ",";
    vector<string> keys;
    split(keys, keylist, is_any_of(separators));
    BOOST_FOREACH (string &key, keys)
      trim(key);
    return data<T>(keys);
  }

  std::vector<std::string> listify(const std::string &keylist);
  std::string listify(const std::vector<std::string> &keys);

  data_reader_collection dataReaders();
  void dataReaders(const data_reader_collection &dlc);
  data_reader dataReader(data_reader_collection::size_type idx);
  void dataReader(const data_reader &dl);

  bool readData(const std::string &path);

  property_map properties();
  std::string properties(const std::string &key);
  void properties(const std::string &key, const std::string &val);
  void properties(const property_map &map);
  void addProperties(const property_map &map);
  bool hasProperty(const std::string &key);

  // Given an input property key, output's the value for that key as
  // a vector of strings.  This is useful if the value of your property is a comma separated list
  std::vector<std::string> listProperty(const std::string &key, bool uniqueElements = false);

  // Returns a collection of properties of type T.  Convenience function for above.
  //  07/29/2011 - Joe. R. -- Creation.
  template <class T>
  std::vector<T> listProperty(const std::string &key, bool uniqueElements = false) {
    using namespace std;
    using namespace boost;
    vector<string> vals = listProperty(key, uniqueElements);
    vector<T> ret_data;
    BOOST_FOREACH (string dkey, vals) {
      trim(dkey);
      ret_data.push_back(lexical_cast<T>(dkey));
    }
    return ret_data;
  }

  void listPropertyAppend(const std::string &key, const std::string &val);
  void listPropertyRemove(const std::string &key, const std::string &val);

  // shortcut for adding any type data to properties via
  // boost lexical_cast
  template <class T> void properties(const std::string &key, const T &val) {
    properties(key, boost::lexical_cast<std::string>(val));
  }

  // shortcut for retrieving any type via lexical_cast
  //  12/02/2011 -- transfix -- checking for property existence before attempting lexical_cast
  template <class T> T properties(const std::string &key) {
    if (hasProperty(key))
      return boost::lexical_cast<T>(properties(key));
    else
      return T();
  }

  // Shortcut for getting a vector of objects of type T from
  // the datamap using data keys stored in a property map value as a list.
  // Lists are just strings separated by any character in the value of the
  // system.list_separators property.
  template <class T>
  std::vector<T> propertyData(const std::string &propKey, bool uniqueElements = false) {
    using namespace std;
    using namespace boost;
    using namespace boost::algorithm;
    vector<string> vals = listProperty(propKey, uniqueElements);
    vector<T> ret_data;
    BOOST_FOREACH (string dkey, vals) {
      trim(dkey);
      if (isData<T>(dkey))
        ret_data.push_back(data<T>(dkey));
    }
    return ret_data;
  }

  void readPropertyMap(const std::string &path);
  void writePropertyMap(const std::string &path);

  // ***** Thread API
  thread_map threads();
  thread_ptr threads(const std::string &key);
  void threads(const std::string &key, const thread_ptr &val);
  void threads(const thread_map &map);
  bool hasThread(const std::string &key);
  double threadProgress(const std::string &key = std::string());
  void threadProgress(double progress); // 0.0 - 1.0
  void threadProgress(const std::string &key, double progress);
  void finishThreadProgress(const std::string &key = std::string());
  std::string threadKey(); // returns the thread key for this thread
  void removeThread(const std::string &key);
  std::string uniqueThreadKey(const std::string &hint = std::string());

  // set a string to associate with the thread to state it's current activity
  void threadInfo(const std::string &key, const std::string &infostr);
  std::string threadInfo(const std::string &key = std::string());
  void thisThreadInfo(const std::string &infostr) { threadInfo(std::string(), infostr); }
  std::string thisThreadInfo() { return threadInfo(); }

  // T is a class with operator()
  //  10/09/2011 -- transfix -- added new argument 'wait'
  //  12/25/2025 -- transfix -- added thread pool support with priority
  template <class T> void startThread(const std::string &key, const T &t, bool wait = true) {
    // If waiting and an existing thread with this key is running,
    // stop the existing running thread with this key and wait for
    // it to actually stop before starting a new one.  Else just use
    // a unique key.
    if (wait && hasThread(key)) {
      thread_ptr tptr = threads(key);
      // Check if tptr is valid - it may have been removed by another thread
      // between hasThread() and threads() calls (race condition)
      if (tptr) {
        tptr->interrupt(); // initiate thread quit
        tptr->join();      // wait for it to quit
      }
    }

    // Gate ensures the thread callable doesn't execute until the handle
    // is stored in _threads, which is required for keyed progress/info
    // APIs to locate the thread.  Without this a fast-starting thread
    // could call threadProgress(key, ...) before _threads[key] exists,
    // causing the update to be silently dropped.
    std::string actual_key = wait ? key : this->uniqueThreadKey(key);
    auto ready = std::make_shared<std::atomic<bool>>(false);
    T callable(t); // non-const copy of the callable
    threads(actual_key, cvc::thread_ptr(new boost::thread([ready, callable]() mutable {
              while (!ready->load(std::memory_order_acquire))
                boost::this_thread::yield();
              callable();
            })));
    ready->store(true, std::memory_order_release);
  }

  // Run `t` on the app's background task pool. At most getThreadPoolSize() tasks run at once;
  // queued ones start in priority order, and in submission order within a priority. Once ~app has
  // begun stopping the pool, no queued task starts (see submitPooled for what happens to it).
  //
  // wait=false: fire-and-forget, an anonymous task, the same as submitPooled(t, priority). It runs
  // on one of the pool's persistent worker threads, has no thread key and no entry in threads()
  // (so hasThread/threadInfo/threadProgress by key, threadKey() and threadsChanged don't see it),
  // and `key` is not used. So these never pile up in threads(), however many are submitted, and
  // two of them never share a key, or cancel each other through one, queued or running. The pool
  // destroys it, and with it everything it captured, on the worker as soon as it returns.
  // wait_for_threads() and ~app interrupt it if it is running.
  //
  // wait=true: a keyed task. A running thread already under `key` is interrupted and joined
  // first; the task then gets a thread of its own, registered under `key` in threads() before
  // it runs (so threads(key) joins or interrupts it, and keyed threadInfo/threadProgress work),
  // and that entry stays after it ends, until replaced, removed or ~app, as with startThread.
  // When the pool has room for it and for every task already queued, it starts on the calling
  // thread and is in threads() when this returns. Otherwise (the pool is full) it waits in the
  // queue and is registered when it starts. If its thread can't be created (thread resources
  // exhausted) as it starts here, this throws boost::thread_resource_error: the task hasn't run,
  // what it captured is released, and nothing new is registered under `key` (a thread there from
  // before stays, interrupted and joined). One that waited in the queue and whose thread can't be
  // created when it starts is dropped unrun, and the drop logged.
  template <class T>
  void startThreadPooled(const std::string &key, const T &t,
                         thread_priority priority = PRIORITY_NORMAL, bool wait = true) {
    boost::this_thread::interruption_point();

    if (!wait) {
      submitPooled(std::function<void()>(t), priority);
      return;
    }

    // Cancel a running thread with this key. (It may have gone between hasThread() and
    // threads(), removed or replaced by another thread.)
    if (hasThread(key)) {
      thread_ptr tptr = threads(key);
      if (tptr) {
        tptr->interrupt();
        tptr->join();
      }
    }

    submitToThreadPool(key, t, priority);
  }

  // Queue an anonymous task on the background pool (startThreadPooled with wait=false): it runs
  // on a persistent worker, in priority order and FIFO within a priority, and is destroyed on
  // that worker once it returns. Thread-safe; returns at once. A task that throws is logged; an
  // empty one is ignored. Once ~app has stopped the pool, a task is dropped: destroyed without
  // running, here when it is submitted (this then returns false) or in ~app when it was still
  // queued. A task whose submitter must hear of that (a call to settle, a waiter to post to) does
  // it from its destructor, as async_host, launch_pool_task and compute_async's on_error form do:
  // their callables hold their state by value, so a task stays one heap block. (A shared_ptr
  // capture would add a block under libstdc++, which keeps only a trivially copyable callable in
  // std::function's buffer.) Returns false only for such a drop. A drop destroys the task with
  // interruption held off, so an interrupt pending on the thread doing it stays pending. If not
  // even the pool's first worker can be started (thread resources exhausted), the task waits in
  // the queue until a later submission or setThreadPoolSize() starts one (trySubmitPooled hands
  // it back instead).
  bool submitPooled(std::function<void()> task, thread_priority priority = PRIORITY_NORMAL);

  // What became of a task given to the background pool (trySubmitPooled).
  enum class PoolSubmit {
    queued,   // the pool has it: queued, or started
    stopped,  // nothing taken: the pool has stopped (~app); the task is destroyed unrun
    no_worker // handed back unrun: no worker could be started for it, and the pool has none
  };
  // submitPooled for a submitter that must hear of a task no worker will run: when no worker can
  // be started for `task` and the pool has none, running or being created (thread resources
  // exhausted before the pool's first worker), the task is handed back in `task`, unrun, and this
  // returns PoolSubmit::no_worker, rather than leave it queued until a later submission starts a
  // worker. A drop (the pool has stopped) destroys it here, as submitPooled does, and returns
  // PoolSubmit::stopped; otherwise it returns PoolSubmit::queued (an empty task too). `task` is
  // empty on return but for no_worker. compute_async, the exec async host and launch_pool_task
  // submit through it, and fail their call at once on no_worker.
  //
  // To know that, it may wait. While the pool has no worker running yet, only worker creations
  // under way (the one it asks for itself, or one another caller asked for that its task now
  // relies on), it waits until they have succeeded or failed, up to 5 s, before it returns:
  // normally about as long as creating a thread takes, longer if another caller's creation is slow
  // (a loaded machine). So do compute_async, an async call on the exec scheduler's thread and
  // launch_pool_task, which submit through it, in that case. Once the pool has a worker, it
  // returns at once, as submitPooled does. It also hands the task back when it starts a keyed
  // task queued ahead of it (on the calling thread: the slot is free), and neither that task's
  // thread nor the worker asked for as it frees its slot can be created.
  //
  // A task it queues can still be left with no worker: keyed tasks, on threads of their own, held
  // every slot of a pool that has no worker, and when one of them ends, the worker it asks for
  // can't be created either. Once a worker creation fails and leaves the pool with no worker
  // running or being created (also while other keyed threads still hold their slots), the pool
  // drops the task unrun, with poolDropReason() kPoolNoWorker while it is destroyed (so it reports
  // the drop as it does when the pool has stopped), rather than leave it queued until a later
  // submission starts a worker. The drop runs on the thread whose worker creation failed or, if a
  // trySubmitPooled call was then still deciding about its own task (waiting on that creation, or
  // starting a keyed task as above), on that call's thread once it has, before it returns: a
  // drop's report (an async call ending, launch_pool_task's post, compute_async's on_error) can
  // so run inside another submitter's compute_async, async call or launch_pool_task. A
  // submitPooled task left so stays queued.
  PoolSubmit trySubmitPooled(std::function<void()> &task,
                             thread_priority priority = PRIORITY_NORMAL);

  // Why the pool destroys a task unrun, for a task that reports its drop from its destructor (the
  // exec async host's, launch_pool_task's and compute_async's do): kPoolStopped once ~app has
  // stopped the pool, kPoolNoWorker for a trySubmitPooled task left with no worker (above).
  static constexpr const char *kPoolStopped = "not run: the app's background pool has stopped";
  static constexpr const char *kPoolNoWorker = "not run: no background worker could be started";
  // The reason for this app's drop under way on the calling thread: the pool sets it on the thread
  // that destroys the tasks, for as long as it does, and it is kPoolStopped on a thread where no
  // drop of this app's is under way. A task reads it in its destructor, before calling out (a
  // callback it then runs may drop other tasks, for reasons of their own). The app keeps it, by
  // thread, so another app's drop on the same thread (a task of one app dropped inside another's
  // drop) is not this one's.
  const char *poolDropReason() const noexcept;

  // Set the maximum number of concurrent threads in the pool
  // Default is hardware_concurrency() or 4 if unknown
  // Once this app's exec pool has workers and the kernel pools have split (trySubmitKernel), it
  // sizes the background pool, background_io, only: background_cpu, which runs the async kernels
  // other than io calls', keeps max(1, cores - exec workers) (backgroundCpuPoolSize()).
  void setThreadPoolSize(unsigned int size);
  unsigned int getThreadPoolSize() const;

  // Get thread pool statistics (the background pool's: background_io's once the kernel pools have
  // split, so background_cpu's tasks are not counted)
  unsigned int getActiveThreadCount() const;
  unsigned int getPendingThreadCount() const;

  // The application's shared fork-join compute pool (persistent workers). This is
  // distinct from the key-based background-task pool above (startThreadPooled):
  // it is for tight data-parallel fan-out — split [0,n), run, join — such as the
  // cvc::nav sim tick. Subsystems that want to parallelize borrow this by
  // reference (e.g. sim_world::set_thread_pool); parallel_for is safe to call
  // from several borrowers' threads at once (concurrent fan-outs share the
  // workers and run side by side — see thread_pool.h). Lazily constructed on first
  // use, sized to hardware_concurrency() - 1 background workers.
  cvc::thread_pool &computePool();

  // Run fn(i) for i in [0,n) as a data-parallel fan-out on computePool(), OFF the calling thread,
  // then call on_done() once the fan-out joins — WITHOUT the caller waiting for the fan-out. A
  // background pool worker (startThreadPooled, wait=false) owns the *blocking* parallel_for and
  // runs on_done right after it completes. This is the async-schedule-safe way to drive a
  // parallel_for from the scheduler / host thread: an Ariadne program `on:` / host intrinsic runs
  // INLINE inside Runtime::drain() and must not block, so it calls compute_async, which returns
  // once the job is queued; on_done hands the result back on the worker thread — typically through
  // a scheduler's thread-safe post_message(channel, value), to the scheduler the waiting program
  // parks on: ictx.host->parking_scheduler(), read in the intrinsic (an isolated document's group),
  // or exec_scheduler() when that is null. A post to exec_scheduler() on a channel of a program in
  // another group (an isolated document's, under its prefix) is passed on to that group, the
  // channel's home, by the app's router (S2b), one hop more than a post to the parking scheduler;
  // a '#' key is never passed on, so such a post on one stays in group 0's queue and never wakes
  // the program. An async function on *ictx.host
  // (register_async_fn), which its host tracks, is the simpler route for an Ariadne verb
  // (STATE_EXEC_DEVELOPER_GUIDE.md, "Posting to the caller's group"). Queuing the job does
  // not wait for the pool, with one exception: while the pool has no worker running yet, only
  // worker creations under way, it waits until they have succeeded or failed, up to 5 s (normally
  // the time a thread takes to be created), to know whether to throw (below; trySubmitPooled).
  // Capture your own result accumulator in fn/on_done (e.g. a shared_ptr<std::atomic<int>>).
  // parallel_for stays a plain blocking barrier — this only moves the wait off the caller's
  // thread; it does not make the fan-out itself non-blocking. A throw from fn propagates on the
  // worker and skips on_done; each call gets its own background job (an anonymous submitPooled
  // task, with no thread key), so concurrent calls do not cancel each other, and calling this a
  // few times a second does not grow threads(): the job is never in it, and its worker destroys
  // it, with fn and on_done, as soon as it ends. A job the app drops unrun (submitted or still
  // queued once ~app has stopped the pool) calls neither callback and releases both. Throws
  // boost::thread_resource_error, having called neither and released both, when no worker can be
  // started for the job and the pool has none (thread resources exhausted before its first
  // worker), so the caller can do the work itself; with a worker running, the job waits for it
  // instead. A job queued and then left with no worker (trySubmitPooled) is not dropped, since
  // nothing would tell its caller: it waits in the queue, as a submitPooled task does, until a
  // later submission or setThreadPoolSize() starts a worker. The on_error form hears of that
  // instead (a threaded tf overlay task uses it, and carries on cooperatively either way).
  void compute_async(int n, std::function<void(int)> fn, std::function<void()> on_done,
                     thread_priority priority = PRIORITY_NORMAL);
  // The same, calling exactly one of on_done and on_error: on_error(message) instead of on_done
  // when fn throws (with what(); "interrupted" when wait()/~app interrupts the job) and when the
  // app drops the job unrun: with kPoolStopped ("not run: the app's background pool has stopped")
  // once ~app has stopped the pool, kPoolNoWorker ("not run: no background worker could be
  // started") when the job was queued and then left with no worker (trySubmitPooled). A dropped
  // job's on_error runs on the thread that submits it, the one destroying the app, the one whose
  // worker creation failed or a trySubmitPooled caller that was deciding about its own task then
  // (another compute_async call, say), with interruption held off (an interrupt pending there
  // stays pending). It throws as the form above does, calling neither.
  void compute_async(int n, std::function<void(int)> fn, std::function<void()> on_done,
                     std::function<void(const std::string &)> on_error,
                     thread_priority priority = PRIORITY_NORMAL);

  // The kernel pools (docs/STATE_EXEC_THREADED.md 4.9, S2-Q11): where the exec async host runs a
  // threaded call's kernel (executor_kind::background). Until this app's exec pool is built with
  // workers (exec_pool_probe()->threads() > 0), every kernel goes to the background pool above,
  // as trySubmitPooled sends it: one pool, as before. Once it has workers the pools are split, for
  // the app's life: a kernel of an io call (async_options::io) stays on the background pool, which
  // is then background_io (its size and its other tasks unchanged; compute_async's blocking jobs
  // stay there too), and any other kernel runs on background_cpu, max(1, cores - exec workers)
  // persistent workers of its own, started together when the first such kernel comes, in the
  // order of its priorities and FIFO within one, so CPU-bound kernels and the exec workers fill
  // the cores without oversubscribing them. What the caller hears is trySubmitPooled's: queued;
  // stopped (~app has stopped the pools: the task is destroyed unrun, here, with kPoolStopped as
  // poolDropReason()); or no_worker (handed back unrun: no worker could be started for it and the
  // pool has none). If no background_cpu worker can be started, the kernel goes to the background
  // pool, as before the split. wait_for_threads() and ~app interrupt and wait for background_cpu's
  // tasks as they do the background pool's.
  PoolSubmit trySubmitKernel(std::function<void()> &task, thread_priority priority, bool io);
  // A kernel pool (kernelPoolHere).
  enum class kernel_pool {
    none,          // not a kernel pool's worker
    background,    // the background pool's persistent workers (background_io once split)
    background_cpu // background_cpu's workers
  };
  // Which of this app's kernel pools the calling thread is a worker of (a keyed task's own thread
  // is none).
  kernel_pool kernelPoolHere() const;
  // background_cpu's size, max(1, cores - exec workers): 0 until the pools are split and its
  // workers started.
  unsigned int backgroundCpuPoolSize() const;

  // This application's simulation clock and world-unit base. Both are owned by
  // the app and lazily constructed on first access — the per-app-instance model
  // (like root()/computePool()), NOT a process-global singleton: "application-
  // wide" means "scoped to this cvc::app". world_clock() is the authoritative
  // simulation time (fixed_dt / tick / t()); world_units() is the length-unit
  // base and display regime (SI/imperial, metres_per_world_unit). Together they
  // dimension the world: length from world_units, time from world_clock, so a
  // velocity is provably metres/second. The classes themselves stay app-
  // independent (usable from a bare loop/test); this is just the app-scoped
  // handle to them. Defaults: 120 Hz clock, SI at 1 metre per world unit.
  cvc::world_clock &world_clock();
  cvc::world_units &world_units();

  // This application's file handlers: which object reads and writes each volume, geometry,
  // model and image format (file_handler_registry.h). The constructor registers the built-in
  // handlers (registerDefaultHandlers); app(no_init) starts with none. They are this app's own,
  // so two apps never see each other's handlers, and making an app changes no other app's
  // tables (VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3). readVolumeFile, read_geometry, read_model,
  // read_image and their writers look the format up here.
  file_handler_registry<volume_file_io> &volume_handlers();
  file_handler_registry<geometry_file_io> &geometry_handlers();
  file_handler_registry<model_file_io> &model_handlers();
  file_handler_registry<image_file_io> &image_handlers();

  // This application's object of type T, for a subsystem above core that keeps per-app state
  // (Ariadne's registries, cvcGL's node types): made on first use, one per app, destroyed with
  // the app. Two apps never share one (VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3). T names its slot
  // with `static constexpr const char *app_slot`, a string unique to it: a string, not a
  // type_info, so it matches across shared libraries. T is default-constructible and does its own
  // locking. Safe to call from any thread. A T whose threads use the app (a data store's loads)
  // gives itself `void app_stop()`: ~app calls it first, while all of the app is whole, and it ends
  // that work or has it let go of the app, since the slots are destroyed one by one.
  template <class T> T &slot() {
    return *static_cast<T *>(slot_or_make(T::app_slot, &make_slot<T>, slot_stop<T>()).get());
  }

  // This application's single, app-wide state_exec scheduler — the one long-lived
  // async_stackless-backed scheduler on which Ariadne's action lanes (action on:, on:tick·on:key
  // residents, their spawned children), AppRuntime's verbs and the app's posting hosts (sliced
  // tasks, net and stream intrinsics) schedule. Ariadne's init: runs on a private sync scheduler
  // of its own, and each pycvc Exec owns a private async_scheduler; both share this app's
  // lock_manager(). Per-app-instance and lazily constructed (like computePool()/world_clock()),
  // wired to this app's state root for state-watches; state_exec.policy and
  // state_exec.process_class are read once, when it is built. "App-wide" = scoped to this
  // cvc::app: one cooperative timeline shared by every .ari document the app hosts, with
  // per-document isolation layered on top by the Ariadne runtime (owner scope + per-process
  // chroot + per-document child env). See docs/STATE_EXEC_DEVELOPER_GUIDE.md, "Which Scheduler
  // Runs a Program".
  cvc::state_exec::async_scheduler &exec_scheduler();
  // exec_scheduler() if it has been built, else null; never builds it (S2b: a host that drains
  // group 0 for router entries homed there only while it exists, as pycvc's ExecPool does).
  cvc::state_exec::async_scheduler *exec_scheduler_probe();

  // The async host for exec_scheduler() (docs/STATE_EXEC_EXCEPTIONS.md 3.2): an async function
  // registered with it (state_exec::register_async_fn) parks its calling process while its
  // kernel runs on this app's background task pool (startThreadPooled), and resumes it with the
  // kernel's value or raises its error at the call. Lazily constructed, like exec_scheduler();
  // ~app cancels its calls in flight and waits for their kernels before anything else goes. (A
  // pool with no worker, none having been created, can't run a kernel still queued: ~app drops
  // those first, and their calls raise RuntimeError.)
  cvc::state_exec::async_host &exec_async_host();

  // The app's lock manager (docs/STATE_EXEC_LOCKS.md 8.3, 8.4): the with-lock table that the
  // schedulers over this app's tree share: exec_scheduler() (which attaches its home when it is
  // built), Ariadne's init lane, and pycvc's Execs. A scheduler given no manager keeps a private
  // one. Made at the first call, which fixes its mode from state_exec.locks.threading: single or
  // shared as it says, or auto (the default): shared when the build has threads
  // (state_exec::threads_compiled_in) and either state_exec.threads is above 0 or a threaded host
  // announced itself to this app (state_exec::detail::note_threaded_host(app): pycvc, for each app
  // it makes or runs an Exec on), else single. An unknown value is logged and auto used. A single
  // manager refuses a home attached cross_thread.
  std::shared_ptr<cvc::state_exec::lock_manager> lock_manager();

  // This app's pool of execution groups (docs/STATE_EXEC_THREADED.md 4.1, 4.12; exec_pool.h): the
  // fork-join pool that pumps exec_groups (Ariadne's frame groups, pycvc's ExecPool) on persistent
  // workers and the calling thread. One per app, built at the first call under its own mutex: with
  // `opts` when that call gives them, else from the tree's state_exec.threads (a number or auto),
  // state_exec.cpu_set and state_exec.deterministic. Options given once it is built are not applied
  // (the built size is kept, and a different one logged). exec_pool(opts) asking for threads above
  // 0 before anything has made lock_manager() also makes that manager shared (S1-Q1), for this app
  // only. With 0 threads, or no threads in the build, every pump runs on the calling thread.
  cvc::exec_pool &exec_pool();
  cvc::exec_pool &exec_pool(const pool_options &opts);
  // The pool if it has been built, else null; never builds it.
  cvc::exec_pool *exec_pool_probe() const;

  // One frame's pump of the app's groups (td 4.12): a single exec_pool().pump_all with a 0.1 s
  // deadline over group 0 (exec_scheduler(), once, when it is built and has work; a host-affinity
  // group) and every registered frame group; then exec_pump_generation() advances. Host thread,
  // outside a pump. cvc::pump_exec_frame (async_lane.h) is another driver of exec_scheduler(),
  // which does not advance the generation.
  void exec_pump_frame();
  // How many exec_pump_frame() calls have finished. (Stage 1b: Ariadne's drain_end() will skip its
  // own pump when it moved since its drain_begin(); neither exists yet.)
  std::uint64_t exec_pump_generation() const;
  // Have exec_pump_frame() pump `group` until the handle goes. The group must outlive the handle.
  frame_group_handle register_frame_group(cvc::state_exec::exec_group &group);
  // The pids exec_scheduler() and every exec_group built with this app draw from (td 4.5, B32), so
  // none repeats app-wide: made with group 0's state, counting from 1, the app scheduler's first
  // pid as before (async_scheduler::set_pid_source).
  std::shared_ptr<std::atomic<int>> exec_pid_source();
  // This app's router and pid directory (S2b; docs/STATE_EXEC_THREADED.md 4.5, 4.6;
  // state_exec/exec_router.h): made with group 0's state, beside the pid source, at the first call,
  // and kept until the app goes, after every scheduler that uses it. exec_scheduler() registers
  // group 0 with it, and each exec_group built with this app its channel prefixes.
  cvc::state_exec::exec_router &exec_router();

  // Used to easily manage saving/restoring thread info as we
  // traverse a threads stack.
  //
  // thread_info and thread_feedback only keep books, so they hold off interruption while they
  // call into the app (each of those calls is an interruption point).  An interrupt that arrives
  // meanwhile stays pending for the thread's next interruption point.  Their catch-alls used to
  // swallow it as a thread_interrupted, and boost clears the request when it throws, so a thread
  // interrupted in here kept running: ~app gave up joining it after 5s and freed the app under it.
  class thread_info {
  public:
    // New: explicit app context
    thread_info(app &ctx, const std::string &info = "running") : _app(ctx) {
      boost::this_thread::disable_interruption keep_interrupt_pending;
      try {
        _origInfo = _app.thisThreadInfo();
        _origProgress = _app.threadProgress();
        _app.thisThreadInfo(info);
      } catch (...) {
        // Bookkeeping never fails the caller.
      }
    }

    ~thread_info() {
      boost::this_thread::disable_interruption keep_interrupt_pending;
      try {
        _app.thisThreadInfo(_origInfo);
      } catch (...) {
      }
      try {
        _app.threadProgress(_origProgress);
      } catch (...) {
      }
    }

  private:
    app &_app;
    std::string _origInfo;
    double _origProgress;
  };

  // Instantiate one of these on the shallowest point of your
  // thread's stack
  class thread_feedback {
  public:
    // New: explicit app context
    thread_feedback(app &ctx, const std::string &key = "")
        : _app(ctx), _threadInfo(ctx, key.empty() ? "running" : key), _key(key) {
      boost::this_thread::disable_interruption keep_interrupt_pending;
      try {
        if (!_key.empty())
          _app.threadProgress(_key, 0.0);
        else
          _app.threadProgress(0.0);
      } catch (...) {
        // Bookkeeping never fails the caller.
      }
    }

    ~thread_feedback() {
      // Nothing may escape a destructor (std::terminate).  Interruption is held off, so the
      // interruption points in these calls can't throw; the catch-all covers anything else.
      boost::this_thread::disable_interruption keep_interrupt_pending;
      try {
        // Set status to "completed" and progress to 100%
        if (!_key.empty()) {
          _app.threadInfo(_key, "completed");
          _app.finishThreadProgress(_key);
        } else {
          _app.finishThreadProgress();
        }
      } catch (...) {
      }
    }

  private:
    app &_app;
    thread_info _threadInfo;
    std::string _key;
  };

  // output
#ifdef USING_LOG4CPLUS_DEFAULT
  void log(unsigned int level, const std::string &buf, bool append_newline = false);
#else
  void log(unsigned int level, const std::string &buf, bool append_newline = true);
#endif

  template <class T> void registerDataType(const std::string &datatypename) {
    boost::this_thread::interruption_point();
    boost::mutex::scoped_lock lock(_dataMutex);
    _dataTypeNames[typeid(T).name()] = datatypename;
  }

  template <class T> void registerDataType(data_type dt) {
    boost::this_thread::interruption_point();
    boost::mutex::scoped_lock lock(_dataMutex);
    _dataTypeEnum[typeid(T).name()] = dt;
  }

#ifndef registerDataType
#define registerDataType(type) registerDataType<type>(#type)
#else
#warning registerDataType already defined!
#endif

  mutex_ptr mutex(const std::string &name);

  // info is an arbitrary string that can be used to describe
  // who currently has a lock on the mutex
  void mutexInfo(const std::string &name, const std::string &in);
  std::string mutexInfo(const std::string &name);

  // --------------------
  // scoped_lock
  // --------------------
  // Purpose:
  //   Class used to lock a mutex on the mutex_map.  The
  //   Specified mutex will be locked as long as this object
  //   is in scope.
  // ---- Change History ----
  // 07/15/2011 -- Joe R. -- Creation.
  class scoped_lock {
  public:
    // Preferred: explicit app context
    scoped_lock(app &ctx, const std::string &name, const std::string &info = std::string())
        : _ctx(ctx), _scopedLock(*ctx.mutex(name)), _name(name) {
      // prepend the thread key
      _ctx.mutexInfo(name, _ctx.threadKey() + ": " + info);
    }
    ~scoped_lock() { _ctx.mutexInfo(_name, ""); }

  private:
    app &_ctx;
    boost::mutex::scoped_lock _scopedLock;
    std::string _name;
  };

  // Connect to these signals to monitor this application's state.
  map_change_signal dataChanged;
  map_change_signal propertiesChanged;
  map_change_signal threadsChanged;
  map_change_signal mutexesChanged;

  void wait() { wait_for_threads(); } // non-static for convenience

  // Returns this app's root state node. Lazily creates the root on
  // first access. Equivalent to (and implemented in terms of)
  // cvc::state::instance(*this); use whichever reads better at the
  // call site.
  state &root();

  void sleep(double ms);

protected:
  void registerDefaultTypes();
  void registerDefaultHandlers();

  void propertyTreeTraverse(const boost::property_tree::ptree &pt,
                            const std::string &parentkey = std::string());

  // Thread pool implementation (app.cpp, "The background task pool")
  struct ThreadPoolTask {
    std::string key; // a keyed task's entry in threads(); empty for an anonymous one
    std::function<void()> task;
    thread_priority priority = PRIORITY_NORMAL;
    bool keyed = false; // a thread of its own under `key` (startThreadPooled, wait=true)
    // Queued by trySubmitPooled, for a submitter that hears of a drop: dropped unrun if the pool
    // is left with no worker while it waits (takeUnstartableLocked). Read only while queued.
    bool dropIfNoWorker = false;
    std::uint64_t seq = 0; // submission order: FIFO within a priority

    // For priority queue ordering: higher priority first, then the earlier submission.
    bool operator<(const ThreadPoolTask &other) const {
      if (priority != other.priority)
        return priority < other.priority; // Note: less-than for priority_queue's max-heap
      return seq > other.seq;
    }
  };

  // The queue: a priority_queue that can also give one task back (enqueuePoolTask).
  struct PoolQueue : std::priority_queue<ThreadPoolTask> {
    // Move the task submitted as `seq` into `out` and drop its place; false if it isn't queued.
    bool take(std::uint64_t seq, ThreadPoolTask &out);
    // Move the callables of the dropIfNoWorker tasks onto `out` and drop their places. Throws (out
    // of memory) only before it has taken any.
    void takeDroppable(std::vector<std::function<void()>> &out);
  };

  // trySubmitPooled, saying whether the task, once queued, is dropped if the pool is left with no
  // worker (dropIfNoWorker: its submitter hears of a drop, as trySubmitPooled's must) or waits in
  // the queue for a later submission to start one, as a submitPooled task does (compute_async's
  // four-argument form, whose job has no way to report a drop). Handed back as trySubmitPooled
  // says either way.
  PoolSubmit submitPooledHandingBack(std::function<void()> &task, thread_priority priority,
                                     bool dropIfNoWorker);

  // Queue a keyed task (startThreadPooled with wait=true) under the caller's own key. (Anonymous
  // tasks go through submitPooled and have no key, so none is reserved for a queued task.)
  template <class T>
  void submitToThreadPool(const std::string &key, const T &task, thread_priority priority) {
    boost::this_thread::interruption_point();
    ThreadPoolTask poolTask;
    poolTask.key = key;
    poolTask.task = task;
    poolTask.priority = priority;
    poolTask.keyed = true;
    enqueuePoolTask(poolTask);
  }

  // Queue `task` (its contents are taken; a keyed one may start on this thread). With
  // handBackIfNoWorker, an anonymous task is handed back instead of left in the queue when this
  // call leaves it with no worker: every worker creation it relied on, this call's or one another
  // call had under way, failed, or a keyed task queued ahead of it that this call started couldn't
  // get a thread, nor could the worker asked for as it freed its slot (not even the pool's first
  // thread could be created: thread resources are exhausted). Left queued, it would wait until a
  // later call started one. (trySubmitPooled.) Until the call has decided, no other drops a task
  // for want of a worker; it then drops the ones a failed creation left to it (_poolDropOwed). A
  // task queued with dropIfNoWorker is dropped unrun if the pool is left with no worker while it
  // waits. Returns PoolSubmit::stopped, having taken nothing, once the pool has stopped; the
  // caller destroys the task unrun.
  PoolSubmit enqueuePoolTask(ThreadPoolTask &task, bool handBackIfNoWorker = false);
  // _threadPoolMutex held (by `lock`): whether the pool has no worker, running or being created,
  // once the creations under way (if no worker runs) have succeeded or failed. False once stopped.
  bool poolHasNoWorkerLocked(boost::mutex::scoped_lock &lock);
  // _threadPoolMutex held: the pool is running, and has no worker running or being created.
  bool poolLeftWithNoWorkerLocked() const;
  // _threadPoolMutex held, after a worker creation failed (or a call deciding about its own task
  // found _poolDropOwed set): if the pool has no worker, running or being created, move the queued
  // dropIfNoWorker tasks' callables onto `out`. Nothing would run them until a later call started
  // a worker; the caller drops them (dropPoolTasks, kPoolNoWorker) once it has released the mutex.
  // While a trySubmitPooled call is still deciding whether to hand its own task back
  // (_handBackChecks), it takes none and sets _poolDropOwed instead, for that call to see.
  void takeUnstartableLocked(std::vector<std::function<void()>> &out);
  // _threadPoolMutex NOT held: destroy `tasks` unrun, with interruption held off and `why` as
  // poolDropReason() on this thread while they go.
  void dropPoolTasks(std::vector<std::function<void()>> &tasks, const char *why);
  // RAII: `why` is this app's poolDropReason() on the calling thread while it lives (app.cpp).
  class PoolDropScope;
  // What the pool must do, once _threadPoolMutex is released, so that every queued task that
  // may start has a worker on its way to it: idle workers to wake and new workers to start.
  struct PoolKick {
    unsigned int wakes = 0;
    unsigned int spawns = 0;
  };
  // _threadPoolMutex held: count the workers the tasks that may start now still need, and claim
  // them (idle ones first, then new ones up to the pool size). It neither blocks nor signals.
  PoolKick poolKickLocked();
  // _threadPoolMutex NOT held: wake and start what poolKickLocked() claimed. False when a new
  // worker's thread could not be created (its claim is given up, and the queued tasks wait for
  // a running worker or the next kick; if the pool is left with no worker, the dropIfNoWorker ones
  // are dropped here, as takeUnstartableLocked says).
  bool applyPoolKick(const PoolKick &kick);
  // _threadPoolMutex held: poolKickLocked(), waking at once and leaving the new workers to
  // startRequestedWorkers() (called without the mutex).
  void tryStartWorker();
  void startRequestedWorkers();
  // Run a keyed task on the calling thread, as its own thread does.
  void threadPoolWorker(ThreadPoolTask task);
  // The rest are called with _threadPoolMutex held where their name ends in Locked.
  bool poolCanStartLocked() const;
  ThreadPoolTask takePoolTaskLocked();
  void notifyPoolIdleLocked();
  // A new worker's gate, guarded by _threadPoolMutex: its creator opens it once the worker is in
  // _poolWorkers (registered), or will not be (the pool is stopping). The worker takes no task
  // before, so an interrupt sent for a task it takes (wait_for_threads, ~app) reaches it.
  struct PoolWorkerGate {
    bool open = false;
    bool registered = false;
  };
  void poolWorkerLoop(std::shared_ptr<PoolWorkerGate> gate);
  void runPoolTask(ThreadPoolTask &task);
  // Start a keyed task on a thread of its own, registered under its key. False if that thread
  // couldn't be created: the task is dropped unrun, the drop logged unless the caller reports it
  // (logDrop false), and only then its slot freed, so that a pool seen idle has logged it.
  bool startKeyedPoolThread(ThreadPoolTask &task, bool logDrop = true);
  void runKeyedPoolTask(ThreadPoolTask &task);
  void interruptPoolWorkersLocked();
  // ~app's first step for the pool: close it (no queued task starts, and one submitted from now
  // on is dropped), interrupt the running anonymous tasks, destroy the queued tasks unrun (with
  // the mutex released and interruption held off), and return the workers, which ~app joins
  // (joinPoolWorkers) once it has interrupted the threads in threads() too.
  std::vector<thread_ptr> closeThreadPool();
  static void joinPoolWorkers(std::vector<thread_ptr> &workers);
  // Both steps at once: closeThreadPool(), then joinPoolWorkers().
  void stopThreadPool();

  data_map _data;
  data_type_name_map _dataTypeNames;
  data_type_enum_map _dataTypeEnum; // mapping of C++ types to the data_type enums
  boost::mutex _dataMutex;
  property_map _properties;
  boost::mutex _propertiesMutex;
  thread_map _threads;
  thread_progress_map _threadProgress;
  thread_progress_by_key_map _threadProgressByKey;
  thread_key_map _threadKeys;
  thread_info_map _threadInfo;
  thread_info_by_key_map _threadInfoByKey;
  void updateThreadKeys();
  boost::mutex _threadsMutex;
  boost::mutex _logMutex;

  // Collection of functions that can read data from the filesystem (or URI??)
  // and stick it in the datamap.  A file loading operation will iterate
  // through the vector and call each function, passing the requested
  // filename.  The first one to return true will break the iteration,
  // signifying that it was successful in reading the data off disk and
  // sticking it in the map.
  data_reader_collection _dataReaders;
  boost::mutex _dataReadersMutex;

  mutex_map _mutexMap;
  boost::mutex _mutexMapMutex;

  // The drops under way (PoolDropScope), by thread, a thread's latest last: poolDropReason().
  mutable std::mutex _poolDropMutex;
  std::vector<std::pair<std::thread::id, const char *>> _poolDrops;

  // Thread pool state, all guarded by _threadPoolMutex.
  PoolQueue _pendingTasks;
  unsigned int _maxPoolSize;
  unsigned int _activeWorkers; // tasks running (anonymous and keyed)
  boost::mutex _threadPoolMutex;
  boost::condition_variable _threadPoolCondition; // unused: workers wait on _poolWorkerWake
  boost::condition_variable _threadPoolIdle;      // nothing queued or running (wait_for_threads)
  // Idle workers wait here for a task. Not a boost::condition_variable: on Windows that one
  // makes and closes a semaphore for every wait, and the workers never wait interruptibly.
  std::condition_variable_any _poolWorkerWake;
  // A new worker's gate was opened (PoolWorkerGate).
  std::condition_variable_any _poolWorkerAdmitted;
  // Test seam, empty in the library: called on the creating thread once a new worker's thread
  // exists and before it is registered, so a test can hold the creator in that window (app_test's
  // AppPoolTeardown tests). Set it before the pool starts a worker.
  std::function<void()> _poolWorkerCreatedHook;
  // Test seam, empty in the library: called on the creating thread right before the pool creates
  // a thread, a new worker's or a keyed task's own. A throw counts as that creation failing
  // (thread resources exhausted), so a test can make every one fail. Set it before the pool
  // starts a thread.
  std::function<void()> _poolWorkerSpawnHook;
  std::vector<thread_ptr> _poolWorkers; // persistent workers, started on demand
  unsigned int _idleWorkers = 0;        // waiting on _poolWorkerWake, not signalled
  unsigned int _signalledWorkers = 0;   // signalled, not yet back from their wait
  unsigned int _startingWorkers = 0;    // asked for, not yet at their first look at the queue
  unsigned int _creatingWorkers = 0;    // asked for, their creation not yet over (failed or done)
  unsigned int _spawnRequests = 0;      // asked for by tryStartWorker, not yet being created
  // trySubmitPooled calls deciding whether to hand their own task back (enqueuePoolTask: waiting
  // to see whether the worker creations their task relies on fail, or starting a keyed task queued
  // ahead of it): until they have, no task is dropped for want of a worker.
  unsigned int _handBackChecks = 0;
  // A failed creation left the pool with no worker while _handBackChecks was not 0: the last of
  // those calls drops the dropIfNoWorker tasks once it has decided (takeUnstartableLocked).
  bool _poolDropOwed = false;
  // Bumped, under _threadPoolMutex, whenever the workers are interrupted (wait_for_threads,
  // ~app). A worker that sees it changed clears a request left over from then, under the
  // mutex, before it takes its next task; an interrupt sent once a task is taken is that task's.
  std::uint64_t _poolInterruptGen = 0;
  unsigned int _poolThreadCount = 0; // workers running or asked for
  std::uint64_t _poolSeq = 0;        // next ThreadPoolTask::seq
  // Set by ~app (closeThreadPool), right after the async host's shutdown (before it, when the
  // pool has no worker): no pending task starts any more, and a task submitted from then on is
  // dropped unrun.
  bool _poolStopping = false;

  // Shared fork-join compute pool (computePool()). Lazily built; the mutex guards
  // that first construction. unique_ptr so app.h needs only a forward declaration.
  std::unique_ptr<cvc::thread_pool> _computePool;
  boost::mutex _computePoolMutex;

  // background_cpu (trySubmitKernel; app.cpp, "The kernel pools"), defined in app.cpp: made with
  // its workers once this app's exec pool has workers, under _cpuKernelPoolMutex, and published in
  // _cpuKernelPoolLive (read without the mutex). _kernelPoolsUnsplit: the exec pool was built
  // without workers, so the pools never split. _execPoolBuilt: _execPool once exec_pool(opts) has
  // built it (cleared by ~app before it goes), so a kernel submitted before any exec pool exists
  // reads one atomic instead of taking _execPoolMutex (R2's S-m13).
  std::atomic<cvc::exec_pool *> _execPoolBuilt{nullptr};
  struct CpuKernelPool;
  std::unique_ptr<CpuKernelPool> _cpuKernelPool;
  std::atomic<CpuKernelPool *> _cpuKernelPoolLive{nullptr};
  std::atomic<bool> _kernelPoolsUnsplit{false};
  boost::mutex _cpuKernelPoolMutex;
  // background_cpu once the pools are split (made now, its workers started), else null.
  CpuKernelPool *cpuKernelPool();
  void cpuKernelWorkerLoop(CpuKernelPool *pool);
  // _cpuKernelPool's mutex held: interrupt its running tasks (wait_for_threads, ~app).
  static void interruptCpuKernelWorkersLocked(CpuKernelPool &pool);
  // ~app's step for background_cpu, as closeThreadPool's for the background pool: close it,
  // interrupt its running tasks, destroy its queued ones unrun, and return its workers to join.
  std::vector<thread_ptr> closeCpuKernelPool();

  // Per-app simulation clock and world-unit base (world_clock()/world_units()).
  // Lazily built; the mutex guards first construction. unique_ptr so app.h needs
  // only a forward declaration of each.
  std::unique_ptr<cvc::world_clock> _worldClock;
  std::unique_ptr<cvc::world_units> _worldUnits;
  boost::mutex _worldBasesMutex;

  // Group 0's own state (S1.7: exec_scheduler()'s cycle registry and math.random stream), defined
  // in app.cpp. Declared before the scheduler and its host, so it goes after both.
  struct exec_group0_state;
  std::unique_ptr<exec_group0_state> _execGroup0;

  // The app-wide state_exec scheduler (exec_scheduler()). Lazily built; the mutex
  // guards first construction. unique_ptr so app.h needs only a forward declaration.
  std::unique_ptr<cvc::state_exec::async_scheduler> _execScheduler;
  boost::mutex _execSchedulerMutex;
  // exec_async_host(): declared after the scheduler it posts to, so it goes first.
  std::unique_ptr<cvc::state_exec::async_host> _execAsyncHost;
  // lock_manager(); guarded by _execSchedulerMutex. Its homes hold it too.
  std::shared_ptr<cvc::state_exec::lock_manager> _lockManager;
  // lock_manager() with _execSchedulerMutex held (a boost::mutex: not recursive). The call that
  // makes the manager chooses its mode; an unknown state_exec.locks.threading is kept and logged
  // by the next lock_manager() or exec_scheduler() call, once its mutex is released.
  std::shared_ptr<cvc::state_exec::lock_manager> lock_manager_locked();
  // The same, leaving that warning (or a kept one) in `note` for the caller to log after unlocking.
  std::shared_ptr<cvc::state_exec::lock_manager> lock_manager_locked(std::string &note);
  std::string _lockManagerNote; // lock_manager_locked()'s kept warning; guarded by the mutex

  // exec_pool(): built once; _execPoolMutex guards its construction and _frameGroups
  // (register_frame_group's, in registration order). unique_ptr so app.h needs only a forward
  // declaration. exec_pump_frame() counts into _execPumpGeneration.
  std::unique_ptr<cvc::exec_pool> _execPool;
  mutable boost::mutex _execPoolMutex;
  std::vector<cvc::state_exec::exec_group *> _frameGroups;
  std::atomic<std::uint64_t> _execPumpGeneration{0};
  // frame_group_handle's: drop `group` from _frameGroups.
  friend class frame_group_handle;
  void unregister_frame_group(cvc::state_exec::exec_group *group) noexcept;

  // The file handler tables (volume_handlers() and the rest), defined in app.cpp. Made by every
  // constructor, before registerDefaultHandlers fills them.
  struct file_io_state;
  std::unique_ptr<file_io_state> _fileIO;

  // slot<T>()'s objects, by their app_slot key, each with T::app_stop when T has one. Made outside
  // the lock (a constructor may ask for another slot); the first one stored wins. Stopped first
  // thing in ~app (stopSlots), and destroyed with the app's members, after ~app has joined its
  // threads.
  using slot_stop_fn = void (*)(void *);
  template <class T> static std::shared_ptr<void> make_slot() { return std::make_shared<T>(); }
  template <class T> static slot_stop_fn slot_stop() {
    if constexpr (requires(T &t) { t.app_stop(); })
      return [](void *p) { static_cast<T *>(p)->app_stop(); };
    else
      return nullptr;
  }
  struct slot_entry {
    std::shared_ptr<void> object;
    slot_stop_fn stop = nullptr;
  };
  std::shared_ptr<void> slot_or_make(const char *key, std::shared_ptr<void> (*make)(),
                                     slot_stop_fn stop);
  void stopSlots();
  std::mutex _slotsMutex;
  std::map<std::string, slot_entry> _slots;

  // Interrupt and join this app's tracked threads (two-phase, per-thread
  // timeout). Call it (or wait()) from main() before exit if you spawned work;
  // there is no process-global auto-join — cvc::app carries no singleton.
  // It waits with interruption held off: an interrupt sent to the calling
  // thread once it has begun stays pending until it returns (it used to be
  // thrown in the wait and dropped). One already pending when it is called
  // is thrown at once, before it does anything (threads() is an
  // interruption point).
  void wait_for_threads();

private:
  app(const app &);
};

typedef app::thread_info thread_info;
typedef app::thread_feedback thread_feedback;
typedef app::scoped_lock scoped_lock;

// ---------------------------------------------------------------------------
// Process-wide free helpers (no app instance required)
// ---------------------------------------------------------------------------
// Replaces cvcapp.dataType<T>() which did not need any per-app state.
// Uses a process-wide static registry populated on first access.

// Returns the data_type enum for C++ type T, or Undefined if not registered.
template <class T> data_type dataType();

// Returns a human-readable name for the data_type enum, or empty string.
std::string dataTypeName(data_type dt);
} // namespace cvc

// Guarded PascalCase aliases for case-insensitive filesystems (macOS) where
// consumer compat shims are bypassed.
#ifndef CVC_COMPAT_APP_DEFINED
#define CVC_COMPAT_APP_DEFINED
namespace cvc {
typedef app App;
typedef app::thread_info ThreadInfo;
typedef app::thread_feedback ThreadFeedback;
typedef app::scoped_lock ScopedLock;
} // namespace cvc
namespace CVC {
typedef cvc::app App;
typedef cvc::thread_info ThreadInfo;
typedef cvc::thread_feedback ThreadFeedback;
typedef cvc::scoped_lock ScopedLock;
} // namespace CVC
#endif // CVC_COMPAT_APP_DEFINED

#endif
