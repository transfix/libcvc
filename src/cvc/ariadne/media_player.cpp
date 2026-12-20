// Ariadne media players: the host's factory and the play policy. See
// inc/cvc/ariadne/media_player.h.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/core/app.h>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace cvc {
namespace ariadne {
namespace media {

namespace {

// An app's player factory and play policy, and (SH17d-7b) its scopes' feed routes.
struct media_registry {
  static constexpr const char *app_slot = "cvc.ariadne.media";
  std::mutex m;
  PlayerFactory factory;
  PlayPolicy policy = PlayPolicy::Auto;
  std::map<std::string, FeedRoute> routes; // by scope
};

bool set_env(const char *name) {
  const char *v = std::getenv(name);
  return v && *v;
}

// docs/roadmap/ARIADNE_SHELL_SH18b.md 8.3: a video the user linked that the page can't read itself
// (media.h relay_takes). Loading while the hub's media relay answers the ticket request; then the
// factory's player for the link the ticket gives (on the relay's origin, loaded with no header),
// with what was asked of it meanwhile; or Failed, saying why. The ticket comes on the frame
// thread: at once where requests are sent, later from the browser's event loop where they start.
class RelayedPlayer : public Player {
public:
  RelayedPlayer(cvc::app &app, const PlayerSource &src, PlayerFactory factory)
      : st_(std::make_shared<State>()) {
    st_->muted = src.muted;
    st_->loop = src.loop;
    std::weak_ptr<State> weak = st_;
    relay_ticket_start(app, src.uri, [weak, src, factory = std::move(factory)](RelayTicket t) {
      const std::shared_ptr<State> st = weak.lock();
      if (!st)
        return; // the player went away first
      if (!t.ok) {
        st->error = std::move(t.error);
        return;
      }
      PlayerSource s = src;
      s.uri = std::move(t.src);
      s.user_link = false; // the relay's own origin, on the allowlist
      s.auth.clear();
      s.scope.clear(); // the launcher's access, which names the relay
      st->inner = factory(s);
      if (!st->inner) {
        st->error = "no player for the relay's link";
        return;
      }
      st->inner->set_muted(st->muted);
      st->inner->set_loop(st->loop);
      if (st->box_w > 0)
        st->inner->set_frame_box(st->box_w, st->box_h);
      if (st->seek >= 0.0)
        st->inner->seek(st->seek);
      if (st->playing)
        st->inner->play();
    });
  }
  void play() override {
    if (st_->inner)
      st_->inner->play();
    st_->playing = true;
  }
  void pause() override {
    if (st_->inner)
      st_->inner->pause();
    st_->playing = false;
  }
  void seek(double t) override {
    if (st_->inner)
      st_->inner->seek(t);
    else
      st_->seek = t;
  }
  void set_muted(bool m) override {
    st_->muted = m;
    if (st_->inner)
      st_->inner->set_muted(m);
  }
  void set_loop(bool on) override {
    st_->loop = on;
    if (st_->inner)
      st_->inner->set_loop(on);
  }
  void set_frame_box(int w, int h) override {
    st_->box_w = w;
    st_->box_h = h;
    if (st_->inner)
      st_->inner->set_frame_box(w, h);
  }
  PlayerState state() const override {
    if (st_->inner)
      return st_->inner->state();
    return st_->error.empty() ? PlayerState::Loading : PlayerState::Failed;
  }
  double position() const override { return st_->inner ? st_->inner->position() : 0.0; }
  double duration() const override { return st_->inner ? st_->inner->duration() : 0.0; }
  std::string error() const override { return st_->inner ? st_->inner->error() : st_->error; }
  std::string notice() const override { return st_->inner ? st_->inner->notice() : std::string(); }
  bool frame(cvc::image &out, long &gen) override {
    return st_->inner && st_->inner->frame(out, gen);
  }

private:
  struct State {
    std::unique_ptr<Player> inner;
    std::string error;
    bool playing = false, muted = false, loop = false;
    double seek = -1.0;
    int box_w = 0, box_h = 0;
  };
  std::shared_ptr<State> st_;
};

} // namespace

const char *player_state_name(PlayerState s) {
  switch (s) {
  case PlayerState::Idle:
    return "idle";
  case PlayerState::Loading:
    return "loading";
  case PlayerState::Ready:
    return "ready";
  case PlayerState::Playing:
    return "playing";
  case PlayerState::Paused:
    return "paused";
  case PlayerState::Ended:
    return "ended";
  case PlayerState::Failed:
    return "failed";
  case PlayerState::Remote:
    return "remote";
  case PlayerState::Unsupported:
    return "unsupported";
  }
  return "idle";
}

void register_player_factory(cvc::app &app, PlayerFactory factory) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  r.factory = std::move(factory);
}

bool have_player_factory(cvc::app &app) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  return static_cast<bool>(r.factory);
}

std::unique_ptr<Player> make_player(cvc::app &app, const PlayerSource &src) {
  PlayerFactory f;
  {
    media_registry &r = app.slot<media_registry>();
    std::lock_guard<std::mutex> lock(r.m);
    f = r.factory;
  }
  if (!f)
    return nullptr;
  PlayerSource s = src;
  s.app = &app; // whose network and resolver fetch it
  if (!s.feed)  // SH17d-7b decoded in its application's process
    s.feed = player_route(app, s.scope);
  if (s.user_link && relay_takes(app, s.uri)) // SH18b 8.3: through the hub's media relay
    return std::make_unique<RelayedPlayer>(app, s, std::move(f));
  return f(s);
}

void set_player_route(cvc::app &app, const std::string &scope, FeedRoute route) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  if (route)
    r.routes[scope] = std::move(route);
  else
    r.routes.erase(scope);
}

FeedRoute player_route(cvc::app &app, const std::string &scope) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  const FeedRoute *best = nullptr;
  std::size_t best_len = 0;
  for (const auto &[k, route] : r.routes) // the innermost scope that `scope` is or is under
    if ((best == nullptr || k.size() > best_len) &&
        (scope == k || (scope.size() > k.size() && scope.compare(0, k.size(), k) == 0 &&
                        scope[k.size()] == '.'))) {
      best = &route;
      best_len = k.size();
    }
  return best ? *best : FeedRoute();
}

void set_play_policy(cvc::app &app, PlayPolicy policy) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  r.policy = policy;
}

PlayPolicy play_policy(cvc::app &app) {
  media_registry &r = app.slot<media_registry>();
  std::lock_guard<std::mutex> lock(r.m);
  return r.policy;
}

bool parse_play_policy(const std::string &s, PlayPolicy &out) {
  if (s == "auto")
    out = PlayPolicy::Auto;
  else if (s == "always")
    out = PlayPolicy::Always;
  else if (s == "never")
    out = PlayPolicy::Never;
  else
    return false;
  return true;
}

bool in_ssh_session() {
#ifdef __EMSCRIPTEN__
  return false; // a browser plays on the machine it shows on
#else
  return set_env("SSH_CONNECTION") || set_env("SSH_CLIENT") || set_env("SSH_TTY");
#endif
}

bool may_play_here(cvc::app &app) {
  switch (play_policy(app)) {
  case PlayPolicy::Always:
    return true;
  case PlayPolicy::Never:
    return false;
  case PlayPolicy::Auto:
    break;
  }
  return !in_ssh_session();
}

std::string format_time(double seconds) {
  if (!(seconds >= 0.0) || !std::isfinite(seconds))
    return "-:--";
  const long t = static_cast<long>(seconds);
  char buf[32];
  if (t >= 3600)
    std::snprintf(buf, sizeof(buf), "%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
  else
    std::snprintf(buf, sizeof(buf), "%ld:%02ld", t / 60, t % 60);
  return buf;
}

} // namespace media
} // namespace ariadne
} // namespace cvc
