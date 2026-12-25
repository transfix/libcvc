// Settings — small state_objects for classes that are not themselves
// state_objects (see the header).

#include <cassert>
#include <cvc/core/app.h>
#include <cvc/gl/Settings.h>
#include <cvc/state/state.h>
#include <stdexcept>

namespace cvc {
namespace gl {

// ---- ShadowSettings --------------------------------------------------------
std::string ShadowSettings::sceneStatePath(const std::string &scenePrefix) {
  return scenePrefix + ".shadows";
}

ShadowSettings::ShadowSettings(cvc::app &ctx, const std::string &statePath,
                               std::function<void(Values)> apply)
    : cvc::state_object<ShadowSettings>(ctx, statePath), m_apply(std::move(apply)) {
  // Synchronous, on the calling thread: this drives VTK render passes.
  this->setInstanceThreading(false);
  seedState();
}

void ShadowSettings::seedState() {
  getState("enabled").value(m_v.enabled ? 1 : 0);
  getState("resolution").value(m_v.resolution);
  getState("interval").value(m_v.interval);
  getState("supersample").value(m_v.supersample ? 1 : 0);
}

void ShadowSettings::set(Values v) {
  // Object -> state only. Do NOT invoke m_apply here: the caller is the object
  // reporting what it already did, and calling back into it re-applies stale
  // values (it re-enabled shadows immediately after setShadowsEnabled(false)).
  // m_apply exists for the other direction, from handleStateChanged.
  m_v = v;
  seedState();
}

ShadowSettings::Values ShadowSettings::get() const { return m_v; }

void ShadowSettings::handleStateChanged(const std::string &) {
  assert(std::this_thread::get_id() == m_homeThread &&
         "ShadowSettings: a state change off its render thread (STATE_EXEC_THREADED.md 4.8)");
  try {
    m_v.enabled = getState("enabled").value<int>() != 0;
    m_v.resolution = getState("resolution").value<int>();
    m_v.interval = getState("interval").value<int>();
    m_v.supersample = getState("supersample").value<int>() != 0;
  } catch (const std::exception &) {
    return; // partially-initialised state: leave the object alone
  }
  if (m_apply)
    m_apply(m_v);
}

// ---- UiSettings ------------------------------------------------------------
std::string UiSettings::viewerStatePath(const std::string &scenePrefix,
                                        const std::string &viewerName) {
  return scenePrefix + ".viewers." + viewerName + ".ui";
}

UiSettings::UiSettings(cvc::app &ctx, const std::string &statePath,
                       std::function<void(Values)> apply)
    : cvc::state_object<UiSettings>(ctx, statePath), m_apply(std::move(apply)) {
  this->setInstanceThreading(false);
  seedState();
}

void UiSettings::seedState() {
  m_writing = true; // see the header: not an edit to hand back to the owner
  getState("visible").value(m_v.visible ? 1 : 0);
  getState("scale").value(m_v.scale);
  getState("touch_mode").value(m_v.touchMode ? 1 : 0);
  getState("panels_open").value(m_v.panelsOpen ? 1 : 0);
  getState("toggle_button").value(m_v.toggleButton ? 1 : 0);
  getState("touch_scroll").value(m_v.touchScroll ? 1 : 0);
  getState("scroll_friction").value(m_v.scrollFriction);
  m_writing = false;
}

void UiSettings::set(Values v) {
  // Object -> state only; see the note on ShadowSettings::set.
  m_v = v;
  seedState();
}

UiSettings::Values UiSettings::get() const { return m_v; }

void UiSettings::handleStateChanged(const std::string &) {
  assert(std::this_thread::get_id() == m_homeThread &&
         "UiSettings: a state change off its render thread (STATE_EXEC_THREADED.md 4.8)");
  if (m_writing)
    return; // our own publish (seedState) -- not an edit from outside
  try {
    m_v.visible = getState("visible").value<int>() != 0;
    m_v.scale = getState("scale").value<double>();
    m_v.touchMode = getState("touch_mode").value<int>() != 0;
    m_v.panelsOpen = getState("panels_open").value<int>() != 0;
    m_v.toggleButton = getState("toggle_button").value<int>() != 0;
    m_v.touchScroll = getState("touch_scroll").value<int>() != 0;
    m_v.scrollFriction = getState("scroll_friction").value<double>();
  } catch (const std::exception &) {
    return;
  }
  if (m_apply)
    m_apply(m_v);
}

// ---- ViewportLayout --------------------------------------------------------
std::string ViewportLayout::viewerStatePath(const std::string &scenePrefix,
                                            const std::string &viewerName) {
  // A dedicated ".layout" subtree so it does not observe the sibling ".camera"
  // state_object's changes (it would otherwise fire on every camera edit).
  return scenePrefix + ".viewers." + viewerName + ".layout";
}

ViewportLayout::ViewportLayout(cvc::app &ctx, const std::string &statePath,
                               std::function<void(Values)> apply)
    : cvc::state_object<ViewportLayout>(ctx, statePath), m_apply(std::move(apply)) {
  this->setInstanceThreading(false);
  seedState();
}

void ViewportLayout::seedState() {
  // region is four correlated keys; if each write re-entered handleStateChanged
  // it would read the not-yet-written ones back and corrupt m_v mid-loop, so
  // fence the whole publish.
  m_writing = true;
  getState("region.x0").value(m_v.region[0]);
  getState("region.y0").value(m_v.region[1]);
  getState("region.x1").value(m_v.region[2]);
  getState("region.y1").value(m_v.region[3]);
  getState("layer").value(m_v.layer);
  getState("visible").value(m_v.visible ? 1 : 0);
  m_writing = false;
}

void ViewportLayout::set(Values v) {
  // Object -> state only; see the note on ShadowSettings::set.
  m_v = v;
  seedState();
}

ViewportLayout::Values ViewportLayout::get() const { return m_v; }

void ViewportLayout::handleStateChanged(const std::string &) {
  assert(std::this_thread::get_id() == m_homeThread &&
         "ViewportLayout: a state change off its render thread (STATE_EXEC_THREADED.md 4.8)");
  if (m_writing)
    return; // our own publish (seedState) — not an external edit
  try {
    m_v.region[0] = getState("region.x0").value<double>();
    m_v.region[1] = getState("region.y0").value<double>();
    m_v.region[2] = getState("region.x1").value<double>();
    m_v.region[3] = getState("region.y1").value<double>();
    m_v.layer = getState("layer").value<int>();
    m_v.visible = getState("visible").value<int>() != 0;
  } catch (const std::exception &) {
    return; // partially-initialised state: leave the object alone
  }
  if (m_apply)
    m_apply(m_v);
}

} // namespace gl
} // namespace cvc
