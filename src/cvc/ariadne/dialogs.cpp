// The Runtime's own dialogs (dialogs.h, docs/ARIADNE.md §5.32): the message box.

#include "dialogs.h"

#include <cvc/ariadne/backend.h>
#include <utility>

namespace cvc {
namespace ariadne {

std::string message_box_title(const std::string &kind) {
  if (kind == "warning")
    return "Warning";
  if (kind == "error")
    return "Error";
  if (kind == "question")
    return "Question";
  return "Message";
}

ComposedMessageBox::ComposedMessageBox(MessageBoxRequest req, MessageBoxDone done, unsigned serial,
                                       MessageBoxField field, MessageBoxStore store)
    : req_(std::move(req)), done_(std::move(done)), field_(std::move(field)),
      store_(std::move(store)), window_id_("ariadne.message_box." + std::to_string(serial)) {
  if (req_.buttons.empty())
    req_.buttons.push_back("OK");
  if (req_.title.empty())
    req_.title = message_box_title(req_.kind);
}

void ComposedMessageBox::close() {
  active_ = false;
  done_ = nullptr;
}

void ComposedMessageBox::finish(std::string button) {
  MessageBoxDone done = std::move(done_);
  close();
  if (done)
    done(std::move(button));
}

void ComposedMessageBox::emit(Backend &b) {
  if (!active_)
    return;
  Size size; // fits what it shows
  bool open = true;
  b.next_window_modal();
  if (fresh_)
    b.focus_next_window(); // over the document's windows, and the one the keys go to
  b.push_id(window_id_.c_str());
  const bool shown = b.begin_window(req_.title.c_str(), window_id_.c_str(), size, -1.0f, &open);
  // What the user did is acted on after the window is drawn, so nothing it draws changes midway.
  int pressed = -1;
  if (shown) {
    // Its text, a line at a time; a warning's and an error's in their colour.
    const float amber[3] = {0.95f, 0.75f, 0.3f}, red[3] = {0.9f, 0.35f, 0.3f};
    const float *tint = req_.kind == "error" ? red : req_.kind == "warning" ? amber : nullptr;
    std::size_t at = 0;
    do {
      const std::size_t nl = req_.text.find('\n', at);
      const std::string line =
          req_.text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
      if (tint)
        b.text_line_colored(line.c_str(), tint);
      else
        b.text_line(line.c_str());
      at = nl == std::string::npos ? std::string::npos : nl + 1;
    } while (at != std::string::npos);
    if (req_.input) {
      // Its field shows the key's text until the user types; each change is written to the key.
      if (!typed_ && field_)
        text_ = field_();
      if (fresh_)
        b.focus_next_widget();
      const std::string key = window_id_ + ".input";
      if (req_.password) {
        const StringEdit e = b.input_text("##input", key.c_str(), text_, true);
        if (e.changed || e.committed) {
          text_ = e.value;
          typed_ = true;
          if (store_)
            store_(text_);
        }
        if (e.entered) // Enter in it presses the first button, as in the plain field
          pressed = 0;
      } else {
        // Enter in it presses the first button.
        MessageInputOptions o;
        o.multiline = false;
        o.max_lines = 1;
        const MessageEdit e = b.message_input("##input", key.c_str(), text_, o);
        if (e.submitted || e.changed || e.committed) {
          text_ = e.value;
          typed_ = true;
          if (store_)
            store_(text_);
        }
        if (e.submitted)
          pressed = 0;
      }
    }
    b.separator();
    Layout row;
    row.kind = LayoutKind::Horizontal;
    row.col_widths.assign(req_.buttons.size(), Track{});
    const bool grid = b.begin_grid(row, (window_id_ + ".buttons").c_str());
    for (std::size_t i = 0; i < req_.buttons.size(); ++i) {
      if (grid)
        b.grid_next_cell();
      b.push_id(std::to_string(i).c_str()); // two buttons may share a label
      if (b.button(req_.buttons[i].c_str()) && pressed < 0)
        pressed = static_cast<int>(i);
      b.pop_id();
    }
    if (grid)
      b.end_grid();
  }
  b.end_window();
  b.pop_id();
  fresh_ = false;
  if (pressed >= 0)
    finish(req_.buttons[static_cast<std::size_t>(pressed)]);
  else if (!open)
    finish(std::string());
}

} // namespace ariadne
} // namespace cvc
