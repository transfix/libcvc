/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// state_exec_bench — the performance footprint of the state_exec DSL runtime: the recursive
// evaluator, the stackless evaluator, the sync scheduler and the async scheduler (the one
// app::exec_scheduler() builds, pumped the way Ariadne and pycvc pump it), under single programs,
// floods of small and large programs, async functions on the app's pools and lanes, messaging,
// native calls, idle footprint, resource guards and parsing. docs/STATE_EXEC_BENCH.md says what
// each scenario measures and why; tools/bench/state_exec_bench.py runs it a process per scenario
// and compares runs.
//
//   state_exec_bench --list
//   state_exec_bench --scenario 'eval.*' --reps 5 --pin auto --json base.jsonl
//   state_exec_bench --scenario flood.small --size n=100,1000 --executor async
//   state_exec_bench --smoke
//   state_exec_bench --scenario eval.fib --executor stackless --reps 1 --sample prof/fib
//
// Every scenario checks what its programs returned: a record whose programs failed carries
// ok:false and the exit code is 1. Numbers are only comparable between runs with the same pinning,
// build and sizes; the JSON records carry all three.

// clang-format off
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <intrin.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winternl.h>
#else
#include <dirent.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <malloc/malloc.h>
#else
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#endif
#endif
// clang-format on

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h>
#include <cvc/core/cpu_placement.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/spawn_set.h>
#include <cvc/core/thread_pool.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/detail/priority.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace se = cvc::state_exec;

// ---------------------------------------------------------------------------------------------
// Allocation counting. Allocation counts are deterministic, so they show what an optimization
// saves well below the wall-time noise. The count is per thread (a plain thread_local: an atomic
// would cost every allocation a locked add and perturb what is measured), read on the driver.
// POSIX: this executable replaces operator new, which every shared library's operator new
// resolves to. Windows: each DLL links its own operator new, so a replacement here would see only
// this executable's; instead the import table of every non-system module (cvc.dll among them) is
// patched to send malloc, calloc and realloc through a counter (bench_alloc::install).
// ---------------------------------------------------------------------------------------------

// clang's ThreadSanitizer links its own operator new and delete into the executable, so a
// replacement here would be a second definition: under it nothing is counted (scope "none").
#if defined(__clang__) && defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define BENCH_ALLOC_NO_NEW_REPLACEMENT 1
#endif
#endif

namespace bench_alloc {
thread_local uint64_t count = 0;
bool active = false;
const char *scope = "none";

#if defined(_WIN32)
using malloc_fn = void *(__cdecl *)(size_t);
using calloc_fn = void *(__cdecl *)(size_t, size_t);
using realloc_fn = void *(__cdecl *)(void *, size_t);
malloc_fn real_malloc = nullptr;
calloc_fn real_calloc = nullptr;
realloc_fn real_realloc = nullptr;
void *__cdecl counting_malloc(size_t n) {
  ++count;
  return real_malloc(n);
}
void *__cdecl counting_calloc(size_t n, size_t s) {
  ++count;
  return real_calloc(n, s);
}
void *__cdecl counting_realloc(void *p, size_t n) {
  ++count;
  return real_realloc(p, n);
}

// Point module m's imports of the CRT heap's malloc/calloc/realloc at the counting ones.
int patch_module(HMODULE m) {
  auto *base = reinterpret_cast<unsigned char *>(m);
  const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    return 0;
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!dir.VirtualAddress)
    return 0;
  int patched = 0;
  for (auto *imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress);
       imp->Name; ++imp) {
    const char *dll = reinterpret_cast<const char *>(base + imp->Name);
    if (_strnicmp(dll, "api-ms-win-crt-heap", 19) != 0 && _stricmp(dll, "ucrtbase.dll") != 0)
      continue;
    if (!imp->OriginalFirstThunk)
      continue;
    auto *names = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->OriginalFirstThunk);
    auto *addrs = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->FirstThunk);
    for (; names->u1.AddressOfData; ++names, ++addrs) {
      if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
        continue;
      const auto *ibn =
          reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
      const char *fn = reinterpret_cast<const char *>(ibn->Name);
      void *repl = nullptr;
      if (std::strcmp(fn, "malloc") == 0)
        repl = reinterpret_cast<void *>(&counting_malloc);
      else if (std::strcmp(fn, "calloc") == 0)
        repl = reinterpret_cast<void *>(&counting_calloc);
      else if (std::strcmp(fn, "realloc") == 0)
        repl = reinterpret_cast<void *>(&counting_realloc);
      if (!repl)
        continue;
      DWORD old = 0;
      if (!VirtualProtect(&addrs->u1.Function, sizeof(void *), PAGE_READWRITE, &old))
        continue;
      addrs->u1.Function = reinterpret_cast<ULONG_PTR>(repl);
      VirtualProtect(&addrs->u1.Function, sizeof(void *), old, &old);
      ++patched;
    }
  }
  return patched;
}

// Patch every loaded module outside the Windows directory: this executable, cvc.dll and the
// project's dependencies. Called once from main, before any measured work.
void install() {
  HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
  if (!crt)
    return;
  real_malloc =
      reinterpret_cast<malloc_fn>(reinterpret_cast<void *>(GetProcAddress(crt, "malloc")));
  real_calloc =
      reinterpret_cast<calloc_fn>(reinterpret_cast<void *>(GetProcAddress(crt, "calloc")));
  real_realloc =
      reinterpret_cast<realloc_fn>(reinterpret_cast<void *>(GetProcAddress(crt, "realloc")));
  if (!real_malloc || !real_calloc || !real_realloc)
    return;
  wchar_t windir[MAX_PATH] = {};
  const UINT wl = GetSystemWindowsDirectoryW(windir, MAX_PATH);
  std::vector<HMODULE> mods(1024);
  DWORD need = 0;
  if (!EnumProcessModules(GetCurrentProcess(), mods.data(), DWORD(mods.size() * sizeof(HMODULE)),
                          &need))
    return;
  mods.resize(std::min<std::size_t>(mods.size(), need / sizeof(HMODULE)));
  int patched = 0;
  for (HMODULE m : mods) {
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(m, path, MAX_PATH))
      continue;
    if (wl && _wcsnicmp(path, windir, wl) == 0)
      continue;
    patched += patch_module(m);
  }
  if (patched) {
    active = true;
    scope = "malloc/calloc/realloc calls from non-system modules";
  }
}
#elif defined(BENCH_ALLOC_NO_NEW_REPLACEMENT)
void install() {}
#else
void install() {
  active = true;
  scope = "operator new calls";
}
#endif
} // namespace bench_alloc

#if !defined(_WIN32) && !defined(BENCH_ALLOC_NO_NEW_REPLACEMENT)
// The replacement every module's operator new resolves to (see above). The array forms call this
// one by default. The nothrow form and the deletes are replaced with it, so every block it hands
// out goes back through std::free: under ASan, whose own operator new and delete replace the
// library's, a block from std::malloc freed by its operator delete (or one from its nothrow new
// freed by std::free) is an alloc-dealloc mismatch.
void *operator new(std::size_t n) {
  ++bench_alloc::count;
  if (void *p = std::malloc(n ? n : 1))
    return p;
  throw std::bad_alloc();
}
void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
  ++bench_alloc::count;
  return std::malloc(n ? n : 1);
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
#endif

// Threads the process has started, counted as they attach (Windows: a TLS callback in this
// executable sees DLL_THREAD_ATTACH for every new thread). A thread that starts and exits between
// two samples of the thread count still shows here; elsewhere there is no cheap equivalent.
namespace bench_threads {
std::atomic<int64_t> created{0};
}
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
extern "C" void NTAPI bench_tls_callback(PVOID, DWORD reason, PVOID) {
  if (reason == DLL_THREAD_ATTACH)
    bench_threads::created.fetch_add(1, std::memory_order_relaxed);
}
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:bench_tls_callback_ptr")
#pragma const_seg(".CRT$XLB")
extern "C" const PIMAGE_TLS_CALLBACK bench_tls_callback_ptr = bench_tls_callback;
#pragma const_seg()
#define BENCH_COUNTS_THREADS 1
#endif

namespace {

using clk = std::chrono::steady_clock;

int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now().time_since_epoch())
      .count();
}

// ---------------------------------------------------------------------------------------------
// Platform probes: CPU time, memory, threads, handles, pinning. Each is read outside the measured
// region (meter::begin/end order them around the clocks), so their own cost never lands in it.
// ---------------------------------------------------------------------------------------------

struct mem_info {
  uint64_t ws = 0;        // resident set / working set
  uint64_t peak_ws = 0;   // its peak over the process's life (VmHWM on Linux)
  uint64_t priv = 0;      // private (Windows commit; Linux RssAnon; macOS none)
  uint64_t peak_priv = 0; // peak commit (Windows only)
  uint64_t heap = 0;      // bytes the C heap has handed out and not had back
  bool has_priv = false, has_peak_priv = false, has_heap = false;
};

#if defined(_WIN32)

uint64_t filetime_100ns(const FILETIME &t) {
  return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

// The rate QueryProcessCycleTime counts at: the time-stamp counter's, measured against the
// performance counter as thread_cpu_seconds() measures it (types.cpp), or 0 where the TSC isn't
// invariant or there is none (ARM64).
double cycle_rate() {
#if defined(_M_X64) || defined(_M_IX86)
  int info[4] = {};
  __cpuid(info, static_cast<int>(0x80000000));
  if (static_cast<unsigned>(info[0]) < 0x80000007u)
    return 0.0;
  __cpuid(info, static_cast<int>(0x80000007));
  if ((info[3] & (1 << 8)) == 0)
    return 0.0;
  LARGE_INTEGER freq, q0, q1;
  if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
    return 0.0;
  QueryPerformanceCounter(&q0);
  const unsigned long long c0 = __rdtsc();
  Sleep(20);
  QueryPerformanceCounter(&q1);
  const unsigned long long c1 = __rdtsc();
  const double seconds = double(q1.QuadPart - q0.QuadPart) / double(freq.QuadPart);
  return seconds > 0.0 ? double(c1 - c0) / seconds : 0.0;
#else
  return 0.0;
#endif
}

// CPU time of every thread of the process. GetProcessTimes advances at the scheduler tick (about
// 15.6 ms), which most regions here are shorter than, so the process's cycle count is used where
// the TSC rate is known; it includes threads that have already exited.
int64_t process_cpu_ns() {
  static const double rate = cycle_rate();
  if (rate > 0.0) {
    ULONG64 cycles = 0;
    if (QueryProcessCycleTime(GetCurrentProcess(), &cycles))
      return static_cast<int64_t>(double(cycles) / rate * 1e9);
  }
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return 0;
  return static_cast<int64_t>((filetime_100ns(kernel) + filetime_100ns(user)) * 100);
}

mem_info memory(bool with_heap) {
  mem_info m;
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof pmc;
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc),
                           sizeof pmc)) {
    m.ws = pmc.WorkingSetSize;
    m.peak_ws = pmc.PeakWorkingSetSize;
    m.priv = pmc.PrivateUsage;
    m.peak_priv = pmc.PeakPagefileUsage;
    m.has_priv = m.has_peak_priv = true;
  }
  if (with_heap) {
    // The UCRT's malloc allocates from the process heap, so its allocated total is what the
    // program holds, whatever the heap keeps committed for reuse (a working-set delta isn't,
    // after a warmup freed the same amount).
    HEAP_SUMMARY hs{};
    hs.cb = sizeof hs;
    if (HeapSummary(GetProcessHeap(), 0, &hs)) {
      m.heap = hs.cbAllocated;
      m.has_heap = true;
    }
  }
  return m;
}

int thread_count() {
  // One NtQuerySystemInformation(SystemProcessInformation) call lists every process with its
  // thread count in a few ms; a Toolhelp thread snapshot walks every thread on the system and
  // took ~60 ms a call here, which made per-rep sampling dominate a smoke run.
  using query_fn = LONG(WINAPI *)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
  static const auto query = reinterpret_cast<query_fn>(reinterpret_cast<void *>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
  static std::vector<unsigned char> buf(1 << 20);
  const DWORD self = GetCurrentProcessId();
  if (query) {
    for (int attempt = 0; attempt < 4; ++attempt) {
      ULONG need = 0;
      const LONG st =
          query(SystemProcessInformation, buf.data(), static_cast<ULONG>(buf.size()), &need);
      if (st == 0) {
        for (std::size_t off = 0;;) {
          const auto *p = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION *>(buf.data() + off);
          if (static_cast<DWORD>(reinterpret_cast<uintptr_t>(p->UniqueProcessId)) == self)
            return static_cast<int>(p->NumberOfThreads);
          if (!p->NextEntryOffset)
            break;
          off += p->NextEntryOffset;
        }
        break;
      }
      buf.resize(std::max<std::size_t>(buf.size() * 2, need + (64 << 10)));
    }
  }
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return -1;
  THREADENTRY32 te{};
  te.dwSize = sizeof te;
  int n = 0;
  if (Thread32First(snap, &te)) {
    do {
      if (te.th32OwnerProcessID == self)
        ++n;
      te.dwSize = sizeof te;
    } while (Thread32Next(snap, &te));
  }
  CloseHandle(snap);
  return n;
}

int64_t handle_count() {
  DWORD n = 0;
  return GetProcessHandleCount(GetCurrentProcess(), &n) ? static_cast<int64_t>(n) : -1;
}

#else // POSIX

int64_t process_cpu_ns() {
  timespec ts{};
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
    return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
  rusage ru{};
  if (getrusage(RUSAGE_SELF, &ru) != 0)
    return 0;
  const auto us = [](const timeval &t) { return int64_t(t.tv_sec) * 1000000 + t.tv_usec; };
  return (us(ru.ru_utime) + us(ru.ru_stime)) * 1000;
}

mem_info memory(bool with_heap) {
  mem_info m;
#if defined(__APPLE__)
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                &count) == KERN_SUCCESS) {
    m.ws = info.resident_size;
    m.peak_ws = info.resident_size_max;
  }
  if (with_heap) {
    malloc_statistics_t st{};
    malloc_zone_statistics(nullptr, &st);
    m.heap = st.size_in_use;
    m.has_heap = true;
  }
#else
  std::ifstream in("/proc/self/status");
  std::string line;
  const auto kb = [](const std::string &l) {
    return static_cast<uint64_t>(std::strtoull(l.c_str() + l.find(':') + 1, nullptr, 10)) * 1024;
  };
  while (std::getline(in, line)) {
    if (line.rfind("VmRSS:", 0) == 0)
      m.ws = kb(line);
    else if (line.rfind("VmHWM:", 0) == 0)
      m.peak_ws = kb(line);
    else if (line.rfind("RssAnon:", 0) == 0) {
      m.priv = kb(line);
      m.has_priv = true;
    }
  }
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
  if (with_heap) {
    const struct mallinfo2 mi = mallinfo2();
    m.heap = mi.uordblks + mi.hblkhd;
    m.has_heap = true;
  }
#else
  (void)with_heap;
#endif
#endif
  return m;
}

int thread_count() {
#if defined(__APPLE__)
  thread_act_array_t threads = nullptr;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS)
    return -1;
  for (mach_msg_type_number_t i = 0; i < n; ++i)
    mach_port_deallocate(mach_task_self(), threads[i]);
  vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), n * sizeof(*threads));
  return static_cast<int>(n);
#else
  DIR *d = opendir("/proc/self/task");
  if (!d)
    return -1;
  int n = 0;
  while (dirent *e = readdir(d))
    if (e->d_name[0] != '.')
      ++n;
  closedir(d);
  return n;
#endif
}

// Open file descriptors: the POSIX counterpart of a Windows handle count.
int64_t handle_count() {
#if defined(__APPLE__)
  DIR *d = opendir("/dev/fd");
#else
  DIR *d = opendir("/proc/self/fd");
#endif
  if (!d)
    return -1;
  int64_t n = 0;
  while (dirent *e = readdir(d))
    if (e->d_name[0] != '.')
      ++n;
  closedir(d);
  return n - 1; // the directory stream's own descriptor
}

#endif

int64_t threads_created() {
#if defined(BENCH_COUNTS_THREADS)
  return bench_threads::created.load(std::memory_order_relaxed);
#else
  return -1;
#endif
}

// Start a fresh peak-memory window, where the OS allows it (Linux: VmHWM resets on writing 5 to
// clear_refs). Elsewhere the peak is the process's, and a record says when it may belong to an
// earlier point (peak_inherited).
bool reset_peak_memory() {
#if defined(__linux__)
  std::ofstream f("/proc/self/clear_refs");
  if (!f)
    return false;
  f << "5";
  f.flush();
  return static_cast<bool>(f);
#else
  return false;
#endif
}

// Pinning. Only the driver thread is meant to be pinned: the app's pools, lanes and the threads a
// background kernel starts float, as in a real host. Windows gives a new thread the process's
// affinity, so pinning the driver pins nothing else. Linux gives a new thread its creator's mask,
// so there the bench (a) builds apps, lanes and its own threads under unpinned_scope, (b) widens
// every other thread back to the process's mask when a measured region begins, and (c) leaves the
// driver unpinned for scenarios whose drivers start threads inside the region (spawns_threads),
// where (a) and (b) can't reach; those records carry pin_cpu -1.
struct pin_state {
  int cpu = -1;        // the driver's logical CPU, or -1
  std::string how;     // how it was chosen, or why not
  std::string sibling; // the other logical CPUs on the same core ("" when none or unknown)
#if defined(__linux__)
  bool have_orig = false;
  cpu_set_t orig{}; // the process's mask before pinning
#endif
};

pin_state &pinning() {
  static pin_state p;
  return p;
}

#if defined(__linux__)
bool set_thread_mask(pid_t tid, const cpu_set_t &set) {
  return sched_setaffinity(tid, sizeof set, &set) == 0;
}

cpu_set_t single_cpu(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return set;
}
#endif

// `--pin auto`'s CPU: the rule this bench has always had, so the base and candidate binaries of an
// A/B pin the same CPU: of the CPUs in the highest efficiency class, the first by index off the
// core logical CPU 0 is on (where most interrupts land), else the first. Not the library's
// pin_current_thread(-1), whose CPU is the one the exec_pool keeps for its caller. -1 when the
// platform says nothing (on Linux, no CPU is in a faster class: no cpu_capacity, no cpu_core list).
int auto_cpu(const std::vector<cvc::logical_cpu> &cpus) {
  unsigned best = 0;
  int core0 = -1;
  for (const cvc::logical_cpu &c : cpus) {
    best = std::max(best, c.efficiency);
    if (c.index == 0)
      core0 = c.core;
  }
#if defined(__linux__)
  if (best == 0)
    return -1;
#endif
  for (const cvc::logical_cpu &c : cpus)
    if (c.efficiency == best && (core0 < 0 || c.core != core0))
      return c.index;
  for (const cvc::logical_cpu &c : cpus)
    if (c.efficiency == best)
      return c.index;
  return -1;
}

// Pin the calling (driver) thread through the library's placement (cvc/core/cpu_placement.h),
// which the exec_pool places its workers with, on auto_cpu's CPU or the one given. Returns the
// logical CPU it is pinned to, or -1.
int pin_driver(const std::string &mode) {
  pin_state &ps = pinning();
  std::string &how = ps.how;
  if (mode == "none" || mode.empty()) {
    how = "none";
    return -1;
  }
  int cpu = -1;
  if (mode != "auto") {
    char *end = nullptr;
    cpu = static_cast<int>(std::strtol(mode.c_str(), &end, 10));
    if (!end || *end || cpu < 0) {
      how = "bad --pin value";
      return -1;
    }
  }
  const bool automatic = cpu < 0;
#if defined(_WIN32)
  if (cpu >= 64) {
    how = "cpu beyond processor group 0";
    return -1;
  }
  if (automatic && (cpu = auto_cpu(cvc::logical_cpus())) < 0) {
    how = "auto: no CPU set information";
    return -1;
  }
#elif defined(__linux__)
  if (sched_getaffinity(0, sizeof ps.orig, &ps.orig) != 0) {
    how = "sched_getaffinity failed";
    return -1;
  }
  ps.have_orig = true;
  std::string source = "explicit";
  if (automatic) {
    const std::vector<cvc::logical_cpu> cpus = cvc::logical_cpus();
    if ((cpu = auto_cpu(cpus)) < 0) {
      how = "auto: no cpu_capacity or cpu_core list (not pinned)";
      return -1;
    }
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpu_capacity");
    long capacity = -1;
    source = f >> capacity ? "auto: highest cpu_capacity" : "auto: cpu_core (hybrid P-cores)";
  }
#endif
  const cvc::pin_result r = cvc::pin_current_thread(cpu);
  ps.cpu = r.cpu;
  ps.sibling = r.siblings;
#if defined(__linux__)
  how = source + (r.cpu < 0 ? " (sched_setaffinity failed)" : ""); // the words it always had
#else
  // An explicit CPU to the library: auto's words are the bench's own.
  how = automatic && r.how.rfind("explicit:", 0) == 0 ? "auto:" + r.how.substr(9) : r.how;
#endif
  return ps.cpu;
}

// While alive, the calling thread runs on the process's whole mask, so threads it starts don't
// inherit the driver's pin (Linux; a no-op elsewhere, where they don't). It then gives the thread
// back the mask it found: a driver unpinned for its point (driver_unpinned_for_point) stays so.
struct unpinned_scope {
  bool active = false;
#if defined(__linux__)
  cpu_set_t found{};
#endif
  unpinned_scope() {
#if defined(__linux__)
    const pin_state &ps = pinning();
    if (ps.cpu >= 0 && ps.have_orig && sched_getaffinity(0, sizeof found, &found) == 0)
      active = set_thread_mask(0, ps.orig);
#endif
  }
  ~unpinned_scope() {
#if defined(__linux__)
    if (active)
      set_thread_mask(0, found);
#endif
  }
  unpinned_scope(const unpinned_scope &) = delete;
  unpinned_scope &operator=(const unpinned_scope &) = delete;
};

// Linux: give every thread but the caller the process's whole mask again, undoing the pin that
// threads started from the driver inherited. Called as a region begins, outside its clocks.
void widen_other_threads() {
#if defined(__linux__)
  const pin_state &ps = pinning();
  if (ps.cpu < 0 || !ps.have_orig)
    return;
  const pid_t self = static_cast<pid_t>(syscall(SYS_gettid));
  DIR *d = opendir("/proc/self/task");
  if (!d)
    return;
  while (dirent *e = readdir(d)) {
    if (e->d_name[0] == '.')
      continue;
    const pid_t tid = static_cast<pid_t>(std::atoi(e->d_name));
    if (tid != self)
      set_thread_mask(tid, ps.orig);
  }
  closedir(d);
#endif
}

// For a scenario whose driver starts threads inside the region: drop the driver's pin for its
// points (Linux), so they don't all inherit one CPU. Restored by the destructor.
struct driver_unpinned_for_point {
  bool active = false;
  explicit driver_unpinned_for_point(bool spawns) {
#if defined(__linux__)
    const pin_state &ps = pinning();
    if (spawns && ps.cpu >= 0 && ps.have_orig)
      active = set_thread_mask(0, ps.orig);
#else
    (void)spawns;
#endif
  }
  ~driver_unpinned_for_point() {
#if defined(__linux__)
    if (active)
      set_thread_mask(0, single_cpu(pinning().cpu));
#endif
  }
  driver_unpinned_for_point(const driver_unpinned_for_point &) = delete;
  driver_unpinned_for_point &operator=(const driver_unpinned_for_point &) = delete;
};

std::string raise_priority() {
#if defined(_WIN32)
  if (!SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS))
    return "SetPriorityClass failed";
  return "high";
#else
  errno = 0;
  if (setpriority(PRIO_PROCESS, 0, -10) != 0)
    return "setpriority(-10) failed (needs privileges)";
  return "nice -10";
#endif
}

std::string compiler_name() {
#if defined(__clang__)
  return std::string("clang ") + __clang_version__;
#elif defined(_MSC_VER)
  return "msvc " + std::to_string(_MSC_FULL_VER);
#elif defined(__GNUC__)
  return std::string("gcc ") + __VERSION__;
#else
  return "unknown";
#endif
}

// ---------------------------------------------------------------------------------------------
// JSON output
// ---------------------------------------------------------------------------------------------

std::string json_str(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      o += "\\\"";
      break;
    case '\\':
      o += "\\\\";
      break;
    case '\n':
      o += "\\n";
      break;
    case '\r':
      o += "\\r";
      break;
    case '\t':
      o += "\\t";
      break;
    default:
      if (c < 0x20) {
        char b[8];
        std::snprintf(b, sizeof b, "\\u%04x", c);
        o += b;
      } else {
        o += static_cast<char>(c);
      }
    }
  }
  return o + "\"";
}

std::string json_num(double v) {
  if (!std::isfinite(v))
    return "null";
  char b[64];
  std::snprintf(b, sizeof b, "%.6g", v);
  return b;
}

// An object built in field order.
struct jobj {
  std::string body;
  jobj &raw(const std::string &k, const std::string &v) {
    if (!body.empty())
      body += ", ";
    body += json_str(k) + ": " + v;
    return *this;
  }
  jobj &i(const std::string &k, int64_t v) { return raw(k, std::to_string(v)); }
  jobj &d(const std::string &k, double v) { return raw(k, json_num(v)); }
  jobj &s(const std::string &k, const std::string &v) { return raw(k, json_str(v)); }
  jobj &b(const std::string &k, bool v) { return raw(k, v ? "true" : "false"); }
  std::string str() const { return "{" + body + "}"; }
};

// An integer in canonical form ("0", "12", "-3"; not "010" or "-0"), which JSON can carry as a
// number as written.
bool is_integer(const std::string &s) {
  if (s.empty())
    return false;
  std::size_t i = s[0] == '-' ? 1 : 0;
  if (i == s.size())
    return false;
  if (s[i] == '0' && (s.size() > i + 1 || i == 1))
    return false;
  for (; i < s.size(); ++i)
    if (s[i] < '0' || s[i] > '9')
      return false;
  return true;
}

// The nearest-rank q-quantile of sorted `v`. The one definition behind the JSON percentiles and
// the stdout line.
int64_t pct_at(const std::vector<int64_t> &v, double q) {
  const std::size_t r = static_cast<std::size_t>(std::ceil(q * double(v.size())));
  return v[std::min(v.size() - 1, r == 0 ? 0 : r - 1)];
}

// p50/p90/p99/max of `v` (nearest rank), in its units.
jobj percentiles(std::vector<int64_t> v) {
  jobj o;
  if (v.empty())
    return o;
  std::sort(v.begin(), v.end());
  o.i("p50", pct_at(v, 0.50))
      .i("p90", pct_at(v, 0.90))
      .i("p99", pct_at(v, 0.99))
      .i("max", v.back());
  o.i("n", static_cast<int64_t>(v.size()));
  return o;
}

// ---------------------------------------------------------------------------------------------
// The in-process sampler (--sample; docs/STATE_EXEC_BENCH.md, "Profiling"). Windows x64 only: WPR,
// xperf and the Visual Studio profiler need elevation, this needs nothing. While a sampled rep's
// measured region runs, a thread of its own suspends the driver every --sample-us, unwinds its
// stack in place (RtlLookupFunctionEntry + RtlVirtualUnwind) into a ring allocated up front, and
// resumes it. Nothing it does while the driver is suspended allocates, locks or prints: the driver
// may hold the heap lock. A second thread resumes the driver if one sample holds it over 50 ms (a
// lock the unwinder needs, held by the suspended driver) and turns sampling off for the region.
// After the region, with the driver running freely, DbgHelp (loaded then and unloaded once the
// rep's files are written) symbolizes the stacks into a folded file (flamegraph.pl, speedscope)
// and a top list. Without --sample none of this exists: no thread, no buffer, no dbghelp.dll, one
// false bool per region.
// ---------------------------------------------------------------------------------------------

struct sampler_opts {
  std::string prefix; // output file prefix; "" = no sampling
  int64_t interval_us = 1000;
  int depth = 64;
  bool all_reps = false;
};

#if defined(_WIN32) && defined(_M_X64) && defined(_MSC_VER)
#define BENCH_SAMPLER 1
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

int64_t qpc_freq() {
  static const int64_t f = [] {
    LARGE_INTEGER x;
    QueryPerformanceFrequency(&x);
    return x.QuadPart;
  }();
  return f;
}

// [base, end) of a loaded module, from its PE header; {0, 0} when it isn't loaded.
std::pair<uintptr_t, uintptr_t> module_range(const wchar_t *name) {
  const auto *base = reinterpret_cast<const unsigned char *>(GetModuleHandleW(name));
  if (!base)
    return {0, 0};
  const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  return {uintptr_t(base), uintptr_t(base) + nt->OptionalHeader.SizeOfImage};
}

// Unwind *ctx (the suspended driver's context) in place, writing up to `depth` code addresses to
// out. RtlVirtualUnwind where the function has unwind info; the top frame alone may be a leaf
// without any, whose return address is at [RSP]. A deeper frame without unwind info is not a leaf,
// so the walk stops there (*stopped) instead of following a guessed PC, which would also send
// RtlLookupFunctionEntry down its slow path (the dynamic function tables, under a lock). Its own
// reads stay in [the suspended RSP, hi), off the stack's guard page. It stops at a null RIP, at an
// RSP that fails to grow, and as soon as *busy no longer holds gen (the watchdog resumed the
// driver, so the stack is live again). Allocates nothing and takes no lock of its own; a stack torn
// under it can still fault, and __try turns that into a short stack, so this function holds no
// C++ objects.
int unwind_into(CONTEXT *ctx, uint64_t *out, int depth, uint64_t hi,
                const std::atomic<uint64_t> *busy, uint64_t gen, bool *truncated, bool *stopped) {
  int n = 0;
  *truncated = *stopped = false;
  const DWORD64 lo = ctx->Rsp;
  UNWIND_HISTORY_TABLE history; // caches function entries across the frames of this one sample
  std::memset(&history, 0, sizeof history);
  __try {
    for (;;) {
      if (busy->load(std::memory_order_acquire) != gen)
        break;
      const DWORD64 pc = ctx->Rip;
      if (pc < 0x10000)
        break;
      if (n == depth) {
        *truncated = true;
        break;
      }
      out[n++] = pc;
      const DWORD64 sp = ctx->Rsp;
      DWORD64 image = 0;
      PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(pc, &image, &history);
      if (f) {
        PVOID data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, pc, f, ctx, &data, &frame, nullptr);
      } else if (n == 1) {
        if (sp < lo || sp + 8 > hi)
          break;
        ctx->Rip = *reinterpret_cast<const DWORD64 *>(sp);
        ctx->Rsp = sp + 8;
      } else {
        *stopped = true;
        break;
      }
      if (ctx->Rsp <= sp || ctx->Rsp > hi)
        break;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  return n;
}

// The start of the function holding pc, from its image's .pdata (following chained and indirect
// entries back to the primary one), or 0 for a leaf without unwind info.
uint64_t function_start(uint64_t pc) {
  DWORD64 image = 0;
  const RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(pc, &image, nullptr);
  for (int i = 0; f && i < 16; ++i) {
    if (f->UnwindData & 1) { // indirect: it points at another entry
      f = reinterpret_cast<const RUNTIME_FUNCTION *>(image + (f->UnwindData & ~DWORD(1)));
      continue;
    }
    const auto *ui = reinterpret_cast<const unsigned char *>(image + f->UnwindData);
    if (!((ui[0] >> 3) & UNW_FLAG_CHAININFO))
      return image + f->BeginAddress;
    const unsigned codes = (ui[2] + 1u) & ~1u; // the chained entry follows the (even) codes
    f = reinterpret_cast<const RUNTIME_FUNCTION *>(ui + 4 + 2 * codes);
  }
  return 0;
}

// Whether a system-call stub blocks (a wait, a sleep, a completion-port dequeue) rather than
// returning once its work is done (NtQueryInformationThread, NtAllocateVirtualMemory,
// NtYieldExecution, ...). name is the stub's export: Nt/Zw in ntdll, NtUser/NtGdi in win32u.
bool blocking_stub(std::string name) {
  if (name.compare(0, 2, "Nt") == 0 || name.compare(0, 2, "Zw") == 0)
    name.erase(0, 2);
  if (name.compare(0, 4, "User") == 0)
    name.erase(0, 4);
  for (const char *w :
       {"Wait", "SignalAndWait", "DelayExecution", "RemoveIoCompletion", "ReplyWait", "MsgWait"})
    if (name.compare(0, std::strlen(w), w) == 0)
      return true;
  return false;
}

// The name of the last export at or below addr in the module at base, from its export directory
// (no DbgHelp): ntdll and win32u export every system-call stub. Zw and Nt share an address; either
// name may come back.
std::string export_below(uintptr_t base, uintptr_t addr) {
  if (!base)
    return {};
  const auto *b = reinterpret_cast<const unsigned char *>(base);
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(
      b + reinterpret_cast<const IMAGE_DOS_HEADER *>(b)->e_lfanew);
  const IMAGE_DATA_DIRECTORY &d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (!d.VirtualAddress)
    return {};
  const auto *ed = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(b + d.VirtualAddress);
  const auto *names = reinterpret_cast<const DWORD *>(b + ed->AddressOfNames);
  const auto *ords = reinterpret_cast<const WORD *>(b + ed->AddressOfNameOrdinals);
  const auto *funcs = reinterpret_cast<const DWORD *>(b + ed->AddressOfFunctions);
  const uintptr_t rva = addr - base;
  DWORD best = 0;
  const char *name = "";
  for (DWORD i = 0; i < ed->NumberOfNames; ++i)
    if (const DWORD f = funcs[ords[i]]; f <= rva && f >= best) {
      best = f;
      name = reinterpret_cast<const char *>(b + names[i]);
    }
  return name;
}

std::string narrow(const std::wstring &w) {
  if (w.empty())
    return {};
  const int n =
      WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring module_path(HMODULE m) {
  wchar_t buf[MAX_PATH * 2];
  const DWORD n = GetModuleFileNameW(m, buf, DWORD(std::size(buf)));
  return std::wstring(buf, n);
}

std::wstring dir_of(const std::wstring &path) {
  const auto slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// A symbol as the folded files show it: without "cvc::state_exec::", with long template argument
// lists cut to <...> and std::string spelled so, and with no ';' (the folded format's separator).
std::string short_symbol(std::string s) {
  const auto erase_all = [&s](const std::string &what, const std::string &with) {
    for (std::size_t p; (p = s.find(what)) != std::string::npos;)
      s.replace(p, what.size(), with);
  };
  erase_all("cvc::state_exec::", "");
  erase_all("`anonymous namespace'::", "");
  erase_all("std::basic_string<char,std::char_traits<char>,std::allocator<char> >", "std::string");
  const auto ends_with = [](const std::string &a, const char *b) {
    const std::size_t n = std::strlen(b);
    return a.size() >= n && a.compare(a.size() - n, n, b) == 0;
  };
  std::string out;
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] != '<' || ends_with(out, "operator") || ends_with(out, "operator<")) {
      out += s[i] == ';' ? ':' : s[i];
      ++i;
      continue;
    }
    int depth = 0;
    std::size_t j = i;
    for (; j < s.size(); ++j) {
      depth += s[j] == '<' ? 1 : s[j] == '>' ? -1 : 0;
      if (depth == 0)
        break;
    }
    if (j >= s.size()) { // unbalanced (DbgHelp cut a long name short)
      out += "<...>";
      break;
    }
    const std::string inner = s.substr(i + 1, j - i - 1);
    out += inner.size() > 24 && inner.compare(0, 7, "lambda_") != 0
               ? std::string("<...>")
               : "<" + short_symbol(inner) + ">";
    i = j + 1;
  }
  return out;
}

// The DbgHelp entry points the sampler uses, resolved at run time: a load-time import would load
// dbghelp.dll into every run, sampled or not.
struct dbghelp_api {
  HMODULE dll = LoadLibraryW(L"dbghelp.dll");
  decltype(&SymGetOptions) get_options = nullptr;
  decltype(&SymSetOptions) set_options = nullptr;
  decltype(&SymInitializeW) initialize = nullptr;
  decltype(&SymCleanup) cleanup = nullptr;
  decltype(&SymGetModuleBase64) module_base = nullptr;
  decltype(&SymFromAddr) from_addr = nullptr;
  decltype(&SymGetLineFromAddr64) line_from_addr = nullptr;
  dbghelp_api() {
    if (!dll)
      return;
    load(get_options, "SymGetOptions");
    load(set_options, "SymSetOptions");
    load(initialize, "SymInitializeW");
    load(cleanup, "SymCleanup");
    load(module_base, "SymGetModuleBase64");
    load(from_addr, "SymFromAddr");
    load(line_from_addr, "SymGetLineFromAddr64");
  }
  dbghelp_api(const dbghelp_api &) = delete;
  dbghelp_api &operator=(const dbghelp_api &) = delete;
  ~dbghelp_api() {
    if (dll)
      FreeLibrary(dll);
  }
  bool ok() const {
    return get_options && set_options && initialize && cleanup && module_base && from_addr &&
           line_from_addr;
  }

private:
  template <class F> void load(F &fn, const char *name) {
    fn = reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(dll, name)));
  }
};
#endif

class sampler {
public:
  sampler() = default;
  sampler(const sampler &) = delete;
  sampler &operator=(const sampler &) = delete;
  ~sampler() {
#if defined(BENCH_SAMPLER)
    stop_threads();
#endif
  }

  bool on() const { return on_; }
  const sampler_opts &opts() const { return o_; }

  // From main on the driver thread, before it is pinned (the threads start floating; avoid_cpus
  // then keeps them off the driver's CPU). Returns the header line, or why sampling stays off.
  std::string start(const sampler_opts &o) {
    o_ = o;
#if defined(BENCH_SAMPLER)
    // 4 Mi frame slots (32 MB at most) for at most 1 Mi samples, faulted in now so no region's
    // working set pays for them.
    cap_ = std::clamp<int64_t>((int64_t(1) << 22) / o.depth, 1024, int64_t(1) << 20);
    const std::size_t fbytes = std::size_t(cap_) * std::size_t(o.depth) * sizeof(uint64_t);
    frames_ = static_cast<uint64_t *>(
        VirtualAlloc(nullptr, fbytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    hdrs_ = static_cast<hdr *>(VirtualAlloc(nullptr, std::size_t(cap_) * sizeof(hdr),
                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!frames_ || !hdrs_)
      return "--sample: cannot allocate the sample ring; sampling off";
    std::memset(frames_, 0, fbytes);
    std::memset(hdrs_, 0, std::size_t(cap_) * sizeof(hdr));
    if (!open_driver())
      return "--sample: OpenThread on the driver failed; sampling off";
    ntdll_ = module_range(L"ntdll.dll");
    win32u_ = module_range(L"win32u.dll");
    interval_ticks_ = std::max<int64_t>(1, o.interval_us * qpc_freq() / 1000000);
    limit_ticks_ = qpc_freq() / 20; // 50 ms
    go_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    go_wd_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    idle_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!go_ || !go_wd_ || !idle_)
      return "--sample: CreateEvent failed; sampling off";
    sampler_th_ = std::thread([this] { sample_main(); });
    WaitForSingleObject(idle_, INFINITE); // calibrated
    watch_th_ = std::thread([this] { watch_main(); });
    on_ = true;
    char b[512];
    std::snprintf(b, sizeof b,
                  "sampling the driver every %lld us (%s: calibrated mean %.0f us%s%s), depth %d, "
                  "ring %lld samples, %s, to ",
                  static_cast<long long>(o.interval_us), timer_name(), calibrated_us_,
                  rejected_.empty() ? "" : "; ", rejected_.c_str(), o.depth,
                  static_cast<long long>(cap_),
                  o.all_reps ? "every measured rep" : "the first measured rep");
    return b + o.prefix + ".*";
#else
    return "--sample is Windows x64 only (an in-process SuspendThread/RtlVirtualUnwind sampler); "
           "on Linux use perf (perf record -F 999 -g --call-graph dwarf -- state_exec_bench ...). "
           "Continuing unsampled";
#endif
  }

  // From main once the driver is pinned to cpu (-1: not pinned): moves both threads off it and its
  // SMT siblings, so the time-critical sampler (spinning, with the QPC fallback) never takes the
  // driver's core. Returns what to add to the header line.
  std::string avoid_cpus(int cpu, const std::string &siblings) {
#if defined(BENCH_SAMPLER)
    if (!on_ || cpu < 0 || cpu >= 64)
      return "";
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys))
      return "";
    DWORD_PTR mask = proc & ~(DWORD_PTR(1) << cpu);
    for (const char *p = siblings.c_str(); *p;) {
      char *end = nullptr;
      const long c = std::strtol(p, &end, 10);
      if (end == p)
        break;
      if (c >= 0 && c < 64)
        mask &= ~(DWORD_PTR(1) << c);
      p = *end == ',' ? end + 1 : end;
    }
    if (!mask)
      return "; the sampler shares the driver's CPU (no other is available)";
    const bool ok = SetThreadAffinityMask(sampler_th_.native_handle(), mask) != 0 &&
                    SetThreadAffinityMask(watch_th_.native_handle(), mask) != 0;
    if (!ok)
      return "; could not keep the sampler off the driver's CPU";
    return siblings.empty() ? "; sampler kept off the driver's CPU"
                            : "; sampler kept off the driver's CPU and its SMT sibling";
#else
    (void)cpu;
    (void)siblings;
    return "";
#endif
  }

  // Whether the next measured region is sampled; arming clears the previous samples.
  void arm(bool a) {
    armed_ = a && on_;
#if defined(BENCH_SAMPLER)
    if (armed_) {
      kept_ = failed_ = regions_ = region_ticks_ = 0;
      held_n_ = held_ticks_ = held_max_ = 0;
      tripped_ = false;
      warning_.clear();
      win32u_ = module_range(L"win32u.dll"); // it may have loaded since the last rep
      if (!open_driver()) {
        warning_ = "OpenThread on the driver failed";
        armed_ = false;
      }
    }
#endif
  }

  // The meter calls these: begin just before its clocks start, stop right after they stop, join
  // after its last probe (it waits for the sampler to go idle).
  void region_begin() {
    if (!armed_)
      return;
#if defined(BENCH_SAMPLER)
    if (GetCurrentThreadId() != driver_tid_) {
      warning_ = "the measured region began on another thread than the rep";
      return;
    }
    stack_hi_ = reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB *>(NtCurrentTeb())->StackBase);
    busy_ = 0;
    ++regions_;
    joining_ = true;
    // The timeBeginPeriod(1) fallback raises the system timer rate for the region only: on for
    // the whole run, it would make every rep's 1 ms sleeps last 1 ms.
    if (timer_ == timer_kind::sleep && begin_period_)
      period_on_ = begin_period_(1) == 0;
    region_t0_ = qpc_now();
    sampling_ = true;
    active_ = true;
    SetEvent(go_);
    SetEvent(go_wd_);
#endif
  }
  void region_stop() {
#if defined(BENCH_SAMPLER)
    if (active_) {
      active_ = false;
      region_ticks_ += qpc_now() - region_t0_;
    }
#endif
  }
  void region_join() {
#if defined(BENCH_SAMPLER)
    if (!joining_)
      return;
    joining_ = false;
    if (WaitForSingleObject(idle_, 5000) != WAIT_OBJECT_0) {
      warning_ = "the sampler thread did not go idle within 5 s; sampling off for the run";
      stuck_ = true;
      on_ = armed_ = false;
    }
    if (period_on_) {
      end_period_(1);
      period_on_ = false;
    }
#endif
  }

  // After a sampled rep, on the driver: copy its samples out of the ring and return the record's
  // sample fields. finish() writes the files at the end of the run: DbgHelp loaded here would keep
  // its PDBs (over 100 MB with cvc.pdb) and their handles in every later record's figures, and in
  // the per-process peaks for good.
  jobj write(const std::string &stem, const std::string &title) {
    jobj j;
    j.b("sampled", true);
#if defined(BENCH_SAMPLER)
    if (!regions_ || stuck_) { // stuck: the sampler may still be writing the ring
      j.s("sample_warning", warning_.empty() ? "no measured region ran" : warning_);
      return j;
    }
    pending_rep p;
    p.stem = stem;
    p.title = title;
    const int64_t kept = std::min(kept_, cap_);
    const int64_t first = kept_ > cap_ ? kept_ % cap_ : 0;
    p.hdrs.reserve(std::size_t(kept));
    int64_t t_first = 0, t_last = 0;
    for (int64_t k = 0; k < kept; ++k) {
      const int64_t slot = (first + k) % cap_;
      hdr h = hdrs_[slot];
      const uint64_t *f = frames_ + slot * o_.depth;
      if (k == 0)
        t_first = h.qpc;
      t_last = h.qpc;
      if (h.flags & f_syscall) {
        // A wait or another system call, by the stub's export name (no DbgHelp needed).
        auto it = stub_blocks_.find(f[0]);
        if (it == stub_blocks_.end()) {
          const auto &m = f[0] >= ntdll_.first && f[0] < ntdll_.second ? ntdll_ : win32u_;
          it = stub_blocks_.emplace(f[0], blocking_stub(export_below(m.first, f[0]))).first;
        }
        if (it->second) {
          h.flags |= f_wait;
          ++p.waiting;
        } else {
          ++p.in_syscall;
        }
      }
      p.truncated += h.flags & f_truncated ? 1 : 0;
      p.stopped += h.flags & f_stopped ? 1 : 0;
      p.frames.insert(p.frames.end(), f, f + h.n);
      p.hdrs.push_back(h);
    }
    const double tick_us = 1e6 / double(qpc_freq());
    p.kept = kept;
    p.mean_us = kept > 1 ? double(t_last - t_first) * tick_us / double(kept - 1) : 0.0;
    p.region_ms = double(region_ticks_) * tick_us / 1e3;
    p.held_mean_us = held_n_ ? double(held_ticks_) * tick_us / double(held_n_) : 0.0;
    p.held_max_us = double(held_max_) * tick_us;
    p.failed = failed_;
    p.overwritten = kept_ > cap_ ? kept_ - cap_ : 0;
    if (tripped_) {
      char b[200];
      std::snprintf(b, sizeof b,
                    "a sample held the driver suspended over 50 ms (%.1f ms); the driver was "
                    "resumed and sampling stopped for the rest of the region",
                    double(trip_ticks_.load()) * tick_us / 1e3);
      warning_ = b;
    }
    p.warning = warning_;
    j.s("sample_file", stem + ".folded").s("sample_top_file", stem + ".top.txt");
    j.i("samples", kept).i("samples_waiting", p.waiting).i("samples_syscall", p.in_syscall);
    j.d("sample_interval_us", p.mean_us);
    j.s("sample_timer", timer_name()).i("sample_depth", o_.depth);
    j.d("sample_held_us_mean", p.held_mean_us).d("sample_held_us_max", p.held_max_us);
    if (p.truncated)
      j.i("samples_truncated", p.truncated);
    if (p.stopped)
      j.i("samples_unwind_stopped", p.stopped);
    if (p.failed)
      j.i("samples_failed", p.failed);
    if (p.overwritten)
      j.i("samples_overwritten", p.overwritten);
    if (!warning_.empty()) {
      j.s("sample_warning", warning_);
      std::fprintf(stderr, "state_exec_bench: warning: sampling: %s\n", warning_.c_str());
    }
    std::printf("    sampled: %lld samples, mean interval %.0f us, driver held %.1f us mean / %.0f "
                "us max per sample, %.1f%% waiting -> %s.folded (written at the end of the run)\n",
                static_cast<long long>(kept), p.mean_us, p.held_mean_us, p.held_max_us,
                kept ? 100.0 * double(p.waiting) / double(kept) : 0.0, stem.c_str());
    pending_.push_back(std::move(p));
#else
    (void)stem;
    (void)title;
#endif
    return j;
  }

  // At the end of the run, every point measured: symbolize the sampled reps' stacks and write
  // their <stem>.folded and <stem>.top.txt.
  void finish() {
#if defined(BENCH_SAMPLER)
    if (pending_.empty())
      return;
    symbols sy;
    if (!sy.error.empty())
      std::fprintf(stderr, "state_exec_bench: warning: sampling: %s\n", sy.error.c_str());
    int written = 0;
    for (const pending_rep &p : pending_)
      written += write_files(sy, p) ? 1 : 0;
    std::printf("[state_exec_bench] wrote the sample files of %d sampled rep%s, %s.*\n", written,
                written == 1 ? "" : "s", o_.prefix.c_str());
    if (written < int(pending_.size()))
      std::fprintf(stderr,
                   "state_exec_bench: warning: sampling: %d sampled reps' files could not "
                   "be written\n",
                   int(pending_.size()) - written);
    pending_.clear();
#endif
  }

private:
  bool on_ = false, armed_ = false;
  sampler_opts o_;
#if defined(BENCH_SAMPLER)
  struct hdr {
    int64_t qpc;
    uint32_t n, flags;
  };
  // f_wait: a syscall stub that blocks, set by write() from the stub's export name.
  enum : uint32_t { f_syscall = 1, f_truncated = 2, f_stopped = 4, f_wait = 8 };
  enum class timer_kind { hr, sleep, spin };

  struct sym_entry {
    std::string label, module; // label: as shown; module: its file name
    std::string name;          // the short symbol alone (a syscall stub's export name)
  };
  // DbgHelp, on the driver thread between regions only (DbgHelp is single-threaded). One per
  // write(): its destructor unloads the PDBs and dbghelp.dll.
  struct symbols {
    dbghelp_api api;
    HANDLE proc = GetCurrentProcess();
    bool ok = false;
    std::string error; // why frames are named module+offset, if they are
    std::unordered_map<uint64_t, int> by_addr, line_by_addr;
    std::vector<sym_entry> funcs;
    std::map<std::string, int> by_key;     // module + '\n' + full name -> funcs index
    std::map<std::string, int> label_uses; // how many functions show a short label
    std::vector<std::string> lines;
    std::map<std::string, int> by_line;
    std::unordered_map<uint64_t, std::string> modules; // base -> file name
    std::wstring exe_dir;
    std::string exe_name;

    symbols() {
      const std::wstring exe = module_path(nullptr);
      exe_dir = dir_of(exe);
      exe_name = narrow(exe.substr(exe_dir.size() + (exe_dir.empty() ? 0 : 1)));
      if (!api.ok()) {
        error = "cannot load dbghelp.dll; frames are named module+offset";
        return;
      }
      api.set_options(api.get_options() | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS |
                      SYMOPT_LOAD_LINES);
      // The exe's directory and the directory of the cvc.dll the loader found on PATH.
      std::wstring path = exe_dir;
      std::wstring cvc;
      if (HMODULE m = GetModuleHandleW(L"cvc.dll"))
        cvc = module_path(m);
      else {
        wchar_t buf[MAX_PATH * 2];
        const DWORD n =
            SearchPathW(nullptr, L"cvc.dll", nullptr, DWORD(std::size(buf)), buf, nullptr);
        if (n && n < std::size(buf))
          cvc.assign(buf, n);
      }
      if (!cvc.empty() && _wcsicmp(dir_of(cvc).c_str(), exe_dir.c_str()) != 0)
        path += L";" + dir_of(cvc);
      // An explicit search path replaces DbgHelp's default, so keep the user's symbol paths (a
      // symbol server there names ntdll's internals instead of their nearest export).
      for (const wchar_t *var : {L"_NT_SYMBOL_PATH", L"_NT_ALT_SYMBOL_PATH"}) {
        wchar_t buf[4096];
        const DWORD n = GetEnvironmentVariableW(var, buf, DWORD(std::size(buf)));
        if (n && n < std::size(buf))
          path += L";" + std::wstring(buf, n);
      }
      ok = api.initialize(proc, path.c_str(), TRUE) != FALSE;
      if (!ok)
        error = "SymInitialize failed (error " + std::to_string(GetLastError()) +
                "); frames are named module+offset";
    }
    ~symbols() {
      if (ok)
        api.cleanup(proc);
    }
    symbols(const symbols &) = delete;
    symbols &operator=(const symbols &) = delete;

    // One entry per (module, full name); a short label that two of them share gets " #2", ... on
    // the later ones, so overloads and <...> instantiations stay apart.
    int intern(const std::string &key, std::string label, const std::string &module,
               const std::string &name) {
      if (const auto it = by_key.find(key); it != by_key.end())
        return it->second;
      if (const int uses = ++label_uses[label]; uses > 1)
        label += " #" + std::to_string(uses);
      const int id = int(funcs.size());
      funcs.push_back({label, module, name});
      by_key.emplace(key, id);
      return id;
    }
    int synthetic(const std::string &label, const std::string &module) {
      return intern("\n" + label, label, module, label);
    }
    std::string module(uint64_t addr, uint64_t *base) {
      *base = ok ? api.module_base(proc, addr) : 0;
      if (!*base) {
        HMODULE m = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(addr), &m))
          *base = reinterpret_cast<uint64_t>(m);
      }
      if (!*base)
        return "?";
      auto it = modules.find(*base);
      if (it == modules.end()) {
        std::string name = narrow(module_path(reinterpret_cast<HMODULE>(*base)));
        name = name.substr(name.find_last_of("\\/") + 1);
        it = modules.emplace(*base, name.empty() ? "?" : name).first;
      }
      return it->second;
    }
    int func(uint64_t addr) {
      if (const auto it = by_addr.find(addr); it != by_addr.end())
        return it->second;
      alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 1024];
      auto *si = reinterpret_cast<SYMBOL_INFO *>(buf);
      std::memset(si, 0, sizeof(SYMBOL_INFO));
      si->SizeOfStruct = sizeof(SYMBOL_INFO);
      si->MaxNameLen = 1024;
      DWORD64 disp = 0;
      uint64_t base = 0;
      const std::string mod = module(addr, &base);
      std::string key, label, name;
      char b[96];
      if (ok && api.from_addr(proc, addr, &disp, si)) {
        key = std::string(si->Name, std::min<ULONG>(si->NameLen, 1023));
        name = short_symbol(key);
        if (si->Flags & SYMFLAG_EXPORT) {
          // No PDB, so this is the nearest export below addr. When .pdata puts the start of the
          // function holding addr elsewhere, it is an internal function: name it by its start.
          const uint64_t start = function_start(addr);
          if (start > si->Address) {
            std::snprintf(b, sizeof b, "+0x%llx",
                          static_cast<unsigned long long>(start - si->Address));
            name += b;
          } else if (start && start < si->Address) {
            std::snprintf(b, sizeof b, "fn+0x%llx", static_cast<unsigned long long>(start - base));
            name = b;
          }
          key = name;
        }
        // System and runtime modules carry their name, the bench's and cvc's code doesn't.
        label =
            _stricmp(mod.c_str(), "cvc.dll") == 0 || _stricmp(mod.c_str(), exe_name.c_str()) == 0
                ? name
                : mod.substr(0, mod.find_last_of('.')) + "!" + name;
      } else {
        if (base)
          std::snprintf(b, sizeof b, "%s+0x%llx", mod.c_str(),
                        static_cast<unsigned long long>(addr - base));
        else
          std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(addr));
        key = label = name = b;
      }
      const int id = intern(mod + "\n" + key, label, mod, name);
      by_addr.emplace(addr, id);
      return id;
    }
    // "dir/file.cpp:123" for addr, or -1.
    int line(uint64_t addr) {
      if (const auto it = line_by_addr.find(addr); it != line_by_addr.end())
        return it->second;
      IMAGEHLP_LINE64 ln{};
      ln.SizeOfStruct = sizeof ln;
      DWORD disp = 0;
      int id = -1;
      if (ok && api.line_from_addr(proc, addr, &disp, &ln) && ln.FileName) {
        std::string file = ln.FileName;
        std::replace(file.begin(), file.end(), '\\', '/');
        const auto last = file.find_last_of('/');
        if (last != std::string::npos && last > 0) {
          const auto prev = file.find_last_of('/', last - 1);
          if (prev != std::string::npos)
            file = file.substr(prev + 1);
        }
        const std::string key = file + ":" + std::to_string(ln.LineNumber);
        const auto [it, fresh] = by_line.emplace(key, int(lines.size()));
        if (fresh)
          lines.push_back(key);
        id = it->second;
      }
      line_by_addr.emplace(addr, id);
      return id;
    }
  };

  // One sampled rep's stacks, copied out of the ring by write(), and its figures.
  struct pending_rep {
    std::string stem, title, warning;
    std::vector<hdr> hdrs;
    std::vector<uint64_t> frames; // hdrs[i].n frames each, leaf first
    int64_t kept = 0, waiting = 0, in_syscall = 0, truncated = 0, stopped = 0, failed = 0;
    int64_t overwritten = 0;
    double mean_us = 0, region_ms = 0, held_mean_us = 0, held_max_us = 0;
  };

  // Symbolize p and write <stem>.folded and <stem>.top.txt. Returns whether both were written.
  bool write_files(symbols &sy, const pending_rep &p) {
    std::map<std::string, int64_t> folded;
    std::unordered_map<int, int64_t> self, incl;
    std::map<std::pair<int, int>, int64_t> line_self; // (line, function) -> samples
    std::map<std::string, int64_t> waits_by_caller;
    std::vector<int> ids;
    std::size_t at = 0;
    for (const hdr &h : p.hdrs) {
      const uint64_t *f = p.frames.data() + at;
      at += h.n;
      ids.clear();
      for (uint32_t i = 0; i < h.n; ++i) // a return address points past its call: look up addr-1
        ids.push_back(sy.func(i == 0 ? f[i] : f[i] - 1));
      const bool wait = h.flags & f_wait, call = (h.flags & f_syscall) && !wait;
      std::string stack = h.flags & f_truncated ? "[truncated]"
                          : h.flags & f_stopped ? "[unwind stopped]"
                                                : "";
      for (std::size_t i = ids.size(); i-- > 0;)
        stack += (stack.empty() ? "" : ";") + sy.funcs[std::size_t(ids[i])].label;
      stack += wait ? ";[waiting]" : call ? ";[syscall]" : "";
      ++folded[stack];
      const sym_entry leaf = sy.funcs[std::size_t(ids[0])];
      if (wait) {
        // Who waited: the first frame outside the system's wait wrappers.
        std::string caller = "?";
        for (int id : ids) {
          const std::string &m = sy.funcs[std::size_t(id)].module;
          if (_stricmp(m.c_str(), "ntdll.dll") != 0 && _stricmp(m.c_str(), "KERNELBASE.dll") != 0 &&
              _stricmp(m.c_str(), "KERNEL32.DLL") != 0 && _stricmp(m.c_str(), "win32u.dll") != 0) {
            caller = sy.funcs[std::size_t(id)].label;
            break;
          }
        }
        ++waits_by_caller[caller];
        ++self[sy.synthetic("[waiting] " + leaf.label, leaf.module)];
      } else if (call) {
        ++self[sy.synthetic("[syscall] " + leaf.label, leaf.module)];
      } else {
        ++self[ids[0]];
      }
      const int l = sy.line(f[0]);
      if (l >= 0)
        ++line_self[{l, ids[0]}];
      std::sort(ids.begin(), ids.end());
      ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
      for (int id : ids)
        ++incl[id];
    }

    const std::string folded_path = p.stem + ".folded", top_path = p.stem + ".top.txt";
    bool wrote = false;
    if (std::FILE *out = std::fopen(folded_path.c_str(), "wb")) {
      for (const auto &[stack, n] : folded)
        std::fprintf(out, "%s %lld\n", stack.c_str(), static_cast<long long>(n));
      wrote = std::fclose(out) == 0;
    }
    std::FILE *out = std::fopen(top_path.c_str(), "wb");
    if (!out)
      return false;
    const int64_t kept = p.kept;
    const auto pct = [kept](int64_t n) { return kept ? 100.0 * double(n) / double(kept) : 0.0; };
    std::fprintf(out, "%s\n", p.title.c_str());
    std::fprintf(out,
                 "samples %lld over %.1f ms of region, mean interval %.1f us (asked %lld us, %s)\n",
                 static_cast<long long>(kept), p.region_ms, p.mean_us,
                 static_cast<long long>(o_.interval_us), timer_name());
    std::fprintf(out, "driver held suspended per sample: mean %.1f us, max %.1f us\n",
                 p.held_mean_us, p.held_max_us);
    const int64_t running = kept - p.waiting - p.in_syscall;
    std::fprintf(out,
                 "running %lld (%.1f%%), blocked in a wait %lld (%.1f%%), in another system call "
                 "%lld (%.1f%%)\n",
                 static_cast<long long>(running), pct(running), static_cast<long long>(p.waiting),
                 pct(p.waiting), static_cast<long long>(p.in_syscall), pct(p.in_syscall));
    if (!waits_by_caller.empty()) {
      std::vector<std::pair<int64_t, std::string>> v;
      for (const auto &[caller, n] : waits_by_caller)
        v.push_back({-n, caller});
      std::sort(v.begin(), v.end());
      std::fprintf(out, "waits by caller:");
      for (std::size_t i = 0; i < v.size() && i < 10; ++i)
        std::fprintf(out, "%s %s %lld", i ? "," : "", v[i].second.c_str(),
                     static_cast<long long>(-v[i].first));
      std::fprintf(out, "\n");
    }
    if (p.truncated)
      std::fprintf(out, "stacks cut at depth %d: %lld (inclusive counts miss their outer frames)\n",
                   o_.depth, static_cast<long long>(p.truncated));
    if (p.stopped)
      std::fprintf(out,
                   "stacks stopped at a frame without unwind info: %lld (their outer frames are "
                   "missing)\n",
                   static_cast<long long>(p.stopped));
    if (p.failed)
      std::fprintf(out, "failed samples (SuspendThread/GetThreadContext): %lld\n",
                   static_cast<long long>(p.failed));
    if (p.overwritten)
      std::fprintf(out, "ring wrapped: the first %lld samples were overwritten\n",
                   static_cast<long long>(p.overwritten));
    if (!p.warning.empty())
      std::fprintf(out, "WARNING: %s\n", p.warning.c_str());
    if (!sy.error.empty())
      std::fprintf(out, "WARNING: %s\n", sy.error.c_str());
    const auto table = [&](const char *heading, const std::unordered_map<int, int64_t> &m,
                           std::size_t limit) {
      std::vector<std::pair<int64_t, int>> v;
      for (const auto &[id, n] : m)
        v.push_back({-n, id});
      std::sort(v.begin(), v.end());
      std::fprintf(out, "\n%s\n  %7s %7s  %s\n", heading, "%", "samples", "function [module]");
      for (std::size_t i = 0; i < v.size() && i < limit; ++i) {
        const sym_entry &e = sy.funcs[std::size_t(v[i].second)];
        std::fprintf(out, "  %6.2f%% %7lld  %s [%s]\n", pct(-v[i].first),
                     static_cast<long long>(-v[i].first), e.label.c_str(), e.module.c_str());
      }
    };
    table("top 40 by self samples", self, 40);
    table("top 40 by inclusive samples", incl, 40);
    std::vector<std::pair<int64_t, std::pair<int, int>>> lv;
    for (const auto &[lf, n] : line_self)
      lv.push_back({-n, lf});
    std::sort(lv.begin(), lv.end());
    std::fprintf(out, "\ntop 20 source lines by self samples\n  %7s %7s  %s\n", "%", "samples",
                 "file:line  function");
    for (std::size_t i = 0; i < lv.size() && i < 20; ++i)
      std::fprintf(out, "  %6.2f%% %7lld  %s  %s\n", pct(-lv[i].first),
                   static_cast<long long>(-lv[i].first),
                   sy.lines[std::size_t(lv[i].second.first)].c_str(),
                   sy.funcs[std::size_t(lv[i].second.second)].label.c_str());
    return std::fclose(out) == 0 && wrote;
  }

  // The driver's handle: opened by start() outside any region (opened inside one, it would show
  // in that rep's handle_count), and again by arm() only if the rep runs on another thread.
  bool open_driver() {
    const DWORD tid = GetCurrentThreadId();
    if (driver_ && tid == driver_tid_)
      return true;
    if (driver_)
      CloseHandle(driver_);
    driver_ = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                         FALSE, tid);
    driver_tid_ = driver_ ? tid : 0;
    return driver_ != nullptr;
  }

  const char *timer_name() const {
    switch (timer_) {
    case timer_kind::hr:
      return "high-resolution waitable timer";
    case timer_kind::sleep:
      return "timeBeginPeriod(1) + Sleep";
    default:
      return "spinning on QueryPerformanceCounter";
    }
  }

  void wait_until(int64_t target) {
    for (;;) {
      const int64_t left = target - qpc_now();
      if (left <= 0)
        return;
      if (timer_ == timer_kind::hr) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, left * 10000000 / qpc_freq()); // 100 ns, relative
        if (!SetWaitableTimer(hr_, &due, 0, nullptr, nullptr, FALSE)) {
          timer_ = timer_kind::spin;
          continue;
        }
        WaitForSingleObject(hr_, INFINITE);
      } else if (timer_ == timer_kind::sleep) {
        Sleep(DWORD(std::max<int64_t>(1, left * 1000 / qpc_freq())));
        return;
      } else {
        YieldProcessor();
      }
    }
  }
  // Wait for the next tick after `next` and return it. A late wake shortens the next wait (the
  // high-resolution timer fires on a ~0.5 ms grid, so single waits of 1 ms take 1.5 ms but the
  // ticks average 1 ms); one more than an interval late (the sampler was descheduled) starts over
  // from now rather than bursting to catch up.
  int64_t pace(int64_t next) {
    next += interval_ticks_;
    const int64_t now = qpc_now();
    if (now - next > interval_ticks_)
      next = now;
    wait_until(next);
    return next;
  }
  // The mean interval of 20 paced ticks with timer k, in us.
  double try_timer(timer_kind k) {
    timer_ = k;
    const int64_t t0 = qpc_now();
    int64_t next = t0;
    for (int i = 0; i < 20; ++i)
      next = pace(next);
    return double(qpc_now() - t0) * 1e6 / double(qpc_freq()) / 20.0;
  }
  // The first timer that keeps the interval (within 25 % + 100 us): a high-resolution waitable
  // timer (Windows 10 1803+), then timeBeginPeriod(1) + Sleep (whole milliseconds only; the period
  // is raised again only while a sampled region runs), else spinning on QPC, which always does but
  // costs a core.
  void calibrate() {
    const double ok = double(o_.interval_us) * 1.25 + 100.0;
    const auto rejected = [this](const char *what) {
      char b[96];
      std::snprintf(b, sizeof b, "%s%s took %.0f us", rejected_.empty() ? "" : ", ", what,
                    calibrated_us_);
      rejected_ += b;
    };
    hr_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                 TIMER_ALL_ACCESS);
    if (hr_) {
      if ((calibrated_us_ = try_timer(timer_kind::hr)) <= ok)
        return;
      rejected("high-resolution timer");
    }
    if (o_.interval_us >= 1000) {
      if (HMODULE winmm = LoadLibraryW(L"winmm.dll")) {
        begin_period_ = reinterpret_cast<period_fn>(
            reinterpret_cast<void *>(GetProcAddress(winmm, "timeBeginPeriod")));
        end_period_ = reinterpret_cast<period_fn>(
            reinterpret_cast<void *>(GetProcAddress(winmm, "timeEndPeriod")));
        if (begin_period_ && end_period_ && begin_period_(1) == 0) {
          calibrated_us_ = try_timer(timer_kind::sleep);
          end_period_(1);
          if (calibrated_us_ <= ok)
            return;
          rejected("timeBeginPeriod(1) + Sleep");
        }
        begin_period_ = end_period_ = nullptr;
      }
    }
    calibrated_us_ = try_timer(timer_kind::spin);
  }

  // RIP at the return of a system-call stub in ntdll or win32u: the driver is in the kernel, not
  // running user code. Read from the module's own code, so no guess: every x64 stub is
  // "syscall; ret; int 2Eh; ret" (0F 05 C3 CD 2E C3), which a stray 0F 05 inside other code
  // (RtlAllocateHeap has some) does not match. write() splits waits from other system calls.
  bool at_syscall(uint64_t rip) const {
    const bool in = (rip >= ntdll_.first + 2 && rip + 4 <= ntdll_.second) ||
                    (rip >= win32u_.first + 2 && rip + 4 <= win32u_.second);
    if (!in)
      return false;
    const auto *p = reinterpret_cast<const unsigned char *>(rip);
    return p[-2] == 0x0F && p[-1] == 0x05 && p[0] == 0xC3 && p[1] == 0xCD && p[2] == 0x2E &&
           p[3] == 0xC3;
  }

  // Resume the driver unless the watchdog already has: whoever clears busy_ owns the
  // ResumeThread. Returns whether this call did.
  bool release(uint64_t gen, int64_t t) {
    uint64_t expect = gen;
    if (!busy_.compare_exchange_strong(expect, 0))
      return false;
    ResumeThread(driver_);
    const int64_t held = qpc_now() - t;
    ++held_n_;
    held_ticks_ += held;
    held_max_ = std::max(held_max_, held);
    return true;
  }

  // One sample, on the sampler thread. Between SuspendThread and ResumeThread: no allocation, no
  // lock, no output.
  void take_one() {
    const uint64_t gen = ++gen_;
    const int64_t t = qpc_now();
    if (SuspendThread(driver_) == DWORD(-1)) {
      ++failed_;
      return;
    }
    // Watched only from here on. Published before SuspendThread, a sampler descheduled in between
    // for 50 ms would let the watchdog "resume" a running driver, then suspend it with nobody left
    // to resume it. Descheduled here instead, it resumes the driver once it runs again.
    busy_since_ = qpc_now();
    busy_ = gen;
    if (!active_) { // the region ended since the last look: the driver is in end() or the join
      release(gen, t);
      return;
    }
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER; // RIP, RSP and the integer registers
    const int64_t slot = kept_ % cap_;
    uint64_t *out = frames_ + slot * o_.depth;
    int n = 0;
    uint32_t flags = 0;
    if (GetThreadContext(driver_, &ctx)) {
      if (at_syscall(ctx.Rip))
        flags |= f_syscall;
      bool trunc = false, stop = false;
      n = unwind_into(&ctx, out, o_.depth, stack_hi_, &busy_, gen, &trunc, &stop);
      flags |= (trunc ? f_truncated : 0) | (stop ? f_stopped : 0);
    } else {
      ++failed_;
    }
    if (!release(gen, t))
      n = 0; // the watchdog resumed the driver mid-sample: the stack may be torn
    if (n > 0) {
      hdrs_[slot] = {t, uint32_t(n), flags};
      ++kept_;
    }
  }

  void sample_main() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    calibrate();
    SetEvent(idle_);
    for (;;) {
      WaitForSingleObject(go_, INFINITE);
      if (quit_)
        return;
      int64_t next = qpc_now();
      while (active_) {
        next = pace(next);
        if (!active_)
          break;
        if (!tripped_)
          take_one();
      }
      sampling_ = false; // the watchdog watches until here, past the region's end
      SetEvent(idle_);
    }
  }

  // Resumes the driver when one sample has held it suspended over 50 ms, and stops sampling for
  // the region. It watches until the sampler is done (sampling_), not just until the region ends:
  // a sample taken as the region ends still suspends the driver.
  void watch_main() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (;;) {
      WaitForSingleObject(go_wd_, INFINITE);
      if (quit_)
        return;
      while (sampling_ && !quit_) {
        Sleep(5);
        const uint64_t g = busy_;
        if (!g)
          continue;
        const int64_t since = busy_since_;
        if (busy_ != g || qpc_now() - since < limit_ticks_)
          continue;
        uint64_t expect = g;
        if (busy_.compare_exchange_strong(expect, 0)) {
          ResumeThread(driver_);
          trip_ticks_ = qpc_now() - since;
          tripped_ = true;
        }
      }
    }
  }

  void stop_threads() {
    quit_ = true;
    active_ = sampling_ = false;
    if (go_)
      SetEvent(go_);
    if (go_wd_)
      SetEvent(go_wd_);
    // A sampler that never went idle may never return; with every watchdog disarmed at exit,
    // joining it could hang the process.
    if (stuck_) {
      if (sampler_th_.joinable())
        sampler_th_.detach();
      if (watch_th_.joinable())
        watch_th_.detach();
    } else {
      if (sampler_th_.joinable())
        sampler_th_.join();
      if (watch_th_.joinable())
        watch_th_.join();
    }
    if (period_on_ && end_period_)
      end_period_(1);
  }

  using period_fn = unsigned(WINAPI *)(unsigned);
  int64_t cap_ = 0, interval_ticks_ = 1, limit_ticks_ = 1;
  uint64_t *frames_ = nullptr;
  hdr *hdrs_ = nullptr;
  std::pair<uintptr_t, uintptr_t> ntdll_{0, 0}, win32u_{0, 0};
  HANDLE go_ = nullptr, go_wd_ = nullptr, idle_ = nullptr, hr_ = nullptr;
  HANDLE driver_ = nullptr;
  DWORD driver_tid_ = 0;
  uintptr_t stack_hi_ = 0;
  timer_kind timer_ = timer_kind::spin;
  double calibrated_us_ = 0;
  std::string rejected_; // the timers calibrate() passed over, and what their interval took
  period_fn begin_period_ = nullptr, end_period_ = nullptr;
  bool period_on_ = false;
  std::thread sampler_th_, watch_th_;
  std::atomic<bool> quit_{false}, active_{false}, sampling_{false}, tripped_{false};
  std::atomic<uint64_t> busy_{0};
  std::atomic<int64_t> busy_since_{0}, trip_ticks_{0};
  uint64_t gen_ = 0;
  // Written by the sampler thread inside a region, read on the driver after region_join.
  int64_t kept_ = 0, failed_ = 0;
  int64_t held_n_ = 0, held_ticks_ = 0, held_max_ = 0; // how long samples held the driver
  int64_t regions_ = 0, region_t0_ = 0, region_ticks_ = 0;
  bool joining_ = false, stuck_ = false;
  std::string warning_;
  std::vector<pending_rep> pending_;               // sampled reps whose files finish() writes
  std::unordered_map<uint64_t, bool> stub_blocks_; // syscall stub return -> blocking_stub()
#endif
};

sampler &the_sampler() {
  static sampler s;
  return s;
}

// ---------------------------------------------------------------------------------------------
// Scenario framework: sizes, sweep points, reps, the measured region, records.
// ---------------------------------------------------------------------------------------------

using sizes_t = std::vector<std::pair<std::string, std::vector<std::string>>>;
using params_t = std::vector<std::pair<std::string, std::string>>;

struct host_info {
  int64_t sleep_1ms_ns = 0; // what std::this_thread::sleep_for(1 ms) really takes here
  int pinned_cpu = -1;
  std::string pin_how, pin_sibling;
  std::string priority = "normal";
  unsigned logical_cpus = 0;
  unsigned pool_workers = 0; // the app's background pool size (app::getThreadPoolSize)
  bool peak_resets = false;  // reset_peak_memory works here
};

struct run_config {
  int reps = 5;
  int warmup = 1;
  bool reps_set = false, warmup_set = false;
  bool smoke = false;
  bool bg_oversubscribe = false;
  double timeout = 120.0;
  std::string json_path;
  std::map<std::string, std::vector<std::string>> size_over;
  std::vector<std::string> executors; // filter; empty = all
  host_info host;
};

struct sample {
  int64_t wall = 0, thread_cpu = 0, proc_cpu = 0;
  uint64_t allocs = 0;
  mem_info mem;
  int threads = -1;
  int64_t handles = -1, created = -1;
  int64_t app_threads = -1, app_active = -1, app_pending = -1, app_cpu_pool = -1;
};

// The measured region of one rep: begin() just before the first submit, end() right after the
// last program finished. The probes run outside the clocks, and the ones that may allocate (the
// thread count's buffer) before the memory reading.
struct meter {
  bool want_heap = false;
  cvc::app *app = nullptr; // when set, its thread map and pool counts are sampled too
  // begin() widens the other threads' masks (Linux); false where threads are placed on purpose
  // (an exec_pool's workers, pool_point).
  bool widen = true;
  bool begun = false, ended = false;
  sample a, b;
  void probe(sample &s) {
    s.threads = thread_count();
    s.handles = handle_count();
    s.created = threads_created();
    if (app) {
      // app::threads() copies the map under its mutex: the entries it has never erased.
      s.app_threads = static_cast<int64_t>(app->threads().size());
      s.app_active = app->getActiveThreadCount();
      s.app_pending = app->getPendingThreadCount();
      // Once the exec pool has workers the kernel pools are split (td 4.9, S2-Q11): the two
      // counts above are then the background pool's (background_io) alone, and background_cpu,
      // where every kernel but an io call's runs, is sized apart (0 until it starts).
      s.app_cpu_pool = app->backgroundCpuPoolSize();
    }
  }
  void begin() {
    if (widen)
      widen_other_threads();
    probe(a);
    a.mem = memory(want_heap);
    a.proc_cpu = process_cpu_ns();
    a.thread_cpu = static_cast<int64_t>(se::thread_cpu_seconds() * 1e9);
    begun = true;
    the_sampler().region_begin(); // a no-op unless this rep is sampled (--sample)
    a.allocs = bench_alloc::count;
    a.wall = now_ns();
  }
  void end() {
    b.wall = now_ns();
    the_sampler().region_stop();
    b.allocs = bench_alloc::count;
    b.thread_cpu = static_cast<int64_t>(se::thread_cpu_seconds() * 1e9);
    b.proc_cpu = process_cpu_ns();
    b.mem = memory(want_heap);
    probe(b);
    ended = true;
    the_sampler().region_join();
  }
  int64_t wall() const { return b.wall - a.wall; }
};

// Steps by kind, summed over processes (process_info).
struct step_kinds {
  bool have = false;
  uint64_t eval = 0, read = 0, data = 0, async = 0, async_calls = 0;
  void add(const se::process_info &p) {
    have = true;
    eval += p.eval_steps;
    read += p.read_steps;
    data += p.data_steps;
    async += p.async_steps;
    async_calls += p.async_calls;
  }
  void add(const se::evaluation_stats &s) {
    have = true;
    eval += s.steps(se::step_kind::eval);
    read += s.steps(se::step_kind::read);
    data += s.steps(se::step_kind::data);
    async += s.steps(se::step_kind::async);
  }
};

// What one rep found, beyond the meter's samples.
struct rep_out {
  bool ok = true;
  std::string error;
  std::optional<uint64_t> steps_total;
  step_kinds kinds;
  std::optional<int64_t> programs, iterations, async_calls;
  std::vector<int64_t> latency_ns, async_latency_ns;
  jobj extra;
  jobj sample; // the sampler's fields (--sample), top level in the record
  void fail(const std::string &why) {
    if (ok) {
      ok = false;
      error = why;
    }
  }
};

struct point_ctx;

struct scenario {
  std::string name;
  std::string what;
  std::vector<std::string> executors; // {""}: no executor applies (parse.*)
  sizes_t sizes, smoke;
  // Keys that only vary some executors' runs (the async scheduler's driving, say): for the
  // others they take their first value and stay out of the params. async_only is the common case.
  std::set<std::string> async_only;
  std::map<std::string, std::vector<std::string>> varies_for;
  bool want_heap = false;
  int warmup = -1; // the scenario's own default warmup (-1: the run's)
  // The size that counts concurrent calls on the app's background pool, if any. A point with more
  // of them than the pool has workers runs only with --bg-oversubscribe (with --smoke it is
  // clamped to the pool size). The persistent-worker pool queues such calls without trouble (an
  // anonymous task has no thread key), but on builds before it, tasks queued past the pool got
  // the same thread key (app::uniqueThreadKey saw only started threads), and starting one waited
  // up to 5 s for its namesake (app::threads), which could also hang the pool outright
  // (docs/STATE_EXEC_BENCH.md, "Known pathologies"); the skip keeps runs comparable with them.
  std::string bg_calls_key;
  // The driver starts threads inside the measured region (background kernels, the bench's own
  // threads), which on Linux would inherit a pinned driver's CPU: such points run unpinned there.
  bool spawns_threads = false;
  std::function<bool(const std::string &exec, const point_ctx &)> accept;
  std::function<void(point_ctx &)> run;

  // Whether `key` is swept for executor `exec`.
  bool varies(const std::string &key, const std::string &exec) const {
    if (async_only.count(key))
      return exec == "async";
    const auto it = varies_for.find(key);
    if (it == varies_for.end())
      return true;
    return std::find(it->second.begin(), it->second.end(), exec) != it->second.end();
  }
};

struct point_ctx {
  const scenario &sc;
  std::string executor;
  params_t params;
  const run_config &cfg;
  std::vector<jobj> records;
  int printed = 0;
  bool failed = false;
  bool peak_inherited = false; // an earlier point of this process may own the peak figures
  int pin_cpu = -1;            // where the driver runs for this point (-1: not pinned)

  std::string s(const std::string &key, const std::string &dflt = "") const {
    for (const auto &[k, v] : params)
      if (k == key)
        return v;
    return dflt;
  }
  int64_t i(const std::string &key, int64_t dflt = 0) const {
    const std::string v = s(key);
    return v.empty() ? dflt : std::strtoll(v.c_str(), nullptr, 10);
  }

  template <class F> void reps(F fn);
  void record(int rep, const meter &m, rep_out &o);
  std::string params_json() const;
};

std::string params_text(const params_t &p) {
  std::string t;
  for (const auto &[k, v] : p)
    t += (t.empty() ? "" : " ") + k + "=" + v;
  return t;
}

std::string point_ctx::params_json() const {
  jobj p;
  for (const auto &[k, v] : params)
    p.raw(k, is_integer(v) ? v : json_str(v));
  return p.str();
}

void point_ctx::record(int rep, const meter &m, rep_out &o) {
  jobj r;
  r.s("scenario", sc.name);
  if (!executor.empty())
    r.s("executor", executor);
  r.raw("params", params_json()).i("rep", rep).b("ok", o.ok);
  if (!o.ok)
    r.s("error", o.error);
  const int64_t wall = m.wall();
  r.i("wall_ns", wall)
      .i("driver_cpu_ns", m.b.thread_cpu - m.a.thread_cpu)
      .i("process_cpu_ns", m.b.proc_cpu - m.a.proc_cpu);
  if (o.steps_total) {
    r.i("steps_total", static_cast<int64_t>(*o.steps_total));
    if (*o.steps_total)
      r.d("ns_per_step", double(wall) / double(*o.steps_total));
  }
  if (o.kinds.have) {
    jobj k;
    k.i("eval", o.kinds.eval).i("read", o.kinds.read).i("data", o.kinds.data);
    k.i("async", o.kinds.async);
    r.raw("steps_by_kind", k.str());
  }
  if (o.iterations && *o.iterations > 0)
    r.i("iterations", *o.iterations).d("ns_per_iter", double(wall) / double(*o.iterations));
  if (bench_alloc::active) {
    // The driver thread's allocations in the region (bench_alloc).
    const auto allocs = static_cast<int64_t>(m.b.allocs - m.a.allocs);
    r.i("allocs_driver", allocs);
    if (o.steps_total && *o.steps_total)
      r.d("allocs_per_step", double(allocs) / double(*o.steps_total));
    if (o.iterations && *o.iterations > 0)
      r.d("allocs_per_iter", double(allocs) / double(*o.iterations));
  }
  if (o.programs) {
    r.i("programs", *o.programs);
    if (wall > 0)
      r.d("programs_per_s", double(*o.programs) * 1e9 / double(wall));
  }
  if (!o.latency_ns.empty())
    r.raw("latency_ns", percentiles(o.latency_ns).str());
  if (o.async_calls)
    r.i("async_calls", *o.async_calls);
  if (!o.async_latency_ns.empty())
    r.raw("async_latency_ns", percentiles(o.async_latency_ns).str());
  r.i("peak_working_set_bytes", static_cast<int64_t>(m.b.mem.peak_ws))
      .i("working_set_bytes", static_cast<int64_t>(m.b.mem.ws))
      .i("working_set_delta_bytes", int64_t(m.b.mem.ws) - int64_t(m.a.mem.ws));
  if (m.b.mem.has_priv)
    r.i("private_bytes", static_cast<int64_t>(m.b.mem.priv))
        .i("private_delta_bytes", int64_t(m.b.mem.priv) - int64_t(m.a.mem.priv));
  if (m.b.mem.has_peak_priv)
    r.i("peak_private_bytes", static_cast<int64_t>(m.b.mem.peak_priv));
  if (peak_inherited)
    r.b("peak_inherited", true);
  if (m.a.mem.has_heap && m.b.mem.has_heap)
    r.i("heap_delta_bytes", int64_t(m.b.mem.heap) - int64_t(m.a.mem.heap));
  r.i("thread_count_before", m.a.threads).i("thread_count_after", m.b.threads);
  if (m.a.created >= 0)
    r.i("threads_created", m.b.created - m.a.created);
  if (m.a.handles >= 0)
    r.i("handle_count_before", m.a.handles).i("handle_count_after", m.b.handles);
  if (m.a.app_threads >= 0)
    r.i("app_threads_before", m.a.app_threads)
        .i("app_threads_after", m.b.app_threads)
        .i("app_pool_active_after", m.b.app_active)
        .i("app_pool_pending_after", m.b.app_pending)
        .i("app_cpu_pool_size_after", m.b.app_cpu_pool);
  if (!o.extra.body.empty())
    r.raw("extra", o.extra.str());
  if (!o.sample.body.empty())
    r.body += ", " + o.sample.body;
  r.i("pin_cpu", pin_cpu);
  if (pin_cpu >= 0 && pin_cpu == cfg.host.pinned_cpu && !cfg.host.pin_sibling.empty())
    r.s("pin_sibling", cfg.host.pin_sibling);
  r.i("logical_cpus", cfg.host.logical_cpus)
      .i("sleep_1ms_ns", cfg.host.sleep_1ms_ns)
      .b("smoke", cfg.smoke);
  records.push_back(r);

  // One human line per rep (outside every measured region).
  std::printf("  %-28s %-9s %-34s rep %d  %10.3f ms", sc.name.c_str(), executor.c_str(),
              params_text(params).c_str(), rep, double(wall) / 1e6);
  if (o.steps_total && *o.steps_total)
    std::printf("  %8.1f ns/step", double(wall) / double(*o.steps_total));
  else if (o.iterations && *o.iterations)
    std::printf("  %8.1f ns/iter", double(wall) / double(*o.iterations));
  if (!o.latency_ns.empty()) {
    auto v = o.latency_ns;
    std::sort(v.begin(), v.end());
    std::printf("  p99 %.3f ms", double(pct_at(v, 0.99)) / 1e6);
  }
  std::printf("  thr %d->%d", m.a.threads, m.b.threads);
  if (m.a.app_threads >= 0)
    std::printf(" app %lld->%lld", static_cast<long long>(m.a.app_threads),
                static_cast<long long>(m.b.app_threads));
  std::printf("  %s%s\n", o.ok ? "ok" : "FAIL: ", o.ok ? "" : o.error.c_str());
  std::fflush(stdout);
  if (!o.ok)
    failed = true;
}

// The drivers give up on a rep after --timeout, but only between slices: a driver thread blocked
// inside the runtime (a deadlock in the app's background pool, say) never gets back to check. The
// watchdog notices a rep that outlives its timeout by a grace period, or a sweep point (its setup
// and teardown included: ~app joins every thread it ever started) that outlives its whole
// budget, writes a failed record, and ends the process, so a hang shows in the JSON and the
// runner moves on.
class watchdog {
public:
  ~watchdog() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
      th_.join();
  }
  // Start the thread now (from main, before the driver is pinned, so it doesn't inherit the pin).
  void start() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!th_.joinable())
      th_ = std::thread([this] { watch(); });
  }
  void set_output(std::FILE *json) { json_ = json; }
  void arm_point(double seconds, std::string label, std::string failure_record) {
    std::lock_guard<std::mutex> lk(mu_);
    point_.deadline = now_ns() + static_cast<int64_t>(seconds * 1e9);
    point_.label = std::move(label);
    point_.failure = std::move(failure_record);
  }
  void disarm_point() {
    std::lock_guard<std::mutex> lk(mu_);
    point_.deadline = 0;
  }
  void arm(double seconds, std::string label, std::string failure_record) {
    std::lock_guard<std::mutex> lk(mu_);
    rep_.deadline = now_ns() + static_cast<int64_t>(seconds * 1e9);
    rep_.label = std::move(label);
    rep_.failure = std::move(failure_record);
  }
  void disarm() {
    std::lock_guard<std::mutex> lk(mu_);
    rep_.deadline = 0;
  }

private:
  struct guard {
    int64_t deadline = 0;
    std::string label, failure;
  };
  [[noreturn]] void fire(const guard &g, const char *what) {
    std::printf("  %s  FAIL: hung (%s); exiting\n", g.label.c_str(), what);
    std::fflush(stdout);
    if (json_) {
      std::fprintf(json_, "%s\n", g.failure.c_str());
      std::fflush(json_);
    }
    std::_Exit(3);
  }
  void watch() {
    std::unique_lock<std::mutex> lk(mu_);
    while (!quit_) {
      cv_.wait_for(lk, std::chrono::seconds(1));
      const int64_t now = now_ns();
      if (rep_.deadline && now > rep_.deadline)
        fire(rep_, "the driver is blocked inside the runtime");
      if (point_.deadline && now > point_.deadline)
        fire(point_, "the sweep point's setup or teardown outlived its budget");
    }
  }
  std::mutex mu_;
  std::condition_variable cv_;
  std::thread th_;
  bool quit_ = false;
  guard rep_, point_;
  std::FILE *json_ = nullptr;
};

watchdog &the_watchdog() {
  static watchdog w;
  return w;
}

// The record the watchdog writes for a hung rep or point.
std::string hung_record(const point_ctx &pc, int rep, const std::string &why) {
  jobj hung;
  hung.s("scenario", pc.sc.name);
  if (!pc.executor.empty())
    hung.s("executor", pc.executor);
  hung.raw("params", pc.params_json()).i("rep", rep).b("ok", false);
  hung.s("error", why);
  hung.i("pin_cpu", pc.pin_cpu).b("smoke", pc.cfg.smoke);
  return hung.str();
}

// Where a sampled rep's files go: <prefix>.<scenario>.<executor>.<point>[.repN], the part after
// the prefix made safe for a file name.
std::string sample_stem(const point_ctx &pc, int rep) {
  std::string point;
  for (const auto &[k, v] : pc.params)
    point += (point.empty() ? "" : ",") + k + "=" + v;
  std::string s = pc.sc.name + "." + (pc.executor.empty() ? "none" : pc.executor) + "." +
                  (point.empty() ? "default" : point);
  if (the_sampler().opts().all_reps)
    s += ".rep" + std::to_string(rep);
  for (char &c : s)
    if (std::strchr("<>:\"/\\|?* ", c))
      c = '_';
  return the_sampler().opts().prefix + "." + s;
}

template <class F> void point_ctx::reps(F fn) {
  const int warm = cfg.warmup_set || sc.warmup < 0 ? cfg.warmup : sc.warmup;
  for (int n = 0; n < warm + cfg.reps; ++n) {
    meter m;
    m.want_heap = sc.want_heap;
    rep_out o;
    // --sample: the first measured rep only (or every one with --sample-all-reps), so the other
    // reps' timings stay clean.
    const bool sampled =
        the_sampler().on() && n >= warm && (the_sampler().opts().all_reps || n == warm);
    the_sampler().arm(sampled);
    the_watchdog().arm(cfg.timeout + 60.0, sc.name + " " + executor + " " + params_text(params),
                       hung_record(*this, n < warm ? -1 : n - warm,
                                   "hung: the rep outlived --timeout by 60 s with the driver "
                                   "blocked inside the runtime; the process was ended"));
    try {
      fn(m, o);
    } catch (const std::exception &e) {
      o.fail(std::string("exception: ") + e.what());
    }
    the_watchdog().disarm();
    the_sampler().arm(false);
    if (m.begun && !m.ended)
      m.end(); // stops a sampled region the scenario left open
    if (sampled)
      o.sample =
          the_sampler().write(sample_stem(*this, n - warm),
                              "state_exec_bench --sample: " + sc.name + " " + executor + " " +
                                  params_text(params) + " rep " + std::to_string(n - warm));
    else if (the_sampler().on() && n >= warm)
      o.sample.b("sampled", false);
    if (!m.begun)
      m.begin();
    if (!m.ended)
      m.end();
    if (n < warm) {
      if (!o.ok) { // a warmup that fails won't measure anything either
        record(-1, m, o);
        return;
      }
      continue;
    }
    record(n - warm, m, o);
  }
}

// ---------------------------------------------------------------------------------------------
// Worlds: an environment, a scheduler, the app's tree and pools, an async host, the natives.
// ---------------------------------------------------------------------------------------------

int64_t int_arg(std::span<const se::value_t> args, std::size_t i, int64_t dflt) {
  if (i < args.size())
    if (const auto *n = std::get_if<int64_t>(&args[i].v))
      return *n;
  return dflt;
}

// CVC_BENCH_COVERAGE=1 (DSL coverage, ACV-2): what counting costs. The evaluators the bench steps
// (run_stackless's, the worlds' schedulers, mt.groups' groups) count into a shard bound to one
// registry, merged when each goes, outside the measured region. Unset or 0, the default: null,
// and nothing counts.
se::coverage_registry *bench_coverage() {
  static se::coverage_registry *const reg = []() -> se::coverage_registry * {
    const char *v = std::getenv("CVC_BENCH_COVERAGE");
    return v && *v && std::string_view(v) != "0" ? new se::coverage_registry : nullptr;
  }();
  return reg;
}

// The natives every benchmark environment has.
void add_bench_natives(const se::environment_ptr &env) {
  // (bench-inc x): x + 1. A trivial native, the unit of the native-call scenarios.
  se::builtins::register_fn(env, "bench-inc", [](std::span<const se::value_t> a) -> se::value_t {
    return se::value_t(int_arg(a, 0, 0) + 1);
  });
}

// What the async kernels report: each call's end time by index, the OS threads kernels ran on,
// the compute fan-outs' timings, and the latch the blocking kernel waits on. Shared with the
// kernels by shared_ptr, so a kernel still running when a failed rep unwinds (~world waits for
// it) never writes into freed memory.
int current_cpu_efficiency(); // below: the efficiency class of the CPU the caller runs on, or -1
int fastest_cpu_efficiency(); // below: the highest class the process may use, or -1

struct kernel_log {
  std::unique_ptr<std::atomic<int64_t>[]> end_ns;
  // The efficiency class of the CPU each call's kernel marked its end on (-1: unknown or not yet),
  // so a scenario can tell a slow stretch of calls from kernels the OS moved to slower cores.
  std::unique_ptr<std::atomic<int>[]> end_eff;
  // When the driver made each call (its kernel built, in the step that calls) and when the kernel
  // began on its thread: async.pool_aging splits a call into the driver's turnaround and the
  // kernel thread's wake with them.
  std::unique_ptr<std::atomic<int64_t>[]> issue_ns, start_ns;
  std::size_t n = 0;
  std::atomic<int> started{0};
  std::mutex mu;
  std::set<std::thread::id> threads;   // guarded by mu
  std::vector<int64_t> fanout_wait_ns; // parallel_for call -> its first chunk starting; mu
  std::vector<int64_t> fanout_ns;      // a whole parallel_for; mu
  std::condition_variable latch_cv;    // bench-block waits until `released`
  bool released = false;               // guarded by mu
  void reset(std::size_t count) {
    end_ns.reset(new std::atomic<int64_t>[count ? count : 1]);
    end_eff.reset(new std::atomic<int>[count ? count : 1]);
    issue_ns.reset(new std::atomic<int64_t>[count ? count : 1]);
    start_ns.reset(new std::atomic<int64_t>[count ? count : 1]);
    n = count;
    for (std::size_t i = 0; i < n; ++i) {
      end_ns[i].store(0);
      end_eff[i].store(-1);
      issue_ns[i].store(0);
      start_ns[i].store(0);
    }
  }
  // Now, into issue_ns or start_ns for call i.
  void stamp(std::unique_ptr<std::atomic<int64_t>[]> &at_ns, int64_t i) {
    if (i >= 0 && static_cast<std::size_t>(i) < n)
      at_ns[static_cast<std::size_t>(i)].store(now_ns(), std::memory_order_relaxed);
  }
  // A call's legs, over calls [from, to) with every stamp set (0 calls: all -1). turnaround, the
  // previous kernel's end to this call's issue, is handoff (that end to the first step slice
  // starting after it, from slice_ns: the kernel thread posting the completion, the driver seeing
  // it, the drain and wake) plus driver work (that slice's start to the issue: the steps up to the
  // call). wake is the issue to the kernel starting (the post, and the kernel thread picking it
  // up). Each is the mean of its middle 90 %: a mean, as the clock ticks are coarse (100 ns on
  // Windows), without the rare call the OS preempted. And the share of wakes over 2 us, which on a
  // Core Ultra 9 185H separates a kernel thread still spinning in its wait (about 1 us) from one
  // the OS had to wake (about 7 us).
  struct legs {
    double turnaround_ns = -1, handoff_ns = -1, work_ns = -1, wake_ns = -1, slow_wake_share = -1;
  };
  static double middle_mean(std::vector<int64_t> v) {
    if (v.empty())
      return -1;
    std::sort(v.begin(), v.end());
    const std::size_t cut = v.size() / 20;
    double sum = 0;
    for (std::size_t i = cut; i < v.size() - cut; ++i)
      sum += double(v[i]);
    return sum / double(v.size() - 2 * cut);
  }
  legs split(std::size_t from, std::size_t to, const std::vector<int64_t> &slice_ns) const {
    std::vector<int64_t> turn, handoff, work, wake;
    std::size_t s = 0; // slice_ns is in time order, as are the calls
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to && i < n; ++i) {
      const int64_t prev_end = end_ns[i - 1].load(), issue = issue_ns[i].load(),
                    start = start_ns[i].load();
      if (!prev_end || !issue || !start)
        continue;
      turn.push_back(issue - prev_end);
      wake.push_back(start - issue);
      while (s < slice_ns.size() && slice_ns[s] < prev_end)
        ++s;
      if (s < slice_ns.size() && slice_ns[s] <= issue) {
        handoff.push_back(slice_ns[s] - prev_end);
        work.push_back(issue - slice_ns[s]);
      }
    }
    legs l;
    if (!wake.empty()) {
      l.turnaround_ns = middle_mean(turn);
      l.handoff_ns = middle_mean(handoff);
      l.work_ns = middle_mean(work);
      l.wake_ns = middle_mean(wake);
      l.slow_wake_share =
          double(std::count_if(wake.begin(), wake.end(), [](int64_t w) { return w > 2000; })) /
          double(wake.size());
    }
    return l;
  }
  void mark(int64_t i) {
    if (i >= 0 && static_cast<std::size_t>(i) < n) {
      end_eff[static_cast<std::size_t>(i)].store(current_cpu_efficiency(),
                                                 std::memory_order_relaxed);
      end_ns[static_cast<std::size_t>(i)].store(now_ns(), std::memory_order_release);
    }
    std::lock_guard<std::mutex> lk(mu);
    threads.insert(std::this_thread::get_id());
  }
  int64_t at(std::size_t i) const { return i < n ? end_ns[i].load(std::memory_order_acquire) : 0; }
  // The share of calls [from, to) whose kernel ended on a CPU of the fastest class, or -1 where
  // the classes are unknown (not Windows, or a uniform part reporting one class).
  double fast_share(std::size_t from, std::size_t to) const {
    const int fast = fastest_cpu_efficiency();
    if (fast <= 0 || from >= to || to > n)
      return -1;
    std::size_t on = 0, known = 0;
    for (std::size_t i = from; i < to; ++i) {
      const int e = end_eff[i].load(std::memory_order_relaxed);
      if (e < 0)
        continue;
      ++known;
      on += e == fast;
    }
    return known ? double(on) / double(known) : -1;
  }
  void release() {
    {
      std::lock_guard<std::mutex> lk(mu);
      released = true;
    }
    latch_cv.notify_all();
  }
  std::size_t thread_count() {
    std::lock_guard<std::mutex> lk(mu);
    return threads.size();
  }
};
using kernel_log_ptr = std::shared_ptr<kernel_log>;

// Releases a kernel_log's latch when it goes out of scope. Declared after the world, so it runs
// before ~world waits for the kernels blocked on it.
struct latch_release {
  kernel_log_ptr log;
  ~latch_release() {
    if (log)
      log->release();
  }
};

void spin_for_ns(int64_t ns) {
  const int64_t until = now_ns() + ns;
  while (now_ns() < until) {
  }
}

// A blocking wait of 1 ms, as an I/O-bound kernel would block. On Windows sleep_for(1 ms) lasts a
// timer tick (~15.6 ms) unless the timer resolution was raised, which would make the sleep1ms
// kernels measure the OS timer rather than the executors, so they wait on a high-resolution
// waitable timer (Windows 10 1803+) where there is one.
void block_1ms() {
#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
  if (HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS)) {
    LARGE_INTEGER due;
    due.QuadPart = -10000; // 1 ms, relative, in 100 ns units
    const bool ok = SetWaitableTimer(t, &due, 0, nullptr, nullptr, FALSE) &&
                    WaitForSingleObject(t, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(t);
    if (ok)
      return;
  }
#endif
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// An app, built where its threads won't inherit the driver's pin (unpinned_scope).
std::unique_ptr<cvc::app> make_app(bool with_compute_pool = false) {
  unpinned_scope u;
  auto app = std::make_unique<cvc::app>();
  if (with_compute_pool)
    app->computePool(); // built lazily otherwise, by whichever thread first fans out
  return app;
}

// The policy sweep key's values (docs/STATE_EXEC_BENCH.md): rr, priority, priority_rr.
se::scheduling_policy policy_of(const std::string &name) {
  if (name == "rr")
    return se::scheduling_policy::round_robin;
  if (name == "priority")
    return se::scheduling_policy::priority;
  if (name == "priority_rr")
    return se::scheduling_policy::priority_rr;
  throw std::invalid_argument("unknown policy '" + name + "' (rr, priority, priority_rr)");
}

// How a world's scheduler is built: its policy, and which lock manager it gets. `none` is the
// scheduler as every existing suite builds it (no manager: a scheduler makes its private one only
// at its first lock request); `private` attaches a single-mode manager of its own through
// set_lock_manager before anything runs (docs/STATE_EXEC_LOCKS.md 11.2); `shared` attaches a
// shared-mode one (design 8.3), the async scheduler's home cross_thread as pycvc's Exec attaches
// its own, so its points are the hosts' shape: a home on a shared manager, every step paying its
// port test and progress store (design 8.8).
struct world_opts {
  se::scheduling_policy policy = se::scheduling_policy::round_robin;
  std::string locks = "none";
  bool inherit = true; // a private manager's priority inheritance (lock.inherit's off points)
  // locks=shared: the manager to attach to, so several worlds share one (lock.cross_thread);
  // null makes one of the world's own.
  std::shared_ptr<se::lock_manager> manager;
  // sched.single's driver=group (async): the scheduler is an exec_group's, pumped through the
  // app's exec_pool at threads 0 (drive). At locks=none the group is built without the app (no
  // lock manager, as the bare scheduler), at locks=private on it (the app's manager, single at
  // threads 0, attached as the app scheduler's is). `base` is what the group's global env and the
  // processes' scopes extend: the world's own default environment (own) or the frozen builtins
  // (frozen), with the world's natives and intrinsics in a scope over them.
  bool group = false;
  std::string base = "own";
  // msg.*'s flow (IO-1, channel_flow.h): `other` gives one channel the programs never use a
  // policy, so the scheduler's channel table is not empty and every undeclared key's send,
  // delivery and pop looks it up; `none` (the default) leaves the table empty.
  std::string flow = "none";
  static world_opts of(const point_ctx &pc) {
    world_opts o;
    o.policy = policy_of(pc.s("policy", "rr"));
    o.locks = pc.s("locks", "none");
    o.inherit = pc.s("inherit", "on") != "off";
    o.flow = pc.s("flow", "none");
    return o;
  }
};

struct world {
  cvc::app *app = nullptr;
  cvc::state *tree = nullptr;
  std::unique_ptr<se::scheduler> sync;
  std::unique_ptr<se::async_scheduler> async;
  std::unique_ptr<se::exec_group> group; // driver=group: the async scheduler is the group's
  cvc::exec_pool *pool = nullptr;        // driver=group: the app's, at threads 0
  std::vector<std::unique_ptr<cvc::async_lane>> lanes;
  std::unique_ptr<se::async_host> host;
  se::intrinsics_context ictx;
  se::process_ptr ctx_proc = se::make_process();
  se::environment_ptr env = se::builtins::make_default_environment();
  std::shared_ptr<se::lock_manager> lock_mgr; // locks=private or shared: the scheduler's manager

  // `exec` is "sync" or "async"; `a` gives the scheduler the app's tree as its watch root and the
  // intrinsics their root, as app::exec_scheduler() and pycvc's Exec do.
  world(const std::string &exec, cvc::app *a, const world_opts &o = {}) : app(a) {
    if (app)
      tree = &cvc::state::instance(*app);
    const bool shared = o.locks == "shared";
    const bool grouped = o.group && exec != "sync";
    if (grouped) {
      if (!app || o.policy != se::scheduling_policy::round_robin ||
          (o.locks != "none" && o.locks != "private"))
        throw std::invalid_argument("driver=group: needs an app, policy=rr and locks=none or "
                                    "private");
    } else if (o.locks == "private" || shared) {
      se::lock_manager::options lo;
      lo.inheritance = o.inherit;
      lo.threading = shared ? se::lock_threading::shared : se::lock_threading::single;
      lock_mgr = shared && o.manager ? o.manager : std::make_shared<se::lock_manager>(lo);
    } else if (o.locks != "none")
      throw std::invalid_argument("locks=" + o.locks + ": not none, private or shared");
    if (exec == "sync") {
      sync = std::make_unique<se::scheduler>(o.policy);
      if (bench_coverage())
        sync->set_coverage(bench_coverage());
      if (tree)
        sync->set_watch_root(tree);
      if (lock_mgr)
        sync->set_lock_manager(lock_mgr);
      ictx.sched = sync.get();
    } else if (grouped) {
      // The group sets what the branch below sets (the hosts' parser and data defaults, the watch
      // root), and its own registry and math.random stream, which its scheduler binds.
      if (o.base == "frozen")
        env = se::environment::extend(se::frozen_builtins(*app));
      else if (o.base != "own")
        throw std::invalid_argument("base=" + o.base + ": not own or frozen");
      se::exec_group::options go;
      go.name = "bench";
      go.app = o.locks == "private" ? app : nullptr;
      go.watch_root = tree;
      go.base = env;
      go.coverage = bench_coverage();
      group = std::make_unique<se::exec_group>(std::move(go));
      if (o.locks == "private")
        lock_mgr = app->lock_manager();
      pool = &app->exec_pool(cvc::pool_options{});
      ictx.sched = &group->sched();
    } else {
      async = std::make_unique<se::async_scheduler>(o.policy);
      if (bench_coverage())
        async->set_coverage(bench_coverage());
      // What app::exec_scheduler() and pycvc's Exec give theirs: scripts read inside the
      // process, deep data a slice per step.
      async->set_parser_defaults(se::async_scheduler::host_parser_defaults());
      async->set_data_defaults(se::async_scheduler::host_data_defaults());
      if (tree)
        async->set_watch_root(tree);
      // A shared manager's async home attaches cross_thread, as pycvc's Exec's does: it may be
      // pumped on any thread (design 8.3; threads_compiled_in is false only without threads).
      if (lock_mgr)
        async->set_lock_manager(lock_mgr, se::lock_attach{shared && se::threads_compiled_in});
      ictx.sched = async.get();
    }
    add_bench_natives(env);
    if (tree) {
      ictx.root = tree;
      ctx_proc->pid = 0;
      ictx.proc = ctx_proc;
      ictx.pid = 0;
      ictx.uid = "bench";
      ictx.cluster_id = "local";
      ictx.node_id = "local";
      se::register_intrinsics(env, &ictx);
    }
    if (o.flow == "other")
      base().declare_channel("bench.other", {8, false, se::channel_full::refuse});
  }
  world(const world &) = delete;
  world &operator=(const world &) = delete;
  ~world() {
    // No kernel may outlive the scheduler it posts to, nor a lane job the host it reports to.
    if (host)
      host->shutdown();
    host.reset();
    lanes.clear();
    group.reset();
    async.reset();
    sync.reset();
  }

  // The async scheduler: the world's own, or its group's.
  se::async_scheduler *as() const { return group ? &group->sched() : async.get(); }
  se::scheduler_base &base() { return sync ? static_cast<se::scheduler_base &>(*sync) : *as(); }

  // An async host whose kernels run `where`: background (the app's task pool), lane (a
  // cvc::async_lane named "bench"), or inline (the sync scheduler: in the step that calls).
  void make_host(const std::string &where) {
    if (sync) {
      host = std::make_unique<se::async_host>(sync.get());
      return;
    }
    host = std::make_unique<se::async_host>(*as(), app);
    if (where == "lane")
      add_lane("bench");
  }
  void add_lane(const std::string &name) {
    unpinned_scope u; // the lane's thread must not inherit the driver's pin
    lanes.push_back(std::make_unique<cvc::async_lane>(name));
    host->add_lane(name, *lanes.back());
  }

  // The environment a process runs in: its own scope over the shared one ("extend": the
  // builtins, intrinsics and natives shared, so concurrent programs don't clobber each other's
  // globals; one scope level more than pycvc, which runs one program at a time in its shared
  // environment), or a whole default environment of its own ("own": as Ariadne builds one per
  // action).
  se::environment_ptr process_env(const std::string &mode) {
    if (mode != "own")
      return se::environment::extend(env);
    auto own = se::builtins::make_default_environment();
    add_bench_natives(own);
    if (tree)
      se::register_intrinsics(own, &ictx);
    return own;
  }

  // A group's execute copies the AST first (td B12), as a host's submit to a group does.
  int submit(const std::string &src, se::execute_options opts) {
    return sync    ? sync->execute(src, opts)
           : group ? group->execute(src, opts)
                   : async->execute(src, opts);
  }
  int submit(const se::value_t &ast, se::execute_options opts) {
    return sync    ? sync->execute(ast, opts)
           : group ? group->execute(ast, opts)
                   : async->execute(ast, opts);
  }
  std::optional<se::process_info> info(int pid) const {
    return sync ? sync->get_process_info(pid) : as()->get_process_info(pid);
  }
  uint64_t total_steps() const {
    return sync ? sync->get_stats().total_steps : as()->get_stats().total_steps;
  }
  int process_count() const { return sync ? sync->process_count() : as()->process_count(); }
  bool kill(int pid) { return sync ? sync->kill(pid) : as()->kill(pid); }
  // The scheduler's lock home (made by set_lock_manager for locks=private and shared).
  se::detail::lock_home *lock_home() { return sync ? sync->locks() : as()->locks(); }
  se::lock_stats lock_stats() const { return lock_mgr ? lock_mgr->stats() : se::lock_stats{}; }
  // One scheduler step, as a pump would take it (the async one wakes the frame waiters first).
  // Returns whether a process stepped.
  bool step_one() {
    if (sync)
      return sync->step() != 0;
    as()->wake_awaiting();
    return as()->sync_step() != 0;
  }
};

// Register the async functions the async scenarios call, on w's host, run `where`.
void register_kernels(world &w, const kernel_log_ptr &log, const std::string &where) {
  se::async_options opts;
  if (where == "lane")
    opts.where = se::executor::on_lane("bench");
  else if (where == "inline")
    opts.where = se::executor::inline_call();
  // (bench-noop i): i, at once. Pure overhead of an async call.
  se::register_async_fn(
      w.env, *w.host, "bench-noop",
      [log](std::span<const se::value_t> a) -> se::async_kernel {
        const int64_t i = int_arg(a, 0, 0);
        log->stamp(log->issue_ns, i); // the driver, in the step that makes the call
        return [log, i](se::async_call &) -> se::value_t {
          log->stamp(log->start_ns, i);
          log->mark(i);
          return se::value_t(i);
        };
      },
      opts);
  // (bench-sleep1ms i): i after a 1 ms blocking wait (I/O-like).
  se::register_async_fn(
      w.env, *w.host, "bench-sleep1ms",
      [log](std::span<const se::value_t> a) -> se::async_kernel {
        const int64_t i = int_arg(a, 0, 0);
        return [log, i](se::async_call &) -> se::value_t {
          block_1ms();
          log->mark(i);
          return se::value_t(i);
        };
      },
      opts);
  // (bench-cpu100us i): i after 100 us of busy CPU.
  se::register_async_fn(
      w.env, *w.host, "bench-cpu100us",
      [log](std::span<const se::value_t> a) -> se::async_kernel {
        const int64_t i = int_arg(a, 0, 0);
        return [log, i](se::async_call &) -> se::value_t {
          spin_for_ns(100000);
          log->mark(i);
          return se::value_t(i);
        };
      },
      opts);
  // (bench-big i): a 1 MiB string. What the host keeps of a call's result shows in memory.
  se::register_async_fn(
      w.env, *w.host, "bench-big",
      [log](std::span<const se::value_t> a) -> se::async_kernel {
        const int64_t i = int_arg(a, 0, 0);
        return [log, i](se::async_call &) -> se::value_t {
          log->mark(i);
          return se::value_t(std::string(std::size_t(1) << 20, 'x'));
        };
      },
      opts);
  // (bench-block i): i, once the bench releases the log's latch. A call that stays in flight.
  se::register_async_fn(
      w.env, *w.host, "bench-block",
      [log](std::span<const se::value_t> a) -> se::async_kernel {
        const int64_t i = int_arg(a, 0, 0);
        return [log, i](se::async_call &) -> se::value_t {
          log->started.fetch_add(1);
          std::unique_lock<std::mutex> lk(log->mu);
          log->latch_cv.wait(lk, [&] { return log->released; });
          lk.unlock();
          log->mark(i);
          return se::value_t(i);
        };
      },
      opts);
  // (bench-fanout chunks us [max_par]): a parallel_for of `chunks` chunks of `us` busy
  // microseconds over app.computePool(), at most max_par wide (0: the pool's width); returns the
  // chunks run. Logs the wait for its first chunk to start, and the whole fan-out's time.
  if (cvc::app *app = w.app) {
    se::register_async_fn(
        w.env, *w.host, "bench-fanout",
        [app, log](std::span<const se::value_t> a) -> se::async_kernel {
          const int64_t chunks = int_arg(a, 0, 64), us = int_arg(a, 1, 50);
          const int64_t max_par = int_arg(a, 2, 0);
          return [app, log, chunks, us, max_par](se::async_call &) -> se::value_t {
            std::atomic<int64_t> ran{0};
            std::atomic<int64_t> first{0};
            const int64_t t0 = now_ns();
            app->computePool().parallel_for(
                static_cast<int>(chunks),
                [&](int) {
                  int64_t expect = 0;
                  first.compare_exchange_strong(expect, now_ns());
                  if (us)
                    spin_for_ns(us * 1000);
                  ran.fetch_add(1, std::memory_order_relaxed);
                },
                static_cast<int>(max_par));
            const int64_t t1 = now_ns();
            {
              std::lock_guard<std::mutex> lk(log->mu);
              log->fanout_wait_ns.push_back(first.load() - t0);
              log->fanout_ns.push_back(t1 - t0);
              log->threads.insert(std::this_thread::get_id());
            }
            return se::value_t(ran.load());
          };
        },
        opts);
  }
}

// Per-program bookkeeping: when each was submitted and finished, and what it returned. Filled by
// execute_options::on_complete, which the schedulers call as a process terminates.
struct tracker {
  std::vector<int> pid;
  std::vector<int64_t> submit_ns, finish_ns;
  std::vector<se::value_t> result;
  std::vector<std::size_t> fresh; // finished since the last sweep
  std::vector<std::size_t> live;  // submitted and not reaped (host=ariadne sweeps these)
  std::size_t completed = 0;
  explicit tracker(std::size_t n) : pid(n, -1), submit_ns(n, 0), finish_ns(n, 0), result(n) {
    fresh.reserve(n);
    live.reserve(n);
  }
  std::function<void(se::value_t)> hook(std::size_t i) {
    return [this, i](se::value_t v) {
      finish_ns[i] = now_ns();
      result[i] = std::move(v);
      ++completed;
      fresh.push_back(i);
    };
  }
  bool all_done() const { return completed == pid.size(); }
};

// After every slice, on the async scheduler: reap what finished, as the hosts do. host=bare looks
// at the processes that just finished (pycvc's run() reaps its one program); host=ariadne walks
// every live process with get_process_info, as Ariadne's pump_and_sweep_actions does each frame
// (O(live) per pump), and reaps the finished ones. The reaped processes' step counts go in kinds.
void sweep(world &w, tracker &t, bool reap, bool ariadne, step_kinds &kinds) {
  if (w.async && reap && ariadne) {
    std::size_t keep = 0;
    for (std::size_t j = 0; j < t.live.size(); ++j) {
      const std::size_t i = t.live[j];
      auto info = w.async->get_process_info(t.pid[i]);
      if (info && !se::is_finished(info->status)) {
        t.live[keep++] = i;
        continue;
      }
      if (info)
        kinds.add(*info);
      w.async->reap(t.pid[i]);
    }
    t.live.resize(keep);
  } else if (w.async && reap) {
    for (std::size_t i : t.fresh) {
      if (auto info = w.async->get_process_info(t.pid[i]))
        kinds.add(*info);
      w.async->reap(t.pid[i]);
    }
  }
  t.fresh.clear();
}

// Why programs didn't finish: the first one that ended badly, or the first still running.
std::string first_failure(world &w, const tracker &t) {
  std::string still;
  for (std::size_t i = 0; i < t.pid.size(); ++i) {
    if (t.finish_ns[i])
      continue;
    auto info = w.info(t.pid[i]);
    if (!info)
      return "program " + std::to_string(i) + " (pid " + std::to_string(t.pid[i]) + ") vanished";
    if (se::is_finished(info->status))
      return "program " + std::to_string(i) + " " + se::to_string(info->status) + ": " +
             info->exit_error.value_or("?");
    if (still.empty())
      still = "program " + std::to_string(i) + " still " + se::to_string(info->status);
  }
  return still;
}

struct drive_cfg {
  std::string driver = "spin"; // async: spin (yield when idle) or poll1ms (sleep 1 ms when idle)
  uint64_t slice_steps = 200000;
  double slice_secs = 0.1; // async only: Ariadne's per-pump time backstop
  double timeout = 120.0;
  bool sleepers = false; // processes sleep: idle stretches are expected
  // When set (async, not driver=group): now_ns() as each step slice begins, after the drain and
  // wake that made a process runnable (async.pool_aging's handoff and driver work).
  std::vector<int64_t> *slice_ns = nullptr;
};

// Pump w's scheduler until done(). The sync scheduler runs in run_steps(slice_steps) slices with
// no time budget, as the CLI's run() has none (a budget would add a clock read per step); the
// slicing only lets after() and the timeout check run. The async one is pumped as Ariadne's
// pump_and_sweep_actions and pycvc's Exec::run pump it: drain_ingress (the kernels' results and
// posts), wake_awaiting, then a sync_run_steps slice (what pycvc's Exec runs: done() reads the
// results it needs, so no slice builds the map of every finished process); it has no wakeup
// signal, so when nothing is runnable the driver yields (spin) or sleeps 1 ms (poll1ms, as
// pycvc did). A group's world (sched.single's driver=group) is pumped the same way through its
// app's exec_pool, and idles as spin does. after() runs after every slice. Returns "" or why it
// gave up.
template <class Done, class After>
std::string drive(world &w, const drive_cfg &d, Done done, After after) {
  const auto deadline = clk::now() + std::chrono::duration<double>(d.timeout);
  if (w.sync) {
    while (!done()) {
      if (!w.sync->has_runnable())
        return "stalled: nothing runnable";
      w.sync->run_steps(d.slice_steps, std::nullopt); // results read by done(), not the map
      after();
      if (!done() && clk::now() > deadline)
        return "timeout";
    }
    return "";
  }
  auto &a = *w.as();
  auto last_busy = clk::now();
  while (!done()) {
    bool runnable;
    if (w.group) {
      // driver=group: the app's pool at threads 0 pumps the group on this thread with the same
      // slice (exec_group::pump: its token and bindings, drain_ingress, wake_awaiting,
      // sync_run_steps). No frame deadline.
      se::exec_group *const g = w.group.get();
      w.pool->pump_all({&g, 1}, se::pump_budget{d.slice_steps, d.slice_secs},
                       std::chrono::steady_clock::time_point::max());
      runnable = a.has_runnable();
    } else {
      a.drain_ingress();
      a.wake_awaiting();
      runnable = a.has_runnable();
      if (runnable) {
        if (d.slice_ns)
          d.slice_ns->push_back(now_ns());
        a.sync_run_steps(d.slice_steps, d.slice_secs);
      }
    }
    after();
    if (done())
      break;
    const auto now = clk::now();
    if (now > deadline)
      return "timeout";
    // A scenario whose processes (sleep ...) says so: a wait with a deadline is not a stall.
    if (runnable || d.sleepers || (w.host && w.host->in_flight() > 0) ||
        a.async_calls_in_flight() > 0) {
      last_busy = now;
    } else if (now - last_busy > std::chrono::seconds(2)) {
      return "stalled: nothing runnable or in flight";
    }
    if (!runnable) {
      if (d.driver == "poll1ms")
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      else
        std::this_thread::yield();
    }
  }
  return "";
}

drive_cfg driver_of(const point_ctx &pc) {
  drive_cfg d;
  d.driver = pc.s("driver", "spin");
  d.timeout = pc.cfg.timeout;
  return d;
}

// The slice_steps sweep key (threaded execution's Stage S, threaded-impl/S2.md S2-Q12): the steps
// one pick of the async scheduler may run of its process (a run). The bench sets it only above 1,
// so a point at 1 builds the scheduler exactly as a binary without the key did (today's loop,
// step_once). Async only: the sync scheduler has no runs.
int64_t slice_of(const point_ctx &pc) { return pc.i("slice_steps", 1); }
void apply_slice(world &w, int64_t slice) {
  if (slice <= 1)
    return;
  if (se::async_scheduler *as = w.as())
    as->set_slice(static_cast<uint64_t>(slice));
}

// Ariadne's default action limits (ariadne.cpp: ariadne.limits.action_max_steps 5000,
// action_max_time 0.1 s, action_max_memory 4 MiB), which it arms on every action.
void arm_ariadne_limits(se::execute_options &opts) {
  opts.max_steps = 5000;
  opts.max_time = 0.1;
  opts.max_memory = uint64_t(4) << 20;
}

// Submit every program in `src` at once, drive them all to completion, check what each returned.
// The measured region is submit through completion. `env_mode`: see world::process_env. The
// point's `host` param (bare|ariadne) picks the sweep and the limits each program gets.
struct flood_out {
  std::vector<int64_t> latency; // per program, submit -> finish
  std::vector<int64_t> finish;  // per program, finish relative to the first submit
};

flood_out run_flood(world &w, point_ctx &pc, meter &m, rep_out &o,
                    const std::vector<std::string> &src, const std::vector<std::string> &expect,
                    const std::string &env_mode, bool reap,
                    std::function<void(se::execute_options &, std::size_t)> tune = nullptr) {
  tracker t(src.size());
  step_kinds kinds;
  const drive_cfg d = driver_of(pc);
  const bool ariadne = pc.s("host", "bare") == "ariadne";
  const uint64_t steps0 = w.total_steps();
  m.begin();
  for (std::size_t i = 0; i < src.size(); ++i) {
    se::execute_options opts;
    opts.env = w.process_env(env_mode);
    opts.on_complete = t.hook(i);
    if (ariadne)
      arm_ariadne_limits(opts);
    if (tune)
      tune(opts, i);
    t.submit_ns[i] = now_ns();
    t.pid[i] = w.submit(src[i], opts);
    t.live.push_back(i);
  }
  const int64_t submitted = now_ns();
  const std::string why =
      drive(w, d, [&] { return t.all_done(); }, [&] { sweep(w, t, reap, ariadne, kinds); });
  m.end();
  o.steps_total = w.total_steps() - steps0;
  if (!why.empty())
    o.fail(why + ": " + first_failure(w, t));
  // What the reaped processes ran is in kinds already; the rest are still in the scheduler.
  if (!(w.async && reap))
    for (std::size_t i = 0; i < src.size(); ++i)
      if (auto info = w.info(t.pid[i]))
        kinds.add(*info);
  o.kinds = kinds;
  o.programs = static_cast<int64_t>(src.size());
  if (!src.empty()) {
    // Submitting is part of the region (parse or environment per program, the async
    // scheduler's settings reads); this is its share.
    o.extra.i("submit_ns_total", submitted - t.submit_ns[0])
        .d("ns_per_submit", double(submitted - t.submit_ns[0]) / double(src.size()));
  }
  flood_out f;
  for (std::size_t i = 0; i < src.size(); ++i) {
    if (!t.finish_ns[i])
      continue;
    const std::string got = se::to_string(t.result[i]);
    if (got != expect[i])
      o.fail("program " + std::to_string(i) + " returned " + got + ", expected " + expect[i]);
    f.latency.push_back(t.finish_ns[i] - t.submit_ns[i]);
    f.finish.push_back(t.finish_ns[i] - m.a.wall);
  }
  if (kinds.have && kinds.async_calls)
    o.async_calls = static_cast<int64_t>(kinds.async_calls);
  return f;
}

// ---------------------------------------------------------------------------------------------
// The DSL programs of the evaluator and single-process scenarios: the same source for every
// executor, sized by the sweep point, with the result each must return.
// ---------------------------------------------------------------------------------------------

std::string istr(int64_t v) { return std::to_string(v); }

int64_t fib(int64_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

struct eval_prog {
  std::string name, what;
  std::function<std::string(const point_ctx &)> src;
  std::function<std::string(const point_ctx &)> expect;
  std::function<int64_t(const point_ctx &)> iters; // the unit ns_per_iter divides by
  bool recursive_ok;                               // the recursive evaluator has every form used
  bool sched;                                      // also a sched.single.* scenario
  sizes_t sizes, smoke;
};

// `n` iterations of `body` in a while loop over i, after `setup`; returns `result`.
std::string loop_src(int64_t n, const std::string &setup, const std::string &body,
                     const std::string &result) {
  return "(begin " + setup + " (set i 0) (while (< i " + istr(n) + ") (begin " + body +
         " (set i (+ i 1)))) " + result + ")";
}

const std::vector<eval_prog> &eval_programs() {
  using P = const point_ctx &;
  const auto n_iters = [](P pc) { return pc.i("n"); };
  const auto n_sizes = [](int64_t n, int64_t smoke) {
    return std::pair<sizes_t, sizes_t>{{{"n", {istr(n)}}}, {{"n", {istr(smoke)}}}};
  };
  static const std::vector<eval_prog> p = [&] {
    std::vector<eval_prog> v;
    const auto add = [&](std::string name, std::string what, auto src, auto expect, auto iters,
                         bool rec, bool sched, sizes_t sizes, sizes_t smoke) {
      v.push_back({std::move(name), std::move(what), src, expect, iters, rec, sched,
                   std::move(sizes), std::move(smoke)});
    };
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "arith_loop", "a while loop summing 0..n-1",
          [](P pc) { return loop_src(pc.i("n"), "(set s 0)", "(set s (+ s i))", "s"); },
          [](P pc) { return istr(pc.i("n") * (pc.i("n") - 1) / 2); }, n_iters, true, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(20, 8);
      add(
          "fib", "recursive (fib n); an iteration is one call",
          [](P pc) {
            return "(begin (defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) (fib " +
                   istr(pc.i("n")) + "))";
          },
          [](P pc) { return istr(fib(pc.i("n"))); },
          [](P pc) { return 2 * fib(pc.i("n") + 1) - 1; }, true, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(30000, 300);
      add(
          "closure_calls", "a lambda called n times",
          [](P pc) {
            return loop_src(pc.i("n"), "(set f (lambda (x) (+ x 1))) (set s 0)", "(set s (f s))",
                            "s");
          },
          [](P pc) { return istr(pc.i("n")); }, n_iters, true, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "closure_map",
          "collections.map with a lambda over a list of n (the recursive evaluator's natives "
          "can't call DSL functions)",
          [](P pc) {
            const int64_t n = pc.i("n");
            return "(begin (set l (collect (range " + istr(n) +
                   "))) (set m (collections.map l (lambda (x) (* x 2)))) (nth m " + istr(n - 1) +
                   "))";
          },
          [](P pc) { return istr(2 * (pc.i("n") - 1)); }, n_iters, false, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(30000, 300);
      add(
          "list_build_walk", "append n items to a list, then sum it with for",
          [](P pc) {
            return loop_src(pc.i("n"), "(set l (list))", "(append l i)",
                            "(begin (set s 0) (for x l (set s (+ s x))) s)");
          },
          [](P pc) { return istr(pc.i("n") * (pc.i("n") - 1) / 2); }, n_iters, true, true, s, sm);
    }
    add(
        "dict_ops", "get-attr + set-attr on a dict of k keys (dicts are linear: sweep k), n times",
        [](P pc) {
          const int64_t k = pc.i("k");
          return "(begin (set d (dict)) (set keys (list)) (set j 0) (while (< j " + istr(k) +
                 ") (begin (set kk (str-concat \"key\" (str j))) (append keys kk) (set-attr d kk "
                 "0) (set j (+ j 1)))) (set i 0) (while (< i " +
                 istr(pc.i("n")) + ") (begin (set kk (nth keys (% i " + istr(k) +
                 "))) (set-attr d kk (+ (get-attr d kk) 1)) (set i (+ i 1)))) (set tot 0) (for "
                 "kk keys (set tot (+ tot (get-attr d kk)))) tot)";
        },
        [](P pc) { return istr(pc.i("n")); }, n_iters, true, true,
        {{"n", {"20000"}}, {"k", {"4", "64", "512"}}}, {{"n", {"300"}}, {"k", {"16"}}});
    add(
        "string_ops",
        "str, str-concat, string.substring, string.length, n times; lit=long uses a 24-char "
        "literal (past the 15-char small-string buffer)",
        [](P pc) {
          const std::string lit =
              pc.s("lit", "short") == "long" ? "item-with-a-long-prefix-" : "item-";
          return loop_src(pc.i("n"), "(set c 0)",
                          "(set x (str-concat \"" + lit +
                              "\" (str i))) (set c (+ c (string.length (string.substring x 0 5))))",
                          "c");
        },
        [](P pc) { return istr(5 * pc.i("n")); }, n_iters, true, true,
        {{"n", {"20000"}}, {"lit", {"short", "long"}}},
        {{"n", {"300"}}, {"lit", {"short", "long"}}});
    {
      auto [s, sm] = n_sizes(5000, 100);
      add(
          "exceptions", "try / raise ValueError / catch, n times",
          [](P pc) {
            return loop_src(pc.i("n"), "(set c 0)",
                            "(set c (+ c (try (raise (ValueError \"boom\")) (catch (ValueError e) "
                            "1))))",
                            "c");
          },
          [](P pc) { return istr(pc.i("n")); }, n_iters, true, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "generators", "next over (range n) until it is done",
          [](P pc) {
            return "(begin (set g (range " + istr(pc.i("n")) +
                   ")) (set s 0) (set x (next g)) (while (not (is-null x)) (begin (set s (+ s x)) "
                   "(set x (next g)))) s)";
          },
          [](P pc) { return istr(pc.i("n") * (pc.i("n") - 1) / 2); }, n_iters, true, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "for_range", "for over the generator (range n) (the recursive for takes lists only)",
          [](P pc) {
            return "(begin (set s 0) (for x (range " + istr(pc.i("n")) + ") (set s (+ s x))) s)";
          },
          [](P pc) { return istr(pc.i("n") * (pc.i("n") - 1) / 2); }, n_iters, false, true, s, sm);
    }
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "native_calls", "a registered trivial native (bench-inc) called n times",
          [](P pc) { return loop_src(pc.i("n"), "(set s 0)", "(set s (bench-inc s))", "s"); },
          [](P pc) { return istr(pc.i("n")); }, n_iters, true, true, s, sm);
    }
    add(
        "closure_body",
        "a defun of p parameters with a body of `forms` forms (a body of more than one is "
        "rebuilt as a (begin ...) list on every call), called n times",
        [](P pc) {
          const int64_t p = pc.i("p"), forms = pc.i("forms");
          std::string params, args, sum = "(+ 1";
          for (int64_t j = 0; j < p; ++j) {
            params += (j ? " a" : "a") + istr(j);
            args += " 1";
            sum += " a" + istr(j);
          }
          sum += ")";
          const std::string body = forms > 1 ? "(set tt 1) (set uu 2) " + sum : sum;
          return loop_src(pc.i("n"), "(defun f (" + params + ") " + body + ") (set s 0)",
                          "(set s (+ s (f" + args + ")))", "s");
        },
        [](P pc) { return istr(pc.i("n") * (1 + pc.i("p"))); }, n_iters, true, false,
        {{"n", {"30000"}}, {"p", {"0", "1", "4"}}, {"forms", {"1", "3"}}},
        {{"n", {"300"}}, {"p", {"0", "4"}}, {"forms", {"1", "3"}}});
    add(
        "lookup_depth",
        "the arith loop over globals (s, i, g) run inside `depth` nested calls, so each "
        "reference walks depth+1 scopes; names=long uses 24-character names",
        [](P pc) {
          const bool lng = pc.s("names", "short") == "long";
          const std::string s = lng ? "accumulated_sum_variable" : "s";
          const std::string i = lng ? "loop_index_variable_name" : "i";
          const std::string g = lng ? "global_increment_by_name" : "g";
          std::string loop = "(begin (set " + s + " 0) (set " + i + " 0) (while (< " + i + " " +
                             istr(pc.i("n")) + ") (begin (set " + s + " (+ " + s + " " + g +
                             ")) (set " + i + " (+ " + i + " 1)))) " + s + ")";
          // Each level is a lambda made inside the call of the one around it, so its scope
          // extends that call's: the loop runs `depth` scopes below the globals. (A head can't
          // be a lambda form, so each is bound, to a global, then called.)
          for (int64_t d = pc.i("depth") - 1; d >= 0; --d)
            loop = "(begin (set f" + istr(d) + " (lambda () " + loop + ")) (f" + istr(d) + "))";
          return "(begin (set " + g + " 1) (set " + s + " 0) (set " + i + " 0) " + loop + ")";
        },
        [](P pc) { return istr(pc.i("n")); }, n_iters, true, false,
        {{"n", {"30000"}}, {"depth", {"0", "4", "16"}}, {"names", {"short", "long"}}},
        {{"n", {"300"}}, {"depth", {"0", "4"}}, {"names", {"short", "long"}}});
    {
      auto [s, sm] = n_sizes(20000, 300);
      add(
          "try_noraise", "a try whose body doesn't raise, n times (the try form's setup alone)",
          [](P pc) {
            return loop_src(pc.i("n"), "(set s 0)",
                            "(set s (+ s (try 1 (catch (ValueError e) 0))))", "s");
          },
          [](P pc) { return istr(pc.i("n")); }, n_iters, true, false, s, sm);
    }
    add(
        "raise_depth",
        "a raise d calls deep, caught at the top (traceback capture and the unwinding), n times",
        [](P pc) {
          return loop_src(
              pc.i("n"),
              "(defun r (d) (if (= d 0) (raise (ValueError \"x\")) (+ 1 (r (- d 1))))) "
              "(set c 0)",
              "(set c (+ c (try (r " + istr(pc.i("d")) + ") (catch (ValueError e) 1))))", "c");
        },
        [](P pc) { return istr(pc.i("n")); }, n_iters, true, false,
        {{"n", {"2000"}}, {"d", {"0", "16", "64"}}}, {{"n", {"50"}}, {"d", {"0", "16"}}});
    {
      auto [s, sm] = n_sizes(40000, 300);
      add(
          "yield_gen", "for over a DSL generator that yields n values (stackless only: yield)",
          [](P pc) {
            return "(begin (set g (generator (lambda () (begin (set j 0) (while (< j " +
                   istr(pc.i("n")) +
                   ") (begin (yield j) (set j (+ j 1)))))))) (set s 0) (for x g (set s (+ s x))) "
                   "s)";
          },
          [](P pc) { return istr(pc.i("n") * (pc.i("n") - 1) / 2); }, n_iters, false, false, s, sm);
    }
    add(
        "tail_rec",
        "a self-recursive defun in tail position n deep (no TCO: the stack and heap grow; "
        "stackless and schedulers only, the recursive evaluator would overflow the C++ stack)",
        [](P pc) {
          return "(begin (defun lp (n acc) (if (= n 0) acc (lp (- n 1) (+ acc 1)))) (lp " +
                 istr(pc.i("n")) + " 0))";
        },
        [](P pc) { return istr(pc.i("n")); }, n_iters, false, true,
        {{"n", {"1000", "10000", "100000"}}}, {{"n", {"1000"}}});
    {
      auto [s, sm] = n_sizes(20000, 300);
      add(
          "range_create", "(next (range 3)) per iteration: a generator built and stepped once",
          [](P pc) {
            return loop_src(pc.i("n"), "(set s 0)", "(set s (+ s 1 (next (range 3))))", "s");
          },
          [](P pc) { return istr(pc.i("n")); }, n_iters, true, false, s, sm);
    }
    add(
        "method_send",
        "(send o \"m\" s) where m is defined `depth` classes up the __super__ chain (stackless "
        "only: send calls a DSL method from a native)",
        [](P pc) {
          const int64_t depth = std::max<int64_t>(1, pc.i("depth"));
          std::string setup = "(defclass A0 (m (self x) (+ x 1)))";
          for (int64_t d = 1; d < depth; ++d)
            setup += " (defclass A" + istr(d) + " (A" + istr(d - 1) + "))";
          setup += " (set o (A" + istr(depth - 1) + ")) (set s 0)";
          return loop_src(pc.i("n"), setup, "(set s (send o \"m\" s))", "s");
        },
        [](P pc) { return istr(pc.i("n")); }, n_iters, false, false,
        {{"n", {"20000"}}, {"depth", {"1", "4"}}}, {{"n", {"300"}}, {"depth", {"1", "4"}}});
    return v;
  }();
  return p;
}

void check_result(rep_out &o, const se::value_t &got, const std::string &expect) {
  const std::string g = se::to_string(got);
  if (g != expect)
    o.fail("returned " + g + ", expected " + expect);
}

// A program with its process killed or failed: the reason, for the record.
std::string end_reason(world &w, int pid) {
  auto info = w.info(pid);
  if (!info)
    return "pid " + std::to_string(pid) + " vanished";
  return std::string(se::to_string(info->status)) + ": " + info->exit_error.value_or("");
}

// Run one pre-parsed program as a single process to completion on w; the measured region is
// submit through completion. Returns its pid.
int run_single(world &w, point_ctx &pc, meter &m, rep_out &o, const se::value_t &ast,
               const std::string &expect, std::function<void(se::execute_options &)> tune = nullptr,
               std::vector<int64_t> *slice_ns = nullptr) {
  tracker t(1);
  step_kinds kinds;
  se::execute_options opts;
  opts.env = w.process_env("extend");
  opts.on_complete = t.hook(0);
  if (tune)
    tune(opts);
  const uint64_t steps0 = w.total_steps();
  m.begin();
  t.submit_ns[0] = now_ns();
  t.pid[0] = w.submit(ast, opts);
  drive_cfg d = driver_of(pc);
  d.slice_ns = slice_ns;
  const std::string why = drive(w, d, [&] { return t.all_done(); }, [] {});
  m.end();
  o.steps_total = w.total_steps() - steps0;
  if (auto info = w.info(t.pid[0]))
    kinds.add(*info);
  o.kinds = kinds;
  if (!why.empty())
    o.fail(why + ": " + end_reason(w, t.pid[0]));
  else if (!t.finish_ns[0])
    o.fail(end_reason(w, t.pid[0]));
  else
    check_result(o, t.result[0], expect);
  return t.pid[0];
}

// Run a pre-parsed program to completion on a bare stackless evaluator in env, measured.
void run_stackless(meter &m, rep_out &o, const se::environment_ptr &env, const se::value_t &ast,
                   const std::string &expect) {
  se::stackless_evaluator ev(env);
  se::coverage_shard shard;
  if (bench_coverage())
    ev.context().coverage = &shard; // dropped unmerged: what is measured is the counting
  m.begin();
  se::evaluator_state st = ev.create_state(ast);
  while (!ev.step(st)) {
  }
  m.end();
  o.steps_total = st.stats.get_step_count();
  o.kinds.add(st.stats);
  check_result(o, st.result, expect);
}

// Processes waiting now (on a message, a sleep or a call).
int64_t waiting_count(world &w) {
  const se::scheduler_stats s = w.base().get_stats();
  return s.total_processes - s.running - s.ready - s.paused - s.terminated - s.killed - s.failed;
}

// Run w until `want` processes wait (outside any measured region). The sync scheduler counts
// message waiters as runnable, so it runs bounded slices and counts. Returns "" or why not.
std::string wait_parked(world &w, int64_t want, double timeout) {
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  for (;;) {
    if (w.async) {
      w.async->drain_ingress();
      if (w.async->has_runnable())
        w.async->sync_run(200000, 0.1);
    } else {
      w.sync->run(static_cast<uint64_t>(4 * want + 100), std::nullopt);
    }
    const int64_t waiting = waiting_count(w);
    if (waiting >= want)
      return "";
    if (clk::now() > deadline || (w.async && !w.async->has_runnable()))
      return istr(waiting) + " of " + istr(want) + " processes parked";
  }
}

// Submit b bystander processes, each `body(i)`, and park them all. Each runs in its own scope over
// `env` when given (an environment with intrinsics of its own), else over the world's.
std::string park_bystanders(world &w, int64_t b, const std::function<std::string(int64_t)> &body,
                            double timeout, const se::environment_ptr &env = nullptr) {
  if (b <= 0)
    return "";
  const int64_t before = waiting_count(w);
  for (int64_t i = 0; i < b; ++i) {
    se::execute_options opts;
    opts.env = env ? se::environment::extend(env) : w.process_env("extend");
    w.submit(body(i), opts);
  }
  return wait_parked(w, before + b, timeout);
}

std::string parked_on_never(int64_t) { return "(begin (msg-recv \"bench.never\") 1)"; }

// Exactly `steps` scheduler steps (for loops that never finish), outside or inside a region.
void run_steps(world &w, uint64_t steps) {
  if (w.sync)
    w.sync->run(steps, std::nullopt);
  else
    w.async->sync_run(steps, std::nullopt);
}

// A loop that runs far longer than any measurement: killed once measured.
const se::value_t &forever_ast() {
  static const se::value_t a =
      se::parse("(begin (set i 0) (while (< i 1000000000) (set i (+ i 1))) i)");
  return a;
}

// sched.scaling's rep, and sched.slice_fair's: `p` endless loops on w (each one's options tuned by
// `tune`), run until every one has started, then exactly `steps` steps measured. The step count is
// checked, and that every loop still runs (a rep where one ended fails). Records the fewest eval
// steps a running loop got, the most, and their ratio (extra.fairness); kills the loops. Returns
// the fewest and the most ({0, 0} when no loop ran).
std::pair<uint64_t, uint64_t>
run_endless_loops(world &w, meter &m, rep_out &o, int64_t p, uint64_t steps,
                  const std::function<void(se::execute_options &)> &tune = nullptr) {
  std::vector<int> pids;
  for (int64_t j = 0; j < p; ++j) {
    se::execute_options opts;
    opts.env = w.process_env("extend");
    if (tune)
      tune(opts);
    pids.push_back(w.submit(forever_ast(), opts));
  }
  run_steps(w, static_cast<uint64_t>(2 * p + 1000)); // every process has started
  const uint64_t steps0 = w.total_steps();
  m.begin();
  run_steps(w, steps);
  m.end();
  o.steps_total = w.total_steps() - steps0;
  if (*o.steps_total != steps)
    o.fail("ran " + istr(int64_t(*o.steps_total)) + " steps, expected " + istr(int64_t(steps)));
  uint64_t lo = UINT64_MAX, hi = 0;
  for (int pid : pids) {
    auto info = w.info(pid);
    if (!info || se::is_finished(info->status)) {
      o.fail("a loop ended: " + end_reason(w, pid));
      continue;
    }
    lo = std::min(lo, info->eval_steps);
    hi = std::max(hi, info->eval_steps);
  }
  if (hi)
    o.extra.i("process_steps_min", int64_t(lo))
        .i("process_steps_max", int64_t(hi))
        .d("fairness", double(lo) / double(hi));
  for (int pid : pids)
    w.kill(pid);
  return {hi ? lo : 0, hi};
}

// A JSON array of integers.
std::string json_ints(const std::vector<int64_t> &v) {
  std::string s = "[";
  for (std::size_t i = 0; i < v.size(); ++i)
    s += (i ? ", " : "") + istr(v[i]);
  return s + "]";
}

int64_t median_of(std::vector<int64_t> v) {
  if (v.empty())
    return 0;
  std::sort(v.begin(), v.end());
  return pct_at(v, 0.5);
}

// Submit `src` (one program each), drive them to completion and check them, outside any meter:
// a batch of a scenario that times several. Returns "" or why it failed.
std::string run_batch(world &w, const point_ctx &pc, const std::vector<std::string> &src,
                      const std::vector<std::string> &expect, bool reap, step_kinds &kinds,
                      std::vector<int64_t> *latency = nullptr) {
  tracker t(src.size());
  for (std::size_t i = 0; i < src.size(); ++i) {
    se::execute_options opts;
    opts.env = w.process_env("extend");
    opts.on_complete = t.hook(i);
    t.submit_ns[i] = now_ns();
    t.pid[i] = w.submit(src[i], opts);
  }
  const std::string why = drive(
      w, driver_of(pc), [&] { return t.all_done(); }, [&] { sweep(w, t, reap, false, kinds); });
  if (!why.empty())
    return why + ": " + first_failure(w, t);
  for (std::size_t i = 0; i < src.size(); ++i) {
    const std::string got = se::to_string(t.result[i]);
    if (got != expect[i])
      return "program " + istr(int64_t(i)) + " returned " + got + ", expected " + expect[i];
    if (latency)
      latency->push_back(t.finish_ns[i] - t.submit_ns[i]);
  }
  return "";
}

#if defined(_WIN32)
// The efficiency class of logical CPU lp (cvc/core/cpu_placement.h: Windows CPU sets), or -1.
int lp_efficiency(int lp) {
  static const std::vector<int> eff = [] {
    std::vector<int> e;
    for (const cvc::logical_cpu &c : cvc::logical_cpus()) {
      if (e.size() <= std::size_t(c.index))
        e.resize(std::size_t(c.index) + 1, -1);
      e[std::size_t(c.index)] = int(c.efficiency);
    }
    return e;
  }();
  return lp >= 0 && std::size_t(lp) < eff.size() ? eff[std::size_t(lp)] : -1;
}
#endif

// The efficiency class of the CPU the calling thread runs on now (Windows), or -1.
int current_cpu_efficiency() {
#if defined(_WIN32)
  PROCESSOR_NUMBER pn{};
  GetCurrentProcessorNumberEx(&pn);
  return pn.Group == 0 ? lp_efficiency(pn.Number) : -1;
#else
  return -1;
#endif
}

// The highest efficiency class among the CPUs the process may use (Windows), or -1. Called once
// per share, after the run, so it reads the CPU sets each time rather than caching them.
int fastest_cpu_efficiency() {
#if defined(_WIN32)
  int fast = -1;
  for (const cvc::logical_cpu &c : cvc::logical_cpus())
    fast = std::max(fast, int(c.efficiency));
  return fast;
#else
  return -1;
#endif
}

// ---------------------------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------------------------

// The policy and locks sweep keys (docs/STATE_EXEC_BENCH.md), on the scenarios that build their
// world with world_opts::of: the scheduler's policy, and which lock manager it gets. Both run at
// their default (rr, none) unless swept, e.g. --size policy=rr,priority_rr or
// --size locks=none,shared (L3's paired gate). A locks value with no manager behind it is
// skipped, not mis-measured.
void add_policy_and_locks(scenario &sc) {
  for (sizes_t *s : {&sc.sizes, &sc.smoke}) {
    s->push_back({"policy", {"rr"}});
    s->push_back({"locks", {"none"}});
  }
  sc.accept = [prev = std::move(sc.accept)](const std::string &exec, const point_ctx &pc) {
    const std::string locks = pc.s("locks", "none");
    if (locks != "none" && locks != "private" && locks != "shared") {
      std::printf("  %-28s %-9s %-34s skipped: locks=%s is not none, private or shared\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(), locks.c_str());
      return false;
    }
    return !prev || prev(exec, pc);
  };
}

// msg.*'s flow sweep key (world_opts::flow): none (the default) or other. Any other value is
// skipped rather than run as none, where its records would name a point they did not measure.
void add_flow(scenario &sc) {
  for (sizes_t *s : {&sc.sizes, &sc.smoke})
    s->push_back({"flow", {"none"}});
  sc.accept = [prev = std::move(sc.accept)](const std::string &exec, const point_ctx &pc) {
    const std::string flow = pc.s("flow", "none");
    if (flow != "none" && flow != "other") {
      std::printf("  %-28s %-9s %-34s skipped: flow=%s is not none or other\n", pc.sc.name.c_str(),
                  exec.c_str(), params_text(pc.params).c_str(), flow.c_str());
      return false;
    }
    return !prev || prev(exec, pc);
  };
}

// The slice_steps sweep key (slice_of, apply_slice), on a scenario's async points: `sizes` by
// default, `smoke` with --smoke. A value that is not a step count of 1 or more (0, a word) is
// skipped rather than run at 1, where its records would name a point they did not measure.
void add_slice_steps(scenario &sc, std::vector<std::string> sizes, std::vector<std::string> smoke) {
  sc.sizes.push_back({"slice_steps", std::move(sizes)});
  sc.smoke.push_back({"slice_steps", std::move(smoke)});
  sc.async_only.insert("slice_steps");
  sc.accept = [prev = std::move(sc.accept)](const std::string &exec, const point_ctx &pc) {
    const std::string v = pc.s("slice_steps", "1");
    if (pc.i("slice_steps", 1) < 1 || istr(pc.i("slice_steps", 1)) != v) {
      std::printf("  %-28s %-9s %-34s skipped: slice_steps=%s is not a step count of 1 or more\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(), v.c_str());
      return false;
    }
    return !prev || prev(exec, pc);
  };
}

// ---------------------------------------------------------------------------------------------
// The lock scenarios' pieces (group M, docs/STATE_EXEC_LOCKS.md 11.2)
// ---------------------------------------------------------------------------------------------

// Every lock scenario's world: a manager of its own attached before anything runs, so no lock
// request pays for making the home. `threading` single is locks=private (a single-mode manager),
// shared is locks=shared (a shared-mode one, every operation under its mutex; design 8.3).
world_opts lock_world(const std::string &threading = "single") {
  world_opts o;
  o.locks = threading == "shared" ? "shared" : "private";
  return o;
}

// `body` in a loop that runs far longer than any measurement (the process is killed once measured).
std::string lock_forever(const std::string &body) {
  return "(begin (set i 0) (while (< i 1000000000) (begin " + body + " (set i (+ i 1)))) i)";
}

// `s` as a DSL string literal.
std::string dsl_string(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// The fastest run of each side of a lock_with_and_without.
struct lock_timing {
  int64_t best_base = INT64_MAX, best_with = INT64_MAX;
  uint64_t base_steps = 0, with_steps = 0;
};

// The native.* method for a lock form: `rounds` runs of the loop without the lock (`base`) and
// with it, alternated, each in a fresh world with its own manager (`setup` prepares it, `tune` the
// process's options), the fastest of each kept. The record's meter is the fastest run with the
// lock. `after_with` sees each world the lock loop ran in, to check it.
lock_timing lock_with_and_without(point_ctx &pc, meter &m, rep_out &o, cvc::app *app,
                                  const se::value_t &base, const se::value_t &with,
                                  const std::string &expect,
                                  const std::function<void(world &)> &setup,
                                  const std::function<void(se::execute_options &)> &tune,
                                  const std::function<void(world &, rep_out &)> &after_with) {
  lock_timing t;
  const int64_t rounds = std::max<int64_t>(1, pc.i("rounds", 1));
  for (int64_t r = 0; r < rounds && o.ok; ++r) {
    {
      world w(pc.executor, app, lock_world(pc.s("threading", "single")));
      if (setup)
        setup(w);
      meter bm;
      rep_out bo;
      run_single(w, pc, bm, bo, base, expect, tune);
      if (!bo.ok)
        o.fail("the loop without the lock: " + bo.error);
      if (bm.wall() < t.best_base) {
        t.best_base = bm.wall();
        t.base_steps = bo.steps_total.value_or(0);
      }
    }
    world w(pc.executor, app, lock_world(pc.s("threading", "single")));
    if (setup)
      setup(w);
    meter wm;
    wm.want_heap = m.want_heap;
    rep_out wo;
    run_single(w, pc, wm, wo, with, expect, tune);
    if (!wo.ok)
      o.fail(wo.error);
    else if (after_with)
      after_with(w, o);
    if (wm.wall() < t.best_with) {
      t.best_with = wm.wall();
      t.with_steps = wo.steps_total.value_or(0);
      m = wm; // the record is the fastest run with the lock
      o.steps_total = wo.steps_total;
      o.kinds = wo.kinds;
    }
  }
  return t;
}

// The driver thread's allocations over one run of `ast` in a fresh world: submit through
// completion, the window run_single's meter counts over, without the meter's probes (thread and
// handle counts, memory), which take longer than the run at the sizes the gates use.
int64_t lock_run_allocs(point_ctx &pc, rep_out &o, cvc::app *app, const se::value_t &ast,
                        const std::string &expect, const std::function<void(world &)> &setup,
                        const std::function<void(se::execute_options &)> &tune) {
  world w(pc.executor, app, lock_world(pc.s("threading", "single")));
  if (setup)
    setup(w);
  tracker t(1);
  se::execute_options opts;
  opts.env = w.process_env("extend");
  opts.on_complete = t.hook(0);
  if (tune)
    tune(opts);
  const uint64_t before = bench_alloc::count;
  t.pid[0] = w.submit(ast, opts);
  const std::string why = drive(w, driver_of(pc), [&] { return t.all_done(); }, [] {});
  const uint64_t after = bench_alloc::count;
  if (!why.empty() || !t.finish_ns[0])
    o.fail("allocation run: " + (why.empty() ? std::string() : why + ": ") +
           end_reason(w, t.pid[0]));
  else if (se::to_string(t.result[0]) != expect)
    o.fail("allocation run: returned " + se::to_string(t.result[0]) + ", expected " + expect);
  return static_cast<int64_t>(after - before);
}

// Park a holder of `key` (exclusive, parked on a channel nobody sends to), then `b` waiters
// queued behind it, each (with-lock key 1). Outside any region. Returns "" or why not.
std::string park_lock_queue(world &w, const std::string &key, int64_t b, double timeout) {
  const std::string holder = "(with-lock \"" + key + "\" (msg-recv \"bench.never\"))";
  std::string why = park_bystanders(w, 1, [&](int64_t) { return holder; }, timeout);
  if (!why.empty())
    return "the holder: " + why;
  const std::string waiter = "(with-lock \"" + key + "\" 1)";
  why = park_bystanders(w, b, [&](int64_t) { return waiter; }, timeout);
  if (!why.empty())
    return "the waiters: " + why;
  return "";
}

// Submit one process of `ast` per entry, each in its own scope, outside any region.
std::vector<int> submit_all(world &w, const std::vector<se::value_t> &asts) {
  std::vector<int> pids;
  for (const se::value_t &ast : asts) {
    se::execute_options opts;
    opts.env = w.process_env("extend");
    pids.push_back(w.submit(ast, opts));
  }
  return pids;
}

// Fail the rep unless every process in `pids` is still running (an endless loop that ended
// failed), then kill them all.
void check_alive_and_kill(world &w, rep_out &o, const std::vector<int> &pids) {
  for (int pid : pids) {
    auto info = w.info(pid);
    if (!info || se::is_finished(info->status))
      o.fail("pid " + istr(pid) + " ended: " + end_reason(w, pid));
  }
  for (int pid : pids)
    w.kill(pid);
}

// lock.cross_thread's section work: `rounds` rounds of xorshift64 on `x`, one dependent chain the
// compiler can neither shorten nor drop (the caller keeps the result). Real CPU work: a section
// that is preempted or lands on a slower core takes longer, which a spin on the clock would hide.
uint64_t burn(uint64_t rounds, uint64_t x) {
  for (uint64_t k = 0; k < rounds; ++k) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
  }
  return x;
}

// burn()'s time per round on the calling thread: the fastest of 5 runs of 2^20 rounds.
double burn_ns_per_round() {
  constexpr uint64_t kRounds = uint64_t(1) << 20;
  uint64_t x = 0x9e3779b97f4a7c15ull ^ uint64_t(now_ns());
  double best = 1e30;
  for (int k = 0; k < 5; ++k) {
    const int64_t t0 = now_ns();
    x = burn(kRounds, x);
    best = std::min(best, double(now_ns() - t0) / double(kRounds));
  }
  volatile uint64_t keep = x;
  (void)keep;
  return best > 0 ? best : 1.0;
}

// lock.cross_thread's hot-key clocks, written by its natives on the worker threads and by the
// lock_test_hooks::cross_home_note hook (a plain function, hence a global): when a wake was last
// posted to each home, and when the last section on the key ended. One key orders every section,
// so the section that ended last before a grant is the previous holder's.
struct xt_clocks {
  static constexpr std::size_t homes = 64;
  std::atomic<int64_t> posted[homes];
  std::atomic<int64_t> last_end{0};
  void reset() {
    for (auto &p : posted)
      p.store(0, std::memory_order_relaxed);
    last_end.store(0, std::memory_order_relaxed);
  }
};
xt_clocks &xt() {
  static xt_clocks c;
  return c;
}

// The hook: the releasing thread hands a wake to another home's port (lock_home::deliver, just
// after the release returned from under the manager's mutex, before the post and its notify).
void xt_note(const se::detail::lock_note &n) {
  if (n.post.what == se::detail::lock_post::kind::wake && n.home < xt_clocks::homes)
    xt().posted[n.home].store(now_ns(), std::memory_order_release);
}

// Installs xt_note on `mgr` for its lifetime (the hooks are the manager's; the library loads them
// at each point, and every hook left null is skipped).
struct xt_hooks_scope {
  se::detail::lock_test_hooks hooks;
  se::lock_manager &mgr;
  explicit xt_hooks_scope(se::lock_manager &m) : mgr(m) {
    hooks.cross_home_note = &xt_note;
    mgr.set_test_hooks(&hooks);
  }
  ~xt_hooks_scope() { mgr.set_test_hooks(nullptr); }
  xt_hooks_scope(const xt_hooks_scope &) = delete;
  xt_hooks_scope &operator=(const xt_hooks_scope &) = delete;
};

// The manager mutex's contended acquisitions and the time they blocked, from s0 to s1, when
// lock_stats counts them (`mutex_waits`, `mutex_wait_ns`: a counter this build may lack); nullopt
// while it does not, so the bench needs no change when the library gains it.
template <class S>
std::optional<std::pair<int64_t, int64_t>> mutex_wait_between(const S &s0, const S &s1) {
  if constexpr (requires { s1.mutex_waits + s1.mutex_wait_ns; })
    return std::pair<int64_t, int64_t>{int64_t(s1.mutex_waits - s0.mutex_waits),
                                       int64_t(s1.mutex_wait_ns - s0.mutex_wait_ns)};
  else
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------
// mt.*: DSL on several threads at once (docs/STATE_EXEC_THREADED.md 6.3).
// ---------------------------------------------------------------------------------------------

// A program of the mt.* scenarios: its source, what it returns, and its iterations per run.
struct mt_prog {
  std::string src, expect;
  int64_t iters = 0;
};

// prog=fib: fib 18 (smoke 10), iterations its calls; prog=exceptions: 2000 caught raises (smoke
// 50); prog=cycle (mt.groups): 2000 closure cycles (smoke 50), each a let scope binding the lambda
// that captured it, so a group's registry has garbage to collect. prog=tree (mt.multi_exec only):
// `n` rounds (2000, smoke 50) of state-set, state-get and state-data-set under the context's
// chroot, after a state-watch on "w"; every 16th round writes "w" (the watch's handler counts in
// "events") and calls bench-post, which posts controls to the next thread's scheduler
// (run_multi_exec). `heavy` (mt.groups' shape=uneven) gives fib, exceptions and cycle about
// kHeavyWork times the work: fib 5 more (fib(n + 6) / fib(n + 1) is about 11.09), 11 times the
// raises or the cycles.
constexpr int64_t kHeavyWork = 11;
mt_prog mt_program(const std::string &prog, bool smoke, bool heavy = false) {
  mt_prog p;
  const int64_t scale = heavy ? kHeavyWork : 1;
  if (prog == "fib") {
    const int64_t size = (smoke ? 10 : 18) + (heavy ? 5 : 0);
    p.src = "(begin (defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) (fib " +
            istr(size) + "))";
    p.expect = istr(fib(size));
    p.iters = 2 * fib(size + 1) - 1;
  } else if (prog == "exceptions") {
    const int64_t size = (smoke ? 50 : 2000) * scale;
    p.src =
        loop_src(size, "(set c 0)",
                 "(set c (+ c (try (raise (ValueError \"boom\")) (catch (ValueError e) 1))))", "c");
    p.expect = istr(size);
    p.iters = size;
  } else if (prog == "cycle") {
    const int64_t n = (smoke ? 50 : 2000) * scale;
    p.src =
        loop_src(n, "(set c 0)", "(set c (+ c (let ((h nil)) (set h (lambda () i)) (h))))", "c");
    p.expect = istr(n * (n - 1) / 2);
    p.iters = n;
  } else if (prog == "tree") {
    const int64_t n = smoke ? 50 : 2000;
    p.src = loop_src(n,
                     "(state-set \"events\" 0) (state-watch \"w\" (lambda (p) (state-incr "
                     "\"events\"))) (set s 0)",
                     "(state-set \"x\" i) (set s (+ s (int (state-get \"x\")))) (state-data-set "
                     "\"k\" (list i s)) (if (= (% i 16) 0) (begin (state-set \"w\" i) "
                     "(bench-post i)))",
                     "(+ s (nth (state-data-get \"k\") 0))");
    p.expect = istr(n * (n - 1) / 2 + (n - 1));
    p.iters = n;
  } else {
    throw std::invalid_argument("prog=" + prog + ": not fib, exceptions, cycle or tree");
  }
  return p;
}

// mt.independent's worker: a thread with its own stackless evaluator and default environment,
// running the program `runs` times from the barrier.
struct ind_worker {
  std::thread th;
  int64_t start = 0, end = 0;
  uint64_t allocs = 0; // the thread's own, over its runs (bench_alloc)
  int eff = -1;
  std::string error;
};

// Where run_independent's threads run, when given (mt.groups: as the pool's pumping threads).
// Thread 0 is the caller's twin: on caller_cpu, or floating at -1. Thread k is worker k's: on
// placement_cpus(performance)[k - 1] while there is one, else floating (exec_pool.cpp). With
// all_workers (pump=continuous with workers, where the caller pumps nothing), thread k is worker
// k + 1's, on placement_cpus(performance)[k].
struct ind_placement {
  int caller_cpu = -1;
  bool all_workers = false;
};

// Run `count` of them from a barrier: each parses its own AST, or runs `shared` when given
// (ast=shared). Returns the wall time from the barrier to the last join, and fills ws.
int64_t run_independent(int64_t count, const mt_prog &p, int64_t runs, const se::value_t *shared,
                        std::vector<ind_worker> &ws, meter *m,
                        const ind_placement *place = nullptr) {
  const std::size_t placed =
      place ? cvc::placement_cpus(cvc::cpu_set::performance).size() : std::size_t(0);
  const auto work = [&](std::atomic<bool> &go, std::atomic<int64_t> &ready, ind_worker &me,
                        std::size_t k) {
    try {
      if (place && place->all_workers) {
        if (k < placed)
          cvc::place_current_thread(cvc::cpu_set::performance, static_cast<unsigned>(k));
      } else if (place && k == 0 && place->caller_cpu >= 0)
        cvc::pin_current_thread(place->caller_cpu);
      else if (place && k > 0 && k - 1 < placed)
        cvc::place_current_thread(cvc::cpu_set::performance, static_cast<unsigned>(k - 1));
      auto env = se::builtins::make_default_environment();
      const se::value_t ast = shared ? *shared : se::parse(p.src);
      se::stackless_evaluator ev(env);
      ready.fetch_add(1);
      while (!go.load(std::memory_order_acquire))
        std::this_thread::yield();
      const uint64_t a0 = bench_alloc::count;
      me.start = now_ns();
      for (int64_t r = 0; r < runs; ++r) {
        se::evaluator_state st = ev.create_state(ast);
        while (!ev.step(st)) {
        }
        if (se::to_string(st.result) != p.expect && me.error.empty())
          me.error = "returned " + se::to_string(st.result) + ", expected " + p.expect;
      }
      me.end = now_ns();
      me.allocs = bench_alloc::count - a0;
      me.eff = current_cpu_efficiency();
    } catch (const std::exception &e) {
      me.error = std::string("exception: ") + e.what();
      ready.fetch_add(1);
    }
    // The cycles the runs left (fib's defun binds a closure in the scope it captured) are the
    // evaluator's registry's, collected as it goes (heap.h).
  };
  ws.clear();
  ws.resize(std::size_t(count));
  std::atomic<bool> go{false};
  std::atomic<int64_t> ready{0};
  {
    unpinned_scope u;
    for (std::size_t k = 0; k < ws.size(); ++k)
      ws[k].th = std::thread([&, wp = &ws[k], k] { work(go, ready, *wp, k); });
  }
  while (ready.load() < count)
    std::this_thread::yield();
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  go.store(true, std::memory_order_release);
  for (auto &w : ws)
    w.th.join();
  const int64_t wall = now_ns() - t0;
  if (m)
    m->end();
  return wall;
}

// mt.multi_exec's thread: it pumps a world of its own and runs the program `runs` times.
struct mx_worker {
  std::thread th;
  int64_t start = 0, end = 0;
  uint64_t steps = 0;
  int eff = -1;
  std::string error;
  std::vector<char> done;          // run r's on_complete ran, with its result
  std::vector<se::value_t> result; // (both outlive the worlds, whose teardown may complete one)
  std::atomic<int> pid{-1};        // the run's process: prog=tree's neighbour pauses it
  int bystander = -1;              // prog=tree: parked; the neighbour re-levels and kills it
};

// prog=tree's posted controls, counted. A command's done runs once, on its target's scheduler
// thread, or with false from that scheduler's destructor (S0.7), so this outlives the worlds. A
// query has no done.
struct mx_controls {
  std::atomic<int64_t> posted{0}, done{0}, applied{0}, queries_posted{0}, queries_run{0};
};

// Run ws.size() threads from a barrier, each driving a world("async", app) of its own with a
// background-pool host, every world over the one app tree (its watch root), pumped as pycvc's
// Exec::run pumps: drain_ingress(), wake_awaiting(), a sync_run_steps(2000000, 0.05) slice while
// anything is runnable, else wait_for_work(now + 50 ms). Each thread submits its own pre-parsed
// AST `runs` times, one run at a time, and reaps each. prog=tree chroots world j at
// bench.mt.t<j>, parks a bystander in it, and gives it bench-post, which posts to world j+1's
// scheduler. Returns the driver's time from the barrier's release to the last thread's end (the
// meter, when given, brackets it); the worlds are gone when it returns.
int64_t run_multi_exec(cvc::app *app, const std::string &prog, const mt_prog &p, int64_t runs,
                       double timeout, std::vector<mx_worker> &ws, mx_controls &ctl, meter *m) {
  static constexpr uint64_t kSliceSteps = 2000000; // Exec::run's slice (pycvc_exec.cpp)
  static constexpr double kSliceSeconds = 0.05;
  static constexpr auto kMaxIdleWait = std::chrono::milliseconds(50);
  const bool tree = prog == "tree";
  const std::size_t n = ws.size();
  for (mx_worker &w : ws) {
    w.done.assign(std::size_t(runs), 0);
    w.result.assign(std::size_t(runs), se::value_t());
  }
  std::vector<se::value_t> asts; // one a thread, so no AST is shared between threads
  for (std::size_t j = 0; j < n; ++j)
    asts.push_back(se::parse(p.src));
  std::vector<std::unique_ptr<world>> worlds;
  for (std::size_t j = 0; j < n; ++j) {
    worlds.push_back(std::make_unique<world>("async", app));
    worlds.back()->make_host("background");
  }
  // A command for world j's neighbour, counted, its done counting what it returned.
  const auto post = [&ctl](se::async_scheduler &to, int pid, se::control_cmd cmd) {
    const bool query = cmd.what == se::control_cmd::kind::query;
    if (!query)
      cmd.done = [&ctl](bool applied) {
        ctl.done.fetch_add(1, std::memory_order_relaxed);
        if (applied)
          ctl.applied.fetch_add(1, std::memory_order_relaxed);
      };
    to.post_control(pid, std::move(cmd));
    (query ? ctl.queries_posted : ctl.posted).fetch_add(1, std::memory_order_relaxed);
  };
  if (tree) {
    const se::value_t parked = se::parse("(begin (msg-recv \"bench.never\") 1)");
    for (std::size_t j = 0; j < n; ++j) {
      world &w = *worlds[j];
      se::apply_chroot(w.ictx, *w.tree, "bench.mt.t" + istr(int64_t(j)));
      se::execute_options opts;
      opts.env = w.process_env("extend");
      ws[j].bystander = w.submit(parked, opts);
      const std::string why = wait_parked(w, 1, timeout);
      if (!why.empty())
        throw std::runtime_error("parking the bystander: " + why);
      // (bench-post i), on thread j: the neighbour's program is paused then resumed (first in,
      // first out, so it is never left paused) and sent a signal it has no handler for (dropped
      // at its next step); its bystander is re-levelled between 0 and 1; and a query reads its
      // stats between its steps.
      se::async_scheduler &to = *worlds[(j + 1) % n]->async;
      mx_worker &nb = ws[(j + 1) % n];
      se::builtins::register_fn(w.env, "bench-post",
                                [&ctl, &to, &nb, post](std::span<const se::value_t> a) {
                                  const int target = nb.pid.load(std::memory_order_acquire);
                                  se::control_cmd c;
                                  c.what = se::control_cmd::kind::pause;
                                  post(to, target, c);
                                  c.what = se::control_cmd::kind::resume;
                                  post(to, target, c);
                                  c.what = se::control_cmd::kind::signal;
                                  c.signal = "bench.sig";
                                  post(to, target, c);
                                  se::control_cmd prio;
                                  prio.what = se::control_cmd::kind::set_priority;
                                  prio.value = int(int_arg(a, 0, 0) & 1);
                                  post(to, nb.bystander, prio);
                                  se::control_cmd q;
                                  q.what = se::control_cmd::kind::query;
                                  q.query = [&ctl](se::scheduler_base &s) {
                                    (void)s.get_stats();
                                    ctl.queries_run.fetch_add(1, std::memory_order_relaxed);
                                  };
                                  post(to, 0, std::move(q));
                                  return se::value_t(int64_t(0));
                                });
    }
  }
  std::atomic<int64_t> ready{0};
  std::atomic<bool> go{false}, stop{false};
  std::mutex mu;
  std::condition_variable cv;
  int64_t finished = 0; // guarded by mu
  const auto work = [&](std::size_t j) {
    mx_worker &me = ws[j];
    world &w = *worlds[j];
    se::async_scheduler &a = *w.async;
    ready.fetch_add(1);
    while (!go.load(std::memory_order_acquire) && !stop.load())
      std::this_thread::yield();
    const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
    me.start = now_ns();
    try {
      for (int64_t r = 0; r < runs && me.error.empty() && !stop.load(); ++r) {
        char &done = me.done[std::size_t(r)];
        se::value_t &result = me.result[std::size_t(r)];
        se::execute_options opts;
        opts.env = w.process_env("extend");
        opts.on_complete = [&done, &result](se::value_t v) {
          result = std::move(v);
          done = 1;
        };
        const uint64_t steps0 = a.get_stats().total_steps;
        const int pid = a.execute(asts[j], opts);
        me.pid.store(pid, std::memory_order_release);
        while (!done && me.error.empty() && !stop.load()) {
          a.drain_ingress();
          a.wake_awaiting();
          if (a.has_runnable())
            a.sync_run_steps(kSliceSteps, kSliceSeconds);
          if (done)
            break;
          if (clk::now() > deadline) {
            me.error = "timeout: " + end_reason(w, pid);
            break;
          }
          if (!a.has_runnable())
            a.wait_for_work(clk::now() + kMaxIdleWait);
        }
        me.steps += a.get_stats().total_steps - steps0;
        if (done) {
          if (me.error.empty() && se::to_string(result) != p.expect)
            me.error = "returned " + se::to_string(result) + ", expected " + p.expect;
          a.reap(pid);
        } else if (me.error.empty() && !stop.load()) {
          me.error = end_reason(w, pid);
        }
      }
    } catch (const std::exception &e) {
      me.error = std::string("exception: ") + e.what();
    }
    me.end = now_ns();
    me.eff = current_cpu_efficiency();
    if (!me.error.empty())
      stop.store(true);
    {
      std::lock_guard<std::mutex> lk(mu);
      ++finished;
    }
    cv.notify_one();
    // Outside the span: the neighbour's bystander is killed. The cycles the runs left (each fib
    // run's defun) are the world's scheduler's registry's, collected as it goes.
    if (tree)
      post(*worlds[(j + 1) % n]->async, ws[(j + 1) % n].bystander,
           se::control_cmd{se::control_cmd::kind::kill});
  };
  // Joins the threads before the worlds go, whatever ends the run.
  struct joiner {
    std::vector<mx_worker> &ws;
    std::atomic<bool> &stop;
    ~joiner() {
      stop.store(true);
      for (mx_worker &w : ws)
        if (w.th.joinable())
          w.th.join();
    }
  } join_all{ws, stop};
  {
    unpinned_scope u;
    for (std::size_t j = 0; j < n; ++j)
      ws[j].th = std::thread(work, j);
  }
  while (ready.load() < int64_t(n))
    std::this_thread::yield();
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  go.store(true, std::memory_order_release);
  {
    std::unique_lock<std::mutex> lk(mu);
    cv.wait(lk, [&] { return finished >= int64_t(n); });
  }
  const int64_t span = now_ns() - t0;
  if (m)
    m->end();
  for (mx_worker &w : ws)
    w.th.join();
  worlds.clear(); // their schedulers answer the commands no drain applied: done(false)
  return span;
}

// ---------------------------------------------------------------------------------------------
// mt.groups, mt.groups.flood, mt.state_tree: exec_groups on the app's exec_pool, fork-join
// (docs/STATE_EXEC_THREADED.md 4.1, 6.3; threaded execution's Stage 1); mt.groups'
// pump=continuous, mt.groups.async and mt.groups.move: attached groups (Stage 2a, td 4.4).
// ---------------------------------------------------------------------------------------------

// A group's pump: Exec::run's slice (pycvc_exec.cpp), as mt.multi_exec's threads take it.
constexpr se::pump_budget kGroupSlice{2000000, 0.05};

// The pool's workers for `t` pumping threads. Fork-join: t - 1 and the caller. Continuous: the
// attaching thread pumps nothing while the pool has workers (exec_pool.h), so t of them, or none
// at t=1, where it pumps every group itself in pump_host.
unsigned pool_workers_for(int64_t t, bool continuous) {
  return static_cast<unsigned>(continuous && t > 1 ? t : std::max<int64_t>(0, t - 1));
}

// A point's pool: the app's exec_pool with `workers` workers besides the caller, built before any
// group of the app (so threads above 0 make its lock manager shared and the workers pump, S1-Q1)
// and before any rep's meter, under unpinned_scope (a Linux worker inherits its creator's mask and
// reads the CPUs it places itself on from it). The pool puts worker i on
// placement_cpus(performance)[i - 1], and keeps the list's last CPU, a performance core off CPU
// 0's, for its caller (cpu_placement.h). A driver pinned by --pin (auto's CPU, the bench's own
// rule, can be worker 1's) moves there for the point when no worker takes it, and back after, so
// at every t the caller, the reference runs and mt.independent's thread 0 run on one CPU of the
// workers' class that no worker shares. An unpinned driver (spawns_threads on Linux, --pin none)
// stays unpinned. The second form does the same for a pool built apart (mt.groups.move's).
struct pool_point {
  cvc::exec_pool &pool;
  int caller_cpu = -1; // where the caller pumps for the point, or -1: floating
  int home = -1;       // where the driver was pinned before it
  bool moved = false;
  // force_process_move: pool_options::force_process_move (mt.isolated_spawn's
  // force_process_move=on).
  pool_point(cvc::app &app, unsigned workers, point_ctx &pc, bool force_process_move = false)
      : pool_point(build(app, workers, force_process_move), pc) {}
  pool_point(cvc::exec_pool &built, point_ctx &pc) : pool(built) {
    home = caller_cpu = pc.pin_cpu;
    const std::vector<cvc::logical_cpu> cpus = cvc::placement_cpus(cvc::cpu_set::performance);
    if (home >= 0 && pool.threads() < cpus.size() && cpus.back().index != home) {
      moved = true;
      const int to = cpus.back().index;
      caller_cpu = cvc::pin_current_thread(to).cpu >= 0 ? to : home;
    }
    pc.pin_cpu = caller_cpu;
  }
  ~pool_point() {
    if (moved)
      cvc::pin_current_thread(home);
  }
  pool_point(const pool_point &) = delete;
  pool_point &operator=(const pool_point &) = delete;
  static cvc::exec_pool &build(cvc::app &app, unsigned workers, bool force_process_move = false) {
    unpinned_scope u;
    cvc::pool_options o;
    o.threads = workers;
    o.force_process_move = force_process_move;
    return app.exec_pool(o);
  }
};

// Groups on `app`, named bench.g<k>; `base(k)`, when given, is group k's base env. The pool
// scenarios keep theirs for a point (the pool orders and wakes helpers by the groups' last pumps,
// so the warmup rep primes them), but for mt.groups.flood's fresh ones.
struct group_set {
  std::vector<std::unique_ptr<se::exec_group>> owned;
  std::vector<se::exec_group *> gs;
  int64_t setup_ns = 0; // building them, all told
  group_set(cvc::app &app, int64_t n,
            const std::function<se::environment_ptr(int64_t)> &base = nullptr) {
    for (int64_t k = 0; k < n; ++k) {
      se::exec_group::options o;
      o.name = "bench.g" + istr(k);
      o.app = &app;
      o.coverage = bench_coverage();
      if (base)
        o.base = base(k);
      const int64_t t0 = now_ns();
      owned.push_back(std::make_unique<se::exec_group>(std::move(o)));
      setup_ns += now_ns() - t0;
      gs.push_back(owned.back().get());
    }
  }
};

// What a run of groups did.
struct groups_out {
  uint64_t steps = 0, rounds = 0;
  uint64_t idle_waits = 0; // waits with nothing to pump (run_groups' `idle`; wait_for_work's)
  std::string error;
};

// While it lives, every one of `gs`' schedulers calls a notifier that notifies `idle`: a post to
// any of them (a message, an async completion, a control) ends an idle wait of run_groups', as
// pycvc's ExecPool.run_all waits once for its batch (S2a.8, S2-Q6). For unattached groups only.
struct batch_notifier {
  std::vector<se::exec_group *> gs;
  se::detail::wakeup idle;
  explicit batch_notifier(const std::vector<se::exec_group *> &groups) : gs(groups) {
    for (se::exec_group *g : gs)
      g->sched().set_wake_notifier(&notify, &idle);
  }
  ~batch_notifier() {
    for (se::exec_group *g : gs)
      g->sched().set_wake_notifier(nullptr, nullptr);
  }
  batch_notifier(const batch_notifier &) = delete;
  batch_notifier &operator=(const batch_notifier &) = delete;
  static void notify(void *ctx) noexcept { static_cast<se::detail::wakeup *>(ctx)->notify(); }
};

// Pump `gs` with pool.pump_all rounds (kGroupSlice, no deadline) until each group's program has
// ended runs[k % runs.size()] times. Group k runs asts[k % asts.size()] (expect[...] the same),
// one run at a time, each run a process of its own, reaped once read. Completion is read from the
// groups' process info after each round, never from on_complete (S1.md section 0, item 13).
// With `idle` (a batch_notifier's), a round after which no live group wants a pump waits on it
// for a post, 50 ms at most. Returns the time from the first submit to the last round's end (the
// meter, when given, brackets it). What is left of a failed run is killed and reaped outside it.
int64_t run_groups(cvc::exec_pool &pool, const std::vector<se::exec_group *> &gs,
                   const std::vector<se::value_t> &asts, const std::vector<std::string> &expect,
                   const std::vector<int64_t> &runs, double timeout, meter *m, groups_out &out,
                   se::detail::wakeup *idle = nullptr) {
  const std::size_t n = gs.size();
  std::vector<int> pid(n, -1);
  std::vector<int64_t> left(n);
  std::vector<uint64_t> steps0(n);
  std::vector<std::size_t> live;
  for (std::size_t k = 0; k < n; ++k) {
    left[k] = runs[k % runs.size()];
    steps0[k] = gs[k]->sched().get_stats().total_steps;
    live.push_back(k);
  }
  std::vector<se::exec_group *> round;
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  for (std::size_t k = 0; k < n; ++k)
    pid[k] = gs[k]->execute(asts[k % asts.size()]);
  while (!live.empty() && out.error.empty()) {
    round.clear();
    for (std::size_t k : live)
      round.push_back(gs[k]);
    const std::vector<se::exec_group *> failed =
        pool.pump_all(round, kGroupSlice, std::chrono::steady_clock::time_point::max());
    ++out.rounds;
    for (se::exec_group *g : failed)
      if (out.error.empty())
        out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    std::size_t kept = 0;
    for (std::size_t k : live) {
      se::async_scheduler &s = gs[k]->sched();
      const std::optional<se::process_info> info = s.get_process_info(pid[k]);
      if (info && !se::is_finished(info->status)) {
        live[kept++] = k;
        continue;
      }
      const std::string &want = expect[k % expect.size()];
      if (!info) {
        out.error = gs[k]->opts().name + ": pid " + std::to_string(pid[k]) + " vanished";
      } else if (info->status != se::process_status::terminated) {
        out.error = gs[k]->opts().name + ": " + se::to_string(info->status) + ": " +
                    info->exit_error.value_or("");
      } else if (const std::optional<se::value_t> r = s.get_result(pid[k]);
                 !r || se::to_string(*r) != want) {
        out.error = gs[k]->opts().name + " returned " + (r ? se::to_string(*r) : "nothing") +
                    ", expected " + want;
      }
      s.reap(pid[k]);
      if (--left[k] > 0 && out.error.empty()) {
        pid[k] = gs[k]->execute(asts[k % asts.size()]);
        live[kept++] = k;
      }
    }
    live.resize(kept);
    if (!live.empty() && out.error.empty() && clk::now() > deadline)
      out.error = "timeout: " + istr(int64_t(live.size())) + " groups still running";
    if (idle && !live.empty() && out.error.empty() &&
        std::none_of(live.begin(), live.end(),
                     [&](std::size_t k) { return gs[k]->wants_pump(); })) {
      idle->wait_until(clk::now() + std::chrono::milliseconds(50));
      ++out.idle_waits;
    }
  }
  const int64_t wall = now_ns() - t0;
  if (m)
    m->end();
  for (std::size_t k : live) {
    gs[k]->sched().kill(pid[k]);
    gs[k]->sched().reap(pid[k]);
  }
  for (std::size_t k = 0; k < n; ++k)
    out.steps += gs[k]->sched().get_stats().total_steps - steps0[k];
  return wall;
}

// The groups of a continuous point, attached to `pool` by this thread (their attaching thread) for
// as long as it lives, and detached here before it goes, so none is attached when the groups or
// the pool go (~exec_pool asserts so).
struct attached_groups {
  cvc::exec_pool &pool;
  std::vector<se::exec_group *> gs;
  attached_groups(cvc::exec_pool &p, const std::vector<se::exec_group *> &groups) : pool(p) {
    try {
      for (se::exec_group *g : groups) {
        pool.attach(*g);
        gs.push_back(g);
      }
    } catch (...) {
      detach_all();
      throw;
    }
  }
  ~attached_groups() { detach_all(); }
  attached_groups(const attached_groups &) = delete;
  attached_groups &operator=(const attached_groups &) = delete;
  void detach_all() noexcept {
    for (se::exec_group *g : gs)
      try {
        if (pool.attached(*g))
          pool.detach(*g);
      } catch (...) {
      }
    gs.clear();
  }
};

// pump=continuous (S2a; exec_pool.h's host loop): the same runs as run_groups', on groups this
// thread attached to `pool`, which pumps each whenever it has work (the workers, or at no workers
// this thread in pump_host), with no rounds. This thread runs pump_host, and wait_for_work when
// that had nothing, until each group's program has ended runs[k % runs.size()] times. It submits,
// reads and reaps a group only under its token (with_group), once the run's on_complete has said
// it ended: on_complete runs on this thread, deferred to its host queue (pump_host and
// wait_for_work run it) or inline in pump_host. A run that fails calls none (S1.md section 0, item
// 13), so when wait_for_work finds nothing for kIdleBeat (100 ms) every live group is read (a
// with_group, which waits for a pump in progress and wakes the group after). The same checks
// as run_groups'; out.rounds counts the loop's turns, out.idle_waits the waits that found nothing.
int64_t run_attached(cvc::exec_pool &pool, const std::vector<se::exec_group *> &gs,
                     const std::vector<se::value_t> &asts, const std::vector<std::string> &expect,
                     const std::vector<int64_t> &runs, double timeout, meter *m, groups_out &out) {
  constexpr double kHostSlice = 1e-3; // pump_host's time, so finished runs restart between pumps
  constexpr double kIdleBeat = 0.1;   // a wait that ends early when there is work
  const std::size_t n = gs.size();
  std::vector<int> pid(n, -1);
  std::vector<int64_t> left(n);
  std::vector<uint64_t> steps0(n);
  std::vector<std::size_t> live;
  // Set by a run's on_complete, cleared when the run is read. Shared with the callbacks, since a
  // deferred one that a read beat to it runs at the detach, after this returns.
  const auto ended = std::make_shared<std::vector<std::atomic<bool>>>(n);
  for (std::size_t k = 0; k < n; ++k) {
    left[k] = runs[k % runs.size()];
    pool.with_group(*gs[k], [&] { steps0[k] = gs[k]->sched().get_stats().total_steps; });
    live.push_back(k);
  }
  const auto submit = [&](std::size_t k) {
    se::execute_options opts;
    opts.on_complete = [ended, k](se::value_t) { (*ended)[k].store(true); };
    pid[k] = gs[k]->execute(asts[k % asts.size()], opts);
  };
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  for (std::size_t k = 0; k < n; ++k)
    pool.with_group(*gs[k], [&] { submit(k); });
  while (!live.empty() && out.error.empty()) {
    bool poll = false;
    if (!pool.pump_host(kHostSlice) && !pool.wait_for_work(kIdleBeat)) {
      poll = true;
      ++out.idle_waits;
    }
    ++out.rounds;
    for (se::exec_group *g : pool.take_failed())
      if (out.error.empty())
        out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    std::size_t kept = 0;
    for (std::size_t k : live) {
      if (!(*ended)[k].exchange(false) && !poll) {
        live[kept++] = k;
        continue;
      }
      bool running = false;
      pool.with_group(*gs[k], [&] {
        se::async_scheduler &s = gs[k]->sched();
        const std::optional<se::process_info> info = s.get_process_info(pid[k]);
        if (info && !se::is_finished(info->status)) {
          running = true;
          return;
        }
        const std::string &want = expect[k % expect.size()];
        if (!info) {
          out.error = gs[k]->opts().name + ": pid " + std::to_string(pid[k]) + " vanished";
        } else if (info->status != se::process_status::terminated) {
          out.error = gs[k]->opts().name + ": " + se::to_string(info->status) + ": " +
                      info->exit_error.value_or("");
        } else if (const std::optional<se::value_t> r = s.get_result(pid[k]);
                   !r || se::to_string(*r) != want) {
          out.error = gs[k]->opts().name + " returned " + (r ? se::to_string(*r) : "nothing") +
                      ", expected " + want;
        }
        s.reap(pid[k]);
        if (--left[k] > 0 && out.error.empty()) {
          submit(k);
          running = true;
        }
      });
      if (running)
        live[kept++] = k;
    }
    live.resize(kept);
    if (!live.empty() && out.error.empty() && clk::now() > deadline)
      out.error = "timeout: " + istr(int64_t(live.size())) + " groups still running";
  }
  const int64_t wall = now_ns() - t0;
  if (m)
    m->end();
  for (std::size_t k : live)
    pool.with_group(*gs[k], [&] {
      gs[k]->sched().kill(pid[k]);
      gs[k]->sched().reap(pid[k]);
    });
  for (std::size_t k = 0; k < n; ++k)
    pool.with_group(*gs[k],
                    [&] { out.steps += gs[k]->sched().get_stats().total_steps - steps0[k]; });
  return wall;
}

// The pool's Stage 2 counters (continuous mode, S2a), from s0 to s1.
void stage2_extras(jobj &e, const cvc::pool_stats &s0, const cvc::pool_stats &s1) {
  e.i("wakes", int64_t(s1.wakes - s0.wakes))
      .i("timer_wakes", int64_t(s1.timer_wakes - s0.timer_wakes))
      .i("requeues", int64_t(s1.requeues - s0.requeues))
      .i("parks", int64_t(s1.parks - s0.parks))
      .i("empty_wakes", int64_t(s1.empty_wakes - s0.empty_wakes))
      .i("moves", int64_t(s1.moves - s0.moves))
      .i("host_pumps", int64_t(s1.host_pumps - s0.host_pumps));
}

// mt.groups.flood's run: programs [b, e) of `src` submitted at once, program i to group
// gs[(i - b) % gs.size()], then pool.pump_all rounds of every group until each has ended; what
// each returned is checked, and it is reaped. Completion from process info, as run_groups. The
// meter, when given, runs from the first submit to the last round's end.
void flood_groups(cvc::exec_pool &pool, const std::vector<se::exec_group *> &gs,
                  const std::vector<std::string> &src, const std::vector<std::string> &expect,
                  std::size_t b, std::size_t e, double timeout, meter *m, groups_out &out) {
  std::vector<uint64_t> steps0;
  for (se::exec_group *g : gs)
    steps0.push_back(g->sched().get_stats().total_steps);
  const auto group_of = [&](std::size_t i) -> se::async_scheduler & {
    return gs[(i - b) % gs.size()]->sched();
  };
  std::vector<std::pair<std::size_t, int>> live; // (program, pid)
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  if (m)
    m->begin();
  for (std::size_t i = b; i < e; ++i)
    live.push_back({i, gs[(i - b) % gs.size()]->execute(src[i])});
  while (!live.empty() && out.error.empty()) {
    const std::vector<se::exec_group *> failed =
        pool.pump_all(gs, kGroupSlice, std::chrono::steady_clock::time_point::max());
    ++out.rounds;
    for (se::exec_group *g : failed)
      if (out.error.empty())
        out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    std::size_t kept = 0;
    for (const auto &[i, pid] : live) {
      se::async_scheduler &s = group_of(i);
      const std::optional<se::process_info> info = s.get_process_info(pid);
      if (info && !se::is_finished(info->status)) {
        live[kept++] = {i, pid};
        continue;
      }
      std::string why;
      if (!info)
        why = "vanished";
      else if (info->status != se::process_status::terminated)
        why = std::string(se::to_string(info->status)) + ": " + info->exit_error.value_or("");
      else if (const std::optional<se::value_t> r = s.get_result(pid);
               !r || se::to_string(*r) != expect[i])
        why = "returned " + (r ? se::to_string(*r) : std::string("nothing")) + ", expected " +
              expect[i];
      if (!why.empty() && out.error.empty())
        out.error = "program " + istr(int64_t(i)) + " " + why;
      s.reap(pid);
    }
    live.resize(kept);
    if (!live.empty() && out.error.empty() && clk::now() > deadline)
      out.error = "timeout: " + istr(int64_t(live.size())) + " programs still running";
  }
  if (m)
    m->end();
  for (const auto &[i, pid] : live) {
    group_of(i).kill(pid);
    group_of(i).reap(pid);
  }
  for (std::size_t k = 0; k < gs.size(); ++k)
    out.steps += gs[k]->sched().get_stats().total_steps - steps0[k];
}

// ---------------------------------------------------------------------------------------------
// mt.cross_group_msg: messages between groups through the app's router (threaded Stage 2b;
// docs/STATE_EXEC_THREADED.md 4.6, 6.3; S2.md section 6).
// ---------------------------------------------------------------------------------------------

// The send time a message carries: msg-send's envelope's payload, the decimal text bench-now gave
// (msg-send sends text or bytes), or a host post's integer; 0 when it carries neither.
int64_t sent_ns_of(const se::value_t &v) {
  if (const auto *n = std::get_if<int64_t>(&v.v))
    return *n;
  if (const auto *d = std::get_if<se::dict_ptr>(&v.v); d && *d)
    for (const auto &[key, x] : **d)
      if (key == "payload")
        if (const auto *s = std::get_if<std::string>(&x.v))
          return std::strtoll(s->c_str(), nullptr, 10);
  return 0;
}

// A point's groups, each over a base env of its own with the app tree's intrinsics, in a context
// of its own as mt.state_tree's (msg-send and msg-recv among them), and two natives: (bench-now),
// the time as decimal text, and (bench-lat msg), which records the time since `msg` was sent (the
// bench's latency method: post to the receiver's step) in its group's vector, appended by the
// group's pumps under its token and read by the host under it too. With `prefixes` (span=cross)
// each group is the home of the keys under its name (exec_group::options::channel_prefixes), so the
// router is on; without, no prefix is registered and the router stays off (RT-1's fast path). With
// `round_receipts` (pattern=broadcast: k), `progress` is notified at every k-th receipt, a round's
// last, so a host waiting to start the next round wakes then.
struct cg_world {
  struct shared {
    std::atomic<int64_t> receipts{0}; // every group's timed receipts
    std::atomic<int64_t> bad{0};      // receipts whose message carried no send time
    int64_t round_receipts = 0;
    se::detail::wakeup progress;
  };
  std::vector<std::string> names;
  const std::unique_ptr<shared> sh = std::make_unique<shared>();
  std::vector<std::vector<int64_t>> lat; // per group: its receipts' latencies, ns
  std::deque<se::intrinsics_context> ctx;
  std::vector<se::environment_ptr> envs;
  std::vector<std::unique_ptr<se::exec_group>> owned; // after what their natives use: goes first
  std::vector<se::exec_group *> gs;
  cg_world(cvc::app &app, const std::vector<std::string> &group_names, bool prefixes,
           int64_t round_receipts)
      : names(group_names), lat(group_names.size()) {
    sh->round_receipts = round_receipts;
    for (std::size_t g = 0; g < names.size(); ++g) {
      se::intrinsics_context &c = ctx.emplace_back();
      c.root = &cvc::state::instance(app);
      c.proc = se::make_process();
      c.proc->pid = 0;
      c.pid = 0;
      c.uid = "bench";
      c.cluster_id = "local";
      c.node_id = "local";
      envs.push_back(se::environment::extend(se::frozen_builtins(app)));
      se::register_intrinsics(envs[g], &c);
      se::builtins::register_fn(envs[g], "bench-now",
                                [](std::span<const se::value_t>) -> se::value_t {
                                  return se::value_t(std::to_string(now_ns()));
                                });
      se::builtins::register_fn(
          envs[g], "bench-lat",
          [log = &lat[g], s = sh.get()](std::span<const se::value_t> a) -> se::value_t {
            const int64_t t = now_ns();
            const int64_t sent = a.empty() ? 0 : sent_ns_of(a[0]);
            if (sent <= 0)
              s->bad.fetch_add(1);
            log->push_back(t - sent);
            const int64_t n = s->receipts.fetch_add(1) + 1;
            if (s->round_receipts > 0 && n % s->round_receipts == 0)
              s->progress.notify();
            return se::value_t(int64_t(0));
          });
      se::exec_group::options o;
      o.name = names[g];
      o.app = &app;
      o.base = envs[g];
      if (prefixes)
        o.channel_prefixes = {names[g]};
      owned.push_back(std::make_unique<se::exec_group>(std::move(o)));
      gs.push_back(owned.back().get());
      c.sched = &gs.back()->sched();
    }
  }
  cg_world(const cg_world &) = delete;
  cg_world &operator=(const cg_world &) = delete;
};

// One program of a point: the group it runs in, its AST, what it must return.
struct cg_prog {
  std::size_t group = 0;
  se::value_t ast;
  std::string expect;
};

// pattern=broadcast's rounds, which the host starts (run_cg): round r's go is posted to the
// sender's group once every receiving group has had r rounds and has its receivers waiting again.
struct cg_gate {
  std::size_t sender = 0; // the group the go is posted to
  std::string go_key;
  std::vector<std::size_t> receivers; // the receiving programs
  int64_t rounds = 0, k = 0;          // k: receivers
  int64_t next = 0;                   // the round whose go is next
};

// span=cross's probe, before the reps: a msg-send in `from` on `key`, homed at `to`, must reach
// `to`'s pending FIFO (S2b.4's send). S2b.0's stubs leave it in `from`'s, where the point's
// receivers would wait for their messages until --timeout: this fails the point at once instead.
// It takes its message back, so the reps begin with every FIFO empty. Unattached groups, pumped
// by pump_all. Returns why it failed, or "".
std::string cg_probe(cvc::exec_pool &pool, se::exec_group &from, se::exec_group &to,
                     const std::string &key, double timeout) {
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  const auto none = std::chrono::steady_clock::time_point::max();
  const auto run = [&](se::exec_group &g, const std::string &src,
                       const std::vector<se::exec_group *> &round) -> std::string {
    const int pid = g.execute(src);
    for (;;) {
      if (!pool.pump_all(round, kGroupSlice, none).empty())
        return "a C++ exception escaped a pump";
      const std::optional<se::process_info> info = g.sched().get_process_info(pid);
      if (info && !se::is_finished(info->status) && clk::now() <= deadline)
        continue;
      std::string why;
      if (!info)
        why = "pid " + std::to_string(pid) + " vanished";
      else if (!se::is_finished(info->status))
        why = "timeout";
      else if (info->status != se::process_status::terminated)
        why = std::string(se::to_string(info->status)) + ": " + info->exit_error.value_or("");
      if (info && !se::is_finished(info->status))
        g.sched().kill(pid);
      g.sched().reap(pid);
      return why;
    }
  };
  std::string why = run(from, "(begin (msg-send \"" + key + "\" \"probe\") 1)", {&from, &to});
  if (!why.empty())
    return "the routing probe's send: " + why;
  const std::vector<se::exec_group *> home{&to};
  pool.pump_all(home, kGroupSlice, none); // what from's last pump posted to it
  const std::size_t at_home = to.sched().pending_message_count(key);
  if (at_home != 1)
    return "a msg-send to " + key + " in " + from.opts().name + " left " + std::to_string(at_home) +
           " messages, not 1, at its home " + to.opts().name +
           " (routing off: S2b.0's stubs, before S2b.1's and S2b.4's router)";
  why = run(to, "(begin (msg-recv \"" + key + "\") 1)", {&to});
  return why.empty() ? "" : "the routing probe's receive: " + why;
}

// mt.cross_group_msg's run: `progs` submitted at once, each to its group, and driven until every
// one has ended, each checked and reaped (S1.md section 0, item 13's reads, as run_groups' and
// run_attached's). fork_join: pool.pump_all rounds of every group (kGroupSlice); continuous: the
// groups attached by this thread, which runs pump_host and, with nothing to do, wait_for_work,
// submitting, reading and reaping only under with_group. With `gate` (pattern=broadcast) the host
// starts each round, posting its go to the sender's group once every receiver has had the rounds
// before it and waits again: its receive was posted then (for a key homed elsewhere, a subscribe
// to the home, which comes before the go in that group's ordered ingress), so the round's send
// finds every receiver waiting. Meanwhile a continuous host waits on w.sh->progress, notified at
// a round's last receipt, for 1 ms at most. Returns the time from the first submit to the last
// program's end (the meter, when given, brackets it).
int64_t run_cg(cvc::exec_pool &pool, cg_world &w, const std::vector<cg_prog> &progs,
               bool continuous, cg_gate *gate, double timeout, meter *m, groups_out &out) {
  constexpr double kHostSlice = 1e-3; // pump_host's time
  constexpr double kIdleBeat = 0.1;   // a wait that ends early when there is work
  const std::vector<se::exec_group *> &gs = w.gs;
  const std::size_t n = progs.size();
  std::vector<int> pid(n, -1);
  std::vector<uint64_t> steps0(gs.size());
  std::vector<std::size_t> live;
  for (std::size_t i = 0; i < n; ++i)
    live.push_back(i);
  // Set by a program's on_complete (continuous), cleared when it is read. Shared with the
  // callbacks: a deferred one that a read beat to it runs at the detach, after this returns.
  const auto ended = std::make_shared<std::vector<std::atomic<bool>>>(n);
  // Run `fn` under group g's token: this thread holds it between pump_all rounds; with_group's
  // for an attached group.
  const auto under = [&](std::size_t g, const std::function<void()> &fn) {
    if (continuous)
      pool.with_group(*gs[g], fn);
    else
      fn();
  };
  for (std::size_t g = 0; g < gs.size(); ++g)
    under(g, [&] { steps0[g] = gs[g]->sched().get_stats().total_steps; });
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  // pattern=broadcast: post the next round's go once each receiving group has had that many
  // rounds per receiver and has every receiver waiting (the receipts' count first, read without a
  // token, so the groups are visited only once a round can be over).
  const auto gate_turn = [&] {
    if (!gate || gate->next >= gate->rounds || w.sh->receipts.load() < gate->next * gate->k ||
        !out.error.empty())
      return;
    for (std::size_t g = 0; g < gs.size(); ++g) {
      int64_t here = 0;
      for (std::size_t i : gate->receivers)
        here += progs[i].group == g;
      if (!here)
        continue;
      bool ready = true;
      under(g, [&] {
        ready = int64_t(w.lat[g].size()) == gate->next * here;
        for (std::size_t i : gate->receivers)
          if (ready && progs[i].group == g) {
            const std::optional<se::process_info> info = gs[g]->sched().get_process_info(pid[i]);
            ready = info && info->status == se::process_status::waiting;
          }
      });
      if (!ready)
        return;
    }
    if (!gs[gate->sender]->sched().post_message(gate->go_key, se::value_t(gate->next)))
      out.error = "the go of round " + istr(gate->next) + " was refused";
    ++gate->next;
  };
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  for (std::size_t g = 0; g < gs.size(); ++g)
    under(g, [&] {
      for (std::size_t i = 0; i < n; ++i) {
        if (progs[i].group != g)
          continue;
        se::execute_options opts;
        if (continuous)
          opts.on_complete = [ended, i](se::value_t) { (*ended)[i].store(true); };
        pid[i] = gs[g]->execute(progs[i].ast, opts);
      }
    });
  auto last_read = clk::now();
  while (!live.empty() && out.error.empty()) {
    bool did = true;
    if (continuous) {
      did = pool.pump_host(kHostSlice);
      for (se::exec_group *g : pool.take_failed())
        if (out.error.empty())
          out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    } else {
      for (se::exec_group *g :
           pool.pump_all(gs, kGroupSlice, std::chrono::steady_clock::time_point::max()))
        if (out.error.empty())
          out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    }
    ++out.rounds;
    gate_turn();
    // Continuous: a program that fails calls no on_complete, so every live one is read when a
    // wait found nothing, and at least every kIdleBeat while the host starts rounds (whose visits
    // wake the groups they read, so pump_host may never find nothing).
    const bool gating = gate && gate->next < gate->rounds;
    bool poll = false;
    if (continuous && !did && out.error.empty()) {
      if (gating) {
        w.sh->progress.wait_until(clk::now() + std::chrono::milliseconds(1));
      } else if (!pool.wait_for_work(kIdleBeat)) {
        poll = true;
        ++out.idle_waits;
      }
    }
    if (continuous && gating && clk::now() - last_read > std::chrono::duration<double>(kIdleBeat))
      poll = true;
    if (poll)
      last_read = clk::now();
    std::size_t kept = 0;
    for (std::size_t i : live) {
      if (continuous && !(*ended)[i].exchange(false) && !poll) {
        live[kept++] = i;
        continue;
      }
      const std::size_t g = progs[i].group;
      bool running = false;
      under(g, [&] {
        se::async_scheduler &s = gs[g]->sched();
        const std::optional<se::process_info> info = s.get_process_info(pid[i]);
        if (info && !se::is_finished(info->status)) {
          running = true;
          return;
        }
        std::string why;
        if (!info)
          why = ": pid " + std::to_string(pid[i]) + " vanished";
        else if (info->status != se::process_status::terminated)
          why = std::string(": ") + se::to_string(info->status) + ": " +
                info->exit_error.value_or("");
        else if (const std::optional<se::value_t> r = s.get_result(pid[i]);
                 !r || se::to_string(*r) != progs[i].expect)
          why = " returned " + (r ? se::to_string(*r) : std::string("nothing")) + ", expected " +
                progs[i].expect;
        if (!why.empty() && out.error.empty())
          out.error = gs[g]->opts().name + "'s program " + istr(int64_t(i)) + why;
        s.reap(pid[i]);
      });
      if (running)
        live[kept++] = i;
    }
    live.resize(kept);
    if (!live.empty() && out.error.empty() && clk::now() > deadline)
      out.error = "timeout: " + istr(int64_t(live.size())) + " programs still running";
  }
  const int64_t wall = now_ns() - t0;
  if (m)
    m->end();
  for (std::size_t i : live)
    under(progs[i].group, [&] {
      gs[progs[i].group]->sched().kill(pid[i]);
      gs[progs[i].group]->sched().reap(pid[i]);
    });
  for (std::size_t g = 0; g < gs.size(); ++g)
    under(g, [&] { out.steps += gs[g]->sched().get_stats().total_steps - steps0[g]; });
  return wall;
}

// The threads mt.isolated_spawn's children ran on: (bench-tid) notes the calling thread, from
// inside a child, on whichever thread pumps its group.
struct is_threads {
  std::mutex mu;
  std::set<std::thread::id> ids; // guarded by mu
  void note() {
    std::lock_guard<std::mutex> lk(mu);
    ids.insert(std::this_thread::get_id());
  }
  int64_t count() {
    std::lock_guard<std::mutex> lk(mu);
    return int64_t(ids.size());
  }
  void clear() {
    std::lock_guard<std::mutex> lk(mu);
    ids.clear();
  }
};

// mt.groups.locks.isolated's handoff clock (td 6.3): (bench-end), a hot section's last form, notes
// the time and its thread; (bench-got), the next section's first form, takes the gap since the
// last section's end as a handoff, across threads (`cross`) or on one (`local`). Only while `on`:
// the no-lock run calls them too, so both runs take the same steps.
struct il_clock {
  std::mutex mu;
  bool on = false;                   // guarded by mu
  int64_t last_end = 0;              // guarded by mu
  std::thread::id last;              // guarded by mu
  std::vector<int64_t> cross, local; // guarded by mu
  void reset(bool timing) {
    std::lock_guard<std::mutex> lk(mu);
    on = timing;
    last_end = 0;
    last = std::thread::id();
    cross.clear();
    local.clear();
  }
  void got() {
    const int64_t now = now_ns();
    std::lock_guard<std::mutex> lk(mu);
    if (on && last_end > 0)
      (last == std::this_thread::get_id() ? local : cross).push_back(now - last_end);
  }
  void end() {
    const int64_t now = now_ns();
    std::lock_guard<std::mutex> lk(mu);
    last_end = now;
    last = std::this_thread::get_id();
  }
};

// mt.isolated_spawn's parent group, named `name` and the home of the keys under it (a channel
// prefix), so a child's msg-send reaches it from any group. Its programs see the intrinsics over
// the app's frozen builtins (cg_world's), and their children get make_spawn_context over a frozen
// base of the default builtins and (bench-tid), with the host's promise that they are movable
// (spawn_flags, S3-Q5: the native captures no scheduler, host or group). A spawn set places a
// spawn-isolated child with that context on a view of this one (S3-Q4); a plain spawn runs it here.
// `more`, when given, binds more natives in the children's base before it is frozen (natives that
// capture no scheduler, host or group, as the promise says).
struct is_world {
  const std::shared_ptr<is_threads> seen = std::make_shared<is_threads>();
  se::intrinsics_context ctx;
  se::environment_ptr env;
  std::unique_ptr<se::exec_group> group; // after what its programs use: goes first
  is_world(cvc::app &app, const std::string &name,
           const std::function<void(const se::environment_ptr &)> &more = {}) {
    se::environment_ptr base = se::builtins::make_default_environment();
    se::builtins::register_fn(base, "bench-tid",
                              [s = seen](std::span<const se::value_t>) -> se::value_t {
                                s->note();
                                return se::value_t(int64_t(0));
                              });
    if (more)
      more(base);
    base->frozen = true;
    se::spawn_flags flags;
    flags.movable = true;
    ctx.root = &cvc::state::instance(app);
    ctx.proc = se::make_process();
    ctx.proc->pid = 0;
    ctx.pid = 0;
    ctx.uid = "bench";
    ctx.cluster_id = "local";
    ctx.node_id = "local";
    ctx.spawn_context = se::make_spawn_context(base, {}, flags);
    env = se::environment::extend(se::frozen_builtins(app));
    se::register_intrinsics(env, &ctx);
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    o.base = env;
    o.channel_prefixes = {name};
    group = std::make_unique<se::exec_group>(std::move(o));
    ctx.sched = &group->sched();
  }
  is_world(const is_world &) = delete;
  is_world &operator=(const is_world &) = delete;
};

// mt.isolated_spawn's run: `parent` submitted to w's group under `owner` (the spawn set's, so its
// spawn-isolated finds the set), then pool.pump_all rounds of `round` (w's group first, then the
// set's groups when there is one; each pump `budget`, kGroupSlice unless mt.isolated_spawn's
// pump_steps says otherwise) until the parent has ended, which the meter, when given, brackets.
// Then rounds until no group of `round` has a live process or a spawn entry not yet applied
// (async_scheduler::live_processes), so out.steps holds every child's last steps (a child's last
// steps can follow its msg-send). The parent's result is checked against `expect`.
// Then each group's processes are counted, the parent left out (children[g]), and reaped; after a
// failure, what is still live is killed first, round by round, so no spawn entry is left in
// flight for the set's teardown. Returns the time from the submit to the parent's end.
int64_t run_isolated(cvc::exec_pool &pool, is_world &w, const std::vector<se::exec_group *> &round,
                     const se::value_t &parent, const std::string &owner, const std::string &expect,
                     double timeout, meter *m, groups_out &out, std::vector<int64_t> &children,
                     se::pump_budget budget = kGroupSlice) {
  std::vector<uint64_t> steps0;
  for (se::exec_group *g : round)
    steps0.push_back(g->sched().get_stats().total_steps);
  const auto deadline = clk::now() + std::chrono::duration<double>(timeout);
  const auto pump = [&] {
    for (se::exec_group *g :
         pool.pump_all(round, budget, std::chrono::steady_clock::time_point::max()))
      if (out.error.empty())
        out.error = g->opts().name + " failed: a C++ exception escaped its pump";
    ++out.rounds;
  };
  const auto live = [&] {
    std::size_t n = 0;
    for (se::exec_group *g : round)
      n += g->sched().live_processes();
    return int64_t(n);
  };
  se::async_scheduler &ps = w.group->sched();
  int pid = -1;
  // Why a child ended without reporting, for a timeout's message: the first that failed.
  const auto failed_child = [&]() -> std::string {
    for (se::exec_group *g : round)
      for (const se::process_info &p : g->sched().list_processes())
        if (p.pid != pid && se::is_finished(p.status) && p.status != se::process_status::terminated)
          return std::string(" (a child ") + se::to_string(p.status) + ": " +
                 p.exit_error.value_or("") + ")";
    return "";
  };
  se::execute_options opts;
  opts.owner = owner;
  if (m)
    m->begin();
  const int64_t t0 = now_ns();
  pid = w.group->execute(parent, opts);
  for (;;) {
    pump();
    const std::optional<se::process_info> info = ps.get_process_info(pid);
    if (!out.error.empty() || !info || se::is_finished(info->status))
      break;
    if (clk::now() > deadline) {
      out.error = "timeout: the parent is still running" + failed_child();
      break;
    }
  }
  const int64_t wall = now_ns() - t0;
  if (m)
    m->end();
  if (out.error.empty()) {
    const std::optional<se::process_info> info = ps.get_process_info(pid);
    if (!info)
      out.error = "the parent, pid " + std::to_string(pid) + ", vanished";
    else if (info->status != se::process_status::terminated)
      out.error = std::string("the parent: ") + se::to_string(info->status) + ": " +
                  info->exit_error.value_or("");
    else if (const std::optional<se::value_t> r = ps.get_result(pid);
             !r || se::to_string(*r) != expect)
      out.error = "the parent returned " + (r ? se::to_string(*r) : std::string("nothing")) +
                  ", expected " + expect;
  }
  while (out.error.empty() && live() > 0) {
    if (clk::now() > deadline) {
      out.error = "timeout: " + istr(live()) + " children still live after the parent ended";
      break;
    }
    pump();
  }
  for (std::size_t g = 0; g < round.size(); ++g)
    out.steps += round[g]->sched().get_stats().total_steps - steps0[g];
  // A failed run: kill what is live and pump, which applies any spawn entry still posted (its
  // child then killed in the next turn), until nothing is live.
  for (int turn = 0; turn < 100 && live() > 0; ++turn) {
    for (se::exec_group *g : round)
      for (const se::process_info &p : g->sched().list_processes())
        if (!se::is_finished(p.status))
          g->sched().kill(p.pid);
    pump();
  }
  children.assign(round.size(), 0);
  for (std::size_t g = 0; g < round.size(); ++g) {
    se::async_scheduler &s = round[g]->sched();
    for (const se::process_info &p : s.list_processes()) {
      if (p.pid != pid)
        ++children[g];
      if (!se::is_finished(p.status))
        s.kill(p.pid);
      s.reap(p.pid);
    }
  }
  return wall;
}

// mt.groups.move's process moves (heap above 0; threaded Stage 3's S3c, S3.md section 6): one
// movable process holding a heap of `heap` list nodes (a list of heap - 1 one-element lists, given
// as its spawn args, so its own copy), moved back and forth between the two groups of a spawn set
// (drive listed, on the app's pool with no worker) by pool.move, which drains the source on this
// thread (S3-Q9). So a move is the source's drain (the adopt of the move before, then the move:
// can_move, the isolation walk of the heap in counts mode at the default cap, the detach and the
// post; td 4.15) and pool.move's wait. The process runs (while #t 0), stepped only before the
// moves: a move adds no step (S3.md's exit for S3c), so steps_total is the setup's pumps.
constexpr char kPmOwner[] = "bench.pm";
constexpr std::uint64_t kPmSetupSteps = 64;

void run_process_moves(point_ctx &pc) {
  const int64_t heap = std::max<int64_t>(1, pc.i("heap"));
  // A rep's moves: about 2 * 10^6 nodes walked, from 20 to 2000 moves (10 in a smoke run).
  const int64_t moves = pc.cfg.smoke ? 10 : std::clamp<int64_t>(2'000'000 / heap, 20, 2000);
  auto app = make_app();
  // Before the first group, as for the group points.
  cvc::state::instance (*app)("state_exec.locks.threading").value(std::string("shared"));
  pool_point pp(*app, 0, pc);
  cvc::spawn_set::options so;
  so.groups = 2;
  so.how = cvc::spawn_set::drive::listed;
  cvc::spawn_set set(*app, kPmOwner, std::move(so));
  const std::vector<se::exec_group *> gs = set.groups();
  std::vector<se::value_t> rows;
  rows.reserve(std::size_t(heap - 1));
  for (int64_t j = 1; j < heap; ++j)
    rows.push_back(se::make_list({se::value_t(j)}));
  const se::value_t data = se::make_list(std::move(rows));
  // Steps only, so the setup's steps are the same in every rep and build.
  const se::pump_budget setup{kPmSetupSteps, std::numeric_limits<double>::infinity()};
  const auto counted = [&] {
    se::async_scheduler::move_stats sum;
    for (se::exec_group *g : gs) {
      const se::async_scheduler::move_stats c = g->sched().move_counters();
      sum.moves += c.moves;
      sum.moves_refused += c.moves_refused;
      sum.adopted += c.adopted;
    }
    return sum;
  };
  const auto steps = [&] {
    uint64_t n = 0;
    for (se::exec_group *g : gs)
      n += g->sched().get_stats().total_steps;
    return n;
  };
  pc.reps([&](meter &m, rep_out &o) {
    m.widen = false;
    const uint64_t steps0 = steps();
    const int pid = set.spawn("(while #t 0)", se::execute_options{}, data);
    // Its first steps: made at its group's drain, then past its script's reading.
    std::size_t at = gs.size();
    for (int round = 0; round < 100 && at == gs.size(); ++round) {
      for (se::exec_group *g :
           pp.pool.pump_all(gs, setup, std::chrono::steady_clock::time_point::max()))
        o.fail(g->opts().name + " failed: a C++ exception escaped its pump");
      for (std::size_t g = 0; g < gs.size(); ++g)
        if (const std::optional<se::process_info> info = gs[g]->sched().get_process_info(pid);
            info && info->eval_steps > 0 && info->status == se::process_status::ready)
          at = g;
    }
    const se::async_scheduler::move_stats c0 = counted();
    int64_t done = 0;
    if (at == gs.size()) {
      o.fail("the process, pid " + std::to_string(pid) + ", never ran in the set's groups");
    } else {
      m.begin();
      for (int64_t j = 0; j < moves; ++j) {
        se::exec_group &to = *gs[1 - at];
        if (!pp.pool.move(pid, to)) {
          o.fail("pool.move(" + std::to_string(pid) + ", " + to.opts().name +
                 ") returned false at move " + istr(j + 1) + " of " + istr(moves));
          break;
        }
        at = 1 - at;
        ++done;
      }
      m.end();
    }
    const se::async_scheduler::move_stats c1 = counted();
    // The last move's adopt is still queued at its target: kill_owner drains it there (killed, its
    // owner's gate closing), then each group's ended processes are reaped.
    pp.pool.kill_owner(kPmOwner);
    int64_t live = 0;
    for (se::exec_group *g : gs) {
      se::async_scheduler &s = g->sched();
      for (const se::process_info &p : s.list_processes()) {
        if (!se::is_finished(p.status))
          s.kill(p.pid);
        s.reap(p.pid);
      }
      live += int64_t(s.live_processes());
    }
    const int64_t moved = int64_t(c1.moves - c0.moves);
    if (o.ok && moved != done)
      o.fail("pool.move moved " + istr(done) + " times, but the groups counted " + istr(moved) +
             " moves");
    if (o.ok && live != 0)
      o.fail(istr(live) + " processes still live in the set's groups after kill_owner");
    o.iterations = moves;
    o.programs = 1;
    o.steps_total = steps() - steps0;
    o.extra.d("ns_per_process_move", done > 0 ? double(m.wall()) / double(done) : 0.0)
        .i("process_moves", moved)
        .i("process_moves_refused", int64_t(c1.moves_refused - c0.moves_refused))
        .i("adopted", int64_t(c1.adopted - c0.adopted))
        .i("moves_asked", moves)
        .i("heap_nodes", heap);
  });
}

// An .ari document written for a point (AppRuntime loads files only), removed when it ends.
struct temp_ari {
  std::filesystem::path path;
  temp_ari(const std::string &stem, const std::string &text) {
    path = std::filesystem::temp_directory_path() /
           (stem + "_" + istr(now_ns()) + "_" + std::to_string(std::random_device{}()) + ".ari");
    std::ofstream(path) << text;
  }
  ~temp_ari() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
  temp_ari(const temp_ari &) = delete;
  temp_ari &operator=(const temp_ari &) = delete;
};

std::vector<scenario> make_scenarios() {
  std::vector<scenario> all;
  const std::vector<std::string> both_sched = {"sync", "async"};

  // A. eval.*: the bare evaluators, run to completion on a pre-parsed program.
  for (const eval_prog &p : eval_programs()) {
    scenario sc;
    sc.name = "eval." + p.name;
    sc.what = "bare evaluator: " + p.what;
    sc.executors = p.recursive_ok ? std::vector<std::string>{"recursive", "stackless"}
                                  : std::vector<std::string>{"stackless"};
    sc.sizes = p.sizes;
    sc.smoke = p.smoke;
    sc.want_heap = true;
    const eval_prog *pp = &p;
    sc.run = [pp](point_ctx &pc) {
      auto env = se::builtins::make_default_environment();
      add_bench_natives(env);
      const se::value_t ast = se::parse(pp->src(pc));
      const std::string expect = pp->expect(pc);
      const bool recursive = pc.executor == "recursive";
      pc.reps([&](meter &m, rep_out &o) {
        o.iterations = pp->iters(pc);
        o.programs = 1;
        if (recursive) {
          se::evaluator ev(env);
          m.begin();
          const se::value_t r = ev.evaluate(ast);
          m.end();
          o.steps_total = ev.stats().get_step_count();
          o.kinds.add(ev.stats());
          check_result(o, r, expect);
        } else {
          run_stackless(m, o, env, ast, expect);
        }
      });
    };
    all.push_back(std::move(sc));
  }

  // B. sched.single.*: the same programs as one process under each scheduler.
  for (const eval_prog &p : eval_programs()) {
    if (!p.sched)
      continue;
    scenario sc;
    sc.name = "sched.single." + p.name;
    sc.what = "one process on a scheduler: " + p.what;
    sc.executors = both_sched;
    sc.sizes = p.sizes;
    sc.smoke = p.smoke;
    // driver=group (threaded Stage 1): the same program pumped through an exec_group at threads
    // 0; base=frozen gives the group the frozen builtins in place of the world's own default
    // environment (world_opts). Swept, not run by default: --size driver=spin,group.
    sc.sizes.push_back({"driver", {"spin"}});
    sc.smoke.push_back({"driver", {"spin", "group"}});
    sc.sizes.push_back({"base", {"own"}});
    sc.smoke.push_back({"base", {"own", "frozen"}});
    sc.async_only = {"driver", "base"};
    sc.want_heap = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const bool group = pc.s("driver", "spin") == "group";
      const std::string base = pc.s("base", "own"), locks = pc.s("locks", "none");
      std::string why;
      if (base != "own" && base != "frozen")
        why = "base=" + base + " is not own or frozen";
      else if (!group && base != "own")
        why = "base=" + base + " is driver=group's only";
      else if (group && (pc.s("policy", "rr") != "rr" || (locks != "none" && locks != "private")))
        why = "driver=group runs at policy=rr, with locks=none or private";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    // slice_steps (threaded execution's Stage S): the steps one pick may run of the process; 1 is
    // today's loop. Swept, not run by default (--size slice_steps=1,16,64,256,1024), and paired in
    // one binary for the Stage S gate (--pair slice_steps=1:256 --geomean-better 20).
    add_slice_steps(sc, {"1"}, {"1", "256"});
    add_policy_and_locks(sc);
    const eval_prog *pp = &p;
    sc.run = [pp](point_ctx &pc) {
      const se::value_t ast = se::parse(pp->src(pc));
      const std::string expect = pp->expect(pc);
      world_opts wo = world_opts::of(pc);
      wo.group = pc.s("driver", "spin") == "group";
      wo.base = pc.s("base", "own");
      const int64_t slice = slice_of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        apply_slice(w, slice);
        o.iterations = pp->iters(pc);
        o.programs = 1;
        run_single(w, pc, m, o, ast, expect);
      });
    };
    all.push_back(std::move(sc));
  }

  // The flood programs: (+ 1 2) and a 10-iteration loop, alternating.
  const auto tiny_flood = [](int64_t n, std::vector<std::string> &src,
                             std::vector<std::string> &expect) {
    for (int64_t i = 0; i < n; ++i) {
      if (i % 2 == 0) {
        src.push_back("(+ 1 2)");
        expect.push_back("3");
      } else {
        src.push_back(loop_src(10, "(set s 0)", "(set s (+ s i))", "s"));
        expect.push_back("45");
      }
    }
  };

  // C. flood.small: n tiny programs at once.
  {
    scenario sc;
    sc.name = "flood.small";
    sc.what = "n tiny programs ((+ 1 2) and a 10-iteration loop) submitted at once, run to the "
              "end; per-program latency, throughput, memory; reap or not on async; each in its "
              "own scope (env=extend) or a whole default environment (env=own, as Ariadne)";
    sc.executors = both_sched;
    // Every step scans every process the scheduler holds (no run queue), so a flood submitted at
    // once costs O(n^2): n=1000 takes ~2-3 s a rep here and n=10000 several minutes. Sweep further
    // with --size n=3000,10000 --timeout 900.
    sc.sizes = {{"n", {"100", "300", "1000"}},
                {"reap", {"1", "0"}},
                {"env", {"extend", "own"}},
                {"driver", {"spin"}}};
    sc.smoke = {
        {"n", {"50"}}, {"reap", {"1", "0"}}, {"env", {"extend", "own"}}, {"driver", {"spin"}}};
    sc.async_only = {"reap", "driver"};
    add_policy_and_locks(sc);
    sc.run = [tiny_flood](point_ctx &pc) {
      std::vector<std::string> src, expect;
      tiny_flood(pc.i("n"), src, expect);
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        auto f = run_flood(w, pc, m, o, src, expect, pc.s("env", "extend"), pc.i("reap", 1) != 0);
        o.latency_ns = std::move(f.latency);
        o.extra.i("processes_left", w.process_count());
      });
    };
    all.push_back(std::move(sc));
  }

  // C'. flood.small_host: the same flood driven as Ariadne drives its actions.
  {
    scenario sc;
    sc.name = "flood.small_host";
    sc.what = "flood.small on the async scheduler, host=bare (reap what just finished, no "
              "limits) vs host=ariadne (Ariadne's action limits armed, every live process swept "
              "each pump); watch=0 drops the tree watch root (the per-submit settings reads)";
    sc.executors = {"async"};
    sc.sizes = {{"n", {"300"}},
                {"host", {"bare", "ariadne"}},
                {"watch", {"1", "0"}},
                {"env", {"extend", "own"}},
                {"driver", {"spin"}}};
    sc.smoke = {{"n", {"30"}},
                {"host", {"bare", "ariadne"}},
                {"watch", {"1", "0"}},
                {"env", {"extend", "own"}},
                {"driver", {"spin"}}};
    sc.run = [tiny_flood](point_ctx &pc) {
      std::vector<std::string> src, expect;
      tiny_flood(pc.i("n"), src, expect);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        if (pc.i("watch", 1) == 0)
          w.async->set_watch_root(nullptr);
        auto f = run_flood(w, pc, m, o, src, expect, pc.s("env", "extend"), true);
        o.latency_ns = std::move(f.latency);
        o.extra.i("processes_left", w.process_count());
      });
    };
    all.push_back(std::move(sc));
  }

  // D. flood.large: p long programs; the same total work at every p.
  {
    scenario sc;
    sc.name = "flood.large";
    sc.what = "p loops at once, work/p iterations each (the same total work at every p, so at "
              "large p each is short and parse/submit/exit weigh in: see sched.scaling for the "
              "pure per-step cost); ns/step vs p and the spread of finish times (fairness)";
    sc.executors = both_sched;
    sc.sizes = {{"p", {"1", "10", "100", "1000"}}, {"work", {"10000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"p", {"1", "10"}}, {"work", {"2000"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t p = std::max<int64_t>(1, pc.i("p"));
      const int64_t l = std::max<int64_t>(1, pc.i("work") / p);
      std::vector<std::string> src(p, loop_src(l, "(set s 0)", "(set s (+ s i))", "s"));
      std::vector<std::string> expect(p, istr(l * (l - 1) / 2));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        auto f = run_flood(w, pc, m, o, src, expect, "extend", true);
        o.iterations = p * l;
        if (!f.finish.empty()) {
          const auto [lo, hi] = std::minmax_element(f.finish.begin(), f.finish.end());
          o.extra.i("iterations_per_program", l)
              .i("first_finish_ns", *lo)
              .i("last_finish_ns", *hi)
              .d("finish_spread", *hi > 0 ? double(*hi - *lo) / double(*hi) : 0.0);
        }
        o.latency_ns = std::move(f.latency);
      });
    };
    all.push_back(std::move(sc));
  }

  // E. flood.mixed: many small programs behind a few large ones, all submitted at once.
  {
    scenario sc;
    sc.name = "flood.mixed";
    sc.what = "large long loops submitted first, then small programs, all at once: the small "
              "ones' latency behind the large (and, on sync, the large loops' steps scanning the "
              "finished small ones; see flood.mixed_stream for a steady live set)";
    sc.executors = both_sched;
    sc.sizes = {{"small", {"1000"}}, {"large", {"4"}}, {"l", {"2000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"small", {"50"}}, {"large", {"2"}}, {"l", {"1000"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t small = pc.i("small"), large = pc.i("large"), l = pc.i("l");
      std::vector<std::string> src, expect;
      for (int64_t i = 0; i < large; ++i) {
        src.push_back(loop_src(l, "(set s 0)", "(set s (+ s i))", "s"));
        expect.push_back(istr(l * (l - 1) / 2));
      }
      for (int64_t i = 0; i < small; ++i) {
        src.push_back("(+ 1 2)");
        expect.push_back("3");
      }
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        auto f = run_flood(w, pc, m, o, src, expect, "extend", true);
        if (f.latency.size() == src.size()) {
          o.latency_ns.assign(f.latency.begin() + large, f.latency.end()); // the small ones
          std::vector<int64_t> big(f.latency.begin(), f.latency.begin() + large);
          o.extra.raw("latency_large_ns", percentiles(big).str());
        }
      });
    };
    all.push_back(std::move(sc));
  }

  // E'. flood.mixed_stream: small programs one per pump, behind a steady set of long ones.
  {
    scenario sc;
    sc.name = "flood.mixed_stream";
    sc.what = "`live` endless loops running, then `small` (+ 1 2) programs submitted one per "
              "pump of `slice` steps, as Ariadne submits an action per frame: each small one's "
              "submit->finish latency at a fixed live set";
    sc.executors = both_sched;
    sc.sizes = {{"live", {"10", "100"}}, {"small", {"300"}}, {"slice", {"2000"}}};
    sc.smoke = {{"live", {"2"}}, {"small", {"20"}}, {"slice", {"500"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t live = pc.i("live"), small = pc.i("small");
      const uint64_t slice = static_cast<uint64_t>(pc.i("slice"));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        std::vector<int> loops;
        for (int64_t j = 0; j < live; ++j) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          loops.push_back(w.submit(forever_ast(), opts));
        }
        run_steps(w, 1000);
        tracker t(static_cast<std::size_t>(small));
        step_kinds kinds;
        const uint64_t steps0 = w.total_steps();
        const auto deadline = clk::now() + std::chrono::duration<double>(pc.cfg.timeout);
        std::size_t next = 0;
        m.begin();
        while (!t.all_done()) {
          if (w.async) {
            w.async->drain_ingress();
            w.async->wake_awaiting();
          }
          if (next < t.pid.size()) {
            se::execute_options opts;
            opts.env = w.process_env("extend");
            opts.on_complete = t.hook(next);
            t.submit_ns[next] = now_ns();
            t.pid[next] = w.submit(std::string("(+ 1 2)"), opts);
            ++next;
          }
          if (w.sync)
            w.sync->run(slice, std::nullopt);
          else
            w.async->sync_run(slice, 0.1);
          sweep(w, t, true, false, kinds);
          if (clk::now() > deadline) {
            o.fail("timeout: " + first_failure(w, t));
            break;
          }
        }
        m.end();
        o.steps_total = w.total_steps() - steps0;
        o.programs = small;
        for (std::size_t i = 0; i < t.pid.size(); ++i) {
          if (!t.finish_ns[i])
            continue;
          if (se::to_string(t.result[i]) != "3")
            o.fail("program " + istr(int64_t(i)) + " returned " + se::to_string(t.result[i]));
          o.latency_ns.push_back(t.finish_ns[i] - t.submit_ns[i]);
        }
        for (int pid : loops) {
          auto info = w.info(pid);
          if (!info || se::is_finished(info->status))
            o.fail("a long loop ended: " + end_reason(w, pid));
          w.kill(pid);
        }
        o.extra.i("processes_left", w.process_count());
      });
    };
    all.push_back(std::move(sc));
  }

  // E''. flood.stream: batches into one scheduler, each run to the end before the next.
  {
    scenario sc;
    sc.name = "flood.stream";
    sc.what = "r batches of b (+ 1 2) programs into ONE scheduler, each batch run to the end "
              "before the next: batch time against the batch index is what the processes kept "
              "after they finished cost (the sync scheduler never erases one; async reap=0)";
    sc.executors = both_sched;
    sc.sizes = {{"r", {"20"}}, {"b", {"500"}}, {"reap", {"1", "0"}}, {"driver", {"spin"}}};
    sc.smoke = {{"r", {"3"}}, {"b", {"20"}}, {"reap", {"1", "0"}}, {"driver", {"spin"}}};
    sc.async_only = {"reap", "driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t r = pc.i("r"), b = pc.i("b");
      const std::vector<std::string> src(b, "(+ 1 2)"), expect(b, "3");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        step_kinds kinds;
        std::vector<int64_t> batch_ns;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        for (int64_t j = 0; j < r && o.ok; ++j) {
          const int64_t t0 = now_ns();
          const std::string why = run_batch(w, pc, src, expect, pc.i("reap", 1) != 0, kinds);
          batch_ns.push_back(now_ns() - t0);
          if (!why.empty())
            o.fail("batch " + istr(j) + ": " + why);
        }
        m.end();
        o.steps_total = w.total_steps() - steps0;
        o.programs = r * b;
        if (!batch_ns.empty())
          o.extra.i("batch_first_ns", batch_ns.front())
              .i("batch_last_ns", batch_ns.back())
              .d("batch_last_over_first", double(batch_ns.back()) / double(batch_ns.front()))
              .raw("batch_ns", json_ints(batch_ns));
        o.extra.i("processes_left", w.process_count());
      });
    };
    all.push_back(std::move(sc));
  }

  // sched.scaling / sched.bystanders / sched.watch_poll: steady-state ns per step.
  {
    scenario sc;
    sc.name = "sched.scaling";
    sc.what = "p endless loops, warmed up; then exactly `steps` steps timed: ns/step against the "
              "number of runnable processes (the per-step scans alone, no submit or exit), and "
              "the min/max steps a process got (fairness)";
    sc.executors = both_sched;
    // p=3000 took 6 s (sync) and 10 s (async) a rep here.
    sc.sizes = {{"p", {"1", "10", "100", "1000", "2000"}}, {"steps", {"50000"}}};
    sc.smoke = {{"p", {"1", "10"}}, {"steps", {"2000"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t p = pc.i("p");
      const uint64_t steps = static_cast<uint64_t>(pc.i("steps"));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        run_endless_loops(w, m, o, p, steps);
      });
    };
    all.push_back(std::move(sc));
  }
  // sched.slice_fair (threaded execution's Stage S): what runs of slice_steps cost round robin's
  // fairness, on sched.scaling's measurement. step_time=on arms max_step_time on every loop, which
  // keeps one step a pick at any slice_steps (S2-Q12), so there 256 should change nothing.
  {
    scenario sc;
    sc.name = "sched.slice_fair";
    sc.what = "p (3) equal endless loops under round robin, warmed up; then exactly `steps` "
              "steps timed at slice_steps 1 and 256: the fewest steps a loop got over the most "
              "(extra.fairness) and the most less the fewest (extra.process_steps_spread); "
              "step_time=on arms max_step_time (1e6 s) on each loop, which keeps one step a pick";
    sc.executors = {"async"};
    sc.sizes = {{"p", {"3"}}, {"steps", {"50000"}}, {"step_time", {"off", "on"}}};
    sc.smoke = {{"p", {"3"}}, {"steps", {"2000"}}, {"step_time", {"off", "on"}}};
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string st = pc.s("step_time", "off");
      if (st == "off" || st == "on")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: step_time=%s is not off or on\n", pc.sc.name.c_str(),
                  exec.c_str(), params_text(pc.params).c_str(), st.c_str());
      return false;
    };
    // Both values by default: the point exists to set them side by side
    // (compare --pair slice_steps=1:256).
    add_slice_steps(sc, {"1", "256"}, {"1", "256"});
    sc.run = [](point_ctx &pc) {
      const int64_t p = pc.i("p");
      const uint64_t steps = static_cast<uint64_t>(pc.i("steps"));
      const bool step_time = pc.s("step_time", "off") == "on";
      const int64_t slice = slice_of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        apply_slice(w, slice);
        const auto [lo, hi] = run_endless_loops(w, m, o, p, steps, [&](se::execute_options &opts) {
          if (step_time)
            opts.max_step_time = 1e6;
        });
        if (hi)
          o.extra.i("process_steps_spread", int64_t(hi - lo));
      });
    };
    all.push_back(std::move(sc));
  }
  for (const bool watch : {false, true}) {
    scenario sc;
    sc.name = watch ? "sched.watch_poll" : "sched.bystanders";
    sc.what = watch ? "one endless loop beside w parked processes that each registered a "
                      "state-watch (watch=1) or not (watch=0, the control): the loop's ns/step "
                      "against w, every step polling every watch once the tree under the watches' "
                      "root changed; chroot=1 registers the watches from a context chrooted at "
                      "bench.doc (the loop's stays unchrooted), and writes=elsewhere makes the "
                      "loop write a node under the app root outside the watched paths and the "
                      "chroot every iteration (a watch root of its own keeps those writes from "
                      "polling a chrooted watch)"
                    : "one endless loop beside b processes parked on msg-recv: the loop's ns/step "
                      "against b (the scans walk parked processes too)";
    sc.executors = both_sched;
    const std::string key = watch ? "w" : "b";
    if (watch) {
      sc.sizes = {{"w", {"0", "10", "100", "1000"}},
                  {"watch", {"1", "0"}},
                  {"chroot", {"0", "1"}},
                  {"writes", {"none", "elsewhere"}},
                  {"steps", {"50000"}}};
      sc.smoke = {{"w", {"0", "5"}},
                  {"watch", {"1", "0"}},
                  {"chroot", {"0", "1"}},
                  {"writes", {"none", "elsewhere"}},
                  {"steps", {"2000"}}};
      // Without watches the chroot changes nothing: chroot=0 is that point.
      sc.accept = [](const std::string &exec, const point_ctx &pc) {
        if (pc.i("watch") != 0 || pc.i("chroot") == 0)
          return true;
        std::printf("  %-28s %-9s %-34s skipped: chroot=1 is chroot=0 without watches\n",
                    pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str());
        return false;
      };
    } else {
      sc.sizes = {{"b", {"0", "100", "1000", "3000"}}, {"steps", {"50000"}}};
      sc.smoke = {{"b", {"0", "10"}}, {"steps", {"2000"}}};
    }
    sc.run = [key](point_ctx &pc) {
      const int64_t b = pc.i(key);
      const bool watches = pc.i("watch", 0) != 0;
      const bool chroot = pc.i("chroot", 0) != 0;
      const bool elsewhere = pc.s("writes", "none") == "elsewhere";
      const uint64_t steps = static_cast<uint64_t>(pc.i("steps"));
      // writes=elsewhere: forever_ast's loop with a tree write in its body.
      const se::value_t writer =
          se::parse("(begin (set i 0) (while (< i 1000000000) (begin (state-set "
                    "\"bench.elsewhere\" i) (set i (+ i 1)))) i)");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        // chroot=1: the watchers' own context, chrooted at bench.doc as a document's processes
        // are, on the world's scheduler, and an environment with its intrinsics. Declared before
        // the world, which goes first.
        se::intrinsics_context wctx;
        se::environment_ptr wenv;
        world w(pc.executor, app.get());
        if (chroot) {
          wctx.sched = w.ictx.sched;
          wctx.root = w.tree;
          wctx.proc = w.ictx.proc;
          wctx.pid = w.ictx.pid;
          wctx.uid = w.ictx.uid;
          wctx.cluster_id = w.ictx.cluster_id;
          wctx.node_id = w.ictx.node_id;
          se::apply_chroot(wctx, *w.tree, "bench.doc");
          wenv = se::builtins::make_default_environment();
          add_bench_natives(wenv);
          se::register_intrinsics(wenv, &wctx);
        }
        const std::string why = park_bystanders(
            w, b,
            [watches](int64_t i) {
              return watches ? "(begin (state-watch \"bench.w" + istr(i) +
                                   "\" (lambda (v) v)) (msg-recv \"bench.never\") 1)"
                             : parked_on_never(i);
            },
            pc.cfg.timeout, wenv);
        if (!why.empty()) {
          o.fail("parking: " + why);
          return;
        }
        se::execute_options opts;
        opts.env = w.process_env("extend");
        const int loop = w.submit(elsewhere ? writer : forever_ast(), opts);
        run_steps(w, 1000);
        const uint64_t loop0 = w.info(loop) ? w.info(loop)->eval_steps : 0;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        run_steps(w, steps);
        m.end();
        o.steps_total = w.total_steps() - steps0;
        auto info = w.info(loop);
        if (!info || se::is_finished(info->status))
          o.fail("the loop ended: " + end_reason(w, loop));
        else
          o.extra.d("loop_share_of_steps", double(info->eval_steps - loop0) /
                                               double(std::max<uint64_t>(1, *o.steps_total)));
        if (waiting_count(w) != b)
          o.fail(istr(waiting_count(w)) + " processes parked, expected " + istr(b));
        o.extra.i("parked", b);
        w.kill(loop);
      });
    };
    all.push_back(std::move(sc));
  }

  // sched.sleepers: processes that sleep; what the driver burns while they do.
  {
    scenario sc;
    sc.name = "sched.sleepers";
    sc.what = "n processes each sleeping 1 ms 20 times: driver CPU / wall (1.0 = the driver "
              "spins while everything sleeps), wake lateness (latency - 20 ms) and steps per "
              "wall second";
    sc.executors = both_sched;
    // n=1000 takes 13-21 s a rep here (every wake and every idle spin scans every process).
    sc.sizes = {{"n", {"1", "100", "300"}}, {"driver", {"spin", "poll1ms"}}};
    sc.smoke = {{"n", {"1", "10"}}, {"driver", {"spin", "poll1ms"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t n = pc.i("n");
      const std::vector<std::string> src(n, loop_src(20, "", "(sleep 0.001)", "i")),
          expect(n, "20");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        tracker t(static_cast<std::size_t>(n));
        step_kinds kinds;
        drive_cfg d = driver_of(pc);
        d.sleepers = true;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        for (int64_t i = 0; i < n; ++i) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.on_complete = t.hook(std::size_t(i));
          t.submit_ns[std::size_t(i)] = now_ns();
          t.pid[std::size_t(i)] = w.submit(src[std::size_t(i)], opts);
        }
        const std::string why =
            drive(w, d, [&] { return t.all_done(); }, [&] { sweep(w, t, true, false, kinds); });
        m.end();
        o.steps_total = w.total_steps() - steps0;
        o.programs = n;
        if (!why.empty())
          o.fail(why + ": " + first_failure(w, t));
        std::vector<int64_t> late;
        for (std::size_t i = 0; i < t.pid.size(); ++i) {
          if (!t.finish_ns[i])
            continue;
          if (se::to_string(t.result[i]) != expect[i])
            o.fail("program " + istr(int64_t(i)) + " returned " + se::to_string(t.result[i]));
          o.latency_ns.push_back(t.finish_ns[i] - t.submit_ns[i]);
          late.push_back(t.finish_ns[i] - t.submit_ns[i] - 20000000);
        }
        const double wall = double(m.wall());
        o.extra.raw("lateness_ns", percentiles(late).str())
            .d("driver_cpu_per_wall", wall > 0 ? double(m.b.thread_cpu - m.a.thread_cpu) / wall : 0)
            .d("steps_per_wall_s", wall > 0 ? double(*o.steps_total) * 1e9 / wall : 0);
      });
    };
    all.push_back(std::move(sc));
  }

  // sched.gc_spike: the longest single steps (collection and release are unsliced).
  {
    scenario sc;
    sc.name = "sched.gc_spike";
    sc.what = "one process holding a list of n items while it makes 2000 closures in fresh "
              "scopes, stepped one step() at a time with each step timed: step latency "
              "p50/p99/max (an unsliced collection or release shows as the max)";
    sc.executors = {"sync"};
    sc.sizes = {{"n", {"0", "10000", "100000"}}};
    sc.smoke = {{"n", {"0", "1000"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t n = pc.i("n");
      const se::value_t ast =
          se::parse("(begin (set big (collect (range " + istr(n) +
                    "))) (defun mk (x) (lambda () x)) (set i 0) (while (< i 2000) (begin (set f "
                    "(mk i)) (set i (+ i 1)))) (length big))");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        tracker t(1);
        se::execute_options opts;
        opts.env = w.process_env("extend");
        opts.on_complete = t.hook(0);
        std::vector<int64_t> step_ns;
        step_ns.reserve(200000);
        const uint64_t steps0 = w.total_steps();
        const auto deadline = clk::now() + std::chrono::duration<double>(pc.cfg.timeout);
        m.begin();
        t.pid[0] = w.submit(ast, opts);
        while (!t.all_done() && w.sync->has_runnable()) {
          const int64_t t0 = now_ns();
          w.sync->step();
          step_ns.push_back(now_ns() - t0);
          if ((step_ns.size() & 4095) == 0 && clk::now() > deadline)
            break;
        }
        m.end();
        o.steps_total = w.total_steps() - steps0;
        if (!t.all_done())
          o.fail(end_reason(w, t.pid[0]));
        else
          check_result(o, t.result[0], istr(n));
        o.extra.raw("step_ns", percentiles(step_ns).str());
      });
    };
    all.push_back(std::move(sc));
  }

  // F. async.flood.*: n programs, each calling an async function once.
  const auto where_ok = [](const std::string &exec, const point_ctx &pc) {
    // Inline kernels are the sync scheduler's; background and lane need a parking scheduler.
    return (exec == "sync") == (pc.s("where") == "inline");
  };
  for (const char *kernel : {"noop", "sleep1ms", "cpu100us"}) {
    scenario sc;
    sc.name = std::string("async.flood.") + kernel;
    sc.what = std::string("n programs each calling an async function whose kernel is ") + kernel +
              "; background (app pool), lane (async_lane) or inline (sync scheduler); a fresh "
              "app per rep";
    sc.executors = {"async", "sync"};
    sc.sizes = {{"n", {"10", "100", "1000"}},
                {"where", {"background", "lane", "inline"}},
                {"driver", {"spin", "poll1ms"}}};
    sc.smoke = {{"n", {"10"}},
                {"where", {"background", "lane", "inline"}},
                {"driver", {"spin", "poll1ms"}}};
    sc.async_only = {"driver"};
    sc.accept = where_ok;
    sc.bg_calls_key = "n";
    sc.spawns_threads = true;
    const std::string fn = std::string("bench-") + kernel;
    sc.run = [fn](point_ctx &pc) {
      const int64_t n = pc.i("n");
      std::vector<std::string> src, expect;
      for (int64_t i = 0; i < n; ++i) {
        src.push_back("(" + fn + " " + istr(i) + ")");
        expect.push_back(istr(i));
      }
      pc.reps([&](meter &m, rep_out &o) {
        // A fresh app per rep (built before the region, destroyed after it): the background
        // executor accumulates state in the app, which async.pool_aging measures on its own.
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(n));
        world w(pc.executor, app.get());
        w.make_host(pc.s("where"));
        register_kernels(w, log, pc.s("where"));
        m.app = app.get();
        auto f = run_flood(w, pc, m, o, src, expect, "extend", true);
        o.async_calls = n;
        o.latency_ns = f.latency;
        for (std::size_t i = 0; i < f.finish.size() && f.finish.size() == std::size_t(n); ++i) {
          const int64_t end = log->at(i);
          if (end)
            o.async_latency_ns.push_back(m.a.wall + f.finish[i] - end);
        }
        o.extra.s("kernel", fn.substr(6)).i("kernel_threads", int64_t(log->thread_count()));
      });
    };
    all.push_back(std::move(sc));
  }

  // F'. async.futures: one program launching k futures and awaiting them all.
  {
    scenario sc;
    sc.name = "async.futures";
    sc.what = "one program launching k <fn>-async futures, then await-all; a fresh app per rep";
    sc.executors = {"async", "sync"};
    sc.sizes = {{"k", {"10", "100", "1000"}},
                {"kernel", {"noop", "sleep1ms"}},
                {"where", {"background", "lane", "inline"}},
                {"driver", {"spin", "poll1ms"}}};
    sc.smoke = {{"k", {"10"}},
                {"kernel", {"noop", "sleep1ms"}},
                {"where", {"background", "lane", "inline"}},
                {"driver", {"spin", "poll1ms"}}};
    sc.async_only = {"driver"};
    sc.accept = where_ok;
    sc.bg_calls_key = "k";
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k");
      const std::string fn = "bench-" + pc.s("kernel") + "-async";
      const std::string src = "(begin (set fs (list)) (set i 0) (while (< i " + istr(k) +
                              ") (begin (append fs (" + fn +
                              " i)) (set i (+ i 1)))) (apply + (await-all fs)))";
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(k));
        world w(pc.executor, app.get());
        w.make_host(pc.s("where"));
        register_kernels(w, log, pc.s("where"));
        m.app = app.get();
        auto f = run_flood(w, pc, m, o, {src}, {istr(k * (k - 1) / 2)}, "extend", true);
        o.async_calls = k;
        o.latency_ns = f.latency;
        int64_t last = 0;
        for (std::size_t i = 0; i < std::size_t(k); ++i)
          last = std::max(last, log->at(i));
        if (!f.finish.empty() && last)
          o.extra.i("await_all_tail_ns", m.a.wall + f.finish[0] - last);
        o.extra.i("kernel_threads", int64_t(log->thread_count()));
      });
    };
    all.push_back(std::move(sc));
  }

  // async.pool_aging: one app, k sequential calls; per-call time early against late.
  {
    scenario sc;
    sc.name = "async.pool_aging";
    sc.what = "ONE program making k sequential async calls (noop kernel) on one app, at most one "
              "in flight: ns per call over the first and the last 10 % of calls (from the "
              "kernels' end times), each call split into the driver's turnaround and the kernel "
              "thread's wake, the OS threads the kernels ran on, the share of kernels that ended "
              "on the fastest CPU class (P-cores), and the app's thread map before and after "
              "(entries it never erases)";
    sc.executors = {"async"};
    sc.sizes = {{"k", {"100", "1000", "3000"}}, {"where", {"background", "lane"}}};
    sc.smoke = {{"k", {"20"}}, {"where", {"background", "lane"}}};
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k");
      const se::value_t ast = se::parse(loop_src(k, "", "(bench-noop i)", "i"));
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(k));
        world w(pc.executor, app.get());
        w.make_host(pc.s("where"));
        register_kernels(w, log, pc.s("where"));
        m.app = app.get();
        o.iterations = k;
        o.async_calls = k;
        std::vector<int64_t> slices;
        slices.reserve(2 * static_cast<std::size_t>(k) + 64); // no growth on the driver's path
        run_single(w, pc, m, o, ast, istr(k), nullptr, &slices);
        std::vector<int64_t> ends;
        for (std::size_t i = 0; i < std::size_t(k); ++i)
          ends.push_back(log->at(i));
        const std::size_t d = std::max<std::size_t>(1, std::size_t(k) / 10);
        if (o.ok && ends.size() > d &&
            std::all_of(ends.begin(), ends.end(), [](int64_t e) { return e != 0; })) {
          const double first = double(ends[d] - ends[0]) / double(d);
          const double last = double(ends.back() - ends[ends.size() - 1 - d]) / double(d);
          o.extra.d("first_ns_per_call", first)
              .d("last_ns_per_call", last)
              .d("last_over_first", first > 0 ? last / first : 0.0);
          // Where the kernels ran: the share of calls whose kernel ended on the fastest CPU class
          // (P-cores on a hybrid part), over the same first and last 10 % (-1: unknown).
          o.extra.d("first_fast_cpu_share", log->fast_share(0, d + 1))
              .d("last_fast_cpu_share", log->fast_share(ends.size() - 1 - d, ends.size()))
              .d("fast_cpu_share", log->fast_share(0, ends.size()));
          // A call's legs (kernel_log::split), over all calls and the same first and last 10 %.
          // The kernel thread spins a few us in its wait before it blocks, so with a turnaround
          // near that window the time per call is bimodal, and a few ns more driver work per call
          // moves it, and the driver's own work, many times over: no leg is linear in the
          // executor's cost. slow_wake_share tells calls crossing the spin from the driver's work
          // changing (docs/STATE_EXEC_BENCH.md).
          const kernel_log::legs all = log->split(0, ends.size(), slices);
          const kernel_log::legs head = log->split(0, d + 1, slices);
          const kernel_log::legs tail = log->split(ends.size() - 1 - d, ends.size(), slices);
          o.extra.d("turnaround_ns", all.turnaround_ns)
              .d("handoff_ns", all.handoff_ns)
              .d("driver_work_ns", all.work_ns)
              .d("wake_ns", all.wake_ns)
              .d("slow_wake_share", all.slow_wake_share)
              .d("first_driver_work_ns", head.work_ns)
              .d("last_driver_work_ns", tail.work_ns)
              .d("first_turnaround_ns", head.turnaround_ns)
              .d("last_turnaround_ns", tail.turnaround_ns)
              .d("first_slow_wake_share", head.slow_wake_share)
              .d("last_slow_wake_share", tail.slow_wake_share);
        }
        o.extra.i("kernel_threads", int64_t(log->thread_count()));
      });
    };
    all.push_back(std::move(sc));
  }

  // async.pool_batches: batches of concurrent calls into one app.
  {
    scenario sc;
    sc.name = "async.pool_batches";
    sc.what = "r batches of b concurrent async calls (noop kernel, b programs each calling once) "
              "into ONE app and scheduler: batch time against the batch index";
    sc.executors = {"async"};
    sc.sizes = {{"r", {"20"}}, {"b", {"16"}}, {"where", {"background", "lane"}}};
    sc.smoke = {{"r", {"3"}}, {"b", {"4"}}, {"where", {"background", "lane"}}};
    sc.bg_calls_key = "b";
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t r = pc.i("r"), b = pc.i("b");
      std::vector<std::string> src, expect;
      for (int64_t i = 0; i < b; ++i) {
        src.push_back("(bench-noop " + istr(i) + ")");
        expect.push_back(istr(i));
      }
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(b));
        world w(pc.executor, app.get());
        w.make_host(pc.s("where"));
        register_kernels(w, log, pc.s("where"));
        m.app = app.get();
        step_kinds kinds;
        std::vector<int64_t> batch_ns;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        for (int64_t j = 0; j < r && o.ok; ++j) {
          const int64_t t0 = now_ns();
          const std::string why = run_batch(w, pc, src, expect, true, kinds);
          batch_ns.push_back(now_ns() - t0);
          if (!why.empty())
            o.fail("batch " + istr(j) + ": " + why);
        }
        m.end();
        o.steps_total = w.total_steps() - steps0;
        o.async_calls = r * b;
        o.programs = r * b;
        if (!batch_ns.empty())
          o.extra.i("batch_first_ns", batch_ns.front())
              .i("batch_last_ns", batch_ns.back())
              .d("batch_last_over_first", double(batch_ns.back()) / double(batch_ns.front()))
              .raw("batch_ns", json_ints(batch_ns));
        o.extra.i("kernel_threads", int64_t(log->thread_count()));
      });
    };
    all.push_back(std::move(sc));
  }

  // async.pool_retention: what the host keeps of finished calls' results.
  {
    scenario sc;
    sc.name = "async.pool_retention";
    sc.what = "ONE program making k sequential calls whose kernel returns a 1 MiB string, "
              "results dropped: private and heap bytes per call left at the end (near 1 MiB = "
              "every call's result kept)";
    sc.executors = {"async"};
    sc.sizes = {{"k", {"100"}}, {"where", {"background", "lane"}}};
    sc.smoke = {{"k", {"5"}}, {"where", {"background", "lane"}}};
    sc.want_heap = true;
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k");
      const se::value_t ast = se::parse(loop_src(k, "", "(bench-big i)", "i"));
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(k));
        world w(pc.executor, app.get());
        w.make_host(pc.s("where"));
        register_kernels(w, log, pc.s("where"));
        m.app = app.get();
        o.iterations = k;
        o.async_calls = k;
        const int pid = run_single(w, pc, m, o, ast, istr(k));
        w.async->reap(pid);
        if (m.b.mem.has_priv)
          o.extra.d("private_bytes_per_call",
                    (double(m.b.mem.priv) - double(m.a.mem.priv)) / double(k));
        if (m.a.mem.has_heap)
          o.extra.d("heap_bytes_per_call",
                    double(int64_t(m.b.mem.heap) - int64_t(m.a.mem.heap)) / double(k));
      });
    };
    all.push_back(std::move(sc));
  }

  // async.inflight_tax: unrelated steps while async calls are in flight.
  {
    scenario sc;
    sc.name = "async.inflight_tax";
    sc.what = "c callers blocked in async calls that stay in flight (background pool, or c "
              "lanes), then one arith_loop process timed: its ns/step against c (every step "
              "copies the in-flight calls and charges each started one, reading the step rate "
              "from the tree unless the caller set it: rate=opt); watch=0 drops the watch root";
    sc.executors = {"async"};
    // rate=tree costs ~0.3 us a step per in-flight call here (c=20 on lanes: ~90 us a step), so
    // the loop is short and c stops at 8 by default; sweep further with --size c=20.
    sc.sizes = {{"c", {"0", "1", "4", "8"}},
                {"where", {"background", "lane"}},
                {"rate", {"tree", "opt"}},
                {"watch", {"1"}},
                {"n", {"10000"}}};
    sc.smoke = {{"c", {"0", "2"}},
                {"where", {"background", "lane"}},
                {"rate", {"tree", "opt"}},
                {"watch", {"1", "0"}},
                {"n", {"300"}}};
    sc.bg_calls_key = "c";
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t c = pc.i("c"), n = pc.i("n");
      const bool lanes = pc.s("where") == "lane";
      const se::value_t loop = se::parse(loop_src(n, "(set s 0)", "(set s (+ s i))", "s"));
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app();
        auto log = std::make_shared<kernel_log>();
        log->reset(static_cast<std::size_t>(c));
        world w(pc.executor, app.get());
        w.make_host("background");
        register_kernels(w, log, "background");
        latch_release rel{log}; // after w: releases the kernels before ~world waits for them
        if (lanes) {
          // One lane per caller, so c calls start at once without the pool.
          for (int64_t j = 0; j < c; ++j) {
            w.add_lane("bl" + istr(j));
            se::async_options lo;
            lo.where = se::executor::on_lane("bl" + istr(j));
            lo.future_variant = false;
            se::register_async_fn(
                w.env, *w.host, "bench-block-l" + istr(j),
                [log](std::span<const se::value_t> a) -> se::async_kernel {
                  const int64_t i = int_arg(a, 0, 0);
                  return [log, i](se::async_call &) -> se::value_t {
                    log->started.fetch_add(1);
                    std::unique_lock<std::mutex> lk(log->mu);
                    log->latch_cv.wait(lk, [&] { return log->released; });
                    lk.unlock();
                    log->mark(i);
                    return se::value_t(i);
                  };
                },
                lo);
          }
        }
        if (pc.i("watch", 1) == 0)
          w.async->set_watch_root(nullptr);
        tracker callers(static_cast<std::size_t>(c));
        step_kinds kinds;
        for (int64_t j = 0; j < c; ++j) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.on_complete = callers.hook(std::size_t(j));
          if (pc.s("rate") == "opt")
            opts.async_steps_per_cpu_ms = se::kDefaultAsyncStepsPerCpuMs;
          callers.pid[std::size_t(j)] =
              w.submit("(" + std::string(lanes ? "bench-block-l" + istr(j) : "bench-block") + " " +
                           istr(j) + ")",
                       opts);
        }
        std::string why = drive(w, driver_of(pc), [&] { return log->started.load() >= c; }, [] {});
        if (!why.empty()) {
          o.fail("starting the blocked calls: " + why);
          return;
        }
        o.iterations = n;
        run_single(w, pc, m, o, loop, istr(n * (n - 1) / 2));
        o.extra.i("in_flight", int64_t(w.async->async_calls_in_flight()));
        log->release();
        why = drive(
            w, driver_of(pc), [&] { return callers.all_done(); },
            [&] { sweep(w, callers, true, false, kinds); });
        if (!why.empty())
          o.fail("the blocked callers: " + why + ": " + first_failure(w, callers));
        for (std::size_t j = 0; j < callers.pid.size(); ++j)
          if (callers.finish_ns[j] && se::to_string(callers.result[j]) != istr(int64_t(j)))
            o.fail("caller " + istr(int64_t(j)) + " returned " + se::to_string(callers.result[j]));
      });
    };
    all.push_back(std::move(sc));
  }

  // G. async.compute_fanout*: kernels that parallel_for over app.computePool().
  struct fanout_kind {
    const char *name, *what;
    sizes_t sizes, smoke;
  };
  for (const fanout_kind &fk : std::initializer_list<fanout_kind>{
           {"async.compute_fanout",
            "m processes, each running r async kernels that parallel_for `chunks` chunks of `us` "
            "us over app.computePool() (wide fan-outs: each saturates the pool)",
            {{"m", {"1", "4", "16"}},
             {"r", {"10"}},
             {"chunks", {"64"}},
             {"us", {"50"}},
             {"maxpar", {"0"}},
             {"driver", {"spin"}}},
            {{"m", {"2"}},
             {"r", {"2"}},
             {"chunks", {"16"}},
             {"us", {"20"}},
             {"maxpar", {"0"}},
             {"driver", {"spin"}}}},
           {"async.compute_fanout_narrow",
            "m processes, each running r fan-outs of 4 chunks of 1 ms, at most 4 wide: concurrent "
            "fan-outs would take ~r ms in all, serialized ones ~m*r ms (fanout_stretch ~m)",
            {{"m", {"1", "4"}},
             {"r", {"5"}},
             {"chunks", {"4"}},
             {"us", {"1000"}},
             {"maxpar", {"4"}},
             {"driver", {"spin"}}},
            {{"m", {"1", "2"}},
             {"r", {"2"}},
             {"chunks", {"4"}},
             {"us", {"200"}},
             {"maxpar", {"4"}},
             {"driver", {"spin"}}}},
           {"async.compute_fanout_herd",
            "r tiny fan-outs (22 chunks of 1 us, at most 2 wide): ns per parallel_for, mostly "
            "waking the pool's workers",
            {{"m", {"1"}},
             {"r", {"200"}},
             {"chunks", {"22"}},
             {"us", {"1"}},
             {"maxpar", {"2"}},
             {"driver", {"spin"}}},
            {{"m", {"1"}},
             {"r", {"10"}},
             {"chunks", {"22"}},
             {"us", {"1"}},
             {"maxpar", {"2"}},
             {"driver", {"spin"}}}}}) {
    scenario sc;
    sc.name = fk.name;
    sc.what = fk.what;
    sc.executors = {"async"};
    sc.bg_calls_key = "m";
    sc.spawns_threads = true;
    sc.sizes = fk.sizes;
    sc.smoke = fk.smoke;
    sc.run = [](point_ctx &pc) {
      const int64_t mm = pc.i("m"), r = pc.i("r"), chunks = pc.i("chunks"), us = pc.i("us");
      const int64_t maxpar = pc.i("maxpar");
      const std::string src = loop_src(r, "(set c 0)",
                                       "(set c (+ c (bench-fanout " + istr(chunks) + " " +
                                           istr(us) + " " + istr(maxpar) + ")))",
                                       "c");
      std::vector<std::string> srcs(mm, src), expect(mm, istr(r * chunks));
      pc.reps([&](meter &m, rep_out &o) {
        auto app = make_app(true);
        const unsigned conc = app->computePool().concurrency();
        auto log = std::make_shared<kernel_log>();
        world w(pc.executor, app.get());
        w.make_host("background");
        register_kernels(w, log, "background");
        m.app = app.get();
        auto f = run_flood(w, pc, m, o, srcs, expect, "extend", true);
        o.latency_ns = std::move(f.latency);
        const double work = double(mm * r * chunks * us) * 1000.0;
        const double wall = double(m.wall());
        o.async_calls = mm * r;
        // The time one fan-out would take alone: ceil(chunks / width) rounds of `us`.
        const int64_t width = std::max<int64_t>(
            1, std::min<int64_t>(maxpar > 0 ? maxpar : int64_t(conc), int64_t(conc)));
        const double ideal = double((chunks + width - 1) / width * us) * 1000.0;
        std::vector<int64_t> waits, fans;
        {
          std::lock_guard<std::mutex> lk(log->mu);
          waits = log->fanout_wait_ns;
          fans = log->fanout_ns;
        }
        o.extra.i("pool_concurrency", conc)
            .d("chunk_work_ns", work)
            .d("pool_efficiency", wall > 0 ? work / (wall * conc) : 0.0)
            .raw("fanout_wait_ns", percentiles(waits).str())
            .raw("fanout_ns", percentiles(fans).str());
        if (ideal > 0 && !fans.empty())
          o.extra.d("fanout_stretch", double(median_of(fans)) / ideal);
      });
    };
    all.push_back(std::move(sc));
  }

  // H. msg.*: messaging between processes.
  {
    scenario sc;
    sc.name = "msg.pingpong";
    sc.what = "two processes, r round trips of msg-send / msg-recv, beside `bystanders` "
              "processes parked on another channel (the delivery scan walks them)";
    sc.executors = both_sched;
    sc.sizes = {{"r", {"2000"}}, {"bystanders", {"0", "100", "1000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"r", {"100"}}, {"bystanders", {"0", "10"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    add_policy_and_locks(sc);
    add_flow(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t r = pc.i("r");
      const std::string a =
          loop_src(r, "", "(msg-send \"bench.ping\" \"p\") (msg-recv \"bench.pong\")", "i");
      const std::string b =
          loop_src(r, "", "(msg-recv \"bench.ping\") (msg-send \"bench.pong\" \"q\")", "i");
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        const std::string why =
            park_bystanders(w, pc.i("bystanders"), parked_on_never, pc.cfg.timeout);
        if (!why.empty()) {
          o.fail("parking: " + why);
          return;
        }
        run_flood(w, pc, m, o, {b, a}, {istr(r), istr(r)}, "extend", true);
        o.iterations = r;
        o.extra.d("round_trip_ns", double(m.wall()) / double(r));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "msg.producer_consumer";
    sc.what = "one producer sending m messages to one consumer (unbounded pending queue)";
    sc.executors = both_sched;
    sc.sizes = {{"m", {"20000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"m", {"200"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    add_policy_and_locks(sc);
    add_flow(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t mm = pc.i("m");
      const std::string prod = loop_src(mm, "", "(msg-send \"bench.q\" \"x\")", "i");
      const std::string cons = "(begin (set c 0) (while (< c " + istr(mm) +
                               ") (begin (msg-recv \"bench.q\") (set c (+ c 1)))) c)";
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        if (w.sync)
          w.sync->max_pending_messages = 0;
        else
          w.async->max_pending_messages = 0;
        run_flood(w, pc, m, o, {cons, prod}, {istr(mm), istr(mm)}, "extend", true);
        o.iterations = mm;
        o.extra.d("messages_per_s", double(mm) * 1e9 / double(m.wall()));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "msg.broadcast";
    sc.what = "one sender, k receivers parked on one channel, m rounds of send + k acks; the "
              "sender polls (bench-parked) until all k are parked before each send; the polls "
              "and their time are recorded so they can be told from the messaging";
    sc.executors = both_sched;
    sc.sizes = {{"k", {"10", "100"}}, {"m", {"200"}}, {"driver", {"spin"}}};
    sc.smoke = {{"k", {"4"}}, {"m", {"10"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    add_policy_and_locks(sc);
    add_flow(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k"), mm = pc.i("m");
      const std::string recv = "(begin (set c 0) (while (< c " + istr(mm) +
                               ") (begin (msg-recv \"bench.bc\") (msg-send \"bench.ack\" \"a\") "
                               "(set c (+ c 1)))) c)";
      const std::string send =
          "(begin (set r 0) (while (< r " + istr(mm) + ") (begin (while (< (bench-parked) " +
          istr(k) + ") 0) (msg-send \"bench.bc\" \"x\") (set a 0) (while (< a " + istr(k) +
          ") (begin (msg-recv \"bench.ack\") (set a (+ a 1)))) (set r (+ r "
          "1)))) r)";
      std::vector<std::string> src(k, recv), expect(k, istr(mm));
      src.push_back(send);
      expect.push_back(istr(mm));
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        if (w.sync)
          w.sync->max_pending_messages = 0;
        else
          w.async->max_pending_messages = 0;
        // (bench-parked): how many receivers wait now. Their pids are the first k the scheduler
        // hands out (1..k): nothing else runs on this fresh scheduler. Counts its calls and the
        // time spent in them (natives run on the driver thread).
        world *wp = &w;
        int64_t polls = 0, poll_ns = 0;
        se::builtins::register_fn(
            w.env, "bench-parked",
            [wp, k, &polls, &poll_ns](std::span<const se::value_t>) -> se::value_t {
              const int64_t t0 = now_ns();
              int64_t parked = 0;
              for (int pid = 1; pid <= k; ++pid) {
                auto info = wp->info(pid);
                if (info && info->status == se::process_status::waiting)
                  ++parked;
              }
              ++polls;
              poll_ns += now_ns() - t0;
              return se::value_t(parked);
            });
        run_flood(w, pc, m, o, src, expect, "extend", true);
        o.iterations = k * mm;
        o.extra.d("ns_per_delivery", double(m.wall()) / double(k * mm))
            .i("parked_polls", polls)
            .i("parked_poll_ns", poll_ns)
            .d("ns_per_delivery_without_polls", double(m.wall() - poll_ns) / double(k * mm));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "msg.fanout";
    sc.what = "one sender cycling m rounds over k receivers, each on its own channel (no gate: a "
              "send to a receiver that isn't parked queues): ns per delivery against k";
    sc.executors = both_sched;
    // Each send scans every process (k=1000: ~24 s a rep); sweep further with --size k=1000.
    sc.sizes = {{"k", {"10", "100", "300"}}, {"m", {"20"}}, {"driver", {"spin"}}};
    sc.smoke = {{"k", {"4"}}, {"m", {"5"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    add_policy_and_locks(sc);
    add_flow(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k"), mm = pc.i("m");
      std::vector<std::string> src, expect;
      for (int64_t j = 0; j < k; ++j) {
        src.push_back("(begin (set c 0) (while (< c " + istr(mm) + ") (begin (msg-recv \"bench.r" +
                      istr(j) + "\") (set c (+ c 1)))) c)");
        expect.push_back(istr(mm));
      }
      src.push_back("(begin (set chans (list)) (set j 0) (while (< j " + istr(k) +
                    ") (begin (append chans (str-concat \"bench.r\" (str j))) (set j (+ j 1)))) "
                    "(set n 0) (set r 0) (while (< r " +
                    istr(mm) +
                    ") (begin (for ch chans (begin (msg-send ch \"x\") (set n (+ n 1)))) (set r "
                    "(+ r 1)))) n)");
      expect.push_back(istr(k * mm));
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        if (w.sync)
          w.sync->max_pending_messages = 0;
        else
          w.async->max_pending_messages = 0;
        run_flood(w, pc, m, o, src, expect, "extend", true);
        o.iterations = k * mm;
        o.extra.d("ns_per_delivery", double(m.wall()) / double(k * mm));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "msg.tee";
    sc.what = "one producer sending m messages of `bytes` bytes on a channel whose tee copies each "
              "to k channels (IO-1b), each read by its own consumer; the channel and its copies "
              "are capacity 64, full: wait, so the slowest reader paces the producer: ns per "
              "send against k, and what each copy adds";
    sc.executors = both_sched;
    sc.sizes = {
        {"k", {"0", "1", "8"}}, {"bytes", {"16", "65536"}}, {"m", {"2000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"k", {"0", "2"}}, {"bytes", {"16"}}, {"m", {"50"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    add_policy_and_locks(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t k = pc.i("k"), mm = pc.i("m"), nbytes = std::max<int64_t>(1, pc.i("bytes"));
      const auto reader = [&](const std::string &ch) {
        return "(begin (set c 0) (while (< c " + istr(mm) + ") (begin (msg-recv \"" + ch +
               "\") (set c (+ c 1)))) c)";
      };
      std::vector<std::string> src, expect, copies;
      for (int64_t j = 0; j < k; ++j) {
        copies.push_back("bench.tee" + istr(j));
        src.push_back(reader(copies.back()));
        expect.push_back(istr(mm));
      }
      src.push_back(reader("bench.q"));
      expect.push_back(istr(mm));
      src.push_back(loop_src(mm, "(set p (bench-payload))", "(msg-send \"bench.q\" p)", "i"));
      expect.push_back(istr(mm));
      se::channel_flow_policy paced;
      paced.capacity = 64;
      paced.full = se::channel_full::wait;
      se::channel_flow_policy primary = paced;
      primary.copies = copies;
      const std::string payload(static_cast<std::size_t>(nbytes), 'x');
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        se::builtins::register_fn(w.env, "bench-payload", [&](std::span<const se::value_t>) {
          return se::value_t(payload);
        });
        for (const std::string &c : copies)
          if (!w.ictx.sched->declare_channel(c, paced)) {
            o.fail("declare_channel refused " + c);
            return;
          }
        if (!w.ictx.sched->declare_channel("bench.q", primary)) {
          o.fail("declare_channel refused bench.q");
          return;
        }
        run_flood(w, pc, m, o, src, expect, "extend", true);
        for (const std::string &c : copies)
          if (const se::channel_stats st = w.ictx.sched->get_channel_stats(c);
              st.sent != static_cast<uint64_t>(mm)) {
            o.fail(c + " took " + std::to_string(st.sent) + " copies, not " + istr(mm));
            return;
          }
        o.iterations = mm;
        o.extra.d("ns_per_send", double(m.wall()) / double(mm))
            .d("copies_per_s", double(k * mm) * 1e9 / double(m.wall()));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "msg.ingress";
    sc.what = "t native threads calling async_scheduler::post_message (the thread-safe entry) "
              "into r parked receivers: messages/s and post->receive latency (the ingress "
              "mutex, the drain on every step)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "4"}}, {"r", {"4"}}, {"per", {"4000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"t", {"1", "2"}}, {"r", {"2"}}, {"per", {"100"}}, {"driver", {"spin"}}};
    sc.spawns_threads = true;
    add_policy_and_locks(sc);
    add_flow(sc);
    sc.run = [](point_ctx &pc) {
      const int64_t nt = pc.i("t"), r = std::max<int64_t>(1, pc.i("r"));
      const int64_t per = pc.i("per") / r * r; // a multiple of r: every receiver gets the same
      const int64_t each = nt * per / r;
      const world_opts wo = world_opts::of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        w.async->max_pending_messages = 0;
        std::vector<int64_t> lat;
        lat.reserve(std::size_t(nt * per));
        se::builtins::register_fn(w.env, "bench-lat",
                                  [&lat](std::span<const se::value_t> a) -> se::value_t {
                                    lat.push_back(now_ns() - int_arg(a, 0, 0));
                                    return se::value_t(int64_t(0));
                                  });
        std::vector<std::string> src, expect;
        for (int64_t j = 0; j < r; ++j) {
          src.push_back("(begin (set c 0) (while (< c " + istr(each) +
                        ") (begin (bench-lat (msg-recv \"bench.in" + istr(j) +
                        "\")) (set c (+ c 1)))) c)");
          expect.push_back(istr(each));
        }
        std::atomic<bool> go{false};
        std::vector<std::thread> posters;
        // Joins the posters however the rep ends (before ~world: declared after it).
        struct joiner {
          std::vector<std::thread> &v;
          std::atomic<bool> &go;
          ~joiner() {
            go.store(true);
            for (auto &th : v)
              if (th.joinable())
                th.join();
          }
        } join_posters{posters, go};
        {
          unpinned_scope u;
          for (int64_t j = 0; j < nt; ++j)
            posters.emplace_back([&, j] {
              (void)j;
              while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
              for (int64_t i = 0; i < per; ++i)
                w.async->post_message("bench.in" + istr(i % r), se::value_t(now_ns()));
            });
        }
        tracker t(src.size());
        step_kinds kinds;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        for (std::size_t i = 0; i < src.size(); ++i) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.on_complete = t.hook(i);
          t.submit_ns[i] = now_ns();
          t.pid[i] = w.submit(src[i], opts);
        }
        go.store(true, std::memory_order_release);
        drive_cfg d = driver_of(pc);
        d.sleepers = true; // receivers parked while the posters fill the ingress
        const std::string why =
            drive(w, d, [&] { return t.all_done(); }, [&] { sweep(w, t, true, false, kinds); });
        m.end();
        for (auto &th : posters)
          if (th.joinable())
            th.join();
        o.steps_total = w.total_steps() - steps0;
        if (!why.empty())
          o.fail(why + ": " + first_failure(w, t));
        for (std::size_t i = 0; i < src.size(); ++i)
          if (t.finish_ns[i] && se::to_string(t.result[i]) != expect[i])
            o.fail("receiver " + istr(int64_t(i)) + " returned " + se::to_string(t.result[i]));
        o.iterations = nt * per;
        o.extra.d("messages_per_s", double(nt * per) * 1e9 / double(m.wall()))
            .raw("post_to_receive_ns", percentiles(lat).str());
      });
    };
    all.push_back(std::move(sc));
  }

  // I. native.*: the cost of one call of a kind, over the same loop without it.
  struct native_kind {
    const char *name, *what;
    sizes_t sizes, smoke;
  };
  for (const native_kind &nk : std::initializer_list<native_kind>{
           {"plain", "a registered native, (bench-inc i)", {{"n", {"20000"}}}, {{"n", {"300"}}}},
           {"apply",
            "apply of a native, (apply bench-inc (list i)), the list included",
            {{"n", {"20000"}}},
            {{"n", {"300"}}}},
           {"state_get",
            "state-get of a tree node `depth` levels down, under the chroot bench.doc "
            "(chroot=1) or not",
            {{"n", {"20000"}}, {"depth", {"1", "4", "8"}}, {"chroot", {"0", "1"}}},
            {{"n", {"300"}}, {"depth", {"1", "4"}}, {"chroot", {"0", "1"}}}},
           {"state_set",
            "state-set of a tree node `depth` levels down (watch root set), under the chroot "
            "bench.doc (chroot=1) or not",
            {{"n", {"20000"}}, {"depth", {"1", "4", "8"}}, {"chroot", {"0", "1"}}},
            {{"n", {"300"}}, {"depth", {"1", "4"}}, {"chroot", {"0", "1"}}}},
           {"state_delete",
            "state-set then state-delete of a node, with `nodes` other nodes under the root "
            "(state-delete unlinks its one node, whatever else the tree holds)",
            {{"n", {"2000"}}, {"nodes", {"100", "10000"}}},
            {{"n", {"100"}}, {"nodes", {"100"}}}},
           {"state_data_set",
            "state-data-set of an 8-element list made in the call, the list included "
            "(extra.data_nodes_per_call: the deep-data nodes charged a call, the isolating copy's "
            "among them)",
            {{"n", {"20000"}}},
            {{"n", {"300"}}}},
           {"msg_send",
            "msg-send with no receiver (queued, then dropped past max_pending_messages)",
            {{"n", {"20000"}}},
            {{"n", {"300"}}}},
           {"state_atomic",
            "an update of a tree node `depth` levels down, by `op`: set (state-set P (+ i 1)), "
            "incr (state-incr P) or cas (state-cas P i (+ i 1)), the node starting at 0 (the "
            "gate of docs/STATE_EXEC_LOCKS.md 11.2: incr and cas at most 1.1x set)",
            {{"n", {"20000"}}, {"depth", {"1", "4"}}, {"op", {"set", "incr", "cas"}}},
            {{"n", {"300"}}, {"depth", {"1", "4"}}, {"op", {"set", "incr", "cas"}}}}}) {
    scenario sc;
    sc.name = std::string("native.") + nk.name;
    sc.what = std::string("per-call cost of ") + nk.what +
              ": the loop with the call against the loop without it, `rounds` of each "
              "alternated in every rep (the fastest of each kept)";
    sc.executors = both_sched;
    sc.sizes = nk.sizes;
    sc.smoke = nk.smoke;
    sc.sizes.push_back({"rounds", {"3"}});
    sc.smoke.push_back({"rounds", {"1"}});
    sc.sizes.push_back({"driver", {"spin"}});
    sc.smoke.push_back({"driver", {"spin"}});
    sc.async_only = {"driver"};
    const std::string kind = nk.name;
    sc.run = [kind](point_ctx &pc) {
      const int64_t n = pc.i("n"), rounds = std::max<int64_t>(1, pc.i("rounds"));
      std::string path = "bench";
      for (int64_t d = 1; d < pc.i("depth", 1); ++d)
        path += ".d" + istr(d);
      std::string call;
      if (kind == "plain")
        call = "(bench-inc i)";
      else if (kind == "apply")
        call = "(apply bench-inc (list i))";
      else if (kind == "state_get")
        call = "(state-get \"" + path + "\")";
      else if (kind == "state_set")
        call = "(state-set \"" + path + "\" i)";
      else if (kind == "state_delete")
        call = "(state-set \"bench.k\" i) (state-delete \"bench.k\")";
      else if (kind == "state_data_set")
        call = "(state-data-set \"bench.data\" (list i 1 2 3 4 5 6 7))";
      else if (kind == "state_atomic" && pc.s("op") == "incr")
        call = "(state-incr \"" + path + "\")";
      else if (kind == "state_atomic" && pc.s("op") == "cas")
        call = "(state-cas \"" + path + "\" i (+ i 1))"; // succeeds every time: the node is i
      else if (kind == "state_atomic")
        call = "(state-set \"" + path + "\" (+ i 1))";
      else
        call = "(msg-send \"bench.sink\" \"x\")";
      const se::value_t with = se::parse(loop_src(n, "", call, "i"));
      const se::value_t without = se::parse(loop_src(n, "", "", "i"));
      // chroot=1: each world's intrinsics are chrooted at bench.doc (as lock.uncontended's are),
      // where the node is.
      const bool chroot = pc.i("chroot", 0) != 0;
      const auto make_world = [&pc, chroot](cvc::app *a) {
        auto w = std::make_unique<world>(pc.executor, a);
        if (chroot)
          se::apply_chroot(w->ictx, *w->tree, "bench.doc");
        return w;
      };
      auto app = make_app();
      cvc::state &root = cvc::state::instance(*app);
      root(chroot ? "bench.doc." + path : path).value("7");
      for (int64_t j = 0; j < pc.i("nodes", 0); ++j)
        root("pop" + istr(j)).value("1");
      // The deep-data nodes a run's process was charged (state-data-set's copy).
      const auto data_nodes = [](world &w, int pid) -> uint64_t {
        const auto info = w.info(pid);
        return info ? info->data_nodes : 0;
      };
      pc.reps([&](meter &m, rep_out &o) {
        int64_t best_base = INT64_MAX, best_with = INT64_MAX;
        uint64_t base_steps = 0, with_steps = 0, base_nodes = 0, with_nodes = 0;
        for (int64_t r = 0; r < rounds && o.ok; ++r) {
          {
            const auto w = make_world(app.get());
            meter bm;
            rep_out bo;
            const int pid = run_single(*w, pc, bm, bo, without, istr(n));
            if (!bo.ok)
              o.fail("baseline loop: " + bo.error);
            if (bm.wall() < best_base) {
              best_base = bm.wall();
              base_steps = bo.steps_total.value_or(0);
              base_nodes = data_nodes(*w, pid);
            }
          }
          if (kind == "state_atomic")
            root(path).value("0"); // each op takes the node from 0 to n
          const auto wp = make_world(app.get());
          world &w = *wp;
          meter wm;
          wm.want_heap = m.want_heap;
          rep_out wo;
          const int pid = run_single(w, pc, wm, wo, with, istr(n));
          if (!wo.ok)
            o.fail(wo.error);
          if (kind == "state_atomic" && root(path).value() != istr(n))
            o.fail("the node ended at " + root(path).value() + ", not " + istr(n));
          if (wm.wall() < best_with) {
            best_with = wm.wall();
            with_steps = wo.steps_total.value_or(0);
            with_nodes = data_nodes(w, pid);
            m = wm; // the record is the fastest run with the call
            o.steps_total = wo.steps_total;
            o.kinds = wo.kinds;
          }
        }
        o.iterations = n;
        if (!o.ok || !base_steps)
          return;
        const double ns_per_call = double(best_with - best_base) / double(n);
        const double steps_per_call = double(with_steps - base_steps) / double(n);
        const double base_ns_per_step = double(best_base) / double(base_steps);
        o.extra.i("baseline_wall_ns", best_base)
            .i("baseline_steps", int64_t(base_steps))
            .d("steps_per_call", steps_per_call)
            .d("ns_per_call", ns_per_call)
            .d("native_ns_per_call", ns_per_call - steps_per_call * base_ns_per_step)
            .i("rounds", rounds);
        if (kind == "state_data_set")
          o.extra.d("data_nodes_per_call", (double(with_nodes) - double(base_nodes)) / double(n));
      });
    };
    all.push_back(std::move(sc));
  }

  // J. footprint.*: memory per idle process, per closure, per environment.
  {
    scenario sc;
    sc.name = "footprint.idle_process";
    sc.what = "n processes parked on msg-recv: memory per idle process (heap, working set and "
              "private deltas / n)";
    sc.executors = both_sched;
    // Parking n processes costs the sync scheduler O(n^2) steps' worth of scans (n=10000: ~20 s
    // a rep), and the per-process figure is flat by n=1000.
    sc.sizes = {{"n", {"1000", "3000"}}};
    sc.smoke = {{"n", {"100"}}};
    sc.want_heap = true;
    sc.run = [](point_ctx &pc) {
      const int64_t n = pc.i("n");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        m.begin();
        for (int64_t i = 0; i < n; ++i) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          // A top-level call can't park (nothing receives its value), so it is wrapped.
          w.submit(parked_on_never(i), opts);
        }
        const std::string why = wait_parked(w, n, pc.cfg.timeout);
        m.end();
        if (!why.empty()) {
          std::string detail = why;
          for (const auto &info : w.base().list_processes())
            if (se::is_finished(info.status)) {
              detail += "; pid " + istr(info.pid) + " " + info.exit_error.value_or("");
              break;
            }
          o.fail(detail);
        }
        o.programs = n;
        o.steps_total = w.total_steps();
        if (m.a.mem.has_heap)
          o.extra.d("heap_bytes_per_process",
                    double(int64_t(m.b.mem.heap) - int64_t(m.a.mem.heap)) / double(n));
        o.extra.d("working_set_bytes_per_process",
                  (double(m.b.mem.ws) - double(m.a.mem.ws)) / double(n));
        if (m.b.mem.has_priv)
          o.extra.d("private_bytes_per_process",
                    (double(m.b.mem.priv) - double(m.a.mem.priv)) / double(n));
      });
    };
    all.push_back(std::move(sc));
  }
  struct footprint_kind {
    const char *name, *what, *setup, *item;
  };
  for (const footprint_kind &fk : std::initializer_list<footprint_kind>{
           {"closure", "n closures sharing one environment, kept in a list", "", "(lambda (x) x)"},
           {"closure_forms",
            "n closures of a two-form body sharing one environment, kept in a list", "",
            "(lambda (x) (+ x 1) x)"},
           {"environment",
            "n closures each over an environment of its own (a call's), kept in a list",
            "(set mk (lambda (x) (lambda () x))) ", "(mk i)"}}) {
    scenario sc;
    sc.name = std::string("footprint.") + fk.name;
    sc.what = std::string("memory per item: ") + fk.what;
    sc.executors = {"stackless"};
    sc.sizes = {{"n", {"100000"}}};
    sc.smoke = {{"n", {"1000"}}};
    sc.want_heap = true;
    const std::string setup = fk.setup, item = fk.item;
    sc.run = [setup, item](point_ctx &pc) {
      const int64_t n = pc.i("n");
      auto env = se::builtins::make_default_environment();
      const se::value_t ast =
          se::parse(loop_src(n, setup + "(set l (list))", "(append l " + item + ")", "(length l)"));
      pc.reps([&](meter &m, rep_out &o) {
        se::stackless_evaluator ev(env);
        m.begin();
        se::evaluator_state st = ev.create_state(ast);
        while (!ev.step(st)) {
        }
        m.end(); // the list is still alive in st's environment
        o.steps_total = st.stats.get_step_count();
        o.iterations = n;
        check_result(o, st.result, istr(n));
        if (m.a.mem.has_heap)
          o.extra.d("heap_bytes_per_item",
                    double(int64_t(m.b.mem.heap) - int64_t(m.a.mem.heap)) / double(n));
        if (m.b.mem.has_priv)
          o.extra.d("private_bytes_per_item",
                    (double(m.b.mem.priv) - double(m.a.mem.priv)) / double(n));
      });
    };
    all.push_back(std::move(sc));
  }

  // K. limits.*: the arithmetic loop with each resource guard armed (and never reached).
  struct limit_kind {
    const char *name, *what;
    std::vector<std::string> executors;
    sizes_t sizes, smoke;
  };
  for (const limit_kind &lk : std::initializer_list<limit_kind>{
           {"none", "no limits", {"sync", "async"}, {{"n", {"40000"}}}, {{"n", {"300"}}}},
           {"max_time",
            "max_time = 1e6 s (a deadline guard and clock reads every step; never past half the "
            "budget)",
            {"sync", "async"},
            {{"n", {"40000"}}},
            {{"n", {"300"}}}},
           {"max_time_ariadne",
            "max_time = 0.1 s, Ariadne's action default, on a loop sized to run ~70 ms, so its "
            "second half runs past the budget's midpoint (two thread-CPU reads more per step); "
            "it must still finish",
            {"sync", "async"},
            {{"n", {"8000"}}},
            // A Debug build runs the loop ~50 times slower: 300 iterations take ~150 ms on the
            // async scheduler there, past the budget, and the process is killed. The smoke run
            // only checks that the scenario works.
            {{"n", {"30"}}}},
           {"max_memory",
            "max_memory = 1 GiB (alloc guard, heap accounting)",
            {"sync", "async"},
            {{"n", {"40000"}}},
            {{"n", {"300"}}}},
           {"max_steps",
            "max_steps = 2^62",
            {"sync", "async"},
            {{"n", {"40000"}}},
            {{"n", {"300"}}}},
           // Only the async scheduler applies max_step_time (async_scheduler.cpp); the sync one
           // ignores it, so a sync point would measure limits.none again.
           {"max_step_time",
            "max_step_time = 1e6 s (a per-step deadline)",
            {"async"},
            {{"n", {"40000"}}},
            {{"n", {"300"}}}},
           // An Ariadne action's process (threaded execution's Stage S): all three of the limits
           // Ariadne arms (arm_ariadne_limits), so every step pays a step-cap test, the deadline
           // guard, and the memory tracker's lookups for the alloc guard and the heap accounting.
           // Its loop must finish under them: 27 steps an iteration and 20 more
           // (state_exec_bench_gates.cmake) keep n 150 at 4070 steps, under the 5000-step cap and
           // far short of max_time's midpoint; n above 184 is killed at the cap.
           {"ariadne",
            "Ariadne's action limits, max_steps 5000, max_time 0.1 s and max_memory 4 MiB, on a "
            "loop sized to finish under them (n 150: 4070 steps)",
            {"sync", "async"},
            {{"n", {"150"}}},
            // ~0.5 ms an iteration in a Debug build (max_time_ariadne's note): 30 stay well
            // under the time limit there.
            {{"n", {"30"}}}}}) {
    scenario sc;
    sc.name = std::string("limits.") + lk.name;
    sc.what = std::string("the arith_loop process with ") + lk.what;
    sc.executors = lk.executors;
    sc.sizes = lk.sizes;
    sc.smoke = lk.smoke;
    sc.sizes.push_back({"driver", {"spin"}});
    sc.smoke.push_back({"driver", {"spin"}});
    sc.async_only = {"driver"};
    // slice_steps (Stage S): limits.max_step_time keeps one step a pick at any value (S2-Q12), and
    // limits.ariadne is an Ariadne action's shape. Swept, not run by default.
    add_slice_steps(sc, {"1"}, {"1", "256"});
    const std::string limit = lk.name;
    sc.run = [limit](point_ctx &pc) {
      const int64_t n = pc.i("n");
      const se::value_t ast = se::parse(loop_src(n, "(set s 0)", "(set s (+ s i))", "s"));
      const std::string expect = istr(n * (n - 1) / 2);
      const int64_t slice = slice_of(pc);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        apply_slice(w, slice);
        o.iterations = n;
        run_single(w, pc, m, o, ast, expect, [&](se::execute_options &opts) {
          if (limit == "max_time")
            opts.max_time = 1e6;
          else if (limit == "max_time_ariadne")
            opts.max_time = 0.1;
          else if (limit == "max_memory")
            opts.max_memory = uint64_t(1) << 30;
          else if (limit == "max_steps")
            opts.max_steps = uint64_t(1) << 62;
          else if (limit == "max_step_time")
            opts.max_step_time = 1e6;
          else if (limit == "ariadne")
            arm_ariadne_limits(opts);
        });
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "limits.max_memory_bigheap";
    sc.what = "the arith_loop process holding a list of b items, with mem=none, mem=1g "
              "(max_memory 1 GiB) or mem=near (max_memory = what it measures to x 2, so the "
              "heap is re-measured near the budget): the heap measurement's price on a real heap";
    sc.executors = both_sched;
    sc.sizes = {{"b", {"100000"}}, {"n", {"40000"}}, {"mem", {"none", "1g", "near"}}};
    sc.smoke = {{"b", {"1000"}}, {"n", {"300"}}, {"mem", {"none", "1g", "near"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t b = pc.i("b"), n = pc.i("n");
      const se::value_t ast = se::parse(loop_src(
          n, "(set big (collect (range " + istr(b) + "))) (set s 0)", "(set s (+ s i))", "s"));
      const std::string expect = istr(n * (n - 1) / 2);
      const std::string mem = pc.s("mem");
      auto app = make_app();
      uint64_t near_budget = 0;
      if (mem == "near") {
        // What the process's heap measures to, unlimited, from one run outside the reps.
        world w(pc.executor, app.get());
        meter cm;
        rep_out co;
        const int pid = run_single(w, pc, cm, co, ast, expect, [](se::execute_options &o) {
          o.max_memory = uint64_t(1) << 40;
        });
        if (auto info = w.info(pid))
          near_budget = static_cast<uint64_t>(
              double(std::max({info->heap_memory, info->peak_memory, info->current_memory})) * 2);
      }
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get());
        o.iterations = n;
        if (mem == "near" && !near_budget) {
          o.fail("couldn't measure the process's heap for mem=near");
          return;
        }
        const int pid = run_single(w, pc, m, o, ast, expect, [&](se::execute_options &opts) {
          if (mem == "1g")
            opts.max_memory = uint64_t(1) << 30;
          else if (mem == "near")
            opts.max_memory = near_budget;
        });
        if (auto info = w.info(pid))
          o.extra.i("heap_measurements", int64_t(info->heap_measurements))
              .i("heap_memory", int64_t(info->heap_memory))
              .i("max_memory", int64_t(info->max_memory));
      });
    };
    all.push_back(std::move(sc));
  }

  // data.*: deep data: copies, equality, printing, releasing.
  struct data_kind {
    const char *name, *what;
    std::string (*src)(int64_t n);
    const char *big; // the larger n
  };
  for (const data_kind &dk : std::initializer_list<data_kind>{
           {"copy_equal", "(collect (range n)), a slice copy of it, then (= l m)",
            [](int64_t n) {
              return "(begin (set l (collect (range " + istr(n) + "))) (set m (slice l 0 " +
                     istr(n) + ")) (if (= l m) " + istr(n) + " -1))";
            },
            "100000"},
           {"print_floats",
            "(str ...) of a list of n floats (one formatted double each), its length returned",
            [](int64_t n) {
              return "(length (str (collections.map (collect (range " + istr(n) +
                     ")) (lambda (x) (* x 1.5)))))";
            },
            // str caps its result at 64 KiB, which 10000 floats would pass.
            "5000"},
           {"release", "build an n-element nested list, drop it, finish",
            [](int64_t n) {
              return loop_src(n, "(set l (list))", "(append l (list i (list i i)))",
                              "(begin (set l nil) " + istr(n) + ")");
            },
            "100000"}}) {
    scenario sc;
    sc.name = std::string("data.") + dk.name;
    sc.what = std::string("deep data: ") + dk.what +
              "; on the schedulers with deadline=1 a max_time is armed (clock reads per node in "
              "the walks)";
    sc.executors = {"stackless", "sync", "async"};
    sc.sizes = {{"n", {"1000", dk.big}}, {"deadline", {"0", "1"}}, {"driver", {"spin"}}};
    sc.smoke = {{"n", {"1000"}}, {"deadline", {"0", "1"}}, {"driver", {"spin"}}};
    sc.varies_for = {{"deadline", {"sync", "async"}}};
    sc.async_only = {"driver"};
    sc.want_heap = true;
    const auto srcf = dk.src;
    const bool printed = std::string(dk.name) == "print_floats";
    sc.run = [srcf, printed](point_ctx &pc) {
      const int64_t n = pc.i("n");
      const se::value_t ast = se::parse(srcf(n));
      auto env = se::builtins::make_default_environment();
      add_bench_natives(env);
      std::string expect = istr(n);
      if (printed) {
        // The printed length depends on the float format: the stackless evaluator's own
        // answer is the reference every executor must match.
        se::stackless_evaluator ev(env);
        se::evaluator_state st = ev.create_state(ast);
        while (!ev.step(st)) {
        }
        expect = se::to_string(st.result);
      }
      std::unique_ptr<cvc::app> app;
      if (pc.executor != "stackless")
        app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        o.iterations = n;
        if (pc.executor == "stackless") {
          run_stackless(m, o, env, ast, expect);
        } else {
          world w(pc.executor, app.get());
          run_single(w, pc, m, o, ast, expect, [&](se::execute_options &opts) {
            if (pc.i("deadline", 0))
              opts.max_time = 1e6;
          });
        }
        if (printed && o.ok && std::strtoll(expect.c_str(), nullptr, 10) <= n)
          o.fail("printed only " + expect + " characters for " + istr(n) + " floats");
        o.extra.d("ns_per_node", double(m.wall()) / double(n));
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.independent: DSL on several threads at once, nothing shared but the runtime.
  {
    scenario sc;
    sc.name = "mt.independent";
    sc.what = "t threads, each with its own stackless evaluator and default environment, "
              "running a program `runs` times; ast=private parses per thread, ast=shared runs "
              "one parsed AST on every thread: aggregate throughput, speedup over one thread, "
              "and the CPUs' efficiency classes (refcounts, global tables and the allocator "
              "under contention: the before numbers for threaded execution)";
    sc.executors = {"stackless"};
    sc.sizes = {{"t", {"1", "2", "4", "8", "12", "16", "20"}},
                {"prog", {"fib", "exceptions"}},
                {"ast", {"private", "shared"}},
                {"runs", {"5"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"prog", {"fib", "exceptions"}},
                {"ast", {"private", "shared"}},
                {"runs", {"1"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string prog = pc.s("prog");
      if (prog == "fib" || prog == "exceptions")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: prog=%s is not fib or exceptions\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(), prog.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), runs = std::max<int64_t>(1, pc.i("runs"));
      const mt_prog p = mt_program(pc.s("prog"), pc.cfg.smoke);
      const bool shared = pc.s("ast") == "shared";
      const se::value_t shared_ast = se::parse(p.src);
      const se::value_t *ast = shared ? &shared_ast : nullptr;
      pc.reps([&](meter &m, rep_out &o) {
        std::vector<ind_worker> ws;
        const int64_t one = run_independent(1, p, runs, ast, ws, nullptr); // the reference
        if (!ws[0].error.empty())
          o.fail("one thread: " + ws[0].error);
        run_independent(nt, p, runs, ast, ws, &m);
        std::vector<int64_t> per;
        uint64_t allocs = 0;
        int on_low = 0, top = -1;
        for (const auto &w : ws)
          top = std::max(top, w.eff);
        for (const auto &w : ws) {
          if (!w.error.empty())
            o.fail(w.error);
          per.push_back(w.end - w.start);
          allocs += w.allocs;
          if (w.eff >= 0 && w.eff < top)
            ++on_low;
        }
        o.iterations = nt * runs * p.iters;
        o.programs = nt * runs;
        const double wall = double(m.wall());
        o.extra.d("speedup", wall > 0 ? double(nt) * double(one) / wall : 0.0)
            .d("thread_ns_per_iter", double(median_of(per)) / double(runs * p.iters))
            .d("single_thread_ns_per_iter", double(one) / double(runs * p.iters))
            .i("threads_on_lower_efficiency_class", on_low);
        if (bench_alloc::active)
          o.extra.d("allocs_per_iter_all_threads", double(allocs) / double(*o.iterations));
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.multi_exec: a scheduler per thread, each a whole host's (td 6.3, Stage 0).
  {
    scenario sc;
    sc.name = "mt.multi_exec";
    sc.what = "t threads, each pumping an async scheduler of its own (the app tree's intrinsics, a "
              "background-pool host) as pycvc's Exec::run pumps it, all over one app tree, their "
              "watch root: fib 18 or 2000 caught raises `runs` times a thread; extra.speedup over "
              "one such thread and extra.of_ceiling, that over mt.independent's ast=private "
              "speedup, both measured in the same rep (Stage 0's gate: at least 0.9 at t=8); "
              "prog=tree runs chrooted state-get, state-set and state-data-set, a state-watch, "
              "and controls posted to the next thread's scheduler (td 6.3; the sanitizer jobs' "
              "HZ-10)";
    sc.executors = {"async"};
    sc.sizes = {
        {"t", {"1", "2", "4", "8"}}, {"prog", {"fib", "exceptions", "tree"}}, {"runs", {"5"}}};
    sc.smoke = {{"t", {"1", "2"}}, {"prog", {"fib", "exceptions", "tree"}}, {"runs", {"1"}}};
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), runs = std::max<int64_t>(1, pc.i("runs"));
      const std::string prog = pc.s("prog");
      const mt_prog p = mt_program(prog, pc.cfg.smoke);
      const double per_thread = double(runs * p.iters);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        // The ceiling, from this rep: mt.independent's ast=private speedup (tree has none).
        double ceiling = 0.0, independent_one = 0.0;
        if (prog != "tree") {
          std::vector<ind_worker> iw;
          const int64_t one = run_independent(1, p, runs, nullptr, iw, nullptr);
          const int64_t wall = run_independent(nt, p, runs, nullptr, iw, nullptr);
          for (const ind_worker &w : iw)
            if (!w.error.empty())
              o.fail("mt.independent: " + w.error);
          ceiling = wall > 0 ? double(nt) * double(one) / double(wall) : 0.0;
          independent_one = double(one);
        }
        // One thread of this scenario, the reference, then t of them, measured.
        mx_controls ctl_one, ctl;
        std::vector<mx_worker> ref(1);
        const int64_t one =
            run_multi_exec(app.get(), prog, p, runs, pc.cfg.timeout, ref, ctl_one, nullptr);
        if (!ref[0].error.empty())
          o.fail("one thread: " + ref[0].error);
        std::vector<mx_worker> ws(static_cast<std::size_t>(nt));
        run_multi_exec(app.get(), prog, p, runs, pc.cfg.timeout, ws, ctl, &m);
        std::vector<int64_t> per;
        uint64_t steps = 0;
        int on_low = 0, top = -1;
        for (const mx_worker &w : ws)
          top = std::max(top, w.eff);
        for (const mx_worker &w : ws) {
          if (!w.error.empty())
            o.fail(w.error);
          per.push_back(w.end - w.start);
          steps += w.steps;
          if (w.eff >= 0 && w.eff < top)
            ++on_low;
        }
        o.iterations = nt * runs * p.iters;
        o.programs = nt * runs;
        o.steps_total = steps;
        const double wall = double(m.wall());
        const double speedup = wall > 0 ? double(nt) * double(one) / wall : 0.0;
        o.extra.d("speedup", speedup)
            .d("thread_ns_per_iter", double(median_of(per)) / per_thread)
            .d("single_thread_ns_per_iter", double(one) / per_thread)
            .i("threads_on_lower_efficiency_class", on_low);
        if (ceiling > 0)
          o.extra.d("ceiling_speedup", ceiling)
              .d("of_ceiling", speedup / ceiling)
              .d("independent_ns_per_iter", independent_one / per_thread);
        if (prog == "tree") {
          // Recorded, never checked: what the controls did depends on when each was applied.
          int64_t events = 0;
          cvc::state &root = cvc::state::instance(*app);
          for (int64_t j = 0; j < nt; ++j)
            if (cvc::state *e = root.findDescendant("bench.mt.t" + istr(j) + ".events"))
              events += std::strtoll(e->value().c_str(), nullptr, 10);
          o.extra.i("watch_events", events)
              .i("controls_posted", ctl.posted.load())
              .i("controls_done", ctl.done.load())
              .i("controls_applied", ctl.applied.load())
              .i("queries_posted", ctl.queries_posted.load())
              .i("queries_run", ctl.queries_run.load());
        }
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.groups: G groups on the app's exec_pool, fork-join or continuous (td 6.3; threaded Stage 1,
  // and Stage 2a's pump key).
  {
    scenario sc;
    sc.name = "mt.groups";
    sc.what = "G exec_groups on the app's exec_pool, t pumping threads, each running fib 18, 2000 "
              "caught raises or 2000 closure cycles `runs` times, one run at a time, until every "
              "group's last run ends: pump=fork_join (the default) pumps them by pump_all rounds "
              "on t - 1 workers and the caller; pump=continuous attaches them to t workers (none "
              "at t=1: the caller pumps every group in pump_host), the caller driving them by "
              "pump_host and wait_for_work. extra.speedup over one group alone, in the same mode, "
              "and extra.of_ceiling, that over mt.independent's speedup at t, both measured in the "
              "same rep with the pool's CPU placement (Stage 1's gate: at least 0.9 at t=8 for "
              "fib; Stage 2a's the same at pump=continuous), extra.pumps, extra.helper_wakes, "
              "extra.effective_threads, and continuous mode's extra.wakes, timer_wakes, requeues, "
              "parks, empty_wakes, moves and host_pumps. shape=uneven (S2-Q6's evidence, recorded, "
              "never gated): group 0 runs the program at about 11 times its work `runs` times, and "
              "every other group the program itself 11 times as often, so the groups have equal "
              "work in runs of unequal length; its speedup is over the groups' solo runs summed "
              "(td 6.3; the sanitizer jobs)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8", "16"}},        {"groups", {"8", "16"}},
                {"prog", {"fib", "exceptions", "cycle"}}, {"runs", {"5"}},
                {"pump", {"fork_join", "continuous"}},    {"shape", {"even", "uneven"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"groups", {"2"}},
                {"prog", {"fib", "exceptions", "cycle"}},
                {"runs", {"1"}},
                {"pump", {"fork_join", "continuous"}},
                {"shape", {"even", "uneven"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string prog = pc.s("prog"), pump = pc.s("pump", "fork_join");
      const std::string shape = pc.s("shape", "even");
      std::string why;
      if (prog != "fib" && prog != "exceptions" && prog != "cycle")
        why = "prog=" + prog + " is not fib, exceptions or cycle";
      else if (pump != "fork_join" && pump != "continuous")
        why = "pump=" + pump + " is not fork_join or continuous";
      else if (shape != "even" && shape != "uneven")
        why = "shape=" + shape + " is not even or uneven";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), ng = std::max<int64_t>(1, pc.i("groups"));
      const int64_t runs = std::max<int64_t>(1, pc.i("runs"));
      const bool continuous = pc.s("pump", "fork_join") == "continuous";
      const bool uneven = pc.s("shape", "even") == "uneven";
      const mt_prog p = mt_program(pc.s("prog"), pc.cfg.smoke);
      const double per_group = double(runs * p.iters);
      // Group k runs asts[k % size], each run checked against expect[k % size], each[k % size]
      // times (a group's execute copies the AST). shape=uneven: group 0 the heavy program.
      const se::value_t ast = se::parse(p.src);
      std::vector<se::value_t> asts{ast};
      std::vector<std::string> expect{p.expect};
      std::vector<int64_t> each{runs};
      const mt_prog heavy = uneven ? mt_program(pc.s("prog"), pc.cfg.smoke, true) : p;
      if (uneven) {
        asts.assign(std::size_t(ng), ast);
        asts[0] = se::parse(heavy.src);
        expect.assign(std::size_t(ng), p.expect);
        expect[0] = heavy.expect;
        each.assign(std::size_t(ng), runs * kHeavyWork);
        each[0] = runs;
      }
      auto app = make_app();
      pool_point pp(*app, pool_workers_for(nt, continuous), pc);
      const group_set groups(*app, ng);
      std::optional<attached_groups> attached; // continuous: for the point, by this thread
      if (continuous)
        attached.emplace(pp.pool, groups.gs);
      const auto drive = [&](const std::vector<se::exec_group *> &gs, std::size_t k, meter *m,
                             groups_out &out) {
        const std::vector<se::value_t> a =
            gs.size() == 1 ? std::vector<se::value_t>{asts[k]} : asts;
        const std::vector<std::string> e =
            gs.size() == 1 ? std::vector<std::string>{expect[k]} : expect;
        const std::vector<int64_t> r = gs.size() == 1 ? std::vector<int64_t>{each[k]} : each;
        return continuous ? run_attached(pp.pool, gs, a, e, r, pc.cfg.timeout, m, out)
                          : run_groups(pp.pool, gs, a, e, r, pc.cfg.timeout, m, out);
      };
      const std::vector<se::exec_group *> first(groups.gs.begin(), groups.gs.begin() + 1);
      const std::vector<se::exec_group *> second(groups.gs.begin() + (ng > 1 ? 1 : 0),
                                                 groups.gs.begin() + (ng > 1 ? 2 : 0));
      const ind_placement place{pp.caller_cpu, continuous && pp.pool.threads() > 0};
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        // The ceiling, from this rep: mt.independent's ast=private speedup at t, its threads
        // placed as the pool's.
        std::vector<ind_worker> iw;
        const int64_t ind_one = run_independent(1, p, runs, nullptr, iw, nullptr, &place);
        const int64_t ind_wall = run_independent(nt, p, runs, nullptr, iw, nullptr, &place);
        for (const ind_worker &w : iw)
          if (!w.error.empty())
            o.fail("mt.independent: " + w.error);
        const double ceiling = ind_wall > 0 ? double(nt) * double(ind_one) / double(ind_wall) : 0.0;
        // One group alone (fork-join: the caller pumps it), the reference; shape=uneven also a
        // light one alone. Then all of them, measured.
        groups_out ref, out;
        const int64_t one = drive(first, 0, nullptr, ref);
        if (!ref.error.empty())
          o.fail("one group: " + ref.error);
        double serial = double(ng) * double(one); // the groups' solo runs, summed
        int64_t one_light = 0;
        if (uneven && !second.empty()) {
          groups_out light;
          one_light = drive(second, 1, nullptr, light);
          if (!light.error.empty())
            o.fail("one light group: " + light.error);
          serial = double(one) + double(ng - 1) * double(one_light);
        }
        const cvc::pool_stats s0 = pp.pool.stats();
        drive(groups.gs, 0, &m, out);
        const cvc::pool_stats s1 = pp.pool.stats();
        if (!out.error.empty())
          o.fail(out.error);
        o.iterations = uneven ? runs * heavy.iters + (ng - 1) * runs * kHeavyWork * p.iters
                              : ng * runs * p.iters;
        o.programs = uneven ? runs + (ng - 1) * runs * kHeavyWork : ng * runs;
        o.steps_total = out.steps;
        const double wall = double(m.wall());
        const double speedup = wall > 0 ? serial / wall : 0.0;
        o.extra.d("speedup", speedup)
            .d("ceiling_speedup", ceiling)
            .d("of_ceiling", ceiling > 0 ? speedup / ceiling : 0.0)
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("skipped", int64_t(s1.skipped - s0.skipped))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds))
            .d("single_group_ns_per_iter",
               uneven && !second.empty() ? double(one_light) / double(runs * kHeavyWork * p.iters)
                                         : double(one) / per_group)
            .d("independent_ns_per_iter", double(ind_one) / per_group)
            .i("caller_cpu", pp.caller_cpu);
        if (uneven)
          o.extra.d("heavy_group_ns_per_iter", double(one) / double(runs * heavy.iters));
        if (continuous) {
          stage2_extras(o.extra, s0, s1);
          o.extra.i("idle_waits", int64_t(out.idle_waits));
        }
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.groups.async: async kernels from G groups, completion latency and calls per second, in
  // both pump modes (td 6.3, threaded Stage 2a).
  {
    scenario sc;
    sc.name = "mt.groups.async";
    sc.what = "G exec_groups on the app's exec_pool (t as mt.groups'), each running one program "
              "of `calls` async calls in turn, (bench-lat (bench-async i)): the kernel spins 20 us "
              "(kernel=spin; background_cpu once the kernel pools split) or blocks 1 ms "
              "(kernel=sleep, an io call: the background pool) and returns when it ended, and "
              "bench-lat takes the time since. pump=fork_join drives pump_all rounds and, with "
              "nothing to pump, waits for a post on a notifier every group's scheduler calls (as "
              "pycvc's ExecPool.run_all waits for its batch, S2-Q6); pump=continuous attaches the "
              "groups and drives them by pump_host and wait_for_work. extra.lat_p50_ns and "
              "extra.lat_p99_ns, a call's completion latency from its kernel's end to its "
              "process running on (latency_ns has every percentile), extra.calls_per_s, and the "
              "pool's counters (td 6.3; S2.md section 6, recorded)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8"}},
                {"groups", {"8"}},
                {"kernel", {"spin", "sleep"}},
                {"calls", {"200"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"groups", {"2"}},
                {"kernel", {"spin"}},
                {"calls", {"5"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string kernel = pc.s("kernel"), pump = pc.s("pump", "fork_join");
      std::string why;
      if (kernel != "spin" && kernel != "sleep")
        why = "kernel=" + kernel + " is not spin or sleep";
      else if (pump != "fork_join" && pump != "continuous")
        why = "pump=" + pump + " is not fork_join or continuous";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), ng = std::max<int64_t>(1, pc.i("groups"));
      const int64_t calls = std::max<int64_t>(1, pc.i("calls"));
      const bool continuous = pc.s("pump", "fork_join") == "continuous";
      const bool blocks = pc.s("kernel") == "sleep";
      auto app = make_app();
      pool_point pp(*app, pool_workers_for(nt, continuous), pc);
      // Group k's latencies, appended by its pumps (under its token, on whichever thread pumps
      // it) and read once its program has ended. Declared before the groups, which use them.
      std::vector<std::vector<int64_t>> lat(static_cast<std::size_t>(ng));
      std::vector<se::environment_ptr> envs;
      const group_set groups(*app, ng, [&](int64_t) {
        envs.push_back(se::environment::extend(se::frozen_builtins(*app)));
        return envs.back();
      });
      // The natives, in each group's own base, on its own host (each group's kernels post to it).
      se::async_options ao;
      ao.io = blocks;
      for (std::size_t k = 0; k < std::size_t(ng); ++k) {
        se::register_async_fn(
            envs[k], groups.gs[k]->host(), "bench-async",
            [blocks](std::span<const se::value_t>) -> se::async_kernel {
              return [blocks](se::async_call &) -> se::value_t {
                if (blocks)
                  block_1ms();
                else
                  spin_for_ns(20000);
                return se::value_t(now_ns());
              };
            },
            ao);
        se::builtins::register_fn(envs[k], "bench-lat",
                                  [log = &lat[k]](std::span<const se::value_t> a) -> se::value_t {
                                    log->push_back(now_ns() - int_arg(a, 0, 0));
                                    return se::value_t(int64_t(0));
                                  });
      }
      const std::vector<se::value_t> asts{
          se::parse(loop_src(calls, "", "(bench-lat (bench-async i))", "i"))};
      const std::vector<std::string> expect{istr(calls)};
      std::optional<attached_groups> attached;
      std::optional<batch_notifier> batch;
      if (continuous)
        attached.emplace(pp.pool, groups.gs);
      else
        batch.emplace(groups.gs);
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false;
        m.app = app.get(); // the kernel pools' counts (background_cpu's size apart)
        for (std::vector<int64_t> &v : lat) {
          v.clear();
          v.reserve(std::size_t(calls));
        }
        groups_out out;
        const cvc::pool_stats s0 = pp.pool.stats();
        if (continuous)
          run_attached(pp.pool, groups.gs, asts, expect, {1}, pc.cfg.timeout, &m, out);
        else
          run_groups(pp.pool, groups.gs, asts, expect, {1}, pc.cfg.timeout, &m, out, &batch->idle);
        const cvc::pool_stats s1 = pp.pool.stats();
        if (!out.error.empty())
          o.fail(out.error);
        std::vector<int64_t> all_lat;
        for (const std::vector<int64_t> &v : lat)
          all_lat.insert(all_lat.end(), v.begin(), v.end());
        if (o.ok && int64_t(all_lat.size()) != ng * calls)
          o.fail("timed " + istr(int64_t(all_lat.size())) + " calls, not " + istr(ng * calls));
        std::sort(all_lat.begin(), all_lat.end());
        o.programs = ng;
        o.async_calls = ng * calls;
        o.steps_total = out.steps;
        const double wall = double(m.wall());
        o.extra.d("calls_per_s", wall > 0 ? double(ng * calls) * 1e9 / wall : 0.0)
            .i("lat_p50_ns", all_lat.empty() ? 0 : pct_at(all_lat, 0.50))
            .i("lat_p99_ns", all_lat.empty() ? 0 : pct_at(all_lat, 0.99))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds))
            .i("idle_waits", int64_t(out.idle_waits));
        if (continuous)
          stage2_extras(o.extra, s0, s1);
        o.latency_ns = std::move(all_lat);
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.groups.move: what a group's move to another thread costs in continuous mode (td 6.3,
  // threaded Stage 2a).
  {
    scenario sc;
    sc.name = "mt.groups.move";
    sc.what =
        "G exec_groups attached in turn to two pools of t workers built alike but for "
        "pool_options::force_move (on: every pump on another thread than the group's last), "
        "each group running prog `runs` times in pumps of `steps` steps, both pools in each "
        "rep, twice each, in the order off, on, on, off: extra.ns_per_move, the time force_move "
        "added over the moves it added (the pools' stats().moves; extra.moves), with each "
        "pool's time, moves and pumps, summed. Stage 2a's gate: at most 5000 ns, judged where "
        "extra.moves is above 0 (td 6.3). heap=0 is those points; heap above 0 (Stage 3's S3c, "
        "recorded) moves a process instead: one movable process holding `heap` list nodes, "
        "moved back and forth between the two groups of a spawn set by pool.move (each move "
        "its source's drain: the walk of its heap, its detach and post, the adopt before it), "
        "about 2 * 10^6 nodes' worth of moves a rep (from 20 to 2000): "
        "extra.ns_per_process_move (the moves' time over the moves done), extra.process_moves "
        "(the groups' move_counters()), extra.heap_nodes. It uses no other key, so it runs at "
        "their first values only";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"2", "4", "8"}}, {"groups", {"16"}},
                {"prog", {"fib"}},      {"runs", {"5"}},
                {"steps", {"2000"}},    {"heap", {"0", "100", "10000", "100000"}}};
    sc.smoke = {{"t", {"2"}},    {"groups", {"4"}},  {"prog", {"fib"}},
                {"runs", {"1"}}, {"steps", {"500"}}, {"heap", {"0", "100"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string prog = pc.s("prog");
      std::string why;
      if (prog != "fib" && prog != "exceptions" && prog != "cycle")
        why = "prog=" + prog + " is not fib, exceptions or cycle";
      else if (const std::string heap = pc.s("heap", "0"); !is_integer(heap) || heap[0] == '-')
        why = "heap=" + heap + " is not a node count";
      else if (pc.i("heap", 0) > 0) {
        // A process move uses none of the group points' keys: one point per heap, at their first
        // values in the scenario's sweep.
        for (const auto &[k, vals] : pc.cfg.smoke ? pc.sc.smoke : pc.sc.sizes)
          if (k != "heap" && !vals.empty() && pc.s(k) != vals.front() && why.empty())
            why = "heap=" + pc.s("heap") + " moves a process and uses no " + k + ": it runs at " +
                  k + "=" + vals.front() + " only";
      }
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      if (pc.i("heap", 0) > 0) {
        run_process_moves(pc);
        return;
      }
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), ng = std::max<int64_t>(1, pc.i("groups"));
      const int64_t runs = std::max<int64_t>(1, pc.i("runs"));
      const int64_t steps = std::max<int64_t>(1, pc.i("steps"));
      const mt_prog p = mt_program(pc.s("prog"), pc.cfg.smoke);
      const std::vector<se::value_t> asts{se::parse(p.src)};
      const std::vector<std::string> expect{p.expect};
      auto app = make_app();
      // Neither pool is the app's, so nothing makes its lock manager shared: the setting does,
      // before the first group, or every group would stay on its attaching thread (S1-Q1).
      cvc::state::instance (*app)("state_exec.locks.threading").value(std::string("shared"));
      const auto build = [&](bool force_move) {
        unpinned_scope u;
        cvc::pool_options o;
        o.threads = static_cast<unsigned>(nt);
        o.pump_steps = static_cast<std::uint64_t>(steps);
        o.force_move = force_move;
        return std::make_unique<cvc::exec_pool>(o);
      };
      const std::unique_ptr<cvc::exec_pool> steady = build(false), mover = build(true);
      pool_point pp(*steady, pc); // the caller's CPU, as mt.groups'
      const group_set groups(*app, ng);
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false;
        // Each pool's runs, summed: [0] force_move off, [1] on.
        struct side {
          int64_t wall = 0, moves = 0, pumps = 0;
          uint64_t steps = 0;
        } sides[2];
        // ABBA (off, on, on, off), so a drift across the rep, or the cost of going first, falls on
        // both pools alike.
        m.begin();
        for (const int which : {0, 1, 1, 0}) {
          cvc::exec_pool &pool = which ? *mover : *steady;
          const attached_groups attached(pool, groups.gs);
          groups_out out;
          const cvc::pool_stats s0 = pool.stats();
          sides[which].wall +=
              run_attached(pool, groups.gs, asts, expect, {runs}, pc.cfg.timeout, nullptr, out);
          const cvc::pool_stats s1 = pool.stats();
          sides[which].moves += int64_t(s1.moves - s0.moves);
          sides[which].pumps += int64_t(s1.pumps - s0.pumps);
          sides[which].steps += out.steps;
          if (!out.error.empty())
            o.fail(out.error);
        }
        m.end();
        const int64_t added = sides[1].moves - sides[0].moves;
        o.iterations = 4 * ng * runs * p.iters;
        o.programs = 4 * ng * runs;
        o.steps_total = sides[0].steps + sides[1].steps;
        o.extra
            .d("ns_per_move",
               added > 0 ? double(sides[1].wall - sides[0].wall) / double(added) : 0.0)
            .i("moves", added)
            .i("moves_off", sides[0].moves)
            .i("moves_on", sides[1].moves)
            .i("pumps_off", sides[0].pumps)
            .i("pumps_on", sides[1].pumps)
            .i("wall_off_ns", sides[0].wall)
            .i("wall_on_ns", sides[1].wall)
            .i("effective_threads", steady->threads());
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.cross_group_msg: messages between groups through the app's router, against the same
  // programs in one group (td 6.3, threaded Stage 2b; S2.md section 6).
  {
    scenario sc;
    sc.name = "mt.cross_group_msg";
    sc.what =
        "msg-send and msg-recv between exec_groups on the app's exec_pool (t, pump and their "
        "drivers as mt.groups'), m rounds of: pattern=pingpong, k pairs of processes trading a "
        "ping and a pong; pattern=fanout, one sender sending to k receivers, each on a key of "
        "its own, and taking their k acks; pattern=broadcast, one send on a key k receivers wait "
        "on, the host starting each round once every receiver waits again. span=cross puts each "
        "process in a group of its own, every key homed at its receiver's group (channel "
        "prefixes: the router is on; a broadcast's receivers wait on the sender's key, so each "
        "copy is a remote delivery); span=one runs the same programs in one group with no "
        "prefix (the router off, RT-1's fast path), so their steps_total must be equal. "
        "extra.ns_per_msg (the region over the timed receipts), extra.wake_p50_ns and "
        "extra.wake_p99_ns (the time from a send to its receiver's step: latency_ns has every "
        "percentile), the router's and the ingress's counters, the pool's. Stage 2b's gate: "
        "wake_p50 under 50 us across groups, one pair's pingpong (td 6.3; the sanitizer jobs)";
    sc.executors = {"async"};
    sc.sizes = {{"pattern", {"pingpong", "fanout", "broadcast"}},
                {"span", {"one", "cross"}},
                {"t", {"1", "2", "4"}},
                {"k", {"1", "2", "4", "8"}},
                {"m", {"200"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.smoke = {{"pattern", {"pingpong", "fanout", "broadcast"}},
                {"span", {"one", "cross"}},
                {"t", {"1", "2"}},
                {"k", {"2"}},
                {"m", {"10"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string pattern = pc.s("pattern"), span = pc.s("span");
      const std::string pump = pc.s("pump", "fork_join");
      std::string why;
      if (pattern != "pingpong" && pattern != "fanout" && pattern != "broadcast")
        why = "pattern=" + pattern + " is not pingpong, fanout or broadcast";
      else if (span != "one" && span != "cross")
        why = "span=" + span + " is not one or cross";
      else if (pump != "fork_join" && pump != "continuous")
        why = "pump=" + pump + " is not fork_join or continuous";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const std::string pattern = pc.s("pattern");
      const bool cross = pc.s("span") == "cross";
      const bool continuous = pc.s("pump", "fork_join") == "continuous";
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), k = std::max<int64_t>(1, pc.i("k"));
      const int64_t mm = std::max<int64_t>(1, pc.i("m"));
      // The programs, each in its group of span=cross, where a group is the home of the keys
      // under its name; span=one runs them all in one group. Every receive is timed.
      std::vector<std::string> names;
      std::vector<std::pair<std::size_t, std::string>> srcs; // (group, program)
      std::vector<std::size_t> receivers;                    // broadcast: its receiving programs
      const std::string p = "bench.cg.";
      const auto q = [](const std::string &key) { return "\"" + key + "\""; };
      int64_t timed = 0; // the timed receipts a rep must have
      if (pattern == "pingpong") {
        for (int64_t j = 0; j < k; ++j) {
          const std::string a = p + "a" + istr(j), b = p + "b" + istr(j);
          const std::string ping = q(b + ".ping"), pong = q(a + ".pong");
          names.push_back(a);
          srcs.push_back(
              {names.size() - 1,
               loop_src(mm, "",
                        "(msg-send " + ping + " (bench-now)) (bench-lat (msg-recv " + pong + "))",
                        "i")});
          names.push_back(b);
          srcs.push_back({names.size() - 1, loop_src(mm, "",
                                                     "(bench-lat (msg-recv " + ping +
                                                         ")) (msg-send " + pong + " (bench-now))",
                                                     "i")});
        }
        timed = 2 * k * mm;
      } else if (pattern == "fanout") {
        names.push_back(p + "s");
        const std::string ack = q(p + "s.ack");
        std::string sends;
        for (int64_t j = 0; j < k; ++j)
          sends += "(msg-send " + q(p + "r" + istr(j) + ".in") + " (bench-now)) ";
        srcs.push_back(
            {0, loop_src(mm, "",
                         sends + "(set a 0) (while (< a " + istr(k) +
                             ") (begin (bench-lat (msg-recv " + ack + ")) (set a (+ a 1))))",
                         "i")});
        for (int64_t j = 0; j < k; ++j) {
          names.push_back(p + "r" + istr(j));
          srcs.push_back(
              {names.size() - 1, loop_src(mm, "",
                                          "(bench-lat (msg-recv " + q(p + "r" + istr(j) + ".in") +
                                              ")) (msg-send " + ack + " (bench-now))",
                                          "i")});
        }
        timed = 2 * k * mm;
      } else {
        // Round i's key is the sender's p.s.bc.<i>, so a receiver's wait names its round.
        names.push_back(p + "s");
        const std::string bc = "(str-concat " + q(p + "s.bc.") + " (str i))";
        srcs.push_back(
            {0,
             loop_src(mm, "", "(msg-recv " + q(p + "s.go") + ") (msg-send " + bc + " (bench-now))",
                      "i")});
        for (int64_t j = 0; j < k; ++j) {
          names.push_back(p + "r" + istr(j));
          receivers.push_back(srcs.size());
          srcs.push_back(
              {names.size() - 1, loop_src(mm, "", "(bench-lat (msg-recv " + bc + "))", "i")});
        }
        timed = k * mm;
      }
      auto app = make_app();
      pool_point pp(*app, pool_workers_for(nt, continuous), pc);
      cg_world w(*app, cross ? names : std::vector<std::string>{"bench.cg"}, cross,
                 pattern == "broadcast" ? k : 0);
      std::vector<cg_prog> progs;
      for (const auto &[g, src] : srcs)
        progs.push_back({cross ? g : 0, se::parse(src), istr(mm)});
      cg_gate gate;
      gate.go_key = p + "s.go";
      gate.receivers = receivers;
      gate.rounds = mm;
      gate.k = k;
      // The router is on across groups and off in one (RT-1); then, across groups, a send must
      // reach its key's home, which S2b.0's stubs do not do.
      se::exec_router &router = app->exec_router();
      std::string setup_error;
      if (router.active() != cross)
        setup_error = cross ? "the router is off though every group registered a prefix"
                            : "the router is on with one group and no prefix (RT-1)";
      else if (cross)
        setup_error = cg_probe(pp.pool, *w.gs[0], *w.gs[1], w.names[1] + ".probe", pc.cfg.timeout);
      std::optional<attached_groups> attached; // continuous: for the point, by this thread
      if (continuous)
        attached.emplace(pp.pool, w.gs);
      // The groups' ingress counters, summed.
      const auto ingress = [&] {
        se::async_scheduler::ingress_stats sum;
        for (se::exec_group *g : w.gs) {
          const se::async_scheduler::ingress_stats s = g->sched().ingress_counters();
          sum.requeued += s.requeued;
          sum.stale_dropped += s.stale_dropped;
          sum.ingress_refused += s.ingress_refused;
          sum.pending_dropped += s.pending_dropped;
        }
        return sum;
      };
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        if (!setup_error.empty()) {
          o.fail(setup_error);
          return;
        }
        for (std::vector<int64_t> &v : w.lat) {
          v.clear();
          v.reserve(std::size_t(timed));
        }
        w.sh->receipts.store(0);
        w.sh->bad.store(0);
        gate.next = 0;
        const se::async_scheduler::ingress_stats i0 = ingress();
        const uint64_t consulted0 = router.consulted();
        groups_out out;
        const cvc::pool_stats s0 = pp.pool.stats();
        run_cg(pp.pool, w, progs, continuous, pattern == "broadcast" ? &gate : nullptr,
               pc.cfg.timeout, &m, out);
        const cvc::pool_stats s1 = pp.pool.stats();
        const uint64_t consulted = router.consulted() - consulted0;
        const se::async_scheduler::ingress_stats i1 = ingress();
        if (!out.error.empty())
          o.fail(out.error);
        std::vector<int64_t> lats;
        for (const std::vector<int64_t> &v : w.lat)
          lats.insert(lats.end(), v.begin(), v.end());
        std::sort(lats.begin(), lats.end());
        if (o.ok && int64_t(lats.size()) != timed)
          o.fail("timed " + istr(int64_t(lats.size())) + " receipts, not " + istr(timed));
        if (o.ok && w.sh->bad.load() > 0)
          o.fail(istr(w.sh->bad.load()) + " receipts carried no send time");
        if (o.ok && !cross && consulted > 0)
          o.fail("RT-1: one group with no prefix consulted the router " + istr(int64_t(consulted)) +
                 " times");
        o.iterations = mm;
        o.programs = int64_t(progs.size());
        o.steps_total = out.steps;
        const double wall = double(m.wall());
        o.extra.d("ns_per_msg", lats.empty() ? 0.0 : wall / double(lats.size()))
            .i("wake_p50_ns", lats.empty() ? 0 : pct_at(lats, 0.50))
            .i("wake_p99_ns", lats.empty() ? 0 : pct_at(lats, 0.99))
            .i("receipts", int64_t(lats.size()))
            .i("groups", int64_t(w.gs.size()))
            .i("router_active", router.active() ? 1 : 0)
            .i("router_consulted", int64_t(consulted))
            .i("requeued", int64_t(i1.requeued - i0.requeued))
            .i("stale_dropped", int64_t(i1.stale_dropped - i0.stale_dropped))
            .i("ingress_refused", int64_t(i1.ingress_refused - i0.ingress_refused))
            .i("pending_dropped", int64_t(i1.pending_dropped - i0.pending_dropped))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds))
            .i("idle_waits", int64_t(out.idle_waits));
        if (pattern == "broadcast")
          o.extra.i("go_posts", gate.next);
        if (continuous)
          stage2_extras(o.extra, s0, s1);
        o.latency_ns = std::move(lats);
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.isolated_spawn: one parent's spawn-isolated children in a spawn set's groups, against an
  // mt.groups-shaped baseline doing their work in the same rep (td 6.3, threaded Stage 3's S3b;
  // S3.md section 6).
  {
    scenario sc;
    sc.name = "mt.isolated_spawn";
    sc.what =
        "one parent in a group of its own spawning k children, each running fib `fib` (18: over "
        "1 ms of CPU) and sending the result to a key homed at the parent's group, whose "
        "msg-recvs take all k: spawn=isolated spawns them with spawn-isolated into a spawn set of "
        "t groups (cvc::spawn_set, drive listed), pumped with the parent's group by pump_all "
        "rounds on the app's exec_pool (t - 1 workers and the caller), each child placed in the "
        "group with the fewest live processes; spawn=plain runs the same parent with spawn, its "
        "children in its own group, so their steps_total must be equal (the CTest pin, at threads "
        "0). Each rep also runs the children's work as k plain processes in one group (the "
        "one-thread run) and spread over t groups (an mt.groups-shaped baseline): extra.speedup "
        "and extra.baseline_speedup over the one-thread run, and extra.of_groups, the first over "
        "the second (S3b's gate: at least 0.8 at t=8, judged where extra.threads_seen, the "
        "distinct threads the children ran on, is at least 2), extra.children_per_group (and its "
        "min and max), extra.child_ns (a child's work on one thread) and the pool's counters. "
        "With no pool threads (t=1, or a build without threads) every group is pumped on the "
        "caller: no parallelism, and the point says so (td 6.3; the sanitizer jobs). Stage 3's "
        "S3c, recorded (S3-Q9's evidence for a rebalancer): shape=uneven makes one child in four "
        "(i % 4 = 0) do 8 times the work (fib `fib` 8 times; the one-thread run and the baseline "
        "run the same total work, so extra.of_groups is the set against an even spread of it), "
        "and force_process_move=on builds the pool with pool_options::force_process_move (its "
        "forced process moves in the set's groups only; no group moves, so the one-thread run and "
        "the baseline are untouched). The trigger moves a group's children on its every 10th "
        "pump, and at the slice the children end within a pump or two: pump_steps=N pumps every "
        "group N steps at a time (the default, slice, is kGroupSlice), so the children live "
        "dozens of pumps and move. A forced point takes pump_steps=N (one at the slice, or at "
        "t=1, a set of one group, would move nothing, and is skipped), and fails when spawn="
        "isolated and no child moved; pump_steps=N with force_process_move=off is its unforced "
        "twin. shape=uneven, force_process_move=on or pump_steps=N adds extra.forced_moves (the "
        "pool's), extra.process_moves (the set's groups' move_counters()) and extra.work_units "
        "(fib runs, all told)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8"}},
                {"k", {"32"}},
                {"fib", {"18"}},
                {"spawn", {"isolated"}},
                {"shape", {"even", "uneven"}},
                {"force_process_move", {"off", "on"}},
                {"pump_steps", {"slice", "20000"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"k", {"4"}},
                {"fib", {"10"}},
                {"spawn", {"isolated"}},
                {"shape", {"even", "uneven"}},
                {"force_process_move", {"off", "on"}},
                {"pump_steps", {"slice", "256"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string spawn = pc.s("spawn", "isolated"), shape = pc.s("shape", "even");
      const std::string force = pc.s("force_process_move", "off");
      const std::string pump = pc.s("pump_steps", "slice");
      std::string why;
      if (spawn != "isolated" && spawn != "plain")
        why = "spawn=" + spawn + " is not isolated or plain";
      else if (shape != "even" && shape != "uneven")
        why = "shape=" + shape + " is not even or uneven";
      else if (force != "off" && force != "on")
        why = "force_process_move=" + force + " is not off or on";
      else if (pump != "slice" && pc.i("pump_steps") < 1)
        why = "pump_steps=" + pump + " is not slice or a step count";
      else if (force == "on" && pump == "slice")
        why = "force_process_move=on needs pump_steps=N: at the slice the children end before "
              "their groups' 10th pumps, so nothing would move";
      else if (force == "on" && pc.i("t") < 2)
        why = "force_process_move=on needs t of 2 or more: a set of one group makes no forced "
              "move";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), k = std::max<int64_t>(1, pc.i("k"));
      const int64_t n = std::max<int64_t>(0, pc.i("fib"));
      const bool isolated = pc.s("spawn", "isolated") == "isolated";
      // S3c: shape=uneven, one child in four doing kUnevenWork times the work;
      // force_process_move=on; pump_steps=N, pumps of N steps (accept took a positive N), the
      // forced points' and their unforced twins'.
      const bool uneven = pc.s("shape", "even") == "uneven";
      const bool forced = pc.s("force_process_move", "off") == "on";
      const bool narrow = pc.s("pump_steps", "slice") != "slice";
      const se::pump_budget budget =
          narrow
              ? se::pump_budget{static_cast<std::uint64_t>(pc.i("pump_steps")), kGroupSlice.seconds}
              : kGroupSlice;
      constexpr int64_t kUnevenWork = 8;
      const int64_t heavy = uneven ? (k + 3) / 4 : 0;      // children i with i % 4 == 0
      const int64_t units = k + (kUnevenWork - 1) * heavy; // fib runs, all told
      const std::string owner = "bench.is", key = "bench.is.p.done";
      const std::string fib_def = "(defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))";
      // A child: its work, sent as text to the parent's key, its thread noted before and after.
      const std::string child = "(begin " + fib_def + " (bench-tid) (msg-send " + dsl_string(key) +
                                " (str (fib " + istr(n) + "))) (bench-tid))";
      // shape=uneven's heavy child: the same work kUnevenWork times, the sum sent.
      const std::string heavy_child =
          "(begin " + fib_def + " (bench-tid) (set r 0) (set j 0) (while (< j " +
          istr(kUnevenWork) + ") (begin (set r (+ r (fib " + istr(n) +
          "))) (set j (+ j 1)))) (msg-send " + dsl_string(key) + " (str r)) (bench-tid))";
      // The parent: k children, then k receipts' payloads, summed. Only the verb differs between
      // the modes.
      const std::string verb = isolated ? "spawn-isolated" : "spawn";
      const std::string spawn_one = "(" + verb + " " + dsl_string(child) + ")";
      const se::value_t parent = se::parse(loop_src(
          k, "",
          uneven ? "(if (= (% i 4) 0) (" + verb + " " + dsl_string(heavy_child) + ") " + spawn_one +
                       ")"
                 : spawn_one,
          loop_src(k, "(set s 0)",
                   "(set s (+ s (int (get-attr (msg-recv " + dsl_string(key) + ") \"payload\"))))",
                   "s")));
      const std::string expect = istr(units * fib(n));
      // The children's work alone, as plain processes: the one-thread run's and the baseline's.
      const std::vector<se::value_t> work{
          se::parse("(begin " + fib_def + " (fib " + istr(n) + "))")};
      const std::vector<std::string> work_expect{istr(fib(n))};
      auto app = make_app();
      // It counts the threads its children ran on: the shared manager, as mt.groups.move sets it
      // (S3.md section 4), at every t.
      cvc::state::instance (*app)("state_exec.locks.threading").value(std::string("shared"));
      pool_point pp(*app, pool_workers_for(nt, false), pc, forced);
      const group_set refs(*app, nt); // the baseline's; the first alone is the one-thread run
      is_world w(*app, "bench.is.p");
      std::optional<cvc::spawn_set> set; // after the parent's group: goes first
      std::vector<se::exec_group *> round{w.group.get()};
      if (isolated) {
        cvc::spawn_set::options so;
        so.groups = static_cast<int>(nt);
        so.how = cvc::spawn_set::drive::listed;
        set.emplace(*app, owner, std::move(so));
        for (se::exec_group *g : set->groups())
          round.push_back(g);
      }
      const std::vector<se::exec_group *> one_g(refs.gs.begin(), refs.gs.begin() + 1);
      // The baseline: group j runs the work units / t times, once more for j < units % t; with
      // fewer units than groups, the first `units` groups once each (units = k but for
      // shape=uneven).
      const std::vector<se::exec_group *> base_gs(refs.gs.begin(),
                                                  refs.gs.begin() + std::min(nt, units));
      std::vector<int64_t> base_runs;
      for (int64_t j = 0; j < int64_t(base_gs.size()); ++j)
        base_runs.push_back(units / nt + (j < units % nt ? 1 : 0));
      if (pp.pool.threads() == 0)
        std::printf("  %-28s %-9s %-34s note: no pool threads (t=1, or a build without "
                    "threads): every group is pumped on the caller, so no parallelism\n",
                    pc.sc.name.c_str(), pc.executor.c_str(), params_text(pc.params).c_str());
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        // The one-thread run and the baseline, from this rep. Then the parent and its children,
        // measured.
        groups_out ref, base, out;
        const int64_t one =
            run_groups(pp.pool, one_g, work, work_expect, {units}, pc.cfg.timeout, nullptr, ref);
        if (!ref.error.empty())
          o.fail("the one-thread run: " + ref.error);
        const int64_t base_wall = run_groups(pp.pool, base_gs, work, work_expect, base_runs,
                                             pc.cfg.timeout, nullptr, base);
        if (!base.error.empty())
          o.fail("the baseline: " + base.error);
        w.seen->clear();
        std::vector<int64_t> children;
        // The set's groups' process moves (S3c), summed.
        const auto set_moves = [&] {
          std::pair<uint64_t, uint64_t> sum{0, 0}; // moves, refused
          for (std::size_t g = 1; set && g < round.size(); ++g) {
            const se::async_scheduler::move_stats c = round[g]->sched().move_counters();
            sum.first += c.moves;
            sum.second += c.moves_refused;
          }
          return sum;
        };
        const std::pair<uint64_t, uint64_t> moves0 = set_moves();
        const cvc::pool_stats s0 = pp.pool.stats();
        run_isolated(pp.pool, w, round, parent, owner, expect, pc.cfg.timeout, &m, out, children,
                     budget);
        const cvc::pool_stats s1 = pp.pool.stats();
        const std::pair<uint64_t, uint64_t> moves1 = set_moves();
        if (!out.error.empty())
          o.fail(out.error);
        // A forced point whose children moved nothing measured no move (accept left only t of 2
        // or more and pump_steps=N to it). The counter of a group's pumps carries across reps, so
        // a rep's moves may differ from the next one's by a trigger a group.
        if (o.ok && forced && isolated && moves1.first == moves0.first)
          o.fail("force_process_move=on: no child moved (" +
                 istr(int64_t(s1.forced_moves - s0.forced_moves)) + " forced moves posted, " +
                 istr(int64_t(out.rounds)) + " rounds of " + istr(int64_t(budget.steps)) +
                 " steps)");
        // The groups the children ran in: the set's (isolated), the parent's (plain).
        const std::vector<int64_t> per(children.begin() + (isolated ? 1 : 0),
                                       isolated ? children.end() : children.begin() + 1);
        int64_t ran = 0;
        for (const int64_t c : per)
          ran += c;
        if (o.ok && isolated && children[0] > 0)
          o.fail("spawn-isolated ran " + istr(children[0]) +
                 " children in the parent's group (its fallback: no spawn set for the owner)");
        else if (o.ok && ran != k)
          o.fail(istr(ran) + " children ran, not " + istr(k));
        o.iterations = units * (2 * fib(n + 1) - 1); // fib's calls
        o.programs = k + 1;
        o.steps_total = out.steps;
        const double wall = double(m.wall());
        const double speedup = wall > 0 ? double(one) / wall : 0.0;
        const double base_speedup = base_wall > 0 ? double(one) / double(base_wall) : 0.0;
        o.extra.d("speedup", speedup)
            .d("baseline_speedup", base_speedup)
            .d("of_groups", base_speedup > 0 ? speedup / base_speedup : 0.0)
            .i("threads_seen", w.seen->count())
            .raw("children_per_group", json_ints(per))
            .i("children_min", per.empty() ? 0 : *std::min_element(per.begin(), per.end()))
            .i("children_max", per.empty() ? 0 : *std::max_element(per.begin(), per.end()))
            .d("child_ns", double(one) / double(units))
            .i("one_thread_ns", one)
            .i("baseline_ns", base_wall)
            .i("set_groups", isolated ? nt : 0)
            .i("pool_threads", int64_t(pp.pool.threads()))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds))
            .i("router_active", app->exec_router().active() ? 1 : 0)
            .i("caller_cpu", pp.caller_cpu);
        if (isolated)
          o.extra.i("children_with_parent", children[0]);
        // S3c's modes: the moves the pool forced, and those the set's groups made
        // (children_per_group counts each child in the group it ended in).
        if (uneven || forced || narrow)
          o.extra.i("forced_moves", int64_t(s1.forced_moves - s0.forced_moves))
              .i("process_moves", int64_t(moves1.first - moves0.first))
              .i("process_moves_refused", int64_t(moves1.second - moves0.second))
              .i("group_moves", int64_t(s1.moves - s0.moves))
              .i("work_units", units)
              .i("heavy_children", heavy);
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.groups.locks.isolated: spawn-isolated children locking their parent document's keys,
  // disjoint keys, then one hot key (td 6.3's Stage 3 row, threaded Stage 3's S3c; S3.md section 6:
  // recorded).
  {
    scenario sc;
    sc.name = "mt.groups.locks.isolated";
    sc.what =
        "mt.isolated_spawn's world: one parent in a group of its own (the document, whose prefix "
        "names its keys) spawning k spawn-isolated children into a spawn set of t groups (drive "
        "listed, pump_all rounds on the app's exec_pool, t - 1 workers and the caller), each "
        "child running `sections` sections of fib `fib` and reporting to the parent by message. "
        "keys=disjoint: each child locks a key of its own under the parent's prefix in each "
        "section; keys=hot: one key there for every child. In every rep the same children run "
        "first with begin for with-lock (the same steps on the fast path), so ratio_to_nolock "
        "(the no-lock run's time over the locked run's) comes from one rep; "
        "extra.sections_per_s, the locked run's throughput; on the hot key each handoff, from a "
        "section's last form to the next section's first on another thread "
        "(extra.handoff_p50_ns, extra.handoff_p99_ns, latency_ns; extra.local_grants: the next "
        "section on the same thread); the app's lock manager's grants, waits and posts, and the "
        "pool's counters. Recorded (td 6.3)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8"}},
                {"keys", {"disjoint", "hot"}},
                {"k", {"32"}},
                {"sections", {"50"}},
                {"fib", {"8"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"keys", {"disjoint", "hot"}},
                {"k", {"4"}},
                {"sections", {"5"}},
                {"fib", {"5"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string keys = pc.s("keys");
      if (keys == "disjoint" || keys == "hot")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: keys=%s is not disjoint or hot\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(), keys.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), k = std::max<int64_t>(1, pc.i("k"));
      const int64_t per = std::max<int64_t>(1, pc.i("sections"));
      const int64_t n = std::max<int64_t>(0, pc.i("fib"));
      const bool hot = pc.s("keys") == "hot";
      const std::string owner = "bench.il", doc = "bench.il.p", done = doc + ".done";
      const std::string fib_def = "(defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))";
      // A child: its key (keys=disjoint: the parent's str-concat puts the child's index for the
      // '@'), then `per` sections, each with-lock on the key (begin in the no-lock run) around fib
      // n, timed on the hot key; its count sent to the parent's key.
      const auto child = [&](bool locked) {
        return "(begin " + fib_def + " (set key " +
               (hot ? dsl_string(doc + ".hot") : "\"" + doc + ".k@\"") +
               ") (bench-tid) (set c 0) (while (< c " + istr(per) + ") (begin (" +
               (locked ? "with-lock key" : "begin") +
               (hot ? " (bench-got) (fib " + istr(n) + ") (bench-end))"
                    : " (fib " + istr(n) + "))") +
               " (set c (+ c 1)))) (msg-send " + dsl_string(done) + " (str c)) (bench-tid))";
      };
      // The parent: k children, then their k counts, summed.
      const auto parent_of = [&](bool locked) {
        const std::string text = child(locked);
        const std::size_t at = text.find('@');
        const std::string spawn = at == std::string::npos
                                      ? "(spawn-isolated " + dsl_string(text) + ")"
                                      : "(spawn-isolated (str-concat " +
                                            dsl_string(text.substr(0, at)) + " (str i) " +
                                            dsl_string(text.substr(at + 1)) + "))";
        return se::parse(loop_src(k, "", spawn,
                                  loop_src(k, "(set s 0)",
                                           "(set s (+ s (int (get-attr (msg-recv " +
                                               dsl_string(done) + ") \"payload\"))))",
                                           "s")));
      };
      const se::value_t nolock_parent = parent_of(false), locked_parent = parent_of(true);
      const int64_t sections = k * per;
      const std::string expect = istr(sections);
      auto app = make_app();
      // Children on several threads lock through one manager: the shared one, as
      // mt.isolated_spawn sets it, at every t.
      cvc::state::instance (*app)("state_exec.locks.threading").value(std::string("shared"));
      pool_point pp(*app, pool_workers_for(nt, false), pc);
      const auto clock = std::make_shared<il_clock>();
      is_world w(*app, doc, [clock](const se::environment_ptr &base) {
        se::builtins::register_fn(base, "bench-got",
                                  [clock](std::span<const se::value_t>) -> se::value_t {
                                    clock->got();
                                    return se::value_t(int64_t(0));
                                  });
        se::builtins::register_fn(base, "bench-end",
                                  [clock](std::span<const se::value_t>) -> se::value_t {
                                    clock->end();
                                    return se::value_t(int64_t(0));
                                  });
      });
      cvc::spawn_set::options so;
      so.groups = static_cast<int>(nt);
      so.how = cvc::spawn_set::drive::listed;
      cvc::spawn_set set(*app, owner, std::move(so)); // after the parent's group: goes first
      std::vector<se::exec_group *> round{w.group.get()};
      for (se::exec_group *g : set.groups())
        round.push_back(g);
      const std::shared_ptr<se::lock_manager> locks = app->lock_manager();
      if (pp.pool.threads() == 0)
        std::printf("  %-28s %-9s %-34s note: no pool threads (t=1, or a build without "
                    "threads): every group is pumped on the caller, so no parallelism\n",
                    pc.sc.name.c_str(), pc.executor.c_str(), params_text(pc.params).c_str());
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        // The no-lock run, then the locked run, measured.
        groups_out nolock_out, out;
        std::vector<int64_t> children;
        clock->reset(false);
        const int64_t nolock_ns = run_isolated(pp.pool, w, round, nolock_parent, owner, expect,
                                               pc.cfg.timeout, nullptr, nolock_out, children);
        if (!nolock_out.error.empty())
          o.fail("the no-lock run: " + nolock_out.error);
        w.seen->clear();
        clock->reset(hot);
        const se::lock_stats l0 = locks->stats();
        const cvc::pool_stats s0 = pp.pool.stats();
        const int64_t locked_ns = run_isolated(pp.pool, w, round, locked_parent, owner, expect,
                                               pc.cfg.timeout, &m, out, children);
        const cvc::pool_stats s1 = pp.pool.stats();
        const se::lock_stats l1 = locks->stats();
        if (!out.error.empty())
          o.fail(out.error);
        std::vector<int64_t> cross, local;
        {
          std::lock_guard<std::mutex> lk(clock->mu);
          clock->on = false;
          cross.swap(clock->cross);
          local.swap(clock->local);
        }
        std::sort(cross.begin(), cross.end());
        // Every section granted once, nothing left held or queued; disjoint keys never wait.
        const int64_t grants = int64_t(l1.grants - l0.grants);
        const int64_t waits = int64_t(l1.waits - l0.waits);
        if (o.ok && (grants != sections || l1.holds || l1.queued || (!hot && waits != 0)))
          o.fail("lock stats: " + istr(grants) + " grants, " + istr(waits) + " waits, " +
                 istr(int64_t(l1.holds)) + " held, " + istr(int64_t(l1.queued)) +
                 " queued; expected " + istr(sections) + " grants" +
                 (hot ? std::string() : std::string(" and no wait")));
        // run_isolated counts each group of `round`: the parent's first, then the set's.
        if (o.ok && children[0] > 0)
          o.fail("spawn-isolated ran " + istr(children[0]) +
                 " children in the parent's group (its fallback: no spawn set for the owner)");
        const std::vector<int64_t> per_group(children.begin() + 1, children.end());
        o.iterations = sections;
        o.programs = k + 1;
        o.steps_total = out.steps;
        o.extra.i("locked_ns", locked_ns)
            .i("nolock_ns", nolock_ns)
            .d("ratio_to_nolock", locked_ns > 0 ? double(nolock_ns) / double(locked_ns) : 0.0)
            .d("sections_per_s", locked_ns > 0 ? double(sections) * 1e9 / double(locked_ns) : 0.0)
            .d("nolock_sections_per_s",
               nolock_ns > 0 ? double(sections) * 1e9 / double(nolock_ns) : 0.0)
            .i("nolock_steps", int64_t(nolock_out.steps))
            .i("grants", grants)
            .i("waits", waits)
            .i("posts", int64_t(l1.posts - l0.posts))
            .i("handoffs", int64_t(cross.size()))
            .i("local_grants", int64_t(local.size()))
            .i("handoff_p50_ns", cross.empty() ? 0 : pct_at(cross, 0.50))
            .i("handoff_p99_ns", cross.empty() ? 0 : pct_at(cross, 0.99))
            .i("threads_seen", w.seen->count())
            .raw("children_per_group", json_ints(per_group))
            .i("set_groups", nt)
            .i("pool_threads", int64_t(pp.pool.threads()))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds));
        o.latency_ns = std::move(cross);
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.groups.flood: tiny programs through reused and through fresh groups (td 6.3).
  {
    scenario sc;
    sc.name = "mt.groups.flood";
    sc.what = "n tiny programs (flood.small's) on the app's exec_pool with t - 1 workers: "
              "mode=reuse submits them all at once to t groups kept for the point (ExecPool's "
              "reused Execs), mode=fresh gives each program a group of its own, built and "
              "destroyed inside the region, t at a time; programs_per_s, extra.group_setup_ns and "
              "extra.group_teardown_ns (td 6.3)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "4"}}, {"mode", {"reuse", "fresh"}}, {"n", {"2000"}}};
    sc.smoke = {{"t", {"1", "2"}}, {"mode", {"reuse", "fresh"}}, {"n", {"20"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string mode = pc.s("mode");
      if (mode == "reuse" || mode == "fresh")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: mode=%s is not reuse or fresh\n", pc.sc.name.c_str(),
                  exec.c_str(), params_text(pc.params).c_str(), mode.c_str());
      return false;
    };
    sc.run = [tiny_flood](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), n = std::max<int64_t>(1, pc.i("n"));
      const bool fresh = pc.s("mode") == "fresh";
      std::vector<std::string> src, expect;
      tiny_flood(n, src, expect);
      auto app = make_app();
      pool_point pp(*app, static_cast<unsigned>(nt - 1), pc);
      std::optional<group_set> kept; // mode=reuse: t groups for the point
      if (!fresh)
        kept.emplace(*app, nt);
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false;
        groups_out out;
        int64_t setup_ns = 0, teardown_ns = 0, built = 0;
        const cvc::pool_stats s0 = pp.pool.stats();
        if (kept) {
          flood_groups(pp.pool, kept->gs, src, expect, 0, src.size(), pc.cfg.timeout, &m, out);
          setup_ns = kept->setup_ns;
          built = nt;
        } else {
          m.begin();
          for (std::size_t b = 0; b < src.size() && out.error.empty(); b += std::size_t(nt)) {
            const std::size_t e = std::min(src.size(), b + std::size_t(nt));
            group_set batch(*app, int64_t(e - b));
            setup_ns += batch.setup_ns;
            built += int64_t(e - b);
            flood_groups(pp.pool, batch.gs, src, expect, b, e, pc.cfg.timeout, nullptr, out);
            const int64_t t0 = now_ns();
            batch.owned.clear();
            teardown_ns += now_ns() - t0;
          }
          m.end();
        }
        const cvc::pool_stats s1 = pp.pool.stats();
        if (!out.error.empty())
          o.fail(out.error);
        o.programs = n;
        o.steps_total = out.steps;
        o.extra.d("group_setup_ns", built > 0 ? double(setup_ns) / double(built) : 0.0)
            .i("groups_built", built)
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds));
        if (fresh)
          o.extra.d("group_teardown_ns", built > 0 ? double(teardown_ns) / double(built) : 0.0);
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.state_tree: state-get and state-set loops from G groups (td 6.3).
  {
    scenario sc;
    sc.name = "mt.state_tree";
    sc.what = "G exec_groups on the app's exec_pool with G - 1 workers, each running n state-get "
              "or state-set calls (op) of a node `depth` levels down, on a subtree of its own or "
              "one they share, chrooted (each group at bench.doc.g<k>, or all at bench.doc) or not "
              "(native.state_get's chroot sweep): extra.ns_per_op (the region over every group's "
              "calls) and extra.group_ns_per_op (the region over one group's), against G (td 6.3)";
    sc.executors = {"async"};
    sc.sizes = {{"groups", {"1", "2", "4", "8"}},
                {"op", {"get", "set"}},
                {"subtree", {"disjoint", "shared"}},
                {"chroot", {"0", "1"}},
                {"depth", {"1", "4"}},
                {"n", {"20000"}}};
    sc.smoke = {{"groups", {"1", "2"}}, {"op", {"get", "set"}}, {"subtree", {"disjoint", "shared"}},
                {"chroot", {"0", "1"}}, {"depth", {"1"}},       {"n", {"300"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string op = pc.s("op"), subtree = pc.s("subtree");
      if ((op == "get" || op == "set") && (subtree == "disjoint" || subtree == "shared"))
        return true;
      std::printf("  %-28s %-9s %-34s skipped: op is get or set, subtree disjoint or shared\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t ng = std::max<int64_t>(1, pc.i("groups")), n = std::max<int64_t>(1, pc.i("n"));
      const int64_t depth = std::max<int64_t>(1, pc.i("depth", 1));
      const bool set = pc.s("op") == "set", disjoint = pc.s("subtree") == "disjoint";
      const bool chroot = pc.i("chroot", 0) != 0;
      auto app = make_app();
      pool_point pp(*app, static_cast<unsigned>(ng - 1), pc);
      cvc::state &root = cvc::state::instance(*app);
      // Group k's chroot, and its node's path under it: `depth` levels from bench, or from g<k>
      // for a disjoint group that is not chrooted.
      const auto prefix = [&](int64_t k) -> std::string {
        return !chroot ? "" : disjoint ? "bench.doc.g" + istr(k) : "bench.doc";
      };
      const auto path = [&](int64_t k) {
        std::string s = disjoint && !chroot ? "g" + istr(k) : "bench";
        for (int64_t d = 1; d < depth; ++d)
          s += ".d" + istr(d);
        return s;
      };
      std::vector<se::value_t> asts;
      for (int64_t k = 0; k < ng; ++k) {
        root(chroot ? prefix(k) + "." + path(k) : path(k)).value("7");
        const std::string call =
            set ? "(state-set \"" + path(k) + "\" i)" : "(state-get \"" + path(k) + "\")";
        asts.push_back(se::parse(loop_src(n, "", call, "i")));
      }
      const std::vector<std::string> expect{istr(n)};
      // Each group's intrinsics over the frozen builtins, in a context of its own.
      std::deque<se::intrinsics_context> ctx;
      group_set groups(*app, ng, [&](int64_t k) {
        se::intrinsics_context &c = ctx.emplace_back();
        c.root = &root;
        c.proc = se::make_process();
        c.proc->pid = 0;
        c.pid = 0;
        c.uid = "bench";
        c.cluster_id = "local";
        c.node_id = "local";
        if (chroot)
          se::apply_chroot(c, root, prefix(k));
        se::environment_ptr env = se::environment::extend(se::frozen_builtins(*app));
        se::register_intrinsics(env, &c);
        return env;
      });
      for (int64_t k = 0; k < ng; ++k)
        ctx[std::size_t(k)].sched = &groups.gs[std::size_t(k)]->sched();
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false;
        groups_out out;
        const cvc::pool_stats s0 = pp.pool.stats();
        run_groups(pp.pool, groups.gs, asts, expect, {1}, pc.cfg.timeout, &m, out);
        const cvc::pool_stats s1 = pp.pool.stats();
        if (!out.error.empty())
          o.fail(out.error);
        o.iterations = ng * n;
        o.programs = ng;
        o.steps_total = out.steps;
        const double wall = double(m.wall());
        o.extra.d("ns_per_op", wall / double(ng * n))
            .d("group_ns_per_op", wall / double(n))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds));
      });
    };
    all.push_back(std::move(sc));
  }

  // mt.ariadne_docs: D Ariadne documents on one app, one pump a frame (td 6.3, threaded Stage 1b).
  {
    scenario sc;
    sc.name = "mt.ariadne_docs";
    sc.what = "`docs` AppRuntimes on one app, each loading an eligible document (a prefix of its "
              "own, a strict channels: block) with ariadne.exec.isolate_documents on, driven a "
              "frame at a time: every document's drain_begin, app.exec_pump_frame, every "
              "document's drain_end, with the app's exec_pool at t workers; frame=heavy gives "
              "each document's on_tick a 500-iteration loop (50 in a Debug build; a frame's "
              "pumps well over the pool's 100 us inline_below), frame=small one state-incr "
              "(under it): ns per "
              "frame over the three calls (no backend, no render), extra.helper_wakes, "
              "extra.worker_pumps, extra.isolated and extra.any_groups (the documents in a group "
              "of their own, and in an `any` one) and extra.wakeable, the most helpers a frame "
              "could wake (S1b's gate: small frames wake no helper; td 6.3). "
              "CVC_BENCH_PARALLEL_ACTIONS and CVC_BENCH_SPAWN_GROUPS, when set, give every "
              "isolated `any` document that many action groups (ariadne.exec.parallel_actions, "
              "S3d) or spawn groups (ariadne.exec.spawn_groups, S3b), idle and pumped every frame "
              "beside its own: extra.action_groups and extra.spawn_groups count them across the "
              "documents (recorded, never gated; S3.md section 6)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"0", "1", "2", "4", "8"}},
                {"docs", {"1", "2", "4", "8"}},
                {"frame", {"heavy", "small"}},
                {"frames", {"200"}}};
    sc.smoke = {
        {"t", {"0", "2"}}, {"docs", {"1", "2"}}, {"frame", {"heavy", "small"}}, {"frames", {"4"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string frame = pc.s("frame");
      std::string why;
      if (frame != "heavy" && frame != "small")
        why = "frame=" + frame + " is not heavy or small";
      else if (!cvc::ariadne::AppRuntime::have_yaml())
        why = "libcvc was built without yaml-cpp (no .ari loader)";
      if (why.empty())
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s\n", pc.sc.name.c_str(), exec.c_str(),
                  params_text(pc.params).c_str(), why.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const unsigned workers = static_cast<unsigned>(std::max<int64_t>(0, pc.i("t")));
      const int64_t nd = std::max<int64_t>(1, pc.i("docs"));
      const int64_t frames = std::max<int64_t>(1, pc.i("frames"));
      const bool heavy = pc.s("frame") == "heavy";
      const auto note = [&](const std::string &text) {
        std::printf("  %-28s %-9s %-34s note: %s\n", pc.sc.name.c_str(), pc.executor.c_str(),
                    params_text(pc.params).c_str(), text.c_str());
      };
      auto app = make_app();
      // The pool first, before anything builds group 0 or the lock manager: threads above 0 make
      // the manager shared, so the workers may pump (S1-Q1). Built under unpinned_scope.
      pool_point pp(*app, workers, pc);
      cvc::state &root = cvc::state::instance(*app);
      root("ariadne.exec.isolate_documents").value(std::string("1"));
      // Threaded Stage 3, S3d: ariadne.exec.parallel_actions from CVC_BENCH_PARALLEL_ACTIONS, so a
      // run records the documents with that many action groups each (idle here: the on_tick
      // residents stay in each document's group) under the point's usual parameters, which a
      // size would change (S3.md section 6: recorded, not gated). Unset: not written, as before.
      if (const char *k = std::getenv("CVC_BENCH_PARALLEL_ACTIONS"); k && *k)
        root("ariadne.exec.parallel_actions").value(std::string(k));
      // Threaded Stage 3, S3b: ariadne.exec.spawn_groups from CVC_BENCH_SPAWN_GROUPS, the same way:
      // each isolated `any` document gets a spawn set of that many groups, pumped every frame and
      // idle here (the documents spawn nothing), so a run records what idle spawn groups cost a
      // frame (S3.md sections 6 and 8: recorded, not gated). Unset: not written, as before.
      if (const char *k = std::getenv("CVC_BENCH_SPAWN_GROUPS"); k && *k)
        root("ariadne.exec.spawn_groups").value(std::string(k));
      // Eligible (S1-Q6): a prefix of its own, a channels: block (strict lint is the default), no
      // global channel, no oidc, no link: hole. Each tick counts itself under the prefix.
      // A Debug build's heavy loop is 50 rounds, still far over inline_below there. 500 took about
      // 92 ms a tick on package-linux's libcvc-debug (coverage), near exec_pump_frame's 0.1 s
      // deadline. At t=0, docs=2, d0 took most of each frame and d1 started with the ~8 ms left,
      // so d1 finished no tick in the smoke's 4 frames. (A group the deadline cuts short is not
      // a skipped one, which goes first next frame: d0 went first every frame.)
#ifdef NDEBUG
      const char *const rounds = "500";
#else
      const char *const rounds = "50";
#endif
      const std::string tick =
          heavy ? std::string("(begin (state-incr \"ticks\") (set i 0) (while (< i ") + rounds +
                      ") (set i (+ i 1))))"
                : std::string("(state-incr \"ticks\")");
      const std::string head = "meta: {min_libcvc: 3.4.0}\nchannels:\n  - box\non_tick: |\n  ";
      const temp_ari doc("state_exec_bench_ariadne_docs",
                         head + tick + "\nroot:\n  - text: mt.ariadne_docs\n");
      const auto prefix = [](int64_t k) { return "bench.ari.d" + istr(k); };
      std::vector<std::unique_ptr<cvc::ariadne::AppRuntime>> docs;
      {
        unpinned_scope u; // what a load starts (the app's async host) floats
        for (int64_t k = 0; k < nd; ++k) {
          docs.push_back(std::make_unique<cvc::ariadne::AppRuntime>(*app, prefix(k)));
          for (const std::string &w : docs.back()->load(doc.path.string()))
            note(prefix(k) + " loaded with a warning: " + w);
        }
      }
      // Where each document runs: its group, or null for group 0. Decided at load (isolated_group,
      // said here when a document stays in group 0 or gets a host-affinity group, never failed),
      // then read after each rep without deciding again (current_group), for the extras.
      std::string reason;
      int64_t any_at_load = 0;
      for (const auto &d : docs) {
        if (se::exec_group *g = d->runtime().isolated_group())
          any_at_load += g->opts().affinity == se::group_affinity::any ? 1 : 0;
        else if (reason.empty())
          reason = d->runtime().isolation_reason();
      }
      if (any_at_load < nd)
        note(istr(any_at_load) + " of " + istr(nd) + " documents in an `any` group of their own" +
             (reason.empty() ? std::string(" (the rest are host-affinity)") : " (" + reason + ")") +
             ": this point cannot judge the small-frames gate");
      const auto placement = [&] {
        std::vector<se::exec_group *> v;
        for (const auto &d : docs)
          v.push_back(d->runtime().current_group());
        return v;
      };
      // steps_total: the steps of the schedulers the documents run on, their groups' and group
      // 0's when a document is in it (load() has built group 0 already).
      const auto steps = [&](const std::vector<se::exec_group *> &where) {
        std::set<se::async_scheduler *> scheds;
        for (se::exec_group *g : where)
          scheds.insert(g ? &g->sched() : &app->exec_scheduler());
        uint64_t n = 0;
        for (se::async_scheduler *s : scheds)
          n += s->get_stats().total_steps;
        return n;
      };
      const auto frame = [&] {
        for (const auto &d : docs)
          d->drain_begin();
        app->exec_pump_frame();
        for (const auto &d : docs)
          d->drain_end();
      };
      const auto ticks = [&] {
        std::vector<int64_t> v;
        for (int64_t k = 0; k < nd; ++k) {
          cvc::state *n = root.findDescendant(prefix(k) + ".ticks");
          v.push_back(n ? std::strtoll(n->value().c_str(), nullptr, 10) : 0);
        }
        return v;
      };
      const auto report_warnings = [&] {
        for (int64_t k = 0; k < nd; ++k)
          for (const std::string &w : docs[std::size_t(k)]->take_warnings())
            note(prefix(k) + ": " + w);
      };
      // Two frames outside every meter: the residents start and take their first ticks.
      frame();
      frame();
      report_warnings();
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        o.latency_ns.reserve(std::size_t(frames));
        const std::vector<int64_t> before = ticks();
        const cvc::pool_stats s0 = pp.pool.stats();
        const uint64_t w0 = s0.worker_pumps;
        const std::vector<se::exec_group *> where0 = placement();
        const uint64_t steps0 = steps(where0);
        const auto limit = static_cast<int64_t>(pc.cfg.timeout * 1e9);
        int64_t ran = 0;
        m.begin();
        while (ran < frames) {
          const int64_t f0 = now_ns();
          frame(); // the region holds the three calls only: no backend, nothing rendered
          const int64_t f1 = now_ns();
          o.latency_ns.push_back(f1 - f0);
          ++ran;
          if (ran < frames && f1 - m.a.wall > limit)
            break;
        }
        m.end();
        const cvc::pool_stats s1 = pp.pool.stats();
        const uint64_t w1 = s1.worker_pumps;
        const std::vector<se::exec_group *> where1 = placement();
        const bool moved = where1 != where0; // a group left behind may be gone: not counted
        const uint64_t steps1 = moved ? steps0 : steps(where1);
        const std::vector<int64_t> after = ticks();
        report_warnings();
        if (ran < frames)
          o.fail("timeout: " + istr(ran) + " of " + istr(frames) + " frames");
        if (moved)
          o.fail("a document moved to another group during the rep");
        // The placement after the rep: the documents in a group of their own, those in an `any`
        // one, and whether a host-affinity group or group 0 joins exec_pump_frame's pump_all
        // (group 0 does while a process lives in it). exec_pool's adaptive wake, once the last
        // pumps total inline_below, wakes min(any - caller_takes, workers) helpers, caller_takes
        // being 1 when neither does (the caller takes an `any` group itself): extra.wakeable.
        std::set<se::exec_group *> own, any;
        bool host_in_call = false;
        for (se::exec_group *g : where1) {
          if (!g)
            continue;
          own.insert(g);
          if (g->opts().affinity == se::group_affinity::any)
            any.insert(g);
          else
            host_in_call = true;
        }
        const se::scheduler_stats g0 = app->exec_scheduler().get_stats();
        if (g0.total_processes - g0.terminated - g0.killed - g0.failed > 0)
          host_in_call = true;
        const auto any_groups = static_cast<int64_t>(any.size());
        int64_t action_groups = 0; // S3d: frame groups beside the documents' own, pumped idle
        int64_t spawn_groups = 0;  // S3b: the documents' spawn sets' groups, pumped idle too
        for (const auto &d : docs) {
          action_groups += static_cast<int64_t>(d->runtime().action_groups().size());
          spawn_groups += static_cast<int64_t>(d->runtime().spawn_groups().size());
        }
        const int64_t workers_now = int64_t(s1.effective_threads);
        const int64_t wakeable =
            any_groups == 0 ? 0 : std::min(any_groups - (host_in_call ? 0 : 1), workers_now);
        int64_t ticked = 0;
        for (int64_t k = 0; k < nd; ++k) {
          const int64_t d = after[std::size_t(k)] - before[std::size_t(k)];
          ticked += d;
          if (d < 1 || d > ran)
            o.fail(prefix(k) + " ticked " + istr(d) + " times in " + istr(ran) + " frames");
        }
        o.iterations = ran; // ns_per_iter: ns per frame
        o.steps_total = steps1 - steps0;
        const auto wakes = int64_t(s1.helper_wakes - s0.helper_wakes);
        o.extra.d("ns_per_frame", double(m.wall()) / double(ran))
            .i("helper_wakes", wakes)
            .d("wakes_per_frame", double(wakes) / double(ran))
            .i("worker_pumps", int64_t(w1 - w0))
            .i("isolated", static_cast<int64_t>(own.size()))
            .i("any_groups", any_groups)
            .i("action_groups", action_groups)
            .i("spawn_groups", spawn_groups)
            .i("wakeable", std::max<int64_t>(0, wakeable))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("skipped", int64_t(s1.skipped - s0.skipped))
            .i("effective_threads", s1.effective_threads)
            .d("ticks_per_frame", double(ticked) / double(nd * ran))
            .i("caller_cpu", pp.caller_cpu);
      });
    };
    all.push_back(std::move(sc));
  }

  // L. parse.*
  {
    scenario sc;
    sc.name = "parse.small";
    sc.what = "parse() of a small program (a fib defun), r times";
    sc.executors = {""};
    sc.sizes = {{"r", {"20000"}}};
    sc.smoke = {{"r", {"200"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t r = pc.i("r");
      const std::string src =
          "(begin (defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) (fib 20))";
      pc.reps([&](meter &m, rep_out &o) {
        std::size_t forms = 0;
        m.begin();
        for (int64_t i = 0; i < r; ++i) {
          const se::value_t v = se::parse(src);
          forms += std::holds_alternative<se::list_ptr>(v.v) ? 1 : 0;
        }
        m.end();
        if (forms != std::size_t(r))
          o.fail("parse did not return a list");
        o.iterations = r;
        const double wall = double(m.wall());
        o.extra.i("bytes", int64_t(src.size())).d("ns_per_byte", wall / double(r * src.size()));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "parse.large";
    sc.what = "parse() of a ~kb KiB program (defuns with strings, numbers, nesting), r times";
    sc.executors = {""};
    sc.sizes = {{"kb", {"100"}}, {"r", {"20"}}};
    sc.smoke = {{"kb", {"10"}}, {"r", {"2"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t kb = pc.i("kb"), r = pc.i("r");
      std::string src = "(begin\n";
      int64_t defs = 0;
      while (int64_t(src.size()) < kb * 1024) {
        src += " (defun f" + istr(defs) +
               " (a b) (begin (set x (+ a b 1.25)) (if (< x 10) (str-concat \"s\" (str x)) (list "
               "a b x \"a string literal\" (dict \"k\" 3)))))\n";
        ++defs;
      }
      src += " (f0 1 2))\n";
      pc.reps([&](meter &m, rep_out &o) {
        std::size_t len = 0;
        m.begin();
        for (int64_t i = 0; i < r; ++i) {
          const se::value_t v = se::parse(src);
          if (const auto *l = std::get_if<se::list_ptr>(&v.v))
            len = (*l)->size();
        }
        m.end();
        if (len != std::size_t(defs + 2))
          o.fail("parsed " + istr(int64_t(len)) + " forms, expected " + istr(defs + 2));
        o.iterations = r;
        const double wall = double(m.wall());
        o.extra.i("bytes", int64_t(src.size()))
            .d("ns_per_byte", wall / double(r * int64_t(src.size())))
            .d("mb_per_s", double(r * int64_t(src.size())) / (wall / 1e9) / 1e6);
      });
    };
    all.push_back(std::move(sc));
  }
  // M. lock.*: the state_exec locks (docs/STATE_EXEC_LOCKS.md 11.2). Every world gets a manager of
  // its own (lock_world): private single-mode, or shared-mode at lock.uncontended's
  // threading=shared; lock.cross_thread's schedulers share one shared-mode manager.
  {
    scenario sc;
    sc.name = "lock.uncontended";
    sc.what = "an uncontended (with-lock K (set s (+ s 1))) against (begin (set s (+ s 1))) in "
              "the same loop, `rounds` of each alternated in every rep (the native.* method), and "
              "the allocations per lock from runs of n and 2n sections; K has `depth` segments, "
              "under a chroot (chroot=1) or not, mode x or s, a one-form body (form=single) or a "
              "covered section nested in it (nested), the process's owner \"\" or 40 characters, "
              "on a single-mode manager or a shared-mode one (threading=shared: every operation "
              "under the manager's mutex)";
    sc.executors = both_sched;
    sc.sizes = {{"n", {"10000"}},
                {"depth", {"1", "2", "4"}},
                {"mode", {"x", "s"}},
                {"chroot", {"0", "1"}},
                {"form", {"single", "nested"}},
                {"owner", {"short", "long"}},
                {"threading", {"single", "shared"}},
                {"rounds", {"3"}},
                {"driver", {"spin"}}};
    // Each point is 6 runs of the loop: the smoke keeps the long owner only (the short one is the
    // plain path, which the default sizes run).
    sc.smoke = {{"n", {"200"}},
                {"depth", {"2"}},
                {"mode", {"x", "s"}},
                {"chroot", {"0", "1"}},
                {"form", {"single", "nested"}},
                {"owner", {"long"}},
                {"threading", {"single", "shared"}},
                {"rounds", {"1"}},
                {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string threading = pc.s("threading", "single");
      if (threading == "single" || threading == "shared")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: threading=%s is not single or shared\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(),
                  threading.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t n = std::max<int64_t>(1, pc.i("n"));
      std::string key;
      for (int64_t d = 1; d <= std::max<int64_t>(1, pc.i("depth")); ++d)
        key += (d > 1 ? ".k" : "k") + istr(d);
      const std::string open =
          "(with-lock \"" + key + "\"" + (pc.s("mode") == "s" ? " :shared " : " ");
      const std::string body = "(set s (+ s 1))";
      const bool nested = pc.s("form") == "nested";
      const std::string with_section = nested ? open + open + body + "))" : open + body + ")";
      const std::string base_section =
          nested ? "(begin (begin " + body + "))" : "(begin " + body + ")";
      const auto loop = [](int64_t count, const std::string &section) {
        return se::parse(loop_src(count, "(set s 0)", section, "s"));
      };
      const se::value_t with1 = loop(n, with_section), base1 = loop(n, base_section);
      const se::value_t with2 = loop(2 * n, with_section), base2 = loop(2 * n, base_section);
      const bool chroot = pc.i("chroot") != 0;
      // 40 characters, the length of an Ariadne owner: a copy of it would not fit a std::string's
      // small buffer.
      const std::string owner =
          pc.s("owner") == "long" ? "bench.owner." + std::string(28, 'x') : std::string();
      const std::function<void(world &)> setup = [chroot](world &w) {
        if (chroot)
          se::apply_chroot(w.ictx, *w.tree, "bench.doc");
      };
      const std::function<void(se::execute_options &)> tune = [owner](se::execute_options &opts) {
        opts.owner = owner;
      };
      // Every section takes one grant on the fast path (a nested one is covered: no manager call)
      // and leaves nothing held.
      const std::function<void(world &, rep_out &)> check = [n](world &w, rep_out &o) {
        const se::lock_stats s = w.lock_stats();
        if (s.fast_grants != uint64_t(n) || s.grants != uint64_t(n) || s.waits || s.holds)
          o.fail("lock stats: " + istr(int64_t(s.grants)) + " grants (" +
                 istr(int64_t(s.fast_grants)) + " fast), " + istr(int64_t(s.waits)) + " waits, " +
                 istr(int64_t(s.holds)) + " held; expected " + istr(n) + " fast grants");
      };
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        o.iterations = n;
        o.programs = 1;
        const lock_timing t =
            lock_with_and_without(pc, m, o, app.get(), base1, with1, istr(n), setup, tune, check);
        if (!o.ok || !t.base_steps)
          return;
        const double ns_per_lock = double(t.best_with - t.best_base) / double(n);
        const double steps_per_lock = (double(t.with_steps) - double(t.base_steps)) / double(n);
        o.extra.i("baseline_wall_ns", t.best_base)
            .i("baseline_steps", int64_t(t.base_steps))
            .d("ns_per_lock", ns_per_lock)
            .d("steps_per_lock", steps_per_lock)
            .i("rounds", std::max<int64_t>(1, pc.i("rounds", 1)));
        if (!bench_alloc::active)
          return;
        // After the timed runs, so the evaluator's per-thread pools are as warm in each run of a
        // pair as in the other. A run makes its process's first lock and its key's first use
        // once, whatever its length: they cancel out of the difference.
        const int64_t w1 = lock_run_allocs(pc, o, app.get(), with1, istr(n), setup, tune);
        const int64_t w2 = lock_run_allocs(pc, o, app.get(), with2, istr(2 * n), setup, tune);
        const int64_t b1 = lock_run_allocs(pc, o, app.get(), base1, istr(n), setup, tune);
        const int64_t b2 = lock_run_allocs(pc, o, app.get(), base2, istr(2 * n), setup, tune);
        o.extra.i("allocs_lock_n", w1)
            .i("allocs_lock_2n", w2)
            .i("allocs_begin_n", b1)
            .i("allocs_begin_2n", b2)
            .d("allocs_per_lock", double((w2 - w1) - (b2 - b1)) / double(n));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.handoff";
    sc.what = "p processes looping for ever on one key, a (sleep 0) in the body; per x p handoffs "
              "timed after a warm-up: handoffs per second, each grant's wait from its request, "
              "and the spread of grants between processes (fairness_spread, most minus fewest); "
              "workers=spawn: one host-submitted parent spawns them, each with a context of its "
              "own (the spawn context)";
    sc.executors = both_sched;
    sc.sizes = {{"p", {"2", "8", "64"}},
                {"per", {"200"}},
                {"workers", {"host", "spawn"}},
                {"driver", {"spin"}}};
    sc.smoke = {
        {"p", {"2", "8"}}, {"per", {"10"}}, {"workers", {"host", "spawn"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t p = std::max<int64_t>(1, pc.i("p")), per = std::max<int64_t>(1, pc.i("per"));
      const bool spawned = pc.s("workers", "host") == "spawn";
      std::vector<std::string> srcs;
      std::vector<se::value_t> progs;
      for (int64_t j = 0; j < p; ++j) {
        srcs.push_back(lock_forever("(bench-req " + istr(j) +
                                    ") (with-lock \"bench.h\" (bench-got " + istr(j) +
                                    ") (sleep 0))"));
        progs.push_back(se::parse(srcs.back()));
      }
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        // What the natives record: each process's last request time and its grants, and the
        // wait of every grant whose request came after the region began (one spanning
        // m.begin() would carry the meter's probes). Declared before the world, whose natives
        // point at them.
        std::vector<int64_t> req_ns(std::size_t(p), 0), grants(std::size_t(p), 0), waits;
        waits.reserve(std::size_t(per * p + 1000));
        int64_t total = 0;
        int64_t region_t0 = INT64_MAX;
        world w(pc.executor, app.get(), lock_world());
        const auto at = [p](std::span<const se::value_t> a) {
          return std::size_t(std::clamp<int64_t>(int_arg(a, 0, 0), 0, p - 1));
        };
        se::builtins::register_fn(w.env, "bench-req", [&](std::span<const se::value_t> a) {
          req_ns[at(a)] = now_ns();
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-got", [&](std::span<const se::value_t> a) {
          const std::size_t j = at(a);
          ++grants[j];
          ++total;
          if (req_ns[j] >= region_t0)
            waits.push_back(now_ns() - req_ns[j]);
          return se::value_t(int64_t(0));
        });
        // workers=spawn: the world's context makes each child a context of its own over the
        // world's environment (which has the bench natives); the workers are every process but
        // the parent, which ends once it has spawned them.
        std::vector<int> pids;
        int parent = -1;
        if (spawned) {
          w.ictx.spawn_context = se::make_spawn_context(w.env);
          std::string src = "(list";
          for (const std::string &s : srcs)
            src += " (spawn " + dsl_string(s) + ")";
          se::execute_options opts;
          opts.env = w.process_env("extend");
          parent = w.submit(src + ")", opts);
        } else {
          pids = submit_all(w, progs);
        }
        drive_cfg d = driver_of(pc);
        d.sleepers = true;    // (sleep 0) and the lock waits park everyone at times
        d.slice_steps = 1000; // done() is read between slices: keep the overshoot small
        std::string why = drive(w, d, [&] { return total >= 2 * p; }, [] {});
        if (spawned) {
          for (const se::process_info &pi : w.base().list_processes())
            if (pi.pid != parent)
              pids.push_back(pi.pid);
          if (int64_t(pids.size()) != p && why.empty())
            why = "the parent spawned " + std::to_string(pids.size()) + " of " + istr(p);
        }
        if (!why.empty()) {
          o.fail("warm-up: " + why);
          check_alive_and_kill(w, o, pids);
          return;
        }
        const std::vector<int64_t> g0 = grants;
        const int64_t total0 = total;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        region_t0 = now_ns();
        why = drive(w, d, [&] { return total >= total0 + per * p; }, [] {});
        m.end();
        region_t0 = INT64_MAX;
        o.steps_total = w.total_steps() - steps0;
        if (!why.empty())
          o.fail(why);
        check_alive_and_kill(w, o, pids);
        int64_t lo = INT64_MAX, hi = 0;
        for (std::size_t j = 0; j < grants.size(); ++j) {
          lo = std::min(lo, grants[j] - g0[j]);
          hi = std::max(hi, grants[j] - g0[j]);
        }
        const int64_t handoffs = total - total0;
        o.iterations = handoffs;
        o.programs = p;
        o.extra.i("handoffs", handoffs)
            .d("handoffs_per_s", m.wall() > 0 ? double(handoffs) * 1e9 / double(m.wall()) : 0.0)
            .i("grants_min", lo)
            .i("grants_max", hi)
            .i("fairness_spread", hi - lo)
            .raw("wait_ns", percentiles(waits).str());
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.rw";
    sc.what = "r readers (:shared) and w writers on one key, each looping for ever with a "
              "(sleep 0) in its section, until the writers made `sections` sections each: the "
              "writers' wait from request to grant, the readers' sections, and the writers' wait "
              "p99 over the longest reader section (gate at 64/1: at most 2)";
    sc.executors = both_sched;
    sc.sizes = {{"rw", {"8/1", "64/1", "8/8"}}, {"sections", {"100"}}, {"driver", {"spin"}}};
    sc.smoke = {{"rw", {"4/1", "4/2"}}, {"sections", {"5"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const std::string rw = pc.s("rw", "8/1");
      const auto slash = rw.find('/');
      const int64_t r = std::max<int64_t>(0, std::atoll(rw.c_str()));
      const int64_t wr =
          slash == std::string::npos ? 1 : std::max<int64_t>(1, std::atoll(rw.c_str() + slash + 1));
      const int64_t sections = std::max<int64_t>(1, pc.i("sections"));
      std::vector<se::value_t> progs;
      for (int64_t j = 0; j < r; ++j)
        progs.push_back(
            se::parse(lock_forever("(with-lock \"bench.rw\" :shared (bench-rin " + istr(j) +
                                   ") (sleep 0) (bench-rout " + istr(j) + "))")));
      for (int64_t j = 0; j < wr; ++j)
        progs.push_back(se::parse(lock_forever("(bench-wq " + istr(j) +
                                               ") (with-lock \"bench.rw\" (bench-win " + istr(j) +
                                               ") (sleep 0))")));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        std::vector<int64_t> rin(std::size_t(std::max<int64_t>(1, r)), 0), wq(std::size_t(wr), 0),
            reader_ns, writer_ns;
        int64_t writer_sections = 0, reader_sections = 0;
        // A section or wait counts when it began after the region did (lock.handoff).
        int64_t region_t0 = INT64_MAX;
        world w(pc.executor, app.get(), lock_world());
        const auto at = [](std::span<const se::value_t> a, std::size_t size) {
          return std::size_t(std::clamp<int64_t>(int_arg(a, 0, 0), 0, int64_t(size) - 1));
        };
        se::builtins::register_fn(w.env, "bench-rin", [&](std::span<const se::value_t> a) {
          rin[at(a, rin.size())] = now_ns();
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-rout", [&](std::span<const se::value_t> a) {
          const int64_t in = rin[at(a, rin.size())];
          if (in >= region_t0) {
            reader_ns.push_back(now_ns() - in);
            ++reader_sections;
          }
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-wq", [&](std::span<const se::value_t> a) {
          wq[at(a, wq.size())] = now_ns();
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-win", [&](std::span<const se::value_t> a) {
          ++writer_sections;
          const int64_t asked = wq[at(a, wq.size())];
          if (asked >= region_t0)
            writer_ns.push_back(now_ns() - asked);
          return se::value_t(int64_t(0));
        });
        const std::vector<int> pids = submit_all(w, progs);
        drive_cfg d = driver_of(pc);
        d.sleepers = true;
        d.slice_steps = 1000;
        std::string why = drive(w, d, [&] { return writer_sections >= 2 * wr; }, [] {});
        if (!why.empty()) {
          o.fail("warm-up: " + why);
          check_alive_and_kill(w, o, pids);
          return;
        }
        const int64_t w0 = writer_sections;
        const uint64_t steps0 = w.total_steps();
        m.begin();
        region_t0 = now_ns();
        why = drive(w, d, [&] { return writer_sections >= w0 + sections * wr; }, [] {});
        m.end();
        region_t0 = INT64_MAX;
        o.steps_total = w.total_steps() - steps0;
        if (!why.empty())
          o.fail(why);
        check_alive_and_kill(w, o, pids);
        o.iterations = writer_sections - w0;
        o.programs = r + wr;
        o.extra.i("readers", r).i("writers", wr).i("writer_sections", writer_sections - w0);
        o.extra.i("reader_sections", reader_sections)
            .raw("writer_wait_ns", percentiles(writer_ns).str())
            .raw("reader_section_ns", percentiles(reader_ns).str());
        if (!writer_ns.empty() && !reader_ns.empty()) {
          std::sort(writer_ns.begin(), writer_ns.end());
          const int64_t longest = *std::max_element(reader_ns.begin(), reader_ns.end());
          o.extra.i("reader_section_max_ns", longest)
              .d("writer_wait_p99_over_reader_max",
                 longest > 0 ? double(pct_at(writer_ns, 0.99)) / double(longest) : 0.0);
        }
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.many_keys";
    sc.what = "uncontended locks on keys drawn at random (fixed seed) out of k under one parent, "
              "one key or two per request (req), against the same loop with begin (the native.* "
              "method): ns per lock against k past the home's key cache (1024 entries), the live "
              "trie nodes and the cache's entries";
    sc.executors = both_sched;
    sc.sizes = {{"k", {"10", "1000", "100000"}},
                {"req", {"single", "pair"}},
                {"n", {"10000"}},
                {"rounds", {"3"}},
                {"driver", {"spin"}}};
    sc.smoke = {{"k", {"10", "3000"}},
                {"req", {"single", "pair"}},
                {"n", {"300"}},
                {"rounds", {"1"}},
                {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t k = std::max<int64_t>(2, pc.i("k")), n = std::max<int64_t>(1, pc.i("n"));
      const bool pair = pc.s("req") == "pair";
      // The keys of the n requests, drawn once per point: a string, or a list of two different
      // keys. (bench-key i) hands out a copy (a shared list, a string within the small buffer).
      std::mt19937_64 rng(0x6c6f636bu + uint64_t(k));
      const auto draw = [&] { return "mk." + istr(int64_t(rng() % uint64_t(k))); };
      std::vector<se::value_t> keys;
      keys.reserve(std::size_t(n));
      for (int64_t i = 0; i < n; ++i) {
        if (!pair) {
          keys.emplace_back(draw());
          continue;
        }
        std::string a = draw(), b = draw();
        while (b == a)
          b = draw();
        keys.push_back(se::make_list({se::value_t(a), se::value_t(b)}));
      }
      const se::value_t with = se::parse(
          loop_src(n, "(set s 0)", "(set kk (bench-key i)) (with-lock kk (set s (+ s 1)))", "s"));
      const se::value_t base = se::parse(
          loop_src(n, "(set s 0)", "(set kk (bench-key i)) (begin (set s (+ s 1)))", "s"));
      const std::function<void(world &)> setup = [&keys](world &w) {
        se::builtins::register_fn(w.env, "bench-key", [&keys](std::span<const se::value_t> a) {
          return keys[std::size_t(int_arg(a, 0, 0)) % keys.size()];
        });
      };
      int64_t trie_nodes = 0, cache_entries = 0, cache_capacity = 0;
      const std::function<void(world &, rep_out &)> check = [&, n](world &w, rep_out &o) {
        const se::lock_stats s = w.lock_stats();
        if (s.fast_grants != uint64_t(n) || s.waits || s.holds)
          o.fail("lock stats: " + istr(int64_t(s.fast_grants)) + " fast grants, " +
                 istr(int64_t(s.waits)) + " waits, " + istr(int64_t(s.holds)) + " held; expected " +
                 istr(n) + " fast grants");
        trie_nodes = int64_t(s.trie_nodes);
        if (se::detail::lock_home *home = w.lock_home()) {
          cache_entries = int64_t(home->cache_size());
          cache_capacity = int64_t(home->cache_capacity());
        }
      };
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        o.iterations = n;
        o.programs = 1;
        const lock_timing t =
            lock_with_and_without(pc, m, o, app.get(), base, with, istr(n), setup, nullptr, check);
        if (!o.ok || !t.base_steps)
          return;
        o.extra.i("baseline_wall_ns", t.best_base)
            .i("baseline_steps", int64_t(t.base_steps))
            .d("ns_per_lock", double(t.best_with - t.best_base) / double(n))
            .d("steps_per_lock", (double(t.with_steps) - double(t.base_steps)) / double(n))
            .i("trie_nodes", trie_nodes)
            .i("cache_entries", cache_entries)
            .i("cache_capacity", cache_capacity)
            .i("rounds", std::max<int64_t>(1, pc.i("rounds", 1)));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.bystanders";
    sc.what = "sched.single.arith_loop's program beside one holder parked in its section and b "
              "waiters queued behind it: the loop's ns/step against b (a lock waiter is not in "
              "the run queue)";
    sc.executors = both_sched;
    sc.sizes = {{"b", {"0", "100", "1000"}}, {"n", {"40000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"b", {"0", "10"}}, {"n", {"300"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const eval_prog *arith = nullptr;
      for (const eval_prog &p : eval_programs())
        if (p.name == "arith_loop")
          arith = &p;
      const se::value_t ast = se::parse(arith->src(pc));
      const std::string expect = arith->expect(pc);
      const int64_t b = pc.i("b");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), lock_world());
        const std::string why = park_lock_queue(w, "bench.by", b, pc.cfg.timeout);
        if (!why.empty()) {
          o.fail("parking: " + why);
          return;
        }
        o.iterations = arith->iters(pc);
        o.programs = 1;
        run_single(w, pc, m, o, ast, expect);
        const se::lock_stats s = w.lock_stats();
        if (waiting_count(w) != b + 1 || s.holds != 1 || s.queued != std::size_t(b))
          o.fail(istr(waiting_count(w)) + " processes parked, " + istr(int64_t(s.holds)) +
                 " held, " + istr(int64_t(s.queued)) + " queued; expected " + istr(b + 1) +
                 ", 1 and " + istr(b));
        o.extra.i("queued", int64_t(s.queued));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.timeout";
    sc.what = "p waiters with a 1 ms :timeout behind a parked holder, each submitted and stepped "
              "until it queues, then all driven until every one has caught its TimeoutError: "
              "the lateness of each catch past its deadline (from the step that queued it)";
    sc.executors = both_sched;
    sc.sizes = {{"p", {"10", "1000"}}, {"driver", {"spin"}}};
    sc.smoke = {{"p", {"5", "50"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t p = std::max<int64_t>(1, pc.i("p"));
      std::vector<se::value_t> progs;
      for (int64_t j = 0; j < p; ++j)
        progs.push_back(se::parse("(try (with-lock \"bench.to\" :timeout 0.001 0) (catch "
                                  "(TimeoutError e) (bench-expired " +
                                  istr(j) + ")))"));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        std::vector<int64_t> queued_ns(std::size_t(p), 0), caught_ns(std::size_t(p), 0);
        world w(pc.executor, app.get(), lock_world());
        se::builtins::register_fn(w.env, "bench-expired", [&](std::span<const se::value_t> a) {
          caught_ns[std::size_t(std::clamp<int64_t>(int_arg(a, 0, 0), 0, p - 1))] = now_ns();
          return se::value_t(int64_t(1));
        });
        const std::string why = park_lock_queue(w, "bench.to", 0, pc.cfg.timeout);
        if (!why.empty()) {
          o.fail("parking: " + why);
          return;
        }
        tracker t(static_cast<std::size_t>(p));
        const se::lock_stats s0 = w.lock_stats();
        const uint64_t steps0 = w.total_steps();
        drive_cfg d = driver_of(pc);
        d.sleepers = true;
        m.begin();
        // One at a time, stepped until it queues (the lock stats count the queued request), so
        // the time it queued (its deadline less 1 ms, to within the rest of that step) is known.
        // The waiters queued before it that time out meanwhile step too.
        for (int64_t j = 0; j < p && o.ok; ++j) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.on_complete = t.hook(std::size_t(j));
          t.submit_ns[std::size_t(j)] = now_ns();
          t.pid[std::size_t(j)] = w.submit(progs[std::size_t(j)], opts);
          const uint64_t waits = w.lock_stats().waits;
          for (int k = 0; k < 100000 && w.lock_stats().waits == waits; ++k)
            w.step_one();
          if (w.lock_stats().waits == waits)
            o.fail("waiter " + istr(j) + " never queued: " + end_reason(w, t.pid[std::size_t(j)]));
          queued_ns[std::size_t(j)] = now_ns();
        }
        const std::string drove = drive(w, d, [&] { return t.all_done(); }, [] {});
        m.end();
        o.steps_total = w.total_steps() - steps0;
        if (!drove.empty())
          o.fail(drove + ": " + first_failure(w, t));
        std::vector<int64_t> late;
        for (std::size_t j = 0; j < t.pid.size(); ++j) {
          if (!t.finish_ns[j])
            continue;
          if (se::to_string(t.result[j]) != "1")
            o.fail("waiter " + istr(int64_t(j)) + " returned " + se::to_string(t.result[j]) +
                   ", expected 1 (its TimeoutError caught)");
          o.latency_ns.push_back(t.finish_ns[j] - t.submit_ns[j]);
          if (caught_ns[j] && queued_ns[j])
            late.push_back(caught_ns[j] - queued_ns[j] - 1000000);
        }
        const se::lock_stats s = w.lock_stats();
        if (s.timeouts - s0.timeouts != uint64_t(p))
          o.fail(istr(int64_t(s.timeouts - s0.timeouts)) + " timeouts, expected " + istr(p));
        o.programs = p;
        o.extra.i("timeouts", int64_t(s.timeouts - s0.timeouts))
            .raw("lateness_ns", percentiles(late).str());
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.deadlock";
    sc.what = "n processes in a cycle (each holds its key, then asks for the next one's), formed "
              "`cycles` times, beside q unrelated waiters queued on another key; stepped one step "
              "at a time: the step that detects each cycle (ns_per_detection, its median), the "
              "steps that queue a request, and the time per cycle";
    sc.executors = both_sched;
    sc.sizes = {{"n", {"2", "8"}}, {"q", {"0", "1000"}}, {"cycles", {"200"}}, {"driver", {"spin"}}};
    sc.smoke = {{"n", {"2", "3"}}, {"q", {"0", "10"}}, {"cycles", {"5"}}, {"driver", {"spin"}}};
    sc.async_only = {"driver"};
    sc.run = [](point_ctx &pc) {
      const int64_t n = std::max<int64_t>(2, pc.i("n")), q = pc.i("q");
      const int64_t cycles = std::max<int64_t>(1, pc.i("cycles"));
      // Each member holds its key, says it is ready, waits for go, then asks for the next key;
      // the last of the n to ask closes the cycle and catches the DeadlockError. The coordinator
      // sends go only once all n are ready, so each round forms exactly one cycle.
      std::vector<se::value_t> progs;
      std::string gos;
      for (int64_t j = 0; j < n; ++j) {
        progs.push_back(se::parse("(begin (set r 0) (set dead 0) (while (< r " + istr(cycles) +
                                  ") (begin (with-lock \"bench.dl.k" + istr(j) +
                                  "\" (msg-send \"bench.dl.ready\" \"r\") (msg-recv \"bench.dl.go" +
                                  istr(j) + "\") (set dead (+ dead (try (with-lock \"bench.dl.k" +
                                  istr((j + 1) % n) +
                                  "\" 0) (catch (DeadlockError e) 1))))) (set r (+ r 1)))) dead)"));
        gos += " (msg-send \"bench.dl.go" + istr(j) + "\" \"go\")";
      }
      progs.push_back(se::parse("(begin (set r 0) (while (< r " + istr(cycles) +
                                ") (begin (set j 0) (while (< j " + istr(n) +
                                ") (begin (msg-recv \"bench.dl.ready\") (set j (+ j 1))))" + gos +
                                " (set r (+ r 1)))) r)"));
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), lock_world());
        const std::string why = park_lock_queue(w, "bench.dlq", q, pc.cfg.timeout);
        if (!why.empty()) {
          o.fail("parking: " + why);
          return;
        }
        tracker t(progs.size());
        std::vector<int64_t> detect_ns, queue_ns;
        const se::lock_stats s0 = w.lock_stats();
        const uint64_t steps0 = w.total_steps();
        const auto deadline = clk::now() + std::chrono::duration<double>(pc.cfg.timeout);
        m.begin();
        for (std::size_t j = 0; j < progs.size(); ++j) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.on_complete = t.hook(j);
          t.submit_ns[j] = now_ns();
          t.pid[j] = w.submit(progs[j], opts);
        }
        // One step at a time, each timed, sorted by what the lock stats say it did. Something can
        // always step until the cycles are done (no timer, no other thread): a step that finds
        // nothing runnable means a program failed.
        for (uint64_t iter = 0; !t.all_done(); ++iter) {
          const se::lock_stats a = w.lock_stats();
          const int64_t t0 = now_ns();
          const bool stepped = w.step_one();
          const int64_t dt = now_ns() - t0;
          const se::lock_stats b = w.lock_stats();
          if (b.deadlocks > a.deadlocks)
            detect_ns.push_back(dt);
          else if (b.waits > a.waits)
            queue_ns.push_back(dt);
          if (!stepped) {
            o.fail("stalled: nothing runnable: " + first_failure(w, t));
            break;
          }
          if ((iter & 4095) == 0 && clk::now() > deadline) {
            o.fail("timeout: " + first_failure(w, t));
            break;
          }
        }
        m.end();
        o.steps_total = w.total_steps() - steps0;
        int64_t dead = 0;
        for (std::size_t j = 0; j < t.pid.size(); ++j) {
          if (!t.finish_ns[j])
            continue;
          const auto *v = std::get_if<int64_t>(&t.result[j].v);
          if (!v)
            o.fail("program " + istr(int64_t(j)) + " returned " + se::to_string(t.result[j]));
          else if (j + 1 < t.pid.size())
            dead += *v;
          else if (*v != cycles)
            o.fail("the coordinator returned " + istr(*v) + ", expected " + istr(cycles));
        }
        const se::lock_stats s = w.lock_stats();
        if (dead != cycles || s.deadlocks - s0.deadlocks != uint64_t(cycles))
          o.fail("caught " + istr(dead) + " DeadlockErrors, the manager counted " +
                 istr(int64_t(s.deadlocks - s0.deadlocks)) + "; expected " + istr(cycles));
        if (s.queued != std::size_t(q))
          o.fail(istr(int64_t(s.queued)) + " requests queued after the cycles, expected " +
                 istr(q));
        o.iterations = cycles;
        o.programs = int64_t(progs.size());
        o.extra.i("deadlocks", int64_t(s.deadlocks - s0.deadlocks))
            .i("ns_per_detection", median_of(detect_ns))
            .raw("detection_step_ns", percentiles(detect_ns).str())
            .raw("queue_step_ns", percentiles(queue_ns).str())
            .d("ns_per_cycle", double(m.wall()) / double(cycles));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.inherit";
    sc.what = "priority inversion under priority_rr: a low holder (10) parked in its section, a "
              "high waiter (-10) queued behind it, m medium spinners (0); the holder released "
              "into a section of `section` loop iterations, `samples` times a rep. wait_ns runs "
              "from the release to the waiter's grant, section_ns is the holder's section, and "
              "wait_p99_over_section their ratio (gate with inherit=on: at most 2). inherit=off "
              "is the manager without inheritance (a test-only switch): there the spinners, "
              "which stop 50 ms after the release, starve the holder, and starved counts the "
              "waits that lasted that window";
    sc.executors = {"async"};
    sc.sizes = {{"m", {"0", "1", "8"}}, {"inherit", {"on", "off"}}, {"policy", {"priority_rr"}},
                {"section", {"2000"}},  {"samples", {"20"}},        {"driver", {"spin"}}};
    sc.smoke = {{"m", {"0", "2"}},    {"inherit", {"on", "off"}}, {"policy", {"priority_rr"}},
                {"section", {"200"}}, {"samples", {"3"}},         {"driver", {"spin"}}};
    sc.run = [](point_ctx &pc) {
      const int64_t spinners_n = std::max<int64_t>(0, pc.i("m"));
      const int64_t section = std::max<int64_t>(1, pc.i("section"));
      const int64_t samples = std::max<int64_t>(1, pc.i("samples"));
      constexpr int64_t kWindowNs = 50'000'000; // the spinners stop this long after the release
      world_opts wo = world_opts::of(pc);
      wo.locks = "private";
      const se::value_t holder = se::parse(
          "(with-lock \"bench.pi.k\" (msg-recv \"bench.pi.go\") (bench-sec 0) (set j 0) (while (< "
          "j " +
          istr(section) + ") (set j (+ j 1))) (bench-sec 1))");
      const se::value_t waiter = se::parse("(with-lock \"bench.pi.k\" (bench-got))");
      const se::value_t spinner =
          se::parse("(begin (set i 0) (while (bench-spinning) (set i (+ i 1))) i)");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        // What the natives record, declared before the world, whose natives point at them.
        int64_t got_ns = 0, sec0 = 0, sec1 = 0, spin_until = INT64_MAX;
        std::vector<int64_t> waits, sections;
        world w(pc.executor, app.get(), wo);
        se::builtins::register_fn(w.env, "bench-got", [&](std::span<const se::value_t>) {
          got_ns = now_ns();
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-sec", [&](std::span<const se::value_t> a) {
          (int_arg(a, 0, 0) ? sec1 : sec0) = now_ns();
          return se::value_t(int64_t(0));
        });
        se::builtins::register_fn(w.env, "bench-spinning", [&](std::span<const se::value_t>) {
          return se::value_t(now_ns() < spin_until);
        });
        const auto submit = [&](const se::value_t &ast, int priority) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.priority = priority;
          return w.submit(ast, opts);
        };
        const auto parked = [&](int pid, bool on_lock) {
          const auto i = w.info(pid);
          if (!i || i->status != se::process_status::waiting)
            return false;
          const bool lock_wait = i->waiting_on && i->waiting_on->rfind("lock ", 0) == 0;
          return on_lock ? lock_wait : i->locks_held > 0 && !lock_wait;
        };
        const auto finished = [&](int pid) {
          const auto i = w.info(pid);
          return !i || se::is_finished(i->status);
        };
        drive_cfg d = driver_of(pc);
        d.slice_steps = 200; // done() is read between slices: keep the spinners' overshoot small
        const se::lock_stats s0 = w.lock_stats();
        std::string why;
        m.begin();
        for (int64_t k = 0; k < samples && why.empty(); ++k) {
          spin_until = INT64_MAX;
          const int l = submit(holder, 10);
          why = drive(w, d, [&] { return parked(l, false); }, [] {});
          if (!why.empty())
            break;
          std::vector<int> spinning;
          for (int64_t j = 0; j < spinners_n; ++j)
            spinning.push_back(submit(spinner, 0));
          const int h = submit(waiter, -10);
          why = drive(w, d, [&] { return parked(h, true); }, [] {});
          if (!why.empty())
            break;
          const int64_t release = now_ns();
          spin_until = release + kWindowNs;
          w.base().deliver_to_receivers("bench.pi.go", se::value_t(int64_t(1)));
          why = drive(w, d, [&] { return finished(h); }, [] {});
          if (!why.empty())
            break;
          waits.push_back(got_ns - release);
          sections.push_back(sec1 - sec0);
          spin_until = 0;
          why = drive(
              w, d,
              [&] {
                if (!finished(l))
                  return false;
                for (int pid : spinning)
                  if (!finished(pid))
                    return false;
                return true;
              },
              [] {});
        }
        m.end();
        if (!why.empty()) {
          o.fail(why);
          for (const se::process_info &pi : w.base().list_processes())
            w.kill(pi.pid);
          return;
        }
        int64_t starved = 0;
        for (const int64_t v : waits)
          starved += v >= kWindowNs;
        std::vector<int64_t> ws = waits, ss = sections;
        std::sort(ws.begin(), ws.end());
        std::sort(ss.begin(), ss.end());
        const se::lock_stats s = w.lock_stats();
        o.iterations = samples;
        o.programs = 2 + spinners_n;
        o.extra.raw("wait_ns", percentiles(waits).str())
            .raw("section_ns", percentiles(sections).str())
            .d("wait_p99_over_section",
               double(pct_at(ws, 0.99)) / double(std::max<int64_t>(1, pct_at(ss, 0.50))))
            .i("starved", starved)
            .i("relevels", int64_t(s.relevels - s0.relevels));
      });
    };
    all.push_back(std::move(sc));
  }
  {
    scenario sc;
    sc.name = "lock.cross_thread";
    sc.what = "t async schedulers, each pumped on a thread of its own as pycvc's Exec::run pumps "
              "it, their homes attached cross_thread to one shared-mode manager; each runs a loop "
              "of sections of `section_ns` of calibrated CPU work: keys=disjoint locks a key of "
              "its own per thread (`work_ms` of sections each), keys=hot one key for every thread "
              "(`handoffs` sections in all). In every rep the same loop without with-lock runs "
              "first on the same schedulers, so ratio_to_nolock (locked throughput over unlocked) "
              "comes from one rep (gate: disjoint, 3 us sections, t=4, at least 0.9); hot times "
              "each cross-thread handoff, from the holder's last form to the next holder's first "
              "(gate: p50 at most 50 us). Decides whether the manager needs sharding (design 3.3)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8"}},
                {"keys", {"disjoint", "hot"}},
                {"section_ns", {"300", "3000", "30000"}},
                {"work_ms", {"20"}},
                {"handoffs", {"2000"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"keys", {"disjoint", "hot"}},
                {"section_ns", {"3000"}},
                {"work_ms", {"1"}},
                {"handoffs", {"40"}}};
    sc.spawns_threads = true;
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::clamp<int64_t>(pc.i("t"), 1, int64_t(xt_clocks::homes));
      const bool hot = pc.s("keys") == "hot";
      const int64_t section_ns = std::max<int64_t>(1, pc.i("section_ns"));
      // Sections per thread: work_ms of work on a key of its own; on the hot key, where every
      // section waits for the others', `handoffs` sections in all.
      const int64_t per = hot ? std::max<int64_t>(1, pc.i("handoffs") / nt)
                              : std::max<int64_t>(1, pc.i("work_ms") * 1'000'000 / section_ns);
      // A section's work, calibrated once per point on the driver thread.
      const double ns_per_round = burn_ns_per_round();
      const uint64_t rounds =
          uint64_t(std::max<int64_t>(1, std::llround(double(section_ns) / ns_per_round)));
      // Each thread's two loops, parsed per thread so no AST is shared between threads: the
      // sections in a begin (lock.uncontended's method: the same forms as with-lock, so a lock
      // adds no step on the fast path), then with the lock. A hot section is timed by its first
      // form (bench-got) and its last (bench-end).
      std::vector<se::value_t> plain, locked;
      for (int64_t j = 0; j < nt; ++j) {
        plain.push_back(se::parse(loop_src(per, "", "(begin (bench-work))", "i")));
        const std::string section =
            hot ? "(with-lock \"bench.ct.hot\" (bench-got) (bench-work) (bench-end))"
                : "(with-lock \"bench.ct.k" + istr(j) + "\" (bench-work))";
        locked.push_back(se::parse(loop_src(per, "", section, "i")));
      }
      const std::string expect = istr(per);
      // Exec::run's slice (pycvc_exec.cpp) and its longest idle wait.
      static constexpr uint64_t kSliceSteps = 2000000;
      static constexpr double kSliceSeconds = 0.05;
      static constexpr auto kMaxIdleWait = std::chrono::milliseconds(50);
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        struct worker {
          std::thread th;
          int64_t start[2] = {0, 0}, end[2] = {0, 0}; // per run: 0 without the lock, 1 with it
          uint64_t steps[2] = {0, 0};
          bool done[2] = {false, false}; // the loop's on_complete ran, with its result
          se::value_t result[2];
          std::vector<int64_t> handoff, post_to_grant; // hot: per grant reached through the port
          uint64_t x = 0;                              // burn's state: the work, kept
          int eff = -1;
          std::string error;
        };
        // Declared before the worlds, whose natives point at it.
        std::vector<worker> ws(static_cast<std::size_t>(nt));
        se::lock_manager::options lo;
        lo.threading = se::lock_threading::shared;
        world_opts wo;
        wo.locks = "shared";
        wo.manager = std::make_shared<se::lock_manager>(lo);
        std::vector<std::unique_ptr<world>> worlds;
        xt().reset();
        for (int64_t j = 0; j < nt; ++j) {
          worker &me = ws[std::size_t(j)];
          me.x = 0x9e3779b97f4a7c15ull + uint64_t(j);
          if (hot) {
            me.handoff.reserve(std::size_t(per));
            me.post_to_grant.reserve(std::size_t(per));
          }
          worlds.push_back(std::make_unique<world>("async", app.get(), wo));
          world &w = *worlds.back();
          const se::detail::home_id home = w.async->locks()->id();
          if (home >= xt_clocks::homes) {
            o.fail("home id " + istr(int64_t(home)) + " is past the bench's table");
            return;
          }
          se::builtins::register_fn(w.env, "bench-work",
                                    [&me, rounds](std::span<const se::value_t>) {
                                      me.x = burn(rounds, me.x);
                                      return se::value_t(int64_t(0));
                                    });
          // A grant whose wake came through this home's port: the handoff from the previous
          // holder's last form (bench-end), and from the wake's post (xt_note).
          se::builtins::register_fn(w.env, "bench-got", [&me, home](std::span<const se::value_t>) {
            const int64_t now = now_ns();
            if (const int64_t posted = xt().posted[home].exchange(0, std::memory_order_acq_rel)) {
              me.handoff.push_back(now - xt().last_end.load(std::memory_order_acquire));
              me.post_to_grant.push_back(now - posted);
            }
            return se::value_t(int64_t(0));
          });
          se::builtins::register_fn(w.env, "bench-end", [](std::span<const se::value_t>) {
            xt().last_end.store(now_ns(), std::memory_order_release);
            return se::value_t(int64_t(0));
          });
        }
        // Each run: every thread submits its loop and counts itself ready; the driver releases
        // them together (go) and waits until each has finished; a failure stops the others.
        std::atomic<int64_t> ready{0};
        std::atomic<int> go{0};
        std::atomic<bool> stop{false};
        std::mutex mu;
        std::condition_variable cv;
        int64_t finished = 0; // guarded by mu
        const auto deadline = clk::now() + std::chrono::duration<double>(pc.cfg.timeout);
        const auto work = [&](std::size_t j) {
          worker &me = ws[j];
          world &w = *worlds[j];
          se::async_scheduler &a = *w.async;
          for (int run = 0; run < 2; ++run) {
            bool &done = me.done[run];
            se::value_t &result = me.result[run];
            int pid = -1;
            uint64_t steps0 = 0;
            try {
              if (me.error.empty() && !stop.load()) {
                se::execute_options opts;
                opts.env = w.process_env("extend");
                opts.on_complete = [&me, run](se::value_t v) {
                  me.result[run] = std::move(v);
                  me.done[run] = true;
                };
                pid = a.execute(run ? locked[j] : plain[j], opts);
                steps0 = a.get_stats().total_steps;
              }
            } catch (const std::exception &e) {
              me.error = std::string("submit: ") + e.what();
            }
            ready.fetch_add(1);
            while (go.load(std::memory_order_acquire) <= run && !stop.load())
              std::this_thread::yield();
            me.start[run] = now_ns();
            // As Exec::run pumps: the ingress and the lock port first, a slice while anything
            // is runnable, else a wait for work (a post from another home's thread ends it).
            try {
              while (pid >= 0 && !done && me.error.empty() && !stop.load()) {
                a.drain_ingress();
                a.wake_awaiting();
                if (a.has_runnable())
                  a.sync_run_steps(kSliceSteps, kSliceSeconds);
                if (done)
                  break;
                if (clk::now() > deadline) {
                  me.error = "timeout: " + end_reason(w, pid);
                  break;
                }
                if (!a.has_runnable())
                  a.wait_for_work(clk::now() + kMaxIdleWait);
              }
            } catch (const std::exception &e) {
              me.error = std::string("exception: ") + e.what();
            }
            me.end[run] = now_ns();
            if (pid >= 0) {
              me.steps[run] = a.get_stats().total_steps - steps0;
              if (done && me.error.empty() && se::to_string(result) != expect)
                me.error = "returned " + se::to_string(result) + ", expected " + expect;
              else if (!done && me.error.empty() && !stop.load())
                me.error = end_reason(w, pid);
              if (done)
                a.reap(pid);
            }
            if (!me.error.empty())
              stop.store(true);
            if (run == 1)
              me.eff = current_cpu_efficiency();
            {
              std::lock_guard<std::mutex> lk(mu);
              ++finished;
            }
            cv.notify_one();
          }
        };
        // Joins the threads before the worlds go, whatever ends the rep.
        struct joiner {
          std::vector<worker> &ws;
          std::atomic<bool> &stop;
          ~joiner() {
            stop.store(true);
            for (worker &w : ws)
              if (w.th.joinable())
                w.th.join();
          }
        } join_all{ws, stop};
        {
          unpinned_scope u;
          for (std::size_t j = 0; j < ws.size(); ++j)
            ws[j].th = std::thread(work, j);
        }
        int64_t t0[2] = {0, 0};
        se::lock_stats s0, s1;
        std::optional<xt_hooks_scope> hooks;
        for (int run = 0; run < 2; ++run) {
          while (ready.load() < (run + 1) * nt)
            std::this_thread::yield();
          if (run == 1) {
            s0 = wo.manager->stats();
            if (hot)
              hooks.emplace(*wo.manager);
            m.begin();
          }
          t0[run] = now_ns();
          go.store(run + 1, std::memory_order_release);
          {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return finished >= (run + 1) * nt; });
          }
          if (run == 1) {
            m.end();
            hooks.reset();
            s1 = wo.manager->stats();
          }
        }
        for (worker &w : ws)
          w.th.join();
        for (const worker &w : ws)
          if (!w.error.empty())
            o.fail(w.error);
        // Each run's span: from the release to the last thread's end.
        int64_t span[2] = {0, 0};
        uint64_t steps[2] = {0, 0};
        std::vector<int64_t> handoff, post_to_grant, plain_per_section;
        int on_low = 0, top = -1;
        for (const worker &w : ws)
          top = std::max(top, w.eff);
        for (const worker &w : ws) {
          for (int run = 0; run < 2; ++run) {
            span[run] = std::max(span[run], w.end[run] - t0[run]);
            steps[run] += w.steps[run];
          }
          plain_per_section.push_back((w.end[0] - w.start[0]) / per);
          handoff.insert(handoff.end(), w.handoff.begin(), w.handoff.end());
          post_to_grant.insert(post_to_grant.end(), w.post_to_grant.begin(), w.post_to_grant.end());
          if (w.eff >= 0 && w.eff < top)
            ++on_low;
        }
        const int64_t sections = nt * per;
        const int64_t grants = int64_t(s1.grants - s0.grants);
        if (o.ok && (grants != sections || s1.holds || s1.queued ||
                     (!hot && (s1.waits != s0.waits ||
                               s1.fast_grants - s0.fast_grants != uint64_t(sections)))))
          o.fail("lock stats: " + istr(grants) + " grants (" +
                 istr(int64_t(s1.fast_grants - s0.fast_grants)) + " fast), " +
                 istr(int64_t(s1.waits - s0.waits)) + " waits, " + istr(int64_t(s1.holds)) +
                 " held, " + istr(int64_t(s1.queued)) + " queued; expected " + istr(sections) +
                 (hot ? " grants" : " fast grants and no wait"));
        // Every post was one grant's wake, and its section timed the handoff.
        const int64_t posts = int64_t(s1.posts - s0.posts);
        if (o.ok && int64_t(handoff.size()) != posts)
          o.fail("timed " + istr(int64_t(handoff.size())) + " handoffs for " + istr(posts) +
                 " posts");
        o.programs = nt;
        o.iterations = sections;
        o.steps_total = steps[1];
        o.extra.i("sections_per_thread", per)
            .i("section_rounds", int64_t(rounds))
            .d("burn_ns_per_round", ns_per_round)
            .d("section_cal_ns", double(rounds) * ns_per_round)
            .i("nolock_ns", span[0])
            .i("locked_ns", span[1])
            .d("ratio_to_nolock", span[1] > 0 ? double(span[0]) / double(span[1]) : 0.0)
            .d("sections_per_s", span[1] > 0 ? double(sections) * 1e9 / double(span[1]) : 0.0)
            .d("nolock_sections_per_s",
               span[0] > 0 ? double(sections) * 1e9 / double(span[0]) : 0.0)
            .d("ns_per_lock", double(span[1] - span[0]) / double(per))
            .i("nolock_thread_ns_per_section", median_of(plain_per_section))
            .i("nolock_steps", int64_t(steps[0]))
            .d("steps_per_lock", (double(steps[1]) - double(steps[0])) / double(sections))
            .i("grants", grants)
            .i("waits", int64_t(s1.waits - s0.waits))
            .i("posts", posts)
            .i("threads_on_lower_efficiency_class", on_low);
        if (const auto mw = mutex_wait_between(s0, s1))
          o.extra.i("mutex_waits", mw->first)
              .i("mutex_wait_ns", mw->second)
              .d("mutex_wait_ns_per_lock", double(mw->second) / double(sections));
        if (!handoff.empty())
          o.extra.i("handoffs", int64_t(handoff.size()))
              .i("handoff_p50_ns", median_of(handoff))
              .raw("handoff_ns", percentiles(handoff).str())
              .raw("post_to_grant_ns", percentiles(post_to_grant).str());
      });
    };
    all.push_back(std::move(sc));
  }
  // mt.groups.locks: groups on the app's exec_pool taking with-lock on keys of their own, against
  // the same work without it in the same rep (td 6.3's Stage 2 row; threaded Stage 2's S2c.6;
  // recorded by S2c's decision D1: its 5% gate moved to L1 sharding's item).
  {
    scenario sc;
    sc.name = "mt.groups.locks";
    sc.what = "G exec_groups on the app's exec_pool, t pumping threads as mt.groups' "
              "(pump=fork_join: pump_all rounds on t - 1 workers and the caller; pump=continuous: "
              "the groups attached to t workers, none at t=1), each running `work_ms` of sections "
              "of `section_ns` of lock.cross_thread's calibrated CPU work (its xorshift rounds, in "
              "a native) in a loop, each section in with-lock on a key of its group's own (k "
              "under the group's chroot, bench.gl.g<k>): disjoint keys. In every rep the same "
              "loops run first with begin for with-lock (the same steps on the fast path), so "
              "ratio_to_nolock (the no-lock run's time over the locked run's) comes from one rep; "
              "the app's lock manager is shared at every t. extra.sections_per_s, "
              "extra.ns_per_lock (the time the locks added, over the sections each pumping thread "
              "ran), the manager's grants, waits, posts and mutex waits, and the pool's counters. "
              "Recorded (S2c; td 6.3's 5% gate moved to L1 sharding's item)";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2", "4", "8"}},
                {"groups", {"8"}},
                {"section_ns", {"300", "3000", "30000"}},
                {"work_ms", {"20"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.smoke = {{"t", {"1", "2"}},
                {"groups", {"2"}},
                {"section_ns", {"3000"}},
                {"work_ms", {"1"}},
                {"pump", {"fork_join", "continuous"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string pump = pc.s("pump", "fork_join");
      if (pump == "fork_join" || pump == "continuous")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: pump=%s is not fork_join or continuous\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(), pump.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), ng = std::max<int64_t>(1, pc.i("groups"));
      const int64_t section_ns = std::max<int64_t>(1, pc.i("section_ns"));
      const int64_t per = std::max<int64_t>(1, pc.i("work_ms") * 1'000'000 / section_ns);
      const bool continuous = pc.s("pump", "fork_join") == "continuous";
      // A section's work, calibrated once per point on the driver thread (lock.cross_thread's).
      const double ns_per_round = burn_ns_per_round();
      const uint64_t rounds =
          uint64_t(std::max<int64_t>(1, std::llround(double(section_ns) / ns_per_round)));
      // Every group's two loops, one AST each (a group's execute copies it): the key is relative
      // to the group's chroot, so the same text locks a key of each group's own.
      const std::vector<se::value_t> plain{
          se::parse(loop_src(per, "", "(begin (bench-work))", "i"))};
      const std::vector<se::value_t> locked{
          se::parse(loop_src(per, "", "(with-lock \"k\" (bench-work))", "i"))};
      const std::vector<std::string> expect{istr(per)};
      auto app = make_app();
      cvc::state &root = cvc::state::instance(*app);
      // Groups on several threads lock through one manager: the shared one at every t, as
      // mt.groups.locks.isolated sets it, so t=1 measures the same lock path.
      root("state_exec.locks.threading").value(std::string("shared"));
      pool_point pp(*app, pool_workers_for(nt, continuous), pc);
      // Each group's burn state, on a cache line of its own: written by its sections on whichever
      // thread pumps the group (under its token), read by nobody; it keeps the work.
      struct alignas(64) burn_state {
        uint64_t x = 0;
      };
      std::vector<burn_state> xs(static_cast<std::size_t>(ng));
      // Each group's intrinsics (with-lock among them) over the frozen builtins, in a context of
      // its own chrooted at bench.gl.g<k>, and its bench-work.
      std::deque<se::intrinsics_context> ctx;
      const group_set groups(*app, ng, [&](int64_t k) {
        se::intrinsics_context &c = ctx.emplace_back();
        c.root = &root;
        c.proc = se::make_process();
        c.proc->pid = 0;
        c.pid = 0;
        c.uid = "bench";
        c.cluster_id = "local";
        c.node_id = "local";
        se::apply_chroot(c, root, "bench.gl.g" + istr(k));
        se::environment_ptr env = se::environment::extend(se::frozen_builtins(*app));
        se::register_intrinsics(env, &c);
        uint64_t &x = xs[std::size_t(k)].x;
        x = 0x9e3779b97f4a7c15ull + uint64_t(k);
        se::builtins::register_fn(env, "bench-work", [&x, rounds](std::span<const se::value_t>) {
          x = burn(rounds, x);
          return se::value_t(int64_t(0));
        });
        return env;
      });
      for (int64_t k = 0; k < ng; ++k)
        ctx[std::size_t(k)].sched = &groups.gs[std::size_t(k)]->sched();
      std::optional<attached_groups> attached; // continuous: for the point, by this thread
      if (continuous)
        attached.emplace(pp.pool, groups.gs);
      const std::shared_ptr<se::lock_manager> locks = app->lock_manager();
      // The threads that pump the groups: fork-join the workers and the caller, continuous the
      // workers (the caller alone with none); no more than the groups.
      const unsigned workers = pp.pool.threads();
      const int64_t pumping =
          std::min<int64_t>(ng, continuous ? int64_t(std::max(1u, workers)) : int64_t(workers) + 1);
      const auto run = [&](const std::vector<se::value_t> &asts, meter *m, groups_out &out) {
        return continuous
                   ? run_attached(pp.pool, groups.gs, asts, expect, {1}, pc.cfg.timeout, m, out)
                   : run_groups(pp.pool, groups.gs, asts, expect, {1}, pc.cfg.timeout, m, out);
      };
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        // The no-lock run, then the locked run, measured.
        groups_out nolock_out, out;
        const int64_t nolock_ns = run(plain, nullptr, nolock_out);
        if (!nolock_out.error.empty())
          o.fail("the no-lock run: " + nolock_out.error);
        const se::lock_stats l0 = locks->stats();
        const cvc::pool_stats s0 = pp.pool.stats();
        const int64_t locked_ns = run(locked, &m, out);
        const cvc::pool_stats s1 = pp.pool.stats();
        const se::lock_stats l1 = locks->stats();
        if (!out.error.empty())
          o.fail(out.error);
        // Every section granted once, nothing left held or queued; disjoint keys never wait.
        const int64_t sections = ng * per;
        const int64_t grants = int64_t(l1.grants - l0.grants);
        const int64_t waits = int64_t(l1.waits - l0.waits);
        if (o.ok && (grants != sections || l1.holds || l1.queued || waits != 0))
          o.fail("lock stats: " + istr(grants) + " grants, " + istr(waits) + " waits, " +
                 istr(int64_t(l1.holds)) + " held, " + istr(int64_t(l1.queued)) +
                 " queued; expected " + istr(sections) + " grants and no wait");
        o.programs = ng;
        o.iterations = sections;
        o.steps_total = out.steps;
        o.extra.i("sections_per_group", per)
            .i("section_rounds", int64_t(rounds))
            .d("burn_ns_per_round", ns_per_round)
            .d("section_cal_ns", double(rounds) * ns_per_round)
            .i("nolock_ns", nolock_ns)
            .i("locked_ns", locked_ns)
            .d("ratio_to_nolock", locked_ns > 0 ? double(nolock_ns) / double(locked_ns) : 0.0)
            .d("sections_per_s", locked_ns > 0 ? double(sections) * 1e9 / double(locked_ns) : 0.0)
            .d("nolock_sections_per_s",
               nolock_ns > 0 ? double(sections) * 1e9 / double(nolock_ns) : 0.0)
            .i("pumping_threads", pumping)
            .d("ns_per_lock", double(locked_ns - nolock_ns) * double(pumping) / double(sections))
            .i("nolock_steps", int64_t(nolock_out.steps))
            .d("steps_per_lock", (double(out.steps) - double(nolock_out.steps)) / double(sections))
            .i("grants", grants)
            .i("fast_grants", int64_t(l1.fast_grants - l0.fast_grants))
            .i("waits", waits)
            .i("posts", int64_t(l1.posts - l0.posts))
            .i("pool_threads", int64_t(workers))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("helper_wakes", int64_t(s1.helper_wakes - s0.helper_wakes))
            .i("effective_threads", s1.effective_threads)
            .i("rounds", int64_t(out.rounds))
            .i("caller_cpu", pp.caller_cpu);
        if (const auto mw = mutex_wait_between(l0, l1))
          o.extra.i("mutex_waits", mw->first)
              .i("mutex_wait_ns", mw->second)
              .d("mutex_wait_ns_per_lock", double(mw->second) / double(sections));
        if (continuous)
          stage2_extras(o.extra, s0, s1);
      });
    };
    all.push_back(std::move(sc));
  }
  // N. prio.*: priority changes (docs/STATE_EXEC_LOCKS.md 7 and 11.2).
  {
    scenario sc;
    sc.name = "prio.set";
    sc.what = "one process's priority flipped `changes` times between its level and the next, "
              "n ready processes queued on `levels` levels, through the scheduler's checked call "
              "(set_priority_checked, what set-priority makes once it has read its arguments): "
              "ns_per_change, the permission check and the re-level in the run queue; and "
              "ns_per_pick, the pick a step makes over those levels, timed on a process table of "
              "the same shape (pick_first under priority, the round-robin pick under rr)";
    sc.executors = both_sched;
    sc.sizes = {{"n", {"1", "1000"}},
                {"policy", {"rr", "priority"}},
                {"levels", {"1", "40"}},
                {"changes", {"100000"}}};
    sc.smoke = {{"n", {"1", "50"}},
                {"policy", {"rr", "priority"}},
                {"levels", {"1", "40"}},
                {"changes", {"2000"}}};
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      if (pc.i("levels") <= pc.i("n"))
        return true;
      std::printf("  %-28s %-9s %-34s skipped: %s processes fill fewer than %s levels\n",
                  pc.sc.name.c_str(), exec.c_str(), params_text(pc.params).c_str(),
                  pc.s("n").c_str(), pc.s("levels").c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t n = std::max<int64_t>(1, pc.i("n"));
      const int64_t levels = std::clamp<int64_t>(pc.i("levels"), 1, 40);
      // Even, so the flipped process ends at its own level.
      const int64_t changes = std::max<int64_t>(2, pc.i("changes")) & ~int64_t(1);
      // Process j's level: 0 for all, or -20 + j mod levels. The flipped process is the first,
      // at its floor (its submit priority): lowered by one and raised back, a pair at a time.
      const auto level = [levels](int64_t j) { return levels == 1 ? 0 : int(-20 + j % levels); };
      const world_opts wo = world_opts::of(pc);
      const se::value_t parked = se::parse("(msg-recv \"bench.prio.never\")");
      auto app = make_app();
      pc.reps([&](meter &m, rep_out &o) {
        world w(pc.executor, app.get(), wo);
        std::vector<int> pids;
        for (int64_t j = 0; j < n; ++j) {
          se::execute_options opts;
          opts.env = w.process_env("extend");
          opts.priority = level(j);
          pids.push_back(w.submit(parked, opts));
        }
        se::scheduler_base &s = w.base();
        const int me = pids[0], at = level(0);
        int64_t refused = 0;
        m.begin();
        for (int64_t k = 0; k < changes; k += 2) {
          refused += s.set_priority_checked(me, me, at + 1) != se::priority_change::applied;
          refused += s.set_priority_checked(me, me, at) != se::priority_change::applied;
        }
        m.end();
        if (refused)
          o.fail(istr(refused) + " of " + istr(changes) + " changes were not applied");
        const std::optional<se::priority_info> pi = s.get_priority(me);
        if (!pi || pi->base != at)
          o.fail("the flipped process did not end at its own level");
        if (!s.check_tables())
          o.fail("the process table's check failed after the changes");
        for (const int pid : pids)
          w.kill(pid);
        // The pick, on a table of the same shape (the schedulers' own is private), `changes`
        // times. The pids picked are summed so the loop is not optimized away.
        se::detail::process_table table(wo.policy != se::scheduling_policy::round_robin);
        for (int64_t j = 0; j < n; ++j) {
          se::process_ptr p = se::make_process();
          p->pid = int(j + 1);
          p->priority = level(j);
          p->status = se::process_status::ready;
          table.insert(std::move(p));
        }
        const bool first = wo.policy == se::scheduling_policy::priority;
        int rr = 0;
        int64_t picked = 0;
        const int64_t t0 = now_ns();
        for (int64_t k = 0; k < changes; ++k) {
          const se::process_ptr *pp = first ? table.pick_first() : table.pick_round_robin(rr);
          picked += pp ? (*pp)->pid : 0;
        }
        const int64_t pick_ns = now_ns() - t0;
        if (picked < changes)
          o.fail("a pick found no process");
        o.iterations = changes;
        o.programs = n;
        o.extra.d("ns_per_change", double(m.wall()) / double(changes))
            .d("ns_per_pick", double(pick_ns) / double(changes));
      });
    };
    all.push_back(std::move(sc));
  }
  // prio.groups_weighted: busy groups at best priorities 0 and 10 on fewer workers than groups,
  // the pool's weights on and off (td 6.3's Stage 2 row, S2-Q13; threaded Stage 2's S2c.6).
  {
    scenario sc;
    sc.name = "prio.groups_weighted";
    sc.what = "2t exec_groups under the priority policy, each one busy process ((while #t nil)), t "
              "of them at priority 0 and t at 10, attached to a pool of t workers in continuous "
              "mode on the pool's own pump budget (t=1: two groups on one worker; t=2: four at 0, "
              "0, 10, 10 on two workers; td 6.3), weights=on|off its priority_weights. Each rep "
              "counts each group's steps over `window_ms` (every group runs the same loop, so a "
              "step is the same work): extra.share_ratio, the 0 groups' steps over the 10 "
              "groups'; extra.expected, the CFS ratio weight_of(0) / weight_of(10) (about 9.3; "
              "the two kinds are as many, so the counts cancel); extra.share_over_expected (gate: "
              "0.8 to 1.2 at weights=on; weights=off recorded); extra.runnable_groups (those that "
              "published a runnable process at their priority at the window's end), extra.workers "
              "and extra.excess_groups (the runnable groups less the threads pumping them: the "
              "workers, or the caller alone with none), below 1 a point where the weights cannot "
              "matter; each group's steps and pumps, and the pool's counters";
    sc.executors = {"async"};
    sc.sizes = {{"t", {"1", "2"}}, {"weights", {"on", "off"}}, {"window_ms", {"1000"}}};
    sc.smoke = {{"t", {"1", "2"}}, {"weights", {"on", "off"}}, {"window_ms", {"100"}}};
    sc.spawns_threads = true;
    sc.accept = [](const std::string &exec, const point_ctx &pc) {
      const std::string weights = pc.s("weights");
      if (weights == "on" || weights == "off")
        return true;
      std::printf("  %-28s %-9s %-34s skipped: weights=%s is not on or off\n", pc.sc.name.c_str(),
                  exec.c_str(), params_text(pc.params).c_str(), weights.c_str());
      return false;
    };
    sc.run = [](point_ctx &pc) {
      const int64_t nt = std::max<int64_t>(1, pc.i("t")), ng = 2 * nt;
      const bool weights = pc.s("weights") == "on";
      const auto window = std::chrono::milliseconds(std::max<int64_t>(1, pc.i("window_ms")));
      // Groups 0 to t - 1 at priority 0, t to 2t - 1 at 10.
      const auto prio_of = [nt](int64_t k) { return k < nt ? 0 : 10; };
      // Each group's share goes as its weight (CFS), and there are as many 0 groups as 10 groups.
      const int w0 = se::detail::weight_of(0), w10 = se::detail::weight_of(10);
      const double expected = double(w0) / double(w10);
      auto app = make_app();
      cvc::state::instance (*app)("state_exec.policy").value(std::string("priority"));
      // The app's pool, built as pool_point builds one (before any group, unpinned), with t
      // workers and the weights as the point says.
      cvc::exec_pool &built = [&]() -> cvc::exec_pool & {
        unpinned_scope u;
        cvc::pool_options po;
        po.threads = static_cast<unsigned>(nt);
        po.priority_weights = weights;
        return app->exec_pool(po);
      }();
      pool_point pp(built, pc);
      // Each group's counts, written by its pump hook on whichever thread pumps it (holding the
      // group's token) and read by the driver: the steps the group had run when its latest pump
      // began, and its pumps. Declared before the groups, whose hooks point at them.
      struct counts {
        std::atomic<uint64_t> steps{0}, pumps{0};
      };
      const auto count = std::make_unique<counts[]>(static_cast<std::size_t>(ng));
      const se::value_t busy = se::parse("(while #t nil)");
      std::vector<std::unique_ptr<se::exec_group>> owned;
      std::vector<se::exec_group *> gs;
      for (int64_t k = 0; k < ng; ++k) {
        se::exec_group::options o;
        o.name = "bench.gw.g" + istr(k);
        o.app = app.get();
        o.coverage = bench_coverage();
        o.pump_hook_for_test = [c = &count[std::size_t(k)]](se::exec_group &g) {
          c->steps.store(g.sched().get_stats().total_steps, std::memory_order_relaxed);
          c->pumps.fetch_add(1, std::memory_order_relaxed);
        };
        owned.push_back(std::make_unique<se::exec_group>(std::move(o)));
        gs.push_back(owned.back().get());
        se::execute_options eo;
        eo.priority = prio_of(k);
        gs.back()->execute(busy, eo);
      }
      attached_groups attached(pp.pool, gs);
      const unsigned workers = pp.pool.threads();
      // This thread drives the pool until `done` or `until`: with workers pump_host has nothing
      // to pump and it waits; with none it pumps every group itself.
      const auto drive_until = [&](const auto &done, clk::time_point until) {
        while (!done() && clk::now() < until)
          if (!pp.pool.pump_host(1e-3))
            pp.pool.wait_for_work(1e-3);
        return done();
      };
      const auto read = [&](std::vector<int64_t> &steps, std::vector<int64_t> &pumps) {
        for (std::size_t k = 0; k < std::size_t(ng); ++k) {
          steps[k] = int64_t(count[k].steps.load(std::memory_order_relaxed));
          pumps[k] = int64_t(count[k].pumps.load(std::memory_order_relaxed));
        }
      };
      pc.reps([&](meter &m, rep_out &o) {
        m.widen = false; // the workers keep their CPUs (Linux)
        // Every group pumped twice before the first window: its steps count from a pump's start,
        // and it has published its best_runnable.
        const bool warm = drive_until(
            [&] {
              for (std::size_t k = 0; k < std::size_t(ng); ++k)
                if (count[k].pumps.load(std::memory_order_relaxed) < 2)
                  return false;
              return true;
            },
            clk::now() + std::chrono::duration_cast<clk::duration>(
                             std::chrono::duration<double>(pc.cfg.timeout)));
        if (!warm) {
          o.fail("timeout: a group was not pumped twice");
          return;
        }
        const std::size_t n = static_cast<std::size_t>(ng);
        std::vector<int64_t> steps0(n), pumps0(n), steps(n), pumps(n);
        const cvc::pool_stats s0 = pp.pool.stats();
        m.begin();
        read(steps0, pumps0);
        drive_until([] { return false; }, clk::now() + window);
        read(steps, pumps);
        m.end();
        const cvc::pool_stats s1 = pp.pool.stats();
        for (se::exec_group *g : pp.pool.take_failed())
          o.fail(g->opts().name + " failed: a C++ exception escaped its pump");
        // The window's counts by kind, and the groups runnable at its end: those whose last run
        // loop published a runnable process, at the group's priority.
        int64_t steps_0 = 0, steps_10 = 0, pumps_0 = 0, pumps_10 = 0, runnable = 0;
        for (std::size_t k = 0; k < n; ++k) {
          steps[k] -= steps0[k];
          pumps[k] -= pumps0[k];
          const int prio = prio_of(int64_t(k));
          (prio == 0 ? steps_0 : steps_10) += steps[k];
          (prio == 0 ? pumps_0 : pumps_10) += pumps[k];
          const std::optional<int> best = gs[k]->sched().published().best_runnable;
          if (!best)
            continue;
          ++runnable;
          if (*best != prio)
            o.fail(gs[k]->opts().name + " published best_runnable " + istr(*best) + ", not " +
                   istr(prio));
        }
        // The 10 groups starved in the window: 0, which the gate fails.
        const double share = steps_10 > 0 ? double(steps_0) / double(steps_10) : 0.0;
        o.extra.d("share_ratio", share)
            .d("expected", expected)
            .d("share_over_expected", share / expected)
            .i("weight_0", w0)
            .i("weight_10", w10)
            .i("steps_0", steps_0)
            .i("steps_10", steps_10)
            .i("pumps_0", pumps_0)
            .i("pumps_10", pumps_10)
            .raw("steps_per_group", json_ints(steps))
            .raw("pumps_per_group", json_ints(pumps))
            .i("groups", ng)
            .i("runnable_groups", runnable)
            .i("workers", int64_t(workers))
            .i("excess_groups", runnable - int64_t(std::max(1u, workers)))
            .i("pumps", int64_t(s1.pumps - s0.pumps))
            .i("worker_pumps", int64_t(s1.worker_pumps - s0.worker_pumps))
            .i("effective_threads", s1.effective_threads)
            .i("caller_cpu", pp.caller_cpu);
        stage2_extras(o.extra, s0, s1);
      });
    };
    all.push_back(std::move(sc));
  }
  return all;
}

// ---------------------------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------------------------

bool glob_match(const char *p, const char *s) {
  for (; *p; ++p, ++s) {
    if (*p == '*') {
      for (const char *t = s;; ++t) {
        if (glob_match(p + 1, t))
          return true;
        if (!*t)
          return false;
      }
    }
    if (!*s || (*p != '?' && *p != *s))
      return false;
  }
  return !*s;
}

std::vector<std::string> split(const std::string &s, char c) {
  std::vector<std::string> out;
  std::string cur;
  std::istringstream in(s);
  while (std::getline(in, cur, c))
    if (!cur.empty())
      out.push_back(cur);
  return out;
}

const sizes_t &sizes_for(const scenario &sc, bool smoke) { return smoke ? sc.smoke : sc.sizes; }

std::string sizes_text(const sizes_t &s) {
  std::string t;
  for (const auto &[k, v] : s) {
    std::string vals;
    for (const auto &x : v)
      vals += (vals.empty() ? "" : ",") + x;
    t += (t.empty() ? "" : " ") + k + "=" + vals;
  }
  return t;
}

void usage() {
  std::fprintf(
      stderr,
      "usage: state_exec_bench [--list | --list-json] [--scenario NAME|GLOB]... [--executor E]...\n"
      "         [--reps N] [--warmup N] [--json FILE] [--smoke] [--size KEY=V[,V...]]...\n"
      "         [--pin auto|none|CPU] [--priority high] [--timeout SECONDS]\n"
      "         [--bg-oversubscribe]\n"
      "         [--sample PREFIX [--sample-us N] [--sample-depth N] [--sample-all-reps]]\n"
      "  executors: recursive stackless sync async\n");
}

// A whole non-negative integer argument, or exit 2.
int64_t int_option(const std::string &opt, const std::string &v, int64_t lo) {
  char *end = nullptr;
  errno = 0;
  const long long x = std::strtoll(v.c_str(), &end, 10);
  if (v.empty() || !end || *end || errno || x < lo) {
    std::fprintf(stderr, "state_exec_bench: %s expects an integer >= %lld, got '%s'\n", opt.c_str(),
                 static_cast<long long>(lo), v.c_str());
    std::exit(2);
  }
  return x;
}

double seconds_option(const std::string &opt, const std::string &v) {
  char *end = nullptr;
  const double x = std::strtod(v.c_str(), &end);
  if (v.empty() || !end || *end || !(x > 0)) {
    std::fprintf(stderr, "state_exec_bench: %s expects a positive number, got '%s'\n", opt.c_str(),
                 v.c_str());
    std::exit(2);
  }
  return x;
}

// A --size value as the records will carry it: an integer in canonical form ("010" -> "10"), so
// the JSON stays valid and the same size always reads the same.
std::string canonical_size(const std::string &v) {
  bool digits = !v.empty();
  for (std::size_t i = (v[0] == '-' ? 1 : 0); i < v.size(); ++i)
    digits = digits && v[i] >= '0' && v[i] <= '9';
  if (!digits || v == "-")
    return v;
  return std::to_string(std::strtoll(v.c_str(), nullptr, 10));
}

} // namespace

int main(int argc, char **argv) {
  bench_alloc::install();
  run_config cfg;
  std::vector<std::string> patterns;
  bool list = false, list_json = false;
  std::string pin = "none", priority;
  sampler_opts sampling;
  bool sample_tuned = false; // --sample-us/-depth/-all-reps given
  const std::set<std::string> known_executors = {"recursive", "stackless", "sync", "async"};
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "state_exec_bench: %s needs a value\n", a.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--list")
      list = true;
    else if (a == "--list-json")
      list_json = true;
    else if (a == "--scenario")
      patterns.push_back(value());
    else if (a == "--executor") {
      const std::string e = value();
      if (!known_executors.count(e)) {
        std::fprintf(stderr, "state_exec_bench: unknown executor '%s'\n", e.c_str());
        usage();
        return 2;
      }
      cfg.executors.push_back(e);
    } else if (a == "--reps") {
      cfg.reps = static_cast<int>(int_option(a, value(), 1));
      cfg.reps_set = true;
    } else if (a == "--warmup") {
      cfg.warmup = static_cast<int>(int_option(a, value(), 0));
      cfg.warmup_set = true;
    } else if (a == "--json")
      cfg.json_path = value();
    else if (a == "--smoke")
      cfg.smoke = true;
    else if (a == "--bg-oversubscribe")
      cfg.bg_oversubscribe = true;
    else if (a == "--timeout")
      cfg.timeout = seconds_option(a, value());
    else if (a == "--size") {
      const std::string kv = value();
      const auto eq = kv.find('=');
      if (eq == std::string::npos || eq == 0) {
        std::fprintf(stderr, "state_exec_bench: --size expects KEY=VALUE[,VALUE...]\n");
        return 2;
      }
      std::vector<std::string> vals = split(kv.substr(eq + 1), ',');
      if (vals.empty()) {
        std::fprintf(stderr, "state_exec_bench: --size %s has no values\n", kv.c_str());
        return 2;
      }
      for (auto &v : vals)
        v = canonical_size(v);
      cfg.size_over[kv.substr(0, eq)] = std::move(vals);
    } else if (a == "--pin")
      pin = value();
    else if (a == "--priority")
      priority = value();
    else if (a == "--sample") {
      sampling.prefix = value();
      if (sampling.prefix.empty()) {
        std::fprintf(stderr, "state_exec_bench: --sample needs a non-empty path prefix\n");
        return 2;
      }
    } else if (a == "--sample-us") {
      sampling.interval_us = int_option(a, value(), 100);
      sample_tuned = true;
    } else if (a == "--sample-depth") {
      sampling.depth = static_cast<int>(std::min<int64_t>(int_option(a, value(), 1), 1024));
      sample_tuned = true;
    } else if (a == "--sample-all-reps") {
      sampling.all_reps = true;
      sample_tuned = true;
    } else if (a == "--help" || a == "-h") {
      usage();
      return 0;
    } else {
      std::fprintf(stderr, "state_exec_bench: unknown argument '%s'\n", a.c_str());
      usage();
      return 2;
    }
  }
  if (cfg.smoke) {
    if (!cfg.reps_set)
      cfg.reps = 1;
    if (!cfg.warmup_set)
      cfg.warmup = 0;
  }

  const std::vector<scenario> all = make_scenarios();
  std::vector<const scenario *> chosen;
  for (const scenario &sc : all) {
    bool hit = patterns.empty();
    for (const auto &p : patterns)
      hit = hit || glob_match(p.c_str(), sc.name.c_str());
    if (hit)
      chosen.push_back(&sc);
  }
  if (list || list_json) {
    if (list_json) {
      std::printf("[\n");
      for (std::size_t i = 0; i < chosen.size(); ++i) {
        const scenario &sc = *chosen[i];
        jobj o;
        o.s("name", sc.name).s("what", sc.what);
        std::string ex;
        for (const auto &e : sc.executors)
          if (!e.empty())
            ex += (ex.empty() ? "" : ", ") + json_str(e);
        o.raw("executors", "[" + ex + "]");
        const auto sizes_json = [](const sizes_t &sz) {
          jobj s;
          for (const auto &[k, v] : sz) {
            std::string vals;
            for (const auto &x : v)
              vals += (vals.empty() ? "" : ", ") + (is_integer(x) ? x : json_str(x));
            s.raw(k, "[" + vals + "]");
          }
          return s.str();
        };
        o.raw("sizes", sizes_json(sc.sizes)).raw("smoke", sizes_json(sc.smoke));
        std::string ao;
        for (const auto &k : sc.async_only)
          ao += (ao.empty() ? "" : ", ") + json_str(k);
        o.raw("async_only", "[" + ao + "]");
        jobj vf;
        for (const auto &[k, execs] : sc.varies_for) {
          std::string l;
          for (const auto &e : execs)
            l += (l.empty() ? "" : ", ") + json_str(e);
          vf.raw(k, "[" + l + "]");
        }
        o.raw("varies_for", vf.str());
        if (!sc.bg_calls_key.empty())
          o.s("bg_calls_key", sc.bg_calls_key);
        o.b("spawns_threads", sc.spawns_threads);
        std::printf("  %s%s\n", o.str().c_str(), i + 1 < chosen.size() ? "," : "");
      }
      std::printf("]\n");
      return 0;
    }
    std::printf("%-30s %-22s %s\n", "scenario", "executors", "sizes (default | smoke)");
    for (const scenario *sc : chosen) {
      std::string ex;
      for (const auto &e : sc->executors)
        ex += (ex.empty() ? "" : ",") + (e.empty() ? std::string("-") : e);
      std::printf("%-30s %-22s %s | %s\n", sc->name.c_str(), ex.c_str(),
                  sizes_text(sc->sizes).c_str(), sizes_text(sc->smoke).c_str());
      std::printf("    %s\n", sc->what.c_str());
    }
    return 0;
  }
  if (chosen.empty()) {
    std::fprintf(stderr, "state_exec_bench: no scenario matches\n");
    return 2;
  }

  // Probes that allocate on first use (the thread count's buffer) run once here, so the first
  // measured region doesn't carry their memory.
  (void)thread_count();
  (void)handle_count();
  // The watchdog's thread starts before the driver is pinned (on Linux it would inherit the pin).
  the_watchdog().start();

  cfg.host.logical_cpus = std::thread::hardware_concurrency();
  {
    // The poll1ms driver sleeps for 1 ms when idle, as pycvc's pump does. On Windows that lasts a
    // timer tick (~15.6 ms) unless something raised the timer resolution, so the real figure goes
    // in every record.
    std::vector<int64_t> naps;
    for (int i = 0; i < 5; ++i) {
      const int64_t t0 = now_ns();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      naps.push_back(now_ns() - t0);
    }
    std::sort(naps.begin(), naps.end());
    cfg.host.sleep_1ms_ns = naps[naps.size() / 2];
  }
  // The app's background pool size, for the scenarios with bg_calls_key (app() sizes it to the
  // hardware concurrency). Built before pinning, like every app (make_app).
  {
    cvc::app probe;
    cfg.host.pool_workers = probe.getThreadPoolSize();
  }
  if (sample_tuned && sampling.prefix.empty())
    std::fprintf(stderr, "state_exec_bench: warning: --sample-us, --sample-depth and "
                         "--sample-all-reps do nothing without --sample\n");
  // The sampler's threads start before the driver is pinned, like the watchdog's.
  std::string sample_line;
  if (!sampling.prefix.empty()) {
    sample_line = the_sampler().start(sampling);
    if (!the_sampler().on())
      std::fprintf(stderr, "state_exec_bench: %s\n", sample_line.c_str());
  }
  cfg.host.pinned_cpu = pin_driver(pin);
  cfg.host.pin_how = pinning().how;
  cfg.host.pin_sibling = pinning().sibling;
  if (the_sampler().on())
    sample_line += the_sampler().avoid_cpus(cfg.host.pinned_cpu, cfg.host.pin_sibling);
  if (priority == "high")
    cfg.host.priority = raise_priority();
  else if (!priority.empty() && priority != "normal") {
    std::fprintf(stderr, "state_exec_bench: --priority expects high or normal\n");
    return 2;
  }
  cfg.host.peak_resets = reset_peak_memory();

#if defined(NDEBUG)
  const bool ndebug = true;
#else
  const bool ndebug = false;
#endif
  std::printf("[state_exec_bench] compiler %s | NDEBUG %d | sizeof value_t %zu, process %zu, "
              "eval_frame %zu, evaluator_state %zu, environment %zu, closure %zu, native_fn %zu, "
              "std::string %zu\n",
              compiler_name().c_str(), ndebug ? 1 : 0, sizeof(se::value_t), sizeof(se::process),
              sizeof(se::eval_frame), sizeof(se::evaluator_state), sizeof(se::environment),
              sizeof(se::closure), sizeof(se::native_fn), sizeof(std::string));
  std::printf("[state_exec_bench] logical CPUs %u | driver pinned to %d (%s)%s%s | priority %s | "
              "sleep_for(1ms) takes %.2f ms | app pool %u workers | reps %d, warmup %d%s\n",
              cfg.host.logical_cpus, cfg.host.pinned_cpu, cfg.host.pin_how.c_str(),
              cfg.host.pin_sibling.empty() ? "" : ", SMT sibling ", cfg.host.pin_sibling.c_str(),
              cfg.host.priority.c_str(), double(cfg.host.sleep_1ms_ns) / 1e6, cfg.host.pool_workers,
              cfg.reps, cfg.warmup, cfg.smoke ? " | smoke" : "");
  std::printf("[state_exec_bench] allocations counted: %s | peak memory %s\n", bench_alloc::scope,
              cfg.host.peak_resets ? "reset per sweep point" : "per process (not resettable)");
  if (the_sampler().on())
    std::printf("[state_exec_bench] %s\n", sample_line.c_str());
  std::fflush(stdout);

  std::FILE *json = nullptr;
  if (!cfg.json_path.empty()) {
    json = std::fopen(cfg.json_path.c_str(), "ab");
    if (!json) {
      std::fprintf(stderr, "state_exec_bench: cannot open %s\n", cfg.json_path.c_str());
      return 2;
    }
  }

  for (const auto &[k, v] : cfg.size_over) {
    bool used = false;
    for (const scenario *sc : chosen)
      for (const auto &[sk, sv] : sizes_for(*sc, cfg.smoke))
        used = used || sk == k;
    if (!used)
      std::fprintf(stderr, "state_exec_bench: warning: no chosen scenario has size '%s'\n",
                   k.c_str());
  }
  the_watchdog().set_output(json);

  bool any_failed = false, any_measured = false, any_point = false;
  const auto t_start = clk::now();
  for (const scenario *scp : chosen) {
    const scenario &sc = *scp;
    for (const std::string &exec : sc.executors) {
      sizes_t sizes = sizes_for(sc, cfg.smoke);
      for (auto &[k, v] : sizes)
        if (auto it = cfg.size_over.find(k); it != cfg.size_over.end())
          v = it->second;
      if (!cfg.executors.empty() && !exec.empty() &&
          std::find(cfg.executors.begin(), cfg.executors.end(), exec) == cfg.executors.end())
        continue;
      // The cartesian product of the sweep keys; a key this executor doesn't vary takes its first
      // value and stays out of the params.
      std::vector<params_t> points{{}};
      for (const auto &[k, vals] : sizes) {
        if (!sc.varies(k, exec))
          continue;
        std::vector<params_t> next;
        for (const auto &pt : points)
          for (const auto &v : vals) {
            params_t q = pt;
            q.push_back({k, v});
            next.push_back(std::move(q));
          }
        points = std::move(next);
      }
      for (params_t &pt : points) {
        point_ctx pc{sc, exec, pt, cfg, {}, 0, false};
        // A combination the scenario rules out (an inline kernel on the async scheduler, say) is
        // not a usage error: the runner's --split asks for each combination by itself.
        any_point = true;
        if (sc.accept && !sc.accept(exec, pc))
          continue;
        if (!sc.bg_calls_key.empty() && exec == "async" &&
            pc.s("where", "background") == "background" &&
            pc.i(sc.bg_calls_key) > static_cast<int64_t>(cfg.host.pool_workers)) {
          if (cfg.smoke) {
            // A smoke run checks the path, not the size: clamp to what the pool runs at once
            // (hosted CI runners have 2-4 workers).
            for (auto &[k, v] : pc.params)
              if (k == sc.bg_calls_key)
                v = istr(std::max<unsigned>(1, cfg.host.pool_workers));
          } else if (!cfg.bg_oversubscribe) {
            std::printf("  %-28s %-9s %-34s skipped: %s background calls at once exceed the app "
                        "pool's %u workers (which stalls or hangs builds before the "
                        "persistent-worker pool); run it with --bg-oversubscribe\n",
                        sc.name.c_str(), exec.c_str(), params_text(pt).c_str(),
                        pc.s(sc.bg_calls_key).c_str(), cfg.host.pool_workers);
            continue;
          }
        }
        // Peak memory belongs to this point when the OS can reset it; else to the process, and
        // an earlier point's peak may show in this one's records.
        const bool reset = cfg.host.peak_resets && reset_peak_memory();
        pc.peak_inherited = !reset && any_measured;
        any_measured = true;
        driver_unpinned_for_point unpinned(sc.spawns_threads);
        pc.pin_cpu = unpinned.active ? -1 : cfg.host.pinned_cpu;
        // Setup and teardown (~app joins every thread it started) are watched too.
        const int warm = cfg.warmup_set || sc.warmup < 0 ? cfg.warmup : sc.warmup;
        the_watchdog().arm_point((warm + cfg.reps) * (cfg.timeout + 60.0) + 120.0,
                                 sc.name + " " + exec + " " + params_text(pc.params),
                                 hung_record(pc, -1,
                                             "hung: the sweep point outlived its budget (its "
                                             "setup or teardown blocked); the process was ended"));
        try {
          sc.run(pc);
        } catch (const std::exception &e) {
          meter m;
          m.begin();
          m.end();
          rep_out o;
          o.fail(std::string("setup: ") + e.what());
          pc.record(-1, m, o);
        }
        the_watchdog().disarm_point();
        // Thread and handle counts once the point's app and worlds are gone: what leaked.
        const int threads = thread_count();
        const int64_t handles = handle_count();
        for (jobj &r : pc.records) {
          r.i("thread_count_teardown", threads);
          if (handles >= 0)
            r.i("handle_count_teardown", handles);
          if (json)
            std::fprintf(json, "%s\n", r.str().c_str());
        }
        if (json)
          std::fflush(json);
        any_failed = any_failed || pc.failed;
      }
    }
  }
  the_sampler().finish(); // --sample: symbolize and write the sampled reps' files
  if (!any_point) {
    std::fprintf(stderr, "state_exec_bench: the selection runs no sweep point (check --executor "
                         "against the scenarios' executors)\n");
    if (json)
      std::fclose(json);
    return 2;
  }
  std::printf("[state_exec_bench] done in %.1f s%s%s\n",
              std::chrono::duration<double>(clk::now() - t_start).count(),
              any_measured ? "" : " -- every point was skipped",
              any_failed ? " -- SOME CHECKS FAILED" : "");
  if (json)
    std::fclose(json);
  return any_failed ? 1 : 0;
}
