#ifndef CVC_ARIADNE_FILE_PICKER_H
#define CVC_ARIADNE_FILE_PICKER_H

// The "Open file" window the Runtime draws (docs/ARIADNE.md §10.8, §5.32), made of the backend's
// own widgets (a window, a message field, a radio list, buttons), so it takes the keys and the
// pointer as the document's widgets do there, and tvision shows it as one of its windows. Two uses:
//   - (file-pick)'s window where the host has no picker of its own (ari's FTXUI and tvision
//     backends, a GL window without SDL, a test's mock): the disk, from the working folder;
//   - (file-dialog) and `file_dialog:` (§5.32) everywhere: a listing within the document's file
//     access (FilePickerOptions::root), and in a browser page the origin's private files (OPFS)
//     with a button for the page's own picker, whose file is kept there.
// Either asks for a file to read, or (file-dialog, FilePickRequest::save) for a place to save one:
// then the name field starts with the request's name, Save in place of Open answers with the place,
// and a file that is there already is replaced only once the user says so.
// Internal to the Runtime (ariadne.cpp); not installed.

#include "dialogs.h"

#include <cstdint>
#include <cvc/ariadne/files.h>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

class Backend;

// How a picker lists.
struct FilePickerOptions {
  // The folder it may not leave, absolute ("" = anywhere): its listing has no ".." there, and a
  // name or a path typed that lands outside it is refused. "~" is the home folder only without one.
  std::string root;
  // Saving: a button for the page's own download beside Save (browser_download_target), where there
  // is a page.
  bool download = false;
  // A browser page's private files (browser_files_available) in place of the disk, and a button
  // for the page's own picker (browser_pick_files) whose file is kept among them.
  bool browser = false;
  // Its windows' ids: "<id_prefix>.N", N counting this picker's openings.
  std::string id_prefix = "ariadne.file_pick";
};

class ComposedFilePicker : public ComposedDialog {
public:
  // Show it for `req`. `done` gets one file, or none when the user cancels (the window's close
  // button, Cancel). A picker shown already is answered as cancelled first. `req.dir` is where it
  // starts: absolute, or relative to the working folder (to the root's folder, with a root, and in
  // a browser to its private files' top).
  void open(const FilePickRequest &req, FilePickDone done, FilePickerOptions opts = {});
  // The same for a place to save a file at, `req.name` the name it starts with: `done` gets it, or
  // null when the user cancels.
  void open_save(FilePickRequest req, FileSaveDone done, FilePickerOptions opts = {});
  bool active() const override { return active_; }
  // Close it without answering (the program that asked is gone).
  void close() override;
  void cancel() override { finish({}); }
  // Draw it, after the document's tree, and act on what the user did in it last frame.
  void emit(Backend &b) override;

  // The window's id while it is open: "<id_prefix>.N". Each opening is a new window, so a backend
  // places it afresh, over the document's windows, rather than where (and as far back as) the last
  // one was.
  const std::string &window_id() const { return window_id_; }
  // The folder it shows: a path on disk, or in a browser the private files' folder ("" their top).
  std::string folder() const;

private:
  struct Entry {
    std::string name;
    bool dir = false;
    std::uint64_t size = 0;
  };
  void start(const FilePickRequest &req, FilePickerOptions opts);
  void list();                      // read the folder into entries_
  void go(const std::string &text); // Open: a folder enters it, a file picks it
  void go_browser(const std::string &text);
  void upload(); // the page's own picker: its file, kept among the private files
  // Saving: the place named `text`, asked about first when a file is there (confirm_).
  void save_disk(const std::filesystem::path &p, const std::string &text);
  void save_browser(const std::string &path, const std::string &text);
  void download();
  void replace(); // the user said so
  // A file name as it is saved: `accept`'s first extension added to one without any, or "" with
  // error_ set when it names no file, or a kind `accept` does not take.
  std::string save_name(const std::string &name);
  void enter(std::filesystem::path dir, std::string browser_dir, const std::string &text);
  void finish(std::vector<std::shared_ptr<FileSource>> picked,
              std::shared_ptr<FileTarget> target = nullptr);
  void fill(std::vector<Entry> dirs, std::vector<Entry> files, bool at_top);
  bool inside_root(const std::filesystem::path &p) const;

  bool active_ = false;
  unsigned openings_ = 0;
  std::string window_id_;
  bool fresh_ = false; // its first frame: raise the window and focus the name field
  FilePickRequest req_;
  FilePickDone done_;
  FileSaveDone save_done_;
  FilePickerOptions opts_;
  std::filesystem::path dir_;  // on disk
  std::filesystem::path root_; // on disk: opts_.root, canonical
  std::string browser_dir_;    // in a browser: "" the top, "a/b" below
  std::vector<Entry> entries_; // "..", then folders, then the files `accept` takes, by name
  std::size_t hidden_ = 0;     // entries past the cap, not listed
  std::string field_;          // the name field's text
  int selected_ = -1;          // the entry chosen in the list
  std::string error_;          // why the last Open did nothing
  std::string name_;           // saving: the file name, kept as the user walks the folders
  std::string confirm_;        // saving: the place (as path_utf8, or a private file's path) where a
                               // file is already, while the dialog asks whether to replace it
  bool waiting_ = false;       // in a browser: a listing, an open or a copy is out
  // A browser's answers come later, from its event loop: each holds this opening's token, and one
  // whose opening is over (closed, answered, opened again) does nothing.
  std::shared_ptr<unsigned> token_;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_FILE_PICKER_H
