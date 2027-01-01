// A host's live resources that a process started (inc/cvc/state/state_exec/host_handles.h).

#include <algorithm>
#include <cvc/state/state_exec/host_handles.h>
#include <utility>

namespace cvc::state_exec::detail {

bool handle_table::hold(host_handle h) {
  if (h.name.empty() || std::any_of(handles_.begin(), handles_.end(),
                                    [&](const host_handle &x) { return x.name == h.name; }))
    return false;
  handles_.push_back(std::move(h));
  return true;
}

bool handle_table::drop(std::string_view name) {
  return std::erase_if(handles_, [&](const host_handle &x) { return x.name == name; }) > 0;
}

std::vector<std::string> handle_table::of(int pid) const {
  std::vector<std::string> out;
  for (const host_handle &h : handles_)
    if (h.pid == pid)
      out.push_back(h.name);
  return out;
}

const host_handle *handle_table::started_by(int pid) const noexcept {
  for (const host_handle &h : handles_)
    if (h.pid == pid)
      return &h;
  return nullptr;
}

const host_handle *handle_table::under(std::string_view root) const noexcept {
  for (const host_handle &h : handles_)
    for (const std::string_view key : h.keys)
      if (root.empty() || (key.substr(0, root.size()) == root &&
                           (key.size() == root.size() || key[root.size()] == '.')))
        return &h;
  return nullptr;
}

} // namespace cvc::state_exec::detail
