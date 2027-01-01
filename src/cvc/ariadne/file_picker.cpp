// The Runtime's own "Open file" window (file_picker.h, docs/ARIADNE.md §10.8, §5.32).

#include "file_picker.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/backend.h>
#include <system_error>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

namespace fs = std::filesystem;

// A folder lists at most this many entries; the rest are counted, and a name typed reaches them.
constexpr std::size_t kMaxEntries = 500;

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string human_size(std::uint64_t n) {
  char buf[32];
  if (n < 1024)
    std::snprintf(buf, sizeof buf, "%llu B", static_cast<unsigned long long>(n));
  else if (n < 1024ull * 1024)
    std::snprintf(buf, sizeof buf, "%.1f KB", n / 1024.0);
  else if (n < 1024ull * 1024 * 1024)
    std::snprintf(buf, sizeof buf, "%.1f MB", n / (1024.0 * 1024.0));
  else
    std::snprintf(buf, sizeof buf, "%.1f GB", n / (1024.0 * 1024.0 * 1024.0));
  return buf;
}

// `text` as a path: "~" and "~/..." are the home folder (when `home` allows it); a relative one is
// under `dir`.
fs::path resolve(const fs::path &dir, std::string text, bool home_ok) {
  if (home_ok && !text.empty() && text[0] == '~' &&
      (text.size() == 1 || text[1] == '/' || text[1] == '\\')) {
#ifdef _WIN32
    const char *home = std::getenv("USERPROFILE");
#else
    const char *home = std::getenv("HOME");
#endif
    if (home && *home)
      text = std::string(home) + text.substr(1);
  }
  fs::path p = utf8_path(text);
  if (p.is_relative())
    p = dir / p;
  return p.lexically_normal();
}

fs::path canonical_of(const fs::path &p) {
  std::error_code ec;
  const fs::path c = fs::weakly_canonical(p, ec);
  return ec ? p.lexically_normal() : c;
}

// `p` is `root` or under it, both canonical. Windows compares case-insensitively, as its file
// system does.
bool within(const fs::path &root, const fs::path &p) {
  auto r = root.begin(), q = p.begin();
  for (; r != root.end(); ++r, ++q) {
    if (r->empty())
      continue; // a trailing separator's empty element
    if (q == p.end())
      return false;
#ifdef _WIN32
    if (lower(path_utf8(*r)) != lower(path_utf8(*q)))
      return false;
#else
    if (*r != *q)
      return false;
#endif
  }
  return true;
}

// A browser folder and a name typed in it: the private files' path ("a/b/c"), or "" with `why` when
// it climbs out (an absolute path, or ".." past the top).
std::string browser_join(const std::string &dir, const std::string &text, std::string *why) {
  std::vector<std::string> parts;
  const auto add = [&](const std::string &path) {
    std::string part;
    for (const char c : path + "/") {
      if (c != '/' && c != '\\') {
        part += c;
        continue;
      }
      if (part == "..") {
        if (parts.empty()) {
          *why = "That is outside this page's files";
          return false;
        }
        parts.pop_back();
      } else if (!part.empty() && part != ".") {
        parts.push_back(part);
      }
      part.clear();
    }
    return true;
  };
  if (!text.empty() && (text[0] == '/' || text[0] == '\\' || text[0] == '~')) {
    *why = "That is outside this page's files";
    return std::string();
  }
  if (!add(dir) || !add(text))
    return std::string();
  std::string out;
  for (const std::string &p : parts)
    out += (out.empty() ? "" : "/") + p;
  return out;
}

// The kinds `accept` lists, for a message.
std::string kinds_text(const std::vector<std::string> &accept) {
  std::string kinds;
  for (const std::string &a : accept)
    kinds += (kinds.empty() ? "" : ", ") + a;
  return kinds;
}

} // namespace

void ComposedFilePicker::open(const FilePickRequest &req, FilePickDone done,
                              FilePickerOptions opts) {
  if (active_)
    finish({});
  FilePickRequest one = req;
  one.save = false;
  done_ = std::move(done);
  start(one, std::move(opts));
}

void ComposedFilePicker::open_save(FilePickRequest req, FileSaveDone done, FilePickerOptions opts) {
  if (active_)
    finish({});
  req.save = true;
  save_done_ = std::move(done);
  start(req, std::move(opts));
}

void ComposedFilePicker::start(const FilePickRequest &req, FilePickerOptions opts) {
  req_ = req;
  req_.name = req.save ? req.name.substr(req.name.find_last_of("/\\") + 1) : std::string();
  opts_ = std::move(opts);
  if (opts_.browser && !browser_files_available())
    opts_.browser = false; // no private files here (node, an old browser): the disk, as natively
  active_ = true;
  fresh_ = true;
  token_ = std::make_shared<unsigned>(openings_ + 1);
  window_id_ = opts_.id_prefix + "." + std::to_string(++openings_);
  field_ = name_ = req_.name;
  error_.clear();
  confirm_.clear();
  selected_ = -1;
  waiting_ = false;
  if (opts_.browser) {
    std::string why;
    browser_dir_ = browser_join(std::string(), req.dir, &why);
    list();
    return;
  }
  // The folder shows as given (absolute, without "." and ".."), not resolved: a short name or a
  // link in it stays as the user knows it. Only the root checks compare canonical paths.
  std::error_code ec;
  root_.clear();
  fs::path base;
  if (opts_.root.empty()) {
    base = fs::current_path(ec);
  } else {
    base = fs::absolute(utf8_path(opts_.root), ec).lexically_normal();
    root_ = canonical_of(base);
  }
  dir_ = req.dir.empty() ? base : fs::absolute(base / utf8_path(req.dir), ec).lexically_normal();
  if (ec || !fs::is_directory(dir_, ec) || !inside_root(dir_))
    dir_ = base;
  list();
}

void ComposedFilePicker::close() {
  active_ = false;
  done_ = nullptr;
  save_done_ = nullptr;
  entries_.clear();
  token_.reset(); // a browser's answer still out finds it gone
  waiting_ = false;
}

void ComposedFilePicker::finish(std::vector<std::shared_ptr<FileSource>> picked,
                                std::shared_ptr<FileTarget> target) {
  FilePickDone done = std::move(done_);
  FileSaveDone save_done = std::move(save_done_);
  close();
  if (done)
    done(std::move(picked), std::string());
  if (save_done)
    save_done(std::move(target), std::string());
}

// Into the folder `text` named, from the list or the name field. Saving, the file's name goes back
// in the field (the one asked for, when the text typed there was the folder's).
void ComposedFilePicker::enter(fs::path dir, std::string browser_dir, const std::string &text) {
  dir_ = std::move(dir);
  browser_dir_ = std::move(browser_dir);
  if (name_ == text)
    name_ = req_.name;
  field_ = req_.save ? name_ : std::string();
  list();
}

std::string ComposedFilePicker::save_name(const std::string &name) {
  if (name.empty() || name == "." || name == "..") {
    error_ = "Type the file's name";
    return std::string();
  }
  const std::vector<std::string> exts = accepted_extensions(req_.accept);
  const std::size_t dot = name.find_last_of('.');
  const bool bare = dot == std::string::npos || dot + 1 == name.size();
  const std::string full = bare && !exts.empty() ? name.substr(0, dot) + "." + exts.front() : name;
  if (!file_accepted(req_.accept, full, guess_mime_type(full))) {
    error_ = full + " is not one of: " + kinds_text(req_.accept);
    return std::string();
  }
  return full;
}

void ComposedFilePicker::save_disk(const fs::path &p, const std::string &text) {
  std::error_code ec;
  if (!fs::is_directory(p.parent_path(), ec)) {
    error_ = "No such folder: " + text;
    return;
  }
  const std::string name = save_name(path_utf8(p.filename()));
  if (name.empty())
    return;
  const fs::path to = p.parent_path() / utf8_path(name);
  // A link could lead out of the root, one to nothing included: it is not written through.
  const fs::file_status there = fs::symlink_status(to, ec);
  if (!inside_root(to) || (!root_.empty() && fs::is_symlink(there))) {
    error_ = "That is outside this document's files";
    return;
  }
  if (fs::is_directory(to, ec)) {
    error_ = name + " is a folder";
    return;
  }
  if (fs::exists(there)) {
    confirm_ = path_utf8(to);
    return;
  }
  finish({}, local_file_target(path_utf8(to)));
}

void ComposedFilePicker::save_browser(const std::string &path, const std::string &text) {
  // The page lists the folder it is in, later: whether it is there, and what the name is now.
  const std::size_t slash = path.find_last_of('/');
  const std::string parent = slash == std::string::npos ? std::string() : path.substr(0, slash);
  const std::string typed = slash == std::string::npos ? path : path.substr(slash + 1);
  waiting_ = true;
  const std::weak_ptr<unsigned> token = token_;
  const bool asked =
      browser_list_files(parent, [this, token, parent, path, typed,
                                  text](std::vector<BrowserEntry> got, const std::string &error) {
        if (!token.lock())
          return; // closed, answered or opened again since
        waiting_ = false;
        if (!error.empty()) {
          error_ = "No such folder: " + text;
          return;
        }
        const auto there = [&got](const std::string &name) {
          return std::find_if(got.begin(), got.end(),
                              [&name](const BrowserEntry &e) { return e.name == name; });
        };
        if (const auto d = there(typed); typed.empty() || (d != got.end() && d->dir)) {
          enter(dir_, path, text);
          return;
        }
        const std::string name = save_name(typed);
        if (name.empty())
          return;
        const std::string to = parent.empty() ? name : parent + "/" + name;
        if (const auto e = there(name); e != got.end()) {
          if (e->dir)
            error_ = name + " is a folder";
          else
            confirm_ = to;
          return;
        }
        finish({}, browser_file_target(to));
      });
  if (!asked) {
    waiting_ = false;
    error_ = "This page cannot list its files";
  }
}

void ComposedFilePicker::download() {
  error_.clear();
  // A folder chosen in the list is no name for a file: the last one is.
  const bool folder = std::any_of(entries_.begin(), entries_.end(),
                                  [this](const Entry &e) { return e.dir && e.name == field_; });
  const std::string &text = folder ? name_ : field_;
  const std::string name = save_name(text.substr(text.find_last_of("/\\") + 1));
  if (name.empty())
    return;
  if (std::shared_ptr<FileTarget> to = browser_download_target(name))
    finish({}, std::move(to));
  else
    error_ = "This page cannot download files";
}

void ComposedFilePicker::replace() {
  const std::string to = std::move(confirm_);
  confirm_.clear();
  finish({}, opts_.browser ? browser_file_target(to) : local_file_target(to));
}

std::string ComposedFilePicker::folder() const {
  if (opts_.browser)
    return browser_dir_;
  return path_utf8(dir_);
}

bool ComposedFilePicker::inside_root(const fs::path &p) const {
  return root_.empty() || within(root_, canonical_of(p));
}

void ComposedFilePicker::fill(std::vector<Entry> dirs, std::vector<Entry> files, bool at_top) {
  entries_.clear();
  hidden_ = 0;
  const auto by_name = [](const Entry &a, const Entry &b) { return lower(a.name) < lower(b.name); };
  std::sort(dirs.begin(), dirs.end(), by_name);
  std::sort(files.begin(), files.end(), by_name);
  if (!at_top)
    entries_.push_back({"..", true, 0});
  for (std::vector<Entry> *group : {&dirs, &files})
    for (Entry &e : *group) {
      if (entries_.size() >= kMaxEntries) {
        ++hidden_;
        continue;
      }
      entries_.push_back(std::move(e));
    }
  // Saving, the file of the name in the field is the one chosen, if it is there: a file the user
  // picks to replace is always a change. Opening, the list shows one entry chosen (a radio list
  // always does): the first file, else the first folder, else "..", which Open takes while the name
  // field is empty.
  if (req_.save) {
    const auto named = std::find_if(entries_.begin(), entries_.end(),
                                    [this](const Entry &e) { return !e.dir && e.name == name_; });
    selected_ = named == entries_.end() ? -1 : static_cast<int>(named - entries_.begin());
    return;
  }
  selected_ = entries_.empty() ? -1 : 0;
  for (std::size_t i = 0; i < entries_.size(); ++i)
    if (!entries_[i].dir) {
      selected_ = static_cast<int>(i);
      break;
    }
  if (selected_ == 0 && entries_.size() > 1 && entries_[0].name == "..")
    selected_ = 1;
}

void ComposedFilePicker::list() {
  if (opts_.browser) {
    // The page answers later, from its event loop.
    entries_.clear();
    waiting_ = true;
    const std::weak_ptr<unsigned> token = token_;
    const bool asked = browser_list_files(browser_dir_, [this, token](std::vector<BrowserEntry> got,
                                                                      std::string error) {
      if (!token.lock())
        return; // closed, answered or opened again since
      waiting_ = false;
      if (!error.empty()) {
        error_ =
            (browser_dir_.empty() ? std::string("This page's files") : browser_dir_) + ": " + error;
        browser_dir_.clear(); // a folder gone: back to the top
      }
      std::vector<Entry> dirs, files;
      for (BrowserEntry &e : got) {
        if (e.name.empty() || e.name[0] == '.')
          continue;
        if (e.dir)
          dirs.push_back({std::move(e.name), true, 0});
        else if (file_accepted(req_.accept, e.name, guess_mime_type(e.name)))
          files.push_back({std::move(e.name), false, e.size});
      }
      fill(std::move(dirs), std::move(files), browser_dir_.empty());
    });
    if (!asked) {
      waiting_ = false;
      error_ = "This page cannot list its files";
      fill({}, {}, true);
    }
    return;
  }
  std::vector<Entry> dirs, files;
  std::error_code ec;
  for (fs::directory_iterator it(dir_, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    const std::string name = path_utf8(it->path().filename());
    if (name.empty() || name[0] == '.')
      continue; // hidden files: a name typed still reaches them
    std::error_code e2;
    if (it->is_directory(e2)) {
      dirs.push_back({name, true, 0});
    } else if (it->is_regular_file(e2) && file_accepted(req_.accept, name, guess_mime_type(name))) {
      const std::uintmax_t size = it->file_size(e2);
      files.push_back({name, false, e2 ? 0 : static_cast<std::uint64_t>(size)});
    }
  }
  if (ec)
    error_ = path_utf8(dir_) + ": " + ec.message();
  const bool at_root = !root_.empty() && within(canonical_of(dir_), root_);
  const bool at_top = at_root || !dir_.has_parent_path() || dir_.parent_path() == dir_;
  fill(std::move(dirs), std::move(files), at_top);
}

void ComposedFilePicker::go(const std::string &text) {
  error_.clear();
  confirm_.clear();
  if (text.empty()) {
    error_ = req_.save ? "Type the file's name" : "Choose a file, or type its name";
    return;
  }
  if (opts_.browser) {
    go_browser(text);
    return;
  }
  const fs::path p = resolve(dir_, text, root_.empty());
  if (!inside_root(p)) {
    error_ = "That is outside this document's files";
    return;
  }
  std::error_code ec;
  if (fs::is_directory(p, ec)) {
    enter(p, browser_dir_, text);
    return;
  }
  if (req_.save) {
    save_disk(p, text);
    return;
  }
  if (!fs::exists(p, ec)) {
    error_ = "No such file or folder: " + text;
    return;
  }
  std::string why;
  std::shared_ptr<FileSource> f = local_file_source(path_utf8(p), &why);
  if (!f) {
    error_ = why;
    return;
  }
  if (!file_accepted(req_.accept, f->name(), f->type())) {
    error_ = f->name() + " is not one of: " + kinds_text(req_.accept);
    return;
  }
  finish({std::move(f)});
}

void ComposedFilePicker::go_browser(const std::string &text) {
  std::string why;
  const std::string path = browser_join(browser_dir_, text, &why);
  if (!why.empty()) {
    error_ = why;
    return;
  }
  // A folder listed here enters it; anything else is opened, the page answering later.
  for (const Entry &e : entries_)
    if (e.dir && (e.name == text || (text == ".." && e.name == ".."))) {
      enter(dir_, path, text);
      return;
    }
  if (req_.save) {
    save_browser(path, text);
    return;
  }
  const std::string name = path.substr(path.find_last_of('/') + 1);
  if (!file_accepted(req_.accept, name, guess_mime_type(name))) {
    error_ = name + " is not one of: " + kinds_text(req_.accept);
    return;
  }
  waiting_ = true;
  const std::weak_ptr<unsigned> token = token_;
  const bool asked = browser_open_file(
      path, [this, token, text](std::vector<std::shared_ptr<FileSource>> got, std::string error) {
        if (!token.lock())
          return;
        waiting_ = false;
        if (got.empty() || !got.front()) {
          error_ = error.empty() ? "No such file or folder: " + text : error;
          return;
        }
        finish({std::move(got.front())});
      });
  if (!asked) {
    waiting_ = false;
    error_ = "This page cannot open its files";
  }
}

void ComposedFilePicker::upload() {
  error_.clear();
  FilePickRequest req = req_;
  req.multiple = false;
  waiting_ = true;
  const std::weak_ptr<unsigned> token = token_;
  const bool asked = browser_pick_files(
      req, [this, token](std::vector<std::shared_ptr<FileSource>> got, std::string error) {
        if (!token.lock())
          return;
        waiting_ = false;
        if (!error.empty()) {
          error_ = error;
          return;
        }
        if (got.empty() || !got.front())
          return; // the user closed the page's picker: this one stays open
        std::shared_ptr<FileSource> picked = std::move(got.front());
        if (!file_accepted(req_.accept, picked->name(), picked->type())) {
          error_ = picked->name() + " is not a kind this takes";
          return;
        }
        // Kept among the page's files, so it is here after a reload; the kept copy is the answer.
        // Where it cannot be kept (no room, a browser that cannot write them), the picked file is.
        waiting_ = true;
        const bool keeping = browser_keep_file(
            picked, browser_dir_,
            [this, token, picked](std::vector<std::shared_ptr<FileSource>> kept, std::string) {
              if (!token.lock())
                return;
              waiting_ = false;
              finish({!kept.empty() && kept.front() ? std::move(kept.front()) : picked});
            });
        if (!keeping) {
          waiting_ = false;
          finish({picked});
        }
      });
  if (!asked) {
    waiting_ = false;
    error_ = "This page has no file picker";
  }
}

void ComposedFilePicker::emit(Backend &b) {
  if (!active_)
    return;
  const bool save = req_.save;
  const std::string title = !req_.title.empty() ? req_.title : save ? "Save as" : "Open file";
  Size size;
  size.w = {Unit::Percent, 90.0f};
  size.h = {Unit::Percent, 80.0f};
  bool open = true;
  b.next_window_modal();
  if (fresh_)
    b.focus_next_window(); // over the document's windows, and the one the keys go to
  b.push_id(window_id_.c_str());
  const bool shown = b.begin_window(title.c_str(), window_id_.c_str(), size, -1.0f, &open);
  // What the user did is acted on after the window is drawn, so nothing it draws changes midway.
  enum class Act { none, go, pick_entry, upload, download, replace, keep, cancel } act = Act::none;
  std::string go_text;
  if (shown) {
    if (opts_.browser)
      b.text_value("Folder", browser_dir_.empty() ? std::string("This page's files")
                                                  : "This page's files/" + browser_dir_);
    else
      b.text_value("Folder", path_utf8(dir_));
    if (fresh_)
      b.focus_next_widget(); // the name field: type a name or a path, then Enter
    MessageInputOptions o;
    o.hint = "a name or a path, then Enter";
    o.multiline = false;
    o.max_lines = 1;
    const MessageEdit e = b.message_input("Name", (opts_.id_prefix + ".name").c_str(), field_, o);
    if (e.submitted) {
      act = Act::go;
      go_text = e.value;
    } else if (e.changed || e.committed) {
      field_ = name_ = e.value;
      if (e.changed)
        confirm_.clear(); // another name: the question is over
    }
    if (!error_.empty()) {
      const float red[3] = {0.9f, 0.35f, 0.3f};
      b.text_line_colored(error_.c_str(), red);
    }
    if (!confirm_.empty()) {
      const float amber[3] = {0.95f, 0.7f, 0.25f};
      b.text_line_colored(
          (confirm_.substr(confirm_.find_last_of("/\\") + 1) + " is there already. Replace it?")
              .c_str(),
          amber);
    }
    b.separator();
    std::vector<std::string> labels;
    labels.reserve(entries_.size());
    for (const Entry &en : entries_)
      labels.push_back(en.dir ? en.name + "/" : en.name + "  (" + human_size(en.size) + ")");
    if (waiting_)
      b.text_line("(reading...)");
    else if (labels.empty())
      b.text_line(req_.accept.empty() ? "(an empty folder)" : "(nothing here it takes)");
    else {
      const IndexEdit pick = b.radio("##entries", selected_, labels, false);
      if (pick.changed && pick.index >= 0 && pick.index < static_cast<int>(entries_.size())) {
        selected_ = pick.index;
        const Entry &chosen = entries_[static_cast<std::size_t>(selected_)];
        field_ = chosen.name;
        if (!chosen.dir)
          name_ = chosen.name;
        confirm_.clear();
      }
    }
    if (hidden_ > 0)
      b.text_line(("(" + std::to_string(hidden_) + " more not listed: type a name)").c_str());
    b.separator();
    std::vector<std::pair<const char *, Act>> buttons;
    if (!confirm_.empty()) {
      buttons = {{"Replace", Act::replace}, {"Keep it", Act::keep}};
    } else {
      buttons = {{save ? "Save" : "Open", Act::pick_entry}};
      if (save && opts_.download)
        buttons.push_back({"Download", Act::download});
      else if (!save && opts_.browser)
        buttons.push_back({"From this computer...", Act::upload});
    }
    buttons.push_back({"Cancel", Act::cancel});
    Layout row;
    row.kind = LayoutKind::Horizontal;
    row.col_widths.assign(buttons.size(), Track{});
    const bool grid = b.begin_grid(row, (opts_.id_prefix + ".buttons").c_str());
    for (const auto &[label, which] : buttons) {
      if (grid)
        b.grid_next_cell();
      if (b.button(label) && (act == Act::none || which == Act::cancel))
        act = which;
    }
    if (grid)
      b.end_grid();
  }
  b.end_window();
  b.pop_id();
  fresh_ = false;
  if (!open || act == Act::cancel) {
    finish({});
    return;
  }
  if (waiting_)
    return; // the page is answering: Open and the rest wait for it
  if (act == Act::go) {
    if (save)
      field_ = go_text;
    go(go_text);
  } else if (act == Act::pick_entry) {
    go(save || !field_.empty() || selected_ < 0 || selected_ >= static_cast<int>(entries_.size())
           ? field_
           : entries_[static_cast<std::size_t>(selected_)].name);
  } else if (act == Act::upload) {
    upload();
  } else if (act == Act::download) {
    download();
  } else if (act == Act::replace) {
    replace();
  } else if (act == Act::keep) {
    confirm_.clear();
  }
}

} // namespace ariadne
} // namespace cvc
