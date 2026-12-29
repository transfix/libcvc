// Ariadne media: pictures by URI. See inc/cvc/ariadne/media.h.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/net_intrinsics.h>
#include <cvc/ariadne/sandbox.h> // ARIADNE_SHELL.md 4.12 a sandboxed widget's pictures and video
#include <cvc/ariadne/uri.h>
#include <cvc/ariadne/uri_http_cache.h>
#include <cvc/core/app.h>
#include <cvc/core/thread_support.h>
#include <cvc/net/credentials.h> // kLocalPrincipal
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <deque>
#include <exception>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

// A browser build without threads decodes its pictures in the page (cvc-image-worker.js), off its
// one thread, where it can.
#if defined(__EMSCRIPTEN__) && defined(CVC_NO_THREADS)
#define CVC_MEDIA_PAGE_DECODE 1
#include <emscripten/emscripten.h>
#endif

namespace cvc {
namespace ariadne {
namespace media {

namespace {

// Whether this build has threads for the background pool (a browser build without -pthread, or a
// wasip1 one, runs pool jobs on the frame pump, so the cache runs its steps itself, one per frame).
constexpr bool kThreaded =
#if defined(CVC_NO_THREADS)
    false;
#else
    true;
#endif

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string scheme_of(const std::string &ref) {
  const std::size_t at = ref.find("://");
  if (at == std::string::npos || at == 0)
    return std::string();
  for (std::size_t i = 0; i < at; ++i) {
    const unsigned char c = static_cast<unsigned char>(ref[i]);
    if (!(std::isalnum(c) || c == '+' || c == '-' || c == '.'))
      return std::string();
  }
  return lower(ref.substr(0, at));
}

// FNV-1a, 64 bits: a published name from the request's fields.
std::uint64_t fnv1a(const std::string &s, std::uint64_t h = 1469598103934665603ull) {
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  return h;
}

std::string hex64(std::uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

// `img` as RGBA u8 (no copy when it already is).
cvc::image rgba8(const cvc::image &img) {
  if (img.format() == cvc::image::pixel_format::RGBA && img.type() == cvc::image::data_type::u8)
    return img;
  return img.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
}

// The sub-rectangle [x0, x0+w) x [y0, y0+h) of an RGBA u8 image.
cvc::image crop(const cvc::image &src, int x0, int y0, int w, int h) {
  cvc::image out(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  const unsigned char *s = src.data();
  unsigned char *d = out.data();
  const std::size_t sstride = src.row_stride_bytes(), dstride = out.row_stride_bytes();
  for (int y = 0; y < h; ++y)
    std::memcpy(d + y * dstride, s + (y0 + y) * sstride + static_cast<std::size_t>(x0) * 4,
                dstride);
  return out;
}

// Make everything outside the inscribed circle transparent, with a one-pixel soft edge.
void circle_mask(cvc::image &img) {
  const int w = img.width(), h = img.height();
  unsigned char *p = img.data();
  const double cx = w / 2.0, cy = h / 2.0, r = std::min(w, h) / 2.0;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const double d = std::hypot(x + 0.5 - cx, y + 0.5 - cy);
      const double cover = std::clamp(r - d + 0.5, 0.0, 1.0);
      unsigned char &a = p[(static_cast<std::size_t>(y) * w + x) * 4 + 3];
      a = static_cast<unsigned char>(std::lround(a * cover));
    }
}

cvc::image resize_rgba(const cvc::image &src, int w, int h) {
  if (src.width() == w && src.height() == h)
    return src;
  return src.resized(w, h, cvc::image::resize_filter::box);
}

double now_seconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

bool parse_fit(const std::string &s, Fit &out) {
  const std::string v = lower(s);
  if (v == "contain")
    out = Fit::Contain;
  else if (v == "cover")
    out = Fit::Cover;
  else if (v == "fill")
    out = Fit::Fill;
  else
    return false;
  return true;
}

bool parse_shape(const std::string &s, Shape &out) {
  const std::string v = lower(s);
  if (v == "rect")
    out = Shape::Rect;
  else if (v == "circle")
    out = Shape::Circle;
  else
    return false;
  return true;
}

bool is_uri(const std::string &ref) {
  const std::string s = scheme_of(ref);
  return s == "http" || s == "https" || s == "file" || s == "cvc" || s == "state";
}

bool is_video_uri(const std::string &ref) {
  if (!is_uri(ref))
    return false;
  const std::string path = lower(ref.substr(0, ref.find_first_of("?#")));
  for (const char *ext : {".mp4", ".webm", ".mov", ".m4v"}) {
    const std::size_t n = std::strlen(ext);
    if (path.size() > n && path.compare(path.size() - n, n, ext) == 0)
      return true;
  }
  return false;
}

const char *status_name(LoadStatus s) {
  switch (s) {
  case LoadStatus::Loading:
    return "loading";
  case LoadStatus::Ready:
    return "ready";
  case LoadStatus::Failed:
    return "failed";
  }
  return "loading";
}

int placeholder_height(int box_w, int box_h, Shape shape) {
  if (box_h > 0)
    return box_h;
  return shape == Shape::Circle ? box_w : std::max(1, box_w * 9 / 16);
}

cvc::image fit_image(const cvc::image &src_in, int box_w, int box_h, Fit fit, Shape shape,
                     double scale) {
  if (src_in.empty() || box_w <= 0)
    return cvc::image();
  const cvc::image src = rgba8(src_in);
  const int sw = src.width(), sh = src.height();
  scale = std::max(1.0, scale);
  if (box_h <= 0) { // the image's own aspect at the box's width
    const int w = std::max(1, std::min(sw, static_cast<int>(std::lround(box_w * scale))));
    const int h = std::max(1, static_cast<int>(std::lround(double(w) * sh / sw)));
    cvc::image out = resize_rgba(src, w, h);
    if (shape == Shape::Circle) {
      out = out.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
      circle_mask(out);
    }
    return out;
  }
  // The raster: the box's aspect, `scale` times the box, but no larger than the source covers.
  const double box_aspect = double(box_w) / double(box_h);
  int rw = static_cast<int>(std::lround(box_w * scale));
  int rh = static_cast<int>(std::lround(box_h * scale));
  const int src_long = fit == Fit::Cover ? std::min(sw, static_cast<int>(sh * box_aspect))
                                         : std::max(sw, static_cast<int>(sh * box_aspect));
  if (rw > src_long) {
    rw = std::max(1, src_long);
    rh = std::max(1, static_cast<int>(std::lround(rw / box_aspect)));
  }
  cvc::image out;
  if (fit == Fit::Fill) {
    out = resize_rgba(src, rw, rh);
  } else if (fit == Fit::Cover) {
    // The largest centred rectangle of the box's aspect inside the source, then scaled.
    int cw = sw, ch = static_cast<int>(std::lround(sw / box_aspect));
    if (ch > sh) {
      ch = sh;
      cw = std::max(1, static_cast<int>(std::lround(sh * box_aspect)));
    }
    ch = std::max(1, ch);
    out = resize_rgba(crop(src, (sw - cw) / 2, (sh - ch) / 2, cw, ch), rw, rh);
  } else { // Contain: the image scaled into the box, centred on transparent pixels
    const double k = std::min(double(rw) / sw, double(rh) / sh);
    const int iw = std::clamp(static_cast<int>(std::lround(sw * k)), 1, rw);
    const int ih = std::clamp(static_cast<int>(std::lround(sh * k)), 1, rh);
    const cvc::image inner = resize_rgba(src, iw, ih);
    out = cvc::image(rw, rh, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    std::memset(out.data(), 0, out.size_bytes());
    const int ox = (rw - iw) / 2, oy = (rh - ih) / 2;
    const unsigned char *s = inner.data();
    unsigned char *d = out.data();
    for (int y = 0; y < ih; ++y)
      std::memcpy(d + (static_cast<std::size_t>(oy + y) * rw + ox) * 4,
                  s + static_cast<std::size_t>(y) * iw * 4, static_cast<std::size_t>(iw) * 4);
  }
  if (shape == Shape::Circle) {
    out = out.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8); // own buffer
    circle_mask(out);
  }
  return out;
}

double fit_scale(int sw, int sh, int box_w, int box_h, Fit fit, double scale) {
  if (sw <= 0 || sh <= 0 || box_w <= 0)
    return 1.0;
  scale = std::max(1.0, scale);
  // fit_image's raster, then how much of the source goes into it.
  if (box_h <= 0)
    return std::min(sw, static_cast<int>(std::lround(box_w * scale))) / double(sw);
  const double box_aspect = double(box_w) / double(box_h);
  int rw = static_cast<int>(std::lround(box_w * scale));
  int rh = static_cast<int>(std::lround(box_h * scale));
  const int src_long = fit == Fit::Cover ? std::min(sw, static_cast<int>(sh * box_aspect))
                                         : std::max(sw, static_cast<int>(sh * box_aspect));
  if (rw > src_long) {
    rw = std::max(1, src_long);
    rh = std::max(1, static_cast<int>(std::lround(rw / box_aspect)));
  }
  double k;
  if (fit == Fit::Fill) {
    k = std::max(double(rw) / sw, double(rh) / sh);
  } else if (fit == Fit::Cover) {
    int cw = sw, ch = static_cast<int>(std::lround(sw / box_aspect));
    if (ch > sh) {
      ch = sh;
      cw = std::max(1, static_cast<int>(std::lround(sh * box_aspect)));
    }
    k = std::max(double(rw) / cw, double(rh) / std::max(1, ch));
  } else {
    k = std::min(double(rw) / sw, double(rh) / sh);
  }
  return std::min(1.0, k);
}

double raster_scale(double display_scale) {
  if (!(display_scale > 1.0))
    return 1.0;
  // A hair under a step is that step (1.25 computed as 1.2500001 is still 1.25). At most 2: a
  // phone's 3x would be 2.25 times the bytes of 2x for a picture the eye can't tell from it.
  return std::min(2.0, std::ceil(display_scale * 4.0 - 1e-3) / 4.0);
}

cvc::image placeholder_image(int box_w, int box_h, Shape shape, bool failed) {
  box_w = std::max(1, box_w);
  const int h_px = placeholder_height(box_w, box_h, shape);
  // Small (the backends scale it), at the box's aspect.
  const int w = 32;
  const int h = std::max(1, static_cast<int>(std::lround(32.0 * h_px / box_w)));
  cvc::image out(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  unsigned char *p = out.data();
  // Neutral mid-grey while loading (visible on light and dark surfaces); darker, warmer on failure.
  const unsigned char rgb[3] = {static_cast<unsigned char>(failed ? 92 : 128),
                                static_cast<unsigned char>(failed ? 72 : 128),
                                static_cast<unsigned char>(failed ? 72 : 128)};
  for (int i = 0; i < w * h; ++i) {
    p[i * 4 + 0] = rgb[0];
    p[i * 4 + 1] = rgb[1];
    p[i * 4 + 2] = rgb[2];
    p[i * 4 + 3] = 255;
  }
  if (shape == Shape::Circle)
    circle_mask(out);
  return out;
}

namespace {

// A host-side GET's reply as a fetch's result, on host_get's terms: ok only for a 2xx ("http 404"
// otherwise).
FetchResult fetch_result(cvc::net::HttpResponse reply) {
  FetchResult r;
  if (!reply.ok)
    r.error = reply.error.empty() ? std::string("http: no reply") : reply.error;
  else if (reply.status < 200 || reply.status >= 300)
    r.error = "http " + std::to_string(reply.status);
  else {
    r.ok = true;
    r.bytes = std::move(reply.body);
  }
  return r;
}

} // namespace

// Whether a request to `uri` passes `access`'s policy when that is not the launcher's (a mounted
// document's principal's): the launcher's own is checked by the request itself.
static bool own_policy_allows(cvc::app &app, const NetAccess &access, const std::string &uri,
                              std::string &why) {
  const std::optional<NetAccess> launcher = net_host_access(app);
  if (!access.policy || (launcher && launcher->policy == access.policy))
    return true;
  return access.policy->allows_url(uri, &why);
}

// docs/roadmap/ARIADNE_SHELL_SH18b.md 8: the hub's media relay (media.h).
namespace {

bool http_link(const std::string &uri) {
  const std::string scheme = scheme_of(uri);
  return scheme == "http" || scheme == "https";
}

// The relay a user's link may go through, with the launcher's access it is reached with.
struct Relay {
  cvc::net::MediaRelay where;
  cvc::net::Origin origin;
  NetAccess access;
};

std::optional<Relay> relay_of(cvc::app &app) {
  if (!cvc::net::http_keeps_same_origin_rule(app) || !net_user_link_access(app))
    return std::nullopt;
  std::optional<NetAccess> host = net_host_access(app);
  if (!host || !host->policy || host->policy->media_relay().empty())
    return std::nullopt;
  const cvc::net::MediaRelay &where = host->policy->media_relay();
  const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(where.url);
  if (!origin)
    return std::nullopt;
  return Relay{where, *origin, std::move(*host)};
}

std::string json_quoted(const std::string &s) {
  std::string out = "\"";
  for (const unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += static_cast<char>(c);
    } else if (c < 0x20) {
      char hex[8];
      std::snprintf(hex, sizeof hex, "\\u%04x", c);
      out += hex;
    } else {
      out += static_cast<char>(c);
    }
  }
  return out + "\"";
}

// The JSON string at `field` in `body`, "" when there is none.
std::string json_field(std::string body, const std::string &field) {
  std::string value;
  return cvc::net::take_json_string(body, field, value) ? value : std::string();
}

// What the relay's refusal says: the hub's own words (its `detail`), else the status's.
std::string relay_words(const HostGet &g) {
  if (g.status == 0)
    return "the hub's media relay: " + g.error;
  std::string detail = json_field(g.body, "detail");
  for (char &c : detail)
    if (static_cast<unsigned char>(c) < 0x20)
      c = ' ';
  if (detail.size() > 200)
    detail.resize(200);
  const struct {
    long status;
    const char *words;
  } said[] = {{401, "sign in to show pictures from other sites"},
              {403, "it does not fetch from there"},
              {404, "this hub has no media relay"},
              {410, "the ticket expired"},
              {413, "too large"},
              {415, "not a picture or video it shows"},
              {429, "too many links; try again later"},
              {502, "the site did not answer it"},
              {504, "the site did not answer it"}};
  for (const auto &s : said)
    if (detail.empty() && s.status == g.status)
      detail = s.words;
  if (detail.empty())
    detail = "it refused";
  return "the hub's media relay: " + detail + " (http " + std::to_string(g.status) + ")";
}

// Why the ticket request can't be made at all ("" when it can): no token to send.
std::string relay_refusal(const Relay &r) {
  if (!r.access.credentials || !r.access.credentials->token_for(r.where.credential, r.origin))
    return "sign in to show pictures from other sites (the hub's media relay needs your " +
           r.where.credential + " sign-in)";
  return std::string();
}

cvc::net::HttpRequest ticket_request(const Relay &r, const std::string &link) {
  cvc::net::HttpRequest req;
  req.url = r.where.url + "ticket";
  req.method = "POST";
  req.headers = {"Content-Type: application/json", "Accept: application/json"};
  req.body = "{\"url\": " + json_quoted(link) + "}";
  req.follow_redirects = false;
  req.max_bytes = 64 * 1024;
  return req;
}

// The ticket in the relay's answer: its `src`, on the relay's own origin.
RelayTicket ticket_result(const Relay &r, const HostGet &g) {
  RelayTicket t;
  if (!g.ok) {
    t.error = relay_words(g);
    return t;
  }
  std::string src = json_field(g.body, "src");
  if (src.size() > 1 && src[0] == '/' && src[1] != '/')
    src = r.origin.str() + src;
  const std::optional<cvc::net::Origin> o = cvc::net::parse_origin(src);
  if (src.empty() || !o)
    t.error = "the hub's media relay: its answer has no link";
  else if (!(*o == r.origin))
    t.error = "the hub's media relay: its answer is a link on another origin (" + o->str() + ")";
  else {
    t.ok = true;
    t.src = std::move(src);
  }
  return t;
}

RelayTicket relay_ticket_with(cvc::app &app, const Relay &r, const std::string &link) {
  if (std::string no = relay_refusal(r); !no.empty()) {
    RelayTicket t;
    t.error = std::move(no);
    return t;
  }
  return ticket_result(r, host_send(app, ticket_request(r, link), r.where.credential, r.access));
}

FetchResult relay_loaded(const HostGet &g) {
  FetchResult f;
  if (!g.ok) {
    f.error = relay_words(g);
    return f;
  }
  f.ok = true;
  f.bytes = g.body;
  return f;
}

// relay_fetch, started: the ticket, then its link, each without blocking where requests start.
void relay_fetch_start(cvc::app &app, const std::string &link, FetchDone done) {
  relay_ticket_start(app, link, [&app, done](RelayTicket t) {
    if (!t.ok) {
      FetchResult f;
      f.error = std::move(t.error);
      done(std::move(f));
      return;
    }
    const std::optional<Relay> r = relay_of(app);
    if (!r) {
      FetchResult f;
      f.error = "the host's media relay went away";
      done(std::move(f));
      return;
    }
    cvc::net::HttpRequest req;
    req.url = t.src;
    host_send_start(app, std::move(req), std::string(), r->access,
                    [done](HostGet g) { done(relay_loaded(g)); });
  });
}

} // namespace

bool relay_takes(cvc::app &app, const std::string &uri) {
  if (!http_link(uri))
    return false;
  const std::optional<Relay> r = relay_of(app);
  return r && !r->access.policy->allows_url(uri) && relay_refusal(*r).empty();
}

bool relay_retries(cvc::app &app, const std::string &uri) {
  return http_link(uri) && relay_of(app).has_value();
}

RelayTicket relay_ticket(cvc::app &app, const std::string &link) {
  const std::optional<Relay> r = relay_of(app);
  if (!r) {
    RelayTicket t;
    t.error = "the host has no media relay";
    return t;
  }
  return relay_ticket_with(app, *r, link);
}

void relay_ticket_start(cvc::app &app, const std::string &link,
                        std::function<void(RelayTicket)> done) {
  const std::optional<Relay> r = relay_of(app);
  if (!r || !cvc::net::http_starts_async(app)) {
    done(relay_ticket(app, link));
    return;
  }
  if (std::string no = relay_refusal(*r); !no.empty()) {
    RelayTicket t;
    t.error = std::move(no);
    done(std::move(t));
    return;
  }
  host_send_start(app, ticket_request(*r, link), r->where.credential, r->access,
                  [r = *r, done = std::move(done)](HostGet g) { done(ticket_result(r, g)); });
}

FetchResult relay_fetch(cvc::app &app, const std::string &link) {
  const std::optional<Relay> r = relay_of(app);
  if (!r) {
    FetchResult f;
    f.error = "the host has no media relay";
    return f;
  }
  const RelayTicket t = relay_ticket_with(app, *r, link);
  if (!t.ok) {
    FetchResult f;
    f.error = t.error;
    return f;
  }
  cvc::net::HttpRequest req;
  req.url = t.src;
  return relay_loaded(host_send(app, std::move(req), std::string(), r->access));
}

namespace {
FetchResult fetch_unchecked(cvc::app &app, const std::string &uri, const std::string &auth,
                            const std::string &base, const std::string &scope, bool user_link) {
  FetchResult r;
  const std::string scheme = scheme_of(uri);
  try {
    if (scheme == "http" || scheme == "https") {
      // A link the user typed (ARIADNE_SHELL.md 4.14): past the allowlists, with no credential,
      // and not through the cache, which keeps to the launcher's allowlist. In a browser, one
      // the page can't read goes through the hub's media relay (SH18b 8.3).
      if (user_link)
        if (const std::optional<NetAccess> u = net_user_link_access(app)) {
          if (relay_takes(app, uri))
            return relay_fetch(app, uri);
          HostGet g = host_get(app, uri, std::string(), *u);
          if (!g.ok && g.status == 0 && relay_retries(app, uri))
            return relay_fetch(app, uri);
          r.ok = g.ok;
          r.bytes = std::move(g.body);
          r.error = std::move(g.error);
          return r;
        }
      if (const std::optional<NetAccess> access = net_host_access(app, scope)) {
        // The widget's principal's (docs/roadmap/ARIADNE_SHELL.md 4.12): its allowlist holds
        // before the cache's (the launcher's), and a credential is found among its own only.
        if (std::string why; !own_policy_allows(app, *access, uri, why)) {
          r.error = why;
          return r;
        }
        // Without a credential, through the app's HTTP cache when it has one (enable_net's), on
        // the same allowlist: a picture or a video asked for again is not fetched again while it
        // is fresh. A request with a credential never goes through it.
        if (auth.empty())
          if (std::optional<cvc::net::HttpResponse> cached = http_cache_get(app, uri))
            return fetch_result(std::move(*cached));
        HostGet g = host_get(app, uri, auth, *access);
        r.ok = g.ok;
        r.bytes = std::move(g.body);
        r.error = std::move(g.error);
        return r;
      }
      if (!auth.empty()) {
        r.error = "auth '" + auth + "' needs the host's network (--net and a credential)";
        return r;
      }
    } else if (!auth.empty()) {
      r.error = "auth: is for http(s) URLs only";
      return r;
    }
    UriResult u = resolve(app, uri, base);
    if (!u.ok) {
      r.error = u.error.empty() ? std::string("could not resolve the URI") : u.error;
      if ((scheme == "http" || scheme == "https") && !has_uri_handler(app, scheme))
        r.error = "the host has the network off (ari --net-allow ORIGIN)";
      return r;
    }
    r.ok = true;
    r.bytes = std::move(u.content);
  } catch (const std::exception &e) {
    r.error = e.what();
  } catch (...) {
    r.error = "fetch failed";
  }
  return r;
}

// ARIADNE_SHELL.md 4.12 (SH12): a sandboxed widget's fetched bytes are a picture or a video the
// sandbox shows (PNG, JPEG, MP4 by their signature), or nothing, before a decoder sees them.
FetchResult checked_bytes(FetchResult r, const std::string &uri) {
  if (r.ok)
    if (std::string why = sandbox_media_bytes_refusal(r.bytes); !why.empty()) {
      r.ok = false;
      r.bytes.clear();
      r.error = "'" + uri + "': " + why;
    }
  return r;
}

bool sandboxed_scope(cvc::app &app, const std::string &scope) {
  return !scope.empty() && sandboxed_principal(scope_principal(app, scope).principal);
}

// The checks a sandboxed widget's fetch goes through (fetch_bytes, the cache's own fetches): false
// when `scope` may fetch `uri`, `done` then wrapped to check the bytes; true when it may not,
// `done` told why, which `notify` also posts to the feed (on the frame thread only).
bool sandbox_refuses(cvc::app &app, const std::string &scope, const std::string &uri,
                     const std::string &base, FetchDone &done, bool notify) {
  if (!sandboxed_scope(app, scope))
    return false;
  if (std::string why = sandbox_media_refusal(app, scope, uri, base, notify); !why.empty()) {
    FetchResult r;
    r.error = std::move(why);
    done(std::move(r));
    return true;
  }
  done = [uri, inner = std::move(done)](FetchResult r) { inner(checked_bytes(std::move(r), uri)); };
  return false;
}
} // namespace

FetchResult fetch_bytes(cvc::app &app, const std::string &uri, const std::string &auth,
                        const std::string &base, const std::string &scope, bool user_link) {
  if (!sandboxed_scope(app, scope))
    return fetch_unchecked(app, uri, auth, base, scope, user_link);
  if (std::string why = sandbox_media_refusal(app, scope, uri, base, /*notify=*/false);
      !why.empty()) {
    FetchResult r;
    r.error = std::move(why);
    return r;
  }
  return checked_bytes(fetch_unchecked(app, uri, auth, base, scope, user_link), uri);
}

namespace {

// fetch_bytes, started rather than sent where the transport starts requests without blocking (a
// browser build without threads, #914): an http(s) URI through the app's HTTP cache, or the host's
// network (host_get_start), or the http(s) handler's non-blocking form (resolve_async). `done` is
// called later, from the browser's event loop. False when this can't start it (another scheme:
// local, read in place).
bool start_fetch(cvc::app &app, const std::string &uri, const std::string &auth,
                 const std::string &base, const std::string &scope, FetchDone done,
                 bool user_link = false) {
  const std::string scheme = scheme_of(uri);
  if (!cvc::net::http_starts_async(app) || (scheme != "http" && scheme != "https"))
    return false;
  if (user_link) // as fetch_bytes: past the allowlists, with no credential; or the relay
    if (const std::optional<NetAccess> u = net_user_link_access(app)) {
      if (relay_takes(app, uri)) {
        relay_fetch_start(app, uri, done);
        return true;
      }
      host_get_start(app, uri, std::string(), *u, [&app, uri, done](HostGet g) {
        if (!g.ok && g.status == 0 && relay_retries(app, uri)) {
          relay_fetch_start(app, uri, done);
          return;
        }
        FetchResult r;
        r.ok = g.ok;
        r.bytes = std::move(g.body);
        r.error = std::move(g.error);
        done(std::move(r));
      });
      return true;
    }
  if (const std::optional<NetAccess> access = net_host_access(app, scope)) {
    if (std::string why; !own_policy_allows(app, *access, uri, why)) {
      FetchResult r;
      r.error = why;
      done(std::move(r));
      return true;
    }
    if (auth.empty() && http_cache_start(app, uri, [done](cvc::net::HttpResponse reply) {
          done(fetch_result(std::move(reply)));
        }))
      return true; // as fetch_bytes: no credential, through the cache
    host_get_start(app, uri, auth, *access, [done](HostGet g) {
      FetchResult r;
      r.ok = g.ok;
      r.bytes = std::move(g.body);
      r.error = std::move(g.error);
      done(std::move(r));
    });
    return true;
  }
  if (!auth.empty() || !has_uri_async_handler(app, scheme))
    return false; // fetch_bytes says why, in place
  resolve_async(app, uri, base, [done](UriResult u) {
    FetchResult r;
    r.ok = u.ok;
    r.bytes = std::move(u.content);
    r.error = u.error;
    done(std::move(r));
  });
  return true;
}

#ifdef CVC_MEDIA_PAGE_DECODE

// A picture the page is decoding, until it settles (cvc_image_pixels, cvc_image_settled below).
struct PageDecode {
  virtual ~PageDecode() = default;
  // Where the page writes the w x h RGBA picture (`which` 0), or its copy for the box waiting
  // (`which` 1): null when that size is not one asked for.
  virtual unsigned char *pixels(int which, int w, int h) = 0;
  virtual void settled(bool ok) = 0;
};

// The page's side: Module.cvcImages holds the worker (cvc-image-worker.js, beside the module's .js)
// and the pictures handed to it, at most `max` out at once, the rest queued, so a feed's pictures
// that come in together are not all decoded, full size, at once. The worker's answer comes in the
// browser's event loop, between frames: the pixels are copied into `ctx`'s picture
// (_cvc_image_pixels), and the box's copy when the worker made one (`k`, fit_scale: see
// cvc-image-worker.js), then the picture settles (_cvc_image_settled). A worker that can't start
// (no file beside the page, a Content-Security-Policy that refuses it) settles every picture it
// had as not decoded, and the page decodes no more: stb does, as without it. 0 when the page
// can't take the picture (no worker, createImageBitmap or OffscreenCanvas; the worker gone): then
// nothing of `ctx` is kept.
// clang-format off
EM_JS(int, cvc_image_decode_start, (const unsigned char *bytes, int len, const char *type, int w,
                                    int h, int max_px, double k, void *ctx), {
  if (typeof Worker === 'undefined' || typeof createImageBitmap !== 'function' ||
      typeof OffscreenCanvas === 'undefined')
    return 0;
  var reg = Module.cvcImages = Module.cvcImages ||
      {worker: null, ready: false, dead: false, next: 1, jobs: {}, queue: [], out: 0, max: 4,
       decoded: 0, refused: 0, fallback: 0, error: null};
  if (reg.dead) return 0;
  var post = function() {
    while (reg.out < reg.max && reg.queue.length) {
      var job = reg.jobs[reg.queue.shift()];
      if (!job) continue;
      ++reg.out;
      reg.worker.postMessage(job.msg, [job.msg.bytes]);
      job.msg = null;
    }
  };
  if (!reg.worker) {
    try {
      var url = typeof locateFile === 'function' ? locateFile('cvc-image-worker.js')
                                                 : 'cvc-image-worker.js';
      reg.worker = new Worker(url);
    } catch (e) {
      reg.dead = true;
      reg.error = String(e && e.message || e);
      return 0;
    }
    reg.worker.onmessage = function(e) {
      var m = e.data;
      if (m.ready) { reg.ready = true; return; }
      var job = reg.jobs[m.id];
      if (!job) return;
      delete reg.jobs[m.id];
      --reg.out;
      var ok = 0;
      if (m.ok) {
        var at = _cvc_image_pixels(job.ctx, 0, m.w, m.h);
        if (at) {
          HEAPU8.set(new Uint8Array(m.pixels), at); // the heap as it is now: the call may grow it
          ok = 1;
          if (m.fit && (at = _cvc_image_pixels(job.ctx, 1, m.fw, m.fh)))
            HEAPU8.set(new Uint8Array(m.fit), at);
        }
      }
      if (ok) ++reg.decoded;
      else { ++reg.refused; reg.error = m.error || 'the picture is not the size asked for'; }
      _cvc_image_settled(job.ctx, ok);
      post();
    };
    reg.worker.onerror = function(e) {
      reg.dead = true;
      reg.error = (e && e.message) || 'cvc-image-worker.js did not start';
      try { reg.worker.terminate(); } catch (x) {}
      var jobs = reg.jobs;
      reg.jobs = {};
      reg.queue = [];
      reg.out = 0;
      for (var id in jobs) {
        ++reg.fallback;
        _cvc_image_settled(jobs[id].ctx, 0);
      }
    };
  }
  var id = reg.next++;
  reg.jobs[id] = {ctx: ctx, msg: {id: id, bytes: HEAPU8.slice(bytes, bytes + len).buffer,
                                   type: UTF8ToString(type), w: w, h: h, max: max_px, k: k}};
  reg.queue.push(id);
  post();
  return 1;
});
// clang-format on

#endif // CVC_MEDIA_PAGE_DECODE

} // namespace

PictureDecoded decode_picture(const void *data, std::size_t size, const PictureAsk &ask) {
  PictureDecoded out;
  cvc::image_animation anim = cvc::decode_image_animation(data, size, ask.decode, &out.error);
  const auto shrink = [&](const cvc::image &f) {
    const int lng = std::max(f.width(), f.height());
    if (lng <= ask.max_px || ask.max_px <= 0)
      return f;
    const double k = double(ask.max_px) / lng;
    return f.resized(std::max(1, static_cast<int>(std::lround(f.width() * k))),
                     std::max(1, static_cast<int>(std::lround(f.height() * k))),
                     cvc::image::resize_filter::box);
  };
  out.frames.reserve(anim.frames.size());
  for (const cvc::image &f : anim.frames)
    out.frames.push_back(shrink(f));
  if (out.frames.size() > 1)
    out.delays_ms = std::move(anim.delays_ms);
  if (!out.frames.empty())
    out.error.clear();
  return out;
}

// ---- the cache ----------------------------------------------------------------------------------

struct ImageCache::Impl {
  // One URI under one credential name: its bytes decoded once, shared by every box asking for it.
  struct Base {
    LoadStatus status = LoadStatus::Loading;
    bool started = false;
    cvc::image decoded;             // downscaled to max_image_px
    std::vector<cvc::image> frames; // an animation's frames (decoded is the first), else empty
    std::vector<int> delays;
    std::string error;
    double failed_at = 0.0;
    double fitted_at = 0.0; // drawing time it last fitted a box (or its fetch started)
    std::string routed;     // SH17d the scope whose route decodes it ("": here); in its key
  };
  // One box (size, fit, shape) of a Base: the raster the widgets draw.
  struct Variant {
    std::string base_key;
    ImageRequest req;
    std::string name;
    LoadStatus status = LoadStatus::Loading;
    bool preparing = false;
    cvc::image image;
    std::shared_ptr<const Animation> animation;
    long gen = 0;
    std::string error;
    double last_used = 0.0;
    double failed_at = 0.0;
    double first_asked = 0.0; // drawing time it was first asked for
    bool held = false;        // another box's raster stands in for it (image(), settle_seconds)
    std::list<std::string>::iterator lru_at; // its place in Shared::lru
    std::string routed;                      // as its Base's
  };

  cvc::app &app;
  Limits limits;
  Fetcher fetcher;
  std::string base_dir;

  // Shared with jobs in flight, which may outlive the cache (they hold it, never the cache).
  struct Shared {
    std::mutex mu;
    std::map<std::string, std::shared_ptr<Base>> bases;
    std::map<std::string, std::shared_ptr<Variant>> variants;
    std::list<std::string> lru; // variant keys, most recently drawn first
    std::vector<std::string> dropped;
    long gen = 0;
    ImageCache::Stats counts; // its counters (the sizes are counted when asked)
    // The box of each picture and shape fitted last (shown_key), what stands in for another box
    // of it while that one loads (stand_in_for).
    std::map<std::string, std::weak_ptr<Variant>> shown;
    // A build without threads: the steps to run, one per pump() (Runtime::drain, between frames).
    // Here, so a fetch's reply that comes after the cache went finds somewhere to queue.
    std::deque<std::function<void()>> steps;
    // SH17d the routes that decode a scope's pictures (set_decode_route), by scope. Under their
    // own lock, never held while a route runs.
    std::mutex routes_mu;
    std::map<std::string, PictureRoute> routes;
  };
  std::shared_ptr<Shared> sh = std::make_shared<Shared>();
  double last_sweep = 0.0;
  // The cache's clock: drawing time, not the wall's. It moves with the time between two
  // requests, at most kMaxStep at a time, so a page that draws nothing for a while (a hidden
  // browser tab, which draws about once a minute; a phone put away; a host whose loop is paused)
  // ages nothing: its pictures are all still there when it draws again, not dropped as idle and
  // fetched again, every one, on the next frame. Idle (last_used, the sweep) is counted on it;
  // a failure's retry stays on the wall, where the jobs stamp failed_at.
  static constexpr double kMaxStep = 1.0;
  double clock = 0.0;
  double last_request = -1.0;

  explicit Impl(cvc::app &a) : app(a) {}

  // SH17d-4b the apart route's key among the routes: no scope (a state path) has parentheses or
  // spaces, so it is never a scope's, and an owner "decoded by" it is no other's.
  static constexpr const char *kApartRoute = "(the decode-only process)";

  // A picture is fetched as its widget's principal (net_host_access(app, scope)): one fetched
  // with a credential, or on an allowlist, of one principal is never shown to another. The
  // launcher's own principal keys as before.
  // SH17d one a route decodes (`routed`, routed_of) is that scope's alone, whatever its URI, and
  // (SH17d-4b) one the apart route decodes is that route's.
  std::string owner_of(const ImageRequest &r) const { return owner_of(r, routed_of(r)); }
  std::string owner_of(const ImageRequest &r, const std::string &routed) const {
    std::string owner;
    const std::string scheme = scheme_of(r.uri);
    if (scheme == "http" || scheme == "https") {
      if (r.user_link && net_user_link_access(app)) {
        owner = "(the user's link)"; // no principal's name has parentheses or spaces
      } else if (!r.scope.empty()) {
        if (const std::optional<NetAccess> a = net_host_access(app, r.scope);
            a && a->owner != cvc::net::kLocalPrincipal)
          owner = a->owner;
      }
    }
    if (!routed.empty())
      owner += "\ndecoded by " + routed;
    return owner;
  }
  // The innermost scope with a route (set_decode_route) that `scope` is or is under; "" for none.
  std::string routed_scope(const std::string &scope) const {
    std::lock_guard<std::mutex> lock(sh->routes_mu);
    std::string best;
    for (const auto &kv : sh->routes) {
      const std::string &k = kv.first;
      if (k == kApartRoute)
        continue;
      if (k.size() > best.size() &&
          (scope == k || (scope.size() > k.size() && scope.compare(0, k.size(), k) == 0 &&
                          scope[k.size()] == '.')))
        best = k;
    }
    return best;
  }
  // The route that decodes `r`: its scope's (routed_scope), else the apart route for a picture
  // asked for apart (SH17d-4b) when there is one; "" for here.
  std::string routed_of(const ImageRequest &r) const {
    std::string routed = routed_scope(r.scope);
    if (routed.empty() && r.decode_apart) {
      std::lock_guard<std::mutex> lock(sh->routes_mu);
      if (sh->routes.count(kApartRoute))
        routed = kApartRoute;
    }
    return routed;
  }
  static std::string base_key(const ImageRequest &r, const std::string &owner) {
    return r.uri + '\n' + r.auth + (owner.empty() ? std::string() : '\n' + owner);
  }
  static std::string variant_key(const ImageRequest &r, const std::string &owner) {
    return base_key(r, owner) + '\n' + std::to_string(r.w) + 'x' + std::to_string(r.h) + '/' +
           std::to_string(static_cast<int>(r.fit)) + '/' +
           std::to_string(static_cast<int>(r.shape)) + '@' + std::to_string(r.scale);
  }

  // Run `job` off the frame: on the app's background pool, or as a later step without threads.
  void run(std::function<void()> job) {
    if (kThreaded) {
      app.submitPooled(std::move(job));
      return;
    }
    std::lock_guard<std::mutex> lock(sh->mu);
    sh->steps.push_back(std::move(job));
  }

  static std::string shown_key(const Variant &v) {
    return v.base_key + '\n' + std::to_string(static_cast<int>(v.req.shape));
  }
  // Another box of `v`'s picture, of its shape, ready to show while `v` loads: the one fitted
  // last, if it is about `v`'s shape. A box at the picture's own shape stands in for another at
  // its own shape; a box for one within a quarter of its aspect (a tile a little wider). Not one
  // for another shape: a picture at its own shape is no stand-in for the box max_aspect gives a
  // long screenshot, which it would stretch the layout with until that box was fitted. Under
  // sh->mu.
  static bool alike(const Variant &v, const Variant &w) {
    if (&v == &w || w.status != LoadStatus::Ready || w.image.empty() ||
        (v.req.h <= 0) != (w.req.h <= 0))
      return false;
    if (v.req.h <= 0)
      return true;
    const double a = double(v.req.h) / v.req.w, b = double(w.req.h) / w.req.w;
    return a <= 1.25 * b && b <= 1.25 * a;
  }
  std::shared_ptr<Variant> stand_in_for(const Variant &v) const {
    const auto it = sh->shown.find(shown_key(v));
    if (it == sh->shown.end())
      return nullptr; // no box of it ready at all
    if (std::shared_ptr<Variant> w = it->second.lock(); w && alike(v, *w))
      return w;
    // The one fitted last is another shape: the most recently drawn box of v's shape, if any.
    std::shared_ptr<Variant> best;
    for (const auto &kv : sh->variants)
      if (kv.second->base_key == v.base_key && kv.second->req.shape == v.req.shape &&
          alike(v, *kv.second) && (!best || kv.second->last_used > best->last_used))
        best = kv.second;
    return best;
  }

  static std::size_t size_of(const cvc::image &img, const std::vector<cvc::image> &frames) {
    std::size_t size = img.size_bytes();
    for (const cvc::image &f : frames)
      size += f.size_bytes();
    return size;
  }

  // Decode the bytes, downscaled to the cache's cap. Off the frame.
  // The fitted raster for `v`, from its base's decoded image: under no lock. Then publish it.
  static void fit_into(const std::shared_ptr<Shared> &s, const std::shared_ptr<Variant> &v,
                       const cvc::image &decoded, const std::vector<cvc::image> &frames = {},
                       const std::vector<int> &delays = {}) {
    cvc::image out = fit_image(decoded, v->req.w, v->req.h, v->req.fit, v->req.shape, v->req.scale);
    std::shared_ptr<Animation> anim;
    if (frames.size() > 1 && !out.empty()) { // every frame fitted to the same box
      anim = std::make_shared<Animation>();
      anim->frames.reserve(frames.size());
      for (const cvc::image &f : frames)
        anim->frames.push_back(
            fit_image(f, v->req.w, v->req.h, v->req.fit, v->req.shape, v->req.scale));
      anim->delays_ms = delays;
      for (int d : delays)
        anim->total_ms += d;
    }
    std::lock_guard<std::mutex> lock(s->mu);
    ++s->counts.fits;
    v->preparing = false;
    if (out.empty()) {
      v->status = LoadStatus::Failed;
      v->error = "the image has no pixels";
      v->failed_at = now_seconds();
    } else {
      v->status = LoadStatus::Ready;
      v->image = std::move(out);
      v->animation = std::move(anim);
      v->gen = ++s->gen;
      s->shown[shown_key(*v)] = v;
    }
  }

  // Decode the bytes, downscaled to the cache's cap, then fit them for `v`, the box that asked
  // first. Off the frame: on the app's background pool. Without threads, as a step of its own
  // (pump), so pictures that come in together decode one a frame; in a browser, the page decodes
  // the ones it can (page_decode) off its thread, and only their fit is a step.
  // `routed`: the scope whose route decodes it (SH17d), "" for here.
  static void decode_into(const std::shared_ptr<Shared> &s, const std::shared_ptr<Base> &b,
                          const std::shared_ptr<Variant> &v, FetchResult fr, const Limits &lim,
                          const std::string &routed) {
    if (kThreaded) {
      decode_now(s, b, v, std::move(fr), lim, routed);
      return;
    }
#ifdef CVC_MEDIA_PAGE_DECODE
    if (fr.ok && routed.empty() && page_decode(s, b, v, fr, lim))
      return;
#endif
    auto reply = std::make_shared<FetchResult>(std::move(fr));
    std::lock_guard<std::mutex> lock(s->mu);
    s->steps.push_back(
        [s, b, v, reply, lim, routed] { decode_now(s, b, v, std::move(*reply), lim, routed); });
  }

#ifdef CVC_MEDIA_PAGE_DECODE
  // A picture the page is decoding: the box that asked, and the bytes, which stb decodes when the
  // page can't. Its pixels are written into `img`, and the box's copy into `box` (pixels());
  // settled() queues the publish and fit, or stb's decode, as a step.
  struct BrowserDecode : PageDecode {
    std::shared_ptr<Shared> s;
    std::shared_ptr<Base> b;
    std::shared_ptr<Variant> v;
    Limits lim;
    FetchResult fr;
    cvc::image img, box;

    unsigned char *pixels(int which, int w, int h) override {
      // The size the worker was asked for: the long side at most max_image_px, within the caps;
      // the box's copy, smaller than that.
      if (w <= 0 || h <= 0 || w > lim.decode.max_side || h > lim.decode.max_side ||
          static_cast<std::size_t>(w) * static_cast<std::size_t>(h) > lim.decode.max_pixels ||
          (lim.max_image_px > 0 && std::max(w, h) > lim.max_image_px) ||
          (which == 1 && (img.empty() || w > img.width() || h > img.height())))
        return nullptr;
      // Not cleared: the page writes every byte.
      std::shared_ptr<unsigned char[]> bytes(
          new unsigned char[static_cast<std::size_t>(w) * h * 4]);
      (which == 1 ? box : img) = cvc::image(w, h, cvc::image::pixel_format::RGBA,
                                            cvc::image::data_type::u8, bytes.get(), bytes);
      return bytes.get();
    }
    void settled(bool ok) override {
      std::lock_guard<std::mutex> lock(s->mu);
      if (ok && !img.empty()) {
        ++s->counts.page_decodes;
        s->steps.push_back([s = s, b = b, v = v, img = img, box = box] {
          publish(s, b, v, img, {}, {}, std::string(), true, box);
        });
        return;
      }
      auto reply = std::make_shared<FetchResult>(std::move(fr));
      s->steps.push_back([s = s, b = b, v = v, reply, lim = lim] {
        decode_now(s, b, v, std::move(*reply), lim, std::string());
      });
    }
  };

  // Hand the bytes to the page to decode (cvc-image-worker.js), when its header says they are a
  // still picture within the decoder's limits. False, `fr` untouched, when the page won't take
  // them: stb decodes them (an animated GIF or WebP, whose frames stb and libwebp keep; a format
  // the header doesn't say; no worker), and refuses them when the header does.
  static bool page_decode(const std::shared_ptr<Shared> &s, const std::shared_ptr<Base> &b,
                          const std::shared_ptr<Variant> &v, FetchResult &fr, const Limits &lim) {
    cvc::image_header h;
    if (!cvc::read_image_header(fr.bytes.data(), fr.bytes.size(), lim.decode, &h) || h.animated)
      return false;
    auto d = std::make_unique<BrowserDecode>();
    d->s = s;
    d->b = b;
    d->v = v;
    d->lim = lim;
    d->fr = std::move(fr);
    const std::string type = "image/" + h.format;
    const std::string &bytes = d->fr.bytes;
    // How much `v`'s box scales the decoded picture down (either way up: the browser may turn a
    // photo, EXIF), for its copy at that size. Not for a box of a width alone: its raster takes the
    // picture's aspect, which the copy's rounding would move by a pixel.
    int w = h.width, ht = h.height;
    if (lim.max_image_px > 0 && std::max(w, ht) > lim.max_image_px) {
      const double k = double(lim.max_image_px) / std::max(w, ht);
      w = std::max(1, static_cast<int>(std::lround(w * k)));
      ht = std::max(1, static_cast<int>(std::lround(ht * k)));
    }
    const ImageRequest &r = v->req;
    const double k = r.h > 0 ? std::max(fit_scale(w, ht, r.w, r.h, r.fit, r.scale),
                                        fit_scale(ht, w, r.w, r.h, r.fit, r.scale))
                             : 1.0;
    if (!cvc_image_decode_start(reinterpret_cast<const unsigned char *>(bytes.data()),
                                static_cast<int>(bytes.size()), type.c_str(), h.width, h.height,
                                lim.max_image_px, k, d.get())) {
      fr = std::move(d->fr);
      return false;
    }
    d.release(); // the page's until it settles (cvc_image_settled)
    return true;
  }
#endif

  // The bytes decoded with stb (or libwebp, ImageMagick), downscaled to the cache's cap
  // (decode_picture), or by `routed`'s route (SH17d), then published (publish). Off the frame.
  static void decode_now(const std::shared_ptr<Shared> &s, const std::shared_ptr<Base> &b,
                         const std::shared_ptr<Variant> &v, FetchResult fr, const Limits &lim,
                         const std::string &routed) {
    cvc::image img;
    std::vector<cvc::image> frames;
    std::vector<int> delays;
    std::string why = fr.error;
    if (fr.ok) {
      const PictureAsk ask{lim.max_image_px, lim.decode};
      PictureDecoded d =
          routed.empty()
              ? decode_picture(fr.bytes.data(), fr.bytes.size(), ask)
              : decode_routed(s, routed, std::make_shared<const std::string>(std::move(fr.bytes)),
                              ask);
      why = std::move(d.error);
      if (!d.frames.empty())
        img = d.frames.front();
      if (d.frames.size() > 1) {
        frames = std::move(d.frames);
        delays = std::move(d.delays_ms);
      }
    }
    publish(s, b, v, std::move(img), std::move(frames), std::move(delays), std::move(why), fr.ok);
  }

  // SH17d a picture `routed`'s route decoded, checked as decode_picture's answer would hold before
  // it is kept: the route is a mount's process, whose word the shell does not take.
  static PictureDecoded decode_routed(const std::shared_ptr<Shared> &s, const std::string &routed,
                                      std::shared_ptr<const std::string> bytes,
                                      const PictureAsk &ask) {
    PictureRoute route;
    {
      std::lock_guard<std::mutex> lock(s->routes_mu);
      if (const auto it = s->routes.find(routed); it != s->routes.end())
        route = it->second;
    }
    PictureDecoded d;
    if (!route) {
      d.error = "no route decodes its pictures (" + routed + ")";
      return d;
    }
    try {
      d = route(std::move(bytes), ask);
    } catch (const std::exception &e) {
      d = PictureDecoded{};
      d.error = e.what();
    }
    if (d.error.empty())
      d.error = routed_refusal(d, ask);
    if (!d.error.empty()) {
      d.frames.clear();
      d.delays_ms.clear();
      return d;
    }
    std::lock_guard<std::mutex> lock(s->mu);
    ++s->counts.routed_decodes;
    return d;
  }

  // Why a route's answer is not one decode_picture could have given: "" when it is.
  static std::string routed_refusal(const PictureDecoded &d, const PictureAsk &ask) {
    constexpr std::size_t kMaxFrames = 512; // decode_image_animation's
    if (d.frames.empty())
      return "its decoder sent no picture";
    if (d.frames.size() > kMaxFrames)
      return "its decoder sent " + std::to_string(d.frames.size()) + " frames, past the " +
             std::to_string(kMaxFrames) + " a picture may have";
    if (d.frames.size() > 1 && d.delays_ms.size() != d.frames.size())
      return "its decoder sent " + std::to_string(d.frames.size()) + " frames with " +
             std::to_string(d.delays_ms.size()) + " delays";
    for (const int ms : d.delays_ms)
      if (ms < 0)
        return "its decoder sent a frame shown for " + std::to_string(ms) + " ms";
    const int side =
        ask.max_px > 0 ? std::min(ask.max_px, ask.decode.max_side) : ask.decode.max_side;
    for (const cvc::image &f : d.frames) {
      if (f.empty())
        return "its decoder sent a picture with no pixels";
      if (f.format() != cvc::image::pixel_format::RGBA || f.type() != cvc::image::data_type::u8)
        return "its decoder sent a picture that is not RGBA8";
      if (std::max(f.width(), f.height()) > side)
        return "its decoder sent a picture " + std::to_string(f.width()) + " x " +
               std::to_string(f.height()) + ", past the " + std::to_string(side) +
               " px a side it was asked for";
      if (static_cast<std::size_t>(f.width()) * static_cast<std::size_t>(f.height()) >
          ask.decode.max_pixels)
        return "its decoder sent a picture of " +
               std::to_string(static_cast<std::size_t>(f.width()) * f.height()) +
               " pixels, past the " + std::to_string(ask.decode.max_pixels) + " it may have";
    }
    return std::string();
  }

  // A decoded picture (`img`, its `frames` and `delays` when animated) kept for its base, and
  // fitted for `v` and every other box waiting on it; `img` empty, the failure `why` for all of
  // them. `decoded`: bytes came to decode (a decode is counted). `box`, when given, is `img`
  // downscaled for `v`'s box (the page's, page_decode): a box of a width and a height it has the
  // pixels for is fitted from it, the same raster from fewer pixels. Off the frame.
  static void publish(const std::shared_ptr<Shared> &s, const std::shared_ptr<Base> &b,
                      const std::shared_ptr<Variant> &v, cvc::image img,
                      std::vector<cvc::image> frames, std::vector<int> delays, std::string why,
                      bool decoded, const cvc::image &box = cvc::image()) {
    // The other boxes already waiting on this picture are fitted here too, so they need no
    // frame to start them (ari snapshot settles without drawing).
    // A failure reaches every box waiting on this picture at once, for the same reason.
    std::vector<std::shared_ptr<Variant>> waiting{v};
    {
      std::lock_guard<std::mutex> lock(s->mu);
      if (decoded)
        ++s->counts.decodes;
      for (const auto &kv : s->variants) {
        Variant &w = *kv.second;
        if (kv.second != v && w.status == LoadStatus::Loading && !w.preparing &&
            s->bases.count(w.base_key) && s->bases.at(w.base_key) == b)
          waiting.push_back(kv.second);
      }
      if (img.empty()) {
        b->status = LoadStatus::Failed;
        b->error = why.empty() ? std::string("could not load the image") : why;
        b->failed_at = now_seconds();
        for (const auto &w : waiting) {
          w->preparing = false;
          w->status = LoadStatus::Failed;
          w->error = b->error;
          w->failed_at = b->failed_at;
        }
        return;
      }
      b->status = LoadStatus::Ready;
      b->decoded = img;
      b->frames = frames;
      b->delays = delays;
      for (const auto &w : waiting)
        w->preparing = true;
    }
    for (const auto &w : waiting) {
      const ImageRequest &r = w->req;
      const double k = fit_scale(img.width(), img.height(), r.w, r.h, r.fit, r.scale);
      // (Not `small`: Windows' rpcndr.h defines it.)
      const bool from_box = !box.empty() && frames.empty() && r.h > 0 &&
                            box.width() >= std::ceil(img.width() * k) + 1 &&
                            box.height() >= std::ceil(img.height() * k) + 1;
      fit_into(s, w, from_box ? box : img, frames, delays);
    }
  }

  // Under sh->mu: mark both busy; the caller starts the fetch outside the lock.
  void start_base(const std::shared_ptr<Base> &b, const std::shared_ptr<Variant> &v) {
    std::shared_ptr<Shared> s = sh;
    const Limits lim = limits;
    FetchDone done = [s, b, v, lim, routed = v->routed](FetchResult fr) {
      decode_into(s, b, v, std::move(fr), lim, routed);
    };
    if (sandbox_refuses(app, v->req.scope, v->req.uri, base_dir, done, /*notify=*/true))
      return;
    if (fetcher) {
      fetcher(v->req.uri, v->req.auth, std::move(done));
      return;
    }
    const std::string uri = v->req.uri, auth = v->req.auth, dir = base_dir, scope = v->req.scope;
    const bool user_link = v->req.user_link;
    // A browser build without threads starts the request, and the frame loop goes on while it is
    // out. The browser hands the reply over between frames, and its decode starts in the page, or
    // waits for a step of its own (decode_into), so replies that come together never decode all
    // in one stall.
    // The work runs on the app's background pool, which the app stops before it goes.
    cvc::app *const a = &app;
    if (!kThreaded && start_fetch(*a, uri, auth, dir, scope, done, user_link))
      return;
    run([a, uri, auth, dir, scope, user_link, done = std::move(done)] {
      done(fetch_bytes(*a, uri, auth, dir, scope, user_link));
    });
  }

  void start_variant(const std::shared_ptr<Variant> &v, const cvc::image &decoded,
                     const std::vector<cvc::image> &frames, const std::vector<int> &delays) {
    std::shared_ptr<Shared> s = sh;
    run([s, v, decoded, frames, delays] { fit_into(s, v, decoded, frames, delays); });
  }

  // Drop pictures no widget asked for lately, and the least recently drawn beyond the byte cap,
  // but never one drawn in the last keep_seconds: a screen that shows more than the cap keeps it
  // all, where dropping its least recent picture loaded it again on the next frame, and dropped
  // another, every sweep (a feed in a large window, 2026-12-06). Under sh->mu.
  void sweep(double now) {
    std::size_t total = 0;
    for (auto it = sh->lru.begin(); it != sh->lru.end();) {
      const auto vi = sh->variants.find(*it);
      if (vi == sh->variants.end()) {
        it = sh->lru.erase(it);
        continue;
      }
      Variant &v = *vi->second;
      // A box that was only ever stood in for, no longer asked for: nothing of it was published.
      if (v.held && now - v.last_used > limits.keep_seconds) {
        sh->variants.erase(vi);
        it = sh->lru.erase(it);
        continue;
      }
      const bool busy = v.preparing;
      const std::size_t size =
          size_of(v.image, v.animation ? v.animation->frames : std::vector<cvc::image>{});
      const double age = now - v.last_used;
      const bool idle = age > limits.idle_seconds;
      const bool over = total + size > limits.max_bytes && age > limits.keep_seconds;
      if (!busy && (idle || over)) {
        ++(idle ? sh->counts.dropped_idle : sh->counts.dropped_cap);
        sh->dropped.push_back(v.name);
        if (const auto si = sh->shown.find(shown_key(v));
            si != sh->shown.end() && si->second.lock() == vi->second)
          sh->shown.erase(si);
        sh->variants.erase(vi);
        it = sh->lru.erase(it);
        continue;
      }
      total += size;
      ++it;
    }
    // The decoded pictures (the big ones: up to max_image_px). One no raster uses any more goes;
    // the rest stay within max_base_bytes, the most recently fitted from first. One whose fetch
    // is out stays.
    std::set<std::string> used;
    for (const auto &kv : sh->variants)
      used.insert(kv.second->base_key);
    std::vector<std::pair<double, std::string>> ready; // (fitted_at, key)
    for (auto it = sh->bases.begin(); it != sh->bases.end();) {
      const Base &b = *it->second;
      if (b.status == LoadStatus::Loading && b.started) {
        ++it;
        continue;
      }
      if (!used.count(it->first)) {
        it = sh->bases.erase(it);
        continue;
      }
      if (b.status == LoadStatus::Ready)
        ready.emplace_back(b.fitted_at, it->first);
      ++it;
    }
    std::sort(ready.begin(), ready.end(), std::greater<>());
    std::size_t base_total = 0;
    for (const auto &[at, key] : ready) {
      const Base &b = *sh->bases.at(key);
      const std::size_t size = size_of(b.decoded, b.frames);
      if (base_total + size > limits.max_base_bytes) {
        ++sh->counts.dropped_bases;
        sh->bases.erase(key);
        continue;
      }
      base_total += size;
    }
  }
};

ImageCache::ImageCache(cvc::app &app) : m_(new Impl(app)) {}

ImageCache::~ImageCache() = default;

void ImageCache::set_base(std::string dir) { m_->base_dir = std::move(dir); }
void ImageCache::set_fetcher(Fetcher f) { m_->fetcher = std::move(f); }

void ImageCache::fetch(const std::string &uri, const std::string &auth, const std::string &scope,
                       FetchDone done) {
  if (sandbox_refuses(m_->app, scope, uri, m_->base_dir, done, /*notify=*/true))
    return;
  if (m_->fetcher) {
    m_->fetcher(uri, auth, std::move(done));
    return;
  }
  cvc::app *const a = &m_->app;
  const std::string dir = m_->base_dir;
  if (!kThreaded && start_fetch(*a, uri, auth, dir, scope, done))
    return;
  m_->run([a, uri, auth, dir, scope, done = std::move(done)] {
    done(fetch_bytes(*a, uri, auth, dir, scope));
  });
}
void ImageCache::set_limits(const Limits &limits) { m_->limits = limits; }

void ImageCache::set_decode_route(const std::string &scope, PictureRoute route) {
  std::lock_guard<std::mutex> lock(m_->sh->routes_mu);
  if (route)
    m_->sh->routes[scope] = std::move(route);
  else
    m_->sh->routes.erase(scope);
}

void ImageCache::set_apart_route(PictureRoute route) {
  set_decode_route(Impl::kApartRoute, std::move(route));
}

std::size_t ImageCache::routed_bytes(const std::string &scope) const {
  if (scope.empty())
    return 0;
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  std::size_t n = 0;
  for (const auto &kv : m_->sh->bases)
    if (kv.second->routed == scope)
      n += Impl::size_of(kv.second->decoded, kv.second->frames);
  for (const auto &kv : m_->sh->variants)
    if (kv.second->routed == scope)
      n += Impl::size_of(kv.second->image, kv.second->animation ? kv.second->animation->frames
                                                                : std::vector<cvc::image>{});
  return n;
}
const ImageCache::Limits &ImageCache::limits() const { return m_->limits; }

void ImageCache::pump() {
  std::function<void()> step;
  {
    std::lock_guard<std::mutex> lock(m_->sh->mu);
    if (m_->sh->steps.empty())
      return;
    step = std::move(m_->sh->steps.front());
    m_->sh->steps.pop_front();
  }
  step();
}

ImageView ImageCache::image(const ImageRequest &req) {
  Impl &m = *m_;
  const double wall = now_seconds();
  if (m.last_request >= 0.0)
    m.clock += std::min(std::max(0.0, wall - m.last_request), Impl::kMaxStep);
  m.last_request = wall;
  const double now = m.clock; // drawing time (Impl::clock)
  const std::string routed = m.routed_of(req); // SH17d decoded by its route
  const std::string owner = m.owner_of(req, routed);
  const std::string vkey = Impl::variant_key(req, owner);
  const std::string bkey = Impl::base_key(req, owner);
  std::shared_ptr<Impl::Variant> v;
  std::shared_ptr<Impl::Base> b;
  bool start_b = false;
  cvc::image decoded;
  std::vector<cvc::image> frames;
  std::vector<int> delays;
  bool start_v = false;
  ImageView view;
  {
    std::lock_guard<std::mutex> lock(m.sh->mu);
    ++m.sh->counts.requests;
    auto &slot = m.sh->variants[vkey];
    if (!slot) {
      slot = std::make_shared<Impl::Variant>();
      slot->base_key = bkey;
      slot->req = req;
      slot->name = "media:" + hex64(fnv1a(vkey));
      slot->first_asked = now;
      slot->routed = routed;
      m.sh->lru.push_front(vkey);
      slot->lru_at = m.sh->lru.begin();
    } else if (slot->lru_at != m.sh->lru.begin()) {
      m.sh->lru.splice(m.sh->lru.begin(), m.sh->lru, slot->lru_at); // most recently drawn first
    }
    v = slot;
    v->last_used = now;
    auto &bslot = m.sh->bases[bkey];
    if (!bslot) {
      bslot = std::make_shared<Impl::Base>();
      bslot->routed = routed;
    }
    b = bslot;
    // A failure is asked again after retry_seconds, of the wall (the jobs stamp failed_at with it).
    if (v->status == LoadStatus::Failed && wall - v->failed_at > m.limits.retry_seconds) {
      v->status = LoadStatus::Loading;
      v->error.clear();
      if (b->status == LoadStatus::Failed) {
        *b = Impl::Base{};
        b->routed = routed;
      }
    }
    // A new box of a picture another box of it shows (a view laid out at other widths for its
    // first frame back; a window resized past a 64 px step): that box's raster stands in, scaled,
    // while this one loads, and this one starts only once it has been asked for settle_seconds.
    // A box asked for once costs no fetch, decode or fit, where going back to a feed fetched and
    // decoded every picture again for a frame laid out without its scroll bar (2026-12-06).
    std::shared_ptr<Impl::Variant> stand_in;
    if (v->status == LoadStatus::Loading)
      stand_in = m.stand_in_for(*v);
    v->held = stand_in && !v->preparing && now - v->first_asked < m.limits.settle_seconds;
    if (stand_in)
      stand_in->last_used = now;
    if (!v->held && v->status == LoadStatus::Loading && !v->preparing) {
      if (!b->started) {
        start_b = true;
        b->started = true;
        b->fitted_at = now;
        v->preparing = true;
        ++m.sh->counts.fetches;
      } else if (b->status == LoadStatus::Failed) {
        v->status = LoadStatus::Failed;
        v->error = b->error;
        v->failed_at = b->failed_at;
      } else if (b->status == LoadStatus::Ready) {
        start_v = true;
        v->preparing = true;
        b->fitted_at = now;
        decoded = b->decoded;
        frames = b->frames;
        delays = b->delays;
      }
    }
    // After this request touched its picture, so the sweep never drops what is being drawn.
    if (now - m.last_sweep >= m.limits.sweep_seconds) {
      m.last_sweep = now;
      m.sweep(now);
    }
    const Impl::Variant &shown = stand_in ? *stand_in : *v;
    view.status = shown.status;
    view.name = shown.name;
    view.image = shown.image;
    view.animation = shown.animation;
    view.gen = shown.gen;
    view.error = shown.error;
    view.stand_in = stand_in != nullptr;
  }
  // Outside the lock: a fetcher may answer at once, and its answer takes the lock.
  if (start_b)
    m.start_base(b, v);
  if (start_v)
    m.start_variant(v, decoded, frames, delays);
  return view;
}

ImageView ImageCache::peek(const ImageRequest &req) const {
  const Impl &m = *m_;
  const std::string vkey = Impl::variant_key(req, m.owner_of(req));
  ImageView view;
  std::lock_guard<std::mutex> lock(m.sh->mu);
  const auto it = m.sh->variants.find(vkey);
  if (it == m.sh->variants.end())
    return view;
  const Impl::Variant &v = *it->second;
  // As image() shows it: another box's raster stands in while this one loads.
  const std::shared_ptr<Impl::Variant> stand_in =
      v.status == LoadStatus::Loading ? m.stand_in_for(v) : nullptr;
  const Impl::Variant &shown = stand_in ? *stand_in : v;
  view.status = shown.status;
  view.name = shown.name;
  view.image = shown.image;
  view.animation = shown.animation;
  view.gen = shown.gen;
  view.error = shown.error;
  view.stand_in = stand_in != nullptr;
  return view;
}

std::vector<std::string> ImageCache::take_dropped() {
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  std::vector<std::string> out;
  out.swap(m_->sh->dropped);
  return out;
}

std::size_t Animation::frame_at(double seconds) const {
  if (frames.size() < 2 || total_ms <= 0)
    return 0;
  long t = static_cast<long>(std::fmod(std::max(0.0, seconds) * 1000.0, double(total_ms)));
  for (std::size_t i = 0; i < delays_ms.size(); ++i) {
    if (t < delays_ms[i])
      return i;
    t -= delays_ms[i];
  }
  return frames.size() - 1;
}

bool ImageCache::busy() const {
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  if (!m_->sh->steps.empty())
    return true;
  for (const auto &kv : m_->sh->variants)
    if (kv.second->status == LoadStatus::Loading && !kv.second->held)
      return true;
  return false;
}

std::size_t ImageCache::entries() const {
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  return m_->sh->variants.size();
}

std::size_t ImageCache::bytes() const {
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  std::size_t total = 0;
  for (const auto &kv : m_->sh->variants)
    total += kv.second->image.size_bytes();
  for (const auto &kv : m_->sh->bases)
    total += kv.second->decoded.size_bytes();
  return total;
}

ImageCache::Stats ImageCache::stats() const {
  std::lock_guard<std::mutex> lock(m_->sh->mu);
  Stats out = m_->sh->counts;
  out.entries = m_->sh->variants.size();
  for (const auto &kv : m_->sh->variants) {
    const Impl::Variant &v = *kv.second;
    out.bytes +=
        Impl::size_of(v.image, v.animation ? v.animation->frames : std::vector<cvc::image>{});
  }
  for (const auto &kv : m_->sh->bases)
    if (kv.second->status == LoadStatus::Ready) {
      ++out.bases;
      out.base_bytes += Impl::size_of(kv.second->decoded, kv.second->frames);
    }
  return out;
}

} // namespace media
} // namespace ariadne
} // namespace cvc

#ifdef CVC_MEDIA_PAGE_DECODE
// The page calls here when a picture it was handed a `ctx` for (cvc_image_decode_start) is decoded:
// where to write its w x h RGBA pixels (`which` 0), or its box's copy (1); null when that is not a
// size it was asked for.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned char *cvc_image_pixels(void *ctx, int which, int w,
                                                                int h) {
  return static_cast<cvc::ariadne::media::PageDecode *>(ctx)->pixels(which, w, h);
}

// Then once, decoded or not: `ctx` goes with this call.
extern "C" EMSCRIPTEN_KEEPALIVE void cvc_image_settled(void *ctx, int ok) {
  std::unique_ptr<cvc::ariadne::media::PageDecode> d(
      static_cast<cvc::ariadne::media::PageDecode *>(ctx));
  d->settled(ok != 0);
}
#endif
