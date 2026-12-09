/// @file state_exec_alloc_fault.h
/// @brief Test-only allocation faults: from the k-th allocation on, every allocation the calling
/// thread makes fails, so a test can run an operation with a bad_alloc at each of its allocations
/// in turn and check what each failure leaves (sweep_alloc_faults).
///
/// POSIX: the executable that includes this header replaces operator new, which every shared
/// library's operator new resolves to. Windows: each DLL links its own operator new over the CRT's
/// malloc, so the CRT heap imports (malloc, calloc, realloc) of every module outside the Windows
/// directory (this executable, cvc.dll), but the C++ runtime's own, are pointed at a hook, as
/// state_exec_bench.cpp counts allocations. Include it in one translation unit of an executable.
///
/// Where the hook reaches nothing (clang's ThreadSanitizer, which has its own operator new; a debug
/// CRT, whose heap imports are other names), no allocation fails: a sweep reports no failure and
/// its test skips.
#ifndef CVC_STATE_EXEC_ALLOC_FAULT_H
#define CVC_STATE_EXEC_ALLOC_FAULT_H

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <gtest/gtest.h>
#include <new>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off
#include <windows.h>
#include <psapi.h> // after windows.h
// clang-format on
#include <cstring>
#include <cwchar>
#include <mutex>
#include <vector>
#endif

#if defined(__clang__) && defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CVC_ALLOC_FAULT_NO_NEW_REPLACEMENT 1
#endif
#endif

namespace cvc_test::alloc_fault {

inline thread_local bool armed = false;
inline thread_local std::size_t left = 0;   // allocations still allowed while armed
inline thread_local std::size_t failed = 0; // allocations failed since arm()

// Whether this allocation fails (and counts it).
inline bool should_fail() noexcept {
  if (!armed)
    return false;
  if (left > 0) {
    --left;
    return false;
  }
  ++failed;
  return true;
}

#if defined(_WIN32)
using malloc_fn = void *(__cdecl *)(size_t);
using calloc_fn = void *(__cdecl *)(size_t, size_t);
using realloc_fn = void *(__cdecl *)(void *, size_t);
inline malloc_fn real_malloc = nullptr;
inline calloc_fn real_calloc = nullptr;
inline realloc_fn real_realloc = nullptr;

inline void *__cdecl hook_malloc(size_t n) { return should_fail() ? nullptr : real_malloc(n); }
inline void *__cdecl hook_calloc(size_t n, size_t s) {
  return should_fail() ? nullptr : real_calloc(n, s);
}
inline void *__cdecl hook_realloc(void *p, size_t n) {
  return should_fail() ? nullptr : real_realloc(p, n); // a failed realloc leaves the block
}

// Point module m's imports of the CRT heap's malloc/calloc/realloc at the hooks.
inline int patch_module(HMODULE m) {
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
        repl = reinterpret_cast<void *>(&hook_malloc);
      else if (std::strcmp(fn, "calloc") == 0)
        repl = reinterpret_cast<void *>(&hook_calloc);
      else if (std::strcmp(fn, "realloc") == 0)
        repl = reinterpret_cast<void *>(&hook_realloc);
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

// Once, before the first arm(): patch every loaded module outside the Windows directory but the
// C++ runtime's (vcruntime, msvcp, concrt), whose own allocations stay out of the test's way.
inline void install() {
  static std::once_flag once;
  std::call_once(once, [] {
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
    if (!EnumProcessModules(GetCurrentProcess(), mods.data(),
                            static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &need))
      return;
    mods.resize(std::min<std::size_t>(mods.size(), need / sizeof(HMODULE)));
    for (HMODULE m : mods) {
      wchar_t path[MAX_PATH] = {};
      if (!GetModuleFileNameW(m, path, MAX_PATH))
        continue;
      if (wl && _wcsnicmp(path, windir, wl) == 0)
        continue;
      const wchar_t *leaf = wcsrchr(path, L'\\');
      leaf = leaf ? leaf + 1 : path;
      if (_wcsnicmp(leaf, L"vcruntime", 9) == 0 || _wcsnicmp(leaf, L"msvcp", 5) == 0 ||
          _wcsnicmp(leaf, L"concrt", 6) == 0)
        continue;
      patch_module(m);
    }
  });
}
#else
inline void install() {}
#endif

/// From now on, on this thread, allocation `k` (0-based) and every one after it fail, until
/// disarm().
inline void arm(std::size_t k) {
  install();
  failed = 0;
  left = k;
  armed = true;
}

/// Allocations succeed again. Returns how many failed since arm().
inline std::size_t disarm() noexcept {
  armed = false;
  return failed;
}

} // namespace cvc_test::alloc_fault

#if !defined(_WIN32) && !defined(CVC_ALLOC_FAULT_NO_NEW_REPLACEMENT)
// The replacement every module's operator new resolves to. The array forms call this one by
// default. As in state_exec_bench.cpp, the nothrow form and the deletes are replaced too, so every
// block it hands out goes back through std::free (under ASan a block from std::malloc freed by
// its operator delete would be an alloc-dealloc mismatch).
void *operator new(std::size_t n) {
  if (cvc_test::alloc_fault::should_fail())
    throw std::bad_alloc();
  if (void *p = std::malloc(n ? n : 1))
    return p;
  throw std::bad_alloc();
}
void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
  if (cvc_test::alloc_fault::should_fail())
    return nullptr;
  return std::malloc(n ? n : 1);
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
#endif

namespace cvc_test {

/// Run `op` with allocation k and every later one failing, for k = 0, 1, ..., until it returns
/// (the operations swept here catch no bad_alloc, so that is the first run with no failure); after
/// each run that threw one, `after(k)` checks what it left. Stops early at a test failure. Returns
/// how many runs threw (0: `op` allocates nothing, or the hook reaches nothing here, and the caller
/// skips).
template <class Op, class After> std::size_t sweep_alloc_faults(Op &&op, After &&after) {
  for (std::size_t k = 0;; ++k) {
    bool threw = false;
    alloc_fault::arm(k);
    try {
      op();
    } catch (const std::bad_alloc &) {
      threw = true;
    }
    const std::size_t failed = alloc_fault::disarm();
    if (!threw) {
      EXPECT_EQ(failed, 0u) << "the operation went on past a failed allocation";
      return k;
    }
    after(k);
    if (::testing::Test::HasFailure())
      return k + 1;
  }
}

} // namespace cvc_test

#endif // CVC_STATE_EXEC_ALLOC_FAULT_H
