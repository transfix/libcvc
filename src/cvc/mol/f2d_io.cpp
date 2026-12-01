/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D files (f2d_io.h): F2Dock's .f2d as TexMol's F2DGenerator (src/Blurmaps/
// F2dGenerator.cpp, transfix/TexMol ed20eae, UT LGPL-2.1) printed it, and TexMol's points file;
// each app's handlers for them.

#include <array>
#include <boost/shared_ptr.hpp>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/mol/f2d_io.h>
#include <filesystem>
#include <fstream>
#include <istream>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace fs = std::filesystem;

namespace cvc {
namespace mol {

namespace {

// TexMol's residue table's amino acids (ResidueInformation.h), its nucleotides being "  A" .. " U".
constexpr std::array<const char *, 20> kAmino = {"ALA", "ARG", "ASN", "ASP", "CYS", "GLN", "GLU",
                                                 "GLY", "HIS", "ILE", "LEU", "LYS", "MET", "PHE",
                                                 "PRO", "SER", "THR", "TRP", "TYR", "VAL"};

// A name as TexMol's PQR reader kept it: four columns, PDB style.
std::string pdb_name(const std::string &name) {
  if (name.size() >= 4)
    return name.substr(0, 4);
  std::string out = " " + name;
  out.resize(4, ' ');
  return out;
}

// A residue name as TexMol's residue table gave it back (Residues::mapResidue): the twenty amino
// acids and five nucleotides, matched without case; anything else its default, XXX.
std::string texmol_residue(const std::string &residue) {
  std::string up;
  for (char c : residue)
    if (c != ' ')
      up += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  for (const char *a : kAmino)
    if (up == a)
      return up;
  if (up.size() == 1 && std::string("ACGTU").find(up[0]) != std::string::npos)
    return "  " + up;
  return "XXX";
}

std::string format(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return std::string(buf, n < 0 ? 0 : static_cast<std::size_t>(n));
}

std::string join(const std::vector<std::string> &v, const char *sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? sep : "") + v[i];
  return out;
}

std::string extension_of(const std::string &filename) {
  const std::string name = fs::path(filename).filename().string();
  const std::size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0)
    return std::string();
  std::string ext = name.substr(dot);
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

std::string trim(std::string_view s) {
  std::size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return std::string(s.substr(a, b - a));
}

// Columns [first, first + n) of a line, 0-based; what of them the line has.
std::string_view cols(std::string_view line, std::size_t first, std::size_t n) {
  return first >= line.size() ? std::string_view() : line.substr(first, n);
}

// A whole number or a decimal from a field, or a molecule_file_error naming the line.
template <class T> T number(std::string_view field, const std::string &where, const char *what) {
  const std::string s = trim(field);
  char *end = nullptr;
  if constexpr (std::is_same_v<T, int>) {
    const long v = s.empty() ? 0 : std::strtol(s.c_str(), &end, 10);
    if (s.empty() || *end != '\0')
      throw molecule_file_error(where + ": " + what + " '" + s + "' isn't a number");
    return static_cast<int>(v);
  } else {
    const double v = s.empty() ? 0.0 : std::strtod(s.c_str(), &end);
    if (s.empty() || *end != '\0')
      throw molecule_file_error(where + ": " + what + " '" + s + "' isn't a number");
    return v;
  }
}

template <class T, class Writer>
void write_file(const std::string &filename, const T &v, Writer writer, const char *who) {
  std::ofstream out(fs::path(filename), std::ios::binary);
  if (!out)
    throw molecule_file_error(std::string(who) + ": can't open '" + filename + "' to write");
  writer(out, v);
  out.flush();
  if (!out)
    throw molecule_file_error(std::string(who) + ": can't write '" + filename + "'");
}

std::ifstream open_file(const std::string &filename, const char *who) {
  std::ifstream in(fs::path(filename), std::ios::binary);
  if (!in)
    throw molecule_file_error(std::string(who) + ": can't open '" + filename + "'");
  return in;
}

class f2d_format_io : public f2d_file_io {
public:
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  bool can_write() const override { return true; }
  f2d_molecule read(app &, const std::string &filename) const override {
    std::ifstream in = open_file(filename, "read_f2d");
    return read_f2d(in, filename);
  }
  void write(app &, const f2d_molecule &f, const std::string &filename) const override {
    write_file(
        filename, f, [](std::ostream &o, const f2d_molecule &v) { write_f2d(o, v); }, "write_f2d");
  }

private:
  std::string _id = "f2d : v1";
  std::vector<std::string> _ext{".f2d"};
};

class xyz_points_io : public f2d_points_file_io {
public:
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  bool can_write() const override { return true; }
  f2d_points read(app &, const std::string &filename) const override {
    std::ifstream in = open_file(filename, "read_f2d_points");
    return read_f2d_points(in, filename);
  }
  void write(app &, const f2d_points &p, const std::string &filename) const override {
    write_file(
        filename, p, [](std::ostream &o, const f2d_points &v) { write_f2d_points(o, v); },
        "write_f2d_points");
  }

private:
  std::string _id = "texmol_xyz_points : v1";
  std::vector<std::string> _ext{".xyz"};
};

// The app's handlers: app.slot<T>() makes one per app, with the built-in formats, the first time
// it is asked (no process-wide table).
struct f2d_io_slot {
  static constexpr const char *app_slot = "cvc.mol.f2d_handlers";
  file_handler_registry<f2d_file_io> handlers;
  f2d_io_slot() { handlers.insert(boost::shared_ptr<f2d_file_io>(new f2d_format_io)); }
};
struct f2d_points_io_slot {
  static constexpr const char *app_slot = "cvc.mol.f2d_points_handlers";
  file_handler_registry<f2d_points_file_io> handlers;
  f2d_points_io_slot() {
    handlers.insert(boost::shared_ptr<f2d_points_file_io>(new xyz_points_io));
  }
};

template <class Registry> std::vector<std::string> extensions(const Registry &r, bool writing) {
  std::set<std::string> out;
  for (const auto &h : r.all())
    if (writing ? h->can_write() : h->can_read())
      for (const std::string &e : h->extensions())
        out.insert(e);
  return std::vector<std::string>(out.begin(), out.end());
}

// The first handler for the file's extension that can read (or write) it, which `use` runs; the
// errors of every one that failed.
template <class Registry, class Use>
auto dispatch(const Registry &r, const std::string &filename, bool writing, const char *who,
              Use use) {
  const std::string ext = extension_of(filename);
  std::vector<std::string> errors;
  bool any = false;
  for (const auto &h : r.for_extension(ext)) {
    if (!(writing ? h->can_write() : h->can_read()))
      continue;
    any = true;
    try {
      return use(*h);
    } catch (const std::exception &e) {
      errors.push_back(e.what());
    }
  }
  if (!any)
    throw molecule_file_error(std::string(who) + ": '" + filename + "': no " +
                              (writing ? "writer" : "reader") + " for '" + ext + "' (this app " +
                              (writing ? "writes " : "reads ") +
                              join(extensions(r, writing), ", ") + ")");
  throw molecule_file_error(errors.size() == 1 ? errors.front() : join(errors, "; "));
}

} // namespace

// ---- the formats ----

f2d_molecule read_f2d(std::istream &in, const std::string &name) {
  f2d_molecule out;
  std::string line;
  for (int n = 1; std::getline(in, line); ++n) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::string_view l(line);
    const bool hetatm = l.rfind("HETATM", 0) == 0;
    if (!hetatm && l.rfind("ATOM", 0) != 0)
      continue; // F2DGenerator wrote no other records; a blank line, END, a REMARK
    const std::string where = name + ": line " + std::to_string(n);
    if (l.size() < 55)
      throw molecule_file_error(where + ": too short for an F2D record");
    atom a;
    a.serial = number<int>(cols(l, 7, 5), where, "the serial");
    a.name = trim(cols(l, 13, 4));
    a.residue = trim(cols(l, 18, 3));
    a.residue_seq = number<int>(cols(l, 23, 4), where, "the residue number");
    a.x = number<double>(cols(l, 31, 8), where, "x");
    a.y = number<double>(cols(l, 39, 8), where, "y");
    a.z = number<double>(cols(l, 47, 8), where, "z");
    std::istringstream rest{std::string(l.substr(55))};
    std::string q, r, flag, extra;
    if (!(rest >> q >> r >> flag) || (rest >> extra) || (flag != "I" && flag != "E"))
      throw molecule_file_error(where + ": not a charge, a radius and I or E after the "
                                        "coordinates");
    a.charge = number<double>(q, where, "the charge");
    a.radius = number<double>(r, where, "the radius");
    a.hetero = hetatm;
    if (hetatm && a.name == "O")
      a.element = "O";
    out.atoms.atoms.push_back(std::move(a));
    out.kinds.push_back(flag == "I" ? f2d_kind::interior
                                    : (hetatm ? f2d_kind::skin : f2d_kind::exterior));
  }
  return out;
}

void write_f2d(std::ostream &out, const f2d_molecule &f) {
  if (f.kinds.size() != f.atoms.atoms.size())
    throw std::invalid_argument("write_f2d: " + std::to_string(f.kinds.size()) + " kinds for " +
                                std::to_string(f.atoms.atoms.size()) + " records");
  for (std::size_t i = 0; i < f.kinds.size(); ++i) {
    const atom &a = f.atoms.atoms[i];
    const int serial = ((a.serial - 1) % 100000 + 100000) % 100000 + 1;
    if (f.kinds[i] == f2d_kind::skin) {
      out << format("HETATM %5d  O   HOH  %4d    %8.3f%8.3f%8.3f  0.0000 %5.4f E\n", serial,
                    a.residue_seq, a.x, a.y, a.z, a.radius);
      continue;
    }
    // An atom's numbers as TexMol held them, in floats.
    const std::string name = pdb_name(a.name), residue = texmol_residue(a.residue);
    out << format("ATOM   %5d %s %3s  %4d    %8.3f%8.3f%8.3f % 6.4f%7.4f %c\n", serial,
                  name.c_str(), residue.c_str(), a.residue_seq, static_cast<float>(a.x),
                  static_cast<float>(a.y), static_cast<float>(a.z), static_cast<float>(a.charge),
                  static_cast<float>(a.radius), f.kinds[i] == f2d_kind::interior ? 'I' : 'E');
  }
}

f2d_points read_f2d_points(std::istream &in, const std::string &name) {
  long long count = 0;
  if (!(in >> count) || count < 0)
    throw molecule_file_error(name + ": no point count at its start");
  f2d_points out;
  out.points.reserve(static_cast<std::size_t>(count));
  for (long long i = 0; i < count; ++i) {
    std::string kind;
    double x = 0, y = 0, z = 0, q = 0;
    if (!(in >> kind >> x >> y >> z >> q))
      throw molecule_file_error(name + ": point " + std::to_string(i + 1) + " of " +
                                std::to_string(count) + " can't be read");
    if (kind == "I" || kind == "E")
      out.points.push_back({kind == "I", x, y, z});
  }
  return out;
}

void write_f2d_points(std::ostream &out, const f2d_points &p) {
  out << p.points.size() << "\n";
  for (const f2d_point &q : p.points)
    out << format("%c %.3f %.3f %.3f 0.0\n", q.interior ? 'I' : 'E', q.x, q.y, q.z);
}

// ---- the handlers ----

f2d_molecule f2d_file_io::read(app &, const std::string &filename) const {
  throw molecule_file_error("read_f2d: '" + filename + "': the " + id() + " handler can't read");
}
void f2d_file_io::write(app &, const f2d_molecule &, const std::string &filename) const {
  throw molecule_file_error("write_f2d: '" + filename + "': the " + id() + " handler can't write");
}
f2d_points f2d_points_file_io::read(app &, const std::string &filename) const {
  throw molecule_file_error("read_f2d_points: '" + filename + "': the " + id() +
                            " handler can't read");
}
void f2d_points_file_io::write(app &, const f2d_points &, const std::string &filename) const {
  throw molecule_file_error("write_f2d_points: '" + filename + "': the " + id() +
                            " handler can't write");
}

file_handler_registry<f2d_file_io> &f2d_handlers(app &ctx) {
  return ctx.slot<f2d_io_slot>().handlers;
}
file_handler_registry<f2d_points_file_io> &f2d_points_handlers(app &ctx) {
  return ctx.slot<f2d_points_io_slot>().handlers;
}

f2d_molecule read_f2d(app &ctx, const std::string &filename) {
  return dispatch(f2d_handlers(ctx), filename, false, "read_f2d",
                  [&](const f2d_file_io &h) { return h.read(ctx, filename); });
}
void write_f2d(app &ctx, const f2d_molecule &f, const std::string &filename) {
  dispatch(f2d_handlers(ctx), filename, true, "write_f2d",
           [&](const f2d_file_io &h) { h.write(ctx, f, filename); });
}
f2d_points read_f2d_points(app &ctx, const std::string &filename) {
  return dispatch(f2d_points_handlers(ctx), filename, false, "read_f2d_points",
                  [&](const f2d_points_file_io &h) { return h.read(ctx, filename); });
}
void write_f2d_points(app &ctx, const f2d_points &p, const std::string &filename) {
  dispatch(f2d_points_handlers(ctx), filename, true, "write_f2d_points",
           [&](const f2d_points_file_io &h) { h.write(ctx, p, filename); });
}

} // namespace mol
} // namespace cvc
