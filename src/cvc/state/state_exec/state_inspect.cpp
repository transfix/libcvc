// SDK-8: the state inspector's record of a node and its typed write-back (state_inspect.h).

#include <boost/date_time/posix_time/posix_time.hpp>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cvc/core/exception.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/state_inspect.h>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cvc::state_exec {

namespace {

using state_ptr = cvc::state::state_ptr;

// `t` in seconds since 1970 UTC; 0 for a time before then or a special value (never written).
double epoch_seconds(const boost::posix_time::ptime &t) {
  if (t.is_special())
    return 0.0;
  const boost::posix_time::ptime epoch(boost::gregorian::date(1970, 1, 1));
  if (t <= epoch)
    return 0.0;
  return static_cast<double>((t - epoch).total_microseconds()) / 1e6;
}

bool equals_nocase(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  return true;
}

// `text` as an integer within [lo, hi], in decimal digits, or an invalid_argument naming `type`.
template <class T> std::string integer_text(const std::string &type, const std::string &text) {
  using wide = std::conditional_t<std::is_signed_v<T>, long long, unsigned long long>;
  const auto out_of_range = [&] {
    return std::invalid_argument("out of range for " + type + ": '" + text + "' (" +
                                 std::to_string(std::numeric_limits<T>::min()) + " to " +
                                 std::to_string(std::numeric_limits<T>::max()) + ")");
  };
  std::string_view s(text);
  if (!s.empty() && s.front() == '+')
    s.remove_prefix(1); // from_chars takes no '+'
  if constexpr (!std::is_signed_v<T>)
    if (!s.empty() && s.front() == '-') { // an integer, but below an unsigned type's range
      long long neg{};
      const auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), neg);
      if (e != std::errc::invalid_argument && p == s.data() + s.size())
        throw out_of_range();
    }
  wide v{};
  const char *end = s.data() + s.size();
  const auto [ptr, ec] = std::from_chars(s.data(), end, v);
  if (s.empty() || ec == std::errc::invalid_argument || ptr != end)
    throw std::invalid_argument("not an integer: '" + text + "' (" + type + ")");
  if (ec == std::errc::result_out_of_range ||
      v < static_cast<wide>(std::numeric_limits<T>::min()) ||
      v > static_cast<wide>(std::numeric_limits<T>::max()))
    throw out_of_range();
  return std::to_string(v);
}

// The integer types a node's valueTypeName() can name: the app's registered names (app.cpp's
// registerDataType), and the Itanium codes typeid gives an unregistered one on GCC and Clang.
std::optional<std::string> integer_of(const std::string &type, const std::string &text) {
  if (type == "short" || type == "s")
    return integer_text<short>(type, text);
  if (type == "unsigned short" || type == "t")
    return integer_text<unsigned short>(type, text);
  if (type == "int" || type == "i")
    return integer_text<int>(type, text);
  if (type == "unsigned int" || type == "unsigned" || type == "j")
    return integer_text<unsigned int>(type, text);
  if (type == "long" || type == "l")
    return integer_text<long>(type, text);
  if (type == "unsigned long" || type == "m")
    return integer_text<unsigned long>(type, text);
  if (type == "long long" || type == "__int64" || type == "int64" || type == "int64_t" ||
      type == "x")
    return integer_text<std::int64_t>(type, text);
  if (type == "unsigned long long" || type == "unsigned __int64" || type == "uint64" ||
      type == "uint64_t" || type == "y")
    return integer_text<std::uint64_t>(type, text);
  return std::nullopt;
}

// What a type name says its node's text is, for state-ref and state-put.
enum class type_kind { boolean, integer, floating, character, other };

type_kind kind_of(const std::string &type) {
  if (type == "bool" || type == "b")
    return type_kind::boolean;
  if (type == "double" || type == "float" || type == "long double" || type == "d" || type == "f" ||
      type == "e")
    return type_kind::floating;
  if (type == "char" || type == "signed char" || type == "unsigned char" || type == "c" ||
      type == "a" || type == "h")
    return type_kind::character;
  if (integer_of(type, "0"))
    return type_kind::integer;
  return type_kind::other;
}

} // namespace

std::string typed_value_text(const std::string &type, const std::string &text) {
  if (type == "bool" || type == "b") {
    if (text == "1" || equals_nocase(text, "true"))
      return "1";
    if (text == "0" || equals_nocase(text, "false"))
      return "0";
    throw std::invalid_argument("not a bool: '" + text + "' (true, false, 1 or 0)");
  }
  if (std::optional<std::string> n = integer_of(type, text))
    return *n;
  if (type == "double" || type == "float" || type == "long double" || type == "d" || type == "f" ||
      type == "e") {
    // The DSL's own number tokens (state-incr reads a node's text the same way).
    const std::optional<value_t> v = detail::read_number_text(text);
    if (!v)
      throw std::invalid_argument("not a number: '" + text + "' (" + type + ")");
    if (const auto *i = std::get_if<int64_t>(&v->v))
      return std::to_string(*i);
    return format_number_shortest(std::get<double>(v->v));
  }
  if (type == "char" || type == "signed char" || type == "unsigned char" || type == "c" ||
      type == "a" || type == "h") {
    if (text.size() != 1)
      throw std::invalid_argument("not one character: '" + text + "' (" + type + ")");
    return text;
  }
  return text; // a string, or a type with no rule
}

std::string atomic_value_type(const std::string &old_type, const std::string &text) {
  constexpr std::string_view string_type = "std::string"; // not a static: no process-wide state
  if (old_type.empty() || old_type == string_type)
    return std::string(string_type);
  try {
    if (typed_value_text(old_type, text) == text)
      return old_type;
  } catch (const std::exception &) { // not of the type: it becomes text
  }
  return std::string(string_type);
}

value_t typed_value_of(const std::string &type, const std::string &text) {
  switch (kind_of(type)) {
  case type_kind::boolean:
    if (text == "1" || equals_nocase(text, "true"))
      return true_value();
    if (text == "0" || equals_nocase(text, "false"))
      return false_value();
    break;
  case type_kind::integer: {
    std::int64_t n = 0;
    const char *end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, n);
    if (!text.empty() && ec == std::errc() && ptr == end)
      return value_t(n);
    break;
  }
  case type_kind::floating:
    if (const std::optional<value_t> v = detail::read_number_text(text)) {
      if (const auto *i = std::get_if<int64_t>(&v->v))
        return value_t(static_cast<double>(*i));
      return *v;
    }
    break;
  case type_kind::character:
  case type_kind::other:
    break;
  }
  return value_t(text);
}

value_t state_ref(cvc::state &root, const std::string &path) {
  const std::string key = cvc::state::normalize_path(path);
  const state_ptr node = key.empty() ? root.shared_from_this() : root.findThroughLinksShared(key);
  if (!node)
    return nil_value();
  const auto [text, type] = node->valueAndTypeName();
  return typed_value_of(type, text);
}

std::pair<std::string, std::string> state_put_text(const std::string &node_type, const value_t &v) {
  const type_kind kind = kind_of(node_type);
  // Whether `text` is already what a node of the node's type stores.
  const auto fits = [&node_type](const std::string &text) {
    try {
      return typed_value_text(node_type, text) == text;
    } catch (const std::exception &) {
      return false;
    }
  };
  if (v.is_nil()) {
    if (kind == type_kind::boolean)
      return {"0", node_type};
    return {std::string(), "std::string"};
  }
  if (const auto *b = std::get_if<bool>(&v.v))
    return {*b ? "1" : "0", kind == type_kind::boolean ? node_type : std::string("bool")};
  if (const auto *i = std::get_if<int64_t>(&v.v)) {
    std::string text = std::to_string(*i);
    if ((kind == type_kind::integer || kind == type_kind::floating) && fits(text))
      return {std::move(text), node_type};
    const bool in_int =
        *i >= std::numeric_limits<int>::min() && *i <= std::numeric_limits<int>::max();
    return {std::move(text), in_int ? "int" : "int64"};
  }
  if (const auto *d = std::get_if<double>(&v.v)) {
    std::string text = format_number_shortest(*d);
    if (kind == type_kind::floating && fits(text))
      return {std::move(text), node_type};
    return {std::move(text), "double"};
  }
  if (const auto *text = std::get_if<std::string>(&v.v)) {
    if (kind == type_kind::character && text->size() == 1)
      return {*text, node_type};
    return {*text, "std::string"};
  }
  throw dsl_error("TypeError", "state-put: a " + v.type_name() +
                                   " has no type in the state tree: write a list or dict as a "
                                   "subtree with state-set-tree, or whole with state-data-set");
}

void state_put(cvc::state &root, const std::string &path, const value_t &v) {
  const std::string key = cvc::state::normalize_path(path);
  // The node a read sees, a writable link's target, which state_set_typed's write reaches too.
  const state_ptr seen = key.empty() ? root.shared_from_this() : root.findThroughLinksShared(key);
  const auto [text, type] = state_put_text(seen ? seen->valueTypeName() : std::string(), v);
  state_set_typed(root, path, text, type);
}

value_t state_info(cvc::state &root, const std::string &path) {
  const std::string key = cvc::state::normalize_path(path);
  const state_ptr node = key.empty() ? root.shared_from_this() : root.findThroughLinksShared(key);
  if (!node)
    return nil_value();
  // The last hop as it is, not through a link: its own link record. Its parent is read as every
  // hop before it is, through links.
  state_ptr hop = node;
  if (!key.empty()) {
    const std::size_t dot = key.rfind(cvc::state::SEPARATOR[0]);
    const state_ptr parent = dot == std::string::npos
                                 ? root.shared_from_this()
                                 : root.findThroughLinksShared(key.substr(0, dot));
    if (parent)
      if (state_ptr own =
              parent->findDescendantShared(dot == std::string::npos ? key : key.substr(dot + 1)))
        hop = std::move(own);
  }
  std::vector<std::pair<std::string, value_t>> props;
  for (auto &[k, v] : node->properties())
    props.emplace_back(k, value_t(v));
  const bool is_link = hop->isLink();
  std::vector<std::pair<std::string, value_t>> e;
  e.emplace_back("path", value_t(key));
  e.emplace_back("name", value_t(key.empty() ? std::string() : hop->name()));
  e.emplace_back("value", value_t(node->value()));
  e.emplace_back("type", value_t(node->valueTypeName()));
  e.emplace_back("data_type", value_t(node->data().empty() ? std::string() : node->dataTypeName()));
  e.emplace_back("comment", value_t(node->comment()));
  e.emplace_back("hidden", value_t(node->hidden()));
  e.emplace_back("read_only", value_t(node->readOnly()));
  e.emplace_back("properties", make_dict(std::move(props)));
  e.emplace_back("modified", value_t(epoch_seconds(node->lastMod())));
  e.emplace_back("revision", value_t(static_cast<int64_t>(node->revision())));
  e.emplace_back("children", value_t(static_cast<int64_t>(node->numChildren())));
  e.emplace_back("link", value_t(is_link ? hop->linkTarget() : std::string()));
  e.emplace_back(
      "link_mode",
      value_t(std::string(!is_link                                                ? ""
                          : hop->linkMode() == cvc::state::link_mode::transparent ? "transparent"
                                                                                  : "opaque")));
  e.emplace_back("link_writable", value_t(is_link && hop->linkWritable()));
  if (node->hasExpiry())
    e.emplace_back("expires", value_t(epoch_seconds(node->expiryTime())));
  else
    e.emplace_back("expires", nil_value());
  e.emplace_back("expired", value_t(node->isExpired()));
  return make_dict(std::move(e));
}

std::string state_set_typed(cvc::state &root, const std::string &path, const std::string &text,
                            const std::string &as_type) {
  const std::string key = cvc::state::normalize_path(path);
  // The node a read sees: a writable transparent link's target, which the write below reaches too.
  const state_ptr seen = key.empty() ? root.shared_from_this() : root.findThroughLinksShared(key);
  if (seen && seen->readOnly())
    throw cvc::read_only_error("Cannot modify read-only state: " + key);
  const std::string type = !as_type.empty() ? as_type
                           : seen           ? seen->valueTypeName()
                                            : std::string();
  const std::string stored = typed_value_text(type, text); // throws before anything is written
  std::vector<state_ptr> pins; // the chain, which the write's childChanged walks
  const state_ptr target =
      key.empty() ? root.shared_from_this() : root.childThroughLinksShared(key, false, &pins);
  // A node never written has no type: it takes the text as a string, as state-set writes it.
  // Otherwise text and type go on together, so a change of type alone is a change: it fires, and
  // replication journals the new type.
  if (type.empty())
    target->value(stored);
  else
    target->valueWithType(stored, type);
  return stored;
}

} // namespace cvc::state_exec
