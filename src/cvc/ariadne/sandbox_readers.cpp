/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_readers.cpp — a sandboxed mount's data decoded in its own process (sandbox_readers.h).

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/sandbox.h> // kSandboxStateNodes
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/model/model.h>
#include <cvc/state/state.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <typeinfo>
#include <utility>

#if defined(CVC_SANDBOX_PROCESSES) && !defined(__EMSCRIPTEN__)
#include <cvc/state/state_transport_pipe.h>
#define CVC_SANDBOX_READERS_PIPE 1
#endif

namespace se = cvc::state_exec;

namespace cvc::ariadne {

namespace {

constexpr std::uint64_t kNoCap = std::numeric_limits<std::uint64_t>::max();
// The most bytes of one file the sandbox process pulls (the data store's own cap is larger; the
// process's memory cap ends it first).
constexpr std::uint64_t kFileMax = std::uint64_t{2} << 30;
// The store node's own keys, which no output may name (DataStore::set_output says the same).
// Constant data: a std::set here would be process-wide writable state.
constexpr std::string_view kStoreKeys[] = {"status", "error", "progress",  "bytes",
                                           "sha256", "uri",   "canonical", "as",
                                           "size",   "rev",   "files"};

// Views into `v`, which must outlive them (never a temporary: sandbox_field returns one).
const std::string *string_of(const se::value_t &v) { return std::get_if<std::string>(&v.v); }
const std::string *string_of(const se::value_t &&) = delete;
const se::list_ptr *list_of(const se::value_t &v) { return std::get_if<se::list_ptr>(&v.v); }
const se::list_ptr *list_of(const se::value_t &&) = delete;

// An output's name under the store node: words joined by '.', none empty, the first not one of the
// store's own keys. "" when it is one, else why not.
std::string output_path_refusal(const std::string &path) {
  if (path.empty() || path.size() > 1024)
    return "an output with a name of " + std::to_string(path.size()) + " characters";
  std::size_t at = 0;
  bool first = true;
  for (;;) {
    const std::size_t dot = path.find('.', at);
    const std::string word = path.substr(at, dot == std::string::npos ? dot : dot - at);
    if (word.empty())
      return "an output named '" + path + "', with an empty word";
    for (const char c : word)
      if (static_cast<unsigned char>(c) < 0x20)
        return "an output named with a control character";
    if (first &&
        std::find(std::begin(kStoreKeys), std::end(kStoreKeys), word) != std::end(kStoreKeys))
      return "an output named '" + path + "', one of the store's own keys";
    first = false;
    if (dot == std::string::npos)
      return std::string();
    at = dot + 1;
  }
}

// ── What crosses as a typed buffer ──

// The codec type of a decoder's output data, and whether the decoder held it by a shared_ptr; ""
// for a payload no buffer carries.
template <class T> bool held_as(const boost::any &a, bool &shared) {
  if (a.type() == typeid(T)) {
    shared = false;
    return true;
  }
  if (a.type() == typeid(std::shared_ptr<const T>) || a.type() == typeid(std::shared_ptr<T>)) {
    shared = true;
    return true;
  }
  return false;
}

std::string payload_type(const boost::any &a, bool &shared) {
  if (a.type() == typeid(DataBytes) || a.type() == typeid(std::shared_ptr<std::string>)) {
    shared = true;
    return kSandboxBytes;
  }
  if (held_as<cvc::volume>(a, shared))
    return "cvc::volume";
  if (held_as<cvc::geometry>(a, shared))
    return "cvc::geometry";
  if (held_as<cvc::image>(a, shared))
    return "cvc::image";
  if (held_as<cvc::point_classes>(a, shared))
    return "cvc::point_classes";
  if (held_as<cvc::contour_stack>(a, shared))
    return "cvc::contour_stack";
  if (held_as<cvc::height_field>(a, shared))
    return "cvc::height_field";
  if (held_as<cvc::model>(a, shared))
    return "cvc::model";
  return std::string();
}

// The decoded T in `v` (as its codec returns it), held as the decoder held it.
template <class T> boost::any as_held(boost::any v, bool shared) {
  if (!shared)
    return v;
  return boost::any(
      std::shared_ptr<const T>(std::make_shared<T>(std::move(boost::any_cast<T &>(v)))));
}

boost::any held_payload(const std::string &type, boost::any v, bool shared) {
  if (type == "cvc::volume")
    return as_held<cvc::volume>(std::move(v), shared);
  if (type == "cvc::geometry")
    return as_held<cvc::geometry>(std::move(v), shared);
  if (type == "cvc::image")
    return as_held<cvc::image>(std::move(v), shared);
  if (type == "cvc::point_classes")
    return as_held<cvc::point_classes>(std::move(v), shared);
  if (type == "cvc::contour_stack")
    return as_held<cvc::contour_stack>(std::move(v), shared);
  if (type == "cvc::height_field")
    return as_held<cvc::height_field>(std::move(v), shared);
  if (type == "cvc::model")
    return as_held<cvc::model>(std::move(v), shared);
  throw std::runtime_error("a buffer of a type the shell does not take ('" + type + "')");
}

} // namespace

bool sandbox_readers_kind(const std::string &kind) {
  return kind == "decode" || kind == "picture" || kind == "decode.done";
}

// ── The shell's end ──

struct SandboxDecodeRoute::Impl {
  mutable std::mutex mu;
  std::weak_ptr<SandboxProcess> process;
  std::shared_ptr<SandboxBuffers> buffers; // the files offered to that process
  std::atomic<std::uint64_t> room{kNoCap};
  std::map<std::string, std::uint64_t> held; // by store node
  SandboxDecodeStats stats;
  std::uint64_t next_job = 0; // what names each decode to the process, for its decode.done
};

SandboxDecodeRoute::SandboxDecodeRoute() : m_(std::make_shared<Impl>()) {}

SandboxDecodeRoute::~SandboxDecodeRoute() { set_process(nullptr); }

void SandboxDecodeRoute::set_process(const std::shared_ptr<SandboxProcess> &process) {
  std::shared_ptr<SandboxBuffers> old;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    old = std::move(m_->buffers);
    m_->process = process;
#if defined(CVC_SANDBOX_READERS_PIPE)
    if (const std::shared_ptr<cvc::state_transport_pipe> t =
            process ? process->transport() : nullptr) {
      // Its chunks ride the pipe's ChunkRequest: the transport answers the process's requests
      // from what this offers, and this asks the process for its own. Neither holds the other.
      std::weak_ptr<cvc::state_transport_pipe> wt = t;
      m_->buffers = std::make_shared<SandboxBuffers>(
          [wt](const std::string &digest, std::vector<unsigned char> &out) {
            const std::shared_ptr<cvc::state_transport_pipe> pipe = wt.lock();
            return pipe &&
                   pipe->fetch_chunk(
                       digest, [&out](const std::string &,
                                      const std::vector<unsigned char> &bytes) { out = bytes; });
          },
          kNoCap); // the files are the store's bytes already: offering them copies nothing
      std::weak_ptr<SandboxBuffers> wb = m_->buffers;
      t->set_chunk_source([wb](const std::string &digest, std::vector<unsigned char> &out) {
        const std::shared_ptr<SandboxBuffers> b = wb.lock();
        return b && b->chunk(digest, out);
      });
    }
#endif
  }
  if (old)
    old->stop(); // a decode still pulling from the last process ends
}

void SandboxDecodeRoute::set_room(std::uint64_t bytes) {
  m_->room.store(bytes, std::memory_order_relaxed);
}

std::uint64_t SandboxDecodeRoute::room() const { return m_->room.load(std::memory_order_relaxed); }

std::uint64_t SandboxDecodeRoute::held_bytes() const {
  std::lock_guard<std::mutex> l(m_->mu);
  std::uint64_t n = 0;
  for (const auto &[node, bytes] : m_->held)
    n += bytes;
  return n;
}

SandboxDecodeStats SandboxDecodeRoute::stats() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->stats;
}

std::shared_ptr<SandboxBuffers> SandboxDecodeRoute::buffers() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->buffers;
}

namespace {

// Whatever comes back, or none, the process may drop what it offered for `job` once the shell is
// done with it.
struct DoneWith {
  SandboxProcess &p;
  const std::string &job;
  ~DoneWith() {
    p.send(
        se::make_dict({{"k", se::value_t(std::string("decode.done"))}, {"job", se::value_t(job)}}));
  }
};

// The process's reply to `msg`, or why there is none.
se::value_t ask_process(SandboxProcess &p, const se::value_t &msg) {
  const std::optional<se::value_t> reply = p.request(msg, kSandboxDecodeWait);
  if (!reply) {
    if (p.state() == SandboxState::stopped)
      throw std::runtime_error("its sandbox process stopped (" + p.reason() + ")");
    throw std::runtime_error("its sandbox process did not answer in " +
                             std::to_string(static_cast<int>(kSandboxDecodeWait)) + " s");
  }
  return *reply;
}

struct Output {
  std::string path, value;
  std::int64_t buffer = -1;
  bool shared = true;
};

// A decode's reply, pulled and checked: what writes its outputs.
struct Decoded {
  std::vector<Output> outputs;
  std::vector<SandboxBufferRef> refs;
  std::vector<std::string> bytes; // each buffer's, by index
  std::uint64_t total = 0;
};

std::vector<Output> read_outputs(const se::value_t &list, std::size_t buffers) {
  const se::list_ptr *items = list_of(list);
  if (!items || !*items)
    throw std::runtime_error("a decode reply whose outputs are not a list");
  if ((*items)->size() > kSandboxStateNodes)
    throw std::runtime_error(std::to_string((*items)->size()) + " outputs, past the " +
                             std::to_string(kSandboxStateNodes) + " a decode may write");
  std::vector<Output> out;
  out.reserve((*items)->size());
  std::vector<bool> named(buffers, false);
  for (const se::value_t &item : **items) {
    const se::list_ptr *e = list_of(item);
    const auto *path = e && *e && (*e)->size() == 4 ? string_of((**e)[0]) : nullptr;
    const auto *value = path ? string_of((**e)[1]) : nullptr;
    const auto *buffer = value ? std::get_if<std::int64_t>(&(**e)[2].v) : nullptr;
    const auto *held = buffer ? std::get_if<std::int64_t>(&(**e)[3].v) : nullptr;
    if (!held || (*held != 0 && *held != 1))
      throw std::runtime_error("a decode reply with a malformed output");
    if (std::string why = output_path_refusal(*path); !why.empty())
      throw std::runtime_error(why);
    if (*buffer < -1 || *buffer >= static_cast<std::int64_t>(buffers))
      throw std::runtime_error("an output naming buffer " + std::to_string(*buffer) + " of " +
                               std::to_string(buffers));
    if (*buffer >= 0) {
      if (named[static_cast<std::size_t>(*buffer)])
        throw std::runtime_error("two outputs naming buffer " + std::to_string(*buffer));
      named[static_cast<std::size_t>(*buffer)] = true;
    }
    out.push_back(Output{*path, *value, *buffer, *held == 1});
  }
  for (std::size_t i = 0; i < buffers; ++i)
    if (!named[i])
      throw std::runtime_error("buffer " + std::to_string(i) + ", which no output names");
  return out;
}

} // namespace

namespace {

// A decode of `spec`'s files in m's process: its reply pulled and checked, each buffer refused past
// `room` (what the mount may still take) and the kinds' caps, and m's stats counted. Throws
// std::runtime_error saying why.
std::shared_ptr<Decoded> pull_decode(const std::shared_ptr<SandboxDecodeRoute::Impl> &m,
                                     std::uint64_t room, const DataSpec &spec,
                                     const std::vector<cvc::archive::file> &files) {
  std::shared_ptr<SandboxProcess> p;
  std::shared_ptr<SandboxBuffers> b;
  std::string job;
  {
    std::lock_guard<std::mutex> l(m->mu);
    p = m->process.lock();
    b = m->buffers;
    ++m->stats.asked;
    job = std::to_string(++m->next_job);
  }
  const auto failed = [&m](const std::string &why) {
    std::lock_guard<std::mutex> l(m->mu);
    ++m->stats.failed;
    return std::runtime_error(why);
  };
  if (!p || !b || p->state() != SandboxState::running)
    throw failed("its sandbox process is not running");
  {
    const std::vector<std::string> caps = p->hello().capabilities;
    if (std::find(caps.begin(), caps.end(), kSandboxReadersCapability) == caps.end())
      throw failed("its sandbox process does not decode (its Hello names no readers)");
  }
  if (files.size() > kSandboxDecodeFiles)
    throw failed(std::to_string(files.size()) + " files, past the " +
                 std::to_string(kSandboxDecodeFiles) + " one decode sends");

  // The files, offered as they are (views of the store's bytes), until the decode is over.
  std::vector<std::uint64_t> offered;
  struct Release {
    SandboxBuffers &b;
    std::vector<std::uint64_t> &ids;
    ~Release() {
      for (const std::uint64_t id : ids)
        b.release(id);
    }
  } release{*b, offered};
  std::vector<se::value_t> entries;
  for (const cvc::archive::file &f : files) {
    SandboxBufferRef ref;
    std::string why;
    if (!f.bytes || !b->offer(kSandboxBytes, f.bytes, ref, why))
      throw failed("its file " + f.path + " was not offered (" + why + ")");
    offered.push_back(ref.id);
    entries.push_back(se::make_dict({{"path", se::value_t(f.path)}, {"buffer", ref.to_value()}}));
  }
  const se::value_t msg = se::make_dict({{"k", se::value_t(std::string("decode"))},
                                         {"job", se::value_t(job)},
                                         {"as", se::value_t(spec.as)},
                                         {"uri", se::value_t(spec.uri)},
                                         {"sandbox", se::value_t(spec.sandbox)},
                                         {"params", se::value_t(spec.params)},
                                         {"files", se::make_list(std::move(entries))}});
  const DoneWith done{*p, job};
  std::optional<se::value_t> reply;
  try {
    reply = ask_process(*p, msg);
  } catch (const std::exception &e) {
    throw failed(e.what());
  }
  const se::value_t error = sandbox_field(*reply, "error");
  if (const auto *words = string_of(error))
    throw failed(*words); // the decoder's own words, as it would have said them here

  auto d = std::make_shared<Decoded>();
  std::string why;
  SandboxBufferRef state;
  if (!SandboxBufferRef::from_value(sandbox_field(*reply, "state"), state, why))
    throw failed("a decode reply with " + why);
  if (state.type != kSandboxBytes)
    throw failed("a decode reply whose outputs are not bytes ('" + state.type + "')");
  const se::value_t buffers = sandbox_field(*reply, "buffers");
  const se::list_ptr *refs = list_of(buffers);
  if (!refs || !*refs)
    throw failed("a decode reply with no buffers list");
  if ((*refs)->size() > kSandboxDecodeBuffers)
    throw failed("a decode reply with " + std::to_string((*refs)->size()) + " buffers, past the " +
                 std::to_string(kSandboxDecodeBuffers) + " it may name");
  for (const se::value_t &r : **refs) {
    SandboxBufferRef ref;
    if (!SandboxBufferRef::from_value(r, ref, why))
      throw failed("a decode reply with " + why);
    d->refs.push_back(std::move(ref));
  }

  // The outputs' names and values, then each buffer: refused past what the mount may still take.
  const cvc::buffer_caps caps = cvc::sandbox_buffer_caps();
  std::string list;
  if (!b->pull(state, std::min(room, kSandboxDecodeStateMax), caps, list, why))
    throw failed(why);
  room -= std::min(room, static_cast<std::uint64_t>(list.size()));
  se::value_t outputs;
  try {
    outputs = se::decode_cbor(list);
  } catch (const std::exception &e) {
    throw failed(std::string("a decode reply whose outputs are not CBOR (") + e.what() + ")");
  }
  list = std::string();
  try {
    d->outputs = read_outputs(outputs, d->refs.size());
  } catch (const std::exception &e) {
    throw failed(e.what());
  }
  for (const Output &o : d->outputs)
    if (o.buffer >= 0 && d->refs[static_cast<std::size_t>(o.buffer)].type == kSandboxBytes &&
        !o.shared)
      throw failed("an output '" + o.path + "' of bytes not held as the store holds bytes");
  d->bytes.resize(d->refs.size());
  for (std::size_t i = 0; i < d->refs.size(); ++i) {
    if (!b->pull(d->refs[i], room, caps, d->bytes[i], why))
      throw failed(why);
    room -= d->bytes[i].size();
    d->total += d->bytes[i].size();
  }
  {
    std::lock_guard<std::mutex> l(m->mu);
    ++m->stats.decoded;
    m->stats.bytes += d->total;
  }

  return d;
}

} // namespace

DataDecoder SandboxDecodeRoute::decode(const DataSpec &spec,
                                       const std::vector<cvc::archive::file> &files) {
  const std::shared_ptr<Decoded> d = pull_decode(m_, room(), spec, files);
  const std::shared_ptr<Impl> m = m_;

  // Written as the decoder would have written them, under the store node, holding the app.
  return [d, wm = std::weak_ptr<Impl>(m)](DataDecode &out) {
    cvc::state_codec_registry codecs;
    cvc::register_volume_geometry_codecs(out.app, codecs);
    std::set<std::string> fresh; // each output's first word, cleared before it is written
    for (const Output &o : d->outputs) {
      const std::string top = o.path.substr(0, o.path.find('.'));
      if (fresh.insert(top).second)
        out.out(top).reset();
    }
    for (const Output &o : d->outputs) {
      cvc::state &n = out.out(o.path);
      if (o.buffer >= 0) {
        const std::size_t i = static_cast<std::size_t>(o.buffer);
        const std::string &type = d->refs[i].type;
        std::string bytes = std::move(d->bytes[i]);
        if (type == kSandboxBytes) {
          n.data(boost::any(DataBytes(std::make_shared<const std::string>(std::move(bytes)))));
        } else {
          std::vector<unsigned char> v(bytes.begin(), bytes.end());
          bytes = std::string();
          n.data(held_payload(type, codecs.decode(type, v), o.shared));
        }
      }
      n.value(o.value);
    }
    if (const std::shared_ptr<Impl> m = wm.lock()) {
      std::lock_guard<std::mutex> l(m->mu);
      m->held[out.node] = d->total;
    }
  };
}

DataDecodeRoute SandboxDecodeRoute::route_of(const std::shared_ptr<SandboxDecodeRoute> &route) {
  return [w = std::weak_ptr<SandboxDecodeRoute>(route)](
             const DataSpec &spec, const std::vector<cvc::archive::file> &files) {
    const std::shared_ptr<SandboxDecodeRoute> r = w.lock();
    if (!r)
      throw std::runtime_error("its sandbox process is not running");
    return r->decode(spec, files);
  };
}

SceneSourceDecoded SandboxDecodeRoute::scene_source(cvc::app &app, const SceneSourceAsk &ask) {
  SceneSourceDecoded out;
  // Its node's, in held, by key and kind: a node's mesh and its clips' model are both held.
  const std::string held_as = "scene." + ask.node + "." + ask.key + "." + ask.as;
  if (ask.as == "picture") {
    // As a widget's picture is decoded there (picture()), at the full size the caps allow: a
    // texture is sampled, not fitted to a box.
    media::PictureAsk pa;
    pa.max_px = pa.decode.max_side;
    media::PictureDecoded pic = picture(ask.bytes, pa);
    if (!pic.error.empty())
      throw std::runtime_error(pic.error);
    if (pic.frames.empty())
      throw std::runtime_error("its sandbox process sent no picture");
    auto img = std::make_shared<const cvc::image>(std::move(pic.frames.front()));
    std::lock_guard<std::mutex> l(m_->mu);
    m_->held[held_as] = static_cast<std::uint64_t>(img->width()) * img->height() * 4;
    out.picture = std::move(img);
    return out;
  }
  // The one output each kind's decoder writes its object at, and its type. SH17d-6c a molecule's
  // surface comes back as a mesh does; SH17d-6d a DEM's samples as a volume, a model as one;
  // contour_lab's contours as a contour stack.
  struct Kind {
    const char *as, *at, *type;
  };
  static constexpr Kind kKinds[] = {
      {"mesh", "geometry", "cvc::geometry"}, {"molecule_surface", "geometry", "cvc::geometry"},
      {"volume", "volume", "cvc::volume"},   {"dem", "volume", "cvc::volume"},
      {"model", "model", "cvc::model"},      {"contour_stack", "contours", "cvc::contour_stack"}};
  const Kind *kind = nullptr;
  for (const Kind &k : kKinds)
    if (ask.as == k.as)
      kind = &k;
  if (!kind)
    throw std::runtime_error("a scene source asked for as '" + ask.as +
                             "' (a mesh, a volume, a picture, a molecule_surface, a model, a dem "
                             "or a contour_stack)");
  if (!ask.bytes)
    throw std::runtime_error("no bytes to decode");
  std::vector<cvc::archive::file> files{cvc::archive::file{ask.name, ask.bytes}};
  for (const auto &[name, bytes] : ask.beside) {
    if (!bytes)
      throw std::runtime_error("no bytes to decode of " + name);
    files.push_back(cvc::archive::file{name, bytes});
  }
  if (ask.params.size() > kSandboxDecodeParams)
    throw std::runtime_error("params of " + std::to_string(ask.params.size()) +
                             " bytes, past the " + std::to_string(kSandboxDecodeParams) +
                             " a decode sends");
  DataSpec spec;
  spec.as = ask.as;
  spec.uri = ask.uri;
  spec.sandbox = ask.sandbox; // a sandboxed document's model is a stranger's there too
  spec.params = ask.params;
  const std::shared_ptr<Decoded> d = pull_decode(m_, room(), spec, files);
  files.clear();
  const std::string at = kind->at, type = kind->type;
  const auto o = std::find_if(d->outputs.begin(), d->outputs.end(),
                              [&at](const Output &x) { return x.path == at && x.buffer >= 0; });
  if (o == d->outputs.end())
    throw std::runtime_error("its sandbox process sent no " + at);
  const std::size_t i = static_cast<std::size_t>(o->buffer);
  if (d->refs[i].type != type)
    throw std::runtime_error("its sandbox process sent " + at + " as '" + d->refs[i].type +
                             "', not '" + type + "'");
  cvc::state_codec_registry codecs;
  cvc::register_volume_geometry_codecs(app, codecs);
  std::vector<unsigned char> v(d->bytes[i].begin(), d->bytes[i].end());
  d->bytes[i] = std::string();
  const boost::any held = held_payload(type, codecs.decode(type, v), true);
  if (type == "cvc::geometry")
    out.mesh = boost::any_cast<std::shared_ptr<const cvc::geometry>>(held);
  else if (type == "cvc::volume")
    out.volume = boost::any_cast<std::shared_ptr<const cvc::volume>>(held);
  else if (type == "cvc::contour_stack")
    out.contours = boost::any_cast<std::shared_ptr<const cvc::contour_stack>>(held);
  else
    out.model = boost::any_cast<std::shared_ptr<const cvc::model>>(held);
  std::lock_guard<std::mutex> l(m_->mu);
  m_->held[held_as] = d->total;
  return out;
}

SceneSourceRoute
SandboxDecodeRoute::scene_route_of(const std::shared_ptr<SandboxDecodeRoute> &route) {
  return [w = std::weak_ptr<SandboxDecodeRoute>(route)](cvc::app &app, const SceneSourceAsk &ask) {
    const std::shared_ptr<SandboxDecodeRoute> r = w.lock();
    if (!r)
      throw std::runtime_error("its sandbox process is not running");
    return r->scene_source(app, ask);
  };
}

media::PictureDecoded SandboxDecodeRoute::picture(std::shared_ptr<const std::string> bytes,
                                                  const media::PictureAsk &ask) {
  std::shared_ptr<SandboxProcess> p;
  std::shared_ptr<SandboxBuffers> b;
  std::string job;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    p = m_->process.lock();
    b = m_->buffers;
    ++m_->stats.asked;
    job = std::to_string(++m_->next_job);
  }
  media::PictureDecoded out;
  try {
    if (!p || !b || p->state() != SandboxState::running)
      throw std::runtime_error("its sandbox process is not running");
    {
      const std::vector<std::string> caps = p->hello().capabilities;
      if (std::find(caps.begin(), caps.end(), kSandboxPicturesCapability) == caps.end())
        throw std::runtime_error(
            "its sandbox process does not decode pictures (its Hello names no pictures)");
    }
    if (!bytes || bytes->empty())
      throw std::runtime_error("no image data"); // decode_image's words
    if (bytes->size() > ask.decode.max_bytes)
      throw std::runtime_error("the image file is too large (" + std::to_string(bytes->size()) +
                               " bytes)");
    SandboxBufferRef ref;
    std::string why;
    if (!b->offer(kSandboxBytes, std::move(bytes), ref, why))
      throw std::runtime_error("its bytes were not offered (" + why + ")");
    struct Release {
      SandboxBuffers &b;
      std::uint64_t id;
      ~Release() { b.release(id); }
    } release{*b, ref.id};
    const se::value_t msg = se::make_dict(
        {{"k", se::value_t(std::string("picture"))},
         {"job", se::value_t(job)},
         {"buffer", ref.to_value()},
         {"max_px", se::value_t(std::int64_t{ask.max_px})},
         {"max_side", se::value_t(std::int64_t{ask.decode.max_side})},
         {"max_pixels", se::value_t(static_cast<std::int64_t>(ask.decode.max_pixels))},
         {"max_bytes", se::value_t(static_cast<std::int64_t>(ask.decode.max_bytes))}});
    const DoneWith done{*p, job};
    const se::value_t reply = ask_process(*p, msg);
    const se::value_t error = sandbox_field(reply, "error");
    if (const auto *words = string_of(error))
      throw std::runtime_error(*words); // the decoder's own words

    const se::value_t frames_v = sandbox_field(reply, "frames"),
                      delays_v = sandbox_field(reply, "delays");
    const se::list_ptr *frames = list_of(frames_v);
    const se::list_ptr *delays = list_of(delays_v);
    if (!frames || !*frames || !delays || !*delays)
      throw std::runtime_error("a picture reply with no frames or delays list");
    if ((*frames)->empty() || (*frames)->size() > kSandboxPictureFrames)
      throw std::runtime_error("a picture reply with " + std::to_string((*frames)->size()) +
                               " frames, not 1 to " + std::to_string(kSandboxPictureFrames));
    if ((*frames)->size() > 1 ? (*delays)->size() != (*frames)->size() : !(*delays)->empty())
      throw std::runtime_error("a picture reply with " + std::to_string((*frames)->size()) +
                               " frames and " + std::to_string((*delays)->size()) + " delays");
    for (const se::value_t &d : **delays) {
      const auto *ms = std::get_if<std::int64_t>(&d.v);
      if (!ms || *ms < 0 || *ms > std::numeric_limits<int>::max())
        throw std::runtime_error("a picture reply with a malformed delay");
      out.delays_ms.push_back(static_cast<int>(*ms));
    }
    // Each frame refused past the long side asked for, the kind's caps and what is left of the
    // memory cap, before any chunk of it is asked for.
    cvc::buffer_caps caps = cvc::sandbox_buffer_caps();
    const int side =
        ask.max_px > 0 ? std::min(ask.max_px, ask.decode.max_side) : ask.decode.max_side;
    caps.max_side = std::min<std::uint64_t>(caps.max_side, static_cast<std::uint64_t>(side));
    caps.max_pixels = std::min<std::uint64_t>(caps.max_pixels, ask.decode.max_pixels);
    std::uint64_t room = this->room(), total = 0;
    for (const se::value_t &f : **frames) {
      SandboxBufferRef fr;
      if (!SandboxBufferRef::from_value(f, fr, why))
        throw std::runtime_error("a picture reply with " + why);
      if (fr.type != "cvc::image")
        throw std::runtime_error("a picture reply with a frame of type '" + fr.type + "'");
      std::string got;
      if (!b->pull(fr, room, caps, got, why))
        throw std::runtime_error(why);
      room -= got.size();
      total += got.size();
      const std::vector<unsigned char> v(got.begin(), got.end());
      got = std::string();
      out.frames.push_back(cvc::image_from_codec(v));
    }
    std::lock_guard<std::mutex> l(m_->mu);
    ++m_->stats.decoded;
    ++m_->stats.pictures;
    m_->stats.bytes += total;
  } catch (const std::exception &e) {
    out = media::PictureDecoded{};
    out.error = e.what();
    std::lock_guard<std::mutex> l(m_->mu);
    ++m_->stats.failed;
  }
  return out;
}

media::PictureRoute
SandboxDecodeRoute::picture_route_of(const std::shared_ptr<SandboxDecodeRoute> &route) {
  return [w = std::weak_ptr<SandboxDecodeRoute>(route)](std::shared_ptr<const std::string> bytes,
                                                        const media::PictureAsk &ask) {
    const std::shared_ptr<SandboxDecodeRoute> r = w.lock();
    if (!r) {
      media::PictureDecoded none;
      none.error = "its sandbox process is not running";
      return none;
    }
    return r->picture(std::move(bytes), ask);
  };
}

// ── The shell's decode-only process (SH17d-4b) ──

struct SandboxDecodeOnly::Impl {
  using clock = std::chrono::steady_clock;
  static SandboxOptions decode_only(SandboxOptions o) {
    o.extra_args.emplace_back("--decode");
    o.max_processes = 2; // one closing, and the next starting
    return o;
  }
  Impl(SandboxOptions o, double idle) : launcher(decode_only(std::move(o))), idle(idle) {}

  SandboxLauncher launcher;
  const double idle;
  const std::shared_ptr<SandboxDecodeRoute> route = std::make_shared<SandboxDecodeRoute>();
  mutable std::mutex mu;
  std::shared_ptr<SandboxProcess> process;
  int started = 0;
  int busy = 0;           // pictures in progress
  clock::time_point last; // the last picture asked for, or ended
};

SandboxDecodeOnly::SandboxDecodeOnly(SandboxOptions options, double idle_seconds)
    : m_(std::make_shared<Impl>(std::move(options), idle_seconds)) {}

SandboxDecodeOnly::~SandboxDecodeOnly() {
  m_->route->set_process(nullptr); // its launcher, going with it, closes its process
}

media::PictureDecoded SandboxDecodeOnly::picture(std::shared_ptr<const std::string> bytes,
                                                 const media::PictureAsk &ask) {
  const std::shared_ptr<Impl> m = m_;
  std::shared_ptr<SandboxProcess> p;
  std::string why;
  {
    std::lock_guard<std::mutex> l(m->mu);
    if (m->process && m->process->state() == SandboxState::stopped) {
      m->process.reset(); // stopped on its own: another is started
      m->route->set_process(nullptr);
    }
    if (!m->process) {
      m->process = m->launcher.start(kSandboxDecodeOnlyApp, &why);
      if (m->process) {
        ++m->started;
        m->route->set_process(m->process);
      }
    }
    p = m->process;
    ++m->busy;
    m->last = Impl::clock::now();
  }
  struct Done {
    Impl &m;
    ~Done() {
      std::lock_guard<std::mutex> l(m.mu);
      --m.busy;
      m.last = Impl::clock::now();
    }
  } done{*m};
  media::PictureDecoded out;
  if (!p) {
    out.error = "the decode-only process did not start (" + why + ")";
    return out;
  }
  // Until its Hello: the launcher stops one that sends none within its time.
  p->wait(SandboxState::running, m->launcher.options().hello_timeout + 1.0);
  if (p->state() != SandboxState::running) {
    out.error = "the decode-only process stopped (" +
                (p->reason().empty() ? std::string("it never answered") : p->reason()) + ")";
    return out;
  }
  const std::vector<std::string> caps = p->hello().capabilities;
  if (std::find(caps.begin(), caps.end(), kSandboxDecodeOnlyCapability) == caps.end()) {
    p->close();
    out.error = "ari-sandbox did not start decode-only (its Hello names no decode-only)";
    return out;
  }
  return m->route->picture(std::move(bytes), ask);
}

media::PictureRoute
SandboxDecodeOnly::picture_route_of(const std::shared_ptr<SandboxDecodeOnly> &d) {
  return [w = std::weak_ptr<SandboxDecodeOnly>(d)](std::shared_ptr<const std::string> bytes,
                                                   const media::PictureAsk &ask) {
    const std::shared_ptr<SandboxDecodeOnly> r = w.lock();
    if (!r) {
      media::PictureDecoded none;
      none.error = "the decode-only process is closed";
      return none;
    }
    return r->picture(std::move(bytes), ask);
  };
}

void SandboxDecodeOnly::close_idle() {
  std::shared_ptr<SandboxProcess> p;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    if (!m_->process || m_->busy > 0)
      return;
    const bool gone = m_->process->state() == SandboxState::stopped;
    const double quiet = std::chrono::duration<double>(Impl::clock::now() - m_->last).count();
    if (!gone && quiet < m_->idle)
      return;
    p = std::move(m_->process);
    m_->route->set_process(nullptr);
  }
  p->close();
}

std::shared_ptr<SandboxProcess> SandboxDecodeOnly::process() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->process;
}

int SandboxDecodeOnly::started() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->started;
}

SandboxDecodeStats SandboxDecodeOnly::stats() const { return m_->route->stats(); }

// ── The sandbox process's end ──

struct SandboxReaders::Impl {
  struct Job {
    std::thread worker;
    std::atomic<bool> done{false};
    bool cancelled = false, released = false;
    std::vector<std::uint64_t> offers;
  };

  Impl(Send s, SandboxBuffers::Fetch f) : send(std::move(s)), buffers(std::move(f)) {}

  Send send;
  SandboxBuffers buffers;
  cvc::app app;
  // `mu` holds the jobs (by the shell's job name) and the tamper; `decode_mu` lets one decoder
  // run at a time, as the store runs them.
  std::mutex mu;
  std::mutex decode_mu;
  std::map<std::string, std::shared_ptr<Job>> jobs;
  std::function<void(const std::string &, std::string &)> tamper;
  std::uint64_t scratch = 0;

  void reap() { // join the decodes that are over (caller holds mu)
    for (auto it = jobs.begin(); it != jobs.end();) {
      if (it->second->done && it->second->released) {
        if (it->second->worker.joinable())
          it->second->worker.join();
        it = jobs.erase(it);
      } else {
        ++it;
      }
    }
  }

  void release(Job &job) { // caller holds mu
    for (const std::uint64_t id : job.offers)
      buffers.release(id);
    job.offers.clear();
    job.released = true;
  }

  void run(const std::shared_ptr<Job> &job, se::value_t id, DataSpec spec,
           std::vector<std::pair<std::string, SandboxBufferRef>> files);
  void run_picture(const std::shared_ptr<Job> &job, se::value_t id, SandboxBufferRef ref,
                   media::PictureAsk ask);
  // A job's end: what it offered kept for the shell's decode.done, and its reply (`fields`) sent,
  // unless the shell gave up on it, when what it offered goes now.
  void finish(const std::shared_ptr<Job> &job, se::value_t id, std::vector<std::uint64_t> offers,
              std::vector<std::pair<std::string, se::value_t>> fields);
};

void SandboxReaders::Impl::finish(const std::shared_ptr<Job> &job, se::value_t id,
                                  std::vector<std::uint64_t> offers,
                                  std::vector<std::pair<std::string, se::value_t>> fields) {
  bool reply = true;
  {
    std::lock_guard<std::mutex> l(mu);
    job->offers = std::move(offers);
    job->done = true;
    if (job->cancelled) { // the shell gave up on it: nothing waits
      release(*job);
      reply = false;
    }
  }
  if (reply) {
    fields.emplace_back("k", se::value_t(std::string("reply")));
    fields.emplace_back("id", std::move(id));
    send(se::make_dict(std::move(fields)));
  }
}

void SandboxReaders::Impl::run_picture(const std::shared_ptr<Job> &job, se::value_t id,
                                       SandboxBufferRef ref, media::PictureAsk ask) {
  std::vector<std::uint64_t> offers;
  std::vector<std::pair<std::string, se::value_t>> fields;
  try {
    std::string bytes, why;
    if (!buffers.pull(ref, ask.decode.max_bytes, cvc::buffer_caps{}, bytes, why))
      throw std::runtime_error("its bytes did not arrive (" + why + ")");
    media::PictureDecoded d = media::decode_picture(bytes.data(), bytes.size(), ask);
    bytes = std::string();
    if (d.frames.empty())
      throw std::runtime_error(d.error.empty() ? std::string("the image has no pixels") : d.error);
    std::function<void(const std::string &, std::string &)> tamper_now;
    {
      std::lock_guard<std::mutex> l(mu);
      tamper_now = tamper;
    }
    cvc::state_codec_registry codecs;
    cvc::register_volume_geometry_codecs(app, codecs);
    std::vector<se::value_t> frames, delays;
    for (const cvc::image &f : d.frames) {
      const std::vector<unsigned char> v = codecs.encode("cvc::image", boost::any(f));
      std::string s(v.begin(), v.end());
      if (tamper_now)
        tamper_now("cvc::image", s);
      SandboxBufferRef r;
      if (!buffers.offer("cvc::image", std::make_shared<const std::string>(std::move(s)), r, why))
        throw std::runtime_error("a frame was not offered (" + why + ")");
      offers.push_back(r.id);
      frames.push_back(r.to_value());
    }
    for (const int ms : d.delays_ms)
      delays.push_back(se::value_t(std::int64_t{ms}));
    fields = {{"frames", se::make_list(std::move(frames))},
              {"delays", se::make_list(std::move(delays))}};
  } catch (const std::exception &e) {
    for (const std::uint64_t o : offers)
      buffers.release(o);
    offers.clear();
    fields = {{"error", se::value_t(std::string(e.what()))}};
  }
  finish(job, std::move(id), std::move(offers), std::move(fields));
}

void SandboxReaders::Impl::run(const std::shared_ptr<Job> &job, se::value_t id, DataSpec spec,
                               std::vector<std::pair<std::string, SandboxBufferRef>> files) {
  std::vector<std::uint64_t> offers;
  std::vector<std::pair<std::string, se::value_t>> fields;
  std::string node;
  try {
    std::vector<cvc::archive::file> in;
    in.reserve(files.size());
    for (const auto &[path, ref] : files) {
      std::string bytes, why;
      if (!buffers.pull(ref, kFileMax, cvc::buffer_caps{}, bytes, why))
        throw std::runtime_error("its file " + path + " did not arrive (" + why + ")");
      in.push_back(cvc::archive::file{path, std::make_shared<const std::string>(std::move(bytes))});
    }
    std::lock_guard<std::mutex> one(decode_mu);
    node = "decode." + std::to_string(++scratch);
    run_data_decoder(app, spec, node, in);
    in.clear();

    // Its outputs: each node's name and value, and each one's data as a typed buffer.
    cvc::state_codec_registry codecs;
    cvc::register_volume_geometry_codecs(app, codecs);
    std::function<void(const std::string &, std::string &)> tamper_now;
    {
      std::lock_guard<std::mutex> l(mu);
      tamper_now = tamper;
    }
    std::vector<se::value_t> outputs, refs;
    const std::function<void(cvc::state &, const std::string &)> walk =
        [&](cvc::state &n, const std::string &rel) {
          for (const std::string &child : n.childNames()) {
            cvc::state &c = n(child);
            const std::string path = rel.empty() ? child : rel + "." + child;
            std::int64_t buffer = -1;
            bool shared = true;
            const boost::any data = c.data();
            if (!data.empty()) {
              const std::string type = payload_type(data, shared);
              if (type.empty())
                throw std::runtime_error("its output " + path + " holds a " + c.dataTypeName() +
                                         ", which no buffer carries");
              std::shared_ptr<const std::string> bytes;
              if (type == kSandboxBytes && data.type() == typeid(DataBytes) && !tamper_now) {
                bytes = boost::any_cast<DataBytes>(data);
              } else if (type == kSandboxBytes) {
                const auto *b = boost::any_cast<DataBytes>(&data);
                const auto *mb = boost::any_cast<std::shared_ptr<std::string>>(&data);
                std::string copy = b && *b ? **b : (mb && *mb ? **mb : std::string());
                if (tamper_now)
                  tamper_now(type, copy);
                bytes = std::make_shared<const std::string>(std::move(copy));
              } else {
                const std::vector<unsigned char> v = codecs.encode(type, data);
                std::string s(v.begin(), v.end());
                if (tamper_now)
                  tamper_now(type, s);
                bytes = std::make_shared<const std::string>(std::move(s));
              }
              SandboxBufferRef ref;
              std::string why;
              if (!buffers.offer(type, std::move(bytes), ref, why))
                throw std::runtime_error("its output " + path + " was not offered (" + why + ")");
              offers.push_back(ref.id);
              buffer = static_cast<std::int64_t>(refs.size());
              refs.push_back(ref.to_value());
            }
            outputs.push_back(
                se::make_list({se::value_t(path), se::value_t(c.value()), se::value_t(buffer),
                               se::value_t(std::int64_t{shared ? 1 : 0})}));
            walk(c, path);
          }
        };
    walk(cvc::state::instance(app)(node), std::string());
    cvc::state::instance(app)("decode").removeChild(node.substr(7)); // its objects go now

    std::string list = se::encode_cbor(se::make_list(std::move(outputs)));
    if (tamper_now)
      tamper_now("state", list);
    SandboxBufferRef state;
    std::string why;
    if (!buffers.offer(kSandboxBytes, std::make_shared<const std::string>(std::move(list)), state,
                       why))
      throw std::runtime_error("its outputs were not offered (" + why + ")");
    offers.push_back(state.id);
    fields = {{"state", state.to_value()}, {"buffers", se::make_list(std::move(refs))}};
  } catch (const std::exception &e) {
    for (const std::uint64_t o : offers)
      buffers.release(o);
    offers.clear();
    if (!node.empty())
      cvc::state::instance(app)("decode").removeChild(node.substr(7));
    fields = {{"error", se::value_t(std::string(e.what()))}};
  }
  finish(job, std::move(id), std::move(offers), std::move(fields));
}

SandboxReaders::SandboxReaders(Send send, SandboxBuffers::Fetch fetch)
    : m_(std::make_shared<Impl>(std::move(send), std::move(fetch))) {
  // SH17d-6c a scene source's molecule, made into its surface here.
  register_data_decoder(m_->app, "molecule_surface", [](DataDecode &d) {
    if (d.files.size() != 1 || !d.files.front().bytes)
      throw std::runtime_error("a molecule surface is made from one file");
    const cvc::archive::file &f = d.files.front();
    auto g = std::make_shared<const cvc::geometry>(molecule_surface_from_bytes(
        d.app, f.path, *f.bytes, molecule_surface_params_from_json(d.spec.params)));
    d.out("geometry").value(std::to_string(g->const_tris().size()));
    d.out("geometry").data(boost::any(std::shared_ptr<const cvc::geometry>(std::move(g))));
  });
  // SH17d-6d a scene node's model, read here for its clips, skins and morph targets.
  register_data_decoder(m_->app, "model", [](DataDecode &d) {
    if (d.files.size() != 1 || !d.files.front().bytes)
      throw std::runtime_error("a model is read from one file");
    const cvc::archive::file &f = d.files.front();
    auto m = std::make_shared<const cvc::model>(
        scene_model_from_bytes(d.app, f.path, *f.bytes, !d.spec.sandbox.empty()));
    d.out("model").value(std::to_string(m->clips.size()));
    d.out("model").data(boost::any(std::shared_ptr<const cvc::model>(std::move(m))));
  });
  // SH17d-6d a heightfield's DEM, its samples read here.
  register_data_decoder(m_->app, "dem", [](DataDecode &d) {
    if (d.files.size() != 1 || !d.files.front().bytes)
      throw std::runtime_error("a DEM is read from one file");
    const cvc::archive::file &f = d.files.front();
    auto v = std::make_shared<const cvc::volume>(dem_from_bytes(d.app, f.path, *f.bytes));
    d.out("volume").value(std::to_string(v->XDim()) + "x" + std::to_string(v->YDim()));
    d.out("volume").data(boost::any(std::shared_ptr<const cvc::volume>(std::move(v))));
  });
  // contour_lab's contours, read here from the first file and the files beside it, with its read
  // params. A format that does not read from memory is refused: no file is opened here.
  register_data_decoder(m_->app, "contour_stack", [](DataDecode &d) {
    if (d.files.empty())
      throw std::runtime_error("contours are read from a file");
    cvc::contour_files_in_memory files;
    for (const cvc::archive::file &f : d.files) {
      if (!f.bytes)
        throw std::runtime_error("contours' file " + f.path + " has no bytes");
      files[f.path] = *f.bytes;
    }
    auto s = std::make_shared<const cvc::contour_stack>(cvc::read_contours_from_memory(
        d.app, files, d.files.front().path, contour_read_params_from_json(d.spec.params)));
    d.out("contours").value(std::to_string(s->polygon_count()));
    d.out("contours").data(boost::any(std::shared_ptr<const cvc::contour_stack>(std::move(s))));
  });
}

SandboxReaders::~SandboxReaders() {
  m_->buffers.stop(); // a pull in progress ends
  std::map<std::string, std::shared_ptr<Impl::Job>> jobs;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    jobs.swap(m_->jobs);
  }
  for (auto &[id, job] : jobs)
    if (job->worker.joinable())
      job->worker.join();
}

cvc::app &SandboxReaders::app() { return m_->app; }

bool SandboxReaders::chunk(const std::string &digest, std::vector<unsigned char> &out) {
  return m_->buffers.chunk(digest, out);
}

std::size_t SandboxReaders::running() const {
  std::lock_guard<std::mutex> l(m_->mu);
  std::size_t n = 0;
  for (const auto &[id, job] : m_->jobs)
    if (!job->done)
      ++n;
  return n;
}

void SandboxReaders::set_tamper(std::function<void(const std::string &, std::string &)> tamper) {
  std::lock_guard<std::mutex> l(m_->mu);
  m_->tamper = std::move(tamper);
}

bool SandboxReaders::on_control(const std::string &kind, const se::value_t &msg, std::string &why) {
  // A decode is named by the shell's job (decode.done names it too), and answered by its id.
  const se::value_t job_v = sandbox_field(msg, "job");
  const std::string *named = string_of(job_v);
  if (!named || named->empty() || named->size() > 64) {
    why = "a " + kind + " with no job";
    return false;
  }
  const std::string key = *named;
  const se::value_t id = sandbox_field(msg, "id");
  std::lock_guard<std::mutex> l(m_->mu);
  m_->reap();
  if (kind == "decode.done") {
    const auto at = m_->jobs.find(key);
    if (at != m_->jobs.end()) {
      if (at->second->done)
        m_->release(*at->second);
      else
        at->second->cancelled = true;
    }
    m_->reap();
    return true;
  }
  if (kind == "picture") {
    // What the cache asks for: its long side and its decoder's caps, each within what any cache
    // asks (media.h, image_decode.h).
    const se::value_t buffer_v = sandbox_field(msg, "buffer"), px_v = sandbox_field(msg, "max_px"),
                      side_v = sandbox_field(msg, "max_side"),
                      pixels_v = sandbox_field(msg, "max_pixels"),
                      bytes_v = sandbox_field(msg, "max_bytes");
    const auto *px = std::get_if<std::int64_t>(&px_v.v);
    const auto *side = std::get_if<std::int64_t>(&side_v.v);
    const auto *pixels = std::get_if<std::int64_t>(&pixels_v.v);
    const auto *bytes = std::get_if<std::int64_t>(&bytes_v.v);
    SandboxBufferRef ref;
    if (std::holds_alternative<std::monostate>(id.v) || !px || *px < 0 || *px > 65536 || !side ||
        *side < 1 || *side > 65536 || !pixels || *pixels < 1 || *pixels > (std::int64_t{1} << 32) ||
        !bytes || *bytes < 1 || static_cast<std::uint64_t>(*bytes) > kFileMax ||
        !SandboxBufferRef::from_value(buffer_v, ref, why) || ref.type != kSandboxBytes) {
      why = "a malformed picture";
      return false;
    }
    if (m_->jobs.count(key)) {
      why = "a picture with the job of one it has (" + key + ")";
      return false;
    }
    media::PictureAsk ask;
    ask.max_px = static_cast<int>(*px);
    ask.decode.max_side = static_cast<int>(*side);
    ask.decode.max_pixels = static_cast<std::size_t>(*pixels);
    ask.decode.max_bytes = static_cast<std::size_t>(*bytes);
    auto job = std::make_shared<Impl::Job>();
    m_->jobs[key] = job;
    job->worker = std::thread([m = m_.get(), job, id, ref = std::move(ref), ask]() mutable {
      m->run_picture(job, std::move(id), std::move(ref), ask);
    });
    return true;
  }
  if (kind != "decode") {
    why = "a control message of kind " + kind + " for the readers";
    return false;
  }
  DataSpec spec;
  const se::value_t as_v = sandbox_field(msg, "as"), uri_v = sandbox_field(msg, "uri"),
                    sandbox_v = sandbox_field(msg, "sandbox"),
                    params_v = sandbox_field(msg, "params"), files_v = sandbox_field(msg, "files");
  const std::string *as = string_of(as_v);
  const std::string *uri = string_of(uri_v);
  const std::string *sandbox = string_of(sandbox_v);
  const std::string *params = string_of(params_v); // SH17d-6c; a shell before it sends none
  const se::list_ptr *files = list_of(files_v);
  if (std::holds_alternative<std::monostate>(id.v) || !as || as->empty() || as->size() > 64 ||
      !uri || !sandbox || !files || !*files || (*files)->size() > kSandboxDecodeFiles ||
      (!params && !std::holds_alternative<std::monostate>(params_v.v)) ||
      (params && params->size() > kSandboxDecodeParams)) {
    why = "a malformed decode";
    return false;
  }
  spec.as = *as;
  spec.uri = *uri;
  spec.sandbox = *sandbox;
  if (params)
    spec.params = *params;
  std::vector<std::pair<std::string, SandboxBufferRef>> in;
  for (const se::value_t &f : **files) {
    const se::value_t path_v = sandbox_field(f, "path");
    const std::string *path = string_of(path_v);
    SandboxBufferRef ref;
    if (!path || path->empty() ||
        !SandboxBufferRef::from_value(sandbox_field(f, "buffer"), ref, why)) {
      if (why.empty())
        why = "a decode with a malformed file";
      return false;
    }
    if (ref.type != kSandboxBytes) {
      why = "a decode with a file of type '" + ref.type + "'";
      return false;
    }
    in.emplace_back(*path, std::move(ref));
  }
  if (m_->jobs.count(key)) {
    why = "a decode with the job of one it has (" + key + ")";
    return false;
  }
  auto job = std::make_shared<Impl::Job>();
  m_->jobs[key] = job;
  job->worker =
      std::thread([m = m_.get(), job, id, spec = std::move(spec), in = std::move(in)]() mutable {
        m->run(job, std::move(id), std::move(spec), std::move(in));
      });
  return true;
}

} // namespace cvc::ariadne
