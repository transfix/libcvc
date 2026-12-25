// Ariadne — a browser page's loading screen while a runtime loads a document. A load can take many
// seconds on a browser's one thread (a generated world, a scene of many nodes), and a page that
// shows nothing then looks frozen. The runtime says what it is doing (report_loading), the page
// shows it (Module.ariadneLoading(text)) over its canvas until the document runs
// (Module.ariadneRunning, web_document.h), and a host that can yield mid-load lets the page draw
// it (set_loading_yield).
//
// Pages: arigl's gallery demos (examples/web/templates/demo.html.in), arigl-web, cyprty and ari's
// each define Module.ariadneLoading. Natively every call here is a no-op.
#pragma once

#include <functional>
#include <string>

namespace cvc {
class app;
namespace ariadne {

// A load in progress: its caller holds one for as long as it lasts (AppRuntime::load does, and a
// host for what it does around one). Nested ones count as one. report_loading reports only inside
// one, so the same steps at run time (a node realized for a vehicle the camera comes near, a world
// made again from its panel) leave the page alone.
class loading_scope {
public:
  explicit loading_scope(cvc::app &app);
  ~loading_scope();
  loading_scope(const loading_scope &) = delete;
  loading_scope &operator=(const loading_scope &) = delete;

private:
  cvc::app &app_;
};

// While a document loads (inside a loading_scope), tell the page the step it is on
// (Module.ariadneLoading(text)): reading it, building its scene, generating a world. So that the
// page can draw it, the call also runs the app's loading yield (set_loading_yield), if it has one,
// when the last one ran a quarter of a second ago or more; between those it only sets the text, so
// a load spends a few per cent of its time letting the page draw. Call it between the steps of a
// load, on the thread that runs the document. A no-op outside a loading_scope, natively, and on a
// page that does not listen.
void report_loading(cvc::app &app, const std::string &text);

// How report_loading lets the page draw: a host that can yield to the browser in the middle of a
// load (JSPI or Asyncify) sets a function that returns once the page has drawn a frame. Without
// one, report_loading only sets the text, which the page draws when the load returns to it. Held
// on the app; an empty function takes it away.
void set_loading_yield(cvc::app &app, std::function<void()> yield);

} // namespace ariadne
} // namespace cvc
