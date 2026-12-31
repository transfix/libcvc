/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::legged_policy_controller and the "cvc-legged-policy/1" file (legged_policy.h,
// docs/LEGGED_POLICY.md): rsl_rl's actor (normaliser, memory, MLP) evaluated in double.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/physics/legged_policy.h>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace cvc {
namespace physics {

namespace {

constexpr const char *kFormat = "cvc-legged-policy/1";
constexpr double kPi = 3.14159265358979323846;

using ptree = boost::property_tree::ptree;

[[noreturn]] void fail(const std::string &what) {
  throw cvc::physics_error("legged policy: " + what);
}

// --- small vector algebra -------------------------------------------------------------------

// v in base axes from world axes, for the base turned by q (w, x, y, z): R^T v.
vec3 to_base(const quat &q, const vec3 &v) {
  const double w = q.w, x = q.x, y = q.y, z = q.z;
  const double r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - w * z), r02 = 2 * (x * z + w * y);
  const double r10 = 2 * (x * y + w * z), r11 = 1 - 2 * (x * x + z * z), r12 = 2 * (y * z - w * x);
  const double r20 = 2 * (x * z - w * y), r21 = 2 * (y * z + w * x), r22 = 1 - 2 * (x * x + y * y);
  return {r00 * v.x + r10 * v.y + r20 * v.z, r01 * v.x + r11 * v.y + r21 * v.z,
          r02 * v.x + r12 * v.y + r22 * v.z};
}

double sigmoid(double x) { return 1.0 / (1.0 + std::exp(-x)); }

// --- base64 (RFC 4648) ------------------------------------------------------------------------

constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64_encode(const unsigned char *p, std::size_t n) {
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  for (std::size_t i = 0; i < n; i += 3) {
    const unsigned v = (unsigned(p[i]) << 16) | (i + 1 < n ? unsigned(p[i + 1]) << 8 : 0u) |
                       (i + 2 < n ? unsigned(p[i + 2]) : 0u);
    out += kB64[(v >> 18) & 63];
    out += kB64[(v >> 12) & 63];
    out += i + 1 < n ? kB64[(v >> 6) & 63] : '=';
    out += i + 2 < n ? kB64[v & 63] : '=';
  }
  return out;
}

std::vector<unsigned char> b64_decode(const std::string &s) {
  int map[256];
  std::fill(std::begin(map), std::end(map), -1);
  for (int i = 0; i < 64; ++i)
    map[static_cast<unsigned char>(kB64[i])] = i;
  std::vector<unsigned char> out;
  out.reserve(s.size() / 4 * 3);
  unsigned v = 0;
  int bits = 0;
  for (const char ch : s) {
    if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ')
      continue;
    const int d = map[static_cast<unsigned char>(ch)];
    if (d < 0)
      fail("a base64 array has a character that is not base64");
    v = (v << 6) | static_cast<unsigned>(d);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<unsigned char>((v >> bits) & 0xffu));
    }
  }
  return out;
}

// --- reading --------------------------------------------------------------------------------

double number(const std::string &s, const std::string &where) {
  try {
    std::size_t used = 0;
    const double v = std::stod(s, &used);
    if (used != s.size())
      throw std::invalid_argument(s);
    return v;
  } catch (const std::exception &) {
    fail(where + ": '" + s + "' is not a number");
  }
}

// An array: a JSON list of numbers, or {"dtype": "float32", "base64": "..."}.
std::vector<double> numbers(const ptree &t, const std::string &where) {
  std::vector<double> out;
  if (const auto b = t.get_child_optional("base64")) {
    const std::string dtype = t.get<std::string>("dtype", "float32");
    const std::vector<unsigned char> raw = b64_decode(b->data());
    if (dtype == "float32") {
      if (raw.size() % 4)
        fail(where + ": its float32 bytes are not a whole number of floats");
      out.resize(raw.size() / 4);
      for (std::size_t i = 0; i < out.size(); ++i) {
        std::uint32_t u = std::uint32_t(raw[4 * i]) | std::uint32_t(raw[4 * i + 1]) << 8 |
                          std::uint32_t(raw[4 * i + 2]) << 16 | std::uint32_t(raw[4 * i + 3]) << 24;
        float f;
        std::memcpy(&f, &u, 4);
        out[i] = f;
      }
    } else if (dtype == "float64") {
      if (raw.size() % 8)
        fail(where + ": its float64 bytes are not a whole number of doubles");
      out.resize(raw.size() / 8);
      for (std::size_t i = 0; i < out.size(); ++i) {
        std::uint64_t u = 0;
        for (int k = 7; k >= 0; --k)
          u = (u << 8) | raw[8 * i + static_cast<std::size_t>(k)];
        double d;
        std::memcpy(&d, &u, 8);
        out[i] = d;
      }
    } else {
      fail(where + ": dtype '" + dtype + "' (float32 or float64)");
    }
    return out;
  }
  if (!t.data().empty() && t.empty()) // a single number
    return {number(t.data(), where)};
  for (const auto &kv : t) {
    if (!kv.first.empty())
      fail(where + ": expected a list of numbers");
    out.push_back(number(kv.second.data(), where));
  }
  return out;
}

std::vector<float> floats(const ptree &t, const std::string &where) {
  const std::vector<double> d = numbers(t, where);
  std::vector<float> f(d.size());
  for (std::size_t i = 0; i < d.size(); ++i)
    f[i] = static_cast<float>(d[i]); // weights are float32, as trained
  return f;
}

std::vector<double> numbers_at(const ptree &t, const std::string &key, const std::string &where) {
  const auto c = t.get_child_optional(key);
  return c ? numbers(*c, where + "." + key) : std::vector<double>{};
}

std::vector<std::string> strings(const ptree &t, const std::string &where) {
  std::vector<std::string> out;
  for (const auto &kv : t) {
    if (!kv.first.empty())
      fail(where + ": expected a list of strings");
    out.push_back(kv.second.data());
  }
  return out;
}

double number_at(const ptree &t, const std::string &key, double def, const std::string &where) {
  const auto c = t.get_child_optional(key);
  if (!c || (c->data().empty() && c->empty()) || c->data() == "null")
    return def;
  return number(c->data(), where + "." + key);
}

bool flag_at(const ptree &t, const std::string &key, bool def) {
  const auto c = t.get_child_optional(key);
  if (!c)
    return def;
  return c->data() == "true" || c->data() == "1";
}

vec3 vec3_of(const std::vector<double> &v, const std::string &where) {
  if (v.size() != 3)
    fail(where + ": needs 3 numbers (vx, vy, wz)");
  return {v[0], v[1], v[2]};
}

const std::pair<const char *, policy_layer::kind> kKinds[] = {
    {"linear", policy_layer::kind::linear},     {"elu", policy_layer::kind::elu},
    {"relu", policy_layer::kind::relu},         {"leaky_relu", policy_layer::kind::leaky_relu},
    {"selu", policy_layer::kind::selu},         {"tanh", policy_layer::kind::tanh},
    {"sigmoid", policy_layer::kind::sigmoid},   {"softplus", policy_layer::kind::softplus},
    {"identity", policy_layer::kind::identity}, {"clip", policy_layer::kind::clip},
    {"lstm", policy_layer::kind::lstm},         {"gru", policy_layer::kind::gru},
};

const char *kind_name(policy_layer::kind k) {
  for (const auto &p : kKinds)
    if (p.second == k)
      return p.first;
  return "identity";
}

policy_layer layer_of(const ptree &t, const std::string &where) {
  policy_layer l;
  const std::string type = t.get<std::string>("type", "");
  bool known = false;
  for (const auto &p : kKinds)
    if (type == p.first) {
      l.type = p.second;
      known = true;
    }
  if (!known)
    fail(where + ": unknown layer type '" + type + "'");
  using K = policy_layer::kind;
  switch (l.type) {
  case K::linear:
    l.in = static_cast<int>(number_at(t, "in", 0, where));
    l.out = static_cast<int>(number_at(t, "out", 0, where));
    if (const auto w = t.get_child_optional("weight"))
      l.weight = floats(*w, where + ".weight");
    if (const auto b = t.get_child_optional("bias"))
      l.bias = floats(*b, where + ".bias");
    break;
  case K::elu:
  case K::leaky_relu:
  case K::softplus:
    l.alpha = number_at(t, "alpha", l.type == K::leaky_relu ? 0.01 : 1.0, where);
    break;
  case K::clip:
    l.lo = number_at(t, "lo", l.lo, where);
    l.hi = number_at(t, "hi", l.hi, where);
    break;
  case K::lstm:
  case K::gru: {
    l.in = static_cast<int>(number_at(t, "in", 0, where));
    l.out = static_cast<int>(number_at(t, "hidden", 0, where));
    l.layers = static_cast<int>(number_at(t, "layers", 1, where));
    const auto each = [&](const char *key, std::vector<std::vector<float>> &into) {
      const auto c = t.get_child_optional(key);
      if (!c)
        fail(where + ": a memory layer needs " + key);
      for (const auto &kv : *c)
        into.push_back(floats(kv.second, where + "." + key));
    };
    each("weight_ih", l.weight_ih);
    each("weight_hh", l.weight_hh);
    each("bias_ih", l.bias_ih);
    each("bias_hh", l.bias_hh);
    break;
  }
  default:
    break;
  }
  return l;
}

actuator_mode mode_of(const std::string &s, const std::string &where) {
  if (s == "position" || s.empty())
    return actuator_mode::position;
  if (s == "torque")
    return actuator_mode::torque;
  fail(where + ": action type '" + s + "' (position or torque)");
}

// One per joint, from one number for all or one each.
std::vector<double> per_joint(const std::vector<double> &v, std::size_t n,
                              const std::string &what) {
  if (v.size() == 1)
    return std::vector<double>(n, v[0]);
  if (v.size() != n)
    fail(what + " has " + std::to_string(v.size()) + " numbers for " + std::to_string(n) +
         " joints");
  return v;
}

void check(const legged_policy_file &f) {
  const legged_policy_spec &s = f.spec;
  const std::size_t n = s.joints.size();
  if (n == 0)
    fail("no joints");
  if (s.default_pose.size() != n)
    fail("default_pose has " + std::to_string(s.default_pose.size()) + " angles for " +
         std::to_string(n) + " joints");
  per_joint(s.action_scale.empty() ? std::vector<double>{1.0} : s.action_scale, n, "action.scale");
  if (s.action == actuator_mode::position) {
    per_joint(s.kp, n, "servo.kp");
    per_joint(s.kd, n, "servo.kd");
  }
  for (const auto *v : {&s.armature, &s.damping, &s.frictionloss})
    if (!v->empty())
      per_joint(*v, n, "servo's joint parameters");
  if (!(s.control_period > 0.0) || !std::isfinite(s.control_period))
    fail("control_period must be > 0");
  for (const policy_obs_term &t : s.observation) {
    if (t.size(static_cast<int>(n)) == 0)
      fail("unknown observation term '" + t.name + "'");
    if (!t.scale.empty() && t.scale.size() != 1 &&
        t.scale.size() != static_cast<std::size_t>(t.size(static_cast<int>(n))))
      fail("observation term " + t.name + "'s scale has " + std::to_string(t.scale.size()) +
           " numbers for " + std::to_string(t.size(static_cast<int>(n))) + " elements");
    if (t.name == "gait_phase" && !(t.period > 0.0))
      fail("gait_phase needs a period > 0");
  }
  if (f.network.inputs != s.observation_size())
    fail("the network takes " + std::to_string(f.network.inputs) +
         " inputs and the observation's terms make " + std::to_string(s.observation_size()));
  if (f.network.outputs != static_cast<int>(n))
    fail("the network gives " + std::to_string(f.network.outputs) + " actions for " +
         std::to_string(n) + " joints");
}

// --- writing --------------------------------------------------------------------------------

std::string quoted(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char buf[8];
      std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
      out += buf;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

std::string num(double v) {
  std::ostringstream o;
  o << std::setprecision(17) << v;
  return o.str();
}

std::string list(const std::vector<double> &v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? ", " : "") + num(v[i]);
  return out + "]";
}

std::string blob(const std::vector<float> &v) {
  std::vector<unsigned char> raw(v.size() * 4);
  for (std::size_t i = 0; i < v.size(); ++i) {
    std::uint32_t u;
    std::memcpy(&u, &v[i], 4);
    for (int k = 0; k < 4; ++k)
      raw[4 * i + static_cast<std::size_t>(k)] = static_cast<unsigned char>(u >> (8 * k));
  }
  return "{\"dtype\": \"float32\", \"shape\": [" + std::to_string(v.size()) + "], \"base64\": \"" +
         b64_encode(raw.data(), raw.size()) + "\"}";
}

std::string blob(const std::vector<double> &v) {
  std::vector<float> f(v.size());
  for (std::size_t i = 0; i < v.size(); ++i)
    f[i] = static_cast<float>(v[i]); // the normalizer, float32 as trained
  return blob(f);
}

std::string strings_json(const std::vector<std::string> &v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? ", " : "") + quoted(v[i]);
  return out + "]";
}

// FNV-1a
std::uint64_t mix(std::uint64_t h, const void *data, std::size_t n) {
  const unsigned char *p = static_cast<const unsigned char *>(data);
  for (std::size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}

} // namespace

// --- observation helpers --------------------------------------------------------------------

vec3 legged_base_velocity(const legged_observation &o) {
  return to_base(o.base_rotation, o.base_velocity);
}
vec3 legged_base_spin(const legged_observation &o) { return to_base(o.base_rotation, o.base_spin); }
vec3 legged_gravity(const legged_observation &o) {
  return to_base(o.base_rotation, vec3{0.0, 0.0, -1.0});
}
double legged_heading(const legged_observation &o) {
  const quat &q = o.base_rotation;
  return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
}
vec3 legged_heading_velocity(const legged_observation &o) {
  const double h = legged_heading(o), c = std::cos(h), s = std::sin(h);
  return {c * o.base_velocity.x + s * o.base_velocity.y,
          -s * o.base_velocity.x + c * o.base_velocity.y, o.base_spin.z};
}

// --- the network ----------------------------------------------------------------------------

policy_net::policy_net(policy_network n) : _n(std::move(n)) {
  using K = policy_layer::kind;
  if (_n.layers.empty() && _n.inputs == 0)
    return; // an empty net: forward() gives back nothing
  if (!_n.mean.empty() && (_n.mean.size() != static_cast<std::size_t>(_n.inputs) ||
                           _n.denominator.size() != _n.mean.size()))
    fail("the normaliser's mean and denominator need one number per input");
  int width = _n.inputs;
  for (std::size_t li = 0; li < _n.layers.size(); ++li) {
    const policy_layer &l = _n.layers[li];
    const std::string where = "layer " + std::to_string(li) + " (" + kind_name(l.type) + ")";
    if (l.type == K::linear) {
      if (l.in != width)
        fail(where + " takes " + std::to_string(l.in) + " inputs after " + std::to_string(width));
      if (l.weight.size() != static_cast<std::size_t>(l.in) * static_cast<std::size_t>(l.out))
        fail(where + ": its weight has " + std::to_string(l.weight.size()) + " numbers, not " +
             std::to_string(l.in) + " x " + std::to_string(l.out));
      if (!l.bias.empty() && l.bias.size() != static_cast<std::size_t>(l.out))
        fail(where + ": its bias needs " + std::to_string(l.out) + " numbers");
      width = l.out;
    } else if (l.type == K::lstm || l.type == K::gru) {
      const std::size_t g = l.type == K::lstm ? 4 : 3, h = static_cast<std::size_t>(l.out);
      if (l.in != width)
        fail(where + " takes " + std::to_string(l.in) + " inputs after " + std::to_string(width));
      if (l.layers < 1 || l.out < 1 || l.weight_ih.size() != static_cast<std::size_t>(l.layers) ||
          l.weight_hh.size() != l.weight_ih.size() || l.bias_ih.size() != l.weight_ih.size() ||
          l.bias_hh.size() != l.weight_ih.size())
        fail(where + ": needs weight_ih, weight_hh, bias_ih and bias_hh for each of its layers");
      for (int s = 0; s < l.layers; ++s) {
        const std::size_t in = s == 0 ? static_cast<std::size_t>(l.in) : h;
        const std::size_t k = static_cast<std::size_t>(s);
        if (l.weight_ih[k].size() != g * h * in || l.weight_hh[k].size() != g * h * h ||
            l.bias_ih[k].size() != g * h || l.bias_hh[k].size() != g * h)
          fail(where + ", stacked layer " + std::to_string(s) + ": weights of the wrong size");
        _state.emplace_back(h, 0.0);
        if (l.type == K::lstm)
          _state.emplace_back(h, 0.0);
      }
      width = l.out;
    }
  }
  if (width != _n.outputs)
    fail("the layers give " + std::to_string(width) + " outputs, not " +
         std::to_string(_n.outputs));
}

void policy_net::reset() {
  for (auto &s : _state)
    std::fill(s.begin(), s.end(), 0.0);
}

bool policy_net::recurrent() const { return !_state.empty(); }

std::vector<double> policy_net::forward(const std::vector<double> &input) {
  using K = policy_layer::kind;
  if (input.size() != static_cast<std::size_t>(_n.inputs))
    fail("the network takes " + std::to_string(_n.inputs) + " inputs, not " +
         std::to_string(input.size()));
  std::vector<double> x = input;
  if (!_n.mean.empty())
    for (std::size_t i = 0; i < x.size(); ++i)
      x[i] = (x[i] - _n.mean[i]) / _n.denominator[i];
  std::size_t mem = 0;
  std::vector<double> y;
  for (const policy_layer &l : _n.layers) {
    switch (l.type) {
    case K::linear: {
      const std::size_t in = static_cast<std::size_t>(l.in), out = static_cast<std::size_t>(l.out);
      y.assign(out, 0.0);
      for (std::size_t i = 0; i < out; ++i) {
        double s = l.bias.empty() ? 0.0 : double(l.bias[i]);
        const float *w = l.weight.data() + i * in;
        for (std::size_t j = 0; j < in; ++j)
          s += double(w[j]) * x[j];
        y[i] = s;
      }
      x.swap(y);
      break;
    }
    case K::elu:
      for (double &v : x)
        v = v > 0.0 ? v : l.alpha * std::expm1(v);
      break;
    case K::relu:
      for (double &v : x)
        v = v > 0.0 ? v : 0.0;
      break;
    case K::leaky_relu:
      for (double &v : x)
        v = v > 0.0 ? v : l.alpha * v;
      break;
    case K::selu:
      for (double &v : x)
        v = 1.0507009873554804934193349852946 *
            (v > 0.0 ? v : 1.6732632423543772848170429916717 * std::expm1(v));
      break;
    case K::tanh:
      for (double &v : x)
        v = std::tanh(v);
      break;
    case K::sigmoid:
      for (double &v : x)
        v = sigmoid(v);
      break;
    case K::softplus: // torch's, threshold 20
      for (double &v : x)
        v = l.alpha * v > 20.0 ? v : std::log1p(std::exp(l.alpha * v)) / l.alpha;
      break;
    case K::clip:
      for (double &v : x)
        v = std::min(l.hi, std::max(l.lo, v));
      break;
    case K::identity:
      break;
    case K::lstm:
    case K::gru: {
      const bool lstm = l.type == K::lstm;
      const std::size_t h = static_cast<std::size_t>(l.out), g = lstm ? 4 : 3;
      for (int s = 0; s < l.layers; ++s) {
        const std::size_t k = static_cast<std::size_t>(s), in = x.size();
        std::vector<double> &hs = _state[mem++];
        std::vector<double> *cs = lstm ? &_state[mem++] : nullptr;
        std::vector<double> gi(g * h), gh(g * h);
        for (std::size_t r = 0; r < g * h; ++r) {
          double a = l.bias_ih[k][r], b = l.bias_hh[k][r];
          const float *wi = l.weight_ih[k].data() + r * in;
          for (std::size_t j = 0; j < in; ++j)
            a += double(wi[j]) * x[j];
          const float *wh = l.weight_hh[k].data() + r * h;
          for (std::size_t j = 0; j < h; ++j)
            b += double(wh[j]) * hs[j];
          gi[r] = a;
          gh[r] = b;
        }
        std::vector<double> hn(h);
        if (lstm) {
          for (std::size_t j = 0; j < h; ++j) {
            const double i = sigmoid(gi[j] + gh[j]);
            const double f = sigmoid(gi[h + j] + gh[h + j]);
            const double c = std::tanh(gi[2 * h + j] + gh[2 * h + j]);
            const double o = sigmoid(gi[3 * h + j] + gh[3 * h + j]);
            (*cs)[j] = f * (*cs)[j] + i * c;
            hn[j] = o * std::tanh((*cs)[j]);
          }
        } else {
          for (std::size_t j = 0; j < h; ++j) {
            const double r = sigmoid(gi[j] + gh[j]);
            const double z = sigmoid(gi[h + j] + gh[h + j]);
            const double n = std::tanh(gi[2 * h + j] + r * gh[2 * h + j]);
            hn[j] = (1.0 - z) * n + z * hs[j];
          }
        }
        hs = hn;
        x = hn;
      }
      break;
    }
    }
  }
  return x;
}

std::uint64_t policy_net::digest(std::uint64_t seed) const {
  std::uint64_t h = seed;
  for (const auto &s : _state)
    h = mix(h, s.data(), s.size() * sizeof(double));
  return h;
}

// --- the spec -------------------------------------------------------------------------------

int policy_obs_term::size(int joints) const {
  if (name == "base_lin_vel" || name == "base_ang_vel" || name == "projected_gravity" ||
      name == "command")
    return 3;
  if (name == "joint_pos_rel" || name == "joint_pos" || name == "joint_vel" ||
      name == "last_action")
    return joints;
  if (name == "gait_phase")
    return 2;
  if (name == "base_height")
    return 1;
  if (name == "height_scan") {
    if (!(resolution > 0.0) || size_x < 0.0 || size_y < 0.0)
      return 0;
    const int nx = static_cast<int>(std::floor(size_x / resolution + 1e-9)) + 1;
    const int ny = static_cast<int>(std::floor(size_y / resolution + 1e-9)) + 1;
    return nx * ny;
  }
  return 0;
}

int legged_policy_spec::observation_size() const {
  int n = 0;
  for (const policy_obs_term &t : observation)
    n += t.size(static_cast<int>(joints.size()));
  return n;
}

legged_policy_file parse_legged_policy(const std::string &json) {
  ptree root;
  try {
    std::istringstream in(json);
    boost::property_tree::read_json(in, root);
  } catch (const std::exception &e) {
    fail(std::string("not JSON: ") + e.what());
  }
  const std::string format = root.get<std::string>("format", "");
  if (format != kFormat)
    fail("format '" + format + "' (this libcvc reads " + kFormat + ")");
  legged_policy_file f;
  legged_policy_spec &s = f.spec;
  s.name = root.get<std::string>("name", "");
  s.robot = root.get<std::string>("robot", "");
  s.source = root.get<std::string>("source", "");
  if (const auto j = root.get_child_optional("joints"))
    s.joints = strings(*j, "joints");
  s.default_pose = numbers_at(root, "default_pose", "");
  if (const auto a = root.get_child_optional("action")) {
    s.action = mode_of(a->get<std::string>("type", "position"), "action");
    s.action_scale = numbers_at(*a, "scale", "action");
    s.action_clip = number_at(*a, "clip", s.action_clip, "action");
  }
  if (s.action_scale.empty())
    s.action_scale = {1.0};
  if (const auto v = root.get_child_optional("servo")) {
    s.kp = numbers_at(*v, "kp", "servo");
    s.kd = numbers_at(*v, "kd", "servo");
    s.armature = numbers_at(*v, "armature", "servo");
    s.damping = numbers_at(*v, "damping", "servo");
    s.frictionloss = numbers_at(*v, "frictionloss", "servo");
    s.clamp_targets = flag_at(*v, "clamp_targets", false);
  }
  s.control_period = number_at(root, "control_period", s.control_period, "");
  s.physics_step = number_at(root, "physics_step", 0.0, "");
  if (const auto c = root.get_child_optional("commands")) {
    if (c->get_child_optional("min"))
      s.command_min = vec3_of(numbers_at(*c, "min", "commands"), "commands.min");
    if (c->get_child_optional("max"))
      s.command_max = vec3_of(numbers_at(*c, "max", "commands"), "commands.max");
  }
  if (const auto o = root.get_child_optional("observation")) {
    s.observation_clip = number_at(*o, "clip", s.observation_clip, "observation");
    if (const auto terms = o->get_child_optional("terms"))
      for (const auto &kv : *terms) {
        const ptree &t = kv.second;
        policy_obs_term term;
        term.name = t.get<std::string>("name", "");
        const std::string where = "observation term " + term.name;
        term.scale = numbers_at(t, "scale", where);
        term.clip = number_at(t, "clip", term.clip, where);
        term.period = number_at(t, "period", 0.0, where);
        term.size_x = number_at(t, "size_x", 0.0, where);
        term.size_y = number_at(t, "size_y", 0.0, where);
        term.resolution = number_at(t, "resolution", 0.1, where);
        term.offset = number_at(t, "offset", 0.0, where);
        s.observation.push_back(term);
      }
  }
  const auto net = root.get_child_optional("network");
  if (!net)
    fail("no network");
  f.network.inputs = static_cast<int>(number_at(*net, "inputs", 0, "network"));
  f.network.outputs = static_cast<int>(number_at(*net, "outputs", 0, "network"));
  if (const auto nz = net->get_child_optional("normalizer")) {
    f.network.mean = numbers_at(*nz, "mean", "network.normalizer");
    f.network.denominator = numbers_at(*nz, "denominator", "network.normalizer");
  }
  if (const auto layers = net->get_child_optional("layers")) {
    int i = 0;
    for (const auto &kv : *layers)
      f.network.layers.push_back(layer_of(kv.second, "network layer " + std::to_string(i++)));
  }
  check(f);
  policy_net probe(f.network); // the network's own checks
  return f;
}

legged_policy_file read_legged_policy(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    fail("cannot read " + path);
  std::ostringstream ss;
  ss << in.rdbuf();
  try {
    legged_policy_file f = parse_legged_policy(ss.str());
    return f;
  } catch (const cvc::physics_error &e) {
    throw cvc::physics_error(path + ": " + e.what());
  }
}

std::string legged_policy_json(const legged_policy_file &f) {
  const legged_policy_spec &s = f.spec;
  std::ostringstream o;
  o << "{\n  \"format\": " << quoted(kFormat) << ",\n";
  o << "  \"name\": " << quoted(s.name) << ",\n  \"robot\": " << quoted(s.robot)
    << ",\n  \"source\": " << quoted(s.source) << ",\n";
  o << "  \"joints\": " << strings_json(s.joints) << ",\n";
  o << "  \"default_pose\": " << list(s.default_pose) << ",\n";
  o << "  \"action\": {\"type\": \"" << (s.action == actuator_mode::torque ? "torque" : "position")
    << "\", \"scale\": " << list(s.action_scale);
  if (std::isfinite(s.action_clip))
    o << ", \"clip\": " << num(s.action_clip);
  o << "},\n";
  o << "  \"servo\": {\"kp\": " << list(s.kp) << ", \"kd\": " << list(s.kd);
  if (!s.armature.empty())
    o << ", \"armature\": " << list(s.armature);
  if (!s.damping.empty())
    o << ", \"damping\": " << list(s.damping);
  if (!s.frictionloss.empty())
    o << ", \"frictionloss\": " << list(s.frictionloss);
  o << ", \"clamp_targets\": " << (s.clamp_targets ? "true" : "false") << "},\n";
  o << "  \"control_period\": " << num(s.control_period) << ",\n";
  o << "  \"physics_step\": " << num(s.physics_step) << ",\n";
  o << "  \"commands\": {\"min\": " << list({s.command_min.x, s.command_min.y, s.command_min.z})
    << ", \"max\": " << list({s.command_max.x, s.command_max.y, s.command_max.z}) << "},\n";
  o << "  \"observation\": {";
  if (std::isfinite(s.observation_clip))
    o << "\"clip\": " << num(s.observation_clip) << ", ";
  o << "\"terms\": [";
  for (std::size_t i = 0; i < s.observation.size(); ++i) {
    const policy_obs_term &t = s.observation[i];
    o << (i ? ",\n    " : "\n    ") << "{\"name\": " << quoted(t.name);
    if (!t.scale.empty())
      o << ", \"scale\": " << list(t.scale);
    if (std::isfinite(t.clip))
      o << ", \"clip\": " << num(t.clip);
    if (t.name == "gait_phase")
      o << ", \"period\": " << num(t.period);
    if (t.name == "height_scan")
      o << ", \"size_x\": " << num(t.size_x) << ", \"size_y\": " << num(t.size_y)
        << ", \"resolution\": " << num(t.resolution) << ", \"offset\": " << num(t.offset);
    o << "}";
  }
  o << "]},\n";
  const policy_network &n = f.network;
  o << "  \"network\": {\"inputs\": " << n.inputs << ", \"outputs\": " << n.outputs;
  if (!n.mean.empty())
    o << ",\n    \"normalizer\": {\"mean\": " << blob(n.mean)
      << ", \"denominator\": " << blob(n.denominator) << "}";
  o << ",\n    \"layers\": [";
  using K = policy_layer::kind;
  for (std::size_t i = 0; i < n.layers.size(); ++i) {
    const policy_layer &l = n.layers[i];
    o << (i ? ",\n      " : "\n      ") << "{\"type\": \"" << kind_name(l.type) << "\"";
    switch (l.type) {
    case K::linear:
      o << ", \"in\": " << l.in << ", \"out\": " << l.out << ", \"weight\": " << blob(l.weight);
      if (!l.bias.empty())
        o << ", \"bias\": " << blob(l.bias);
      break;
    case K::elu:
    case K::leaky_relu:
    case K::softplus:
      o << ", \"alpha\": " << num(l.alpha);
      break;
    case K::clip:
      if (std::isfinite(l.lo))
        o << ", \"lo\": " << num(l.lo);
      if (std::isfinite(l.hi))
        o << ", \"hi\": " << num(l.hi);
      break;
    case K::lstm:
    case K::gru: {
      o << ", \"in\": " << l.in << ", \"hidden\": " << l.out << ", \"layers\": " << l.layers;
      const auto each = [&](const char *key, const std::vector<std::vector<float>> &v) {
        o << ", \"" << key << "\": [";
        for (std::size_t k = 0; k < v.size(); ++k)
          o << (k ? ", " : "") << blob(v[k]);
        o << "]";
      };
      each("weight_ih", l.weight_ih);
      each("weight_hh", l.weight_hh);
      each("bias_ih", l.bias_ih);
      each("bias_hh", l.bias_hh);
      break;
    }
    default:
      break;
    }
    o << "}";
  }
  o << "\n    ]}\n}\n";
  return o.str();
}

// --- the controller -------------------------------------------------------------------------

legged_policy_controller::legged_policy_controller(legged_policy_file f)
    : _f(std::move(f)), _net(_f.network) {
  check(_f);
  const std::size_t n = _f.spec.joints.size();
  _servo.mode = _f.spec.action;
  if (_f.spec.action == actuator_mode::position) {
    _servo.kp = per_joint(_f.spec.kp, n, "servo.kp");
    _servo.kd = per_joint(_f.spec.kd, n, "servo.kd");
  }
  _servo.pose = _f.spec.default_pose;
  if (!_f.spec.armature.empty())
    _servo.armature = per_joint(_f.spec.armature, n, "servo.armature");
  if (!_f.spec.damping.empty())
    _servo.damping = per_joint(_f.spec.damping, n, "servo.damping");
  if (!_f.spec.frictionloss.empty())
    _servo.frictionloss = per_joint(_f.spec.frictionloss, n, "servo.frictionloss");
  _servo.clamp_targets = _f.spec.clamp_targets;
  _f.spec.action_scale = per_joint(_f.spec.action_scale, n, "action.scale");
  reset();
}

std::unique_ptr<legged_controller> legged_policy_controller::clone() const {
  return std::make_unique<legged_policy_controller>(*this);
}

std::string legged_policy_controller::name() const {
  return _f.spec.name.empty() ? std::string("policy") : _f.spec.name;
}

void legged_policy_controller::reset() {
  _net.reset();
  _command = {};
  _last.assign(_f.spec.joints.size(), 0.0);
}

vec3 legged_policy_controller::set_command(double vx, double vy, double wz) {
  const vec3 &lo = _f.spec.command_min, &hi = _f.spec.command_max;
  const auto clamp = [](double v, double a, double b) {
    return std::isfinite(v) ? std::min(b, std::max(a, v)) : 0.0;
  };
  _command = {clamp(vx, lo.x, hi.x), clamp(vy, lo.y, hi.y), clamp(wz, lo.z, hi.z)};
  return _command;
}

std::vector<double> legged_policy_controller::observe(const legged_observation &o) const {
  const legged_policy_spec &s = _f.spec;
  const std::size_t n = s.joints.size();
  if (o.q.size() != n || o.dq.size() != n)
    fail("the observation has " + std::to_string(o.q.size()) + " joint angles for a policy of " +
         std::to_string(n) + " joints");
  std::vector<double> out;
  out.reserve(static_cast<std::size_t>(s.observation_size()));
  const auto ground = [&o](double x, double y) { return o.ground ? o.ground(x, y) : 0.0; };
  for (const policy_obs_term &t : s.observation) {
    std::vector<double> v;
    if (t.name == "base_lin_vel") {
      const vec3 b = legged_base_velocity(o);
      v = {b.x, b.y, b.z};
    } else if (t.name == "base_ang_vel") {
      const vec3 b = legged_base_spin(o);
      v = {b.x, b.y, b.z};
    } else if (t.name == "projected_gravity") {
      const vec3 g = legged_gravity(o);
      v = {g.x, g.y, g.z};
    } else if (t.name == "command") {
      v = {_command.x, _command.y, _command.z};
    } else if (t.name == "joint_pos_rel") {
      v.resize(n);
      for (std::size_t i = 0; i < n; ++i)
        v[i] = o.q[i] - s.default_pose[i];
    } else if (t.name == "joint_pos") {
      v = o.q;
    } else if (t.name == "joint_vel") {
      v = o.dq;
    } else if (t.name == "last_action") {
      v = _last;
    } else if (t.name == "gait_phase") {
      const double ph = 2.0 * kPi * std::fmod(o.time, t.period) / t.period;
      v = {std::sin(ph), std::cos(ph)};
    } else if (t.name == "base_height") {
      const double g = ground(o.base_position.x, o.base_position.y);
      v = {o.base_position.z - (std::isfinite(g) ? g : 0.0)};
    } else if (t.name == "height_scan") {
      const double h = legged_heading(o), c = std::cos(h), sn = std::sin(h);
      const int nx = static_cast<int>(std::floor(t.size_x / t.resolution + 1e-9)) + 1;
      const int ny = static_cast<int>(std::floor(t.size_y / t.resolution + 1e-9)) + 1;
      for (int iy = 0; iy < ny; ++iy)
        for (int ix = 0; ix < nx; ++ix) {
          const double lx = -0.5 * t.size_x + ix * t.resolution;
          const double ly = -0.5 * t.size_y + iy * t.resolution;
          const double wx = o.base_position.x + c * lx - sn * ly;
          const double wy = o.base_position.y + sn * lx + c * ly;
          double g = ground(wx, wy);
          if (!std::isfinite(g)) // off the terrain: a ray that hits nothing reads far below
            g = o.base_position.z - 1e3;
          v.push_back(o.base_position.z - g - t.offset);
        }
    }
    for (std::size_t i = 0; i < v.size(); ++i) {
      const double scale = t.scale.empty() ? 1.0 : t.scale.size() == 1 ? t.scale[0] : t.scale[i];
      double e = v[i] * scale;
      if (std::isfinite(t.clip))
        e = std::min(t.clip, std::max(-t.clip, e));
      if (std::isfinite(s.observation_clip))
        e = std::min(s.observation_clip, std::max(-s.observation_clip, e));
      out.push_back(e);
    }
  }
  return out;
}

std::vector<double> legged_policy_controller::control(const legged_observation &o) {
  const legged_policy_spec &s = _f.spec;
  std::vector<double> a = _net.forward(observe(o));
  const std::size_t n = s.joints.size();
  std::vector<double> u(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (std::isfinite(s.action_clip))
      a[i] = std::min(s.action_clip, std::max(-s.action_clip, a[i]));
    const double scaled = s.action_scale[i] * a[i];
    u[i] = s.action == actuator_mode::position ? s.default_pose[i] + scaled : scaled;
  }
  _last = a;
  return u;
}

std::uint64_t legged_policy_controller::digest(std::uint64_t seed) const {
  std::uint64_t h = _net.digest(seed);
  h = mix(h, &_command, sizeof _command);
  return mix(h, _last.data(), _last.size() * sizeof(double));
}

} // namespace physics
} // namespace cvc
