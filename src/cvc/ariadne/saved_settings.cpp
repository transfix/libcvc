// Ariadne: a document's settings kept across runs. See saved_settings.h.
#include "../net/json_lite.h"
#include "../net/private_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/saved_settings.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <system_error>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace cvc {
namespace ariadne {

namespace fs = std::filesystem;
namespace json = cvc::net::json_lite;

namespace {

constexpr const char *kFormat = "cvc-saved-settings/1";
constexpr const char *kWhat = "the saved settings";

void quote(std::string &out, const std::string &s) {
  out += '"';
  for (const char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\u%04x", c);
        out += buf;
      } else {
        out += ch; // UTF-8 bytes as they are
      }
    }
  }
  out += '"';
}

void write_map(std::string &out, const std::map<std::string, std::string> &m,
               const std::string &indent) {
  if (m.empty()) {
    out += "{}";
    return;
  }
  out += "{\n";
  bool first = true;
  for (const auto &[k, v] : m) {
    if (!first)
      out += ",\n";
    first = false;
    out += indent + "  ";
    quote(out, k);
    out += ": ";
    quote(out, v);
  }
  out += "\n" + indent + "}";
}

// The string members of `v` (an object) whose names are plain keys; the rest are counted.
std::map<std::string, std::string> read_map(const json::Value *v, int &dropped) {
  std::map<std::string, std::string> out;
  if (!v)
    return out;
  if (!v->is_object()) {
    ++dropped;
    return out;
  }
  for (const json::Value::Member &m : v->members) {
    if (!saved_key_ok(m.first) || !m.second.is_string()) {
      ++dropped;
      continue;
    }
    out[m.first] = m.second.str;
  }
  return out;
}

} // namespace

SavedApp *SavedSettings::app(const std::string &principal, const std::string &uri) {
  for (SavedApp &a : apps)
    if (a.principal == principal && a.uri == uri)
      return &a;
  return nullptr;
}

const SavedApp *SavedSettings::app(const std::string &principal, const std::string &uri) const {
  for (const SavedApp &a : apps)
    if (a.principal == principal && a.uri == uri)
      return &a;
  return nullptr;
}

bool saved_key_ok(const std::string &key) {
  if (key.empty() || key.size() > 512 || key.front() == '.' || key.back() == '.')
    return false;
  char prev = '.';
  for (const char c : key) {
    const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '_' || c == '-';
    if (c == '.') {
      if (prev == '.')
        return false; // an empty segment
    } else if (!word) {
      return false;
    }
    prev = c;
  }
  return true;
}

std::string write_saved_settings(const SavedSettings &s) {
  std::string out = "{\n  \"format\": ";
  quote(out, kFormat);
  out += ",\n  \"leaves\": ";
  write_map(out, s.leaves, "  ");
  out += ",\n  \"apps\": [";
  bool first = true;
  for (const SavedApp &a : s.apps) {
    if (a.empty())
      continue;
    out += first ? "\n" : ",\n";
    first = false;
    out += "    {\n      \"principal\": ";
    quote(out, a.principal);
    out += ",\n      \"uri\": ";
    quote(out, a.uri);
    out += ",\n      \"answers\": ";
    write_map(out, a.answers, "      ");
    out += ",\n      \"budget\": ";
    write_map(out, a.budget, "      ");
    out += ",\n      \"values\": ";
    write_map(out, a.values, "      ");
    out += ",\n      \"leaves\": ";
    write_map(out, a.leaves, "      ");
    out += "\n    }";
  }
  out += first ? "]\n}\n" : "\n  ]\n}\n";
  return out;
}

bool parse_saved_settings(const std::string &text, SavedSettings &out, std::string *why) {
  out = SavedSettings{};
  std::string error;
  const std::optional<json::Value> doc = json::parse(text, &error);
  if (!doc) {
    if (why)
      *why = "it is not JSON (" + error + ")";
    return false;
  }
  if (!doc->is_object() || doc->string_at("format").value_or("") != kFormat) {
    if (why)
      *why = std::string("it is not a saved settings file (no \"format\": \"") + kFormat + "\")";
    return false;
  }
  int dropped = 0;
  out.leaves = read_map(doc->get("leaves"), dropped);
  if (const json::Value *apps = doc->get("apps"); apps && apps->kind == json::Value::Kind::array) {
    for (const json::Value &a : apps->items) {
      const std::optional<std::string> principal = a.string_at("principal");
      const std::optional<std::string> uri = a.string_at("uri");
      if (!a.is_object() || !principal || !uri || principal->empty() || uri->empty() ||
          out.app(*principal, *uri)) {
        ++dropped;
        continue;
      }
      SavedApp rec;
      rec.principal = *principal;
      rec.uri = *uri;
      rec.answers = read_map(a.get("answers"), dropped);
      rec.budget = read_map(a.get("budget"), dropped);
      rec.values = read_map(a.get("values"), dropped);
      rec.leaves = read_map(a.get("leaves"), dropped);
      if (!rec.empty())
        out.apps.push_back(std::move(rec));
    }
  } else if (doc->get("apps")) {
    ++dropped;
  }
  if (why)
    *why = dropped == 0 ? std::string()
                        : std::to_string(dropped) + " entr" + (dropped == 1 ? "y" : "ies") +
                              " left out (not a plain key, or not a string)";
  return true;
}

std::string settings_name(const std::string &name) {
  std::string out;
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-' || c == '.';
    out += ok ? c : '_';
  }
  // Not a hidden file, and never "." or "..".
  while (!out.empty() && out.front() == '.')
    out.erase(out.begin());
  return out.empty() ? std::string("settings") : out;
}

std::string default_settings_dir() {
  const fs::path dir = cvc::net::private_file::config_dir();
  return dir.empty() ? std::string() : (dir / "shell").string();
}

// ---- natively: a file ------------------------------------------------------------------------

namespace {

class FileStore final : public SettingsStore {
public:
  explicit FileStore(fs::path dir) : dir_(std::move(dir)) {}

  std::optional<std::string> read(const std::string &name, std::string *error) override {
    const fs::path file = path(name);
    std::error_code ec;
    if (!fs::exists(file, ec))
      return std::nullopt; // nothing kept yet
    if (!cvc::net::private_file::check_writable_by_owner_only(file, kWhat, error))
      return std::nullopt;
    if (fs::file_size(file, ec) > kSavedReadMax || ec) {
      if (error)
        *error = std::string(kWhat) + " '" + file.string() + "' is too large to be one";
      return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
      if (error)
        *error = std::string("cannot read ") + kWhat + " '" + file.string() + "'";
      return std::nullopt;
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }

  bool write(const std::string &name, const std::string &text, std::string *error) override {
    return cvc::net::private_file::write(path(name), text, kWhat, error);
  }

  std::string where(const std::string &name) const override { return path(name).string(); }

private:
  fs::path path(const std::string &name) const {
    return dir_ / (settings_name(name) + ".settings");
  }
  fs::path dir_;
};

class MemoryStore final : public SettingsStore {
public:
  std::optional<std::string> read(const std::string &name, std::string *) override {
    std::lock_guard<std::mutex> lock(m_);
    const auto it = texts_.find(settings_name(name));
    if (it == texts_.end())
      return std::nullopt;
    return it->second;
  }
  bool write(const std::string &name, const std::string &text, std::string *) override {
    std::lock_guard<std::mutex> lock(m_);
    texts_[settings_name(name)] = text;
    return true;
  }
  std::string where(const std::string &name) const override {
    return "memory '" + settings_name(name) + "'";
  }

private:
  std::mutex m_;
  std::map<std::string, std::string> texts_;
};

} // namespace

std::shared_ptr<SettingsStore> file_settings_store(std::string dir) {
  if (dir.empty())
    dir = default_settings_dir();
  if (dir.empty())
    return nullptr;
  return std::make_shared<FileStore>(fs::path(dir));
}

std::shared_ptr<SettingsStore> memory_settings_store() { return std::make_shared<MemoryStore>(); }

// ---- in the browser: localStorage ------------------------------------------------------------

#if defined(__EMSCRIPTEN__)
EM_JS_DEPS(cvc_saved_settings, "$UTF8ToString,$stringToUTF8,$lengthBytesUTF8");
// Only == and != in these bodies: clang-format and the preprocessor read them as C++ tokens and
// would split === and !== (see net_policy.cpp). The text is copied into memory the C++ side
// allocated, so nothing here needs _malloc exported.
// The UTF-8 length of what is kept under `key`; -1 when nothing is (or there is no localStorage).
EM_JS(int, cvc_ariadne_local_length, (const char *key), {
  try {
    if (typeof localStorage == "object" && localStorage) {
      var v = localStorage.getItem(UTF8ToString(key));
      if (v != null)
        return lengthBytesUTF8(String(v));
    }
  } catch (e) {
  }
  return -1;
});
// Copy it into `out`, `size` bytes with its NUL; its length, or -1 when it is gone or changed size.
EM_JS(int, cvc_ariadne_local_copy, (const char *key, char *out, int size), {
  try {
    var v = localStorage.getItem(UTF8ToString(key));
    if (v == null)
      return -1;
    var s = String(v);
    if (lengthBytesUTF8(s) + 1 != size)
      return -1;
    stringToUTF8(s, out, size);
    return size - 1;
  } catch (e) {
    return -1;
  }
});
// 1 kept, 0 refused (the quota, or the user turned the site's storage off), -1 no localStorage.
EM_JS(int, cvc_ariadne_local_set, (const char *key, const char *value), {
  try {
    if (typeof localStorage != "object" || !localStorage)
      return -1;
    localStorage.setItem(UTF8ToString(key), UTF8ToString(value));
    return 1;
  } catch (e) {
    return 0;
  }
});

namespace {
class BrowserStore final : public SettingsStore {
public:
  std::optional<std::string> read(const std::string &name, std::string *) override {
    const std::string k = key(name);
    for (int tries = 0; tries < 3; ++tries) { // another tab may write it between the two calls
      const int n = cvc_ariadne_local_length(k.c_str());
      if (n < 0)
        return std::nullopt;
      std::string out(static_cast<std::size_t>(n) + 1, '\0');
      if (cvc_ariadne_local_copy(k.c_str(), out.data(), n + 1) == n) {
        out.resize(static_cast<std::size_t>(n));
        return out;
      }
    }
    return std::nullopt;
  }
  bool write(const std::string &name, const std::string &text, std::string *error) override {
    const int r = cvc_ariadne_local_set(key(name).c_str(), text.c_str());
    if (r == 1)
      return true;
    if (error)
      *error = r < 0
                   ? std::string("this page has no localStorage: ") + kWhat + " are not kept"
                   : std::string("the browser refused to keep ") + kWhat + " (" + where(name) + ")";
    return false;
  }
  std::string where(const std::string &name) const override {
    return "localStorage['" + key(name) + "']";
  }

private:
  static std::string key(const std::string &name) { return "cvc.settings." + settings_name(name); }
};
} // namespace

std::shared_ptr<SettingsStore> browser_settings_store() { return std::make_shared<BrowserStore>(); }
std::shared_ptr<SettingsStore> default_settings_store(std::string) {
  return browser_settings_store();
}
#else
std::shared_ptr<SettingsStore> browser_settings_store() { return nullptr; }
std::shared_ptr<SettingsStore> default_settings_store(std::string dir) {
  return file_settings_store(std::move(dir));
}
#endif

} // namespace ariadne
} // namespace cvc
