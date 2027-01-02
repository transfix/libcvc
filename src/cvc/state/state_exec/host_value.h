// host_value.h — what volume_value.cpp and mesh_value.cpp share (private to them): argument checks
// and work over a buffer, a slice at a time.
#ifndef CVC_STATE_EXEC_HOST_VALUE_H
#define CVC_STATE_EXEC_HOST_VALUE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc::state_exec::detail {

[[noreturn]] inline void fail(const char *cls, const char *who, const std::string &what) {
  throw dsl_error(cls, std::string(who) + ": " + what);
}

inline void expect_args(std::span<const value_t> args, std::size_t least, std::size_t most,
                        const char *who) {
  if (args.size() >= least && args.size() <= most)
    return;
  const std::string n =
      least == most ? std::to_string(least) : std::to_string(least) + " to " + std::to_string(most);
  fail("TypeError", who,
       "expected " + n + (most == 1 ? " argument" : " arguments") + ", got " +
           std::to_string(args.size()));
}

// "300", "the float 1", "nil", "a string": what a refused value is, for the message. A whole float
// prints as its digits, as an int does.
inline std::string refused_text(const value_t &v) {
  if (v.is_nil() || std::holds_alternative<std::int64_t>(v.v))
    return to_string(v);
  if (std::holds_alternative<double>(v.v))
    return "the float " + to_string(v);
  return "a " + v.type_name();
}

inline std::optional<double> number_of(const value_t &v) {
  if (const auto *n = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*n);
  if (const auto *d = std::get_if<double>(&v.v))
    return *d;
  return std::nullopt;
}

inline value_t floats(std::initializer_list<double> xs) {
  std::vector<value_t> out;
  out.reserve(xs.size());
  for (const double x : xs)
    out.emplace_back(x);
  return make_list(std::move(out));
}

// The app of `ctx`'s state tree, which a volume or a mesh is made in.
inline cvc::app &app_of(const intrinsics_context *ctx, const char *who) {
  if (!ctx || !ctx->root)
    throw std::runtime_error(std::string(who) + ": no state tree here");
  return ctx->root->context();
}

// Work over `units` voxels, points or values, in order, a slice at a time: a node per
// kDataNodeBytes bytes walked, `unit_bytes` of them a unit. A deadline check comes every kPartNodes
// nodes at most.
class walk_job : public data_job {
public:
  bool step(std::size_t budget) override {
    std::size_t used = 0;
    while (at_ < units_) {
      if (budget != 0 && used >= budget)
        return false;
      const std::size_t nodes = budget == 0 ? kPartNodes : std::min(kPartNodes, budget - used);
      const std::uint64_t n = std::min<std::uint64_t>(units_ - at_, nodes * per_node_);
      eval_deadline_check(ctx_, who_);
      part(at_, n);
      at_ += n;
      const std::size_t walked = static_cast<std::size_t>((n + per_node_ - 1) / per_node_);
      used += walked;
      nodes_ += walked;
    }
    return true;
  }

protected:
  walk_job(std::uint64_t units, std::size_t unit_bytes, const char *who)
      : units_(units), per_node_(std::max<std::size_t>(1, kDataNodeBytes / unit_bytes)), who_(who) {
  }

  // Units [at, at + n).
  virtual void part(std::uint64_t at, std::uint64_t n) = 0;

  const char *who() const { return who_; }

private:
  static constexpr std::size_t kPartNodes = 256; // 64 KiB
  std::uint64_t units_;
  std::uint64_t per_node_;
  std::uint64_t at_ = 0;
  const char *who_;
};

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_HOST_VALUE_H
