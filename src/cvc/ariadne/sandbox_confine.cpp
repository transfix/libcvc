/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The OS sandbox around a sandbox process, the shell's side (docs/roadmap/ARIADNE_SHELL_SH17.md
// 4.7, SH17e): see sandbox_confine.h.

// The mitigation and child process policies are Windows 8 and 10 API, which the build does not
// declare (_WIN32_WINNT is 0x0601 repo-wide, CMakeLists.txt, for Boost.Asio). This file includes
// no Boost, so it declares Windows 10's, and resolves GetProcessMitigationPolicy at run time, so
// libcvc still loads where it is missing.
#if defined(_WIN32)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "sandbox_confine.h"

#include <vector>

#if defined(_WIN32)
// clang-format off: tlhelp32.h needs windows.h before it
#include <tlhelp32.h>
// clang-format on
#endif

namespace cvc::ariadne::sandbox_confine {

#if defined(_WIN32)
namespace {

using get_policy_fn = BOOL(WINAPI *)(HANDLE, PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);

get_policy_fn get_policy_api() {
  return reinterpret_cast<get_policy_fn>(reinterpret_cast<void *>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessMitigationPolicy")));
}

template <class Policy> bool policy_of(HANDLE process, PROCESS_MITIGATION_POLICY which, Policy &p) {
  const get_policy_fn get = get_policy_api();
  return get && get(process, which, &p, sizeof(p)) != FALSE;
}

} // namespace
#endif

bool platform_confines() {
#if defined(_WIN32)
  // Windows 10's: a system that knows the child process policy.
  PROCESS_MITIGATION_CHILD_PROCESS_POLICY children{};
  return policy_of(GetCurrentProcess(), ProcessChildProcessPolicy, children);
#else
  return false;
#endif
}

#if defined(_WIN32)
namespace {

constexpr DWORD kUiLimits = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                            JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                            JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                            JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;

std::string error_text(DWORD e) {
  char *msg = nullptr;
  const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                     FORMAT_MESSAGE_IGNORE_INSERTS,
                                 nullptr, e, 0, reinterpret_cast<char *>(&msg), 0, nullptr);
  std::string s = n && msg ? std::string(msg, n) : "error " + std::to_string(e);
  if (msg)
    LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.'))
    s.pop_back();
  return s;
}

std::string last_error() { return error_text(GetLastError()); }

struct Handle {
  HANDLE h = nullptr;
  Handle() = default;
  explicit Handle(HANDLE v) : h(v) {}
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  ~Handle() {
    if (h && h != INVALID_HANDLE_VALUE)
      CloseHandle(h);
  }
};

std::vector<unsigned char> token_info(HANDLE token, TOKEN_INFORMATION_CLASS c) {
  DWORD n = 0;
  GetTokenInformation(token, c, nullptr, 0, &n);
  std::vector<unsigned char> b(n);
  if (n == 0 || !GetTokenInformation(token, c, b.data(), n, &n))
    b.clear();
  return b;
}

std::vector<unsigned char> known_sid(WELL_KNOWN_SID_TYPE t) {
  std::vector<unsigned char> b(SECURITY_MAX_SID_SIZE);
  DWORD n = static_cast<DWORD>(b.size());
  if (!CreateWellKnownSid(t, nullptr, b.data(), &n))
    b.clear();
  else
    b.resize(n);
  return b;
}

bool set_integrity(HANDLE token, WELL_KNOWN_SID_TYPE level) {
  std::vector<unsigned char> sid = known_sid(level);
  if (sid.empty())
    return false;
  TOKEN_MANDATORY_LABEL tml{};
  tml.Label.Attributes = SE_GROUP_INTEGRITY;
  tml.Label.Sid = sid.data();
  return SetTokenInformation(token, TokenIntegrityLevel, &tml,
                             static_cast<DWORD>(sizeof(tml) + sid.size())) != FALSE;
}

// The last sub-authority of the integrity SID a token carries (SECURITY_MANDATORY_*_RID), or -1.
long integrity_of(HANDLE token) {
  const std::vector<unsigned char> b = token_info(token, TokenIntegrityLevel);
  if (b.empty())
    return -1;
  PSID sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(b.data())->Label.Sid;
  const UCHAR n = *GetSidSubAuthorityCount(sid);
  return n == 0 ? -1 : static_cast<long>(*GetSidSubAuthority(sid, n - 1u));
}

} // namespace

WinPlan::~WinPlan() {
  for (HANDLE *h : {&lockdown, &impersonation})
    if (*h) {
      CloseHandle(*h);
      *h = nullptr;
    }
}

bool plan(const std::wstring &binary_stem, WinPlan &out, std::string &why) {
  Handle self;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                        &self.h)) {
    why = "the shell's token: " + last_error();
    return false;
  }
  const std::vector<unsigned char> user_b = token_info(self.h, TokenUser),
                                   groups_b = token_info(self.h, TokenGroups),
                                   privs_b = token_info(self.h, TokenPrivileges);
  if (user_b.empty() || groups_b.empty() || privs_b.empty()) {
    why = "the shell's token could not be read: " + last_error();
    return false;
  }
  const auto *user = reinterpret_cast<const TOKEN_USER *>(user_b.data());
  const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(groups_b.data());
  const auto *privs = reinterpret_cast<const TOKEN_PRIVILEGES *>(privs_b.data());
  // The lockdown token denies every SID it has (each deny-only) and is restricted to the NULL
  // SID, which no object grants: an access check it makes passes for nothing but what everyone
  // may do with no SID at all. The warm-up's token restricts to every SID the shell has (the same
  // access), so the process may impersonate it (a restricted process may impersonate only a
  // restricted token).
  std::vector<SID_AND_ATTRIBUTES> deny{{user->User.Sid, 0}}, same{{user->User.Sid, 0}};
  for (DWORD i = 0; i < groups->GroupCount; ++i) {
    const SID_AND_ATTRIBUTES &g = groups->Groups[i];
    if (g.Attributes & SE_GROUP_INTEGRITY)
      continue;
    deny.push_back({g.Sid, 0});
    if (!(g.Attributes & SE_GROUP_USE_FOR_DENY_ONLY))
      same.push_back({g.Sid, 0});
  }
  std::vector<LUID_AND_ATTRIBUTES> privileges(privs->Privileges,
                                              privs->Privileges + privs->PrivilegeCount);
  for (LUID_AND_ATTRIBUTES &p : privileges)
    p.Attributes = 0;
  std::vector<unsigned char> null_sid = known_sid(WinNullSid);
  SID_AND_ATTRIBUTES restricting{null_sid.data(), 0};
  if (null_sid.empty() ||
      !CreateRestrictedToken(self.h, 0, static_cast<DWORD>(deny.size()), deny.data(),
                             static_cast<DWORD>(privileges.size()), privileges.data(), 1,
                             &restricting, &out.lockdown)) {
    why = "its lockdown token: " + last_error();
    return false;
  }
  Handle initial;
  if (!CreateRestrictedToken(self.h, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr,
                             static_cast<DWORD>(same.size()), same.data(), &initial.h)) {
    why = "its warm-up's token: " + last_error();
    return false;
  }
  // Both at low integrity: its warm-up may need to make a named object, which untrusted may not,
  // and a thread may impersonate no token above its process's integrity. The shell lowers it to
  // untrusted at its Hello (seal_and_check).
  if (!set_integrity(out.lockdown, WinLowLabelSid) || !set_integrity(initial.h, WinLowLabelSid)) {
    why = "its tokens' integrity: " + last_error();
    return false;
  }
  if (!DuplicateTokenEx(initial.h, TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation,
                        TokenImpersonation, &out.impersonation)) {
    why = "its warm-up's token: " + last_error();
    return false;
  }
  out.win32k = binary_stem != L"ari-sandbox-media";
  out.mitigations[0] = PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON;
  if (out.win32k)
    out.mitigations[0] |= PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON;
  out.child_policy = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
  return true;
}

bool set_attributes(LPPROC_THREAD_ATTRIBUTE_LIST attrs, const WinPlan &plan, std::string &why) {
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                 const_cast<DWORD64 *>(plan.mitigations), sizeof(plan.mitigations),
                                 nullptr, nullptr) ||
      !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY,
                                 const_cast<DWORD *>(&plan.child_policy), sizeof(plan.child_policy),
                                 nullptr, nullptr)) {
    why = "its mitigations: " + last_error();
    return false;
  }
  return true;
}

bool limit_job(HANDLE job, HANDLE port, ULONG_PTR key, std::string &why) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr)) {
    why = "its job: " + last_error();
    return false;
  }
  li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
  li.BasicLimitInformation.ActiveProcessLimit = 1;
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{kUiLimits};
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li)) ||
      !SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui))) {
    why = "its job's limits: " + last_error();
    return false;
  }
  if (port) {
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT acp{reinterpret_cast<PVOID>(key), port};
    if (!SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &acp,
                                 sizeof(acp))) {
      why = "its job's port: " + last_error();
      return false;
    }
  }
  return true;
}

bool set_job_memory(HANDLE job, std::uint64_t bytes, std::string &why) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr)) {
    why = "its job: " + last_error();
    return false;
  }
  if (bytes == 0) {
    li.BasicLimitInformation.LimitFlags &= ~static_cast<DWORD>(JOB_OBJECT_LIMIT_PROCESS_MEMORY);
    li.ProcessMemoryLimit = 0;
  } else {
    li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    li.ProcessMemoryLimit = static_cast<SIZE_T>(bytes);
  }
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
    why = "its job's memory limit: " + last_error();
    return false;
  }
  return true;
}

bool seal_and_check(HANDLE process, DWORD pid, HANDLE job, bool win32k, std::string &why) {
  // Its integrity, lowered now that its warm-up is over (plan: low was for its loader).
  Handle token;
  if (!OpenProcessToken(process, TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &token.h)) {
    why = "its token could not be opened: " + last_error();
    return false;
  }
  if (!set_integrity(token.h, WinUntrustedLabelSid)) {
    why = "its integrity could not be lowered: " + last_error();
    return false;
  }
  // Its token: untrusted, restricted to the NULL SID alone, every SID deny-only, no privilege.
  if (integrity_of(token.h) != SECURITY_MANDATORY_UNTRUSTED_RID) {
    why = "its integrity is not untrusted";
    return false;
  }
  const std::vector<unsigned char> null_sid = known_sid(WinNullSid);
  const std::vector<unsigned char> restricted_b = token_info(token.h, TokenRestrictedSids);
  const auto *restricted = reinterpret_cast<const TOKEN_GROUPS *>(restricted_b.data());
  if (restricted_b.empty() || restricted->GroupCount != 1 || null_sid.empty() ||
      !EqualSid(restricted->Groups[0].Sid, const_cast<unsigned char *>(null_sid.data()))) {
    why = "its token is not restricted to the NULL SID";
    return false;
  }
  const std::vector<unsigned char> user_b = token_info(token.h, TokenUser);
  if (user_b.empty() || !(reinterpret_cast<const TOKEN_USER *>(user_b.data())->User.Attributes &
                          SE_GROUP_USE_FOR_DENY_ONLY)) {
    why = "its user SID is not deny-only";
    return false;
  }
  const std::vector<unsigned char> groups_b = token_info(token.h, TokenGroups);
  if (groups_b.empty()) {
    why = "its groups could not be read";
    return false;
  }
  const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(groups_b.data());
  for (DWORD i = 0; i < groups->GroupCount; ++i) {
    const DWORD a = groups->Groups[i].Attributes;
    if (!(a & SE_GROUP_INTEGRITY) && !(a & SE_GROUP_USE_FOR_DENY_ONLY)) {
      why = "a group SID of its token is not deny-only";
      return false;
    }
  }
  const std::vector<unsigned char> privs_b = token_info(token.h, TokenPrivileges);
  if (privs_b.empty() ||
      reinterpret_cast<const TOKEN_PRIVILEGES *>(privs_b.data())->PrivilegeCount) {
    why = "its token keeps a privilege";
    return false;
  }
  // No thread of it impersonates: its first one reverted before its Hello, and no other was
  // given a token.
  Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
  if (snap.h == INVALID_HANDLE_VALUE) {
    why = "its threads could not be listed: " + last_error();
    return false;
  }
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  int threads = 0;
  for (BOOL more = Thread32First(snap.h, &te); more; more = Thread32Next(snap.h, &te)) {
    if (te.th32OwnerProcessID != pid)
      continue;
    Handle thread(OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID));
    if (!thread.h) {
      if (GetLastError() == ERROR_INVALID_PARAMETER)
        continue; // it ended since the list was made
      why = "a thread of it could not be read: " + last_error();
      return false;
    }
    ++threads;
    Handle impersonated;
    if (OpenThreadToken(thread.h, TOKEN_QUERY, TRUE, &impersonated.h)) {
      why = "a thread of it still impersonates";
      return false;
    }
    if (GetLastError() != ERROR_NO_TOKEN) {
      why = "a thread of it could not be read: " + last_error();
      return false;
    }
  }
  if (threads == 0) {
    why = "its threads could not be found";
    return false;
  }
  // Its mitigations, as it was created with them.
  PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamic{};
  PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY calls{};
  PROCESS_MITIGATION_CHILD_PROCESS_POLICY children{};
  PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
  PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY handles{};
  PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
  if (!policy_of(process, ProcessDynamicCodePolicy, dynamic) || !dynamic.ProhibitDynamicCode) {
    why = "it may make dynamic code";
    return false;
  }
  if (win32k && (!policy_of(process, ProcessSystemCallDisablePolicy, calls) ||
                 !calls.DisallowWin32kSystemCalls)) {
    why = "it may make win32k system calls";
    return false;
  }
  if (!policy_of(process, ProcessChildProcessPolicy, children) ||
      !children.NoChildProcessCreation) {
    why = "it may start a process";
    return false;
  }
  if (!policy_of(process, ProcessImageLoadPolicy, images) || !images.NoRemoteImages ||
      !images.NoLowMandatoryLabelImages) {
    why = "it may load an image from a remote or low-label file";
    return false;
  }
  if (!policy_of(process, ProcessStrictHandleCheckPolicy, handles) ||
      !handles.RaiseExceptionOnInvalidHandleReference) {
    why = "its handles are not checked strictly";
    return false;
  }
  if (!policy_of(process, ProcessExtensionPointDisablePolicy, extensions) ||
      !extensions.DisableExtensionPoints) {
    why = "its extension points are not disabled";
    return false;
  }
  // Its job: it is in it, one process at most, the UI restrictions.
  BOOL in = FALSE;
  if (!IsProcessInJob(process, job, &in) || !in) {
    why = "it is not in its job";
    return false;
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr) ||
      !QueryInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui), nullptr)) {
    why = "its job could not be read: " + last_error();
    return false;
  }
  const DWORD need = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
  if ((li.BasicLimitInformation.LimitFlags & need) != need ||
      li.BasicLimitInformation.ActiveProcessLimit != 1 ||
      (ui.UIRestrictionsClass & kUiLimits) != kUiLimits) {
    why = "its job does not hold it";
    return false;
  }
  return true;
}
#endif

} // namespace cvc::ariadne::sandbox_confine
