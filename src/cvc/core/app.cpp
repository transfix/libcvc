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

/* $Id: App.cpp 5881 2012-07-20 19:34:04Z edwardsj $ */

#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/file_handler_registry.h>
#include <cvc/core/thread_class.h>
#include <cvc/core/thread_pool.h>
#include <cvc/core/types.h>
#include <cvc/core/world_clock.h>
#include <cvc/core/world_units.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/image/image.h>
#include <cvc/model/model_file_io.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/utility/utility.h>
#include <cvc/volume/bounding_box.h>
#include <cvc/volume/dimension.h>
#include <cvc/volume/io_handlers.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <cvc/volume/voxels.h>

#ifdef USING_LOG4CPLUS_DEFAULT
#include <log4cplus/configurator.h>
#include <log4cplus/fileappender.h>
#include <log4cplus/logger.h>
#include <log4cplus/loglevel.h>
#endif

#ifndef CVC_APP_XML_PROPERTY_MAP
#include <boost/property_tree/info_parser.hpp>
#else
#include <boost/property_tree/xml_parser.hpp>
#endif

#include <algorithm>
#include <atomic>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/shared_array.hpp>
#include <boost/thread/xtime.hpp>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <queue>
#include <set>
#include <thread>
#include <type_traits>
#include <utility>

namespace cvc {
// background_cpu (app.h: trySubmitKernel; "The kernel pools", below). Its mutex guards the rest:
// the queue (by priority, FIFO within one), the running count, the interrupt count and the stop
// flag. `size` and the workers are set before the pool is published, and the workers taken only
// by closeCpuKernelPool.
struct app::CpuKernelPool {
  unsigned int size = 0; // its workers, all started when it was made
  boost::mutex mutex;
  std::condition_variable_any wake; // idle workers wait here for a task
  std::condition_variable_any idle; // nothing queued or running (wait_for_threads)
  PoolQueue queue;
  std::vector<thread_ptr> workers; // ~app joins them
  unsigned int running = 0;        // tasks running
  std::uint64_t seq = 0;           // next ThreadPoolTask::seq
  // Bumped whenever the workers are interrupted (wait_for_threads, ~app): a worker that sees it
  // changed clears a request left over from then before it takes its next task.
  std::uint64_t interrupts = 0;
  bool stopping = false; // ~app closed it: nothing queued starts, and a task submitted is dropped
};

// ---------------------
// app::wait_for_threads
// ---------------------
// Purpose:
//   Waits until all threads are finished before exiting the main
//   thread.  This is needed because child threads might refence objects
//   that are destroyed by the C++ runtime during exit().
// ---- Change History ----
// 09/09/2011 -- Joe R. -- Creation.
// 02/24/2012 -- Joe R. -- Moved to class App so we can support checking whether the main
//                         thread has quit.
// 12/12/2025 -- Joe R. -- Two-phase shutdown: interrupt all, then join with timeout.
// 10/27/2026 -- Joe R. -- Waits with interruption held off, so an interrupt sent to the caller
//                         stays pending.
void app::wait_for_threads() {
  using namespace cvc;

  // Act on THIS app's own tracked threads. (Previously keyed off a process-wide
  // app singleton, now removed — cvc::app carries no singleton, so callers wait
  // on the instance they hold.)
  app &a = *this;

  // Get all the threads
  thread_map map = a.threads();

  // Phase 1: Interrupt all threads to signal them to exit
  // Many algorithms have interruption checkpoints that allow clean exit
  BOOST_FOREACH (thread_map::value_type val, map) {
    try {
      if (val.second)
        val.second->interrupt();
    } catch (...) {
    }
  }

  // The background pool's anonymous tasks aren't in the map: interrupt the ones running on its
  // workers too, as when every pooled task had a thread in the map. (Under the pool's mutex, so
  // that a worker taking its next task doesn't take the interrupt for that task.)
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    interruptPoolWorkersLocked();
  }
  // background_cpu's too, once the kernel pools have split (trySubmitKernel).
  CpuKernelPool *cpuPool = _cpuKernelPoolLive.load(std::memory_order_acquire);
  if (cpuPool) {
    boost::mutex::scoped_lock lock(cpuPool->mutex);
    interruptCpuKernelWorkersLocked(*cpuPool);
  }

  // Phase 2: Attempt to join all threads with a timeout. Not interruptible, as thread_info and
  // thread_feedback keep their books: an interrupt sent to this thread meanwhile stays pending
  // until we return, where it used to be thrown in a join or the pool wait and dropped by the
  // catch there. (The 5 s bounds still end the wait.)
  boost::this_thread::disable_interruption keep_interrupt_pending;
  std::vector<std::string> failed_threads;
  BOOST_FOREACH (thread_map::value_type val, map) {
    try {
      using namespace boost;
      if (val.second && val.second->joinable()) {
        a.log(3, str(boost::format("%s :: waiting for thread %s\n") % BOOST_CURRENT_FUNCTION %
                     val.first));
        // Try to join with a 5 second timeout per thread
        if (!val.second->try_join_for(boost::chrono::seconds(5))) {
          // Thread didn't join in time, track it
          failed_threads.push_back(val.first);
        }
      }
    } catch (...) {
    }
  }

  // ... and wait for the background pool to finish what is queued or running.
  try {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    if (!_threadPoolIdle.timed_wait(lock, boost::posix_time::seconds(5), [this] {
          return _poolStopping || (_activeWorkers == 0 && _pendingTasks.empty());
        }))
      failed_threads.push_back(str(boost::format("background pool (%d running, %d queued)") %
                                   _activeWorkers % _pendingTasks.size()));
  } catch (...) {
  }
  if (cpuPool) {
    try {
      boost::mutex::scoped_lock lock(cpuPool->mutex);
      if (!cpuPool->idle.wait_for(lock, std::chrono::seconds(5), [cpuPool] {
            return cpuPool->stopping || (cpuPool->running == 0 && cpuPool->queue.empty());
          }))
        failed_threads.push_back(str(boost::format("background_cpu pool (%d running, %d queued)") %
                                     cpuPool->running % cpuPool->queue.size()));
    } catch (...) {
    }
  }

  // Phase 3: Report any threads that failed to join
  if (!failed_threads.empty()) {
    using namespace boost;
    std::string msg = str(boost::format("%s :: WARNING: %d thread(s) failed to join within timeout "
                                        "and may cause cleanup issues:\n") %
                          BOOST_CURRENT_FUNCTION % failed_threads.size());
    BOOST_FOREACH (const std::string &thread_name, failed_threads) {
      msg += str(boost::format("  - %s\n") % thread_name);
    }
    a.log(0, msg);    // Error level
    std::cerr << msg; // Also print to stderr to ensure visibility
  }
}

// Group 0's own state (app.h; S1.7): the app scheduler's cycle registry and math.random stream,
// which it binds (S1.1, S1.2), and the pids it and every exec_group of this app draw from (S1.4).
// The registry goes last of the three, after the scheduler and its envs (declared before them).
struct app::exec_group0_state {
  cvc::state_exec::cycle_registry_ptr registry = cvc::state_exec::make_cycle_registry();
  cvc::state_exec::random_stream random;
  std::shared_ptr<std::atomic<int>> pids = std::make_shared<std::atomic<int>>(1);
  // The router and pid directory (S2b), made with the app at the first call (app::exec_router());
  // this state goes after every scheduler, so the router outlives them.
  std::unique_ptr<cvc::state_exec::exec_router> router;
  cvc::state_exec::exec_router &router_for(cvc::app *app) {
    if (!router)
      router = std::make_unique<cvc::state_exec::exec_router>(app);
    return *router;
  }
};

// The app's file handler tables (app.h: volume_handlers() and the rest).
struct app::file_io_state {
  file_handler_registry<volume_file_io> volumes;
  file_handler_registry<geometry_file_io> geometry;
  file_handler_registry<model_file_io> models;
  file_handler_registry<image_file_io> images;
};

app::app()
    : _maxPoolSize(boost::thread::hardware_concurrency() > 0 ? boost::thread::hardware_concurrency()
                                                             : 4),
      _activeWorkers(0), _fileIO(std::make_unique<file_io_state>()) {
  registerDefaultTypes();
  registerDefaultHandlers();
}

app::app(no_init_t)
    : _maxPoolSize(boost::thread::hardware_concurrency() > 0 ? boost::thread::hardware_concurrency()
                                                             : 4),
      _activeWorkers(0), _fileIO(std::make_unique<file_io_state>()) {}

file_handler_registry<volume_file_io> &app::volume_handlers() { return _fileIO->volumes; }
file_handler_registry<geometry_file_io> &app::geometry_handlers() { return _fileIO->geometry; }
file_handler_registry<model_file_io> &app::model_handlers() { return _fileIO->models; }
file_handler_registry<image_file_io> &app::image_handlers() { return _fileIO->images; }

std::shared_ptr<void> app::slot_or_make(const char *key, std::shared_ptr<void> (*make)(),
                                        slot_stop_fn stop) {
  {
    std::lock_guard<std::mutex> lock(_slotsMutex);
    auto it = _slots.find(key);
    if (it != _slots.end())
      return it->second.object;
  }
  std::shared_ptr<void> made = make(); // outside the lock: it may ask for another slot
  std::lock_guard<std::mutex> lock(_slotsMutex);
  // a racing first one wins
  return _slots.emplace(key, slot_entry{std::move(made), stop}).first->second.object;
}

void app::stopSlots() {
  // Taken under the lock and stopped outside it: a slot's app_stop may wait for its threads, and
  // they may ask for a slot meanwhile.
  std::vector<slot_entry> stopping;
  {
    std::lock_guard<std::mutex> lock(_slotsMutex);
    for (const auto &[key, entry] : _slots)
      if (entry.stop)
        stopping.push_back(entry);
  }
  for (const slot_entry &e : stopping)
    try {
      e.stop(e.object.get());
    } catch (...) {
    }
}

void app::registerDefaultTypes() {
  registerDataType(char);
  registerDataType<char>(Char);
  registerDataType(unsigned char);
  registerDataType<unsigned char>(UChar);
  registerDataType(unsigned short);
  registerDataType<unsigned short>(UShort);
  registerDataType(int);
  registerDataType<int>(Int);
  registerDataType(unsigned int);
  registerDataType<unsigned int>(UInt);
  registerDataType(float);
  registerDataType<float>(Float);
  registerDataType(double);
  registerDataType<double>(Double);
  registerDataType(int64);
  registerDataType<int64>(Int64);
  registerDataType(uint64);
  registerDataType<uint64>(UInt64);
  registerDataType(std::string);
  registerDataType(bounding_box);
  registerDataType(dimension);
  registerDataType(bool);
  registerDataType(boost::shared_array<unsigned char>);
  registerDataType(boost::shared_array<float>);
  registerDataType(boost::shared_array<double>);
  registerDataType(state);

  registerDataType<cvc::geometry>("cvc::geometry");
  registerDataType<cvc::voxels>("cvc::voxels");
  registerDataType<cvc::volume>("cvc::volume");
  registerDataType<cvc::image>("cvc::image"); // the name its state codec has (cvc.image.v1)
  registerDataType<cvc::bounding_box>("cvc::bounding_box");
  registerDataType<cvc::dimension>("cvc::dimension");

  registerDataType<boost::shared_ptr<cvc::geometry>>("boost::shared_ptr<cvc::geometry>");
  registerDataType<boost::shared_ptr<cvc::voxels>>("boost::shared_ptr<cvc::voxels>");
  registerDataType<boost::shared_ptr<cvc::volume>>("boost::shared_ptr<cvc::volume>");
}

// The built-in file handlers, into this app's own tables (it used to be the process's, once per
// app made, so every app added a duplicate set).
void app::registerDefaultHandlers() {
  register_default_volume_handlers(*this);
  register_default_geometry_handlers(*this);
  register_default_model_handlers(*this);
  register_default_image_handlers(*this);
}

// ---------
// app::~app
// ---------
// Purpose:
//   Nothing may still be running against this app's mutexes and maps once
//   this returns.  Threads registered in _threads hold an app& (see
//   thread_feedback / thread_info, whose destructors call back into the app
//   as the worker winds down), so simply letting the map's shared_ptrs go
//   would detach any live thread onto freed memory.  Best effort, and
//   deliberately silent -- log() must not be called here (see app::log).
// ---- Change History ----
// 09/02/2026 -- Joe R. -- Creation; the body used to be empty, so a
//                         fixture-owned app could be destroyed out from
//                         under a running handler thread.
// 10/25/2026 -- Joe R. -- Close the background-task pool first, and sweep
//                         again for threads started while we were joining.
// 10/27/2026 -- Joe R. -- The pool is closed by closeThreadPool(), which also
//                         interrupts its persistent workers' tasks; they are
//                         joined once the map's threads are interrupted too,
//                         and the map is swept again after that join. A pool
//                         with no worker is closed before the async host's
//                         shutdown, which would wait for its queue for good.
//                         Interruption is held off until the last member is
//                         destroyed, not only through this body.
app::~app() {
  // Not interruptible: an interrupt pending on the thread destroying the app would otherwise be
  // thrown in a join below and dropped by its catch, and that thread left running into a freed
  // app. Nor while the members go, after this body: one of their destructors reaching an
  // interruption point (the state tree in _data joining a handler thread, a user object there or
  // in a slot that joins one) would have it thrown out of a destructor, which is std::terminate.
  // The hold is a member destroyed last (app.h), so the interrupt is still pending for the caller
  // once the app is gone.
  _teardownHold.emplace();

  // The slots whose threads use the app (slot<T>, T::app_stop) stop before anything else, while
  // all of the app is whole: a data store's load decoding waits until it is done, and the rest
  // write nothing more. Their slots are destroyed one by one with the members, which otherwise a
  // load still running would read as they went.
  stopSlots();

  // The exec pool first (S1.7, td 4.17): every group's owner has destroyed its groups by now, so no
  // pump_all runs, and its workers stop before the async host shuts down and the background pool,
  // which their groups' kernels ran on, closes.
  assert(cvc::state_exec::detail::live_groups(*this) == 0 && "an exec_group outlived its app");
  _execPoolBuilt.store(nullptr, std::memory_order_release); // trySubmitKernel reads it no more
  _execPool.reset();

  // Async calls next: their kernels run on the background pool and post to the exec scheduler,
  // so cancel them and wait for their kernels while both are still here (the pool is still open).
  // A pool with no worker (none could be created) would never run a kernel still queued, and the
  // wait would be for good: it is closed first then, which drops those kernels and ends their
  // calls. (With no worker, it has no running task to interrupt either.)
  std::vector<thread_ptr> poolWorkers;
  bool poolClosed = false;
  if (_execAsyncHost) {
    bool noWorker = false;
    {
      boost::mutex::scoped_lock lock(_threadPoolMutex);
      noWorker = poolHasNoWorkerLocked(lock);
    }
    if (noWorker) {
      poolWorkers = closeThreadPool();
      poolClosed = true;
    }
    _execAsyncHost->shutdown();
  }

  // The background pool next: nothing queued starts any more (a pooled thread winding down would
  // otherwise start the next task after the snapshot below, and that task would run on into a
  // destroyed app), a task submitted from here on is dropped unrun, and running anonymous tasks
  // are interrupted. The dropped tasks are destroyed outside the pool's lock, in case their
  // captures call back in. The workers are joined below, once the threads in _threads have been
  // interrupted as well. (Keyed pool tasks have threads of their own in _threads.)
  if (!poolClosed)
    poolWorkers = closeThreadPool();
  // background_cpu as the background pool (trySubmitKernel): its workers are joined with them.
  {
    std::vector<thread_ptr> cpuWorkers = closeCpuKernelPool();
    try {
      poolWorkers.insert(poolWorkers.end(), cpuWorkers.begin(), cpuWorkers.end());
    } catch (...) {
      joinPoolWorkers(cpuWorkers); // out of memory: joined now instead
    }
  }

  // Take the map and clear it under the lock, then join without it: a worker
  // winding down takes _threadsMutex itself, so joining while holding it
  // deadlocks.  Repeat while joining turned up more -- a keyed pool thread
  // that had already taken its successor when we stopped the pool registers
  // that one after our snapshot, as may any app thread that starts another --
  // bounded, so a thread that keeps spawning cannot hold the app hostage.
  for (int sweep = 0; sweep < 8; ++sweep) {
    thread_map remaining;
    {
      boost::mutex::scoped_lock lock(_threadsMutex);
      remaining.swap(_threads);
    }

    // Interrupt everything first, then join -- many algorithms have
    // interruption checkpoints, so this is far quicker than serial joins.
    BOOST_FOREACH (thread_map::value_type &val, remaining) {
      if (!val.second)
        continue;
      try {
        val.second->interrupt();
      } catch (...) {
      }
    }

    // The pool's workers are joined only now, with the first sweep's threads interrupted beside
    // their tasks: a pool task waiting, uninterruptibly, on something one of those threads holds
    // gets it once that thread stops, instead of holding ~app for its 5 s and then outliving it.
    // A worker may register a thread while we join it (a keyed task it took before the pool
    // closed, or one its task starts), after this sweep's snapshot: the next sweep takes the map
    // again even when this one was empty.
    const bool joinedPool = !poolWorkers.empty();
    if (joinedPool) {
      joinPoolWorkers(poolWorkers);
      poolWorkers.clear();
    }
    if (remaining.empty()) {
      if (joinedPool)
        continue;
      break;
    }

    BOOST_FOREACH (thread_map::value_type &val, remaining) {
      if (!val.second)
        continue;
      try {
        if (val.second->joinable())
          val.second->try_join_for(boost::chrono::seconds(5));
      } catch (...) {
      }
    }
  }
  // Group 0 (S2b) goes with the members: its scheduler closes its router handle first thing, after
  // the async host (declared after it) and before group 0's state, whose router and directory
  // outlive it. By then every group, the pool, the hosts and the app's threads are gone, so nothing
  // posts to it after the close; a post through the closed handle would be refused.
}

data_map app::data() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataMutex);
  // Return a copy of the datamap.  Objects in the datamap
  // should be copyable without incuring much overhead, like
  // for instance objects that use a copy-on-write pattern for
  // large arrays internal to an object.
  return _data;
}

boost::any app::data(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataMutex);
  if (_data.find(key) != _data.end())
    return _data[key];
  return boost::any();
}

void app::data(const std::string &key, const boost::any &value) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_dataMutex);
    if (value.empty())
      _data.erase(key);    // remove if empty
    else if (!key.empty()) // don't allow empty keys
      _data[key] = value;
  }
  dataChanged(key);
}

void app::data(const data_map &map) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_dataMutex);
    _data = map;
    // erase empty data
    std::list<std::string> emptyProps;
    BOOST_FOREACH (data_map::value_type val, _data)
      if (val.first.empty() || val.second.empty())
        emptyProps.push_back(val.first);
    BOOST_FOREACH (std::string key, emptyProps)
      _data.erase(key);
  }
  dataChanged("all");
}

std::string app::dataTypeName(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataMutex);
  std::string retval;
  if (_data.find(key) != _data.end()) {
    std::string rawname = _data[key].type().name();
    if (_dataTypeNames.find(rawname) != _dataTypeNames.end())
      retval = _dataTypeNames[rawname];
    else
      retval = rawname;
  }

  return retval;
}

std::string app::dataTypeName(const boost::any &d) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataMutex);
  std::string retval;
  std::string rawname = d.type().name();
  if (_dataTypeNames.find(rawname) != _dataTypeNames.end())
    retval = _dataTypeNames[rawname];
  else
    retval = rawname;
  return retval;
}

data_type app::dataType(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataMutex);
  data_type retval = Undefined;
  if (_data.find(key) != _data.end()) {
    std::string rawname = _data[key].type().name();
    if (_dataTypeEnum.find(rawname) != _dataTypeEnum.end())
      retval = _dataTypeEnum[rawname];
  }
  return retval;
}

std::vector<std::string> app::listify(const std::string &keylist) {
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
  return keys;
}

std::string app::listify(const std::vector<std::string> &keys) {
  using namespace std;
  using namespace boost;
  using namespace boost::algorithm;
  string separators = properties("system.list_separators");
  if (separators.empty())
    separators = ",";
  separators.resize(1); // just use the first char
  vector<string> localKeys = keys;
  BOOST_FOREACH (string &key, localKeys)
    trim(key);
  string listkey = join(localKeys, separators);
  return listkey;
}

data_reader_collection app::dataReaders() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataReadersMutex);
  return _dataReaders;
}

void app::dataReaders(const data_reader_collection &dlc) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataReadersMutex);
  _dataReaders = dlc;
}

data_reader app::dataReader(data_reader_collection::size_type idx) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataReadersMutex);
  return _dataReaders[idx];
}

void app::dataReader(const data_reader &dl) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataReadersMutex);
  _dataReaders.push_back(dl);
}

bool app::readData(const std::string &path) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_dataReadersMutex);
  BOOST_FOREACH (data_reader dl, _dataReaders)
    if (dl(path))
      return true;
  return false;
}

property_map app::properties() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_propertiesMutex);
  return _properties;
}

std::string app::properties(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_propertiesMutex);
  if (_properties.find(key) != _properties.end())
    return _properties[key];
  return std::string();
}

void app::properties(const std::string &key, const std::string &val) {
  boost::this_thread::interruption_point();
  bool propChanged = true;
  {
    boost::mutex::scoped_lock lock(_propertiesMutex);
    if (val.empty()) // remove if empty
      _properties.erase(key);
    else if (_properties[key] == val) // if no change, no signal
      propChanged = false;
    else if (!key.empty()) // don't allow empty keys
      _properties[key] = val;
  }
  if (propChanged)
    propertiesChanged(key);
}

void app::properties(const property_map &map) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_propertiesMutex);
    _properties = map;
    // erase empty properties
    std::list<std::string> emptyProps;
    BOOST_FOREACH (property_map::value_type val, _properties)
      if (val.first.empty() || val.second.empty())
        emptyProps.push_back(val.first);
    BOOST_FOREACH (std::string key, emptyProps)
      _properties.erase(key);
  }
  propertiesChanged("all");
}

void app::addProperties(const property_map &map) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_propertiesMutex);
    BOOST_FOREACH (property_map::value_type val, map)
      if (!val.first.empty() && !val.second.empty())
        _properties[val.first] = val.second;
  }
  propertiesChanged("all");
}

bool app::hasProperty(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_propertiesMutex);
  if (_properties.find(key) != _properties.end())
    return true;
  return false;
}

std::vector<std::string> app::listProperty(const std::string &key, bool uniqueElements) {
  using namespace std;
  using namespace boost;
  using namespace boost::algorithm;

  vector<string> vals;

  // arand, 4-21-2011
  // fix for handling the case where the list is empty
  if (!hasProperty(key)) {
    return vals;
  }

  string valstring = properties(key);
  string separators = properties("system.list_separators");
  if (separators.empty())
    separators = ",";
  split(vals, valstring, is_any_of(separators));
  BOOST_FOREACH (string &val, vals)
    trim(val);
  if (uniqueElements) {
    set<string> vals_set;
    copy(vals.begin(), vals.end(), inserter(vals_set, vals_set.begin()));
    vals.resize(vals_set.size());
    copy(vals_set.begin(), vals_set.end(), vals.begin());
  }
  return vals;
}

// arand, 5-3-2011: two new functions for managing property lists below
void app::listPropertyAppend(const std::string &key, const std::string &val) {
  std::vector<std::string> listProp = listProperty(key, true);
  // string thumbGeoNames1;

  for (int i = 0; i < listProp.size(); i++) {
    if (val.compare(listProp[i]) == 0) {
      // its already in the list... just return
      return;
    }
  }
  listProp.push_back(val);
  properties(key, listify(listProp));
}

void app::listPropertyRemove(const std::string &key, const std::string &val) {
  std::vector<std::string> listProp = listProperty(key, true);
  // string thumbGeoNames1;

  bool found = false;
  for (int i = 0; i < listProp.size(); i++) {
    if (val.compare(listProp[i]) == 0) {
      listProp.erase(listProp.begin() + i);
      // only erase one copy of this value...
      found = true;
      break;
    }
  }
  if (found) {
    properties(key, listify(listProp));
  }
}

// 01/12/2014 -- transfix -- Creation.
// 01/17/2014 -- transfix -- using TIME_UTC_
void app::sleep(double ms) {
  thread_info ti(*this, BOOST_CURRENT_FUNCTION);
  boost::xtime xt;
  boost::xtime_get(&xt, boost::TIME_UTC_);
  xt.nsec += uint64(ms * std::pow(10.0, 6.0));
  boost::thread::sleep(xt);
}

// 12/16/2011 -- transfix -- Creation.
void app::propertyTreeTraverse(const boost::property_tree::ptree &pt,
                               const std::string &parentkey) {
  using namespace boost;
  using boost::property_tree::ptree;

  std::vector<std::string> filesToRead;

  BOOST_FOREACH (const ptree::value_type &v, pt) {
    std::string childkey = v.first;
    std::string fullkey = parentkey.empty() ? childkey : parentkey + "." + childkey;

    properties(fullkey, v.second.get_value<std::string>());
    propertyTreeTraverse(v.second, fullkey);
  }
}

// 12/16/2011 -- transfix -- Creation.
void app::readPropertyMap(const std::string &path) {
  using namespace boost;
  using boost::property_tree::ptree;
  ptree pt;
#ifndef CVC_APP_XML_PROPERTY_MAP
  read_info(path, pt);
#else
  read_xml(path, pt);
#endif
  propertyTreeTraverse(pt);
}

// 12/16/2011 -- transfix -- Creation.
void app::writePropertyMap(const std::string &path) {
  using boost::property_tree::ptree;
  ptree pt;
  property_map localmap = properties();
  BOOST_FOREACH (const property_map::value_type &v, localmap)
    pt.put(v.first, v.second);
#ifndef CVC_APP_XML_PROPERTY_MAP
  write_info(path, pt);
#else
  write_xml(path, pt);
#endif
}

thread_map app::threads() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_threadsMutex);
  return _threads;
}

thread_ptr app::threads(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_threadsMutex);
  if (_threads.find(key) != _threads.end())
    return _threads[key];
  return thread_ptr();
}

// 01/13/2014 -- Joe R. -- interrupting the currently running thread with this key
void app::threads(const std::string &key, const thread_ptr &val) {
  boost::this_thread::interruption_point();

  if (hasThread(key)) {
    thread_ptr tptr = threads(key);
    // Check if tptr is valid - it may have been removed by another thread
    // between hasThread() and threads() calls (race condition)
    if (tptr) {
      tptr->interrupt();
      // JOIN, not just interrupt. Replacing (or erasing) the entry below drops
      // the last shared_ptr to this boost::thread, and ~thread() DETACHES a
      // joinable thread rather than stopping it. The detached thread keeps
      // running while no longer appearing in _threads -- and a state_object
      // handler thread holds a pointer to its object, so ~state_object() can no
      // longer find it to join and the object is freed underneath it. That is a
      // use-after-free, and it surfaces later as heap corruption far from here.
      // interrupt() alone does not close the window: it only raises at the next
      // interruption point, which may be many instructions away or never.
      //
      // Never self-join -- a thread reassigning its own key would deadlock --
      // and bound the wait so a wedged handler degrades to the old behaviour
      // instead of hanging the process.
      if (tptr->joinable() && tptr->get_id() != boost::this_thread::get_id()) {
        if (!tptr->timed_join(boost::posix_time::milliseconds(5000)))
          log(5, str(boost::format("app::threads(): thread %s did not stop in 5s; "
                                   "replacing its entry while it still runs") %
                     key));
      }
    }
  }

  {
    boost::mutex::scoped_lock lock(_threadsMutex);
    if (!val)
      _threads.erase(key);
    else
      _threads[key] = val;
    updateThreadKeys();
  }

  threadsChanged(key);
}

// 01/13/2014 -- Joe R. -- interrupting all the threads in the map
void app::threads(const thread_map &map) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadsMutex);

    BOOST_FOREACH (thread_map::value_type t, _threads)
      if (t.second)
        t.second->interrupt();

    _threads = map;
    _threadProgress.clear();
    updateThreadKeys();
  }
  threadsChanged("all");
}

bool app::hasThread(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_threadsMutex);
  if (_threads.find(key) != _threads.end())
    return true;
  return false;
}

double app::threadProgress(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_threadsMutex);

  // For keyed threads, check the persistent progress map first
  // This allows querying progress even after the thread has exited
  if (!key.empty()) {
    if (_threadProgressByKey.find(key) != _threadProgressByKey.end())
      return _threadProgressByKey[key];
  }

  // Fall back to thread ID lookup for current thread or legacy behavior
  boost::thread::id tid;
  if (key.empty())
    tid = boost::this_thread::get_id();
  else if (_threads.find(key) != _threads.end() && _threads[key])
    tid = _threads[key]->get_id();
  else
    return 0.0;

  return _threadProgress[tid];
}

void app::threadProgress(double progress) { threadProgress(std::string(), progress); }

void app::threadProgress(const std::string &key, double progress) {
  boost::this_thread::interruption_point();

  // clamp progress to [0.0,1.0]
  progress = progress < 0.0 ? 0.0 : progress > 1.0 ? 1.0 : progress;

  bool changed = false;
  {
    boost::mutex::scoped_lock lock(_threadsMutex);
    boost::thread::id tid;

    if (key.empty()) {
      tid = boost::this_thread::get_id();
      changed = true;
    } else if (_threads.find(key) != _threads.end() && _threads[key]) {
      tid = _threads[key]->get_id();
      changed = true;
      // Also store in the persistent key-based map
      _threadProgressByKey[key] = progress;
    }

    if (changed)
      _threadProgress[tid] = progress;
  }

  if (changed)
    threadsChanged(key);
}

void app::finishThreadProgress(const std::string &key) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadsMutex);

    boost::thread::id tid;
    std::string threadKey = key;

    if (key.empty()) {
      // No key provided - use current thread ID to find the key
      tid = boost::this_thread::get_id();

      // Look up the key from thread ID
      if (_threadKeys.find(tid) != _threadKeys.end())
        threadKey = _threadKeys[tid];
    } else if (_threads.find(key) != _threads.end() && _threads[key]) {
      tid = _threads[key]->get_id();
    } else {
      // Thread not found - nothing to clean up
      return;
    }

    // Store 100% in the persistent key-based map
    if (!threadKey.empty())
      _threadProgressByKey[threadKey] = 1.0;

    // NOTE: do *not* erase _threads[threadKey] here.  This runs from
    // ~thread_feedback, i.e. from inside the worker, which has not exited
    // yet -- its own ~thread_info and boost's thread epilogue still come
    // after us, and both dereference this app.  Erasing drops the last
    // shared_ptr to a live boost::thread, and ~boost::thread() detaches it,
    // after which nothing can ever join it.  Every consumer that discovers
    // work by scanning _threads (app::wait_for_threads(),
    // state_object::waitForHandlers(), ~state_object()) would then skip the
    // thread and let the app die underneath it.  Reaping belongs to the
    // thread's owner: startThread() joins and replaces a finished same-key
    // entry, ~state_object() removes the handler keys it has joined, and
    // ~app() sweeps whatever is left.
    // 09/02/2026 -- Joe R. -- was erasing a still-running thread here; root
    //                         cause of the intermittent SEGFAULT in
    //                         StateObjectFixture.StateObjectMixedInstanceThreading.

    // Clean up by thread ID.  These are keyed by thread::id and get rebuilt
    // from _threads by updateThreadKeys(), so they can go now.
    _threadKeys.erase(tid);
    _threadProgress.erase(tid);
    _threadInfo.erase(tid);
  }
  threadsChanged(key);
}

std::string app::threadKey() {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadsMutex);
    if (_threadKeys.find(boost::this_thread::get_id()) != _threadKeys.end())
      return _threadKeys[boost::this_thread::get_id()];
    else
      return std::string("unknown");
  }
}

void app::removeThread(const std::string &key) { threads(key, thread_ptr()); }

// The first of hint, hint0, hint1, ... that names no tracked thread.  (Queued
// pooled jobs need no key held for them: an anonymous one has no key, and a
// keyed one runs under its caller's.)
// 10/25/2026 -- Joe R. -- One lock for the whole search.
std::string app::uniqueThreadKey(const std::string &hint) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_threadsMutex);
  const std::string h = hint.empty() ? "thread" : hint;
  std::string key = h;
  unsigned int i = 0;
  while (_threads.count(key))
    key = h + boost::lexical_cast<std::string>(i++);
  return key;
}

void app::threadInfo(const std::string &key, const std::string &infostr) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadsMutex);

    boost::thread::id tid;
    if (key.empty())
      tid = boost::this_thread::get_id();
    else if (_threads.find(key) != _threads.end() && _threads[key]) {
      tid = _threads[key]->get_id();
      // Also store in persistent map by key
      _threadInfoByKey[key] = infostr;
    } else {
      // Thread may have already exited, just update persistent map
      if (!key.empty())
        _threadInfoByKey[key] = infostr;
      return;
    }

    _threadInfo[tid] = infostr;
  }
  threadsChanged(key);
}

std::string app::threadInfo(const std::string &key) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadsMutex);

    // For keyed threads, check the persistent info map first
    // This allows querying status even after the thread has exited
    if (!key.empty()) {
      if (_threadInfoByKey.find(key) != _threadInfoByKey.end())
        return _threadInfoByKey[key];
    }

    // Fall back to thread ID lookup for current thread or legacy behavior
    boost::thread::id tid;
    if (key.empty())
      tid = boost::this_thread::get_id();
    else if (_threads.find(key) != _threads.end() && _threads[key])
      tid = _threads[key]->get_id();
    else
      return std::string();

    return _threadInfo[tid];
  }
}

// TODO: write a version of log that returns a stream to use with
// stream operators.
//  09/09/2011 -- Joe R. -- Removing references to cvcapp because it will crash
//                          if you try to use them in ~App.
void app::log(unsigned int verbosity_level, const std::string &buf, bool append_newline) {
#ifdef USING_LOG4CPLUS_DEFAULT
  static log4cplus::Logger logger = log4cplus::Logger::getInstance("cvc.app.log");
  std::string msg = buf;
  // Remove trailing newline if present and append_newline is false
  if (!append_newline && !msg.empty() && msg[msg.length() - 1] == '\n') {
    msg = msg.substr(0, msg.length() - 1);
  }
  if (verbosity_level == 0) { // || verbosity_level == 1) {
    LOG4CPLUS_ERROR(logger, msg);
  } else if (verbosity_level == 1) {
    LOG4CPLUS_WARN(logger, msg);
  } else if (verbosity_level == 2) {
    LOG4CPLUS_INFO(logger, msg);
  } else if (verbosity_level == 3) {
    LOG4CPLUS_DEBUG(logger, msg);
  } else {
    LOG4CPLUS_TRACE(logger, msg);
  }
#else
  using namespace std;
  using namespace boost;
  using namespace boost::algorithm;
  boost::mutex::scoped_lock lock(_logMutex);
  unsigned int log_verbosity =
      hasProperty("system.log_verbosity") ? properties<unsigned int>("system.log_verbosity") : 6;
  if (verbosity_level < log_verbosity) {
    string output_locs = properties("system.log_output");
    string log_prefix = properties("system.log_prefix");
    string log_postfix = properties("system.log_postfix");
    string output_string = log_prefix + buf + log_postfix;
    if (append_newline &&
        (output_string.empty() || output_string[output_string.length() - 1] != '\n')) {
      output_string += "\n";
    }

    vector<string> key_idents;
    split(key_idents, output_locs, is_any_of(","));
    BOOST_FOREACH (string loc, key_idents) {
      trim(loc);
      if (loc == "stdout") {
        cout << output_string;
        continue;
      } else if (loc == "stderr" || loc.empty()) {
        cerr << output_string;
        continue;
      }
      // check if loc is an std::string on the datamap
      bool isDataKey = false;
      std::vector<std::string> dataKeys = data<std::string>();
      BOOST_FOREACH (std::string key, dataKeys)
        if (loc == key) // if so, append buf to the log string
        {
          data(key, data<std::string>(key) + output_string);
          isDataKey = true;
          break;
        }

      // if it was a data key, we're done
      if (isDataKey)
        continue;

      // if nothing else, interpret as a filename
      ofstream outfile(loc.c_str(), ios_base::out | ios_base::app);
      outfile << output_string;
    }
  }
#endif
}

// This should only be called after we lock the threads mutex
//  07/29/2011 - Joe R. - handling thread info here too.
void app::updateThreadKeys() {
  using namespace std;

  _threadKeys.clear();

  set<boost::thread::id> infoIds;
  BOOST_FOREACH (thread_info_map::value_type val, _threadInfo)
    infoIds.insert(val.first);

  set<boost::thread::id> currentIds;
  BOOST_FOREACH (thread_map::value_type val, _threads) {
    thread_ptr ptr = val.second;
    if (ptr) {
      _threadKeys[ptr->get_id()] = val.first;

      // set the thread info to a default state if not already set
      if (_threadInfo[ptr->get_id()].empty())
        _threadInfo[ptr->get_id()] = "running";

      // Inside the null check: this used to sit outside it and would
      // dereference a null thread_ptr if one ever reached _threads --
      // threads(const thread_map&) copies its argument wholesale.
      currentIds.insert(ptr->get_id());
    }
  }

  // compute thread ids that need to be removed from the threadInfo map
  set<boost::thread::id> infoIdsToRemove;
  set_difference(infoIds.begin(), infoIds.end(), currentIds.begin(), currentIds.end(),
                 inserter(infoIdsToRemove, infoIdsToRemove.begin()));

  BOOST_FOREACH (boost::thread::id tid, infoIdsToRemove)
    _threadInfo.erase(tid);
}

mutex_ptr app::mutex(const std::string &name) {
  bool changed = false;
  mutex_ptr ptr;
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_mutexMapMutex);
    if (!_mutexMap[name].get<0>()) {
      _mutexMap[name].get<0>().reset(new boost::mutex);
      changed = true;
    }
    ptr = _mutexMap[name].get<0>();
  }

  if (changed)
    mutexesChanged(name);

  return ptr;
}

void app::mutexInfo(const std::string &name, const std::string &in) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_mutexMapMutex);
    _mutexMap[name].get<1>() = in;
  }
  mutexesChanged(name);
}

std::string app::mutexInfo(const std::string &name) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutexMapMutex);
  return _mutexMap[name].get<1>();
}

// -------------------------
// Thread Pool Implementation
// -------------------------
// 12/25/2025 -- Joe R. -- Creation.

cvc::thread_pool &app::computePool() {
  boost::mutex::scoped_lock lock(_computePoolMutex);
  if (!_computePool)
    _computePool.reset(new cvc::thread_pool()); // hardware_concurrency()-1 workers
  return *_computePool;
}

// Holds this app's drop reason on the calling thread while its pool destroys tasks unrun there,
// and then the one before (a dropped task's destructor may lead to other drops: the call it ends,
// a callback). Kept by the app, by thread: another app's drop on this thread is its own.
class app::PoolDropScope {
  app &_app;

public:
  PoolDropScope(app &a, const char *why) : _app(a) {
    std::lock_guard<std::mutex> lock(_app._poolDropMutex);
    _app._poolDrops.emplace_back(std::this_thread::get_id(), why);
  }
  ~PoolDropScope() {
    const std::thread::id self = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(_app._poolDropMutex);
    for (auto it = _app._poolDrops.end(); it != _app._poolDrops.begin();)
      if ((--it)->first == self) {
        _app._poolDrops.erase(it); // this thread's latest: scopes nest
        return;
      }
  }
  PoolDropScope(const PoolDropScope &) = delete;
  PoolDropScope &operator=(const PoolDropScope &) = delete;
};

const char *app::poolDropReason() const noexcept {
  const std::thread::id self = std::this_thread::get_id();
  std::lock_guard<std::mutex> lock(_poolDropMutex);
  for (auto it = _poolDrops.rbegin(); it != _poolDrops.rend(); ++it)
    if (it->first == self)
      return it->second;
  return kPoolStopped;
}

namespace {

// compute_async's pool task: the std::function's target itself, holding the job by value, so it
// costs one heap block on every standard library (a shared_ptr capture costs a block of its own
// under libstdc++, which keeps only a trivially copyable callable in std::function's buffer). If
// the pool destroys it unrun (it was submitted, or still queued, once ~app had stopped the pool;
// or it was left queued with no worker), on_error hears of it, with app::poolDropReason().
struct compute_job {
  app &owner;
  int n;
  std::function<void(int)> fn;
  std::function<void()> on_done;
  std::function<void(const std::string &)> on_error;
  bool armed = true; // still owes the job its run or its drop (a move or a copy takes that over)

  compute_job(app &a, int count, std::function<void(int)> f, std::function<void()> done,
              std::function<void(const std::string &)> err)
      : owner(a), n(count), fn(std::move(f)), on_done(std::move(done)), on_error(std::move(err)) {}
  compute_job(compute_job &&o) noexcept
      : owner(o.owner), n(o.n), fn(std::move(o.fn)), on_done(std::move(o.on_done)),
        on_error(std::move(o.on_error)), armed(std::exchange(o.armed, false)) {}
  // std::function needs a copy constructor. The pool never copies a task (it moves or swaps the
  // std::function, which hands over a target this large by pointer); a copy takes the job over as
  // a move does, so it runs, or reports its drop, once.
  compute_job(const compute_job &o) noexcept
      : compute_job(std::move(const_cast<compute_job &>(o))) {}
  compute_job &operator=(const compute_job &) = delete;
  compute_job &operator=(compute_job &&) = delete;

  ~compute_job() {
    if (!armed || !on_error)
      return;
    // Not interruptible, as thread_info and thread_feedback keep their books: this runs on the
    // thread that submitted the job, the one destroying the app, the one whose worker creation
    // failed or a trySubmitPooled caller that was deciding about its own task then, and an
    // interrupt pending there (a keyed thread ~app has interrupted, say) must stay pending, not be
    // thrown inside on_error and dropped by the catch below.
    boost::this_thread::disable_interruption keep_interrupt_pending;
    try {
      on_error(owner.poolDropReason());
    } catch (...) {
    }
  }

  void operator()() {
    if (!std::exchange(armed, false))
      return;
    // Without on_error, a throw goes to the pool (which logs it) and on_done is skipped.
    try {
      owner.computePool().parallel_for(n, fn);
    } catch (boost::thread_interrupted &) {
      if (on_error)
        on_error("interrupted");
      throw;
    } catch (const std::exception &e) {
      if (!on_error)
        throw;
      on_error(e.what());
      return;
    } catch (...) {
      if (!on_error)
        throw;
      on_error("unknown error");
      return;
    }
    if (on_done)
      on_done();
  }
};

} // namespace

void app::compute_async(int n, std::function<void(int)> fn, std::function<void()> on_done,
                        thread_priority priority) {
  compute_async(n, std::move(fn), std::move(on_done), nullptr, priority);
}

void app::compute_async(int n, std::function<void(int)> fn, std::function<void()> on_done,
                        std::function<void(const std::string &)> on_error,
                        thread_priority priority) {
  // A background pool worker owns the blocking parallel_for; the caller doesn't wait for it (only,
  // while the pool has no worker yet, for the worker creations under way: trySubmitPooled). The
  // job holds fn/on_done by value, so a result accumulator they close over outlives this call.
  // Only a job with on_error hears of a drop: one without waits in the queue, should the pool be
  // left with no worker, rather than be dropped without a word (its caller may wait for on_done:
  // a threaded tf overlay task did).
  const bool reports_drop = static_cast<bool>(on_error);
  std::function<void()> job(
      compute_job(*this, n, std::move(fn), std::move(on_done), std::move(on_error)));
  // Queued, or dropped (the pool has stopped: on_error, if any, has heard of it).
  if (submitPooledHandingBack(job, priority, /*dropIfNoWorker=*/reports_drop) !=
      PoolSubmit::no_worker)
    return;
  // No worker could be started for it, and the pool has none: as when compute_async started a
  // thread per job and that failed, the caller hears of it by an exception (a threaded tf
  // overlay task then carries on cooperatively) rather than the job waiting for a later
  // submission to start a worker. The callbacks are released without being called, with
  // interruption held off, as the pool destroys every task.
  boost::this_thread::disable_interruption keep_interrupt_pending;
  if (compute_job *handed_back = job.target<compute_job>())
    handed_back->armed = false;
  job = nullptr;
  boost::throw_exception(boost::thread_resource_error(
      static_cast<int>(boost::system::errc::resource_unavailable_try_again),
      "cvc::app::compute_async: no background worker could be started"));
}

cvc::world_clock &app::world_clock() {
  boost::mutex::scoped_lock lock(_worldBasesMutex);
  if (!_worldClock)
    _worldClock.reset(new cvc::world_clock()); // default 120 Hz, live mode
  return *_worldClock;
}

cvc::world_units &app::world_units() {
  boost::mutex::scoped_lock lock(_worldBasesMutex);
  if (!_worldUnits)
    _worldUnits.reset(new cvc::world_units()); // default SI, 1 metre per world unit
  return *_worldUnits;
}

namespace {

// The text of the setting at `path` under `root`, or "" when it isn't set.
std::string setting_text(cvc::state &root, const char *path) {
  const cvc::state *node = root.findDescendant(path);
  return node ? const_cast<cvc::state *>(node)->value() : std::string();
}

// CVC_EXEC_THREADS (td 4.13, S1.6): overrides the tree's state_exec.threads, for the pool's size
// and the lock mode's auto alike, so whole suites run threaded unchanged (AR-1). Read where the
// pool or the lock manager is built (once per app), so nothing of it is kept.
std::optional<std::string> exec_threads_knob() {
  const char *e = std::getenv("CVC_EXEC_THREADS");
  return e ? std::optional<std::string>(e) : std::nullopt;
}

// The long-step monitor's line for group 0 (S2a.7, S2-Q11), logged through the app at level 2.
// The monitor calls it inside a pump, so interruption is held off (log() reaches interruption
// points), and a throw (a log target that fails) is dropped.
void log_long_step(cvc::app &app, const std::string &native, double seconds) {
  boost::this_thread::disable_interruption keep_interrupt_pending;
  try {
    app.log(2,
            str(boost::format("long step: %s took %.1f ms (group 0)") % native % (seconds * 1e3)));
  } catch (...) {
  }
}

// state_exec.threads: CVC_EXEC_THREADS when set, else the tree's.
std::string exec_threads_text(cvc::state &root) {
  if (const std::optional<std::string> knob = exec_threads_knob())
    return *knob;
  return setting_text(root, "state_exec.threads");
}

// Whether state_exec.threads asks for worker threads (docs/STATE_EXEC_THREADED.md 4.1, 4.13): a
// whole number above 0, or auto (hardware_concurrency() - 1 workers). Unset, or anything else: 0.
bool exec_threads_above_zero(cvc::state &root) {
  const std::string v = exec_threads_text(root);
  if (v == "auto")
    return std::thread::hardware_concurrency() > 1;
  char *end = nullptr;
  const long long n = v.empty() ? 0 : std::strtoll(v.c_str(), &end, 10);
  return !v.empty() && end == v.c_str() + v.size() && n > 0;
}

// The app lock manager's mode (docs/STATE_EXEC_LOCKS.md 8.3, 14.2 Q4): state_exec.locks.threading
// single or shared as it says; auto (the default) is shared when the build has threads and either
// state_exec.threads is above 0 or a threaded host (pycvc) announced itself to this app
// (`threaded_host`), else single. `pool_threads`: this app's exec_pool(opts) asked for workers
// before the manager was made (S1-Q1), which counts as threads above 0, for this app only. An
// unknown value is auto, and sets *unknown.
cvc::state_exec::lock_threading lock_threading_from_state(cvc::state &root, bool *unknown,
                                                          bool pool_threads, bool threaded_host) {
  namespace se = cvc::state_exec;
  *unknown = false;
  const std::string v = setting_text(root, "state_exec.locks.threading");
  if (v == "single")
    return se::lock_threading::single;
  if (v == "shared")
    return se::lock_threading::shared;
  if (!v.empty() && v != "auto")
    *unknown = true;
  return se::threads_compiled_in && (pool_threads || exec_threads_above_zero(root) || threaded_host)
             ? se::lock_threading::shared
             : se::lock_threading::single;
}

// `app`'s lock manager, made now in the mode the tree (and `pool_threads`, and a threaded host's
// note) says; `note` gets the warning for an unknown state_exec.locks.threading.
std::shared_ptr<cvc::state_exec::lock_manager>
new_app_lock_manager(cvc::app &app, bool pool_threads, std::string &note) {
  cvc::state &root = app.root();
  bool unknown = false;
  cvc::state_exec::lock_manager::options opts;
  opts.threading = lock_threading_from_state(root, &unknown, pool_threads,
                                             cvc::state_exec::detail::threaded_host_noted(app));
  if (unknown)
    note = "state_exec.locks.threading: unknown value '" +
           setting_text(root, "state_exec.locks.threading") +
           "' (auto, single or shared); using auto";
  return std::make_shared<cvc::state_exec::lock_manager>(opts);
}

// The pool's options from the tree (td 4.13): state_exec.threads (CVC_EXEC_THREADS first; a whole
// number or auto), state_exec.cpu_set (performance or all), state_exec.deterministic,
// state_exec.groups.priority_weights (S2c.3) and state_exec.worker_class (S2c.4: background,
// utility or normal). An unknown value is noted and the default used.
cvc::pool_options pool_options_from_state(cvc::state &root,
                                          std::vector<std::pair<unsigned, std::string>> &notes) {
  namespace se = cvc::state_exec;
  cvc::pool_options o;
  const std::optional<std::string> knob = exec_threads_knob();
  const std::string threads =
      knob ? *knob : se::detail::setting_value(root, "state_exec.threads").value_or("");
  if (threads == "auto") {
    o.threads = cvc::pool_options::auto_threads;
  } else if (!threads.empty()) {
    char *end = nullptr;
    const long long n = std::strtoll(threads.c_str(), &end, 10);
    if (end == threads.c_str() + threads.size() && n >= 0 && n < 4096)
      o.threads = static_cast<unsigned>(n);
    else
      notes.emplace_back(1, "state_exec.threads: unknown value '" + threads +
                                "' (a whole number or auto); using 0");
  }
  const std::string cpus = se::detail::setting_value(root, "state_exec.cpu_set").value_or("");
  if (cpus == "all")
    o.placement = cvc::cpu_set::all;
  else if (!cpus.empty() && cpus != "performance")
    notes.emplace_back(1, "state_exec.cpu_set: unknown value '" + cpus +
                              "' (performance or all); using performance");
  const std::string det = se::detail::setting_value(root, "state_exec.deterministic").value_or("");
  if (det == "true" || det == "1" || det == "on" || det == "yes")
    o.deterministic = true;
  else if (!det.empty() && det != "false" && det != "0" && det != "off" && det != "no")
    notes.emplace_back(1, "state_exec.deterministic: unknown value '" + det +
                              "' (true or false); using false");
  const std::string weights =
      se::detail::setting_value(root, "state_exec.groups.priority_weights").value_or("");
  if (weights == "true" || weights == "1" || weights == "on" || weights == "yes")
    o.priority_weights = true;
  else if (!weights.empty() && weights != "false" && weights != "0" && weights != "off" &&
           weights != "no")
    notes.emplace_back(1, "state_exec.groups.priority_weights: unknown value '" + weights +
                              "' (true or false); using false");
  const std::string cls = se::detail::setting_value(root, "state_exec.worker_class").value_or("");
  if (cls == "background")
    o.worker_class = thread_class::background;
  else if (cls == "utility")
    o.worker_class = thread_class::utility;
  else if (!cls.empty() && cls != "normal")
    notes.emplace_back(1, "state_exec.worker_class: unknown value '" + cls +
                              "' (background, utility or normal); using normal");
  return o;
}

} // namespace

cvc::state_exec::async_scheduler &app::exec_scheduler() {
  cvc::state_exec::async_scheduler *sched = nullptr;
  // What building the scheduler has to log, and the process class to apply: both done once the
  // scheduler's mutex is released.
  std::vector<std::pair<unsigned int, std::string>> notes;
  std::optional<thread_class> process_class;
  std::string process_class_name;
  // The build reads the tree and logs, and both are interruption points: a thread whose
  // interruption is pending (a pool worker at app shutdown) still builds the scheduler whole, its
  // settings read, its class applied and its notes logged. Only a call that builds pays for it.
  std::optional<boost::this_thread::disable_interruption> keep_interrupt_pending;
  {
    boost::mutex::scoped_lock lock(_execSchedulerMutex);
    if (!_execScheduler) {
      keep_interrupt_pending.emplace();
      // The policy is fixed now (docs/STATE_EXEC_LOCKS.md 7.3): state_exec.policy, else
      // round_robin, today's. An unknown value is logged, and round_robin used.
      bool unknown = false;
      const cvc::state_exec::scheduling_policy policy = cvc::state_exec::policy_from_state(
          root(), cvc::state_exec::scheduling_policy::round_robin, &unknown);
      if (unknown)
        notes.emplace_back(1, "state_exec.policy: unknown value '" +
                                  setting_text(root(), "state_exec.policy") +
                                  "' (round_robin, priority or priority_rr); using round_robin");
      // The app's lock manager, made first if no call has made it yet (its mode is chosen then),
      // so a manager that cannot be made leaves no scheduler half built.
      std::string threading_note;
      const std::shared_ptr<cvc::state_exec::lock_manager> locks =
          lock_manager_locked(threading_note);
      if (!threading_note.empty())
        notes.emplace_back(1, std::move(threading_note));
      _execScheduler.reset(new cvc::state_exec::async_scheduler(policy));
      // Group 0 (S1.7): its own cycle registry and math.random stream, which it binds whoever
      // drives it, and the pids every exec_group of this app draws from too.
      if (!_execGroup0)
        _execGroup0 = std::make_unique<exec_group0_state>();
      _execScheduler->set_cycle_registry(_execGroup0->registry.get());
      _execScheduler->set_random_stream(&_execGroup0->random);
      _execScheduler->set_pid_source(_execGroup0->pids);
      // Group 0 in the app's routing (S2b): the default home, "" (exec_router.h). The router's own
      // lock is a leaf, so registering under this mutex is safe.
      {
        cvc::state_exec::exec_router &router = _execGroup0->router_for(this);
        const cvc::state_exec::group_ref self =
            cvc::state_exec::group_ref::make(*_execScheduler, nullptr);
        _execScheduler->set_router(&router, self);
        router.register_prefix(self, std::string());
      }
      // The long-step monitor (S2a.7, S2-Q11) logs through the app. It is off unless the tree
      // sets state_exec.long_step_ms: group 0 is pumped on its host's thread, not by the pool.
      _execScheduler->set_long_step_sink([this](const std::string &native, double seconds) {
        log_long_step(*this, native, seconds);
      });
      // Wire it to this app's state root so state-watches (state-watch/on_change:)
      // resolve against the app tree. Processes are chrooted per-owner on submit.
      _execScheduler->set_watch_root(&root());
      // Read submitted scripts inside their processes, like pycvc's Exec (see host_parser_defaults
      // for why 1024 tokens a step). state_exec.defaults.parser.* on this tree overrides it.
      _execScheduler->set_parser_defaults(cvc::state_exec::async_scheduler::host_parser_defaults());
      // Deep-data work a slice per step too (host_data_defaults); state_exec.defaults.data.*
      // overrides it.
      _execScheduler->set_data_defaults(cvc::state_exec::async_scheduler::host_data_defaults());
      // Its with-lock table is the app's (docs/STATE_EXEC_LOCKS.md 8.4: an eager home). A shared
      // manager has homes on other threads (pycvc's Execs), and this scheduler may be pumped on
      // any thread: it attaches cross_thread then (8.3). A single one has every home on one thread.
      const bool shared = locks->threading() == cvc::state_exec::lock_threading::shared;
      _execScheduler->set_lock_manager(locks, cvc::state_exec::lock_attach{shared});
      // state_exec.process_class (7.6) is read once, here, and applied on this thread: no setting
      // exists at app start (gap G-19). On Linux the class reaches every thread that exists now
      // and every library worker started later.
      process_class_name = setting_text(root(), "state_exec.process_class");
      if (process_class_name == "background")
        process_class = thread_class::background;
      else if (process_class_name == "utility")
        process_class = thread_class::utility;
      else if (process_class_name == "normal")
        process_class = thread_class::normal;
      else if (!process_class_name.empty())
        notes.emplace_back(1, "state_exec.process_class: unknown value '" + process_class_name +
                                  "' (background, utility or normal); ignored");
    }
    sched = _execScheduler.get();
  }
  if (process_class) {
    if (set_process_class(*process_class))
      notes.emplace_back(2, "state_exec.process_class: the process is now " + process_class_name);
    else
      notes.emplace_back(1, "state_exec.process_class: the OS refused " + process_class_name +
                                " for the process (or one of its threads)");
  }
  for (const auto &[level, text] : notes)
    log(level, text);
  return *sched;
}

std::shared_ptr<cvc::state_exec::lock_manager> app::lock_manager_locked(std::string &note) {
  if (!_lockManagerNote.empty())
    note = std::exchange(_lockManagerNote, std::string());
  if (!_lockManager) {
    // The mode is chosen now and fixed (docs/STATE_EXEC_LOCKS.md 8.3). An unknown value is logged,
    // and auto used, as state_exec.policy's is.
    _lockManager = new_app_lock_manager(*this, false, note);
  }
  return _lockManager;
}

std::shared_ptr<cvc::state_exec::lock_manager> app::lock_manager_locked() {
  // Not logged here: log() is an interruption point and may fire data signals whose slots call
  // back into this app, under _execSchedulerMutex. The next public call logs it after unlocking.
  std::string note;
  std::shared_ptr<cvc::state_exec::lock_manager> mgr = lock_manager_locked(note);
  if (!note.empty())
    _lockManagerNote = std::move(note);
  return mgr;
}

std::shared_ptr<cvc::state_exec::lock_manager> app::lock_manager() {
  std::shared_ptr<cvc::state_exec::lock_manager> mgr;
  std::string note;
  // As in exec_scheduler(): the call that makes the manager reads the tree and may log, both
  // interruption points, so it holds interruption off and logs once the mutex is released.
  std::optional<boost::this_thread::disable_interruption> keep_interrupt_pending;
  {
    boost::mutex::scoped_lock lock(_execSchedulerMutex);
    if (!_lockManager)
      keep_interrupt_pending.emplace();
    mgr = lock_manager_locked(note);
  }
  if (!note.empty())
    log(1, note);
  return mgr;
}

cvc::state_exec::async_host &app::exec_async_host() {
  cvc::state_exec::async_scheduler &sched = exec_scheduler();
  boost::mutex::scoped_lock lock(_execSchedulerMutex);
  if (!_execAsyncHost)
    _execAsyncHost.reset(new cvc::state_exec::async_host(sched, this));
  return *_execAsyncHost;
}

cvc::exec_pool &app::exec_pool() {
  if (cvc::exec_pool *pool = exec_pool_probe())
    return *pool;
  // From the tree (td 4.13). A host's exec_pool(opts) racing this one wins or loses the build; the
  // loser's options are not applied (and logged), as for any later call.
  std::vector<std::pair<unsigned, std::string>> notes;
  pool_options opts;
  {
    boost::this_thread::disable_interruption keep_interrupt_pending;
    opts = pool_options_from_state(root(), notes);
  }
  for (const auto &[level, text] : notes)
    log(level, text);
  return exec_pool(opts);
}

cvc::exec_pool &app::exec_pool(const pool_options &opts) {
  std::vector<std::pair<unsigned, std::string>> notes;
  cvc::exec_pool *pool = nullptr;
  // As exec_scheduler(): the build reads the tree and makes the lock manager, with interruption
  // held off, and logs once the mutexes are released.
  std::optional<boost::this_thread::disable_interruption> keep_interrupt_pending;
  {
    boost::mutex::scoped_lock lock(_execPoolMutex);
    if (_execPool) {
      const pool_options &built = _execPool->options();
      if (built.threads != opts.threads || built.placement != opts.placement ||
          built.deterministic != opts.deterministic || built.inline_below != opts.inline_below ||
          built.priority_weights != opts.priority_weights ||
          built.worker_class != opts.worker_class) // S2c.3, S2c.4 (R2b N-5)
        notes.emplace_back(1, "exec_pool: built already, with " +
                                  std::to_string(_execPool->threads()) +
                                  " workers; the options given now are not applied");
    } else {
      keep_interrupt_pending.emplace();
      pool_options o = opts;
      if (o.threads > 0 && cvc::state_exec::threads_compiled_in) {
        // Workers pump only over a shared lock manager (S1-Q1). Asked for before anything made
        // the manager, it is made now, shared (this app only); a single one keeps every pump on
        // the caller.
        std::string note;
        std::shared_ptr<cvc::state_exec::lock_manager> mgr;
        {
          boost::mutex::scoped_lock sched_lock(_execSchedulerMutex);
          if (!_lockManager)
            _lockManager = new_app_lock_manager(*this, true, note);
          std::string pending;
          mgr = lock_manager_locked(pending);
          if (!pending.empty())
            notes.emplace_back(1, std::move(pending));
        }
        if (!note.empty())
          notes.emplace_back(1, std::move(note));
        if (mgr->threading() != cvc::state_exec::lock_threading::shared) {
          notes.emplace_back(1, "exec_pool: this app's lock manager is single "
                                "(state_exec.locks.threading); every group is pumped on the "
                                "calling thread");
          o.threads = 0;
        }
      }
      _execPool = std::make_unique<cvc::exec_pool>(o, this);
      _execPoolBuilt.store(_execPool.get(), std::memory_order_release); // trySubmitKernel's read
      for (std::string &text : _execPool->take_notes())
        notes.emplace_back(1, std::move(text));
    }
    pool = _execPool.get();
  }
  for (const auto &[level, text] : notes)
    log(level, text);
  return *pool;
}

cvc::state_exec::async_scheduler *app::exec_scheduler_probe() {
  boost::mutex::scoped_lock lock(_execSchedulerMutex);
  return _execScheduler.get();
}

cvc::exec_pool *app::exec_pool_probe() const {
  boost::mutex::scoped_lock lock(_execPoolMutex);
  return _execPool.get();
}

std::shared_ptr<std::atomic<int>> app::exec_pid_source() {
  boost::mutex::scoped_lock lock(_execSchedulerMutex);
  if (!_execGroup0)
    _execGroup0 = std::make_unique<exec_group0_state>();
  return _execGroup0->pids;
}

cvc::state_exec::exec_router &app::exec_router() {
  boost::mutex::scoped_lock lock(_execSchedulerMutex);
  if (!_execGroup0)
    _execGroup0 = std::make_unique<exec_group0_state>();
  return _execGroup0->router_for(this);
}

void app::exec_pump_frame() {
  namespace se = cvc::state_exec;
  // One frame (td 4.12, S1.7): a 0.1 s deadline from entry; group 0 on this thread first, as a
  // host-affinity group, and the frame groups in the same pump_all; then the generation moves.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  static constexpr se::pump_budget kFrame{200000, 0.1}; // Ariadne's per-pump budget
  struct advance {
    std::atomic<std::uint64_t> &generation;
    ~advance() { generation.fetch_add(1, std::memory_order_acq_rel); }
  } frame_done{_execPumpGeneration};
  std::vector<se::exec_group *> groups;
  {
    boost::mutex::scoped_lock lock(_execPoolMutex);
    groups = _frameGroups;
  }
  // Group 0 once it is built and something uses it, as Ariadne's scheduler_to_pump gates it (tf
  // overlay tasks and sliced tasks live there too): never built here.
  se::async_scheduler *group0 = nullptr;
  se::random_stream *group0_stream = nullptr;
  {
    boost::mutex::scoped_lock lock(_execSchedulerMutex);
    group0 = _execScheduler.get();
    if (_execGroup0)
      group0_stream = &_execGroup0->random;
  }
  // Or while anything posted to it waits (S2b, S2.md section 0 row 22): a router entry homed there,
  // a command (pool.kill_owner's), a message for a process to come. Read under its token, tried:
  // another thread may hold it (pycvc's ExecPool.run_all drains group 0 on its own thread,
  // pool.kill_owner drains it inline), and group 0 is then skipped this frame, never a throw.
  if (group0) {
    std::optional<se::async_scheduler::pump_owner_scope> token;
    try {
      token.emplace(*group0);
    } catch (const std::runtime_error &) {
      group0 = nullptr; // held by another thread: next frame
    }
    if (group0) {
      const se::scheduler_stats s = group0->get_stats();
      if (s.total_processes - s.terminated - s.killed - s.failed <= 0 &&
          !group0->has_pending_ingress())
        group0 = nullptr;
    }
  }
  // Deterministic mode (td 4.4) reaches group 0 as it does the frame groups: slices fixed in
  // steps, no deadline, and its stream seeded from a fixed name. The pool's flag when there is a
  // pool (built here when there are frame groups), else the tree's and CVC_EXEC_DETERMINISTIC.
  cvc::exec_pool *pool = groups.empty() ? exec_pool_probe() : &exec_pool();
  bool deterministic = false;
  if (pool) {
    deterministic = pool->deterministic();
  } else if (group0) {
    std::vector<std::pair<unsigned, std::string>> ignored;
    const char *knob = std::getenv("CVC_EXEC_DETERMINISTIC");
    deterministic = (knob && std::string(knob) == "1") ||
                    pool_options_from_state(root(), ignored).deterministic;
  }
  if (deterministic && group0_stream && !group0_stream->seeded && !group0_stream->seed) {
    std::uint64_t h = 14695981039346656037ull; // FNV-1a of "group0", as the pool seeds by name
    for (const char c : std::string("group0")) {
      h ^= static_cast<unsigned char>(c);
      h *= 1099511628211ull;
    }
    group0_stream->seed = h;
  }
  const auto pump_group0 = [group0, deadline, deterministic] {
    // The token, as a group's pump takes it; another thread's since the look above, group 0 is
    // skipped this frame (as above).
    std::optional<se::async_scheduler::pump_owner_scope> token;
    try {
      token.emplace(*group0);
    } catch (const std::runtime_error &) {
      return;
    }
    group0->drain_ingress();
    group0->wake_awaiting();
    if (deterministic) {
      group0->sync_run_steps(kFrame.steps, std::nullopt);
      return;
    }
    const double left = std::max(
        0.0, std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count());
    group0->sync_run_steps(kFrame.steps, std::min(kFrame.seconds, left));
  };
  if (groups.empty()) {
    if (group0)
      pump_group0();
    return;
  }
  pool->pump_all(groups, kFrame, deadline,
                 group0 ? std::function<void()>(pump_group0) : std::function<void()>());
}

std::uint64_t app::exec_pump_generation() const {
  return _execPumpGeneration.load(std::memory_order_acquire);
}

frame_group_handle app::register_frame_group(cvc::state_exec::exec_group &group) {
  boost::mutex::scoped_lock lock(_execPoolMutex);
  _frameGroups.push_back(&group);
  return frame_group_handle(*this, group);
}

void app::unregister_frame_group(cvc::state_exec::exec_group *group) noexcept {
  boost::mutex::scoped_lock lock(_execPoolMutex);
  const auto it = std::find(_frameGroups.begin(), _frameGroups.end(), group);
  if (it != _frameGroups.end())
    _frameGroups.erase(it);
}

frame_group_handle::frame_group_handle(frame_group_handle &&other) noexcept
    : _app(std::exchange(other._app, nullptr)), _group(std::exchange(other._group, nullptr)) {}

frame_group_handle &frame_group_handle::operator=(frame_group_handle &&other) noexcept {
  if (this != &other) {
    reset();
    _app = std::exchange(other._app, nullptr);
    _group = std::exchange(other._group, nullptr);
  }
  return *this;
}

frame_group_handle::~frame_group_handle() { reset(); }

void frame_group_handle::reset() noexcept {
  if (_app)
    _app->unregister_frame_group(_group);
  _app = nullptr;
  _group = nullptr;
}

void app::setThreadPoolSize(unsigned int size) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    _maxPoolSize = (size > 0) ? size : 1;
    // A larger pool may start queued tasks now: the worker that takes one wakes the next.
    tryStartWorker();
  }
  startRequestedWorkers();
}

unsigned int app::getThreadPoolSize() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_threadPoolMutex));
  return _maxPoolSize;
}

unsigned int app::getActiveThreadCount() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_threadPoolMutex));
  return _activeWorkers;
}

unsigned int app::getPendingThreadCount() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_threadPoolMutex));
  return static_cast<unsigned int>(_pendingTasks.size());
}

// ---------------------------------------------------------------------------
// The background task pool (startThreadPooled / submitPooled)
// ---------------------------------------------------------------------------
// One queue, ordered by priority and then by submission (FIFO within a priority), and at most
// _maxPoolSize tasks running at once (_activeWorkers). Anonymous tasks (submitPooled,
// startThreadPooled with wait=false) run on persistent worker threads (_poolWorkers, started on
// demand up to the pool size and kept until ~app). A keyed task (startThreadPooled with
// wait=true) still gets a thread of its own, registered under its key in threads() before it
// runs, which counts itself out of the pool when it ends.
//
// Locking: _threadPoolMutex guards the queue, the counts, the workers and the stop flag. It is
// never held while a task runs, while a thread is registered in threads() (_threadsMutex), or
// while anything logs, and it is only ever released by the RAII lock that took it. Nothing that
// can throw boost::thread_interrupted runs with interruption enabled while the pool's
// bookkeeping is half done: workers and registrations disable interruption, and only a task
// itself is interruptible. Workers are interrupted only under the mutex (see poolWorkerLoop),
// and are woken (a std::condition_variable_any) and created after it is released; a new worker
// takes no task until its creator has put it in _poolWorkers, where the interrupts go. Once ~app
// has stopped the pool, a task is dropped unrun: submitPooled returns false, and the queued
// ones are destroyed in closeThreadPool. A trySubmitPooled task left queued with no worker,
// running or being created, is dropped as well (takeUnstartableLocked). A dropped task reports
// the drop from its destructor, with poolDropReason() saying why.
//
// 10/26/2026 -- Joe R. -- Persistent workers instead of a boost::thread per task; FIFO within a
//                         priority; anonymous tasks out of the thread map. Fixes the stall and
//                         hang past the pool size (a double unlock of _threadPoolMutex after an
//                         interruption_point() throw in tryStartWorker).
// 10/27/2026 -- Joe R. -- A burst starts a worker per task up to the pool size at once; a
//                         keyed task with room starts on the caller even behind queued anonymous
//                         ones; interrupts ordered by the pool mutex; SRW-backed worker wakes.
// 10/27/2026 -- Joe R. -- A new worker waits at a gate until it is registered, so an interrupt
//                         reaches the first task it takes; submitPooled reports a drop.
// 10/27/2026 -- Joe R. -- The hand-back to compute_async waits for the worker creations under
//                         way: the job may rely on another call's, which can still fail.
// 10/27/2026 -- Joe R. -- startThreadPooled(wait=true) throws when its task's own thread can't
//                         be created; a keyed task started later and failing so is logged.
// 10/27/2026 -- Joe R. -- That drop is logged before its slot is freed: an idle pool has logged it.
// 10/27/2026 -- Joe R. -- A trySubmitPooled task left queued with no worker (a worker creation
//                         fails, as a keyed thread ends, say, and leaves none running or being
//                         created) is dropped, with kPoolNoWorker as poolDropReason(), instead of
//                         waiting for a later submission.
// 10/27/2026 -- Joe R. -- Not compute_async's job without on_error, which can't report it: it
//                         waits.
// 10/27/2026 -- Joe R. -- A trySubmitPooled call that starts a queued keyed task decides about its
//                         own task, as one relying on a creation does.

bool app::poolCanStartLocked() const {
  return !_poolStopping && !_pendingTasks.empty() && _activeWorkers < _maxPoolSize;
}

app::ThreadPoolTask app::takePoolTaskLocked() {
  // Swap the parts out of the top rather than moving: a moved-from std::function may keep its
  // callable (libc++ copies a small one), and this one must hold nothing once it is popped.
  ThreadPoolTask &top = const_cast<ThreadPoolTask &>(_pendingTasks.top());
  ThreadPoolTask task;
  task.key.swap(top.key);
  task.task.swap(top.task);
  task.priority = top.priority;
  task.keyed = top.keyed;
  task.seq = top.seq;
  _pendingTasks.pop(); // reorders by priority and seq, which the swap left alone
  ++_activeWorkers;
  return task;
}

void app::notifyPoolIdleLocked() {
  if (_activeWorkers == 0 && _pendingTasks.empty())
    _threadPoolIdle.notify_all();
}

bool app::submitPooled(std::function<void()> task, thread_priority priority) {
  if (!task)
    return true;
  ThreadPoolTask t;
  t.task.swap(task); // nothing of the callable stays in `task`
  t.priority = priority;
  if (enqueuePoolTask(t) == PoolSubmit::queued)
    return true;
  // Refused: `t` is destroyed unrun, here, with interruption held off, so that an interrupt
  // pending on this thread isn't thrown inside a destructor reporting the drop (and dropped).
  boost::this_thread::disable_interruption keep_interrupt_pending;
  PoolDropScope reason(*this, kPoolStopped);
  t.task = nullptr;
  return false;
}

app::PoolSubmit app::trySubmitPooled(std::function<void()> &task, thread_priority priority) {
  return submitPooledHandingBack(task, priority, /*dropIfNoWorker=*/true);
}

app::PoolSubmit app::submitPooledHandingBack(std::function<void()> &task, thread_priority priority,
                                             bool dropIfNoWorker) {
  if (!task)
    return PoolSubmit::queued;
  ThreadPoolTask t;
  t.task.swap(task); // nothing of the callable stays in `task`
  t.priority = priority;
  t.dropIfNoWorker = dropIfNoWorker;
  const PoolSubmit submitted = enqueuePoolTask(t, /*handBackIfNoWorker=*/true);
  if (submitted == PoolSubmit::no_worker) {
    t.task.swap(task); // handed back, unrun
  } else if (submitted == PoolSubmit::stopped) {
    // Destroyed unrun here, with interruption held off, as submitPooled does.
    boost::this_thread::disable_interruption keep_interrupt_pending;
    PoolDropScope reason(*this, kPoolStopped);
    t.task = nullptr;
  }
  return submitted;
}

bool app::PoolQueue::take(std::uint64_t seq, ThreadPoolTask &out) {
  const auto it =
      std::find_if(c.begin(), c.end(), [seq](const ThreadPoolTask &t) { return t.seq == seq; });
  if (it == c.end())
    return false;
  // Swapped out, as takePoolTaskLocked does: nothing of the task stays behind.
  out.key.swap(it->key);
  out.task.swap(it->task);
  out.priority = it->priority;
  out.keyed = it->keyed;
  out.seq = it->seq;
  c.erase(it);
  std::make_heap(c.begin(), c.end(), comp);
  return true;
}

void app::PoolQueue::takeDroppable(std::vector<std::function<void()>> &out) {
  const auto droppable = [](const ThreadPoolTask &t) { return t.dropIfNoWorker; };
  const std::size_t n = std::count_if(c.begin(), c.end(), droppable);
  if (n == 0)
    return;
  out.reserve(out.size() + n); // the one step that can throw: nothing is taken yet
  for (ThreadPoolTask &t : c)
    if (t.dropIfNoWorker) {
      out.emplace_back();
      out.back().swap(t.task); // swapped out, as takePoolTaskLocked does
    }
  c.erase(std::remove_if(c.begin(), c.end(), droppable), c.end());
  std::make_heap(c.begin(), c.end(), comp);
}

app::PoolSubmit app::enqueuePoolTask(ThreadPoolTask &task, bool handBackIfNoWorker) {
  ThreadPoolTask keyed;
  PoolKick kick;
  std::uint64_t seq = 0;
  bool reliesOnCreations = false;
  bool deciding = false;
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    if (_poolStopping)
      return PoolSubmit::stopped; // the app is going away: the caller drops the task
    ThreadPoolTask queued;
    queued.key.swap(task.key);
    queued.task.swap(task.task);
    queued.priority = task.priority;
    queued.keyed = task.keyed;
    queued.dropIfNoWorker = task.dropIfNoWorker && !task.keyed;
    queued.seq = seq = _poolSeq++;
    if (queued.keyed && _activeWorkers + _pendingTasks.size() < _maxPoolSize) {
      // Room for it and for every task already queued, so it delays none of them: it starts
      // here, and its thread is in threads() under its key when startThreadPooled returns.
      keyed = std::move(queued);
      ++_activeWorkers;
    } else {
      _pendingTasks.push(std::move(queued));
      // A keyed task at the head of a queue that may start does the same.
      if (poolCanStartLocked() && _pendingTasks.top().keyed)
        keyed = takePoolTaskLocked();
    }
    kick = poolKickLocked();
    if (handBackIfNoWorker && !task.keyed) {
      // No worker runs yet, only creations are under way (this call's, or another's): the task
      // has a worker only if one of them succeeds. Or a keyed task queued ahead of it starts here
      // (below): if its thread can't be created, nor the worker asked for as it frees its slot,
      // the task is left with no worker inside this call. Either way this call decides what
      // becomes of it (below), and no other drops a task for want of a worker meanwhile
      // (takeUnstartableLocked). Neither is so with a worker running: it runs until ~app.
      const bool noRunningWorker = _poolThreadCount == _creatingWorkers;
      reliesOnCreations = noRunningWorker && _creatingWorkers > 0;
      deciding = noRunningWorker && (reliesOnCreations || keyed.keyed);
      if (deciding)
        ++_handBackChecks;
    }
  }
  try {
    applyPoolKick(kick);
    if (keyed.keyed) {
      // The caller's own keyed task (startThreadPooled with room for it): if its thread can't be
      // created, the caller hears of it, as when every pooled task had a thread of its own. One
      // taken off the head of the queue for another task has no caller here to tell: it is logged.
      const bool own = keyed.seq == seq;
      const std::string key = own ? keyed.key : std::string();
      if (!startKeyedPoolThread(keyed, /*logDrop=*/!own) && own)
        boost::throw_exception(boost::thread_resource_error(
            static_cast<int>(boost::system::errc::resource_unavailable_try_again),
            "cvc::app::startThreadPooled: no thread could be started for '" + key + "'"));
    }
  } catch (...) {
    // Out of memory starting a thread: this call decides nothing, and must not leave the count
    // raised, or no failed creation would drop a task for want of a worker again.
    if (deciding) {
      boost::mutex::scoped_lock lock(_threadPoolMutex);
      --_handBackChecks; // a drop still owed is left to the next creation that fails
    }
    throw;
  }
  if (!deciding)
    return PoolSubmit::queued;
  // If every one of those creations failed, or the keyed task started here left the pool with no
  // worker, nothing will take the task until a later call manages to start a worker: hand it back
  // instead. It is still queued then, since only a worker in _poolWorkers takes an anonymous task
  // and there is none. The other dropIfNoWorker tasks queued go too (their submitters have
  // returned), once no other call is still deciding: a creation that failed meanwhile left them
  // to it (_poolDropOwed).
  PoolSubmit submitted = PoolSubmit::queued;
  std::vector<std::function<void()>> unstartable;
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    bool noWorker = false;
    try {
      // The keyed task's start (on this thread, done by now) failing so is a creation that failed
      // while this call was deciding: it set _poolDropOwed. Its thread created, the task waits for
      // it to end, as any task queued behind a keyed thread holding the slot does.
      noWorker = reliesOnCreations ? poolHasNoWorkerLocked(lock)
                                   : _poolDropOwed && poolLeftWithNoWorkerLocked();
    } catch (...) {
      --_handBackChecks; // a drop still owed is left to the next creation that fails
      throw;
    }
    --_handBackChecks;
    if (noWorker && _pendingTasks.take(seq, task))
      submitted = PoolSubmit::no_worker;
    if (noWorker || _poolDropOwed)
      takeUnstartableLocked(unstartable);
    notifyPoolIdleLocked();
  }
  dropPoolTasks(unstartable, kPoolNoWorker);
  return submitted;
}

bool app::poolHasNoWorkerLocked(boost::mutex::scoped_lock &lock) {
  // A worker, once created, runs until the pool stops, so the pool has one for good as soon as one
  // runs; a creation under way may still fail. While none runs, wait for those to succeed or fail
  // (bounded: a creation takes milliseconds at most), then look.
  _poolWorkerAdmitted.wait_for(lock, std::chrono::seconds(5), [this] {
    return _poolStopping || _creatingWorkers == 0 || _poolThreadCount > _creatingWorkers;
  });
  return !_poolStopping && _poolThreadCount == 0;
}

bool app::poolLeftWithNoWorkerLocked() const {
  return !_poolStopping && _poolThreadCount == 0 && _creatingWorkers == 0;
}

void app::takeUnstartableLocked(std::vector<std::function<void()>> &out) {
  // With no worker running or being created, a queued anonymous task waits for a later submission
  // (or setThreadPoolSize) to start one, which may never come. That is so for a submitPooled
  // task (and a compute_async job with no on_error); a trySubmitPooled one's submitter must hear
  // of it, so the task is dropped, as it would have been handed back had the creation failed
  // while its submitter waited for it. Not while a trySubmitPooled call still decides about its
  // own task: the last such call takes the rest once it has (_poolDropOwed).
  if (_handBackChecks != 0) {
    if (poolLeftWithNoWorkerLocked())
      _poolDropOwed = true;
    return;
  }
  _poolDropOwed = false;
  if (!poolLeftWithNoWorkerLocked())
    return;
  try {
    _pendingTasks.takeDroppable(out);
  } catch (...) {
    return; // out of memory: they stay queued
  }
  notifyPoolIdleLocked();
}

void app::dropPoolTasks(std::vector<std::function<void()>> &tasks, const char *why) {
  if (tasks.empty())
    return;
  // Each reports its drop from its destructor, with `why` (poolDropReason()). Not interruptible:
  // an interrupt pending on this thread (a keyed thread's, say) stays pending instead of being
  // thrown in a task's destructor and dropped by its catch.
  boost::this_thread::disable_interruption keep_interrupt_pending;
  PoolDropScope reason(*this, why);
  for (std::function<void()> &task : tasks)
    task = nullptr;
  tasks.clear();
}

app::PoolKick app::poolKickLocked() {
  // _threadPoolMutex is held. Every queued task that may start now gets a worker on its way:
  // one already signalled or starting, else an idle one to wake, else (below the pool size) a
  // new one, which applyPoolKick() creates once the mutex is released (creating a thread can
  // take milliseconds on a loaded machine, and nobody may wait for the pool that long). A burst
  // of N tasks so gets min(N, pool size) workers at once, and each worker is started once per
  // app. Workers between two tasks aren't counted: they take a queued task before they wait, so
  // at worst a worker is started early.
  PoolKick kick;
  if (!poolCanStartLocked())
    return kick;
  const std::size_t startable =
      std::min<std::size_t>(_pendingTasks.size(), _maxPoolSize - _activeWorkers);
  std::size_t coming = std::size_t(_signalledWorkers) + _startingWorkers;
  for (; coming < startable && _idleWorkers > 0; ++coming) {
    --_idleWorkers;
    ++_signalledWorkers;
    ++kick.wakes;
  }
  for (; coming < startable && _poolThreadCount < _maxPoolSize; ++coming) {
    ++_poolThreadCount;
    ++_startingWorkers;
    ++_creatingWorkers;
    ++kick.spawns;
  }
  return kick;
}

bool app::applyPoolKick(const PoolKick &kick) {
  // _threadPoolMutex is NOT held. A worker counted as idle is in (or entering) its wait, which
  // releases _threadPoolMutex only once it can be signalled, so a signal sent now reaches it.
  for (unsigned int i = 0; i < kick.wakes; ++i)
    _poolWorkerWake.notify_one();
  bool started = true;
  for (unsigned int i = 0; i < kick.spawns; ++i) {
    // The new worker waits at its gate until it is in _poolWorkers: wait_for_threads and ~app
    // interrupt only the workers there, so one that took a task before it was would run that
    // task on uninterrupted (and ~app could go while it still runs).
    std::shared_ptr<PoolWorkerGate> gate;
    thread_ptr worker;
    bool created = true;
    try {
      if (_poolWorkerSpawnHook)
        _poolWorkerSpawnHook(); // a test making the creation fail (app.h)
      gate = std::make_shared<PoolWorkerGate>();
      worker.reset(new boost::thread(&app::poolWorkerLoop, this, gate));
    } catch (...) {
      created = false;
    }
    if (!created) {
      // No new thread (resources): the queued tasks wait for a running worker, or for the next
      // submission to try again. With no worker left, running or being created, the
      // trySubmitPooled tasks are dropped instead (takeUnstartableLocked), here, or by a
      // trySubmitPooled call still deciding about its own task (one waiting for this creation
      // sees it fail, in poolHasNoWorkerLocked, and hands its task back) once it has. A submitter
      // that returned hears of it from its task's drop.
      std::vector<std::function<void()>> unstartable;
      {
        boost::mutex::scoped_lock lock(_threadPoolMutex);
        const unsigned int left = kick.spawns - i;
        _startingWorkers -= std::min(_startingWorkers, left);
        _creatingWorkers -= std::min(_creatingWorkers, left);
        _poolThreadCount -= std::min(_poolThreadCount, left);
        takeUnstartableLocked(unstartable);
      }
      _poolWorkerAdmitted.notify_all(); // poolHasNoWorkerLocked
      dropPoolTasks(unstartable, kPoolNoWorker);
      return false;
    }
    if (_poolWorkerCreatedHook) {
      try {
        _poolWorkerCreatedHook(); // a test holding the creator here (app.h)
      } catch (...) {
      }
    }
    bool registered = false;
    {
      boost::mutex::scoped_lock lock(_threadPoolMutex);
      if (_creatingWorkers > 0)
        --_creatingWorkers; // this creation is over (the notify below tells poolHasNoWorkerLocked)
      if (!_poolStopping) {
        try {
          _poolWorkers.push_back(worker); // ~app joins it
          registered = true;
        } catch (...) {
        }
      }
      gate->registered = registered;
      gate->open = true;
    }
    _poolWorkerAdmitted.notify_all();
    if (!registered) {
      // ~app has taken the workers it joins already (or this one couldn't be recorded): it ends
      // at its gate without taking a task. Interrupted and joined with a bound all the same, and
      // without taking an interrupt meant for this thread.
      started = false;
      {
        boost::this_thread::disable_interruption uninterruptible;
        try {
          worker->interrupt();
          worker->try_join_for(boost::chrono::seconds(5));
        } catch (...) {
        }
      }
      // Not recorded with the pool running on, it may have been the pool's one worker (it counted
      // itself out as it ended): as when its creation fails.
      std::vector<std::function<void()>> unstartable;
      {
        boost::mutex::scoped_lock lock(_threadPoolMutex);
        takeUnstartableLocked(unstartable);
      }
      dropPoolTasks(unstartable, kPoolNoWorker);
    }
  }
  return started;
}

void app::tryStartWorker() {
  // _threadPoolMutex is held by the caller.
  const PoolKick kick = poolKickLocked();
  for (unsigned int i = 0; i < kick.wakes; ++i)
    _poolWorkerWake.notify_one();
  _spawnRequests += kick.spawns;
}

void app::startRequestedWorkers() {
  // _threadPoolMutex is NOT held: start the workers tryStartWorker asked for.
  PoolKick kick;
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    kick.spawns = _spawnRequests;
    _spawnRequests = 0;
  }
  applyPoolKick(kick);
}

void app::poolWorkerLoop(std::shared_ptr<PoolWorkerGate> gate) {
  // A process class set before this worker started (Linux, where the class is per thread).
  detail::apply_process_class_here();
  // Only a task may be interrupted (wait_for_threads, ~app). Idle and between tasks the worker
  // ignores interruption. Interrupts are sent under _threadPoolMutex, to the workers in
  // _poolWorkers, and bump _poolInterruptGen: one sent before the worker takes its next task is
  // cleared, under the mutex, before it takes it; one sent after is that task's, and it stays
  // pending until the task reaches an interruption point.
  boost::this_thread::disable_interruption uninterruptible;
  const auto clearStaleInterrupt = [&uninterruptible] {
    boost::this_thread::restore_interruption interruptible(uninterruptible);
    try {
      boost::this_thread::interruption_point(); // a request sent before the take: not the task's
    } catch (boost::thread_interrupted &) {
    }
  };
  boost::unique_lock<boost::mutex> lock(_threadPoolMutex);
  // Not a task before it is in _poolWorkers, where the interrupts go (applyPoolKick).
  while (!gate->open)
    _poolWorkerAdmitted.wait(lock);
  if (_startingWorkers > 0)
    --_startingWorkers;
  if (!gate->registered) {
    // Not kept (the pool is stopping, or it couldn't be recorded): it ends here, and the next
    // kick may start another.
    if (!_poolStopping && _poolThreadCount > 0)
      --_poolThreadCount;
    return;
  }
  // Anything sent so far came before its first task (the mutex is held from here until it takes
  // one or waits for one).
  clearStaleInterrupt();
  std::uint64_t interruptsSeen = _poolInterruptGen;
  for (;;) {
    while (!_poolStopping && !poolCanStartLocked()) {
      ++_idleWorkers;
      _poolWorkerWake.wait(lock);
      // Signalled or not (a spurious wake), it leaves the waiting workers' count.
      if (_signalledWorkers > 0)
        --_signalledWorkers;
      else if (_idleWorkers > 0)
        --_idleWorkers;
    }
    if (_poolStopping)
      return;
    if (interruptsSeen != _poolInterruptGen) {
      interruptsSeen = _poolInterruptGen;
      clearStaleInterrupt();
    }
    ThreadPoolTask task = takePoolTaskLocked();
    const PoolKick kick = poolKickLocked(); // more work it may start: pass it on
    lock.unlock();
    applyPoolKick(kick);
    if (task.keyed) {
      startKeyedPoolThread(task); // its own thread counts itself out
      lock.lock();
      continue;
    }
    {
      boost::this_thread::restore_interruption interruptible(uninterruptible);
      runPoolTask(task);
    }
    // Its captures go here, on the worker, before it counts as done: nothing of a finished
    // task outlives it.
    task.task = nullptr;
    lock.lock();
    --_activeWorkers;
    notifyPoolIdleLocked();
  }
}

void app::runPoolTask(ThreadPoolTask &task) {
  try {
    task.task();
  } catch (boost::thread_interrupted &) {
    // Interrupted (wait_for_threads, ~app): the task ends.
  } catch (std::exception &e) {
    try {
      log(0, std::string("Thread pool task error: ") + e.what());
    } catch (...) {
    }
  } catch (...) {
    try {
      log(0, "Thread pool task encountered unknown error");
    } catch (...) {
    }
  }
}

bool app::startKeyedPoolThread(ThreadPoolTask &task, bool logDrop) {
  // As startThread does: the thread waits at a gate until it is in threads() under its key, so
  // keyed progress and info calls from the task find it. Registering must not be interrupted
  // half way (the thread would wait at the gate forever), and a thread already running under
  // the key is replaced the way threads(key, ...) always does it.
  boost::this_thread::disable_interruption uninterruptible;
  auto ready = std::make_shared<std::atomic<bool>>(false);
  auto owned = std::make_shared<ThreadPoolTask>();
  owned->key.swap(task.key);
  owned->task.swap(task.task);
  owned->priority = task.priority;
  owned->keyed = true;
  owned->seq = task.seq;
  const std::string key = owned->key;
  thread_ptr thread;
  bool created = true;
  try {
    if (_poolWorkerSpawnHook)
      _poolWorkerSpawnHook(); // a test making the creation fail (app.h)
    thread.reset(new boost::thread([this, ready, owned]() mutable {
      while (!ready->load(std::memory_order_acquire))
        boost::this_thread::yield();
      std::shared_ptr<ThreadPoolTask> mine;
      mine.swap(owned); // the thread object keeps nothing of the task once it is done
      runKeyedPoolTask(*mine);
    }));
  } catch (...) {
    created = false;
  }
  if (!created) {
    // No thread (resources): the task can't run. It is dropped, and its slot freed. The caller
    // that submitted it hears of it (enqueuePoolTask); one started later is logged, as there is
    // no caller to tell. Logged while it still holds its slot, so that a pool seen idle (wait(),
    // the counts) has logged it. (Out of the catch: the kick below may drop tasks, whose
    // destructors call out.)
    owned.reset();
    if (logDrop) {
      try {
        log(0,
            "Thread pool: no thread could be started for keyed task '" + key + "': dropped unrun");
      } catch (...) {
      }
    }
    PoolKick kick;
    {
      boost::mutex::scoped_lock lock(_threadPoolMutex);
      --_activeWorkers;
      kick = poolKickLocked();
      notifyPoolIdleLocked();
    }
    applyPoolKick(kick);
    return false;
  }
  try {
    threads(key, thread);
  } catch (...) {
  }
  ready->store(true, std::memory_order_release);
  return true;
}

void app::threadPoolWorker(ThreadPoolTask task) { runKeyedPoolTask(task); }

void app::runKeyedPoolTask(ThreadPoolTask &task) {
  {
    thread_info ti(*this, "Processing: " + task.key);
    runPoolTask(task);
    // Its captures go before it counts as done, with interruption held off as on an anonymous
    // task's worker: a destructor that reaches an interruption point (a join, say) must not throw.
    boost::this_thread::disable_interruption destroying;
    task.task = nullptr;
  }
  // The next task, if one may start: a keyed one starts here, before this thread ends, so that
  // joining this thread and then looking up the next key finds it (a chain of keyed tasks on a
  // full pool, as before); an anonymous one goes to a worker.
  boost::this_thread::disable_interruption uninterruptible;
  ThreadPoolTask next;
  PoolKick kick;
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    --_activeWorkers;
    if (poolCanStartLocked() && _pendingTasks.top().keyed)
      next = takePoolTaskLocked();
    kick = poolKickLocked();
    notifyPoolIdleLocked();
  }
  applyPoolKick(kick);
  if (next.keyed)
    startKeyedPoolThread(next);
}

void app::interruptPoolWorkersLocked() {
  // _threadPoolMutex is held, so each worker is either before its next take (and clears this as
  // stale, having seen the new _poolInterruptGen) or running a task this interrupts.
  ++_poolInterruptGen;
  for (thread_ptr &w : _poolWorkers) {
    try {
      if (w)
        w->interrupt();
    } catch (...) {
    }
  }
}

std::vector<thread_ptr> app::closeThreadPool() {
  std::vector<thread_ptr> workers;
  PoolQueue dropped;
  {
    boost::mutex::scoped_lock lock(_threadPoolMutex);
    _poolStopping = true;
    // Interrupt the tasks still running (taken before this lock: none is taken after it).
    interruptPoolWorkersLocked();
    workers.swap(_poolWorkers);
    dropped.swap(_pendingTasks); // queued tasks never run
  }
  _poolWorkerWake.notify_all();
  _poolWorkerAdmitted.notify_all(); // a worker whose gate is open but not yet signalled
  _threadPoolIdle.notify_all();
  // The queued tasks go before anything is joined, unrun, without the mutex: what they captured
  // may report the drop (async_host settles its call, launch_pool_task posts on_error), and no
  // stuck task delays that. Not interruptible: an interrupt pending on this thread stays
  // pending instead of being thrown in a task's destructor (and dropped by its catch).
  {
    boost::this_thread::disable_interruption keep_interrupt_pending;
    PoolDropScope reason(*this, kPoolStopped);
    PoolQueue().swap(dropped);
  }
  return workers;
}

void app::joinPoolWorkers(std::vector<thread_ptr> &workers) {
  // Not interruptible: an interrupt pending on this thread would cut a join short (and be dropped
  // by the catch below). It stays pending instead.
  boost::this_thread::disable_interruption keep_interrupt_pending;
  for (thread_ptr &w : workers) {
    try {
      if (w && w->joinable())
        w->try_join_for(boost::chrono::seconds(5));
    } catch (...) {
    }
  }
}

void app::stopThreadPool() {
  std::vector<thread_ptr> workers = closeThreadPool();
  joinPoolWorkers(workers);
}

// ---------------------------------------------------------------------------
// The kernel pools (trySubmitKernel; docs/STATE_EXEC_THREADED.md 4.9, S2-Q11)
// ---------------------------------------------------------------------------
// Until this app's exec pool has workers, every kernel runs on the background pool, as before.
// Once it has (it is built once, and its workers are fixed), the pools split for good: an io
// call's kernel stays on the background pool, now background_io, and the rest go to
// background_cpu, sized to the cores the exec workers leave. background_cpu is a smaller copy of
// the background pool's anonymous tasks: a queue ordered by priority, FIFO within one, and
// persistent workers, all started as it is made, before it is published, and kept until ~app. So
// a task is queued only while it has workers, and every worker is registered (where interrupts
// go) before it can take one: none of the background pool's gates, creation counts or drops for
// want of a worker. Its mutex is never held while a task runs or a thread is created, and is
// released only by the RAII lock that took it; a worker is interruptible only while it runs a
// task, as the background pool's are (poolWorkerLoop); a task dropped unrun (the pool has
// stopped) reports it from its destructor, with poolDropReason() kPoolStopped.

app::CpuKernelPool *app::cpuKernelPool() {
  if (CpuKernelPool *pool = _cpuKernelPoolLive.load(std::memory_order_acquire))
    return pool;
  if (_kernelPoolsUnsplit.load(std::memory_order_acquire))
    return nullptr;
  // The exec pool as exec_pool(opts) published it: one load, not exec_pool_probe()'s
  // _execPoolMutex, for every kernel before any exec pool exists (R2's S-m13).
  const cvc::exec_pool *exec = _execPoolBuilt.load(std::memory_order_acquire);
  if (!exec)
    return nullptr; // no exec pool yet: the background pool, as before
  const unsigned int workers = exec->threads();
  if (workers == 0) {
    _kernelPoolsUnsplit.store(true, std::memory_order_release); // built without workers: for good
    return nullptr;
  }
  // Made with its workers under _cpuKernelPoolMutex, so a racing first kernel waits for them
  // here. If none can be started, the kernel goes to the background pool as before the split,
  // and the next one tries again.
  boost::mutex::scoped_lock made(_cpuKernelPoolMutex);
  if (CpuKernelPool *pool = _cpuKernelPoolLive.load(std::memory_order_acquire))
    return pool;
  if (_kernelPoolsUnsplit.load(std::memory_order_acquire))
    return nullptr; // closed (~app) meanwhile
  const unsigned int cores =
      boost::thread::hardware_concurrency() > 0 ? boost::thread::hardware_concurrency() : 4;
  const unsigned int size = cores > workers ? cores - workers : 1;
  std::unique_ptr<CpuKernelPool> pool;
  try {
    pool = std::make_unique<CpuKernelPool>();
    pool->workers.reserve(size); // so a worker, once created, is always recorded
  } catch (...) {
    return nullptr; // out of memory: the background pool
  }
  for (unsigned int i = 0; i < size; ++i) {
    try {
      if (_poolWorkerSpawnHook)
        _poolWorkerSpawnHook(); // a test making the creation fail (app.h)
      pool->workers.emplace_back(new boost::thread(&app::cpuKernelWorkerLoop, this, pool.get()));
    } catch (...) {
      break; // no more threads (resources): it keeps the workers it has
    }
  }
  if (pool->workers.empty())
    return nullptr;
  pool->size = static_cast<unsigned int>(pool->workers.size());
  _cpuKernelPool = std::move(pool);
  _cpuKernelPoolLive.store(_cpuKernelPool.get(), std::memory_order_release);
  return _cpuKernelPool.get();
}

app::PoolSubmit app::trySubmitKernel(std::function<void()> &task, thread_priority priority,
                                     bool io) {
  if (!task)
    return PoolSubmit::queued;
  CpuKernelPool *pool = io ? nullptr : cpuKernelPool();
  if (!pool)
    return trySubmitPooled(task, priority); // background_io, or the one pool before the split
  bool queued = false;
  {
    boost::mutex::scoped_lock lock(pool->mutex);
    if (!pool->stopping) {
      ThreadPoolTask t;
      t.task.swap(task); // nothing of the callable stays in `task`
      t.priority = priority;
      t.seq = pool->seq++;
      try {
        pool->queue.push(std::move(t));
      } catch (...) {
        t.task.swap(task); // out of memory: the caller destroys it unrun, outside the lock
        throw;
      }
      queued = true;
    }
  }
  if (queued) {
    pool->wake.notify_one();
    return PoolSubmit::queued;
  }
  // The pool has stopped (~app): destroyed unrun here, as submitPooled does.
  boost::this_thread::disable_interruption keep_interrupt_pending;
  PoolDropScope reason(*this, kPoolStopped);
  task = nullptr;
  return PoolSubmit::stopped;
}

void app::cpuKernelWorkerLoop(CpuKernelPool *pool) {
  detail::apply_process_class_here();
  // As poolWorkerLoop: only a task may be interrupted (wait_for_threads, ~app), and an interrupt
  // sent before the worker takes its next task is cleared, under the mutex, before it takes it.
  boost::this_thread::disable_interruption uninterruptible;
  const auto clearStaleInterrupt = [&uninterruptible] {
    boost::this_thread::restore_interruption interruptible(uninterruptible);
    try {
      boost::this_thread::interruption_point(); // a request sent before the take: not the task's
    } catch (boost::thread_interrupted &) {
    }
  };
  boost::unique_lock<boost::mutex> lock(pool->mutex);
  clearStaleInterrupt();
  std::uint64_t interruptsSeen = pool->interrupts;
  for (;;) {
    while (!pool->stopping && pool->queue.empty())
      pool->wake.wait(lock);
    if (pool->stopping)
      return;
    if (interruptsSeen != pool->interrupts) {
      interruptsSeen = pool->interrupts;
      clearStaleInterrupt();
    }
    // Swapped out of the top, as takePoolTaskLocked does: nothing of it stays in the queue.
    ThreadPoolTask task;
    task.task.swap(const_cast<ThreadPoolTask &>(pool->queue.top()).task);
    pool->queue.pop();
    ++pool->running;
    lock.unlock();
    {
      boost::this_thread::restore_interruption interruptible(uninterruptible);
      runPoolTask(task);
    }
    // Its captures go here, on the worker, before it counts as done.
    task.task = nullptr;
    lock.lock();
    if (--pool->running == 0 && pool->queue.empty())
      pool->idle.notify_all();
  }
}

void app::interruptCpuKernelWorkersLocked(CpuKernelPool &pool) {
  // pool.mutex is held, so each worker is either before its next take (and clears this as stale,
  // having seen the new count) or running a task this interrupts.
  ++pool.interrupts;
  for (thread_ptr &w : pool.workers) {
    try {
      if (w)
        w->interrupt();
    } catch (...) {
    }
  }
}

app::kernel_pool app::kernelPoolHere() const {
  const boost::thread::id self = boost::this_thread::get_id();
  if (CpuKernelPool *pool = _cpuKernelPoolLive.load(std::memory_order_acquire)) {
    boost::mutex::scoped_lock lock(pool->mutex);
    for (const thread_ptr &w : pool->workers)
      if (w && w->get_id() == self)
        return kernel_pool::background_cpu;
  }
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_threadPoolMutex));
  for (const thread_ptr &w : _poolWorkers)
    if (w && w->get_id() == self)
      return kernel_pool::background;
  return kernel_pool::none;
}

unsigned int app::backgroundCpuPoolSize() const {
  const CpuKernelPool *pool = _cpuKernelPoolLive.load(std::memory_order_acquire);
  return pool ? pool->size : 0;
}

std::vector<thread_ptr> app::closeCpuKernelPool() {
  std::vector<thread_ptr> workers;
  CpuKernelPool *pool = nullptr;
  {
    // After a pool being made is published; none is made from now on.
    boost::mutex::scoped_lock made(_cpuKernelPoolMutex);
    _kernelPoolsUnsplit.store(true, std::memory_order_release);
    pool = _cpuKernelPool.get();
  }
  if (!pool)
    return workers;
  PoolQueue dropped;
  {
    boost::mutex::scoped_lock lock(pool->mutex);
    pool->stopping = true;
    // Interrupt the tasks still running (taken before this lock: none is taken after it).
    interruptCpuKernelWorkersLocked(*pool);
    workers.swap(pool->workers);
    dropped.swap(pool->queue); // queued tasks never run
  }
  pool->wake.notify_all();
  pool->idle.notify_all();
  // The queued tasks go unrun, without the mutex and with interruption held off, as
  // closeThreadPool drops the background pool's.
  {
    boost::this_thread::disable_interruption keep_interrupt_pending;
    PoolDropScope reason(*this, kPoolStopped);
    PoolQueue().swap(dropped);
  }
  return workers;
}

// ---------------------------------------------------------------------------
// Free helpers (no app instance required; nothing kept)
// ---------------------------------------------------------------------------
namespace {

const char *staticDataTypeName(data_type dt) {
  switch (dt) {
  case Char:
    return "char";
  case UChar:
    return "unsigned char";
  case UShort:
    return "unsigned short";
  case Int:
    return "int";
  case UInt:
    return "unsigned int";
  case Float:
    return "float";
  case Double:
    return "double";
  case Int64:
    return "int64";
  case UInt64:
    return "uint64";
  default:
    return "";
  }
}

} // anonymous namespace

// Decided at compile time: one constant per instantiation, no table built at run time.
template <class T> data_type dataType() {
  if constexpr (std::is_same_v<T, char>)
    return Char;
  else if constexpr (std::is_same_v<T, unsigned char>)
    return UChar;
  else if constexpr (std::is_same_v<T, unsigned short>)
    return UShort;
  else if constexpr (std::is_same_v<T, int>)
    return Int;
  else if constexpr (std::is_same_v<T, unsigned int>)
    return UInt;
  else if constexpr (std::is_same_v<T, float>)
    return Float;
  else if constexpr (std::is_same_v<T, double>)
    return Double;
  else if constexpr (std::is_same_v<T, int64>)
    return Int64;
  else if constexpr (std::is_same_v<T, uint64>)
    return UInt64;
  else
    return Undefined;
}

// Explicit instantiations for every type registered in registerDefaultTypes.
template data_type dataType<char>();
template data_type dataType<unsigned char>();
template data_type dataType<unsigned short>();
template data_type dataType<int>();
template data_type dataType<unsigned int>();
template data_type dataType<float>();
template data_type dataType<double>();
template data_type dataType<int64>();
template data_type dataType<uint64>();

std::string dataTypeName(data_type dt) { return std::string(staticDataTypeName(dt)); }
} // namespace cvc
