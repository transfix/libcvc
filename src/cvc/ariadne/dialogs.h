#ifndef CVC_ARIADNE_DIALOGS_H
#define CVC_ARIADNE_DIALOGS_H

// The Runtime's own dialogs (docs/ARIADNE.md §5.32): message boxes and file dialogs, drawn with
// the backend's own widgets over the document, each a modal window. A program asks for one with
// (message-box ...) or (file-dialog ...), and a document declares one as a `message_box:` or a
// `file_dialog:` widget; either way the Runtime keeps it on its stack of open dialogs, draws them
// after the document, the top one taking input and every other window drawn disabled, and answers
// the asker once the user does. Internal to the Runtime (ariadne.cpp); not installed.

#include <functional>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

class Backend;

// One of the Runtime's dialogs.
class ComposedDialog {
public:
  virtual ~ComposedDialog() = default;
  // Open, waiting for the user.
  virtual bool active() const = 0;
  // Close it without answering (the program that asked is gone, its widget closed it).
  virtual void close() = 0;
  // Answer as its close box does (nothing picked, no button), and close it.
  virtual void cancel() = 0;
  // Draw it, and act on what the user did in it last frame. Called once a frame while it is
  // active, inside a disabled scope when another dialog is over it.
  virtual void emit(Backend &b) = 0;
};

// What a message box shows: (message-box TEXT OPTS), or a `message_box:` widget.
struct MessageBoxRequest {
  std::string text;                 // its message; '\n' breaks lines
  std::string title;                // "" = by its kind: Message, Warning, Error, Question
  std::string kind;                 // info (""), warning, error or question
  std::vector<std::string> buttons; // left to right; empty = one OK
  bool input = false;               // a text field under the message
  bool password = false;            // the field shows a mask
};

// The answer: the label of the button pressed, or "" for its close box (or the program going).
using MessageBoxDone = std::function<void(std::string button)>;
// A message box's text field reads and writes its key through these (the Runtime resolves the key
// in the asker's scope).
using MessageBoxField = std::function<std::string()>;
using MessageBoxStore = std::function<void(const std::string &)>;

class ComposedMessageBox : public ComposedDialog {
public:
  // `serial` numbers its window ("ariadne.message_box.N"): each one is a new window, which a
  // backend places afresh over the others.
  ComposedMessageBox(MessageBoxRequest req, MessageBoxDone done, unsigned serial,
                     MessageBoxField field = nullptr, MessageBoxStore store = nullptr);
  bool active() const override { return active_; }
  void close() override;
  void cancel() override { finish(std::string()); }
  void emit(Backend &b) override;
  const std::string &window_id() const { return window_id_; }
  // The buttons it shows (its request's, or OK).
  const std::vector<std::string> &buttons() const { return req_.buttons; }

private:
  void finish(std::string button);

  MessageBoxRequest req_;
  MessageBoxDone done_;
  MessageBoxField field_;
  MessageBoxStore store_;
  std::string window_id_;
  bool active_ = true;
  bool fresh_ = true;  // its first frame: raise it, and focus its field
  std::string text_;   // the field's text as the user types it
  bool typed_ = false; // the user has typed since it opened (else the key's text shows)
};

// A message box's title for its kind, when the request names none.
std::string message_box_title(const std::string &kind);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_DIALOGS_H
