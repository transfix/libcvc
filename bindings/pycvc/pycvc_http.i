// pycvc_http.i — cvc::net's HTTP client (inc/cvc/net/http_client.h) and the NetPolicy its checked
// send takes (inc/cvc/net/net_policy.h), in pycvc as they are in C++.
//
// What Python needs beyond the C++, no more:
//
//  * NAMES. cvc::net::send is http_send: http_send(app, req), http_send(app, req, policy), and
//    the same through a client of Python's own, http_send(client, req[, policy]).
//  * BYTES. HttpRequest.body takes bytes, a bytes-like object or a str (sent as UTF-8);
//    HttpResponse.body reads as bytes. Header lines are str.
//  * THE GIL. http_send and HttpClient.send release it while the request runs.
//  * make_http_client(options) is an HttpClient of the compiled backend set up as `options` says
//    (HttpClientOptions.ca_pem: the PEM certificates https servers are verified against, in place
//    of the system's). Where C++ returns null with an error, it raises RuntimeError with that
//    error. http_client(app) is the app's own. A client is used through http_send(client, ...)
//    or its send(); set_http_client (which takes ownership) stays C++.
//  * NetPolicy(text="") is a policy parsed from a policy file's text ("allow https://tx.wtf", one
//    directive a line; ValueError with the parse error); allow(spec) adds one origin
//    ("https://tx.wtf", ValueError when it does not parse); allows_url(url) and
//    allows_request(url) answer as C++ does.
//  * HttpRequest's `cancelled` and `address_refusal` (std::function) stay C++: a request ends at
//    its timeouts.
//  * The structs take any of their members as keywords.
//
// %include'd from pycvc.i. NOTE: a SWIG interface file — do NOT run clang-format.

%{
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>

#include <memory>
#include <stdexcept>
#include <string>
%}

PYCVC_DEFAULT_EXCEPTION

%shared_ptr(cvc::net::HttpClient)
%rename(http_send) cvc::net::send;
// NetPolicy(text) and allow(spec) raise ValueError for what does not parse.
%exception cvc::net::NetPolicy::NetPolicy {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  }
}
%exception cvc::net::NetPolicy::allow {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  }
}

// The requests release the GIL (an in-process server, or any other Python thread, keeps going).
%define PYCVC_HTTP_NOGIL(NAME)
%exception NAME {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%enddef
PYCVC_HTTP_NOGIL(cvc::net::send)
PYCVC_HTTP_NOGIL(cvc::net::HttpClient::send)

%naturalvar cvc::net::HttpRequest::headers;
%naturalvar cvc::net::HttpResponse::headers;

namespace cvc {
class app;
namespace net {
// The members that cross as they are; body is below.
struct HttpRequest {
  std::string url;
  std::string method;
  std::vector<std::string> headers;
  bool follow_redirects;
  std::size_t max_bytes;
  long connect_timeout_secs;
  long timeout_secs;
  long max_redirects;
  std::string user_agent;
};
struct HttpResponse {
  bool ok;
  long status;
  std::string canonical_url;
  std::vector<std::string> headers;
  std::string error;
};
struct HttpClientOptions {
  std::string ca_pem;
};

%nodefaultctor HttpClient;
class HttpClient {
public:
  virtual ~HttpClient();
  virtual HttpResponse send(const HttpRequest &req) = 0;
  virtual bool starts_async() const;
  virtual bool is_real() const;
  virtual bool follows_redirects_itself() const;
  virtual bool checks_addresses() const;
  virtual bool keeps_same_origin_rule() const;
};

class NetPolicy {
public:
  bool allows_any_https() const;
};

HttpResponse send(cvc::app &app, const HttpRequest &req);
HttpResponse send(cvc::app &app, const HttpRequest &req, const NetPolicy &policy);
HttpResponse send(HttpClient &client, const HttpRequest &req);
HttpResponse send(HttpClient &client, const HttpRequest &req, const NetPolicy &policy);
std::shared_ptr<HttpClient> http_client(cvc::app &app);
std::string response_header(const std::vector<std::string> &lines, const std::string &name);
bool have_http_backend();
} // namespace net
} // namespace cvc


%extend cvc::net::HttpRequest {
  PyObject *_get_body() const {
    return PyBytes_FromStringAndSize($self->body.data(),
                                     static_cast<Py_ssize_t>($self->body.size()));
  }
  void _set_body(std::string_view bytes) { $self->body.assign(bytes.data(), bytes.size()); }
  %pythoncode %{
    body = property(_get_body, _set_body,
                    doc="The request's body (bytes; a str is sent as UTF-8); empty for a GET.")

    def __repr__(self):
        return f"HttpRequest(method={self.method or 'GET'!r}, url={self.url!r})"
  %}
}

%extend cvc::net::HttpResponse {
  PyObject *_get_body() const {
    return PyBytes_FromStringAndSize($self->body.data(),
                                     static_cast<Py_ssize_t>($self->body.size()));
  }
  %pythoncode %{
    body = property(_get_body, doc="The response's body (bytes).")

    def header(self, name):
        """The first header line named ``name`` (case-insensitive), trimmed; "" when none."""
        return response_header(self.headers, name)

    def __repr__(self):
        return (f"HttpResponse(ok={self.ok}, status={self.status}, "
                f"bytes={len(self.body)}, error={self.error!r})")
  %}
}

%extend cvc::net::NetPolicy {
  NetPolicy(const std::string &text = std::string()) {
    auto *p = new cvc::net::NetPolicy();
    std::string error;
    if (!text.empty() && !cvc::net::parse_net_policy(text, *p, &error)) {
      delete p;
      throw std::invalid_argument("NetPolicy: " + error);
    }
    return p;
  }
  void allow(const std::string &spec) {
    std::string error;
    const auto o = cvc::net::parse_origin_spec(spec, &error);
    if (!o)
      throw std::invalid_argument("NetPolicy.allow: " + error);
    $self->allow(*o);
  }
  bool allows_url(const std::string &url) const { return $self->allows_url(url); }
  bool allows_request(const std::string &url) const { return $self->allows_request(url); }
  std::vector<std::string> allowed() const {
    std::vector<std::string> out;
    for (const auto &o : $self->allowed())
      out.push_back(o.str());
    return out;
  }
}

%inline %{
namespace pycvc {
// make_http_client: RuntimeError with C++'s error where it returns null.
std::shared_ptr<cvc::net::HttpClient> make_http_client(const cvc::net::HttpClientOptions &options) {
  std::string error;
  std::unique_ptr<cvc::net::HttpClient> c = cvc::net::make_http_client(options, &error);
  if (!c)
    throw std::runtime_error("make_http_client: " +
                             (error.empty() ? std::string("this build cannot") : error));
  return std::shared_ptr<cvc::net::HttpClient>(std::move(c));
}
} // namespace pycvc
%}

%pythoncode %{
for _c in (HttpRequest, HttpClientOptions):
    _net_keywords(_c)
del _c
%}
