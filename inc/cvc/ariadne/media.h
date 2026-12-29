#ifndef CVC_ARIADNE_MEDIA_H
#define CVC_ARIADNE_MEDIA_H

// Ariadne media (docs/ARIADNE.md §5.11; design: docs/roadmap/ARIADNE_MEDIA.md) — pictures a
// document names by URI. An `image:` widget whose src (or bound value) is an http(s), file, cvc or
// state URI asks the Runtime's ImageCache for it each frame. The cache answers at once: loading,
// ready (a raster already fitted to the widget's box) or failed. The fetch, the decode, the
// downscale and the fit run off the frame (the app's background pool; in a browser build without
// threads, a step per Runtime::drain), and the frame thread only publishes the finished raster with
// Backend::set_image and draws it. So every backend that draws a published image draws these:
// ImGui, FTXUI and tvision (Kitty, Sixel, iTerm or half-blocks).
//
// http(s) goes through the host's network (net_host.h): its allowlist, and with `auth: NAME` its
// credential NAME, put in as the request is sent, on the terms the http verbs keep (§10.3). The
// token never reaches state, a cache key, an error or a published name. A picture without `auth:`
// goes through the app's HTTP cache (uri_http_cache.h) when it has one, so the encoded bytes of a
// picture dropped from this cache are not fetched again while they are fresh; one with `auth:`
// never does.

#include <cstddef>
#include <cvc/ariadne/widget.h>
#include <cvc/image/image.h>
#include <cvc/image/image_decode.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
namespace media {

// How an image fills its box (the widget's `size: [w, h]`), and the box's shape: `circle` makes
// everything outside the inscribed circle transparent (avatars). widget.h's enums.
using Fit = ImageFit;
using Shape = ImageShape;

// "contain" | "cover" | "fill" -> `out`; false (and `out` untouched) for anything else.
bool parse_fit(const std::string &s, Fit &out);
// "rect" | "circle" -> `out`; false for anything else.
bool parse_shape(const std::string &s, Shape &out);

// Whether an image: reference names a URI the cache loads (http://, https://, file://, cvc://,
// state://) rather than an image the host published by name.
bool is_uri(const std::string &ref);

// Whether a URI names a video by its extension (.mp4, .webm, .mov, .m4v; a query or fragment after
// it is fine), as web clients decide an avatar or a banner is one: an image: or a background: with
// such a URI plays it as a decorative video (§5.13).
bool is_video_uri(const std::string &ref);

// The decoded image `src` as a raster with the box's aspect (`box_w` x `box_h` px, as `fit` and
// `shape` say), `scale` times the box's size (the display's pixels per px, raster_scale; at least
// 1) but no larger than the source's pixels allow. `box_h` <= 0: the image's own aspect at width
// `box_w` (`fit` unused). RGBA u8. Pure; an empty `src` or box gives an empty image.
cvc::image fit_image(const cvc::image &src, int box_w, int box_h, Fit fit, Shape shape,
                     double scale = 2.0);
// The most fit_image scales a `src_w` x `src_h` picture by, on either axis, for that box (1 when it
// is not downscaled): the picture downscaled by this much first fits to the same raster, from
// fewer pixels. A browser build has its pictures for a box decoded at that size too.
double fit_scale(int src_w, int src_h, int box_w, int box_h, Fit fit, double scale = 2.0);

// The scale a picture is fitted at for a display that draws a px across `display_scale` of its
// pixels (Backend::display_scale): in quarter steps, rounded up, within [1, 2] (a phone's 3x is
// fitted at 2). Not a number: 1.
double raster_scale(double display_scale);

// What an image widget shows while its picture loads (`failed` false) or after it failed (true):
// a flat neutral raster with the box's aspect (a disc for Shape::Circle), so the layout does not
// move when the picture arrives. `box_h` <= 0 is 16:9 (1:1 for a circle). Small: the backends
// scale it up.
cvc::image placeholder_image(int box_w, int box_h, Shape shape, bool failed);

// The box a widget's placeholder and fitted raster share, in px: `box_h` <= 0 keeps the width and
// takes 16:9 (1:1 for a circle) until the picture's own aspect is known.
int placeholder_height(int box_w, int box_h, Shape shape);

enum class LoadStatus { Loading, Ready, Failed };
const char *status_name(LoadStatus s); // "loading" | "ready" | "failed"

struct ImageRequest {
  std::string uri;
  std::string auth; // a credential NAME (never a token); "" = none
  int w = 256;      // the box, px
  int h = 0;        // <= 0: the image's own aspect at width w
  Fit fit = Fit::Contain;
  Shape shape = Shape::Rect;
  // The raster is `scale` times the box (fit_image), the display's pixels per px (raster_scale).
  // Part of the box: a window moved to a screen of another scale fits its pictures again. image:
  // sets it; a button's icon, an emoji and a backdrop keep 2.
  double scale = 2.0;
  // The scope of the widget that shows it (the Runtime's prefix there): an http(s) picture is
  // fetched as that scope's principal (net_host_access(app, scope); docs/roadmap/ARIADNE_SHELL.md
  // 4.12), on its allowlist and with its credential, and is not shared with another principal's
  // widget. "" = the launcher's.
  std::string scope;
  // docs/roadmap/ARIADNE_SHELL.md 4.14: a link the user typed (the shell's main window): an http(s)
  // picture fetched past the allowlists, with no credential (net_host.h net_user_link_access),
  // and never shared with a widget's fetch of the same URI. As any other where the host's policy
  // keeps the user's links to its allowlist, or the network is off.
  bool user_link = false;
  // SH17d-4b (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) a picture another document names, shown
  // before that document runs anywhere (an application's meta.icons in the Launcher and the Apps
  // menu): decoded by the cache's apart route (ImageCache::set_apart_route) when it has one, never
  // here, and kept apart from the same picture decoded here. Fetched as `scope`'s principal, as
  // any other. A scope's route (set_decode_route) still comes first; with neither, decoded here.
  bool decode_apart = false;
};

// An animated picture's frames, fitted to the widget's box like ImageView::image (its first).
struct Animation {
  std::vector<cvc::image> frames;
  std::vector<int> delays_ms;
  int total_ms = 0;
  // The frame showing `seconds` into a loop that started at 0.
  std::size_t frame_at(double seconds) const;
};

struct ImageView {
  LoadStatus status = LoadStatus::Loading;
  // The name the raster is published under (Backend::set_image): stable for the request, a hash
  // of the URI, the credential's name and the box, so it holds no token.
  std::string name;
  cvc::image image;  // the fitted raster when Ready
  long gen = 0;      // bumped each time `image` changes (publish again when it moves)
  std::string error; // why it failed (Failed); never holds a token
  // An animated GIF or WebP's frames (more than one), when Ready; null for a still picture.
  std::shared_ptr<const Animation> animation;
  // The raster (and name) is another box's of the same picture, shown Ready while this box loads
  // (ImageCache::Limits::settle_seconds).
  bool stand_in = false;
};

// What a fetch brings back: the encoded bytes, or why there are none.
struct FetchResult {
  bool ok = false;
  std::string bytes;
  std::string error;
};
using FetchDone = std::function<void(FetchResult)>;
// How the cache gets a URI's bytes. Called on the frame thread; it may call `done` at once, later
// on that thread, or on any other thread. The default (fetch_bytes) runs on the app's background
// pool.
using Fetcher =
    std::function<void(const std::string &uri, const std::string &auth, FetchDone done)>;

// The default fetch, blocking, with `app`'s network and resolver: an http(s) URI through the host's
// network when enable_net turned it on for `app` (its allowlist; with no `auth`, through the app's
// HTTP cache when it has one, http_cache_get; `auth` through its credential store, never through
// the cache, never following a redirect), else through whatever http(s) handler the host
// registered; any other URI through the resolver (uri.h), relative file:// paths against `base`.
// `auth` on anything but http(s), or with no credential store, is an error. A reply that is not 2xx
// is an error ("http 404"). An http(s) URI is fetched as `scope`'s principal (ImageRequest::scope):
// its allowlist holds first, and `auth` names one of its credentials. "" = the launcher's.
// `user_link`: the user typed it (ImageRequest::user_link): an http(s) URI goes past the
// allowlists, with no credential, where net_user_link_access gives an access.
FetchResult fetch_bytes(cvc::app &app, const std::string &uri, const std::string &auth,
                        const std::string &base = std::string(),
                        const std::string &scope = std::string(), bool user_link = false);

// What the cache decodes a picture's bytes to (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6): its long
// side at most `max_px` (0: as it is), within the decoder's caps.
struct PictureAsk {
  int max_px = 2048;
  image_decode_limits decode;
};
// A decoded picture: its frames (one for a still picture), each downscaled to the long side, and an
// animation's delays (one per frame, only when there is more than one); or why there is none.
struct PictureDecoded {
  std::vector<cvc::image> frames;
  std::vector<int> delays_ms;
  std::string error;
};
// `size` bytes at `data` decoded as the cache decodes them (decode_image_animation, each frame
// downscaled with a box filter): here, and in a sandbox process for a mount's pictures. Never
// throws.
PictureDecoded decode_picture(const void *data, std::size_t size, const PictureAsk &ask);
// SH17d a picture's bytes decoded elsewhere (a sandboxed mount's process, sandbox_readers.h), off
// the frame; it may block. Its answer is checked as a decode's would be (the long side, the caps,
// the frames and their delays) before the cache keeps it.
using PictureRoute =
    std::function<PictureDecoded(std::shared_ptr<const std::string> bytes, const PictureAsk &ask)>;

// docs/roadmap/ARIADNE_SHELL_SH18b.md 8: the hub's media relay, for a link the user typed that a
// browser page cannot read itself (a server that sends no CORS headers). The host's policy names
// it (`media-relay URL NAME`, cvc/net/net_policy.h). It is used only where the transport keeps the
// browser's same-origin rule (cvc::net::http_keeps_same_origin_rule: the page's fetch), with the
// network on and the user's links free to leave the allowlist (net_user_link_access); natively a
// link goes straight to its server. fetch_bytes, the cache's fetches and make_player
// (media_player.h) use it for a user's link (`user_link`):
//   - a signed-in user's link (a token for NAME) to an origin the launcher's allowlist does not
//     name (the page's own is on it) goes through the relay (relay_takes);
//   - any other link that fails with no status, as a reply without CORS headers does, is tried
//     once more through it (relay_retries): a guest's then fails saying to sign in, and a server
//     that sends CORS headers is read by a guest as it is.
// Through the relay: POST URL + "ticket" with {"url": LINK} and credential NAME's bearer token,
// never following a redirect; its answer {"src": "/media/fetch/..."} is a link on the relay's own
// origin that needs no header (a <video> element can load it); then that link is loaded with no
// credential, not through the HTTP cache. A refusal's words are the hub's (`detail`), with its
// status. With no token for NAME the hub is not asked: "sign in" says why.
bool relay_takes(cvc::app &app, const std::string &uri);
bool relay_retries(cvc::app &app, const std::string &uri);
// The relay's ticket for `link`: `src`, the link that loads it, or `error`, in words.
struct RelayTicket {
  bool ok = false;
  std::string src;
  std::string error;
};
RelayTicket relay_ticket(cvc::app &app, const std::string &link);
// relay_ticket without blocking where `app`'s transport starts requests (a browser build without
// threads): `done` gets the ticket later, from the browser's event loop. Elsewhere it is
// relay_ticket, and `done` is called before this returns.
void relay_ticket_start(cvc::app &app, const std::string &link,
                        std::function<void(RelayTicket)> done);
// `link`'s bytes through the relay: its ticket, then what the ticket's link loads.
FetchResult relay_fetch(cvc::app &app, const std::string &link);

// The Runtime's cache of pictures by URI. Frame-thread API; its jobs run on the app's background
// pool (or, in a build without threads, a step per pump()).
class ImageCache {
public:
  // The times are drawing time (a page that draws nothing ages nothing), the failure's retry
  // excepted.
  struct Limits {
    int max_image_px = 2048;                     // a decoded image's long side, after downscaling
    std::size_t max_bytes = 64u * 1024u * 1024u; // fitted rasters kept, LRU beyond it
    // Decoded pictures (up to max_image_px) kept to fit another box from (a window resized, the
    // viewer's larger box), the least recently fitted from beyond it. A fitted raster outlives its
    // decoded picture: a box asked for again after that is fetched and decoded again.
    std::size_t max_base_bytes = 64u * 1024u * 1024u;
    // A picture no widget asked for this long is dropped. Five minutes: a view another one covers
    // (a feed under the picture viewer) keeps its pictures, within max_bytes.
    double idle_seconds = 300.0;
    // A picture asked for this recently is never dropped for max_bytes: what the screen shows
    // stays, over the cap if it must, rather than dropped and loaded again every sweep.
    double keep_seconds = 2.0;
    // A new box of a picture another box of it already shows starts loading once it has been
    // asked for this long, and that box's raster stands in, scaled, until it is ready. A layout
    // that moves for a frame (a view's first frame back, a window resized past a step) costs no
    // fetch, decode or fit, and a resize shows no placeholder.
    double settle_seconds = 0.25;
    double retry_seconds = 30.0; // a failed picture is asked for again after it (the wall's)
    double sweep_seconds = 1.0;  // how often idle and over-cap pictures are dropped
    image_decode_limits decode;  // the decoder's size caps
  };

  // What the cache holds and has done since it was made: for tests, and for a host that shows it.
  struct Stats {
    std::size_t entries = 0;    // fitted rasters kept (each box of each URI)
    std::size_t bytes = 0;      // their size
    std::size_t bases = 0;      // decoded pictures kept
    std::size_t base_bytes = 0; // their size
    long requests = 0;          // image() calls
    long fetches = 0;           // a picture's bytes asked for (from the HTTP cache or the network)
    long decodes = 0;           // pictures decoded
    long page_decodes = 0;      // of those, the ones the page decoded (cvc-image-worker.js)
    long routed_decodes = 0;    // of those, the ones a route decoded (set_decode_route)
    long fits = 0;              // rasters fitted (each box of each picture, each time)
    long dropped_idle = 0;      // rasters dropped for idle_seconds
    long dropped_cap = 0;       // rasters dropped for max_bytes
    long dropped_bases = 0;     // decoded pictures dropped for max_base_bytes
  };

  explicit ImageCache(cvc::app &app);
  ~ImageCache();
  ImageCache(const ImageCache &) = delete;
  ImageCache &operator=(const ImageCache &) = delete;

  // What `req` shows now. Starts the load on first sight; never waits.
  ImageView image(const ImageRequest &req);
  // What image(req) would show now, without asking for it: no load starts, and the picture isn't
  // counted as drawn (its idle and keep_seconds run on). Loading for a request never asked. For a
  // widget far outside its window's view, which keeps its room at the shape the picture has (§5.11
  // lazy loading).
  ImageView peek(const ImageRequest &req) const;
  // In a build without threads, run the next waiting step (a fetch, a decode, or a fit), on this
  // thread: the Runtime calls it from drain(), between frames, never inside the walk. A fetch the
  // browser answers later queues its decode as a step, so a feed's pictures decode one a frame,
  // never several in one stall. In a browser the page decodes a still picture itself, off its
  // thread (createImageBitmap in cvc-image-worker.js, which the page serves beside its module's
  // .js), and only its fit is a step; stb decodes it when the page can't. With threads the steps
  // run on the app's background pool and this does nothing.
  void pump();

  // Relative file:// URIs resolve against `dir` (the document's directory).
  void set_base(std::string dir);
  // Replace how bytes are fetched (a test's fake, a host's own transport). Null: fetch_bytes.
  void set_fetcher(Fetcher f);
  // §5.29 the encoded bytes of `uri` under credential `auth`, fetched as this cache fetches a
  // picture (its fetcher, else fetch_bytes against its base: through the app's HTTP cache without
  // `auth`), for a Save: off the frame, on the app's background pool, or started in a browser build
  // without threads. `done` is called once, on any thread. Never kept in the cache. `scope` as
  // ImageRequest::scope.
  void fetch(const std::string &uri, const std::string &auth, const std::string &scope,
             FetchDone done);
  void set_limits(const Limits &limits);
  const Limits &limits() const;

  // SH17d (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) the pictures of `scope`, a request whose scope
  // is it or under it (the innermost route's), decoded by `route`, never here: still fetched and
  // fitted here, and kept apart from any other scope's, never shared by content. A picture whose
  // route has gone by the time it decodes fails. Null: decoded here again.
  void set_decode_route(const std::string &scope, PictureRoute route);
  // What the cache holds of the pictures `scope`'s route decoded (decoded pictures and fitted
  // rasters), in bytes: what its mount's memory counts.
  std::size_t routed_bytes(const std::string &scope) const;
  // SH17d-4b the pictures asked for with ImageRequest::decode_apart, decoded by `route` (the
  // shell's decode-only sandbox process, sandbox_readers.h SandboxDecodeOnly), never here, unless
  // their scope has a route of its own. Null: decoded here again.
  void set_apart_route(PictureRoute route);

  // The names whose rasters the cache dropped since the last call, so the caller unpublishes them
  // (Backend::drop_image).
  std::vector<std::string> take_dropped();

  // Whether a picture asked for is still loading (a host waiting for the document to settle, as
  // ari snapshot does, waits for it too).
  bool busy() const;
  std::size_t entries() const; // pictures kept (each box of each URI)
  std::size_t bytes() const;   // their decoded rasters' size
  Stats stats() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_;
};

} // namespace media
} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MEDIA_H
