// Ariadne — files the user picked. See files.h.

#include <algorithm>
#include <cctype>
#include <cvc/ariadne/files.h>
#include <cvc/core/app.h>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#ifdef __EMSCRIPTEN__
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/media_save.h> // browser_save_file: a target the page downloads
#include <emscripten.h>
#include <memory>
#include <thread>
#ifdef __EMSCRIPTEN_PTHREADS__
#include <emscripten/proxying.h> // a pool thread's read, run on the page's thread
#include <emscripten/threading.h>
#endif
#endif

namespace cvc {
namespace ariadne {

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

} // namespace

std::string path_utf8(const std::filesystem::path &p) {
  const auto u8 = p.u8string();
  return std::string(u8.begin(), u8.end());
}
std::filesystem::path utf8_path(const std::string &utf8) {
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

namespace {

// The extension of `name`, lowercase, without the dot ("" when it has none).
std::string extension(const std::string &name) {
  const std::size_t slash = name.find_last_of("/\\");
  const std::size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash) ||
      dot + 1 >= name.size())
    return std::string();
  return lower(name.substr(dot + 1));
}

// The common types, by extension: what a picker filters on and an upload labels a file with.
struct MimeEntry {
  const char *ext;
  const char *type;
};
constexpr MimeEntry kMimeTypes[] = {
    {"png", "image/png"},         {"jpg", "image/jpeg"},        {"jpeg", "image/jpeg"},
    {"gif", "image/gif"},         {"webp", "image/webp"},       {"avif", "image/avif"},
    {"bmp", "image/bmp"},         {"svg", "image/svg+xml"},     {"tif", "image/tiff"},
    {"tiff", "image/tiff"},       {"heic", "image/heic"},       {"ico", "image/x-icon"},
    {"mp4", "video/mp4"},         {"m4v", "video/mp4"},         {"webm", "video/webm"},
    {"mov", "video/quicktime"},   {"mkv", "video/x-matroska"},  {"ogv", "video/ogg"},
    {"mp3", "audio/mpeg"},        {"m4a", "audio/mp4"},         {"ogg", "audio/ogg"},
    {"oga", "audio/ogg"},         {"opus", "audio/ogg"},        {"wav", "audio/wav"},
    {"flac", "audio/flac"},       {"txt", "text/plain"},        {"md", "text/markdown"},
    {"csv", "text/csv"},          {"html", "text/html"},        {"htm", "text/html"},
    {"json", "application/json"}, {"pdf", "application/pdf"},   {"zip", "application/zip"},
    {"gz", "application/gzip"},   {"tar", "application/x-tar"}, {"xml", "application/xml"},
    {"yaml", "application/yaml"}, {"yml", "application/yaml"},  {"ari", "application/yaml"},
};

constexpr const char *kOctets = "application/octet-stream";

// A file on disk: opened for each read, so nothing is held open between them.
class LocalFile : public FileSource {
public:
  LocalFile(std::filesystem::path path, std::uint64_t size)
      : path_(std::move(path)), size_(size), name_(path_utf8(path_.filename())),
        type_(guess_mime_type(name_)) {}
  std::string name() const override { return name_; }
  std::uint64_t size() const override { return size_; }
  std::string type() const override { return type_; }
  void read(std::uint64_t offset, std::size_t length, ReadDone done) override {
    std::error_code ec;
    const std::uintmax_t now = std::filesystem::file_size(path_, ec);
    if (ec) {
      done(std::string(), name_ + ": " + ec.message());
      return;
    }
    if (now != size_) {
      done(std::string(), name_ + ": the file changed since it was picked");
      return;
    }
    if (offset >= size_) {
      done(std::string(), std::string());
      return;
    }
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
      done(std::string(), name_ + ": can't open it");
      return;
    }
    const std::uint64_t n = std::min<std::uint64_t>(length, size_ - offset);
    std::string bytes(static_cast<std::size_t>(n), '\0');
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(bytes.data(), static_cast<std::streamsize>(n));
    if (static_cast<std::uint64_t>(in.gcount()) != n) {
      done(std::string(), name_ + ": the file changed since it was picked");
      return;
    }
    done(std::move(bytes), std::string());
  }

private:
  std::filesystem::path path_;
  std::uint64_t size_;
  std::string name_;
  std::string type_;
};

class MemoryFile : public FileSource {
public:
  MemoryFile(std::string name, std::string bytes, std::string type)
      : name_(std::move(name)), bytes_(std::move(bytes)), type_(std::move(type)) {}
  std::string name() const override { return name_; }
  std::uint64_t size() const override { return bytes_.size(); }
  std::string type() const override { return type_; }
  void read(std::uint64_t offset, std::size_t length, ReadDone done) override {
    if (offset >= bytes_.size()) {
      done(std::string(), std::string());
      return;
    }
    done(bytes_.substr(static_cast<std::size_t>(offset), length), std::string());
  }

private:
  std::string name_;
  std::string bytes_;
  std::string type_;
};

// Write `bytes` at `path`: "" or why not. They go into a new file beside it, which then takes its
// place, so a write that fails part way (a full disk) leaves what was there. A link is written
// through, and a file keeps its permissions. What no file can take the place of (a device), and a
// file in a folder that takes no new one, are written in place.
std::string write_whole(const std::filesystem::path &path, const std::string &bytes) {
  namespace fs = std::filesystem;
  const auto put = [&bytes](const fs::path &at) {
    std::ofstream out(at, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return static_cast<bool>(out);
  };
  const std::string no = "can't write it there";
  std::error_code ec;
  fs::path target = path;
  if (fs::is_symlink(path, ec))
    if (const fs::path at = fs::canonical(path, ec); !ec)
      target = at;
  const fs::file_status was = fs::status(target, ec);
  if (fs::exists(was) && !fs::is_regular_file(was))
    return !fs::is_directory(was) && put(target) ? std::string() : no;
  // A file that may not be written is not replaced either.
  if (fs::exists(was) && !std::ofstream(target, std::ios::binary | std::ios::app))
    return no;
  // A name no other save in this folder is using.
  fs::path part;
  for (int i = 0; i < 100 && part.empty(); ++i) {
    fs::path p = target;
    p += ".saving-" + std::to_string(i);
    if (!fs::exists(fs::symlink_status(p, ec)))
      part = std::move(p);
  }
  if (part.empty() || !std::ofstream(part, std::ios::binary))
    return put(target) ? std::string() : no;
  const bool written = put(part);
  if (written && fs::exists(was))
    fs::permissions(part, was.permissions(), ec);
  ec.clear();
  if (written)
    fs::rename(part, target, ec);
  if (written && !ec)
    return std::string();
  std::error_code gone;
  fs::remove(part, gone);
  return ec ? no + ": " + ec.message() : no;
}

// A file on disk to write.
class LocalTarget : public FileTarget {
public:
  explicit LocalTarget(std::filesystem::path path)
      : path_(std::move(path)), name_(path_utf8(path_.filename())), type_(guess_mime_type(name_)) {}
  std::string name() const override { return name_; }
  std::string type() const override { return type_; }
  std::string path() const override { return path_utf8(path_); }
  void write(std::string bytes, WriteDone done) override {
    const std::string why = write_whole(path_, bytes);
    done(why.empty() ? std::string() : name_ + ": " + why);
  }

private:
  std::filesystem::path path_;
  std::string name_;
  std::string type_;
};

} // namespace

std::string guess_mime_type(const std::string &name) {
  const std::string ext = extension(name);
  for (const MimeEntry &e : kMimeTypes)
    if (ext == e.ext)
      return e.type;
  return kOctets;
}

std::string mime_extension(const std::string &type) {
  std::string t = lower(type.substr(0, type.find(';')));
  while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
    t.pop_back();
  if (t == "image/jpg" || t == "image/pjpeg") // names servers give JPEG too
    t = "image/jpeg";
  else if (t == "audio/x-wav" || t == "audio/wave")
    t = "audio/wav";
  for (const MimeEntry &e : kMimeTypes) // a type's first extension is its usual one
    if (t == e.type)
      return e.ext;
  return std::string();
}

std::shared_ptr<FileSource> local_file_source(const std::string &path, std::string *error) {
  std::error_code ec;
  const std::filesystem::path p = utf8_path(path);
  if (!std::filesystem::is_regular_file(p, ec)) {
    if (error)
      *error = path + ": " + (ec ? ec.message() : std::string("not a file"));
    return nullptr;
  }
  const std::uintmax_t size = std::filesystem::file_size(p, ec);
  if (ec) {
    if (error)
      *error = path + ": " + ec.message();
    return nullptr;
  }
  std::ifstream probe(p, std::ios::binary);
  if (!probe) {
    if (error)
      *error = path + ": can't open it";
    return nullptr;
  }
  return std::make_shared<LocalFile>(std::filesystem::absolute(p, ec), size);
}

std::shared_ptr<FileTarget> local_file_target(const std::string &path) {
  std::error_code ec;
  const std::filesystem::path p = utf8_path(path), abs = std::filesystem::absolute(p, ec);
  return std::make_shared<LocalTarget>(ec ? p : abs);
}

std::shared_ptr<FileSource> memory_file_source(std::string name, std::string bytes,
                                               std::string type) {
  if (type.empty())
    type = guess_mime_type(name);
  return std::make_shared<MemoryFile>(std::move(name), std::move(bytes), std::move(type));
}

bool file_accepted(const std::vector<std::string> &accept, const std::string &name,
                   const std::string &type) {
  if (accept.empty())
    return true;
  const std::string ext = extension(name);
  const std::string t = lower(type);
  for (const std::string &raw : accept) {
    const std::string a = lower(raw);
    if (a.empty())
      continue;
    if (a[0] == '.') {
      if (a.substr(1) == ext)
        return true;
    } else if (a.size() > 2 && a.compare(a.size() - 2, 2, "/*") == 0) {
      if (t.compare(0, a.size() - 1, a, 0, a.size() - 1) == 0)
        return true;
    } else if (a == t) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> accepted_extensions(const std::vector<std::string> &accept) {
  std::vector<std::string> out;
  const auto add = [&](const std::string &e) {
    if (!e.empty() && std::find(out.begin(), out.end(), e) == out.end())
      out.push_back(e);
  };
  for (const std::string &raw : accept) {
    const std::string a = lower(raw);
    if (a.empty())
      continue;
    if (a[0] == '.') {
      add(a.substr(1));
      continue;
    }
    const bool wild = a.size() > 2 && a.compare(a.size() - 2, 2, "/*") == 0;
    for (const MimeEntry &e : kMimeTypes) {
      const std::string type = e.type;
      if (wild ? type.compare(0, a.size() - 1, a, 0, a.size() - 1) == 0 : type == a)
        add(e.ext);
    }
  }
  return out;
}

std::string PickedFiles::add(std::shared_ptr<FileSource> file) {
  std::lock_guard<std::mutex> lock(m_);
  if (files_.size() + targets_.size() >= kMaxFiles)
    return std::string();
  std::string handle = "file:" + std::to_string(next_++);
  files_.emplace(handle, std::move(file));
  return handle;
}

std::string PickedFiles::add_target(std::shared_ptr<FileTarget> target, std::string principal) {
  std::lock_guard<std::mutex> lock(m_);
  if (files_.size() + targets_.size() >= kMaxFiles)
    return std::string();
  std::string handle = "file:" + std::to_string(next_++);
  targets_.emplace(handle, Target{std::move(target), std::move(principal)});
  return handle;
}

std::shared_ptr<FileTarget> PickedFiles::find_target(const std::string &handle,
                                                     const std::string &principal) const {
  std::lock_guard<std::mutex> lock(m_);
  const auto it = targets_.find(handle);
  return it == targets_.end() || it->second.principal != principal ? nullptr : it->second.to;
}

std::shared_ptr<FileSource> PickedFiles::find(const std::string &handle) const {
  std::lock_guard<std::mutex> lock(m_);
  const auto it = files_.find(handle);
  return it == files_.end() ? nullptr : it->second;
}

bool PickedFiles::forget(const std::string &handle) {
  std::lock_guard<std::mutex> lock(m_);
  return files_.erase(handle) + targets_.erase(handle) != 0;
}

bool PickedFiles::forget(const std::string &handle, const std::string &principal) {
  std::lock_guard<std::mutex> lock(m_);
  if (const auto it = targets_.find(handle);
      it != targets_.end() && it->second.principal != principal)
    return false;
  return files_.erase(handle) + targets_.erase(handle) != 0;
}

std::size_t PickedFiles::size() const {
  std::lock_guard<std::mutex> lock(m_);
  return files_.size() + targets_.size();
}

PickedFiles &picked_files(cvc::app &app) { return app.slot<PickedFiles>(); }

#ifdef __EMSCRIPTEN__

// The page's side: Module.cvcFiles holds the File objects picked ({files: {id: File}}) and the
// operations out ({ops: {op: {done, ...}}}), numbered by the page, so nothing on this side is kept
// between calls. When an operation it was handed a `ctx` for settles, the page calls back
// (cvc_files_settled, below) from the browser's own event: the input's change or cancel, the read's
// promise. Not from a timer: a hidden tab's timers run about once a second (once a minute after
// five minutes hidden), which held an upload to a chunk or two a second. An answer the page has
// before it returns comes from a microtask, after this side's call is over.
// clang-format off
// What the bodies below call, whatever else the program links.
EM_JS_DEPS(cvc_files, "$UTF8ToString,$stringToUTF8,$lengthBytesUTF8");

EM_JS(int, cvc_files_pick, (const char *accept, int multiple, void *ctx), {
  if (typeof document === 'undefined' || !document.body) return 0;
  var reg = Module.cvcFiles = Module.cvcFiles || {next: 1, op: 1, files: {}, ops: {}};
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, ids: []};
  var settle = function() { _cvc_files_settled(ctx, op); };
  try {
    var input = document.createElement('input');
    input.type = 'file';
    var a = UTF8ToString(accept);
    if (a) input.accept = a;
    input.multiple = !!multiple;
    input.style.position = 'fixed';
    input.style.left = '-10000px';
    input.style.opacity = '0';
    input.setAttribute('aria-hidden', 'true');
    var finish = function() {
      if (st.done) return;
      st.done = true;
      for (var i = 0; input.files && i < input.files.length; ++i) {
        var id = reg.next++;
        reg.files[id] = input.files[i];
        st.ids.push(id);
      }
      if (input.parentNode) input.parentNode.removeChild(input);
      Promise.resolve().then(settle); // even an input that answers inside click()
    };
    input.addEventListener('change', finish);
    input.addEventListener('cancel', finish); // no files: the user closed the dialog
    document.body.appendChild(input);
    input.click();
  } catch (e) {
    if (!st.done) {
      st.done = true;
      st.error = String((e && e.message) || e);
      Promise.resolve().then(settle);
    }
  }
  return op;
});

EM_JS(int, cvc_files_op_done, (int op), {
  var st = Module.cvcFiles && Module.cvcFiles.ops[op];
  return !st ? -1 : st.done ? 1 : 0;
});

EM_JS(int, cvc_files_op_count, (int op), {
  var st = Module.cvcFiles.ops[op];
  return st.ids ? st.ids.length : st.n || 0;
});

EM_JS(int, cvc_files_op_id, (int op, int i), { return Module.cvcFiles.ops[op].ids[i]; });

EM_JS(char *, cvc_files_op_error, (int op), {
  var st = Module.cvcFiles.ops[op];
  var s = (st && st.error) || '';
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});

EM_JS(void, cvc_files_op_free, (int op), { if (Module.cvcFiles) delete Module.cvcFiles.ops[op]; });

EM_JS(char *, cvc_files_name, (int id), {
  var f = Module.cvcFiles.files[id];
  var s = (f && f.name) || '';
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});

EM_JS(char *, cvc_files_type, (int id), {
  var f = Module.cvcFiles.files[id];
  var s = (f && f.type) || '';
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});

EM_JS(double, cvc_files_size, (int id), {
  var f = Module.cvcFiles.files[id];
  return f ? f.size : -1;
});

EM_JS(void, cvc_files_release, (int id), { if (Module.cvcFiles) delete Module.cvcFiles.files[id]; });

// Read [offset, offset + length) of file `id` into `dst` (length bytes the caller keeps until the
// operation is done). The count read lands in the op's `n`. With a `ctx` the page calls back when
// the read settles; without one (a pool thread's read, which waits) the caller asks
// (cvc_files_op_done).
EM_JS(int, cvc_files_read, (int id, double offset, int length, unsigned char *dst, void *ctx), {
  var reg = Module.cvcFiles;
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, n: 0};
  var settle = function() { if (ctx) _cvc_files_settled(ctx, op); };
  var f = reg.files[id];
  if (!f) {
    st.done = true;
    st.error = 'the file is gone';
    Promise.resolve().then(settle);
    return op;
  }
  // Settles once whatever fails: the read, or the copy into the heap.
  f.slice(offset, offset + length).arrayBuffer().then(function(buf) {
    var bytes = new Uint8Array(buf);
    HEAPU8.set(bytes, dst);
    st.n = bytes.length;
  }).catch(function(e) {
    st.n = 0;
    st.error = String((e && e.message) || e) || 'the read failed';
  }).then(function() {
    st.done = true;
    settle();
  });
  return op;
});

// The page's private files (OPFS, docs/ARIADNE.md §5.32): a folder's entries, a file in them
// (registered as a picked one is, by id), and a picked file kept among them. Each is an operation
// settled as the others are. No async function or for-await, which the build's JS minifier may not
// read: promise chains, and a folder's entries one next() at a time.
EM_JS(int, cvc_opfs_available, (), {
  return (typeof navigator !== 'undefined' && navigator.storage &&
          typeof navigator.storage.getDirectory === 'function') ? 1 : 0;
});

EM_JS(int, cvc_opfs_list, (const char *dir, void *ctx), {
  var reg = Module.cvcFiles = Module.cvcFiles || {next: 1, op: 1, files: {}, ops: {}};
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, ids: [], entries: []};
  var parts = UTF8ToString(dir).split('/').filter(function(p) { return p.length > 0; });
  var walk = function(d, i) {
    return i >= parts.length ? d : d.getDirectoryHandle(parts[i]).then(function(n) {
      return walk(n, i + 1);
    });
  };
  navigator.storage.getDirectory().then(function(root) { return walk(root, 0); }).then(function(d) {
    var it = d.values();
    var next = function() {
      return it.next().then(function(r) {
        if (r.done) return null;
        var h = r.value;
        var e = {name: h.name, dir: h.kind === 'directory', size: 0};
        st.entries.push(e);
        if (e.dir) return next();
        return h.getFile().then(function(f) { e.size = f.size; }, function() {}).then(next);
      });
    };
    return next();
  }).catch(function(e) {
    st.error = String((e && e.message) || e) || 'the folder could not be read';
  }).then(function() {
    st.done = true;
    _cvc_files_settled(ctx, op);
  });
  return op;
});

EM_JS(int, cvc_opfs_entry_count, (int op), {
  var st = Module.cvcFiles.ops[op];
  return st && st.entries ? st.entries.length : 0;
});

EM_JS(char *, cvc_opfs_entry_name, (int op, int i), {
  var s = Module.cvcFiles.ops[op].entries[i].name || '';
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});

EM_JS(int, cvc_opfs_entry_dir, (int op, int i), {
  return Module.cvcFiles.ops[op].entries[i].dir ? 1 : 0;
});

EM_JS(double, cvc_opfs_entry_size, (int op, int i), {
  return Module.cvcFiles.ops[op].entries[i].size || 0;
});

EM_JS(int, cvc_opfs_open, (const char *path, void *ctx), {
  var reg = Module.cvcFiles = Module.cvcFiles || {next: 1, op: 1, files: {}, ops: {}};
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, ids: []};
  var parts = UTF8ToString(path).split('/').filter(function(p) { return p.length > 0; });
  var name = parts.pop();
  var walk = function(d, i) {
    return i >= parts.length ? d : d.getDirectoryHandle(parts[i]).then(function(n) {
      return walk(n, i + 1);
    });
  };
  navigator.storage.getDirectory().then(function(root) { return walk(root, 0); }).then(function(d) {
    return d.getFileHandle(name);
  }).then(function(h) { return h.getFile(); }).then(function(f) {
    var id = reg.next++;
    reg.files[id] = f;
    st.ids.push(id);
  }).catch(function(e) {
    st.error = String((e && e.message) || e) || 'the file could not be opened';
  }).then(function() {
    st.done = true;
    _cvc_files_settled(ctx, op);
  });
  return op;
});

EM_JS(int, cvc_opfs_keep, (int id, const char *dir, void *ctx), {
  var reg = Module.cvcFiles;
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, ids: []};
  var f = reg.files[id];
  var parts = UTF8ToString(dir).split('/').filter(function(p) { return p.length > 0; });
  var walk = function(d, i) {
    return i >= parts.length ? d : d.getDirectoryHandle(parts[i], {create: true}).then(function(n) {
      return walk(n, i + 1);
    });
  };
  var handle = null;
  Promise.resolve().then(function() {
    if (!f) throw new Error('the file is gone');
    return navigator.storage.getDirectory();
  }).then(function(root) { return walk(root, 0); }).then(function(d) {
    return d.getFileHandle(f.name, {create: true});
  }).then(function(h) {
    handle = h;
    if (typeof h.createWritable !== 'function') throw new Error('this browser cannot write them');
    return h.createWritable();
  }).then(function(w) {
    return w.write(f).then(function() { return w.close(); });
  }).then(function() { return handle.getFile(); }).then(function(kept) {
    var nid = reg.next++;
    reg.files[nid] = kept;
    st.ids.push(nid);
  }).catch(function(e) {
    st.error = String((e && e.message) || e) || 'the file could not be kept';
  }).then(function() {
    st.done = true;
    _cvc_files_settled(ctx, op);
  });
  return op;
});

// Write a private file whole, in a folder that is there. The bytes are copied before this returns
// (slice, so they leave a threaded build's shared heap too). What was there stays until the new
// file is complete: createWritable writes a copy, which close() puts in its place. A new file whose
// write fails goes again, rather than stay there empty.
EM_JS(int, cvc_opfs_write, (const char *path, const unsigned char *bytes, double n, void *ctx), {
  var reg = Module.cvcFiles = Module.cvcFiles || {next: 1, op: 1, files: {}, ops: {}};
  var op = reg.op++;
  var st = reg.ops[op] = {done: false, ids: []};
  var data = HEAPU8.slice(bytes, bytes + n);
  var parts = UTF8ToString(path).split('/').filter(function(p) { return p.length > 0; });
  var name = parts.pop();
  var walk = function(d, i) {
    return i >= parts.length ? d : d.getDirectoryHandle(parts[i]).then(function(n) {
      return walk(n, i + 1);
    });
  };
  var made = null;
  navigator.storage.getDirectory().then(function(root) { return walk(root, 0); }).then(function(d) {
    return d.getFileHandle(name).catch(function() {
      return d.getFileHandle(name, {create: true}).then(function(h) {
        made = d;
        return h;
      });
    });
  }).then(function(h) {
    if (typeof h.createWritable !== 'function') throw new Error('this browser cannot write them');
    return h.createWritable();
  }).then(function(w) {
    return w.write(data).then(function() { return w.close(); });
  }).catch(function(e) {
    st.error = String((e && e.message) || e) || 'the file could not be written';
    return made ? made.removeEntry(name).catch(function() {}) : null;
  }).then(function() {
    st.done = true;
    _cvc_files_settled(ctx, op);
  });
  return op;
});

EM_JS(int, cvc_files_have_page, (), {
  return typeof document !== 'undefined' && document.body ? 1 : 0;
});
// clang-format on

namespace {

std::string take_js_string(char *p) {
  std::string s = p ? p : "";
  std::free(p);
  return s;
}

// Whether this is the page's own thread, where its File objects are (always, without threads).
bool on_page_thread() {
#ifdef __EMSCRIPTEN_PTHREADS__
  return emscripten_is_main_runtime_thread() != 0;
#else
  return true;
#endif
}

// Run `f` on the page's thread and wait for it: in a build with threads, an upload's reads come
// from the app's background pool (net_intrinsics.cpp's kernel), and the File is the page's.
template <class F> void at_page(F &&f) {
#ifdef __EMSCRIPTEN_PTHREADS__
  if (!on_page_thread()) {
    struct Call {
      F *f;
    } call{&f};
    emscripten_proxy_sync(
        emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
        [](void *p) { (*static_cast<Call *>(p)->f)(); }, &call);
    return;
  }
#endif
  f();
}

// Something waiting for an operation the page settles (a pick, a read): handed to the page as that
// operation's `ctx`, and taken back, once, when it settles (cvc_files_settled).
struct PendingOp {
  virtual ~PendingOp() = default;
  virtual void settled(int op) = 0;
};

// A file the page picked: its File stays on the page, by id, until this goes.
class BrowserFile : public FileSource {
public:
  explicit BrowserFile(int id)
      : id_(id), name_(take_js_string(cvc_files_name(id))),
        size_(static_cast<std::uint64_t>(std::max(0.0, cvc_files_size(id)))) {
    type_ = take_js_string(cvc_files_type(id));
    if (type_.empty())
      type_ = guess_mime_type(name_);
  }
  ~BrowserFile() override {
    const int id = id_;
    at_page([id] { cvc_files_release(id); });
  }
  std::string name() const override { return name_; }
  std::uint64_t size() const override { return size_; }
  std::string type() const override { return type_; }
  int id() const { return id_; } // the page's File, in Module.cvcFiles
  // From the page's thread, a read answers later, from its event loop; from a pool thread (a
  // build with threads) it waits for the page and answers before it returns.
  bool reads_async() const override { return true; }

  void read(std::uint64_t offset, std::size_t length, ReadDone done) override {
    if (offset >= size_) {
      done(std::string(), std::string());
      return;
    }
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(length, size_ - offset));
    if (!on_page_thread()) {
      // A pool thread (a build with threads): the page reads, this thread waits for it.
      std::string bytes(n, '\0');
      int op = 0;
      at_page([&] {
        op = cvc_files_read(id_, static_cast<double>(offset), static_cast<int>(n),
                            reinterpret_cast<unsigned char *>(bytes.data()), nullptr);
      });
      int state = 0;
      while (state == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        at_page([&] { state = cvc_files_op_done(op); });
      }
      std::string error;
      int got = 0;
      at_page([&] {
        error = take_js_string(cvc_files_op_error(op));
        got = error.empty() ? cvc_files_op_count(op) : 0;
        cvc_files_op_free(op);
      });
      if (!error.empty()) {
        done(std::string(), "the browser could not read the file: " + error);
        return;
      }
      bytes.resize(static_cast<std::size_t>(std::max(0, got)));
      done(std::move(bytes), std::string());
      return;
    }
    // The page's thread: the page calls back when the read settles (Read::settled).
    auto r = std::make_unique<Read>();
    r->bytes.resize(n);
    r->done = std::move(done);
    unsigned char *dst = reinterpret_cast<unsigned char *>(r->bytes.data());
    cvc_files_read(id_, static_cast<double>(offset), static_cast<int>(n), dst, r.release());
  }

private:
  // A read out: its buffer lives until the page has written it (or failed), whatever the reader
  // does meanwhile.
  struct Read : PendingOp {
    std::string bytes;
    ReadDone done;
    void settled(int op) override {
      const std::string error = take_js_string(cvc_files_op_error(op));
      const int got = error.empty() ? cvc_files_op_count(op) : 0;
      cvc_files_op_free(op);
      bytes.resize(static_cast<std::size_t>(std::max(0, got)));
      if (error.empty())
        done(std::move(bytes), std::string());
      else
        done(std::string(), "the browser could not read the file: " + error);
    }
  };

  int id_;
  std::string name_;
  std::uint64_t size_;
  std::string type_;
};

// A pick out: the page calls back when the user picks or closes the dialog.
struct PendingPick : PendingOp {
  FilePickDone done;
  void settled(int op) override {
    const std::string error = take_js_string(cvc_files_op_error(op));
    std::vector<std::shared_ptr<FileSource>> files;
    const int n = error.empty() ? cvc_files_op_count(op) : 0;
    for (int i = 0; i < n; ++i)
      files.push_back(std::make_shared<BrowserFile>(cvc_files_op_id(op, i)));
    cvc_files_op_free(op);
    done(std::move(files), error.empty() ? error : "the browser's file picker: " + error);
  }
};

// A write out: the page calls back once the file is there, or with why it is not.
struct PendingWrite : PendingOp {
  FileTarget::WriteDone done;
  std::string name;
  void settled(int op) override {
    const std::string error = take_js_string(cvc_files_op_error(op));
    cvc_files_op_free(op);
    done(error.empty() ? error : name + ": " + error);
  }
};

// One of the page's private files, to write.
class BrowserTarget : public FileTarget {
public:
  explicit BrowserTarget(std::string path)
      : path_(std::move(path)), name_(path_.substr(path_.find_last_of('/') + 1)),
        type_(guess_mime_type(name_)) {}
  std::string name() const override { return name_; }
  std::string type() const override { return type_; }
  bool writes_async() const override { return true; }
  // From any thread: the page copies the bytes before this returns, and answers on its own thread.
  void write(std::string bytes, WriteDone done) override {
    auto write = std::make_unique<PendingWrite>();
    write->done = std::move(done);
    write->name = name_;
    PendingWrite *const ctx = write.release(); // the page's until it settles (cvc_files_settled)
    at_page([&] {
      cvc_opfs_write(path_.c_str(), reinterpret_cast<const unsigned char *>(bytes.data()),
                     static_cast<double>(bytes.size()), ctx);
    });
  }

private:
  std::string path_;
  std::string name_;
  std::string type_;
};

// A download: the page saves it where the browser does, or asks.
class DownloadTarget : public FileTarget {
public:
  explicit DownloadTarget(std::string name)
      : name_(std::move(name)), type_(guess_mime_type(name_)) {}
  std::string name() const override { return name_; }
  std::string type() const override { return type_; }
  void write(std::string bytes, WriteDone done) override {
    bool ok = false;
    at_page([&] { ok = browser_save_file(name_, type_, bytes); });
    done(ok ? std::string() : name_ + ": this page cannot download it");
  }

private:
  std::string name_;
  std::string type_;
};

// A listing out: the page calls back with the folder's entries.
struct PendingList : PendingOp {
  BrowserListDone done;
  void settled(int op) override {
    const std::string error = take_js_string(cvc_files_op_error(op));
    std::vector<BrowserEntry> entries;
    const int n = error.empty() ? cvc_opfs_entry_count(op) : 0;
    for (int i = 0; i < n; ++i) {
      BrowserEntry e;
      e.name = take_js_string(cvc_opfs_entry_name(op, i));
      e.dir = cvc_opfs_entry_dir(op, i) != 0;
      e.size = static_cast<std::uint64_t>(std::max(0.0, cvc_opfs_entry_size(op, i)));
      entries.push_back(std::move(e));
    }
    cvc_files_op_free(op);
    done(std::move(entries), error);
  }
};

} // namespace

bool browser_files_available() { return on_page_thread() && cvc_opfs_available() != 0; }

bool browser_list_files(const std::string &dir, BrowserListDone done) {
  if (!browser_files_available())
    return false;
  auto list = std::make_unique<PendingList>();
  list->done = std::move(done);
  cvc_opfs_list(dir.c_str(), list.get());
  list.release(); // the page's until it settles (cvc_files_settled)
  return true;
}

bool browser_open_file(const std::string &path, FilePickDone done) {
  if (!browser_files_available())
    return false;
  auto open = std::make_unique<PendingPick>();
  open->done = std::move(done);
  cvc_opfs_open(path.c_str(), open.get());
  open.release();
  return true;
}

bool browser_keep_file(const std::shared_ptr<FileSource> &file, const std::string &dir,
                       FilePickDone done) {
  const auto *picked = dynamic_cast<const BrowserFile *>(file.get());
  if (!picked || !browser_files_available())
    return false;
  auto keep = std::make_unique<PendingPick>();
  keep->done = std::move(done);
  cvc_opfs_keep(picked->id(), dir.c_str(), keep.get());
  keep.release();
  return true;
}

std::shared_ptr<FileTarget> browser_file_target(const std::string &path) {
  return browser_files_available() ? std::make_shared<BrowserTarget>(path) : nullptr;
}

std::shared_ptr<FileTarget> browser_download_target(const std::string &name) {
  return on_page_thread() && cvc_files_have_page() ? std::make_shared<DownloadTarget>(name)
                                                   : nullptr;
}

bool browser_pick_files(const FilePickRequest &req, FilePickDone done) {
  std::string accept;
  for (const std::string &a : req.accept)
    accept += (accept.empty() ? "" : ",") + a;
  auto pick = std::make_unique<PendingPick>();
  pick->done = std::move(done);
  // The page never settles before this call returns, so `pick` is still here to hand over.
  if (cvc_files_pick(accept.c_str(), req.multiple ? 1 : 0, pick.get()) == 0)
    return false; // no page to ask
  pick.release(); // the page's until it settles (cvc_files_settled)
  return true;
}

#else

bool browser_pick_files(const FilePickRequest &, FilePickDone) { return false; }
bool browser_files_available() { return false; }
bool browser_list_files(const std::string &, BrowserListDone) { return false; }
bool browser_open_file(const std::string &, FilePickDone) { return false; }
bool browser_keep_file(const std::shared_ptr<FileSource> &, const std::string &, FilePickDone) {
  return false;
}
std::shared_ptr<FileTarget> browser_file_target(const std::string &) { return nullptr; }
std::shared_ptr<FileTarget> browser_download_target(const std::string &) { return nullptr; }

#endif

} // namespace ariadne
} // namespace cvc

#ifdef __EMSCRIPTEN__
// The page calls here when an operation it was handed a `ctx` for settles (cvc_files_pick,
// cvc_files_read): `ctx` is the PendingOp waiting for it, which goes with this call.
extern "C" EMSCRIPTEN_KEEPALIVE void cvc_files_settled(void *ctx, int op) {
  std::unique_ptr<cvc::ariadne::PendingOp> pending(static_cast<cvc::ariadne::PendingOp *>(ctx));
  pending->settled(op);
}
#endif
