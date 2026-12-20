// Ariadne — async HTTP host intrinsics for the state_exec program lanes (roadmap §13.8). See
// net_intrinsics.h. The (http-get*) verbs are gated on a compiled cvc::net backend
// (cvc::net::have_http_backend()). A credential's token lives only in C++ here: it is added to the
// request on the worker that sends it and taken out of the reply there, so no value_t (and so no
// program variable, state node or log line) ever holds one.

#include "net_sockets.h" // the net-* verbs (TCP and TLS sockets)

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/ariadne.h> // register_action_intrinsics
#include <cvc/ariadne/files.h>   // (http-upload)'s FILE: a file the user picked
#include <cvc/ariadne/net_intrinsics.h>
#include <cvc/ariadne/uri.h> // resolve() — the generic (fetch uri) async resolver
#include <cvc/core/app.h>
#include <cvc/net/browser.h>
#include <cvc/net/credentials.h>
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <cvc/net/ws_client.h>
#include <cvc/state/state.h>                 // (http-upload)'s progress path
#include <cvc/state/state_exec/async_host.h> // register_async_fn — the verbs are async functions
#include <cvc/state/state_exec/builtins.h>   // percent_encode, builtin_json_encode
#include <cvc/state/state_exec/data_job.h>   // kJsonMaxDepth — a ws-send message's nesting
#include <cvc/state/state_exec/intrinsics.h> // ictx.host and root, provider_affinity
#include <cvc/state/state_exec/types.h>      // value_t, make_dict/make_list/make_bytes
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/eventloop.h> // an upload's back-off between tries, on the page's event loop
#endif

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

namespace {

// Marshal a cvc::net::HttpResponse into the DSL reply dict. EVERY key is populated on every path
// (get-attr throws on a missing key), so an error response is a well-formed dict too. The body is
// `bytes` (opaque octets, the sanctioned home for an HTTP body — the state_exec bytes track).
se::value_t marshal_response(const cvc::net::HttpResponse &r, bool captured = false) {
  std::vector<se::value_t> headers;
  headers.reserve(r.headers.size());
  std::vector<std::pair<std::string, se::value_t>> map; // lowercased name -> value, repeats joined
  for (const std::string &h : r.headers) {
    headers.push_back(se::value_t(h));
    const std::size_t colon = h.find(':');
    if (colon == std::string::npos)
      continue;
    std::string name = h.substr(0, colon);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string value = cvc::net::response_header({h}, name);
    auto it =
        std::find_if(map.begin(), map.end(), [&](const auto &kv) { return kv.first == name; });
    if (it == map.end())
      map.emplace_back(std::move(name), se::value_t(value));
    else
      it->second = se::value_t(std::get<std::string>(it->second.v) + ", " + value);
  }
  return se::make_dict({
      {"ok", se::value_t(r.ok)},
      {"status", se::value_t(static_cast<int64_t>(r.status))},
      {"body", se::make_bytes(r.body)},
      {"url", se::value_t(r.canonical_url)},
      {"headers", se::make_list(std::move(headers))},
      {"header_map", se::make_dict(std::move(map))},
      {"content_type", se::value_t(cvc::net::response_header(r.headers, "Content-Type"))},
      {"captured", se::value_t(captured)},
      {"error", se::value_t(r.error)},
  });
}

se::value_t marshal_error(const std::string &url, const std::string &message) {
  cvc::net::HttpResponse r;
  r.ok = false;
  r.status = 0;
  r.canonical_url = url;
  r.error = message;
  return marshal_response(r);
}

// arg N as a string ("" if absent / not a string).
std::string arg_string(std::span<const se::value_t> args, std::size_t idx) {
  if (args.size() > idx)
    if (const std::string *s = std::get_if<std::string>(&args[idx].v))
      return *s;
  return std::string();
}

// Stringify a scalar option value for a header/query/form field: a string passes through, a bytes
// value as its raw octets, any other scalar via to_string (so (dict "page" 2) yields "2").
std::string field_to_string(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const se::bytes_value *b = std::get_if<se::bytes_value>(&v.v))
    return b->data;
  return se::to_string(v);
}

// One field capture_auth keeps from a reply.
struct Capture {
  std::string name;            // the credential it becomes
  std::string field = "token"; // object keys joined by '.'
  bool optional = false;       // a reply without it is no error (a refresh need not rotate it)
};

// A credential a form or header value names, (dict "credential" NAME). The option is encoded with
// `placeholder` in its place; the host puts the token there as the request is sent.
struct CredentialValue {
  std::string placeholder;
  std::string name;
  bool form = false; // percent-encoded into a form body (else raw, into a header line)
};

// The credential options of one request (net_intrinsics.h): which credentials to send, as the
// Authorization header (auth) or as form and header values, and which to keep from the reply.
// Names only; the tokens stay in the CredentialStore.
struct RequestAuth {
  std::string use;                     // auth: NAME ("" = none)
  std::vector<Capture> captures;       // capture_auth
  std::vector<CredentialValue> values; // (dict "credential" NAME) values
  bool any() const { return !use.empty() || !captures.empty() || !values.empty(); }
};

std::string credential_name(const se::value_t &v, const char *option) {
  const std::string *s = std::get_if<std::string>(&v.v);
  if (!s || !cvc::net::CredentialStore::valid_name(*s))
    throw std::runtime_error(std::string("http request '") + option +
                             "' option must name a credential (1-64 of A-Z a-z 0-9 . _ -)");
  return *s;
}

// The name a credential value, (dict "credential" NAME), names; null when `v` is not one.
const std::string *credential_value(const se::value_t &v) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || (*d)->size() != 1 || (*d)->front().first != "credential")
    return nullptr;
  const std::string *name = std::get_if<std::string>(&(*d)->front().second.v);
  if (!name || !cvc::net::CredentialStore::valid_name(*name))
    throw std::runtime_error(
        "http request: a credential value is (dict \"credential\" NAME), NAME 1-64 of A-Z a-z 0-9 "
        ". _ -");
  return name;
}

// A placeholder for credential `name` in this request: letters and digits only (so percent-encoding
// leaves it alone), and random, so no other byte of the request can be mistaken for it.
std::string placeholder(RequestAuth &auth, const std::string &name, bool form) {
  std::random_device rd;
  const auto draw = [&rd] {
    return (static_cast<unsigned long long>(rd()) << 32) ^ static_cast<unsigned long long>(rd());
  };
  char buf[40];
  const unsigned long long hi = draw(), lo = draw();
  std::snprintf(buf, sizeof buf, "CVCCREDENTIAL%016llx%016llx", hi, lo);
  auth.values.push_back({buf, name, form});
  return buf;
}

// Percent-encode an ordered dict into "k1=v1&k2=v2" (keys AND values encoded). Shared by the query
// string and the application/x-www-form-urlencoded body; dict order is preserved. A credential
// value becomes a placeholder in a form; a query refuses one (a token does not belong in a URL,
// which servers and proxies log).
std::string encode_form_pairs(const se::dict_ptr &d, RequestAuth &auth, bool form) {
  std::string out;
  for (const auto &kv : *d) {
    if (!out.empty())
      out.push_back('&');
    out += se::percent_encode(kv.first);
    out.push_back('=');
    if (const std::string *name = credential_value(kv.second)) {
      if (!form)
        throw std::runtime_error("http request: a credential may not go in the query (a URL is "
                                 "logged); send it in a form or a header");
      out += placeholder(auth, *name, true);
    } else {
      out += se::percent_encode(field_to_string(kv.second));
    }
  }
  return out;
}

// Append a query string to a URL, inserted before any '#fragment' and joined with '?' or '&'.
std::string url_with_query(std::string url, const std::string &qs) {
  if (qs.empty())
    return url;
  std::string frag;
  if (const std::size_t hash = url.find('#'); hash != std::string::npos) {
    frag = url.substr(hash);
    url.resize(hash);
  }
  url.push_back(url.find('?') == std::string::npos ? '?' : '&');
  url += qs;
  return url + frag;
}

// Collect request headers from a "headers" option: a dict ({Name value} -> "Name: value" lines,
// values stringified, a credential value as a placeholder) OR a list of verbatim "Name: value"
// strings (the escape hatch for a repeated header name or byte-exact control). Anything else
// contributes nothing.
void collect_headers(const se::value_t &v, std::vector<std::string> &out, RequestAuth &auth) {
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v)) {
    for (const auto &kv : **d) {
      const std::string *name = credential_value(kv.second);
      out.push_back(kv.first + ": " +
                    (name ? placeholder(auth, *name, false) : field_to_string(kv.second)));
    }
  } else if (const se::list_ptr *lp = std::get_if<se::list_ptr>(&v.v)) {
    for (const se::value_t &e : **lp)
      if (const std::string *h = std::get_if<std::string>(&e.v))
        out.push_back(*h);
  }
}

// Is a Content-Type header already present (case-insensitive) among the collected lines?
bool has_content_type(const std::vector<std::string> &headers) {
  constexpr std::string_view kName = "content-type:";
  for (const std::string &h : headers) {
    if (h.size() < kName.size())
      continue;
    bool match = true;
    for (std::size_t i = 0; i < kName.size(); ++i) {
      char c = h[i];
      if (c >= 'A' && c <= 'Z')
        c = static_cast<char>(c + 32);
      if (c != kName[i]) {
        match = false;
        break;
      }
    }
    if (match)
      return true;
  }
  return false;
}

Capture parse_one_capture(const se::value_t &v) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d)
    throw std::runtime_error(
        "http request 'capture_auth' option must be a dict of name, field and optional, or a "
        "list of them");
  Capture c;
  for (const auto &kv : **d) {
    if (kv.first == "name") {
      c.name = credential_name(kv.second, "capture_auth");
    } else if (kv.first == "field") {
      const std::string *f = std::get_if<std::string>(&kv.second.v);
      if (!f || f->empty())
        throw std::runtime_error("http request 'capture_auth' field must be a non-empty string");
      c.field = *f;
    } else if (kv.first == "optional") {
      const bool *b = std::get_if<bool>(&kv.second.v);
      if (!b)
        throw std::runtime_error("http request 'capture_auth' optional must be #t or #f");
      c.optional = *b;
    }
  }
  if (c.name.empty())
    throw std::runtime_error("http request 'capture_auth' option needs a name");
  return c;
}

// capture_auth: one {name field optional} dict, or a list of them (one credential each).
void parse_capture(const se::value_t &v, RequestAuth &auth) {
  if (const se::list_ptr *lp = std::get_if<se::list_ptr>(&v.v)) {
    for (const se::value_t &e : **lp)
      auth.captures.push_back(parse_one_capture(e));
    if (auth.captures.empty())
      throw std::runtime_error("http request 'capture_auth' list is empty");
  } else {
    auth.captures.push_back(parse_one_capture(v));
  }
  for (std::size_t i = 0; i < auth.captures.size(); ++i)
    for (std::size_t j = i + 1; j < auth.captures.size(); ++j)
      if (auth.captures[i].name == auth.captures[j].name)
        throw std::runtime_error("http request 'capture_auth' names credential '" +
                                 auth.captures[i].name + "' twice");
}

// Apply an options dict onto `req`: "query" (dict -> percent-encoded query string appended to the
// URL), "headers" (dict or list), "body" (string or bytes -> raw body), "form" (dict ->
// x-www-form-urlencoded body + a default Content-Type unless the caller set one), "max_bytes" (an
// int of 1 or more: a reply whose body, decoded, is longer fails, ok false; at most the host's own
// cap, HttpRequest's 64 MiB). Unknown keys are
// ignored (forward-compatible: json/timeout/... may come later); "auth", "capture_auth" and
// credential values go to `auth`. A misuse (options not a dict, a wrong value type, or both "body"
// and "form") throws a clear error; the verb runs on the scheduler thread, so this surfaces as an
// ordinary DSL evaluation error, not a hang.
void apply_http_options(cvc::net::HttpRequest &req, const se::value_t &opts, RequestAuth &auth) {
  const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&opts.v);
  if (!dp)
    throw std::runtime_error("http request options must be a dict");
  const se::value_t *query = nullptr, *headers = nullptr, *body = nullptr, *form = nullptr;
  for (const auto &kv : **dp) {
    if (kv.first == "query")
      query = &kv.second;
    else if (kv.first == "headers")
      headers = &kv.second;
    else if (kv.first == "body")
      body = &kv.second;
    else if (kv.first == "form")
      form = &kv.second;
    else if (kv.first == "auth")
      auth.use = credential_name(kv.second, "auth");
    else if (kv.first == "capture_auth")
      parse_capture(kv.second, auth);
    else if (kv.first == "max_bytes") {
      std::int64_t n = 0;
      if (const std::int64_t *i = std::get_if<std::int64_t>(&kv.second.v))
        n = *i;
      else if (const double *d = std::get_if<double>(&kv.second.v);
               d && *d == static_cast<double>(static_cast<std::int64_t>(*d)))
        n = static_cast<std::int64_t>(*d);
      else
        throw std::runtime_error("http request 'max_bytes' option must be an integer");
      if (n < 1)
        throw std::runtime_error("http request 'max_bytes' option must be 1 or more");
      req.max_bytes = std::min<std::size_t>(req.max_bytes, static_cast<std::uint64_t>(n));
    }
  }
  if (headers)
    collect_headers(*headers, req.headers, auth);
  if (query) {
    const se::dict_ptr *qd = std::get_if<se::dict_ptr>(&query->v);
    if (!qd)
      throw std::runtime_error("http request 'query' option must be a dict");
    req.url = url_with_query(std::move(req.url), encode_form_pairs(*qd, auth, false));
  }
  if (body && form)
    throw std::runtime_error("http request options: 'body' and 'form' are mutually exclusive");
  if (body) {
    if (const std::string *s = std::get_if<std::string>(&body->v))
      req.body = *s;
    else if (const se::bytes_value *b = std::get_if<se::bytes_value>(&body->v))
      req.body = b->data;
    else
      throw std::runtime_error("http request 'body' option must be a string or bytes");
  }
  if (form) {
    const se::dict_ptr *fd = std::get_if<se::dict_ptr>(&form->v);
    if (!fd)
      throw std::runtime_error("http request 'form' option must be a dict");
    req.body = encode_form_pairs(*fd, auth, true);
    if (!has_content_type(req.headers))
      req.headers.push_back("Content-Type: application/x-www-form-urlencoded");
  }
}

// Blank `secret` wherever the reply carries it.
void scrub(cvc::net::HttpResponse &r, const std::string &secret) {
  cvc::net::redact(r.body, secret);
  for (std::string &h : r.headers)
    cvc::net::redact(h, secret);
  cvc::net::redact(r.canonical_url, secret);
  cvc::net::redact(r.error, secret);
}

void wipe(std::string &secret) {
  std::fill(secret.begin(), secret.end(), '\0');
  secret.clear();
}

// What one request came back with, before it is a value_t.
struct Outcome {
  cvc::net::HttpResponse reply;
  bool captured = false;
};

Outcome reply_error(const std::string &url, const std::string &message) {
  Outcome o;
  o.reply.ok = false;
  o.reply.status = 0;
  o.reply.canonical_url = url;
  o.reply.error = message;
  return o;
}

// One request with its credentials put in (prepare), or the reply it fails with before it is made.
// `sent` holds the tokens put in, to blank any echo of them in the reply.
struct Prepared {
  cvc::net::HttpRequest req;
  std::optional<cvc::net::Origin> origin;
  std::vector<std::string> sent;
  std::string used; // the auth: token sent, for a renewal after a 401 to compare
  std::optional<Outcome> failed;
};

// The request as sent: the credentials `auth` names put in (the Authorization header, form and
// header values). Nothing is put in when the request fails here.
Prepared prepare(cvc::net::HttpRequest req, const RequestAuth &auth, const NetAccess &access) {
  Prepared p;
  if (auth.any()) {
    std::string why;
    p.origin = cvc::net::parse_origin(req.url, &why);
    if (!p.origin) {
      p.failed = reply_error(req.url, "http: " + why);
      return p;
    }
    req.follow_redirects = false; // a credential never follows a redirect to another resource
    if (access.policy && !access.policy->allows(*p.origin)) {
      p.failed = reply_error(req.url, "http: refused: " + p.origin->str() +
                                          " is not an origin this host allows");
      return p;
    }
  }
  std::vector<std::string> &sent = p.sent;
  const auto token_for = [&](const std::string &name) -> std::optional<std::string> {
    std::optional<std::string> token = access.credentials->token_for(name, *p.origin);
    if (token)
      sent.push_back(*token);
    return token;
  };
  const auto no_credential = [&](const std::string &name) {
    for (std::string &t : sent)
      wipe(t);
    sent.clear();
    for (std::string &h : req.headers)
      wipe(h);
    wipe(req.body);
    p.failed = reply_error(req.url, "http: no credential '" + name + "' for " + p.origin->str() +
                                        " (sign in first)");
  };
  if (!auth.use.empty()) {
    const std::optional<std::string> token = token_for(auth.use);
    if (!token) {
      no_credential(auth.use);
      return p;
    }
    p.used = *token;
    req.headers.push_back("Authorization: Bearer " + *token);
  }
  for (const CredentialValue &v : auth.values) {
    const std::optional<std::string> token = token_for(v.name);
    if (!token) {
      no_credential(v.name);
      return p;
    }
    if (v.form) {
      const std::string encoded = se::percent_encode(*token);
      if (encoded != *token)
        sent.push_back(encoded); // a reply may echo the form's spelling of it
      if (const std::size_t at = req.body.find(v.placeholder); at != std::string::npos)
        req.body.replace(at, v.placeholder.size(), encoded);
    } else {
      for (std::string &h : req.headers)
        if (const std::size_t at = h.find(v.placeholder); at != std::string::npos)
          h.replace(at, v.placeholder.size(), *token);
    }
  }
  p.req = std::move(req);
  return p;
}

// The reply `r` to the prepared request `p`: the request's copies of its credentials blanked, any
// echo of them in the reply too, and the ones `auth` captures taken out of it, so none reaches a
// value_t.
Outcome complete(Prepared &p, cvc::net::HttpResponse r, const RequestAuth &auth,
                 const NetAccess &access) {
  for (std::string &h : p.req.headers)
    wipe(h);
  wipe(p.req.body);
  wipe(p.used);
  for (std::string &t : p.sent) {
    scrub(r, t);
    wipe(t);
  }
  bool captured = false;
  if (!auth.captures.empty() && r.ok && r.status >= 200 && r.status < 300) {
    // Take every field first, so each token is blanked wherever the reply carries it, whichever
    // capture it belongs to, before any is kept.
    std::vector<std::pair<const Capture *, std::string>> taken;
    std::vector<std::string> problems;
    for (const Capture &c : auth.captures) {
      std::string token;
      if (cvc::net::take_json_string(r.body, c.field, token))
        taken.emplace_back(&c, std::move(token));
      else if (!c.optional)
        problems.push_back("the reply has no JSON string at '" + c.field + "'");
    }
    for (const auto &t : taken)
      scrub(r, t.second);
    captured = problems.empty();
    for (auto &[c, token] : taken) {
      std::string why;
      if (!access.credentials->capture(c->name, *p.origin, token, &why))
        captured = false;
      if (!why.empty())
        problems.push_back(c->name + ": " + why);
      wipe(token);
    }
    if (!problems.empty()) {
      std::string joined;
      for (const std::string &pr : problems)
        joined += (joined.empty() ? "" : "; ") + pr;
      r.error = "capture_auth: " + joined;
    }
  }
  return Outcome{std::move(r), captured};
}

// The renewer of the credential a request sends as auth: (an OAuth access token the host can
// refresh, cvc::net::CredentialRenewer), or null.
std::shared_ptr<cvc::net::CredentialRenewer> renewer_for(const RequestAuth &auth,
                                                         const NetAccess &access) {
  if (auth.use.empty() || !access.credentials)
    return nullptr;
  return access.credentials->renewer(auth.use);
}

// Whether `r` is a server refusing the credential, which renewing it may cure: a 401. Both paths
// (perform and StartedRequest) ask this, so they renew alike.
bool should_renew(const std::shared_ptr<cvc::net::CredentialRenewer> &renewer,
                  const cvc::net::HttpResponse &r) {
  return renewer && r.ok && r.status == 401;
}

cvc::net::HttpResponse send_prepared(cvc::app &app, const Prepared &p, const NetAccess &access) {
  return access.policy ? cvc::net::send(app, p.req, *access.policy) : cvc::net::send(app, p.req);
}

// One request, sent in place (blocking): prepare, send, complete. A credential the host can renew
// is renewed first when it is about to expire, and once more after a 401, and the request sent
// again. The request's `cancelled` stops the renewals' refreshes too.
Outcome perform(cvc::app &app, cvc::net::HttpRequest req, const RequestAuth &auth,
                const NetAccess &access) {
  const std::shared_ptr<cvc::net::CredentialRenewer> renewer = renewer_for(auth, access);
  if (renewer && renewer->expiring())
    renewer->renew(std::string(), req.cancelled); // a failure leaves the old token, which may do
  Prepared p = prepare(req, auth, access);
  if (p.failed)
    return std::move(*p.failed);
  cvc::net::HttpResponse r = send_prepared(app, p, access);
  if (should_renew(renewer, r) && renewer->renew(p.used, req.cancelled).empty()) {
    complete(p, std::move(r), auth, access); // the refused try's copies are blanked
    p = prepare(std::move(req), auth, access);
    if (p.failed)
      return std::move(*p.failed);
    r = send_prepared(app, p, access);
  }
  return complete(p, std::move(r), auth, access);
}

// The kernel of a fully-built request: it runs on the app's background task pool (OFF the
// scheduler thread) and returns the marshalled response dict. A failure to send is a reply with
// ok #f too, as the verbs document: only an HTTP reply's own failure is data, but these verbs have
// always described a failed send that way, and a program checks `ok` either way. A cancelled call
// (its process killed, its host shut down) aborts the transfer in flight, a credential's renewal
// included, so a teardown that waits for its host's kernels (an isolated document's group's) waits
// about a second, not for the server.
se::async_kernel http_kernel(cvc::app &app, cvc::net::HttpRequest req, RequestAuth auth,
                             NetAccess access) {
  // The kernel runs on the app's background pool, which the app stops before it goes.
  return [&app, req = std::move(req), auth = std::move(auth),
          access = std::move(access)](se::async_call &call) -> se::value_t {
    try {
      cvc::net::HttpRequest sent = req;
      sent.cancelled = [&call] { return call.cancel_requested(); };
      const Outcome out = perform(app, std::move(sent), auth, access);
      return marshal_response(out.reply, out.captured);
    } catch (const std::exception &e) {
      return marshal_error(req.url, std::string("http: ") + e.what());
    } catch (...) {
      return marshal_error(req.url, "http: unknown error");
    }
  };
}

// Settle a started call with its reply and post it, unless the call was cancelled first. The post
// goes through the host's finisher, never the host: a transport may answer on a thread of its own
// just as the host is destroyed (an isolated document's group's goes with its Runtime), and the
// finisher posts only while the host has not begun to shut down, under the host's lock.
void settle_started(const se::async_host::finisher &host,
                    const std::shared_ptr<se::async_call> &call, se::value_t value) {
  if (!call->cancel_requested() && call->settle(std::move(value), nullptr))
    host.finish(call);
}

// A request started rather than sent (http_work below), on the browser's one thread. A credential
// the host can renew is renewed as perform() renews it, without blocking
// (CredentialRenewer::renew_async): before the request goes when the token is about to expire, and
// once after a 401, then the request is started again. A cancel aborts whichever transfer is out.
struct StartedRequest : std::enable_shared_from_this<StartedRequest> {
  cvc::app *app = nullptr; // whose client starts it (the call is cancelled before the app goes)
  cvc::net::HttpRequest req;
  RequestAuth auth;
  NetAccess access;
  se::async_host::finisher host; // what finishes the call on its host, safely after the host
  std::shared_ptr<se::async_call> call;
  std::shared_ptr<cvc::net::CredentialRenewer> renewer;
  std::shared_ptr<cvc::net::HttpTransfer> transfer; // the one out, for a cancel to abort
  // Where the outcome goes instead of the call's reply: the next step of a request made of several
  // (an upload's chunks, http_upload_work). Null: settle the call with it.
  std::function<void(Outcome)> on_outcome;

  void deliver(Outcome out) {
    if (on_outcome)
      on_outcome(std::move(out));
    else
      settle_started(host, call, marshal_response(out.reply, out.captured));
  }

  void begin() {
    if (renewer && renewer->expiring()) {
      std::shared_ptr<StartedRequest> self = shared_from_this();
      renewer->renew_async(std::string(), [self](std::string) { self->go(false); });
      return;
    }
    go(false);
  }

  // Prepare and start the request; `retried`: the second try, after a 401 and a renewal.
  void go(bool retried) {
    if (call->cancel_requested())
      return;
    auto p = std::make_shared<Prepared>(prepare(req, auth, access));
    if (p->failed) {
      deliver(std::move(*p->failed));
      return;
    }
    std::shared_ptr<StartedRequest> self = shared_from_this();
    transfer =
        cvc::net::start(*app, p->req, access.policy, [self, p, retried](cvc::net::HttpResponse r) {
          self->transfer.reset(); // done with: the transfer let go of this callback
          if (!retried && should_renew(self->renewer, r)) {
            auto refused = std::make_shared<cvc::net::HttpResponse>(std::move(r));
            auto used = std::make_shared<std::string>(p->used);
            self->renewer->renew_async(*used, [self, p, refused, used](std::string why) {
              wipe(*used);
              if (why.empty()) {
                complete(*p, std::move(*refused), self->auth, self->access); // blank the copies
                self->go(true);
              } else {
                self->finish(*p, std::move(*refused));
              }
            });
            return;
          }
          self->finish(*p, std::move(r));
        });
  }

  void finish(Prepared &p, cvc::net::HttpResponse r) {
    const std::string url = p.req.url;
    Outcome out;
    try {
      out = complete(p, std::move(r), auth, access);
    } catch (const std::exception &e) {
      out = reply_error(url, std::string("http: ") + e.what());
    } catch (...) {
      out = reply_error(url, "http: unknown error");
    }
    deliver(std::move(out));
  }
};

// The same request started rather than sent (L4): where the transport starts requests without
// blocking (the browser's fetch in a build without threads, cvc::net::http_starts_async), the
// calling program parks on it and the frame loop goes on; the browser's event loop delivers the
// reply, which is completed and marshalled there and posted to the scheduler. A killed or timed-out
// call aborts the fetch. Elsewhere the kernel runs as before.
se::async_work http_work(cvc::app &app, cvc::net::HttpRequest req, RequestAuth auth,
                         NetAccess access, se::async_host &host) {
  se::async_work work;
  const bool starts = cvc::net::http_starts_async(app);
  work.kernel = http_kernel(app, starts ? req : std::move(req), auth, access);
  if (!starts)
    return work;
  work.start = [&app, req = std::move(req), auth = std::move(auth), access = std::move(access),
                fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
    auto s = std::make_shared<StartedRequest>();
    s->app = &app;
    s->req = req;
    s->auth = auth;
    s->access = access;
    s->host = fin;
    s->call = call;
    s->renewer = renewer_for(auth, access);
    call->on_cancel([weak = std::weak_ptr<StartedRequest>(s)] {
      if (std::shared_ptr<StartedRequest> t = weak.lock())
        if (std::shared_ptr<cvc::net::HttpTransfer> transfer = t->transfer)
          transfer->abort();
    });
    s->begin();
  };
  return work;
}

bool is_live(const NetAccess &access) { return !access.live || access.live->load(); }

// Checks made where the verb is called (the scheduler thread), so a misuse is an ordinary DSL
// error: the network turned off, or a credential option the host cannot honour.
void check_request(const char *verb, const cvc::net::HttpRequest &req, const RequestAuth &auth,
                   const NetAccess &access) {
  if (!is_live(access))
    throw std::runtime_error(std::string(verb) + ": the host has turned the network off");
  if (auth.any() && !access.credentials)
    throw std::runtime_error(std::string(verb) +
                             ": this host keeps no credentials, so it takes no auth, "
                             "capture_auth or credential value");
  if (!auth.use.empty())
    for (const std::string &h : req.headers)
      if (const std::size_t colon = h.find(':'); colon != std::string::npos) {
        std::string name = h.substr(0, colon);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "authorization")
          throw std::runtime_error(std::string(verb) +
                                   ": 'auth' and an Authorization header are exclusive");
      }
}

// (http-get URL [OPTS]) — a GET; OPTS is an options dict (query/headers/auth/capture_auth — see
// apply_http_options).
cvc::net::HttpRequest build_get_request(std::span<const se::value_t> args, RequestAuth &auth) {
  cvc::net::HttpRequest req;
  req.method = "GET";
  req.url = arg_string(args, 0);
  if (args.size() > 1)
    apply_http_options(req, args[1], auth);
  return req;
}

// (http-request METHOD URL [OPTS]) — any method (GET/PUT/POST/PATCH/DELETE/…). OPTS is an options
// dict: query/headers/body/form/auth/capture_auth (see apply_http_options), so a POST carries a
// body + headers, e.g. (http-request "POST" url (dict "auth" "txwtf" "form" (dict "grip" 1))).
cvc::net::HttpRequest build_method_request(std::span<const se::value_t> args, RequestAuth &auth) {
  cvc::net::HttpRequest req;
  req.method = arg_string(args, 0);
  req.url = arg_string(args, 1);
  if (args.size() > 2)
    apply_http_options(req, args[2], auth);
  return req;
}

// Marshal a resolver UriResult into the DSL reply dict (scheme-agnostic — no HTTP status/headers).
// The body is `bytes` (opaque octets), consistent with (http-get)'s body.
se::value_t marshal_uri_result(const UriResult &r) {
  return se::make_dict({
      {"ok", se::value_t(r.ok)},
      {"body", se::make_bytes(r.content)},
      {"url", se::value_t(r.canonical)},
      {"error", se::value_t(r.error)},
  });
}

// The generic async resolve (any registered scheme: file/state/cvc/http): the SYNCHRONOUS
// resolve() as a kernel on the app's background task pool (OFF the scheduler thread), returning
// the marshalled dict, for arbitrary URIs. resolve() is app-free and has its own barrier, so it is
// safe there. A failure is a reply with ok #f, as for the http verbs.
se::async_kernel uri_fetch_kernel(cvc::app &app, const std::string &uri, const std::string &base) {
  // The kernel runs on the app's background pool, which the app stops before it goes.
  return [&app, uri, base](se::async_call &call) -> se::value_t {
    try {
      // An http(s) URI's request (made by its URI handler) stops when the call is cancelled.
      return marshal_uri_result(
          resolve(app, uri, base, [&call] { return call.cancel_requested(); }));
    } catch (const std::exception &e) {
      UriResult er;
      er.ok = false;
      er.canonical = uri;
      er.error = std::string("fetch: ") + e.what();
      return marshal_uri_result(er);
    }
  };
}

// (fetch URI [BASE])'s work: the kernel above, or, for a URI whose scheme resolves without
// blocking (an http(s) URI, resolve_async) where the transport starts requests that way, a start
// that parks the program on the resolve while the frame loop goes on (http_work's L4).
se::async_work uri_fetch_work(cvc::app &app, std::span<const se::value_t> args,
                              se::async_host &host) {
  std::string uri;
  if (!args.empty())
    if (const std::string *u = std::get_if<std::string>(&args[0].v))
      uri = *u;
  std::string base; // optional second arg: the base for a relative URI
  if (args.size() > 1)
    if (const std::string *b = std::get_if<std::string>(&args[1].v))
      base = *b;
  se::async_work work;
  work.kernel = uri_fetch_kernel(app, uri, base);
  if (!cvc::net::http_starts_async(app) || !has_uri_async_handler(app, parse_uri(uri).scheme))
    return work;
  work.start = [&app, uri, base,
                fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
    std::function<void()> stop = resolve_async(app, uri, base, [call, fin](UriResult r) {
      settle_started(fin, call, marshal_uri_result(r));
    });
    if (stop)
      call->on_cancel(std::move(stop));
  };
  return work;
}

// --- (http-upload URL FILE [OPTS]) (docs/ARIADNE.md §10.8) ---
//
// FILE is a handle (file-pick) returned: the host reads the file and sends it, so its bytes never
// reach a value_t and a document can send only what the user picked. Each request is made as the
// http verbs make theirs (prepare / complete: the policy, auth: and credential values, a renewal
// after a 401), started rather than sent where the transport starts requests (a browser page
// without threads), so the frame loop goes on while a file goes out a chunk at a time.

constexpr std::uint64_t kMaxSingleUpload = 64ull * 1024 * 1024; // one request's body, at most
constexpr std::uint64_t kMinChunk = 1024;
constexpr std::uint64_t kMaxChunk = 64ull * 1024 * 1024;
constexpr int kMaxRetries = 10;

enum class UploadMode { multipart, body, chunks };

// One upload, as its options say (build_upload).
struct UploadPlan {
  cvc::net::HttpRequest base; // the URL (with any query), method, the caller's headers
  RequestAuth auth;           // auth: and credential values in the headers
  UploadMode mode = UploadMode::multipart;
  std::shared_ptr<FileSource> file;
  // multipart
  std::string field = "file";
  std::string filename;
  std::string content_type;
  std::vector<std::pair<std::string, std::string>> fields; // form: the other parts, in order
  // chunks
  std::uint64_t chunk_size = 8ull * 1024 * 1024;
  std::uint64_t offset = 0;
  std::string offset_header = "Upload-Offset";
  bool content_range = false;
  std::string status_url;
  int retries = 3;
  // progress
  std::string progress_path; // the state path the fraction sent goes to; "" none
};

// The fraction as text, the same in every locale: "0.4375".
std::string fraction_text(double f) {
  if (!(f > 0))
    return "0";
  if (f >= 1)
    return "1";
  const long long q = static_cast<long long>(f * 10000.0 + 0.5);
  std::string frac = std::to_string(q % 10000);
  frac.insert(0, 4 - frac.size(), '0');
  return std::to_string(q / 10000) + "." + frac;
}

void write_progress(cvc::app *app, const std::string &path, std::uint64_t done,
                    std::uint64_t size) {
  if (path.empty())
    return;
  try {
    cvc::state::instance(*app).childThroughLinks(path).value(
        fraction_text(size ? static_cast<double>(done) / static_cast<double>(size) : 1.0));
  } catch (const std::exception &) {
    // A read-only node in the way: the document chose a path it cannot write; the reply still
    // says how far it got.
  }
}

// Whether `name` is an HTTP header name (a token).
bool header_name_ok(const std::string &name) {
  if (name.empty())
    return false;
  for (const unsigned char c : name)
    if (c == 0 || !(std::isalnum(c) || std::strchr("!#$%&'*+-.^_`|~", c)))
      return false;
  return true;
}

// A state path under the program's root: dot-separated names, none empty.
bool state_path_ok(const std::string &path) {
  if (path.empty() || path.front() == '.' || path.back() == '.' ||
      path.find("..") != std::string::npos)
    return false;
  for (const unsigned char c : path)
    if (std::iscntrl(c) || c == '/' || c == '\\')
      return false;
  return true;
}

std::uint64_t upload_number(const se::value_t &v, const char *key, std::uint64_t lo,
                            std::uint64_t hi) {
  double d = -1;
  if (const int64_t *i = std::get_if<int64_t>(&v.v))
    d = static_cast<double>(*i);
  else if (const double *f = std::get_if<double>(&v.v))
    d = *f;
  if (!(d >= static_cast<double>(lo) && d <= static_cast<double>(hi)) || d != std::floor(d))
    throw std::runtime_error(std::string("http-upload: '") + key + "' is a whole number from " +
                             std::to_string(lo) + " to " + std::to_string(hi));
  return static_cast<std::uint64_t>(d);
}

std::string upload_text(const se::value_t &v, const char *key) {
  const std::string *s = std::get_if<std::string>(&v.v);
  if (!s)
    throw std::runtime_error(std::string("http-upload: '") + key + "' is a string");
  return *s;
}

// (http-upload URL FILE [OPTS]): the plan, checked where the verb is called (the scheduler
// thread), so a misuse is an ordinary DSL error. `root` is the calling program's root, which a
// `progress` path is under.
UploadPlan build_upload(std::span<const se::value_t> args, cvc::app &app, const std::string &root) {
  UploadPlan plan;
  plan.base.url = arg_string(args, 0);
  const std::string handle = arg_string(args, 1);
  plan.file = picked_files(app).find(handle);
  if (!plan.file)
    throw std::runtime_error("http-upload: FILE is a handle file-pick returned, and '" + handle +
                             "' is none the app holds");
  std::string method;
  bool timeout_given = false; // without one: 300 s, since a chunk of megabytes needs longer
  std::vector<std::pair<std::string, se::value_t>> http_opts; // query, headers, auth
  if (args.size() > 2 && !args[2].is_nil()) {
    const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&args[2].v);
    if (!dp)
      throw std::runtime_error("http-upload: the options are a dict");
    for (const auto &[key, v] : **dp) {
      if (key == "query" || key == "headers" || key == "auth" || key == "max_bytes") {
        http_opts.emplace_back(key, v); // max_bytes: the reply's body
      } else if (key == "method") {
        method = upload_text(v, "method");
      } else if (key == "as") {
        const std::string as = upload_text(v, "as");
        if (as == "multipart")
          plan.mode = UploadMode::multipart;
        else if (as == "body")
          plan.mode = UploadMode::body;
        else if (as == "chunks")
          plan.mode = UploadMode::chunks;
        else
          throw std::runtime_error("http-upload: 'as' is \"multipart\", \"body\" or \"chunks\"");
      } else if (key == "field") {
        plan.field = upload_text(v, "field");
      } else if (key == "filename") {
        plan.filename = upload_text(v, "filename");
      } else if (key == "content_type") {
        plan.content_type = upload_text(v, "content_type");
      } else if (key == "form") {
        const se::dict_ptr *fd = std::get_if<se::dict_ptr>(&v.v);
        if (!fd)
          throw std::runtime_error("http-upload: 'form' is a dict of the other fields");
        for (const auto &[name, value] : **fd) {
          if (credential_value(value))
            throw std::runtime_error("http-upload: a form field takes no credential value; send "
                                     "it in a header, or with auth");
          plan.fields.emplace_back(name, field_to_string(value));
        }
      } else if (key == "chunk_size") {
        plan.chunk_size = upload_number(v, "chunk_size", kMinChunk, kMaxChunk);
      } else if (key == "offset") {
        plan.offset = upload_number(v, "offset", 0, plan.file->size());
      } else if (key == "offset_header") {
        plan.offset_header = upload_text(v, "offset_header");
        if (!plan.offset_header.empty() && !header_name_ok(plan.offset_header))
          throw std::runtime_error("http-upload: 'offset_header' is a header name");
      } else if (key == "content_range") {
        plan.content_range = v.is_truthy();
      } else if (key == "status_url") {
        plan.status_url = upload_text(v, "status_url");
      } else if (key == "retries") {
        plan.retries = static_cast<int>(upload_number(v, "retries", 0, kMaxRetries));
      } else if (key == "timeout") {
        plan.base.timeout_secs = static_cast<long>(upload_number(v, "timeout", 1, 3600));
        timeout_given = true;
      } else if (key == "progress") {
        const std::string path = upload_text(v, "progress");
        if (!state_path_ok(path))
          throw std::runtime_error("http-upload: 'progress' is a state path under the document, "
                                   "like \"compose.progress\"");
        plan.progress_path = root.empty() ? path : root + cvc::state::SEPARATOR + path;
      } else if (key == "body" || key == "capture_auth") {
        throw std::runtime_error("http-upload: the body is the file; '" + key +
                                 "' is http-request's");
      } else {
        throw std::runtime_error("http-upload: no option '" + key + "'");
      }
    }
  }
  if (!timeout_given)
    plan.base.timeout_secs = 300;
  apply_http_options(plan.base, se::make_dict(std::move(http_opts)), plan.auth);
  plan.base.method = !method.empty() ? method : plan.mode == UploadMode::chunks ? "PATCH" : "POST";
  if (plan.filename.empty())
    plan.filename = plan.file->name();
  if (plan.content_type.empty())
    plan.content_type = plan.file->type();
  if (plan.mode != UploadMode::chunks && plan.file->size() > kMaxSingleUpload)
    throw std::runtime_error("http-upload: the file is " + std::to_string(plan.file->size()) +
                             " bytes, and one request sends at most 64 MiB; send it with \"as\" "
                             "\"chunks\"");
  if (plan.mode == UploadMode::chunks && plan.file->size() == 0)
    throw std::runtime_error("http-upload: the file is empty: there are no chunks to send");
  if (!plan.status_url.empty() && !cvc::net::parse_origin(plan.status_url))
    throw std::runtime_error("http-upload: 'status_url' is an http(s) URL");
  return plan;
}

// A form-data name or filename as a browser writes it in quotes (WHATWG multipart/form-data).
std::string form_quoted(const std::string &s) {
  std::string out;
  for (const char c : s)
    if (c == '"')
      out += "%22";
    else if (c == '\r')
      out += "%0D";
    else if (c == '\n')
      out += "%0A";
    else
      out.push_back(c);
  return out;
}

// A multipart boundary: random, from a generator of this call's own (no state kept between calls).
std::string random_boundary() {
  std::random_device seed;
  std::mt19937_64 rng{(static_cast<std::uint64_t>(seed()) << 32) ^ seed()};
  char buf[64];
  std::snprintf(buf, sizeof buf, "----cvc-upload-%016llx%016llx",
                static_cast<unsigned long long>(rng()), static_cast<unsigned long long>(rng()));
  return buf;
}

// The one request of a multipart or body upload, its body the file's bytes.
cvc::net::HttpRequest single_request(const UploadPlan &plan, std::string bytes) {
  cvc::net::HttpRequest req = plan.base;
  if (plan.mode == UploadMode::body) {
    if (!has_content_type(req.headers))
      req.headers.push_back("Content-Type: " + plan.content_type);
    req.body = std::move(bytes);
    return req;
  }
  std::string boundary;
  do
    boundary = random_boundary();
  while (bytes.find(boundary) != std::string::npos);
  std::string body;
  body.reserve(bytes.size() + 512);
  for (const auto &[name, value] : plan.fields)
    body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + form_quoted(name) +
            "\"\r\n\r\n" + value + "\r\n";
  body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" +
          form_quoted(plan.field) + "\"; filename=\"" + form_quoted(plan.filename) +
          "\"\r\nContent-Type: " + plan.content_type + "\r\n\r\n";
  body += bytes;
  body += "\r\n--" + boundary + "--\r\n";
  req.headers.push_back("Content-Type: multipart/form-data; boundary=" + boundary);
  req.body = std::move(body);
  return req;
}

// The request carrying the chunk `bytes` at `offset`.
cvc::net::HttpRequest chunk_request(const UploadPlan &plan, std::uint64_t offset,
                                    std::string bytes) {
  cvc::net::HttpRequest req = plan.base;
  if (!plan.offset_header.empty())
    req.headers.push_back(plan.offset_header + ": " + std::to_string(offset));
  if (plan.content_range)
    req.headers.push_back("Content-Range: bytes " + std::to_string(offset) + "-" +
                          std::to_string(offset + bytes.size() - 1) + "/" +
                          std::to_string(plan.file->size()));
  if (!has_content_type(req.headers))
    req.headers.push_back("Content-Type: application/octet-stream");
  req.body = std::move(bytes);
  return req;
}

// The request that asks the server how much it has (status_url), after a failed chunk.
cvc::net::HttpRequest status_request(const UploadPlan &plan) {
  cvc::net::HttpRequest req;
  req.method = "GET";
  req.url = plan.status_url;
  for (const std::string &h : plan.base.headers) // the caller's headers (a credential value too)
    if (!has_content_type({h}))
      req.headers.push_back(h);
  return req;
}

// A whole number at `key` in a JSON object's top level, as {"offset": 123} has it.
std::optional<std::uint64_t> json_number_at(const std::string &body, const std::string &key) {
  const std::string quoted = "\"" + key + "\"";
  int depth = 0;
  bool in_string = false;
  for (std::size_t i = 0; i < body.size(); ++i) {
    const char c = body[i];
    if (in_string) {
      if (c == '\\')
        ++i;
      else if (c == '"')
        in_string = false;
      continue;
    }
    if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    } else if (c == '"') {
      if (depth == 1 && body.compare(i, quoted.size(), quoted) == 0) {
        std::size_t j = i + quoted.size();
        while (j < body.size() && std::isspace(static_cast<unsigned char>(body[j])))
          ++j;
        if (j < body.size() && body[j] == ':') {
          ++j;
          while (j < body.size() && std::isspace(static_cast<unsigned char>(body[j])))
            ++j;
          std::uint64_t n = 0;
          std::size_t digits = 0;
          while (j < body.size() && std::isdigit(static_cast<unsigned char>(body[j])) &&
                 digits < 19) {
            n = n * 10 + static_cast<std::uint64_t>(body[j] - '0');
            ++j;
            ++digits;
          }
          if (digits > 0)
            return n;
        }
      }
      in_string = true;
    }
  }
  return std::nullopt;
}

// The offset a reply says the server has: its offset header, else a JSON body's "offset".
std::optional<std::uint64_t> reply_offset(const UploadPlan &plan, const cvc::net::HttpResponse &r) {
  if (!plan.offset_header.empty()) {
    const std::string v = cvc::net::response_header(r.headers, plan.offset_header);
    if (!v.empty() && v.size() <= 19 &&
        std::all_of(v.begin(), v.end(), [](unsigned char c) { return std::isdigit(c); }))
      return std::stoull(v);
  }
  return json_number_at(r.body, "offset");
}

// What to do after a chunk's reply.
struct ChunkStep {
  enum Kind { advance, resync, retry, fail } kind = fail;
  std::uint64_t offset = 0;
  std::string error; // why a fail fails, where the reply does not say
};

ChunkStep judge_chunk(const UploadPlan &plan, std::uint64_t offset, std::size_t sent,
                      const cvc::net::HttpResponse &r) {
  const std::uint64_t size = plan.file->size();
  ChunkStep step;
  if (!r.ok) {
    step.kind = ChunkStep::retry;
    return step;
  }
  if (r.status >= 200 && r.status < 300) {
    const std::optional<std::uint64_t> said = reply_offset(plan, r);
    step.offset = said ? *said : offset + sent;
    if (step.offset > size) {
      step.error = "http-upload: the server says it has " + std::to_string(step.offset) +
                   " bytes, more than the file's " + std::to_string(size);
      return step;
    }
    step.kind = step.offset > offset ? ChunkStep::advance : ChunkStep::retry;
    return step;
  }
  if (r.status == 409) { // the server has another offset: go on from it (txwtf's and tus' rule)
    const std::optional<std::uint64_t> said = reply_offset(plan, r);
    if (said && *said <= size) {
      step.kind = ChunkStep::resync;
      step.offset = *said;
    }
    return step;
  }
  if (r.status == 408 || r.status == 425 || r.status == 429 || r.status == 500 || r.status == 502 ||
      r.status == 503 || r.status == 504)
    step.kind = ChunkStep::retry;
  return step;
}

// Seconds to wait before try `attempt` (1, 2, ...): 0.5 s, doubling, at most 8 s.
double backoff_secs(int attempt) {
  return std::min(8.0, 0.5 * double(1 << std::min(attempt - 1, 5)));
}

// The reply dict: the last request's (http-request's keys), with `done`, whether the server has the
// whole file (for chunks: it confirmed its last byte; else a 2xx came), `offset`, the bytes it has
// (for chunks, the offset it confirmed: an `offset` to resume from; else the size once done, or
// 0), and `size`.
se::value_t marshal_upload(const Outcome &out, bool done, std::uint64_t offset,
                           std::uint64_t size) {
  se::value_t v = marshal_response(out.reply, out.captured);
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v)) {
    (*d)->emplace_back("done", se::value_t(done));
    (*d)->emplace_back("offset", se::value_t(static_cast<int64_t>(offset)));
    (*d)->emplace_back("size", se::value_t(static_cast<int64_t>(size)));
  }
  return v;
}

bool http_2xx(const cvc::net::HttpResponse &r) { return r.ok && r.status >= 200 && r.status < 300; }

Outcome upload_failure(const std::string &url, const std::string &message) {
  return reply_error(url, message);
}

// The whole upload, blocking (on the app's background pool): the kernel of http_upload_work.
se::value_t upload_blocking(const UploadPlan &plan, const NetAccess &access, cvc::app *app,
                            const se::async_call &call) {
  const std::uint64_t size = plan.file->size();
  const auto read = [&](std::uint64_t at, std::size_t n, std::string &bytes) {
    std::string error;
    plan.file->read(at, n, [&](std::string b, std::string e) {
      bytes = std::move(b);
      error = std::move(e);
    });
    return error;
  };
  if (plan.mode != UploadMode::chunks) {
    write_progress(app, plan.progress_path, 0, size);
    std::string bytes;
    if (const std::string e = read(0, static_cast<std::size_t>(size), bytes); !e.empty())
      return marshal_upload(upload_failure(plan.base.url, "http-upload: " + e), false, 0, size);
    const Outcome out = perform(*app, single_request(plan, std::move(bytes)), plan.auth, access);
    const bool done = http_2xx(out.reply);
    if (done)
      write_progress(app, plan.progress_path, size, size);
    return marshal_upload(out, done, done ? size : 0, size);
  }
  std::uint64_t offset = plan.offset;
  int attempts = 0;
  Outcome last = upload_failure(plan.base.url, "http-upload: nothing left to send");
  write_progress(app, plan.progress_path, offset, size);
  while (offset < size) {
    if (call.cancel_requested())
      return marshal_upload(upload_failure(plan.base.url, "http-upload: cancelled"), false, offset,
                            size);
    std::string bytes;
    const std::size_t n = static_cast<std::size_t>(std::min(plan.chunk_size, size - offset));
    if (const std::string e = read(offset, n, bytes); !e.empty())
      return marshal_upload(upload_failure(plan.base.url, "http-upload: " + e), false, offset,
                            size);
    const std::size_t sent = bytes.size();
    last = perform(*app, chunk_request(plan, offset, std::move(bytes)), plan.auth, access);
    const ChunkStep step = judge_chunk(plan, offset, sent, last.reply);
    if (step.kind == ChunkStep::advance) {
      offset = step.offset;
      attempts = 0;
      write_progress(app, plan.progress_path, offset, size);
      continue;
    }
    if (step.kind == ChunkStep::fail || ++attempts > plan.retries) {
      if (!step.error.empty())
        last.reply.error = step.error;
      return marshal_upload(last, false, offset, size);
    }
    if (step.kind == ChunkStep::resync) {
      offset = step.offset;
      write_progress(app, plan.progress_path, offset, size);
      continue;
    }
    // A retry: wait (a killed program stops waiting), then ask the server how far it got.
    const auto until = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(static_cast<int>(backoff_secs(attempts) * 1000));
    while (std::chrono::steady_clock::now() < until && !call.cancel_requested())
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!plan.status_url.empty()) {
      const Outcome st = perform(*app, status_request(plan), plan.auth, access);
      if (st.reply.ok && st.reply.status >= 200 && st.reply.status < 300)
        if (const std::optional<std::uint64_t> said = reply_offset(plan, st.reply);
            said && *said <= size)
          offset = *said;
    }
  }
  return marshal_upload(last, true, offset, size);
}

// The same upload started rather than sent (L4), on the browser's one thread: each read of the
// file and each request is started, and its answer, from the browser's event loop, starts the
// next, so the frame loop goes on while the file goes out. A cancel aborts the request out and
// stops at the next step.
struct StartedUpload : std::enable_shared_from_this<StartedUpload> {
  UploadPlan plan;
  NetAccess access;
  se::async_host::finisher host; // as StartedRequest's: safe after the host is gone
  std::shared_ptr<se::async_call> call;
  cvc::app *app = nullptr;
  std::shared_ptr<StartedRequest> current; // the request out, for a cancel to abort
  std::uint64_t offset = 0;
  int attempts = 0;
  Outcome last = upload_failure(std::string(), "http-upload: nothing left to send");

  std::uint64_t size() const { return plan.file->size(); }
  bool stopped() const { return call->cancel_requested(); }

  void end(const Outcome &out, bool done, std::uint64_t at) {
    current.reset();
    settle_started(host, call, marshal_upload(out, done, at, size()));
  }

  // Start `req` as http_work starts one, and hand its outcome to `then`.
  void send(cvc::net::HttpRequest req, std::function<void(Outcome)> then) {
    auto r = std::make_shared<StartedRequest>();
    r->app = app;
    r->req = std::move(req);
    r->auth = plan.auth;
    r->access = access;
    r->host = host;
    r->call = call;
    r->renewer = renewer_for(plan.auth, access);
    // The request holds the upload while it is out (and the upload the request, for a cancel):
    // its outcome, or the cancel, lets go of both.
    std::shared_ptr<StartedUpload> self = shared_from_this();
    r->on_outcome = [self, then = std::move(then)](Outcome out) {
      self->current.reset();
      if (!self->stopped())
        then(std::move(out));
    };
    current = r;
    r->begin();
  }

  void begin() {
    offset = plan.mode == UploadMode::chunks ? plan.offset : 0;
    write_progress(app, plan.progress_path, offset, size());
    if (plan.mode == UploadMode::chunks) {
      next_chunk();
      return;
    }
    std::shared_ptr<StartedUpload> self = shared_from_this();
    plan.file->read(0, static_cast<std::size_t>(size()), [self](std::string bytes, std::string e) {
      if (self->stopped())
        return;
      if (!e.empty()) {
        self->end(upload_failure(self->plan.base.url, "http-upload: " + e), false, 0);
        return;
      }
      self->send(single_request(self->plan, std::move(bytes)), [self](Outcome out) {
        const bool done = http_2xx(out.reply);
        if (done)
          write_progress(self->app, self->plan.progress_path, self->size(), self->size());
        self->end(out, done, done ? self->size() : 0);
      });
    });
  }

  void next_chunk() {
    if (stopped())
      return;
    if (offset >= size()) {
      end(last, true, offset);
      return;
    }
    std::shared_ptr<StartedUpload> self = shared_from_this();
    const std::uint64_t at = offset;
    const std::size_t n = static_cast<std::size_t>(std::min(plan.chunk_size, size() - at));
    plan.file->read(at, n, [self, at](std::string bytes, std::string e) {
      if (self->stopped())
        return;
      if (!e.empty()) {
        self->end(upload_failure(self->plan.base.url, "http-upload: " + e), false, at);
        return;
      }
      const std::size_t sent = bytes.size();
      self->send(chunk_request(self->plan, at, std::move(bytes)), [self, at, sent](Outcome out) {
        self->last = std::move(out);
        self->after_chunk(at, sent);
      });
    });
  }

  void after_chunk(std::uint64_t at, std::size_t sent) {
    const ChunkStep step = judge_chunk(plan, at, sent, last.reply);
    if (step.kind == ChunkStep::advance) {
      offset = step.offset;
      attempts = 0;
      write_progress(app, plan.progress_path, offset, size());
      next_chunk();
      return;
    }
    if (step.kind == ChunkStep::fail || ++attempts > plan.retries) {
      if (!step.error.empty())
        last.reply.error = step.error;
      end(last, false, offset);
      return;
    }
    if (step.kind == ChunkStep::resync) {
      offset = step.offset;
      write_progress(app, plan.progress_path, offset, size());
      next_chunk();
      return;
    }
    after(backoff_secs(attempts), [](StartedUpload &self) { self.resume_after_failure(); });
  }

  void resume_after_failure() {
    if (stopped())
      return;
    if (plan.status_url.empty()) {
      next_chunk();
      return;
    }
    std::shared_ptr<StartedUpload> self = shared_from_this();
    send(status_request(plan), [self](Outcome st) {
      if (st.reply.ok && st.reply.status >= 200 && st.reply.status < 300)
        if (const std::optional<std::uint64_t> said = reply_offset(self->plan, st.reply);
            said && *said <= self->size())
          self->offset = *said;
      self->next_chunk();
    });
  }

  // Run `step` after `secs`, from the page's event loop. A host's own starting transport natively
  // (a test's) has no such loop to wait on, and goes on at once.
  void after(double secs, void (*step)(StartedUpload &)) {
#ifdef __EMSCRIPTEN__
    struct Wait {
      std::shared_ptr<StartedUpload> self;
      void (*step)(StartedUpload &);
    };
    emscripten_set_timeout(
        [](void *p) {
          std::unique_ptr<Wait> w(static_cast<Wait *>(p));
          w->step(*w->self);
        },
        secs * 1000.0, new Wait{shared_from_this(), step});
#else
    (void)secs;
    step(*this);
#endif
  }
};

// (http-upload)'s work: the blocking kernel natively; started where the transport starts requests
// (a browser page without threads, http_work's L4).
se::async_work http_upload_work(UploadPlan plan, const NetAccess &access, se::async_host &host,
                                cvc::app *app) {
  se::async_work work;
  const bool starts = cvc::net::http_starts_async(*app);
  if (!starts || !plan.file->reads_async())
    work.kernel = [plan, access, app](se::async_call &call) -> se::value_t {
      try {
        return upload_blocking(plan, access, app, call);
      } catch (const std::exception &e) {
        return marshal_upload(
            upload_failure(plan.base.url, std::string("http-upload: ") + e.what()), false, 0,
            plan.file->size());
      }
    };
  if (!starts)
    return work;
  work.start = [plan = std::move(plan), access, fin = host.make_finisher(),
                app](const std::shared_ptr<se::async_call> &call) {
    auto u = std::make_shared<StartedUpload>();
    u->plan = plan;
    u->access = access;
    u->host = fin;
    u->call = call;
    u->app = app;
    call->on_cancel([weak = std::weak_ptr<StartedUpload>(u)] {
      if (const std::shared_ptr<StartedUpload> t = weak.lock())
        if (const std::shared_ptr<StartedRequest> r = std::exchange(t->current, nullptr))
          if (const std::shared_ptr<cvc::net::HttpTransfer> transfer = r->transfer)
            transfer->abort();
    });
    u->begin();
  };
  return work;
}

// When an app's documents last opened a URL (open-url: one a second at most; steady clock, ms;
// 0 = never). An app slot, so the limit is the app's.
struct OpenUrlLimit {
  static constexpr const char *app_slot = "cvc.ariadne.open-url-limit";
  std::atomic<std::int64_t> last_ms{0};
};

// (open-url URL), a plain function on the host thread (its provider is host_proxied: it opens a
// browser tab, a side effect on the user's desktop).
void register_open_url(cvc::app &app, const std::shared_ptr<se::environment> &env,
                       const NetAccess &access, OpenUrlLimit &open_limit) {
  const auto live = [access](const char *verb) {
    if (!is_live(access))
      throw std::runtime_error(std::string(verb) + ": the host has turned the network off");
  };
  // (open-url URL): open URL in the user's web browser (cvc/net/browser.h). Only an http(s) URL
  // whose origin the host allows: a page opened in a browser carries what its URL says, so the
  // allowlist bounds it as it does a request. #t when a browser was asked to open it; #f when there
  // is none here (over SSH, no display, --no-browser), and the host shows the URL instead. One a
  // second at most across the app's programs, so a loop cannot flood the desktop with tabs.
  se::builtins::register_fn(
      env, "open-url",
      [&app, access, live, &open_limit](std::span<const se::value_t> args) -> se::value_t {
        live("open-url");
        const std::string url = arg_string(args, 0);
        std::string why;
        if (access.policy ? !access.policy->allows_url(url, &why)
                          : !cvc::net::parse_origin(url, &why))
          throw std::runtime_error("open-url: refused: " + why);
        const std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count();
        std::atomic<std::int64_t> &last_ms = open_limit.last_ms;
        std::int64_t prev = last_ms.load();
        if (prev != 0 && now - prev < 1000)
          throw std::runtime_error("open-url: one URL a second at most");
        last_ms.store(now);
        switch (cvc::net::open_url(app, url, &why)) {
        case cvc::net::OpenUrlResult::opened:
          return se::value_t(true);
        case cvc::net::OpenUrlResult::no_browser:
          cvc::net::url_notice(app, url);
          return se::value_t(false);
        default:
          throw std::runtime_error(why);
        }
      });
}

// The credential verbs and (net-allowed? URL), plain functions on whatever thread pumps the
// program: the policy is immutable once the host made it, and the credential store locks (see
// register_net_intrinsics).
void register_net_verbs(const std::shared_ptr<se::environment> &env, const NetAccess &access) {
  const auto live = [access](const char *verb) {
    if (!is_live(access))
      throw std::runtime_error(std::string(verb) + ": the host has turned the network off");
  };
  // (net-allowed? URL): whether a request to URL may be made here (through `allow https://*`
  // too, which then reaches public addresses only).
  se::builtins::register_fn(env, "net-allowed?",
                            [access, live](std::span<const se::value_t> args) -> se::value_t {
                              live("net-allowed?");
                              const std::string url = arg_string(args, 0);
                              if (access.policy)
                                return se::value_t(access.policy->allows_request(url));
                              return se::value_t(cvc::net::parse_origin(url).has_value());
                            });
  if (!access.credentials)
    return;
  const std::shared_ptr<cvc::net::CredentialStore> store = access.credentials;
  // (net-auth-has? NAME [URL]): whether the host has credential NAME (for URL's origin).
  se::builtins::register_fn(
      env, "net-auth-has?", [store, live](std::span<const se::value_t> args) -> se::value_t {
        live("net-auth-has?");
        const std::string name = arg_string(args, 0);
        if (args.size() < 2)
          return se::value_t(store->has(name));
        const std::optional<cvc::net::Origin> o = cvc::net::parse_origin(arg_string(args, 1));
        return se::value_t(o && store->has(name, *o));
      });
  // (net-auth-forget NAME): drop credential NAME, from the host's file too. #t if there was one.
  se::builtins::register_fn(env, "net-auth-forget",
                            [store, live](std::span<const se::value_t> args) -> se::value_t {
                              live("net-auth-forget");
                              std::string error;
                              const bool dropped = store->forget(arg_string(args, 0), &error);
                              if (!error.empty())
                                throw std::runtime_error("net-auth-forget: " + error);
                              return se::value_t(dropped);
                            });
  // (net-auth-clear): drop every credential.
  se::builtins::register_fn(env, "net-auth-clear",
                            [store, live](std::span<const se::value_t>) -> se::value_t {
                              live("net-auth-clear");
                              std::string error;
                              store->clear(&error);
                              if (!error.empty())
                                throw std::runtime_error("net-auth-clear: " + error);
                              return se::value_t(true);
                            });
}

// --- WebSocket verbs (docs/ARIADNE.md §10.5) ---
//
// A connection is a handle string ("ws:N") in its app's table, so a program can keep it in state
// and use it from later ticks. (ws-open) connects on the background pool; the rest are plain
// functions on the scheduler thread except (ws-recv), which waits on the pool. In a browser build
// without threads both are started instead, answered by the socket's callbacks (ws_open_work).

constexpr std::size_t kMaxWsConnections = 64;

// The credentials a connection has sent (in its handshake or a message), by name: a message the
// server echoes one in reaches the program with it blanked, as an HTTP reply does (perform()).
// Shared with a (ws-recv) under way, so a token sent while it waits is blanked in what it gets.
struct WsSent {
  std::mutex mutex;
  std::vector<std::string> names;
  void add(const std::string &name) {
    std::lock_guard<std::mutex> lock(mutex);
    if (std::find(names.begin(), names.end(), name) == names.end())
      names.push_back(name);
  }
};

// An open connection, the origin it was checked as (the http(s) twin of its URL), which
// (ws-send) fetches credentials for, and the credentials it has sent there.
struct WsEntry {
  std::shared_ptr<cvc::net::WsConnection> conn;
  cvc::net::Origin origin;
  std::shared_ptr<WsSent> sent = std::make_shared<WsSent>();
  std::string owner; // NetAccess::owner of the program that opened it
};

// An app's open WebSockets, by handle: another app's documents can't reach them, nor a program of
// another owner (NetAccess::owner: another principal's) in this app.
struct WsTable {
  static constexpr const char *app_slot = "cvc.ariadne.ws-connections";
  std::mutex mutex;
  std::map<std::string, WsEntry> open;
  std::uint64_t next = 1;
};

WsEntry ws_lookup(WsTable &t, const char *verb, std::span<const se::value_t> args,
                  const std::string &owner) {
  const std::string handle = arg_string(args, 0);
  std::lock_guard<std::mutex> lock(t.mutex);
  auto it = t.open.find(handle);
  if (it == t.open.end() || it->second.owner != owner) // another owner's is not there for it
    throw std::runtime_error(std::string(verb) + ": no WebSocket '" + handle +
                             "' (closed, or not one ws-open returned)");
  return it->second;
}

// Unpadded base64url of `in`.
std::string base64url(const std::string &in) {
  static const char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  std::size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                       (static_cast<unsigned char>(in[i + 1]) << 8) |
                       static_cast<unsigned char>(in[i + 2]);
    for (int shift = 18; shift >= 0; shift -= 6)
      out.push_back(kAlphabet[(v >> shift) & 63]);
  }
  if (const std::size_t rest = in.size() - i; rest > 0) {
    unsigned v = static_cast<unsigned char>(in[i]) << 16;
    if (rest == 2)
      v |= static_cast<unsigned char>(in[i + 1]) << 8;
    out.push_back(kAlphabet[(v >> 18) & 63]);
    out.push_back(kAlphabet[(v >> 12) & 63]);
    if (rest == 2)
      out.push_back(kAlphabet[(v >> 6) & 63]);
  }
  return out;
}

// Blank, in an event, each token the connection has sent (WsSent), as the store holds it now.
void scrub_ws_event(std::optional<cvc::net::WsEvent> &e, const WsEntry &entry,
                    const NetAccess &access) {
  if (!e || !access.credentials)
    return;
  std::vector<std::string> names;
  {
    std::lock_guard<std::mutex> lock(entry.sent->mutex);
    names = entry.sent->names;
  }
  for (const std::string &name : names)
    if (std::optional<std::string> token = access.credentials->token_for(name, entry.origin)) {
      std::string encoded = base64url(*token); // as an auth_protocol may have sent it
      cvc::net::redact(e->data, *token);
      cvc::net::redact(e->data, encoded);
      wipe(*token);
      wipe(encoded);
    }
}

double number_arg(std::span<const se::value_t> args, std::size_t idx, double fallback) {
  if (args.size() > idx) {
    if (const double *d = std::get_if<double>(&args[idx].v))
      return *d;
    if (const int64_t *i = std::get_if<int64_t>(&args[idx].v))
      return static_cast<double>(*i);
  }
  return fallback;
}

// An event as the DSL sees it: {type data code}. Text is a string (for json-parse), binary is
// bytes, a close carries its code and reason, an error its description.
se::value_t marshal_ws_event(const std::optional<cvc::net::WsEvent> &e) {
  if (!e)
    return se::value_t();
  using K = cvc::net::WsEvent::Kind;
  const char *type = e->kind == K::Text     ? "text"
                     : e->kind == K::Binary ? "binary"
                     : e->kind == K::Close  ? "close"
                                            : "error";
  return se::make_dict({
      {"type", se::value_t(std::string(type))},
      {"data", e->kind == K::Binary ? se::make_bytes(e->data) : se::value_t(e->data)},
      {"code", se::value_t(static_cast<int64_t>(e->code))},
  });
}

se::value_t ws_open_reply(bool ok, const std::string &handle, const std::string &url,
                          const std::string &error) {
  return se::make_dict({
      {"ok", se::value_t(ok)},
      {"handle", se::value_t(handle)},
      {"url", se::value_t(url)},
      {"error", se::value_t(error)},
  });
}

// auth_protocol: a credential offered as a subprotocol, `prefix` then the token, as it is or as
// unpadded base64url (RFC 4648 section 5), since a subprotocol can't hold a token's '/' or '='.
struct WsAuthProtocol {
  std::string name; // "" = none
  std::string prefix;
  bool base64url = false;
};

// "protocols": a list of subprotocol strings.
std::vector<std::string> parse_ws_protocols(const se::value_t &v) {
  const se::list_ptr *lp = std::get_if<se::list_ptr>(&v.v);
  if (!lp)
    throw std::runtime_error("ws-open: 'protocols' must be a list of subprotocol strings");
  std::vector<std::string> out;
  for (const se::value_t &e : **lp) {
    const std::string *p = std::get_if<std::string>(&e.v);
    if (!p || !cvc::net::ws_valid_protocol(*p))
      throw std::runtime_error("ws-open: a subprotocol is a non-empty HTTP token (letters, digits "
                               "and !#$%&'*+-.^_`|~)");
    out.push_back(*p);
  }
  return out;
}

// "auth_protocol": (dict "credential" NAME ["prefix" P] ["encoding" "raw"|"base64url"]).
WsAuthProtocol parse_ws_auth_protocol(const se::value_t &v) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d)
    throw std::runtime_error("ws-open: 'auth_protocol' is (dict \"credential\" NAME [\"prefix\" P] "
                             "[\"encoding\" \"raw\"|\"base64url\"])");
  WsAuthProtocol a;
  for (const auto &kv : **d) {
    const std::string *s = std::get_if<std::string>(&kv.second.v);
    if (kv.first == "credential") {
      a.name = credential_name(kv.second, "auth_protocol");
    } else if (kv.first == "prefix") {
      if (!s || (!s->empty() && !cvc::net::ws_valid_protocol(*s)))
        throw std::runtime_error("ws-open: an 'auth_protocol' prefix is an HTTP token");
      a.prefix = *s;
    } else if (kv.first == "encoding") {
      if (!s || (*s != "raw" && *s != "base64url"))
        throw std::runtime_error(
            "ws-open: an 'auth_protocol' encoding is \"raw\" or \"base64url\"");
      a.base64url = *s == "base64url";
    }
  }
  if (a.name.empty())
    throw std::runtime_error("ws-open: 'auth_protocol' needs a credential");
  return a;
}

// (ws-open URL [OPTS]): OPTS takes "headers", "auth", "query" as the http verbs do, "timeout"
// (seconds to connect), "protocols" (subprotocols to offer) and "auth_protocol" (a credential
// offered as one). The origin check uses the http(s) twin of the URL, so --net-allow https://h
// covers wss://h.
struct WsOpen {
  cvc::net::HttpRequest req; // the URL and the handshake's header lines (placeholders unfilled)
  RequestAuth auth;
  double timeout = 15;
  std::vector<std::string> protocols;
  WsAuthProtocol auth_protocol;
  std::string http_url;
  std::string owner; // NetAccess::owner: whose the connection is
};

// The checks made where the verb is called (the scheduler thread), so a misuse is a DSL error.
WsOpen build_ws_open(std::span<const se::value_t> args, const NetAccess &access) {
  WsOpen o;
  o.req.url = arg_string(args, 0);
  if (args.size() > 1) {
    apply_http_options(o.req, args[1], o.auth);
    if (!o.req.body.empty())
      throw std::runtime_error("ws-open: a WebSocket handshake has no body or form");
    if (!o.auth.captures.empty())
      throw std::runtime_error("ws-open: a WebSocket handshake captures no credential");
    if (const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&args[1].v))
      for (const auto &kv : **dp)
        if (kv.first == "timeout") {
          const std::array<se::value_t, 1> one{kv.second};
          o.timeout = number_arg(one, 0, -1);
          if (!(o.timeout > 0))
            throw std::runtime_error("ws-open: 'timeout' must be a positive number of seconds");
        } else if (kv.first == "protocols") {
          o.protocols = parse_ws_protocols(kv.second);
        } else if (kv.first == "auth_protocol") {
          o.auth_protocol = parse_ws_auth_protocol(kv.second);
        }
  }
  check_request("ws-open", o.req, o.auth, access);
  if (!o.auth_protocol.name.empty() && !access.credentials)
    throw std::runtime_error(
        "ws-open: this host keeps no credentials, so it takes no auth_protocol");
  o.http_url = cvc::net::ws_http_equivalent(o.req.url);
  if (o.http_url == o.req.url)
    throw std::runtime_error("ws-open: a WebSocket URL starts with ws:// or wss://: " + o.req.url);
  o.owner = access.owner;
  return o;
}

// A connect ready to make: the origin, the options with the credentials put in, and the tokens put
// in (to blank any echo of them in an error), or the reply it fails with before connecting. The
// credentials are wiped when it goes, however the connect ended (a started one may be abandoned).
struct WsPrepared {
  cvc::net::Origin origin;
  cvc::net::WsOptions opts;
  std::vector<std::string> sent;
  std::optional<se::value_t> failed;

  WsPrepared() = default;
  WsPrepared(WsPrepared &&) = default;
  WsPrepared &operator=(WsPrepared &&) = default;
  ~WsPrepared() {
    for (std::string &h : opts.headers)
      wipe(h);
    for (std::string &s : opts.protocols)
      wipe(s);
    for (std::string &t : sent)
      wipe(t);
  }
};

WsPrepared prepare_ws_open(const WsOpen &o, const NetAccess &access) {
  WsPrepared p;
  std::string why;
  const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(o.http_url, &why);
  if (!origin) {
    p.failed = ws_open_reply(false, "", o.req.url, "ws-open: " + why);
    return p;
  }
  if (access.policy && !access.policy->allows(*origin)) {
    p.failed =
        ws_open_reply(false, "", o.req.url,
                      "ws-open: refused: " + origin->str() + " is not an origin this host allows");
    return p;
  }
  p.origin = *origin;
  p.opts.headers = o.req.headers;
  p.opts.protocols = o.protocols;
  p.opts.connect_timeout_secs = o.timeout;
  const auto fail = [&](const std::string &message) {
    p.failed = ws_open_reply(false, "", o.req.url, message);
  };
  if (!o.auth.use.empty()) {
    std::optional<std::string> token = access.credentials->token_for(o.auth.use, *origin);
    if (!token) {
      fail("ws-open: no credential '" + o.auth.use + "' for " + origin->str() + " (sign in first)");
      return p;
    }
    p.opts.headers.push_back("Authorization: Bearer " + *token);
    p.sent.push_back(std::move(*token));
  }
  for (const CredentialValue &v : o.auth.values) {
    std::optional<std::string> token = access.credentials->token_for(v.name, *origin);
    if (!token) {
      fail("ws-open: no credential '" + v.name + "' for " + origin->str() + " (sign in first)");
      return p;
    }
    for (std::string &h : p.opts.headers)
      if (const std::size_t at = h.find(v.placeholder); at != std::string::npos)
        h.replace(at, v.placeholder.size(), *token);
    p.sent.push_back(std::move(*token));
  }
  if (const WsAuthProtocol &a = o.auth_protocol; !a.name.empty()) {
    std::optional<std::string> token = access.credentials->token_for(a.name, *origin);
    if (!token) {
      fail("ws-open: no credential '" + a.name + "' for " + origin->str() + " (sign in first)");
      return p;
    }
    std::string offered = a.prefix + (a.base64url ? base64url(*token) : *token);
    p.sent.push_back(std::move(*token));
    if (!cvc::net::ws_valid_protocol(offered)) {
      wipe(offered);
      fail("ws-open: credential '" + a.name +
           "' can't be a subprotocol as it is ('/' or '='); use \"encoding\" \"base64url\"");
      return p;
    }
    if (a.base64url)
      p.sent.push_back(offered); // to blank the spelling sent, too
    p.opts.protocols.push_back(std::move(offered));
  }
  return p;
}

// The reply once the connect is over: the credentials blanked in the error, and the connection, if
// any, in the handle table with the names of the credentials it has sent.
se::value_t finish_ws_open(WsTable &table, const WsOpen &o, const WsPrepared &p,
                           std::shared_ptr<cvc::net::WsConnection> conn, std::string error) {
  for (const std::string &t : p.sent)
    cvc::net::redact(error, t);
  if (!conn)
    return ws_open_reply(false, "", o.req.url, error);
  WsTable &t = table;
  std::lock_guard<std::mutex> lock(t.mutex);
  if (t.open.size() >= kMaxWsConnections) {
    conn->close(1013);
    return ws_open_reply(false, "", o.req.url,
                         "ws-open: too many open WebSockets (" + std::to_string(kMaxWsConnections) +
                             "); close some first");
  }
  const std::string handle = "ws:" + std::to_string(t.next++);
  WsEntry entry{std::move(conn), p.origin};
  entry.owner = o.owner;
  if (!o.auth.use.empty())
    entry.sent->add(o.auth.use);
  for (const CredentialValue &v : o.auth.values)
    entry.sent->add(v.name);
  if (!o.auth_protocol.name.empty())
    entry.sent->add(o.auth_protocol.name);
  t.open.emplace(handle, std::move(entry));
  return ws_open_reply(true, handle, o.req.url, "");
}

// Whether the ws-* verbs' transport (NetAccess::ws, else the compiled backend) starts connects
// and waits instead of blocking on them.
bool ws_starts_async(const NetAccess &access) {
  return access.ws ? access.ws->starts_async() : cvc::net::ws_starts_async();
}

// (ws-open)'s work: connect in a kernel (on the background pool), or, where the transport connects
// without blocking (ws_starts_async: the browser without threads), start the connect and let the
// socket's callbacks post the reply, so the frame loop goes on meanwhile (as http_work does for
// HTTP). The callbacks post through the host's finisher, never the host (settle_started). A killed
// or timed-out call abandons the connect.
se::async_work ws_open_work(WsTable &table, std::span<const se::value_t> args,
                            const NetAccess &access, se::async_host &host) {
  WsOpen o = build_ws_open(args, access);
  se::async_work work;
  work.kernel = [&table, o, access](se::async_call &) -> se::value_t {
    try {
      WsPrepared p = prepare_ws_open(o, access);
      if (p.failed)
        return std::move(*p.failed);
      std::string error;
      std::shared_ptr<cvc::net::WsConnection> conn =
          access.ws ? access.ws->connect(o.req.url, p.opts, &error)
                    : cvc::net::ws_connect(o.req.url, p.opts, &error);
      return finish_ws_open(table, o, p, std::move(conn), std::move(error));
    } catch (const std::exception &e) {
      return ws_open_reply(false, "", o.req.url, std::string("ws-open: ") + e.what());
    }
  };
  if (!ws_starts_async(access))
    return work;
  work.start = [&table, o = std::move(o), access,
                fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
    auto p = std::make_shared<WsPrepared>(prepare_ws_open(o, access));
    if (p->failed) {
      settle_started(fin, call, std::move(*p->failed));
      return;
    }
    cvc::net::WsConnected done = [&table, o, p, call,
                                  fin](std::shared_ptr<cvc::net::WsConnection> conn,
                                       std::string error) {
      if (call->cancel_requested()) { // nobody waits for it now: don't keep it open
        if (conn)
          conn->close(1000);
        return;
      }
      settle_started(fin, call, finish_ws_open(table, o, *p, std::move(conn), std::move(error)));
    };
    std::function<void()> stop = access.ws
                                     ? access.ws->start(o.req.url, p->opts, std::move(done))
                                     : cvc::net::ws_start(o.req.url, p->opts, std::move(done));
    if (stop)
      call->on_cancel(std::move(stop));
  };
  return work;
}

// `message`, ready to JSON-encode, with each credential value in it, (dict "credential" NAME), a
// placeholder string (as in a header: the token goes in raw), at most as deep as json-encode goes.
se::value_t with_placeholders(const se::value_t &message, RequestAuth &auth,
                              std::size_t depth = 0) {
  if (depth > se::kJsonMaxDepth)
    throw std::runtime_error("ws-send: the message nests deeper than " +
                             std::to_string(se::kJsonMaxDepth) + " levels");
  if (const std::string *name = credential_value(message))
    return se::value_t(placeholder(auth, *name, false));
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&message.v)) {
    std::vector<std::pair<std::string, se::value_t>> out;
    out.reserve((*d)->size());
    for (const auto &kv : **d)
      out.emplace_back(kv.first, with_placeholders(kv.second, auth, depth + 1));
    return se::make_dict(std::move(out));
  }
  if (const se::list_ptr *l = std::get_if<se::list_ptr>(&message.v)) {
    std::vector<se::value_t> out;
    out.reserve((*l)->size());
    for (const se::value_t &e : **l)
      out.push_back(with_placeholders(e, auth, depth + 1));
    return se::make_list(std::move(out));
  }
  return message;
}

// (ws-send H DICT-OR-LIST): the message as JSON (json-encode, compact), each credential value in
// it the token the host keeps for that name at the connection's origin, as a JSON string. So a
// document authenticates a WebSocket in a message, the one way a browser's WebSocket can, without
// holding the token: it is put in here, just before the send, and no value_t or error holds it.
void ws_send_json(const WsEntry &entry, const se::value_t &message, const NetAccess &access) {
  const cvc::net::Origin &origin = entry.origin;
  RequestAuth auth;
  const std::array<se::value_t, 1> shaped{with_placeholders(message, auth)};
  if (!auth.values.empty()) {
    if (!access.credentials)
      throw std::runtime_error("ws-send: this host keeps no credentials, so a message takes no "
                               "credential value");
    if (access.policy && !access.policy->allows(origin))
      throw std::runtime_error("ws-send: refused: " + origin.str() +
                               " is not an origin this host allows");
  }
  std::string text =
      std::get<std::string>(se::builtin_json_encode(std::span<const se::value_t>(shaped)).v);
  // Room for every token up front (a token is at most 4096 bytes), so no replace below moves the
  // text and leaves a copy of a token behind in a freed buffer.
  text.reserve(text.size() + auth.values.size() * 4096);
  std::vector<std::string> sent;
  const auto forget = [&] {
    wipe(text);
    for (std::string &t : sent)
      wipe(t);
  };
  for (const CredentialValue &v : auth.values) {
    std::optional<std::string> token = access.credentials->token_for(v.name, origin);
    // A kept token is token68 (CredentialStore::valid_token): nothing in it needs escaping in a
    // JSON string. Check rather than trust it, as a token outside that set would break the text.
    if (!token || !cvc::net::CredentialStore::valid_token(*token)) {
      if (token)
        wipe(*token);
      forget();
      throw std::runtime_error("ws-send: no credential '" + v.name + "' for " + origin.str() +
                               " (sign in first)");
    }
    if (const std::size_t at = text.find(v.placeholder); at != std::string::npos)
      text.replace(at, v.placeholder.size(), *token);
    sent.push_back(std::move(*token));
  }
  for (const CredentialValue &v : auth.values)
    entry.sent->add(v.name); // before the send, so a reply that echoes it is blanked
  std::string error;
  const bool ok = entry.conn->send_text(text, &error);
  for (const std::string &t : sent)
    cvc::net::redact(error, t);
  forget();
  if (!ok)
    throw std::runtime_error("ws-send: " + error);
}

se::value_t ws_send(WsTable &table, std::span<const se::value_t> args, const NetAccess &access) {
  const WsEntry entry = ws_lookup(table, "ws-send", args, access.owner);
  if (args.size() < 2)
    throw std::runtime_error("ws-send: (ws-send H MESSAGE)");
  const se::value_t &message = args[1];
  if (std::holds_alternative<se::dict_ptr>(message.v) ||
      std::holds_alternative<se::list_ptr>(message.v)) {
    ws_send_json(entry, message, access);
    return se::value_t(true);
  }
  std::string error;
  if (!entry.conn->send_text(field_to_string(message), &error))
    throw std::runtime_error("ws-send: " + error);
  return se::value_t(true);
}

void register_ws_verbs(const std::shared_ptr<se::environment> &env, se::async_host &host,
                       WsTable &table, const NetAccess &access, const se::async_options &io) {
  const auto live = [access](const char *verb) {
    if (!is_live(access))
      throw std::runtime_error(std::string(verb) + ": the host has turned the network off");
  };
  // (ws-open URL [OPTS]) / (ws-open-async ...): connect. Reply {ok handle url error}.
  se::register_async_fn(
      env, host, "ws-open",
      [&table, access, &host](std::span<const se::value_t> args) {
        return ws_open_work(table, args, access, host);
      },
      io);
  // (ws-recv H [SECONDS]) / (ws-recv-async ...): the next event, waiting up to SECONDS (default
  // 30); nil when none came. Events: {type "text"|"binary"|"close"|"error", data, code}.
  se::register_async_fn(
      env, host, "ws-recv",
      [live, access, &table, &host](std::span<const se::value_t> args) -> se::async_work {
        live("ws-recv");
        WsEntry entry = ws_lookup(table, "ws-recv", args, access.owner);
        const double secs = number_arg(args, 1, 30);
        se::async_work work;
        work.kernel = [entry, secs, access](se::async_call &call) -> se::value_t {
          std::optional<cvc::net::WsEvent> e =
              entry.conn->recv(secs, [&call] { return call.cancel_requested(); });
          scrub_ws_event(e, entry, access);
          return marshal_ws_event(e);
        };
        // Without threads: wait for the socket's next message from its callbacks, not in a loop
        // on the frame's thread (ws_open_work).
        if (ws_starts_async(access))
          work.start = [entry = std::move(entry), secs, access,
                        fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
            // The connection keeps the callback until it answers: it holds no connection back.
            WsEntry sent_by{nullptr, entry.origin, entry.sent};
            std::function<void()> stop =
                entry.conn->recv_async(secs, [sent_by = std::move(sent_by), access, call,
                                              fin](std::optional<cvc::net::WsEvent> e) {
                  scrub_ws_event(e, sent_by, access);
                  settle_started(fin, call, marshal_ws_event(e));
                });
            if (stop)
              call->on_cancel(std::move(stop));
          };
        return work;
      },
      io);
  // (ws-poll H): the next event already received, or nil; never waits. For on_tick loops.
  se::builtins::register_fn(
      env, "ws-poll", [live, access, &table](std::span<const se::value_t> args) -> se::value_t {
        live("ws-poll");
        const WsEntry entry = ws_lookup(table, "ws-poll", args, access.owner);
        std::optional<cvc::net::WsEvent> e = entry.conn->recv(0);
        scrub_ws_event(e, entry, access);
        return marshal_ws_event(e);
      });
  // (ws-send H MESSAGE): send a text message: a string as it is, a dict or list as JSON, with the
  // host's token for each credential value in it (ws_send_json). #t, or an error when the
  // connection is closed.
  se::builtins::register_fn(
      env, "ws-send", [live, access, &table](std::span<const se::value_t> args) -> se::value_t {
        live("ws-send");
        return ws_send(table, args, access);
      });
  // (ws-close H [CODE]): close and forget H. #t if it was still open; a closed or unknown
  // handle is no error, so a program can close in any cleanup path.
  const std::string owner = access.owner;
  se::builtins::register_fn(env, "ws-close",
                            [&table, owner](std::span<const se::value_t> args) -> se::value_t {
                              std::shared_ptr<cvc::net::WsConnection> conn;
                              {
                                WsTable &t = table;
                                std::lock_guard<std::mutex> lock(t.mutex);
                                auto it = t.open.find(arg_string(args, 0));
                                if (it == t.open.end() || it->second.owner != owner)
                                  return se::value_t(false);
                                conn = std::move(it->second.conn);
                                t.open.erase(it);
                              }
                              const bool was = conn->open();
                              conn->close(static_cast<int>(number_arg(args, 1, 1000)));
                              return se::value_t(was);
                            });
  // (ws-open? H): whether H is open (connected, no close seen or sent).
  se::builtins::register_fn(env, "ws-open?",
                            [&table, owner](std::span<const se::value_t> args) -> se::value_t {
                              WsTable &t = table;
                              std::lock_guard<std::mutex> lock(t.mutex);
                              auto it = t.open.find(arg_string(args, 0));
                              return se::value_t(it != t.open.end() && it->second.owner == owner &&
                                                 it->second.conn->open());
                            });
}

} // namespace

namespace {

// What a host-side GET may not do at all (checked before anything is sent); "" when it may.
std::string host_get_refusal(const std::string &auth, const NetAccess &access) {
  if (!is_live(access))
    return "http: the host turned the network off";
  if (!auth.empty() && !cvc::net::CredentialStore::valid_name(auth))
    return "http: auth must name a credential (1-64 of A-Z a-z 0-9 . _ -)";
  if (!auth.empty() && !access.credentials)
    return "http: auth '" + auth + "' needs the host's credential store (--net)";
  return std::string();
}

// A reply as a host-side GET's result: ok only for a 2xx. `keep_body`: a refusal's body and type
// too (host_send).
HostGet host_get_result(Outcome out, bool keep_body = false) {
  HostGet g;
  g.status = out.reply.status;
  if (!out.reply.ok) {
    g.error = out.reply.error.empty() ? std::string("http: no reply") : out.reply.error;
    return g;
  }
  if (out.reply.status < 200 || out.reply.status >= 300) {
    g.error = "http " + std::to_string(out.reply.status);
    if (keep_body) {
      g.body = std::move(out.reply.body);
      g.content_type = cvc::net::response_header(out.reply.headers, "Content-Type");
    }
    return g;
  }
  g.ok = true;
  g.body = std::move(out.reply.body);
  g.content_type = cvc::net::response_header(out.reply.headers, "Content-Type");
  return g;
}

HostGet host_get_error(const std::string &message) {
  HostGet g;
  g.error = message;
  return g;
}

HostGet host_request(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                     const NetAccess &access, bool keep_body) {
  try {
    if (const std::string no = host_get_refusal(auth, access); !no.empty())
      return host_get_error(no);
    RequestAuth ra;
    ra.use = auth;
    return host_get_result(perform(app, std::move(req), ra, access), keep_body);
  } catch (const std::exception &e) {
    return host_get_error(std::string("http: ") + e.what());
  } catch (...) {
    return host_get_error("http: unknown error");
  }
}

void host_request_start(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                        const NetAccess &access, bool keep_body,
                        std::function<void(HostGet)> done) {
  if (!cvc::net::http_starts_async(app)) {
    done(host_request(app, std::move(req), auth, access, keep_body));
    return;
  }
  try {
    if (const std::string no = host_get_refusal(auth, access); !no.empty()) {
      done(host_get_error(no));
      return;
    }
    RequestAuth ra;
    ra.use = auth;
    auto p = std::make_shared<Prepared>(prepare(std::move(req), ra, access));
    if (p->failed) {
      done(host_get_result(std::move(*p->failed), keep_body));
      return;
    }
    // The browser's event loop answers; the request's credentials are blanked in complete().
    cvc::net::start(app, p->req, access.policy,
                    [p, ra, access, keep_body, done = std::move(done)](cvc::net::HttpResponse r) {
                      try {
                        done(host_get_result(complete(*p, std::move(r), ra, access), keep_body));
                      } catch (const std::exception &e) {
                        done(host_get_error(std::string("http: ") + e.what()));
                      }
                    });
  } catch (const std::exception &e) {
    done(host_get_error(std::string("http: ") + e.what()));
  }
}

} // namespace

HostGet host_get(cvc::app &app, const std::string &url, const std::string &auth,
                 const NetAccess &access) {
  cvc::net::HttpRequest req;
  req.url = url;
  return host_request(app, std::move(req), auth, access, false);
}

void host_get_start(cvc::app &app, const std::string &url, const std::string &auth,
                    const NetAccess &access, std::function<void(HostGet)> done) {
  cvc::net::HttpRequest req;
  req.url = url;
  host_request_start(app, std::move(req), auth, access, false, std::move(done));
}

HostGet host_send(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                  const NetAccess &access) {
  return host_request(app, std::move(req), auth, access, true);
}

void host_send_start(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                     const NetAccess &access, std::function<void(HostGet)> done) {
  host_request_start(app, std::move(req), auth, access, true, std::move(done));
}

void register_net_intrinsics(cvc::app &app) { register_net_intrinsics(app, NetAccess{}); }

void register_net_intrinsics(cvc::app &app, NetAccess access) {
  register_net_intrinsics(app, std::move(access), NetAccessFor());
}

void register_net_intrinsics(cvc::app &app, NetAccess base, NetAccessFor for_scope) {
  // Warm the lazy per-app singletons on THIS thread before any background worker touches them, so a
  // worker never races their first construction (the nav_compute discipline).
  app.computePool();
  app.exec_scheduler();
  app.exec_async_host();
  // (http-get*) need a compiled cvc::net backend; (fetch*) resolve over any registered scheme
  // (file/state/cvc/http) and are useful with or without an HTTP backend.
  const bool have_http = cvc::net::have_http_backend();

  // I/O calls (async_options::io): a request's network wait and its transport's CPU (one HTTPS
  // request: a 100-300 ms round trip and about 16 ms of CPU for the TLS handshake and the CA
  // store, 130,000 steps) are the host's, not the program's. Charged as other calls are, no
  // action could make one within its default budget of 5000 steps and 0.1 s. The transport's own
  // timeouts and size cap bound a request instead.
  se::async_options io;
  io.io = true;
  const bool have_ws = base.ws || cvc::net::have_ws_backend();
  // The access a program gets: its principal's (docs/roadmap/ARIADNE_SHELL.md 4.12), from the scope
  // it runs in, as its verbs are bound; it keeps that access for its life, whatever its scope's
  // principal becomes. `base` decides whether the network is on at all.
  const auto access_for = [base, for_scope](const se::intrinsics_context &ictx) {
    return for_scope ? for_scope(ictx.root_path) : base;
  };
  // Two providers by kind (S1-Q7). The first, `any`: the requests, net-allowed? and the net-auth-*
  // verbs. A request's kernel runs on the app's background task pool and its completion goes to
  // the call's own scheduler; the WebSocket table and each connection's sent list lock; the policy
  // is immutable once the host made it; and the credential store locks: every CredentialStore
  // member that reads or writes its entries, bindings or renewers holds its mutex_
  // (cvc/net/credentials.h, "Thread-safe"), so net-allowed? and net-auth-* need no host thread.
  // A host's own WebSocket transport (NetAccess::ws) is called as the compiled backend is:
  // connect() from the pool's threads, and start() and a connection's recv_async() from the calling
  // program's pump thread, whichever thread pumps its group; it must be as thread-safe as that.
  // The body reads the context and the atomic `live`, and binds natives into the new env only, so
  // a spawned child may run it on a worker.
  // The app's WebSocket connections and its open-url clock: app slots, got here once so a body
  // that runs on a worker (a spawned child's) asks the app for nothing.
  WsTable &ws_table = app.slot<WsTable>();
  OpenUrlLimit &open_limit = app.slot<OpenUrlLimit>();
  // The app's TCP and TLS sockets (net_socket_intrinsics.cpp), where the build has them.
  const bool have_sockets = have_socket_verbs();
  SocketTable *sockets = have_sockets ? &socket_table(app) : nullptr;
  // The handlers keep the app by reference: its providers and its pool go before it does.
  auto requests = [&app, &ws_table, sockets, have_http, have_ws, base, access_for,
                   io](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
    if (!is_live(base))
      return; // the host turned the network off: later programs do not get the verbs
    const NetAccess access = access_for(ictx);
    // The calling program's async host (td 4.9, B30): the app's for a document in group 0, its own
    // group's for an isolated one, the init lane's inline one in init:. A started request
    // (http_work, uri_fetch_work) keeps its host's finisher, not the host: a host's shutdown (a
    // group's comes after the group's kills) cancels each call it started, and the finisher posts
    // only while its host has not begun to shut down, so an answer that comes as the group goes
    // touches neither its host nor its scheduler (settle_started).
    se::async_host *host = ictx.host;
    // Async functions on the calling program's scheduler (docs/STATE_EXEC_EXCEPTIONS.md 3): each
    // verb parks the calling process while its kernel runs on the app's background task pool and
    // resumes it with the reply dict, at any depth (the whole program included); its "-async"
    // form returns a future for (await f [seconds]) or (await-all (list ...)). A call is charged
    // to its process (its run time against max_time), and a killed or reaped process's call is
    // cancelled.
    if (have_http) {
      // (http-get URL [OPTS]) / (http-get-async URL [OPTS]) — a GET; OPTS is the options dict
      // (query/headers/auth/capture_auth). The future form fans out N fetches.
      se::register_async_fn(
          env, *host, "http-get",
          [&app, access, host](std::span<const se::value_t> args) -> se::async_work {
            RequestAuth auth;
            cvc::net::HttpRequest req = build_get_request(args, auth);
            check_request("http-get", req, auth, access);
            return http_work(app, std::move(req), std::move(auth), access, *host);
          },
          io);

      // (http-request METHOD URL [OPTS]) / (http-request-async ...) — the GENERAL verb: any
      // method with an options dict OPTS carrying query/headers/body/form/auth/capture_auth (see
      // apply_http_options). It resumes with the same reply dict as (http-get).
      se::register_async_fn(
          env, *host, "http-request",
          [&app, access, host](std::span<const se::value_t> args) -> se::async_work {
            RequestAuth auth;
            cvc::net::HttpRequest req = build_method_request(args, auth);
            check_request("http-request", req, auth, access);
            return http_work(app, std::move(req), std::move(auth), access, *host);
          },
          io);
    }

    // (fetch URI [BASE]) / (fetch-async URI [BASE]) — the GENERIC async resolver over ANY
    // registered scheme (file/state/cvc/http), so an ari program async-loads any URI without
    // blocking the scheduler thread. Reply dict: { ok body(bytes) url error }. An http(s) URI goes
    // through the registered handler, which carries the host's policy (enable_net). A program whose
    // principal has a policy of its own (a mounted document's, docs/roadmap/ARIADNE_SHELL.md 4.12)
    // is held to that one first: what it may not reach is not fetched, whatever the launcher's
    // allows.
    const std::shared_ptr<const cvc::net::NetPolicy> own_policy =
        access.policy != base.policy ? access.policy : nullptr;
    se::register_async_fn(
        env, *host, "fetch",
        [&app, host, own_policy, access](std::span<const se::value_t> args) {
          // Bound before the host turned the network off, it raises, as the request verbs do.
          if (!is_live(access))
            throw std::runtime_error("fetch: the host has turned the network off");
          if (own_policy && !args.empty())
            if (const std::string *u = std::get_if<std::string>(&args[0].v)) {
              const std::string scheme = parse_uri(*u).scheme;
              std::string why;
              if ((scheme == "http" || scheme == "https") &&
                  !own_policy->allows_request(*u, &why)) {
                UriResult refused;
                refused.canonical = *u;
                refused.error = "fetch: " + why;
                se::async_work work;
                work.kernel = [refused](se::async_call &) { return marshal_uri_result(refused); };
                return work;
              }
            }
          return uri_fetch_work(app, args, *host);
        },
        io);

    // (ws-*) — WebSocket clients, where this build has a backend (libcurl with ws, a browser).
    if (have_ws)
      register_ws_verbs(env, *host, ws_table, access, io);

    // (net-*) — TCP and TLS sockets, natively (not in a browser, which has no sockets).
    if (sockets)
      register_socket_verbs(env, *host, *sockets, app, access, ictx.root_path, io);

    register_net_verbs(env, access);
  };
  register_action_intrinsics(app, std::move(requests), se::provider_affinity::any);
  // The second, host_proxied: (open-url), whose effect is a tab in the user's browser. Its
  // one-a-second clock is the app's (OpenUrlLimit), so every program the app builds shares it.
  register_action_intrinsics(
      app,
      [&app, base, access_for, &open_limit](std::shared_ptr<se::environment> env,
                                            se::intrinsics_context &ictx) {
        if (is_live(base))
          register_open_url(app, env, access_for(ictx), open_limit);
      },
      se::provider_affinity::host_proxied);
  // (http-upload URL FILE [OPTS]) / (http-upload-async ...) — send a file the user picked
  // (file-pick, files.h), in one request or in chunks it can resume. Its own provider, `any` as the
  // requests are: the app's picked files lock (PickedFiles), its progress path is under the
  // program's root as the context names it (ictx.root_path: no tree walk on a worker), and the
  // program parks on its own host (ictx.host), a started upload keeping the host's finisher.
  if (have_http)
    register_action_intrinsics(
        app,
        [&app, base, access_for, io](std::shared_ptr<se::environment> env,
                                     se::intrinsics_context &ictx) {
          if (!is_live(base))
            return;
          const NetAccess access = access_for(ictx);
          se::async_host *host = ictx.host;
          const std::string root = ictx.root_path;
          cvc::app *const app_ptr = &app;
          se::register_async_fn(
              env, *host, "http-upload",
              [app_ptr, host, access, root](std::span<const se::value_t> args) -> se::async_work {
                UploadPlan plan = build_upload(args, *app_ptr, root);
                check_request("http-upload", plan.base, plan.auth, access);
                return http_upload_work(std::move(plan), access, *host, app_ptr);
              },
              io);
        },
        se::provider_affinity::any);
}

} // namespace ariadne
} // namespace cvc
