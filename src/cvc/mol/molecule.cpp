/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol: the molecule model and its readers (molecule.h). The PDB reader follows TexMol's
// parserPDBtoGOA (transfix/TexMol ed20eae, src/PDBParser) in what it keeps and how it assigns
// radii, but reads the PDB's columns itself and reports a malformed line instead of reading it as
// zeros.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/param_table.h> // format_double
#include <cvc/mol/cif.h>
#include <cvc/mol/molecule.h>
#include <filesystem>
#include <fstream>
#include <istream>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <utility>

namespace cvc {
namespace mol {

namespace {

namespace fs = std::filesystem;

constexpr residue_atom_info kTable[] = {
#include "residue_atom_table.inc"
};
constexpr std::size_t kRows = sizeof(kTable) / sizeof(kTable[0]);

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
    s.remove_suffix(1);
  return s;
}

std::string join(const std::vector<std::string> &v, const char *sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? sep : "") + v[i];
  return out;
}

std::string lower(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return s;
}

std::string extension_of(const std::string &filename) {
  const std::string name = fs::path(filename).filename().string();
  const std::size_t dot = name.find_last_of('.');
  return dot == std::string::npos || dot == 0 ? std::string() : lower(name.substr(dot));
}

// Columns `first` to `last` of a PDB line, 1-based and inclusive as the format documents them;
// what of them the line has.
std::string_view cols(std::string_view line, std::size_t first, std::size_t last) {
  if (first > line.size())
    return {};
  const std::size_t from = first - 1;
  return line.substr(from, std::min(last, line.size()) - from);
}

char col(std::string_view line, std::size_t c) { return c <= line.size() ? line[c - 1] : ' '; }

// A PDB chain column (1-based) as a chain's name: empty for a blank.
std::string chain_col(std::string_view line, std::size_t c) {
  const char ch = col(line, c);
  return ch == ' ' ? std::string() : std::string(1, ch);
}

bool to_int(std::string_view s, int &out) {
  s = trim(s);
  if (s.empty())
    return false;
  const std::string t(s);
  char *end = nullptr;
  const long v = std::strtol(t.c_str(), &end, 10);
  if (end != t.c_str() + t.size() || v < std::numeric_limits<int>::min() ||
      v > std::numeric_limits<int>::max())
    return false;
  out = static_cast<int>(v);
  return true;
}

bool to_double(std::string_view s, double &out) {
  s = trim(s);
  if (s.empty())
    return false;
  const std::string t(s);
  char *end = nullptr;
  const double v = std::strtod(t.c_str(), &end);
  if (end != t.c_str() + t.size() || !std::isfinite(v))
    return false;
  out = v;
  return true;
}

bool is_alpha(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }

char upper(char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }

// The element an atom name implies, by the PDB's convention for its columns 13-16: a one-letter
// element is in column 14 (column 13 blank or a digit), a two-letter one in 13-14. A name that
// fills all four columns starting with H, in a residue the table knows, is a hydrogen (old files
// wrote HG21 for a valine's hydrogen, not mercury).
std::string element_from_name(std::string_view field, std::string_view residue) {
  if (field.size() < 2)
    return field.empty() || !is_alpha(field[0]) ? std::string() : std::string(1, upper(field[0]));
  const char c0 = field[0], c1 = field[1];
  if (c0 == ' ' || std::isdigit(static_cast<unsigned char>(c0)))
    return is_alpha(c1) ? std::string(1, upper(c1)) : std::string();
  if (!is_alpha(c0))
    return std::string();
  if (upper(c0) == 'H' || upper(c0) == 'D') {
    bool known = false;
    for (std::size_t r = 1; r < kRows && !known; ++r)
      known = trim(kTable[r].residue) == trim(residue);
    if (known)
      return std::string(1, upper(c0));
  }
  return is_alpha(c1) ? std::string{upper(c0), upper(c1)} : std::string(1, upper(c0));
}

bool is_water(const std::string &residue) {
  return residue == "HOH" || residue == "WAT" || residue == "DOD";
}

bool is_hydrogen(const std::string &element) { return element == "H" || element == "D"; }

// The table's radius and charge for an atom read from a PDB file.
void assign_from_table(atom &a, const molecule_read_params &p) {
  a.table_row = find_residue_atom(a.name, a.residue);
  if (a.table_row < 0) {
    a.radius = p.unknown_radius;
    a.charge = 0.0;
    return;
  }
  const residue_atom_info &r = kTable[static_cast<std::size_t>(a.table_row)];
  a.radius = p.radii == radius_kind::solvent_enlarged ? r.solvent_enlarged_radius : r.radius;
  a.charge = r.charge;
}

// What read_pdb, read_pqr and read_mmcif share: the model they are in, which atoms to keep, and
// alternate locations.
class atom_filter {
public:
  explicit atom_filter(const molecule_read_params &p) : _p(p) {}

  // A MODEL record: the next model, counting from 1 in file order (its serial is a label).
  void model() { ++_model; }
  int models() const { return _model; }
  // The model an atom read now is in: 0 before any MODEL record, else the last one's number
  // (an atom after ENDMDL and before the next MODEL stays in the one that ended).
  int current_model() const { return _model; }

  bool keep(const atom &a) {
    if (_p.model > 0 && a.model != 0 && a.model != _p.model)
      return false;
    if (_p.model > 1 && a.model == 0) // a file without MODEL records has only model 1
      return false;
    if (!_p.hetero && a.hetero)
      return false;
    if (!_p.water && is_water(a.residue))
      return false;
    if (!_p.hydrogens && is_hydrogen(a.element))
      return false;
    if (!_p.alt_locs && a.alt_loc != ' ') {
      std::string key = std::to_string(a.model) + '|' + a.chain + '|' +
                        std::to_string(a.residue_seq) + a.insertion + '|' + a.name;
      const auto it = _alt.find(key);
      if (it == _alt.end())
        _alt.emplace(std::move(key), a.alt_loc);
      else if (it->second != a.alt_loc)
        return false;
    }
    return true;
  }

private:
  const molecule_read_params &_p;
  int _model = 0;
  std::map<std::string, char> _alt;
};

void check_params(const char *who, const molecule_read_params &p) {
  const std::vector<std::string> bad = params_validate(p);
  if (!bad.empty())
    throw std::invalid_argument(std::string(who) + ": " + join(bad, "; "));
}

std::string where(const std::string &name, std::size_t line) {
  return name + ":" + std::to_string(line);
}

// A residue number with its insertion code, as PQR files write it ("52" or "52A").
bool residue_with_insertion(std::string_view s, int &seq, char &insertion) {
  insertion = ' ';
  if (!s.empty() && is_alpha(s.back())) {
    insertion = s.back();
    s.remove_suffix(1);
  }
  return to_int(s, seq);
}

// Write `m` to `filename` with `writer`, saying which file when it can't.
void write_to(const std::string &filename, const molecule &m,
              void (*writer)(std::ostream &, const molecule &)) {
  std::ofstream out(fs::path(filename), std::ios::binary);
  if (!out)
    throw molecule_file_error("write_molecule: can't open '" + filename + "' to write");
  try {
    writer(out, m);
  } catch (...) {
    out.close();
    std::error_code ec;
    fs::remove(fs::path(filename), ec); // a molecule the writer refuses leaves no file
    throw;
  }
  out.flush();
  if (!out)
    throw molecule_file_error("write_molecule: can't write '" + filename + "'");
}

// A residue's name, looked up in the atoms by chain, number and insertion code ("" when none has
// it): what a HELIX, SHEET or TURN record names its ends by.
std::string residue_name_at(const molecule &m, const std::string &chain, int seq, char insertion) {
  for (const atom &a : m.atoms)
    if (a.chain == chain && a.residue_seq == seq && a.insertion == insertion)
      return a.residue;
  return std::string();
}

// An atom's name in PDB columns 13-16: a four-character name fills them; a shorter one starts in
// column 14 when its element is one letter (" CA " for a C-alpha), else in column 13 ("FE  ").
std::string pdb_atom_name(const atom &a) {
  std::string n = a.name.substr(0, 4);
  if (n.size() < 4 && a.element.size() <= 1)
    n = " " + n;
  n.resize(4, ' ');
  return n;
}

// The characters write_pdb gives a chain whose name is longer than its one column (molecule.h):
// the PDB's 62 letters and digits, then the punctuation but quotes and backslash.
constexpr std::string_view kStandIns =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
    "!#$%&()*+,-./:;<=>?@[]^_{|}~";

// The character write_pdb writes in a chain's column: a one-character name itself, a blank for
// none, and a longer name a stand-in no other chain of the molecule uses, given in the order the
// chains come (the atoms', then the secondary structures'). Throws molecule_file_error when there
// are more longer names than stand-ins: a shared one would make two chains one in the file.
class pdb_chains {
public:
  explicit pdb_chains(const molecule &m) {
    std::array<bool, 256> used{};
    const auto mark = [&](const std::string &c) {
      if (c.size() == 1)
        used[static_cast<unsigned char>(c[0])] = true;
    };
    for (const atom &a : m.atoms)
      mark(a.chain);
    for (const secondary_structure &s : m.structures)
      mark(s.chain);
    std::size_t spare = 0;
    for (char c : kStandIns)
      spare += used[static_cast<unsigned char>(c)] ? 0 : 1;
    std::size_t next = 0;
    std::string first; // the first longer name
    const auto give = [&](const std::string &c) {
      if (c.size() <= 1 || _given.count(c))
        return;
      if (first.empty())
        first = c;
      while (next < kStandIns.size() && used[static_cast<unsigned char>(kStandIns[next])])
        ++next;
      _given.emplace(c, next < kStandIns.size() ? kStandIns[next++] : ' '); // ' ': refused below
    };
    for (const atom &a : m.atoms)
      give(a.chain);
    for (const secondary_structure &s : m.structures)
      give(s.chain);
    if (_given.size() > spare)
      throw molecule_file_error("write_pdb: " + std::to_string(_given.size()) +
                                " chains have names longer than a PDB file's one character (\"" +
                                first + "\" the first), and only " + std::to_string(spare) +
                                " characters are free to stand in for them; a .pqr keeps whole "
                                "names");
  }

  char operator()(const std::string &chain) const {
    if (chain.empty())
      return ' ';
    if (chain.size() == 1)
      return chain[0];
    return _given.at(chain);
  }

private:
  std::map<std::string, char> _given;
};

// Call f(model) for each model the atoms come from, in the order they first come.
template <class F> void each_model(const molecule &m, F &&f) {
  std::vector<int> models;
  for (const atom &a : m.atoms)
    if (std::find(models.begin(), models.end(), a.model) == models.end())
      models.push_back(a.model);
  for (int model : models)
    f(model);
}

class pdb_io : public molecule_file_io {
public:
  bool can_write() const override { return true; }
  void write(app &, const molecule &m, const std::string &filename) const override {
    write_to(filename, m, write_pdb);
  }
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  molecule read(app &, const std::string &filename, const molecule_read_params &p) const override {
    std::ifstream in(fs::path(filename), std::ios::binary);
    if (!in)
      throw molecule_file_error("read_molecule: can't open '" + filename + "'");
    return read_pdb(in, p, filename);
  }

private:
  std::string _id = "pdb : v1";
  std::vector<std::string> _ext{".pdb", ".ent", ".pdb1"};
};

class mmcif_io : public molecule_file_io {
public:
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  molecule read(app &, const std::string &filename, const molecule_read_params &p) const override {
    std::ifstream in(fs::path(filename), std::ios::binary);
    if (!in)
      throw molecule_file_error("read_molecule: can't open '" + filename + "'");
    return read_mmcif(in, p, filename);
  }

private:
  std::string _id = "mmcif : v1";
  std::vector<std::string> _ext{".cif", ".mmcif"};
};

class pqr_io : public molecule_file_io {
public:
  bool can_write() const override { return true; }
  void write(app &, const molecule &m, const std::string &filename) const override {
    write_to(filename, m, write_pqr);
  }
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  molecule read(app &, const std::string &filename, const molecule_read_params &p) const override {
    std::ifstream in(fs::path(filename), std::ios::binary);
    if (!in)
      throw molecule_file_error("read_molecule: can't open '" + filename + "'");
    return read_pqr(in, p, filename);
  }

private:
  std::string _id = "pqr : v1";
  std::vector<std::string> _ext{".pqr"};
};

class xyzr_io : public molecule_file_io {
public:
  bool can_write() const override { return true; }
  void write(app &, const molecule &m, const std::string &filename) const override {
    write_to(filename, m, write_xyzr);
  }
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  molecule read(app &, const std::string &filename, const molecule_read_params &) const override {
    std::ifstream in(fs::path(filename), std::ios::binary);
    if (!in)
      throw molecule_file_error("read_molecule: can't open '" + filename + "'");
    return read_xyzr(in, filename);
  }

private:
  std::string _id = "xyzr : v1";
  std::vector<std::string> _ext{".xyzr"};
};

class pts_io : public molecule_file_io {
public:
  bool can_write() const override { return true; }
  void write(app &, const molecule &m, const std::string &filename) const override {
    write_to(filename, m, write_pts);
  }
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  molecule read(app &, const std::string &filename, const molecule_read_params &) const override {
    std::ifstream in(fs::path(filename), std::ios::binary);
    if (!in)
      throw molecule_file_error("read_molecule: can't open '" + filename + "'");
    return read_pts(in, filename);
  }

private:
  std::string _id = "pts : v1";
  std::vector<std::string> _ext{".pts"};
};

// The app's molecule handlers: app.slot<T>() makes one per app, with the built-in formats, the
// first time it is asked (§1.3: no process-wide table).
struct molecule_io_slot {
  static constexpr const char *app_slot = "cvc.mol.molecule_handlers";
  file_handler_registry<molecule_file_io> handlers;
  molecule_io_slot() {
    handlers.insert(boost::shared_ptr<molecule_file_io>(new pdb_io));
    handlers.insert(boost::shared_ptr<molecule_file_io>(new mmcif_io));
    handlers.insert(boost::shared_ptr<molecule_file_io>(new pqr_io));
    handlers.insert(boost::shared_ptr<molecule_file_io>(new xyzr_io));
    handlers.insert(boost::shared_ptr<molecule_file_io>(new pts_io));
  }
};

} // namespace

// ---- the table ----

const residue_atom_info *residue_atom_table(std::size_t *rows) {
  if (rows)
    *rows = kRows;
  return kTable;
}

int find_residue_atom(std::string_view atom_name, std::string_view residue) {
  atom_name = trim(atom_name);
  residue = trim(residue);
  if (atom_name.empty() || residue.empty())
    return -1;
  for (std::size_t r = 0; r < kRows; ++r)
    if (trim(kTable[r].atom) == atom_name && trim(kTable[r].residue) == residue)
      return static_cast<int>(r);
  return -1;
}

// ---- the types ----

bool secondary_structure::contains(const std::string &c, int seq, char insertion) const {
  if (c != chain)
    return false;
  const auto key = [](int s, char i) { return std::pair<int, char>(s, i == ' ' ? '\0' : i); };
  const auto k = key(seq, insertion);
  return key(start_seq, start_insertion) <= k && k <= key(end_seq, end_insertion);
}

std::array<double, 6> molecule::bounds(bool with_radii) const {
  std::array<double, 6> b{0, 0, 0, 0, 0, 0};
  bool first = true;
  for (const atom &a : atoms) {
    const double r = with_radii ? a.radius : 0.0;
    const double lo[3] = {a.x - r, a.y - r, a.z - r}, hi[3] = {a.x + r, a.y + r, a.z + r};
    for (int k = 0; k < 3; ++k) {
      b[k] = first ? lo[k] : std::min(b[k], lo[k]);
      b[k + 3] = first ? hi[k] : std::max(b[k + 3], hi[k]);
    }
    first = false;
  }
  return b;
}

int molecule::structure_of(const atom &a) const {
  for (std::size_t s = 0; s < structures.size(); ++s)
    if (structures[s].contains(a.chain, a.residue_seq, a.insertion))
      return static_cast<int>(s);
  return -1;
}

// ---- the readers ----

molecule read_pdb(std::istream &in, const molecule_read_params &p, const std::string &name) {
  check_params("read_pdb", p);
  molecule m;
  atom_filter filter(p);
  std::string raw;
  std::size_t n = 0;
  const auto num = [&](std::string_view field, const char *what, double fallback,
                       bool required) -> double {
    double v = fallback;
    if (trim(field).empty()) {
      if (required)
        throw molecule_file_error(where(name, n) + ": the atom has no " + what);
      return v;
    }
    if (!to_double(field, v))
      throw molecule_file_error(where(name, n) + ": the atom's " + what + " '" +
                                std::string(trim(field)) + "' is not a number");
    return v;
  };
  const auto integer = [&](std::string_view field, const char *what) -> int {
    int v = 0;
    if (trim(field).empty())
      return 0;
    if (!to_int(field, v))
      throw molecule_file_error(where(name, n) + ": " + what + " '" + std::string(trim(field)) +
                                "' is not a whole number");
    return v;
  };
  while (std::getline(in, raw)) {
    ++n;
    std::string_view line(raw);
    if (const std::size_t cr = line.find('\r'); cr != std::string_view::npos)
      line = line.substr(0, cr);
    if (line.size() < 3)
      continue;
    const std::string_view rec = cols(line, 1, 6);
    if (rec.substr(0, 4) == "ATOM" || rec == "HETATM") {
      atom a;
      a.hetero = rec == "HETATM";
      // The serial is a label only; a file past 99,999 atoms may write it in hybrid-36.
      if (!to_int(cols(line, 7, 11), a.serial))
        a.serial = static_cast<int>(m.atoms.size()) + 1;
      const std::string_view name_field = cols(line, 13, 16);
      a.name = std::string(trim(name_field));
      a.alt_loc = col(line, 17);
      a.residue = std::string(trim(cols(line, 18, 20)));
      a.chain = chain_col(line, 22);
      a.residue_seq = integer(cols(line, 23, 26), "the residue number");
      a.insertion = col(line, 27);
      a.x = num(cols(line, 31, 38), "x", 0.0, true);
      a.y = num(cols(line, 39, 46), "y", 0.0, true);
      a.z = num(cols(line, 47, 54), "z", 0.0, true);
      a.occupancy = num(cols(line, 55, 60), "occupancy", 1.0, false);
      a.b_factor = num(cols(line, 61, 66), "temperature factor", 0.0, false);
      const std::string_view el = trim(cols(line, 77, 78));
      if (!el.empty() && std::all_of(el.begin(), el.end(), is_alpha)) {
        a.element.clear();
        for (char c : el)
          a.element += upper(c);
      } else {
        a.element = element_from_name(name_field, a.residue);
      }
      a.model = filter.current_model();
      if (!filter.keep(a))
        continue;
      assign_from_table(a, p);
      m.atoms.push_back(std::move(a));
    } else if (rec.substr(0, 5) == "MODEL") {
      filter.model();
      m.models = filter.models();
    } else if (rec.substr(0, 5) == "HELIX") {
      secondary_structure s;
      s.type = secondary_structure::kind::helix;
      s.id = std::string(trim(cols(line, 12, 14)));
      s.chain = chain_col(line, 20);
      s.start_seq = integer(cols(line, 22, 25), "HELIX's first residue");
      s.start_insertion = col(line, 26);
      s.end_seq = integer(cols(line, 34, 37), "HELIX's last residue");
      s.end_insertion = col(line, 38);
      s.helix_class = integer(cols(line, 39, 40), "HELIX's class");
      m.structures.push_back(std::move(s));
    } else if (rec.substr(0, 5) == "SHEET") {
      secondary_structure s;
      s.type = secondary_structure::kind::sheet;
      s.strand = integer(cols(line, 8, 10), "SHEET's strand");
      s.id = std::string(trim(cols(line, 12, 14)));
      s.chain = chain_col(line, 22);
      s.start_seq = integer(cols(line, 23, 26), "SHEET's first residue");
      s.start_insertion = col(line, 27);
      s.end_seq = integer(cols(line, 34, 37), "SHEET's last residue");
      s.end_insertion = col(line, 38);
      s.sense = integer(cols(line, 39, 40), "SHEET's sense");
      m.structures.push_back(std::move(s));
    } else if (rec.substr(0, 4) == "TURN") {
      secondary_structure s;
      s.type = secondary_structure::kind::turn;
      s.id = std::string(trim(cols(line, 12, 14)));
      s.chain = chain_col(line, 20);
      s.start_seq = integer(cols(line, 21, 24), "TURN's first residue");
      s.start_insertion = col(line, 25);
      s.end_seq = integer(cols(line, 32, 35), "TURN's last residue");
      s.end_insertion = col(line, 36);
      m.structures.push_back(std::move(s));
    } else if (rec == "HEADER") {
      m.id = std::string(trim(cols(line, 63, 66)));
    } else if (rec.substr(0, 5) == "TITLE") {
      const std::string_view t = trim(cols(line, 11, 80));
      if (!t.empty())
        m.title += (m.title.empty() ? "" : " ") + std::string(t);
    }
  }
  if (in.bad())
    throw molecule_file_error(name + ": can't read it");
  return m;
}

molecule read_pqr(std::istream &in, const molecule_read_params &p, const std::string &name) {
  check_params("read_pqr", p);
  molecule m;
  atom_filter filter(p);
  std::string raw;
  std::size_t n = 0;
  while (std::getline(in, raw)) {
    ++n;
    std::istringstream ss(raw);
    std::vector<std::string> t;
    for (std::string w; ss >> w;)
      t.push_back(w);
    if (t.empty())
      continue;
    if (t[0] == "MODEL") {
      filter.model();
      m.models = filter.models();
      continue;
    }
    if (t[0] != "ATOM" && t[0] != "HETATM")
      continue;
    // ATOM serial name residue [chain] residue_seq x y z charge radius
    if (t.size() != 10 && t.size() != 11)
      throw molecule_file_error(where(name, n) + ": an ATOM line has " + std::to_string(t.size()) +
                                " fields, not 10 or 11 (record serial name residue [chain] "
                                "residue_seq x y z charge radius)");
    const std::size_t k = t.size();
    atom a;
    a.hetero = t[0] == "HETATM";
    if (!to_int(t[1], a.serial))
      a.serial = static_cast<int>(m.atoms.size()) + 1;
    a.name = t[2];
    a.residue = t[3];
    if (k == 11)
      a.chain = t[4]; // whole: write_pqr writes an mmCIF chain's longer name so
    if (!residue_with_insertion(t[k - 6], a.residue_seq, a.insertion))
      throw molecule_file_error(where(name, n) + ": the residue number '" + t[k - 6] +
                                "' is not a whole number");
    double *const v[5] = {&a.x, &a.y, &a.z, &a.charge, &a.radius};
    const char *const what[5] = {"x", "y", "z", "charge", "radius"};
    for (int i = 0; i < 5; ++i)
      if (!to_double(t[k - 5 + static_cast<std::size_t>(i)], *v[i]))
        throw molecule_file_error(where(name, n) + ": the atom's " + what[i] + " '" +
                                  t[k - 5 + static_cast<std::size_t>(i)] + "' is not a number");
    if (a.radius < 0)
      throw molecule_file_error(where(name, n) + ": the atom's radius is negative");
    const std::string padded = a.name.size() < 4 ? " " + a.name : a.name;
    a.element = element_from_name(padded, a.residue);
    a.model = filter.current_model();
    if (filter.keep(a))
      m.atoms.push_back(std::move(a));
  }
  if (in.bad())
    throw molecule_file_error(name + ": can't read it");
  return m;
}

// ---- mmCIF ----

namespace {

// A tag's category and item: "_atom_site.cartn_x" is "atom_site" and "cartn_x".
std::pair<std::string, std::string> split_tag(const std::string &tag) {
  const std::size_t dot = tag.find('.');
  if (dot == std::string::npos)
    return {tag.substr(1), std::string()};
  return {tag.substr(1, dot - 1), tag.substr(dot + 1)};
}

int column_of(const std::vector<std::string> &items, std::string_view item) {
  for (std::size_t i = 0; i < items.size(); ++i)
    if (items[i] == item)
      return static_cast<int>(i);
  return -1;
}

// The row's value in column `c`: "" for ? and . (a value the file hasn't) or no such column.
std::string_view text_of(const std::vector<cif_value> &row, int c) {
  if (c < 0 || static_cast<std::size_t>(c) >= row.size())
    return {};
  const cif_value &v = row[static_cast<std::size_t>(c)];
  return v.null() ? std::string_view() : std::string_view(v.text);
}

// The author's value (column `a`), else the label's (`b`).
std::string_view either(const std::vector<cif_value> &row, int a, int b) {
  const std::string_view s = text_of(row, a);
  return s.empty() ? text_of(row, b) : s;
}

// A title's lines, each trimmed, joined by a space (as read_pdb joins TITLE's).
std::string one_line(std::string_view s) {
  std::string out;
  while (!s.empty()) {
    const std::size_t nl = s.find('\n');
    const std::string_view l = trim(s.substr(0, nl));
    if (!l.empty())
      out += (out.empty() ? "" : " ") + std::string(l);
    s = nl == std::string_view::npos ? std::string_view() : s.substr(nl + 1);
  }
  return out;
}

// The _atom_site columns read_mmcif reads, -1 for each the file hasn't.
struct atom_site_columns {
  int group = -1, id = -1, type_symbol = -1, label_atom = -1, alt = -1, label_comp = -1,
      label_asym = -1, label_seq = -1, insertion = -1, x = -1, y = -1, z = -1, occupancy = -1,
      b_factor = -1, auth_seq = -1, auth_comp = -1, auth_asym = -1, auth_atom = -1, model = -1;

  explicit atom_site_columns(const std::vector<std::string> &items) {
    const auto at = [&](std::string_view item) { return column_of(items, item); };
    group = at("group_pdb");
    id = at("id");
    type_symbol = at("type_symbol");
    label_atom = at("label_atom_id");
    alt = at("label_alt_id");
    label_comp = at("label_comp_id");
    label_asym = at("label_asym_id");
    label_seq = at("label_seq_id");
    insertion = at("pdbx_pdb_ins_code");
    x = at("cartn_x");
    y = at("cartn_y");
    z = at("cartn_z");
    occupancy = at("occupancy");
    b_factor = at("b_iso_or_equiv");
    auth_seq = at("auth_seq_id");
    auth_comp = at("auth_comp_id");
    auth_asym = at("auth_asym_id");
    auth_atom = at("auth_atom_id");
    model = at("pdbx_pdb_model_num");
  }
};

// read_mmcif's handler: the atoms as their rows come, the few small categories it reads kept as
// tables until the file ends.
class mmcif_reader : public cif_handler {
public:
  mmcif_reader(molecule &m, const molecule_read_params &p, const std::string &name)
      : _m(m), _p(p), _name(name), _filter(p), _columns(std::vector<std::string>()) {}

  bool block(const std::string &name) override {
    flush();
    if (++_blocks > 1)
      return false; // the first data block only
    _m.id = name;   // until _entry.id says
    return true;
  }

  void item(const std::string &tag, const cif_value &value) override {
    auto [category, item] = split_tag(tag);
    if (_single.category != category || _single.column(item) >= 0) {
      flush();
      _single.category = std::move(category);
      _single.rows.assign(1, std::vector<cif_value>());
    }
    _single.items.push_back(std::move(item));
    _single.rows.front().push_back(value);
  }

  void loop(const std::vector<std::string> &tags) override {
    flush();
    std::vector<std::string> items;
    for (const std::string &t : tags)
      items.push_back(split_tag(t).second);
    begin(split_tag(tags.front()).first, items);
  }

  void row(const std::vector<cif_value> &values) override { take(values); }
  void end_loop() override { _now = what::none; }

  // After the file: the last items, the models, the secondary structures and the stand-ins.
  void finish() {
    flush();
    if (_models.size() <= 1) {
      for (atom &a : _m.atoms)
        a.model = 0;
      _m.models = 0;
    } else {
      _m.models = static_cast<int>(_models.size());
    }
    structures();
  }

private:
  enum class what { none, atoms, kept, entry, structure };

  // The items of one category outside a loop, read as a loop of one row.
  void flush() {
    if (_single.category.empty())
      return;
    begin(_single.category, _single.items);
    take(_single.rows.front());
    _now = what::none;
    _single = cif_table();
  }

  void begin(const std::string &category, const std::vector<std::string> &items) {
    _now = what::none;
    if (category == "atom_site") {
      _columns = atom_site_columns(items);
      const int xyz[3] = {_columns.x, _columns.y, _columns.z};
      for (int k = 0; k < 3; ++k)
        if (xyz[k] < 0)
          throw molecule_file_error(_name + ": _atom_site has no Cartn_" + "xyz"[k]);
      if (_columns.auth_atom < 0 && _columns.label_atom < 0)
        throw molecule_file_error(_name +
                                  ": _atom_site has neither auth_atom_id nor label_atom_id");
      _now = what::atoms;
    } else if (category == "struct_conf" || category == "struct_sheet_range" ||
               category == "struct_sheet_order") {
      _kept.push_back(cif_table{category, items, {}});
      _now = what::kept;
    } else if (category == "entry") {
      _entry_id = column_of(items, "id");
      _now = what::entry;
    } else if (category == "struct") {
      _title = column_of(items, "title");
      _now = what::structure;
    }
  }

  void take(const std::vector<cif_value> &row) {
    switch (_now) {
    case what::atoms:
      atom_row(row);
      break;
    case what::kept:
      _kept.back().rows.push_back(row);
      break;
    case what::entry:
      if (!text_of(row, _entry_id).empty())
        _m.id = std::string(text_of(row, _entry_id));
      break;
    case what::structure:
      _m.title = one_line(text_of(row, _title));
      break;
    case what::none:
      break;
    }
  }

  std::string at(const std::vector<cif_value> &row, int c) const {
    return where(_name, c >= 0 ? row[static_cast<std::size_t>(c)].line : row.front().line);
  }

  double number(const std::vector<cif_value> &row, int c, const char *what, double fallback,
                bool required) const {
    const std::string_view s = text_of(row, c);
    if (s.empty()) {
      if (required)
        throw molecule_file_error(at(row, c) + ": the atom has no " + what);
      return fallback;
    }
    double v = fallback;
    if (!to_double(s, v))
      throw molecule_file_error(at(row, c) + ": the atom's " + what + " '" + std::string(s) +
                                "' is not a number");
    return v;
  }

  int whole(const std::vector<cif_value> &row, std::string_view s, int c, const char *what) const {
    int v = 0;
    if (!s.empty() && !to_int(s, v))
      throw molecule_file_error(at(row, c) + ": " + what + " '" + std::string(s) +
                                "' is not a whole number");
    return v;
  }

  // The model `num` (pdbx_PDB_model_num) is, counting from 1 in file order.
  int model_of(std::string_view num) {
    if (_last_model > 0 && num == _last_num)
      return _last_model;
    _last_num.assign(num);
    const auto it = _models.find(_last_num);
    _last_model =
        it != _models.end()
            ? it->second
            : _models.emplace(_last_num, static_cast<int>(_models.size()) + 1).first->second;
    return _last_model;
  }

  void atom_row(const std::vector<cif_value> &r) {
    const atom_site_columns &c = _columns;
    atom a;
    a.hetero = c.group >= 0 ? text_of(r, c.group) == "HETATM"
                            : c.label_seq >= 0 && text_of(r, c.label_seq).empty();
    if (!to_int(text_of(r, c.id), a.serial))
      a.serial = static_cast<int>(_m.atoms.size()) + 1;
    a.name = std::string(either(r, c.auth_atom, c.label_atom));
    if (a.name.empty())
      throw molecule_file_error(at(r, c.auth_atom >= 0 ? c.auth_atom : c.label_atom) +
                                ": the atom has no name");
    if (const std::string_view alt = text_of(r, c.alt); !alt.empty())
      a.alt_loc = alt.front();
    a.residue = std::string(either(r, c.auth_comp, c.label_comp));
    a.chain = std::string(either(r, c.auth_asym, c.label_asym));
    a.label_chain = std::string(text_of(r, c.label_asym));
    const int seq_column = text_of(r, c.auth_seq).empty() ? c.label_seq : c.auth_seq;
    a.residue_seq = whole(r, text_of(r, seq_column), seq_column, "the residue number");
    if (const std::string_view ins = text_of(r, c.insertion); !ins.empty())
      a.insertion = ins.front();
    a.x = number(r, c.x, "x", 0.0, true);
    a.y = number(r, c.y, "y", 0.0, true);
    a.z = number(r, c.z, "z", 0.0, true);
    a.occupancy = number(r, c.occupancy, "occupancy", 1.0, false);
    a.b_factor = number(r, c.b_factor, "B-factor", 0.0, false);
    for (char ch : text_of(r, c.type_symbol)) { // "FE", "Fe"; a charge after it is not read
      if (!is_alpha(ch))
        break;
      a.element += upper(ch);
    }
    if (a.element.empty())
      a.element = element_from_name(a.name.size() < 4 ? " " + a.name : a.name, a.residue);
    a.model = model_of(text_of(r, c.model));
    if (!_filter.keep(a))
      return;
    assign_from_table(a, _p);
    _m.atoms.push_back(std::move(a));
  }

  // The helices of _struct_conf, the strands of _struct_sheet_range (each one's sense from
  // _struct_sheet_order), then _struct_conf's turns: a PDB file's HELIX, SHEET and TURN order.
  void structures() {
    std::map<std::pair<std::string, std::string>, int> senses; // (sheet, strand) -> its sense
    for (const cif_table &t : _kept) {
      if (t.category != "struct_sheet_order")
        continue;
      const int sheet = t.column("sheet_id"), strand = t.column("range_id_2"),
                sense = t.column("sense");
      for (const auto &r : t.rows) {
        const std::string s = lower(std::string(text_of(r, sense)));
        senses[{std::string(text_of(r, sheet)), std::string(text_of(r, strand))}] =
            s == "parallel"                               ? 1
            : s == "anti-parallel" || s == "antiparallel" ? -1
                                                          : 0;
      }
    }
    const auto ends = [&](const std::vector<cif_value> &r, const cif_table &t,
                          secondary_structure &s, const char *what) {
      s.chain = std::string(either(r, t.column("beg_auth_asym_id"), t.column("beg_label_asym_id")));
      for (const bool first : {true, false}) {
        const std::string b = first ? "beg" : "end";
        const int auth = t.column(b + "_auth_seq_id"), label = t.column(b + "_label_seq_id");
        const int c = text_of(r, auth).empty() ? label : auth;
        const std::string what_end = std::string(what) + (first ? "'s first" : "'s last");
        (first ? s.start_seq : s.end_seq) =
            whole(r, text_of(r, c), c, (what_end + " residue").c_str());
        const std::string_view ins = text_of(r, t.column("pdbx_" + b + "_pdb_ins_code"));
        (first ? s.start_insertion : s.end_insertion) = ins.empty() ? ' ' : ins.front();
      }
    };
    std::vector<secondary_structure> turns;
    for (const cif_table &t : _kept) {
      if (t.category != "struct_conf")
        continue;
      const int type = t.column("conf_type_id"), id = t.column("id"),
                helix_id = t.column("pdbx_pdb_helix_id"),
                helix_class = t.column("pdbx_pdb_helix_class");
      for (const auto &r : t.rows) {
        const std::string kind = lower(std::string(text_of(r, type)));
        secondary_structure s;
        if (kind.rfind("helx", 0) == 0)
          s.type = secondary_structure::kind::helix;
        else if (kind.rfind("turn", 0) == 0)
          s.type = secondary_structure::kind::turn;
        else
          continue; // a strand or bend: the strands come from _struct_sheet_range
        s.id = std::string(either(r, helix_id, id));
        ends(r, t, s, s.type == secondary_structure::kind::helix ? "the helix" : "the turn");
        if (s.type == secondary_structure::kind::helix)
          s.helix_class = whole(r, text_of(r, helix_class), helix_class, "the helix's class");
        (s.type == secondary_structure::kind::turn ? turns : _m.structures).push_back(std::move(s));
      }
    }
    for (const cif_table &t : _kept) {
      if (t.category != "struct_sheet_range")
        continue;
      const int sheet = t.column("sheet_id"), strand = t.column("id");
      for (const auto &r : t.rows) {
        secondary_structure s;
        s.type = secondary_structure::kind::sheet;
        s.id = std::string(text_of(r, sheet));
        s.strand = whole(r, text_of(r, strand), strand, "the strand's number");
        ends(r, t, s, "the strand");
        const auto it = senses.find({s.id, std::string(text_of(r, strand))});
        s.sense = it == senses.end() ? 0 : it->second;
        _m.structures.push_back(std::move(s));
      }
    }
    for (secondary_structure &s : turns)
      _m.structures.push_back(std::move(s));
  }

  molecule &_m;
  const molecule_read_params &_p;
  const std::string &_name;
  atom_filter _filter;
  int _blocks = 0;
  what _now = what::none;
  atom_site_columns _columns;
  cif_table _single;                  // a category's items outside a loop, as they come
  std::vector<cif_table> _kept;       // _struct_conf, _struct_sheet_range, _struct_sheet_order
  int _entry_id = -1, _title = -1;    // their columns in _entry and _struct
  std::map<std::string, int> _models; // pdbx_PDB_model_num -> its number from 1, in file order
  std::string _last_num;              // the last atom's pdbx_PDB_model_num
  int _last_model = 0;                // and its model
};

} // namespace

molecule read_mmcif(std::istream &in, const molecule_read_params &p, const std::string &name) {
  check_params("read_mmcif", p);
  molecule m;
  mmcif_reader r(m, p, name);
  parse_cif(in, r, name);
  r.finish();
  return m;
}

molecule read_xyzr(std::istream &in, const std::string &name) {
  molecule m;
  std::string raw;
  std::size_t n = 0;
  while (std::getline(in, raw)) {
    ++n;
    const std::string_view line = trim(raw);
    if (line.empty() || line.front() == '#')
      continue;
    std::istringstream ss{std::string(line)};
    std::vector<std::string> t;
    for (std::string w; ss >> w;)
      t.push_back(w);
    if (t.size() != 4)
      throw molecule_file_error(where(name, n) + ": " + std::to_string(t.size()) +
                                " fields, not four (x y z radius)");
    atom a;
    a.serial = static_cast<int>(m.atoms.size()) + 1;
    double *const v[4] = {&a.x, &a.y, &a.z, &a.radius};
    for (int i = 0; i < 4; ++i)
      if (!to_double(t[static_cast<std::size_t>(i)], *v[i]))
        throw molecule_file_error(where(name, n) + ": '" + t[static_cast<std::size_t>(i)] +
                                  "' is not a number");
    if (a.radius < 0)
      throw molecule_file_error(where(name, n) + ": the radius is negative");
    m.atoms.push_back(std::move(a));
  }
  if (in.bad())
    throw molecule_file_error(name + ": can't read it");
  return m;
}

// ---- files ----

molecule read_pts(std::istream &in, const std::string &name) {
  molecule m;
  std::string raw;
  std::size_t n = 0;
  bool counted = false;
  while (std::getline(in, raw)) {
    ++n;
    const std::string_view line = trim(raw);
    if (line.empty() || line.front() == '#')
      continue;
    std::istringstream ss{std::string(line)};
    std::vector<std::string> t;
    for (std::string w; ss >> w;)
      t.push_back(w);
    if (!counted) {
      int count = 0;
      if (t.size() != 1 || !to_int(t[0], count) || count < 0)
        throw molecule_file_error(where(name, n) + ": '" + std::string(line) +
                                  "' is not a count of points");
      counted = true;
      m.atoms.reserve(static_cast<std::size_t>(count));
      continue;
    }
    if (t.size() != 4)
      throw molecule_file_error(where(name, n) + ": " + std::to_string(t.size()) +
                                " fields, not four (x y z radius)");
    atom a;
    a.serial = static_cast<int>(m.atoms.size()) + 1;
    double *const v[4] = {&a.x, &a.y, &a.z, &a.radius};
    for (int i = 0; i < 4; ++i)
      if (!to_double(t[static_cast<std::size_t>(i)], *v[i]))
        throw molecule_file_error(where(name, n) + ": '" + t[static_cast<std::size_t>(i)] +
                                  "' is not a number");
    if (a.radius < 0)
      throw molecule_file_error(where(name, n) + ": the radius is negative");
    m.atoms.push_back(std::move(a));
  }
  if (in.bad())
    throw molecule_file_error(name + ": can't read it");
  return m;
}

molecule molecule_file_io::read(app &, const std::string &filename,
                                const molecule_read_params &) const {
  throw molecule_file_error("read_molecule: '" + filename + "': the " + id() +
                            " handler can't read");
}

file_handler_registry<molecule_file_io> &molecule_handlers(app &ctx) {
  return ctx.slot<molecule_io_slot>().handlers;
}

std::vector<std::string> molecule_read_extensions(app &ctx) {
  std::set<std::string> out;
  for (const auto &h : molecule_handlers(ctx).all())
    if (h->can_read())
      for (const std::string &e : h->extensions())
        out.insert(e);
  return std::vector<std::string>(out.begin(), out.end());
}

molecule read_molecule(app &ctx, const std::string &filename, const molecule_read_params &p) {
  check_params("read_molecule", p);
  const std::string ext = extension_of(filename);
  std::vector<std::string> errors;
  bool any = false;
  for (const auto &h : molecule_handlers(ctx).for_extension(ext)) {
    if (!h->can_read())
      continue;
    any = true;
    try {
      molecule m = h->read(ctx, filename, p);
      if (m.empty()) {
        std::string why = "read_molecule: '" + filename + "' has no atoms";
        if (p.model > 0 && m.models > 0)
          why += " in MODEL " + std::to_string(p.model) + " (it has " + std::to_string(m.models) +
                 " models)";
        else if (p.model > 1)
          why += " in MODEL " + std::to_string(p.model) + " (it has no MODEL records)";
        throw molecule_file_error(why);
      }
      return m;
    } catch (const std::exception &e) {
      errors.push_back(e.what());
    }
  }
  if (!any)
    throw molecule_file_error("read_molecule: '" + filename + "': no reader for '" + ext +
                              "' (this app reads " + join(molecule_read_extensions(ctx), ", ") +
                              ")");
  throw molecule_file_error(errors.size() == 1 ? errors.front() : join(errors, "; "));
}

void molecule_file_io::write(app &, const molecule &, const std::string &filename) const {
  throw molecule_file_error("write_molecule: '" + filename + "': the " + id() +
                            " handler can't write");
}

std::vector<std::string> molecule_write_extensions(app &ctx) {
  std::set<std::string> out;
  for (const auto &h : molecule_handlers(ctx).all())
    if (h->can_write())
      for (const std::string &e : h->extensions())
        out.insert(e);
  return std::vector<std::string>(out.begin(), out.end());
}

void write_molecule(app &ctx, const molecule &m, const std::string &filename) {
  const std::string ext = extension_of(filename);
  for (const auto &h : molecule_handlers(ctx).for_extension(ext))
    if (h->can_write()) {
      h->write(ctx, m, filename);
      return;
    }
  throw molecule_file_error("write_molecule: '" + filename + "': no writer for '" + ext +
                            "' (this app writes " + join(molecule_write_extensions(ctx), ", ") +
                            ")");
}

void write_pdb(std::ostream &out, const molecule &m) {
  const pdb_chains chains(m); // before a line is written: it throws when the stand-ins run out
  char b[128];
  if (!m.id.empty()) {
    std::snprintf(b, sizeof b, "HEADER    %-40s%-9s   %-4.4s", "", "", m.id.c_str());
    out << b << "\n";
  }
  // TITLE: 70 characters on the first line, 68 on each continuation line (numbered from 2),
  // broken at a blank where there is one.
  for (std::size_t at = 0, line = 1; at < m.title.size(); ++line) {
    std::size_t take = std::min<std::size_t>(line == 1 ? 70 : 68, m.title.size() - at);
    if (at + take < m.title.size()) {
      const std::size_t sp = m.title.rfind(' ', at + take);
      if (sp != std::string::npos && sp > at)
        take = sp - at;
    }
    const std::string part = m.title.substr(at, take);
    if (line == 1)
      out << "TITLE     " << part << "\n";
    else
      out << "TITLE   " << (line < 10 ? " " : "") << line << " " << part << "\n";
    at += take;
    while (at < m.title.size() && m.title[at] == ' ')
      ++at;
  }
  int helices = 0, turns = 0;
  for (const secondary_structure &s : m.structures) {
    const std::string r0 = residue_name_at(m, s.chain, s.start_seq, s.start_insertion);
    const std::string r1 = residue_name_at(m, s.chain, s.end_seq, s.end_insertion);
    const char c = chains(s.chain);
    switch (s.type) {
    case secondary_structure::kind::helix:
      std::snprintf(b, sizeof b, "HELIX  %3d %3.3s %3.3s %c %4d%c %3.3s %c %4d%c%2d", ++helices,
                    s.id.c_str(), r0.c_str(), c, s.start_seq, s.start_insertion, r1.c_str(), c,
                    s.end_seq, s.end_insertion, s.helix_class);
      break;
    case secondary_structure::kind::sheet: {
      int strands = 0;
      for (const secondary_structure &t : m.structures)
        strands += t.type == secondary_structure::kind::sheet && t.id == s.id ? 1 : 0;
      std::snprintf(b, sizeof b, "SHEET  %3d %3.3s%2d %3.3s %c%4d%c %3.3s %c%4d%c%2d", s.strand,
                    s.id.c_str(), strands, r0.c_str(), c, s.start_seq, s.start_insertion,
                    r1.c_str(), c, s.end_seq, s.end_insertion, s.sense);
      break;
    }
    case secondary_structure::kind::turn:
      std::snprintf(b, sizeof b, "TURN   %3d %3.3s %3.3s %c%4d%c %3.3s %c%4d%c", ++turns,
                    s.id.c_str(), r0.c_str(), c, s.start_seq, s.start_insertion, r1.c_str(), c,
                    s.end_seq, s.end_insertion);
      break;
    }
    out << b << "\n";
  }
  each_model(m, [&](int model) {
    if (model > 0) {
      std::snprintf(b, sizeof b, "MODEL     %4d", model);
      out << b << "\n";
    }
    for (const atom &a : m.atoms) {
      if (a.model != model)
        continue;
      std::snprintf(b, sizeof b,
                    "%-6s%5d %4s%c%3.3s %c%4d%c   %8.3f%8.3f%8.3f%6.2f%6.2f          %2.2s",
                    a.hetero ? "HETATM" : "ATOM", a.serial, pdb_atom_name(a).c_str(), a.alt_loc,
                    a.residue.c_str(), chains(a.chain), a.residue_seq, a.insertion, a.x, a.y, a.z,
                    a.occupancy, a.b_factor, a.element.c_str());
      out << b << "\n";
    }
    if (model > 0)
      out << "ENDMDL\n";
  });
  out << "END\n";
}

void write_pqr(std::ostream &out, const molecule &m) {
  char b[192];
  each_model(m, [&](int model) {
    if (model > 0) {
      std::snprintf(b, sizeof b, "MODEL     %4d", model);
      out << b << "\n";
    }
    for (const atom &a : m.atoms) {
      if (a.model != model)
        continue;
      const std::string name = a.name.empty() ? "X" : a.name;
      const std::string residue = a.residue.empty() ? "UNK" : a.residue;
      std::string seq = std::to_string(a.residue_seq);
      if (a.insertion != ' ')
        seq += a.insertion;
      const std::string chain = a.chain.empty() ? std::string() : a.chain + " ";
      std::snprintf(b, sizeof b, "%-6s%5d %-4s %3s %s%5s    %.3f %.3f %.3f %.4f %.4f",
                    a.hetero ? "HETATM" : "ATOM", a.serial, name.c_str(), residue.c_str(),
                    chain.c_str(), seq.c_str(), a.x, a.y, a.z, a.charge, a.radius);
      out << b << "\n";
    }
    if (model > 0)
      out << "ENDMDL\n";
  });
  out << "END\n";
}

void write_pts(std::ostream &out, const molecule &m) {
  out << m.atoms.size() << "\n";
  write_xyzr(out, m);
}

void write_xyzr(std::ostream &out, const molecule &m) {
  for (const atom &a : m.atoms)
    out << param_detail::format_double(a.x) << ' ' << param_detail::format_double(a.y) << ' '
        << param_detail::format_double(a.z) << ' ' << param_detail::format_double(a.radius) << "\n";
}

} // namespace mol
} // namespace cvc
