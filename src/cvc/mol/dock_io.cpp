/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol docking files (dock_io.h): F2Dock's parameter file as TexMol's F2DockClient wrote it
// (src/F2DockClient/dockingParams.cpp, transfix/TexMol ed20eae, UT LGPL-2.1) and its pose table as
// F2Dock writes it (src/f2dock/Docking.cpp's printInputParamters and printIntermediateStats,
// transfix/F2Dock bfd4a19, UT LGPL-2.1), read by their column lines as the client's
// SummaryResults did; each app's handlers for them.

#include <algorithm>
#include <array>
#include <boost/shared_ptr.hpp>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/mol/dock_io.h>
#include <filesystem>
#include <fstream>
#include <istream>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace cvc {
namespace mol {

namespace {

constexpr double kNone = std::numeric_limits<double>::quiet_NaN();

std::string format(const char *fmt, ...) {
  char buf[512];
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

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim(std::string_view s) {
  std::size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return std::string(s.substr(a, b - a));
}

std::string extension_of(const std::string &filename) {
  const std::string name = fs::path(filename).filename().string();
  const std::size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0)
    return std::string();
  return lower(name.substr(dot));
}

// A line without its trailing CR, so a file written on Windows reads the same.
void strip_cr(std::string &line) {
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
}

// A comment line's text: its leading '#' characters and the spaces and tabs around them stripped,
// however many (F2Dock writes "# \t key = value", "#\t COLNAME ...", and "# # center of ...",
// because its lines carry a "\n# " prefix from the line before).
std::string comment_text(std::string_view line) {
  std::size_t i = 0;
  while (i < line.size() && (line[i] == '#' || line[i] == ' ' || line[i] == '\t'))
    ++i;
  return trim(line.substr(i));
}

bool is_comment(std::string_view line) {
  const std::string t = trim(line);
  return !t.empty() && t[0] == '#';
}

bool starts_with(const std::string &s, std::string_view p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

std::vector<std::string> split(std::string_view s) {
  std::vector<std::string> out;
  std::istringstream in{std::string(s)};
  std::string w;
  while (in >> w)
    out.push_back(w);
  return out;
}

// A decimal from a field, or a molecule_file_error naming where it was.
double number(const std::string &field, const std::string &where, const std::string &what) {
  const std::string s = trim(field);
  char *end = nullptr;
  const double v = s.empty() ? 0.0 : std::strtod(s.c_str(), &end);
  if (s.empty() || *end != '\0')
    throw molecule_file_error(where + ": " + what + " '" + s + "' isn't a number");
  return v;
}

int whole(const std::string &field, const std::string &where, const std::string &what) {
  const double v = number(field, where, what);
  return static_cast<int>(std::lround(v));
}

// The number after "<label>" in `text`, or NaN when it is not there; `text` is a comment's text.
// "number of peaks = 108" -> after("number of peaks") is 108.
double after(const std::string &text, std::string_view label) {
  if (!starts_with(text, label))
    return kNone;
  std::string rest = trim(text.substr(label.size()));
  if (!rest.empty() && rest[0] == '=')
    rest = trim(rest.substr(1));
  const std::vector<std::string> words = split(rest);
  if (words.empty())
    return kNone;
  char *end = nullptr;
  const double v = std::strtod(words[0].c_str(), &end);
  return end == words[0].c_str() ? kNone : v;
}

// "<name> = <value>" out of `text`, where the name is one token; false when it is not that shape.
bool key_value(const std::string &text, std::string &key, std::string &value) {
  const std::size_t eq = text.find('=');
  if (eq == std::string::npos)
    return false;
  const std::string name = trim(text.substr(0, eq));
  if (name.empty() || name.find_first_of(" \t") != std::string::npos)
    return false;
  key = name;
  value = trim(text.substr(eq + 1));
  return true;
}

// ---- the pose table's columns ----

// The names F2Dock's COLNAME lines carry, in the order it writes them; `imaginary` is its
// breakDownScores table (32 columns, with the imaginary parts), `reranked` GB-Rerank's four more,
// which come first.
std::vector<std::string> column_names(bool imaginary, bool reranked) {
  std::vector<std::string> out;
  if (reranked)
    out = {"new_rank", "new_score", "delgpol", "areaprop"};
  out.push_back("rank");
  out.push_back("score");
  out.push_back("shape");
  out.insert(out.end(), {"ssr", "ccr", "scr"});
  if (imaginary)
    out.insert(out.end(), {"ssi", "cci", "sci"});
  out.insert(out.end(), {"elec", "hbond", "hydrophobicity", "smplcomp", "vdw", "clashes", "pgsol",
                         "pgsolh", "deldispe"});
  for (int i = 1; i <= 12; ++i)
    out.push_back("mat" + std::to_string(i));
  out.push_back("conf");
  out.push_back("rmsd");
  return out;
}

// Whether a results set carries the imaginary parts: its statistics' column count when it has one,
// else whether any pose holds one.
bool has_imaginary(const dock_results &r) {
  if (r.statistics.columns > 0)
    return r.statistics.columns == 32 || r.statistics.columns == 36;
  for (const dock_pose &p : r.poses)
    if (!std::isnan(p.ssi) || !std::isnan(p.cci) || !std::isnan(p.sci))
      return true;
  return false;
}

// What each COLNAME says the column is, for the lines a writer writes.
const char *column_type(const std::string &name) {
  return name == "rank" || name == "new_rank" || name == "clashes" || name == "conf" ? "int"
                                                                                     : "float";
}
const char *column_doc(const std::string &name) {
  if (name == "rank")
    return "rank of this docking result according to the F2Dock scoring function";
  if (name == "score")
    return "overall F2Dock score, the higher the better";
  if (name == "shape")
    return "shape complementarity score";
  if (name == "new_rank")
    return "rank of this docking result after GB based reranking";
  if (name == "new_score")
    return "new score computed from delgpol and original F2Dock score";
  if (name == "delgpol")
    return "reduction in polarization energy in kcal/mol";
  if (name == "areaprop")
    return "approximation to constant * surfaceArea ";
  return "";
}

// Where each field of a pose sits in a row, given the file's columns: the column index (from 1) of
// each name the reader knows.
struct column_map {
  std::map<std::string, std::size_t> at; // name -> its column, from 1
  std::size_t columns = 0;

  // The first column of a name wins: F2Dock's own writer names each column once, and a file whose
  // COLNAME lines repeat a name (an old antibody build wrote a line a column it *might* write)
  // has rank in its first.
  void set(const std::string &name, std::size_t column) {
    at.emplace(lower(name), column);
    columns = std::max(columns, column);
  }
  std::size_t find(const char *name) const {
    const auto it = at.find(name);
    return it == at.end() ? 0 : it->second;
  }
  bool has(const char *name) const { return find(name) != 0; }
};

// A row's field for the column `name`, or NaN when the file has no such column.
double field(const std::vector<std::string> &row, const column_map &cols, const char *name,
             const std::string &where) {
  const std::size_t c = cols.find(name);
  if (c == 0 || c > row.size())
    return kNone;
  return number(row[c - 1], where, name);
}

int int_field(const std::vector<std::string> &row, const column_map &cols, const char *name,
              const std::string &where, int missing) {
  const std::size_t c = cols.find(name);
  if (c == 0 || c > row.size())
    return missing;
  return whole(row[c - 1], where, name);
}

// ---- F2Dock's parameter file ----

// A dock_params field by its F2Dock key, and the other way: the keys F2DockClient's writer wrote,
// which F2Dock's parser reads (case ignored, as it compares them).
constexpr char kKeyComplexType[] = "complexType";

double *double_key(dock_params &p, const std::string &key) {
  const std::string k = lower(key);
  if (k == "gridspacing")
    return &p.grid_spacing;
  if (k == "skinskinweight")
    return &p.skin_skin_weight;
  if (k == "corecoreweight")
    return &p.core_core_weight;
  if (k == "skincoreweight")
    return &p.skin_core_weight;
  if (k == "elecweight")
    return &p.elec_weight;
  if (k == "hbondweight")
    return &p.hbond_weight;
  if (k == "hydrophobicityweight")
    return &p.hydrophobicity_weight;
  if (k == "simplechargeweight")
    return &p.simple_charge_weight;
  return nullptr;
}

int *int_key(dock_params &p, const std::string &key) {
  const std::string k = lower(key);
  if (k == "numrot")
    return &p.rotations;
  if (k == "numsolutions")
    return &p.solutions;
  if (k == "peaksperrotation")
    return &p.peaks_per_rotation;
  if (k == "numthreads")
    return &p.threads;
  if (k == "numrerank")
    return &p.rerank_count;
  return nullptr;
}

bool *bool_key(dock_params &p, const std::string &key) {
  const std::string k = lower(key);
  if (k == "applyclashfilter")
    return &p.clash_filter;
  if (k == "applyvdwfilter")
    return &p.vdw_filter;
  if (k == "applypseudogsolfilter")
    return &p.pseudo_gsol_filter;
  if (k == "applydispersionfilter")
    return &p.dispersion_filter;
  if (k == "applybasicrerank")
    return &p.basic_rerank;
  if (k == "breakdownscores")
    return &p.break_down_scores;
  if (k == "rerank")
    return &p.rerank;
  return nullptr;
}

std::string *path_key(dock_inputs &in, const std::string &key) {
  const std::string k = lower(key);
  if (k == "staticmolecule")
    return &in.receptor_f2d;
  if (k == "movingmolecule")
    return &in.ligand_f2d;
  if (k == "staticmoleculepqr")
    return &in.receptor_pqr;
  if (k == "movingmoleculepqr")
    return &in.ligand_pqr;
  if (k == "staticmoleculequad")
    return &in.receptor_quad;
  if (k == "movingmoleculequad")
    return &in.ligand_quad;
  if (k == "rmsdatoms")
    return &in.rmsd_atoms;
  if (k == "effgridfile")
    return &in.grid_file;
  if (k == "outfile")
    return &in.output;
  return nullptr;
}

char complex_letter(complex_type c) {
  switch (c) {
  case complex_type::antibody:
    return 'A';
  case complex_type::enzyme:
    return 'E';
  case complex_type::generic:
    return 'G';
  default:
    return 'U';
  }
}

bool complex_of_letter(char letter, complex_type &out) {
  switch (std::toupper(static_cast<unsigned char>(letter))) {
  case 'A':
    out = complex_type::antibody;
    return true;
  case 'E':
    out = complex_type::enzyme;
    return true;
  case 'G':
    out = complex_type::generic;
    return true;
  case 'U':
    out = complex_type::unknown;
    return true;
  default:
    return false;
  }
}

// A boolean as F2Dock's parser reads one: true / false, and the forms param_table takes too.
bool boolean(const std::string &text, const std::string &where, const std::string &key, bool &out) {
  const std::string v = lower(trim(text));
  if (v == "true" || v == "1" || v == "yes" || v == "on") {
    out = true;
    return true;
  }
  if (v == "false" || v == "0" || v == "no" || v == "off") {
    out = false;
    return true;
  }
  throw molecule_file_error(where + ": " + key + " '" + text + "' isn't true or false");
}

// A number as the shortest text that reads back exactly (the engine's atof takes it, as it takes
// the legacy writer's six decimals).
std::string text_of(double v) { return param_detail::format_double(v); }

// "deg15.mtx" -> 15; 0 when the name is not that shape.
int separation_of_rotation_file(const std::string &name) {
  const std::string base = fs::path(name).filename().string();
  if (lower(base).compare(0, 3, "deg") != 0)
    return 0;
  const std::size_t dot = base.find('.');
  if (dot == std::string::npos || lower(base.substr(dot)) != ".mtx")
    return 0;
  const std::string digits = base.substr(3, dot - 3);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos)
    return 0;
  return std::atoi(digits.c_str());
}

// ---- files ----

template <class Writer>
void write_file(const std::string &filename, Writer writer, const char *who) {
  std::ofstream out(fs::path(filename), std::ios::binary);
  if (!out)
    throw molecule_file_error(std::string(who) + ": can't open '" + filename + "' to write");
  writer(out);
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

class out_results_io : public dock_results_file_io {
public:
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  bool can_write() const override { return true; }
  dock_results read(app &, const std::string &filename) const override {
    std::ifstream in = open_file(filename, "read_dock_results");
    return read_dock_results(in, filename);
  }
  void write(app &, const dock_results &r, const std::string &filename) const override {
    write_file(filename, [&](std::ostream &o) { write_dock_results(o, r); }, "write_dock_results");
  }

private:
  std::string _id = "f2dock_out : v1";
  std::vector<std::string> _ext{".out", ".txt"};
};

class inp_input_io : public dock_input_file_io {
public:
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  bool can_write() const override { return true; }
  void read(app &, const std::string &filename, dock_params &p, dock_inputs &in) const override {
    std::ifstream file = open_file(filename, "read_dock_input");
    read_dock_input(file, p, in, filename);
  }
  void write(app &, const dock_params &p, const dock_inputs &in,
             const std::string &filename) const override {
    write_file(filename, [&](std::ostream &o) { write_dock_input(o, p, in); }, "write_dock_input");
  }

private:
  std::string _id = "f2dock_inp : v1";
  std::vector<std::string> _ext{".inp"};
};

// The app's handlers: app.slot<T>() makes one per app, with the built-in formats, the first time
// it is asked (no process-wide table).
struct dock_results_io_slot {
  static constexpr const char *app_slot = "cvc.mol.dock_results_handlers";
  file_handler_registry<dock_results_file_io> handlers;
  dock_results_io_slot() {
    handlers.insert(boost::shared_ptr<dock_results_file_io>(new out_results_io));
  }
};
struct dock_input_io_slot {
  static constexpr const char *app_slot = "cvc.mol.dock_input_handlers";
  file_handler_registry<dock_input_file_io> handlers;
  dock_input_io_slot() { handlers.insert(boost::shared_ptr<dock_input_file_io>(new inp_input_io)); }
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

// ---- the pose table ----

dock_results read_dock_results(std::istream &in, const std::string &name) {
  dock_results out;
  dock_statistics &st = out.statistics;
  column_map cols;
  bool in_parameters = false, in_peaks = false, seen_format = false, seen_peaks = false;
  std::size_t next_column = 1;
  std::string line;
  for (int n = 1; std::getline(in, line); ++n) {
    strip_cr(line);
    const std::string where = name + ": line " + std::to_string(n);
    if (!is_comment(line)) {
      if (!in_peaks || trim(line).empty())
        continue;
      const std::vector<std::string> row = split(line);
      // One COLNAME line a column, as F2Dock and GB-Rerank write them: a row of another width is
      // a table this reader can't map (a build whose COLNAME lines are not one a column).
      if (row.size() != cols.columns)
        throw molecule_file_error(where + ": " + std::to_string(row.size()) + " values, but " +
                                  std::to_string(cols.columns) +
                                  " columns are named (one COLNAME line a column)");
      dock_pose p;
      p.rank = int_field(row, cols, "rank", where, 0);
      p.score = field(row, cols, "score", where);
      p.shape = field(row, cols, "shape", where);
      p.ssr = field(row, cols, "ssr", where);
      p.ccr = field(row, cols, "ccr", where);
      p.scr = field(row, cols, "scr", where);
      p.ssi = field(row, cols, "ssi", where);
      p.cci = field(row, cols, "cci", where);
      p.sci = field(row, cols, "sci", where);
      p.elec = field(row, cols, "elec", where);
      p.hbond = field(row, cols, "hbond", where);
      p.hydrophobicity = field(row, cols, "hydrophobicity", where);
      p.simple_complementarity = field(row, cols, "smplcomp", where);
      p.vdw = field(row, cols, "vdw", where);
      p.clashes = int_field(row, cols, "clashes", where, -1);
      p.pgsol = field(row, cols, "pgsol", where);
      p.pgsolh = field(row, cols, "pgsolh", where);
      p.del_disp_e = field(row, cols, "deldispe", where);
      for (int i = 0; i < 12; ++i) {
        const std::string key = "mat" + std::to_string(i + 1);
        const double v = field(row, cols, key.c_str(), where);
        if (!std::isnan(v))
          p.transform[static_cast<std::size_t>(i)] = v;
      }
      p.conformation = int_field(row, cols, "conf", where, 0);
      p.rmsd = field(row, cols, "rmsd", where);
      p.new_rank = int_field(row, cols, "new_rank", where, -1);
      p.new_score = field(row, cols, "new_score", where);
      p.del_gpol = field(row, cols, "delgpol", where);
      p.area_proportion = field(row, cols, "areaprop", where);
      out.poses.push_back(p);
      continue;
    }
    const std::string text = comment_text(line);
    if (starts_with(text, "INPUT PARAMETERS:") || starts_with(text, "RERANKING PARAMETERS:")) {
      in_parameters = true;
      continue;
    }
    if (starts_with(text, "OUTPUT FORMAT:")) {
      in_parameters = false;
      seen_format = true;
      next_column = 1;
      const double c = after(text, "OUTPUT FORMAT:");
      st.columns = std::isnan(c) ? 0 : static_cast<int>(c);
      continue;
    }
    if (starts_with(text, "COLNAME")) {
      const std::vector<std::string> words = split(text);
      if (words.size() < 2)
        throw molecule_file_error(where + ": a COLNAME line with no name");
      cols.set(words[1], next_column++);
      continue;
    }
    if (starts_with(text, "START PEAKS")) {
      if (!seen_format || cols.at.empty())
        throw molecule_file_error(name + ": the peaks start before the table's columns are named");
      if (!cols.has("rank"))
        throw molecule_file_error(name + ": the table has no rank column");
      in_peaks = true;
      seen_peaks = true;
      continue;
    }
    if (starts_with(text, "END PEAKS")) {
      in_peaks = false;
      continue;
    }
    if (in_parameters) {
      std::string key, value;
      if (key_value(text, key, value))
        st.parameters.emplace_back(key, value);
      continue;
    }
    // The statistics, in the header and the footer.
    if (starts_with(text, "conformation")) { // "conformation 0: x y z"
      const std::size_t colon = text.find(':');
      if (colon != std::string::npos) {
        const std::vector<std::string> w = split(text.substr(colon + 1));
        if (w.size() >= 3)
          st.centers.push_back({number(w[0], where, "a centre's x"),
                                number(w[1], where, "a centre's y"),
                                number(w[2], where, "a centre's z")});
      }
      continue;
    }
    if (starts_with(text, "[")) { // "[1, 10] --> 3"
      const std::size_t comma = text.find(','), close = text.find(']'), arrow = text.find("-->");
      if (comma != std::string::npos && close != std::string::npos && arrow != std::string::npos) {
        const int upper = whole(text.substr(comma + 1, close - comma - 1), where, "a hit range");
        const int hits = whole(text.substr(arrow + 3), where, "a hit count");
        int decade = 0;
        for (int limit = 1; decade < 6; ++decade, limit *= 10)
          if (limit == upper)
            break;
        if (decade < 6)
          st.hits_in_range[static_cast<std::size_t>(decade)] = hits;
      }
      continue;
    }
    const auto take = [&](std::string_view label, double &where_to) {
      const double v = after(text, label);
      if (!std::isnan(v))
        where_to = v;
      return !std::isnan(v);
    };
    const auto count = [&](std::string_view label, int &where_to) {
      const double v = after(text, label);
      if (!std::isnan(v))
        where_to = static_cast<int>(v);
      return !std::isnan(v);
    };
    if (count("number of peaks", st.peaks))
      continue;
    if (take("computation time", st.compute_seconds))
      continue;
    if (take("total time", st.total_seconds))
      continue;
    if (take("reranking time", st.rerank_seconds))
      continue;
    if (take("grid spacing", st.grid_spacing))
      continue;
    if (take("score scale down factor", st.score_scale))
      continue;
    if (starts_with(text, "number of rotation matrices processed")) {
      count("number of rotation matrices processed", st.rotations);
      // "... = 54 ( 100.00% )": the share comes after the '(', with its per-cent sign on it.
      const std::size_t open = text.find('(');
      if (open != std::string::npos) {
        const std::vector<std::string> words = split(text.substr(open + 1));
        if (!words.empty()) {
          char *end = nullptr;
          const double v = std::strtod(words[0].c_str(), &end);
          if (end != words[0].c_str())
            st.rotation_share = v;
        }
      }
      continue;
    }
    if (starts_with(text, "good peaks under")) {
      // "good peaks under 5 A: count = 0 highest rank = 110 min RMSD = 14.200000"
      const double cutoff = after(text, "good peaks under");
      if (!std::isnan(cutoff))
        st.good_rmsd_cutoff = cutoff;
      const std::size_t at = text.find("count =");
      if (at != std::string::npos)
        st.good_peaks = static_cast<int>(after(text.substr(at), "count"));
      const std::size_t rank = text.find("highest rank =");
      if (rank != std::string::npos)
        st.highest_good_rank = static_cast<int>(after(text.substr(rank), "highest rank"));
      continue;
    }
    if (starts_with(text, "best peak:")) {
      // "best peak: rmsd = 14.2 rank = 19 score = 90.0 realScore = ..." (a reranked table's says
      // delgpol where the docking one says score).
      const std::size_t rmsd = text.find("rmsd =");
      if (rmsd != std::string::npos)
        st.best_rmsd = after(text.substr(rmsd), "rmsd");
      const std::size_t rank = text.find("rank =");
      if (rank != std::string::npos)
        st.best_rank = static_cast<int>(after(text.substr(rank), "rank"));
      const std::size_t score = text.find("score =");
      if (score != std::string::npos)
        st.best_score = after(text.substr(score), "score");
      continue;
    }
  }
  if (!seen_peaks)
    throw molecule_file_error(name + ": no pose table (no '# START PEAKS' line)");
  out.reranked = cols.has("new_rank");
  // F2Dock writes the poses worst first; keep them best first.
  std::stable_sort(out.poses.begin(), out.poses.end(), [&](const dock_pose &a, const dock_pose &b) {
    const int ra = out.reranked && a.new_rank > 0 ? a.new_rank : a.rank;
    const int rb = out.reranked && b.new_rank > 0 ? b.new_rank : b.rank;
    return ra < rb;
  });
  return out;
}

void write_dock_results(std::ostream &out, const dock_results &r) {
  const bool imaginary = has_imaginary(r);
  const std::vector<std::string> names = column_names(imaginary, r.reranked);
  const dock_statistics &st = r.statistics;
  out << "# INPUT PARAMETERS:\n#\n";
  for (const auto &kv : st.parameters)
    out << "# \t " << kv.first << " = " << kv.second << "\n";
  out << "#\n#\n";
  out << "# OUTPUT FORMAT: " << names.size() << "\n";
  for (const std::string &name : names)
    out << "#\t COLNAME " << name << " " << column_type(name) << " " << column_doc(name) << "\n";
  out << "#\n#\n";
  if (!std::isnan(st.compute_seconds))
    out << format("# computation time = %f sec\n#\n", st.compute_seconds);
  if (!st.centers.empty())
    out << "# center of the 2nd protein:\n#\n";
  for (std::size_t i = 0; i < st.centers.size(); ++i)
    out << format("#      conformation %d: %f %f %f\n", static_cast<int>(i), st.centers[i][0],
                  st.centers[i][1], st.centers[i][2]);
  if (!std::isnan(st.grid_spacing))
    out << format("# grid spacing = %f angstrom\n", st.grid_spacing);
  out << "# number of peaks = " << (st.peaks >= 0 ? st.peaks : static_cast<int>(r.poses.size()))
      << "\n";
  if (!std::isnan(st.score_scale))
    out << format("# score scale down factor = %f\n", st.score_scale);
  if (st.rotations >= 0)
    out << format("# number of rotation matrices processed = %d ( %.2f%% )\n", st.rotations,
                  std::isnan(st.rotation_share) ? 0.0 : st.rotation_share);
  out << "# START PEAKS\n";
  // The rows worst first, as F2Dock writes them.
  std::vector<const dock_pose *> rows;
  rows.reserve(r.poses.size());
  for (const dock_pose &p : r.poses)
    rows.push_back(&p);
  std::stable_sort(rows.begin(), rows.end(), [&](const dock_pose *a, const dock_pose *b) {
    const int ra = r.reranked && a->new_rank > 0 ? a->new_rank : a->rank;
    const int rb = r.reranked && b->new_rank > 0 ? b->new_rank : b->rank;
    return ra > rb;
  });
  const auto value = [](const dock_pose &p, const std::string &name) -> std::string {
    const auto num = [](double v, const char *fmt) {
      return std::isnan(v) ? std::string("0.00000") : format(fmt, v);
    };
    if (name == "rank")
      return format("%6d", p.rank);
    if (name == "new_rank")
      return format("%6d", p.new_rank);
    if (name == "clashes")
      return format("%10d", p.clashes < 0 ? 0 : p.clashes);
    if (name == "conf")
      return format("%2d", p.conformation);
    if (name == "new_score")
      return num(p.new_score, "%16.5lf");
    if (name == "delgpol")
      return num(p.del_gpol, "%16.5lf");
    if (name == "areaprop")
      return num(p.area_proportion, "%16.5lf");
    if (name == "score")
      return num(p.score, "%16.5lf");
    if (name == "shape")
      return num(p.shape, "%16.5lf");
    if (name == "ssr")
      return num(p.ssr, "%16.5lf");
    if (name == "ccr")
      return num(p.ccr, "%16.5lf");
    if (name == "scr")
      return num(p.scr, "%16.5lf");
    if (name == "ssi")
      return num(p.ssi, "%16.5lf");
    if (name == "cci")
      return num(p.cci, "%16.5lf");
    if (name == "sci")
      return num(p.sci, "%16.5lf");
    if (name == "elec")
      return num(p.elec, "%20.5lf");
    if (name == "hbond")
      return num(p.hbond, "%20.5lf");
    if (name == "hydrophobicity")
      return num(p.hydrophobicity, "%20.5lf");
    if (name == "smplcomp")
      return num(p.simple_complementarity, "%20.5lf");
    if (name == "vdw")
      return num(p.vdw, "%16.5lf");
    if (name == "pgsol")
      return num(p.pgsol, "%20.5lf");
    if (name == "pgsolh")
      return num(p.pgsolh, "%20.5lf");
    if (name == "deldispe")
      return num(p.del_disp_e, "%20.5lf");
    if (name == "rmsd")
      return num(p.rmsd, "%9.2f");
    if (name.compare(0, 3, "mat") == 0) {
      const int i = std::atoi(name.c_str() + 3);
      return format("%9.3f", p.transform[static_cast<std::size_t>(i - 1)]);
    }
    return std::string("0");
  };
  for (const dock_pose *p : rows) {
    std::string row;
    for (const std::string &name : names)
      row += (row.empty() ? "" : " ") + value(*p, name);
    out << row << " \n";
  }
  out << "# END PEAKS\n#\n";
  bool any_hits = false;
  for (int h : st.hits_in_range)
    any_hits = any_hits || h >= 0;
  if (any_hits) {
    out << "#Hits in Range:\n#\n";
    for (int i = 0, limit = 1; i < 6; ++i, limit *= 10)
      out << format("# [%d, %d] --> %d\n", 1, limit,
                    st.hits_in_range[static_cast<std::size_t>(i)] < 0
                        ? 0
                        : st.hits_in_range[static_cast<std::size_t>(i)]);
    out << "#\n";
  }
  if (st.good_peaks >= 0 || !std::isnan(st.good_rmsd_cutoff))
    out << format("# good peaks under %.0f A: count = %d highest rank = %d min RMSD = %f\n",
                  std::isnan(st.good_rmsd_cutoff) ? 5.0 : st.good_rmsd_cutoff,
                  st.good_peaks < 0 ? 0 : st.good_peaks,
                  st.highest_good_rank < 0 ? 0 : st.highest_good_rank,
                  std::isnan(st.best_rmsd) ? 0.0 : st.best_rmsd);
  if (st.best_rank >= 0)
    out << format("# best peak: rmsd = %f rank = %d score = %f\n",
                  std::isnan(st.best_rmsd) ? 0.0 : st.best_rmsd, st.best_rank,
                  std::isnan(st.best_score) ? 0.0 : st.best_score);
  if (!std::isnan(st.rerank_seconds))
    out << format("# reranking time = %f sec\n#\n", st.rerank_seconds);
  if (!std::isnan(st.total_seconds))
    out << format("# total time = %f sec\n# \n", st.total_seconds);
}

// ---- F2Dock's parameter file ----

void read_dock_input(std::istream &in, dock_params &p, dock_inputs &inputs,
                     const std::string &name) {
  std::string line;
  for (int n = 1; std::getline(in, line); ++n) {
    strip_cr(line);
    const std::string where = name + ": line " + std::to_string(n);
    if (is_comment(line)) {
      // The client's own flag, which F2Dock has no key for: write_dock_input leaves it in a
      // comment so a file written here reads back whole.
      const std::string text = comment_text(line);
      if (starts_with(lower(text), "bound ")) {
        bool b = false;
        if (boolean(trim(text.substr(6)), where, "bound", b))
          p.bound = b;
      }
      continue;
    }
    const std::vector<std::string> words = split(line);
    if (words.empty())
      continue;
    const std::string key = words[0];
    const std::string value =
        words.size() > 1 ? trim(line.substr(line.find(key) + key.size())) : std::string();
    if (value.empty())
      throw molecule_file_error(where + ": " + key + " has no value");
    if (lower(key) == lower(kKeyComplexType)) {
      complex_type c{};
      if (!complex_of_letter(value[0], c))
        throw molecule_file_error(where + ": complexType '" + value + "' isn't A, E, G or U");
      p.complex = c;
      continue;
    }
    if (lower(key) == "rotfile") {
      inputs.rotations_file = value;
      if (const int sep = separation_of_rotation_file(value); sep > 0) {
        p.rotation_separation = sep;
        inputs.rotations_file.clear(); // deg<NN>.mtx is what rotation_separation writes
      }
      continue;
    }
    if (std::string *path = path_key(inputs, key)) {
      *path = value;
      continue;
    }
    if (double *d = double_key(p, key)) {
      *d = number(value, where, key);
      continue;
    }
    if (int *i = int_key(p, key)) {
      *i = whole(value, where, key);
      continue;
    }
    if (bool *b = bool_key(p, key)) {
      boolean(value, where, key, *b);
      continue;
    }
    inputs.extra.emplace_back(key, value); // a key dock_params does not model: kept as it is
  }
}

dock_input read_dock_input(std::istream &in, const std::string &name) {
  dock_input out;
  read_dock_input(in, out.params, out.inputs, name);
  return out;
}

void write_dock_input(std::ostream &out, const dock_input &in) {
  write_dock_input(out, in.params, in.inputs);
}

void write_dock_input(std::ostream &out, const dock_params &p, const dock_inputs &inputs) {
  out << "# F2Dock parameter file (cvc::mol::write_dock_input, cvc/mol/dock_io.h)\n";
  out << format("# bound %s\n", p.bound ? "true" : "false");
  out << "\n";
  const auto path = [&out](const char *key, const std::string &value) {
    if (!value.empty())
      out << key << " " << value << "\n";
  };
  path("staticMolecule", inputs.receptor_f2d);
  path("movingMolecule", inputs.ligand_f2d);
  path("staticMoleculePQR", inputs.receptor_pqr);
  path("movingMoleculePQR", inputs.ligand_pqr);
  path("staticMoleculeQUAD", inputs.receptor_quad);
  path("movingMoleculeQUAD", inputs.ligand_quad);
  path("rmsdAtoms", inputs.rmsd_atoms);
  path("outFile", inputs.output);
  out << "\n";
  out << kKeyComplexType << " " << complex_letter(p.complex) << "\n";
  out << "rotFile "
      << (inputs.rotations_file.empty() ? format("deg%02d.mtx", p.rotation_separation)
                                        : inputs.rotations_file)
      << "\n";
  out << "numRot " << p.rotations << "\n";
  path("effGridFile", inputs.grid_file);
  out << "gridSpacing " << text_of(p.grid_spacing) << "\n";
  out << "numSolutions " << p.solutions << "\n";
  out << "peaksPerRotation " << p.peaks_per_rotation << "\n";
  out << "\n";
  out << "skinSkinWeight " << text_of(p.skin_skin_weight) << "\n";
  out << "coreCoreWeight " << text_of(p.core_core_weight) << "\n";
  out << "skinCoreWeight " << text_of(p.skin_core_weight) << "\n";
  out << "elecWeight " << text_of(p.elec_weight) << "\n";
  out << "hbondWeight " << text_of(p.hbond_weight) << "\n";
  out << "hydrophobicityWeight " << text_of(p.hydrophobicity_weight) << "\n";
  out << "simpleChargeWeight " << text_of(p.simple_charge_weight) << "\n";
  out << "\n";
  const auto flag = [&out](const char *key, bool v) {
    out << key << " " << (v ? "true" : "false") << "\n";
  };
  flag("applyVdWFilter", p.vdw_filter);
  flag("applyClashFilter", p.clash_filter);
  flag("applyPseudoGsolFilter", p.pseudo_gsol_filter);
  flag("applyDispersionFilter", p.dispersion_filter);
  flag("applyBasicRerank", p.basic_rerank);
  out << "\n";
  out << "numThreads " << p.threads << "\n";
  flag("breakDownScores", p.break_down_scores);
  flag("rerank", p.rerank);
  out << "numRerank " << p.rerank_count << "\n";
  if (!inputs.extra.empty()) {
    out << "\n";
    for (const auto &kv : inputs.extra)
      out << kv.first << " " << kv.second << "\n";
  }
}

// ---- the handlers ----

dock_results dock_results_file_io::read(app &, const std::string &filename) const {
  throw molecule_file_error("read_dock_results: '" + filename + "': the " + id() +
                            " handler can't read");
}
void dock_results_file_io::write(app &, const dock_results &, const std::string &filename) const {
  throw molecule_file_error("write_dock_results: '" + filename + "': the " + id() +
                            " handler can't write");
}
void dock_input_file_io::read(app &, const std::string &filename, dock_params &,
                              dock_inputs &) const {
  throw molecule_file_error("read_dock_input: '" + filename + "': the " + id() +
                            " handler can't read");
}
void dock_input_file_io::write(app &, const dock_params &, const dock_inputs &,
                               const std::string &filename) const {
  throw molecule_file_error("write_dock_input: '" + filename + "': the " + id() +
                            " handler can't write");
}

file_handler_registry<dock_results_file_io> &dock_results_handlers(app &ctx) {
  return ctx.slot<dock_results_io_slot>().handlers;
}
file_handler_registry<dock_input_file_io> &dock_input_handlers(app &ctx) {
  return ctx.slot<dock_input_io_slot>().handlers;
}

dock_results read_dock_results(app &ctx, const std::string &filename) {
  return dispatch(dock_results_handlers(ctx), filename, false, "read_dock_results",
                  [&](const dock_results_file_io &h) { return h.read(ctx, filename); });
}
void write_dock_results(app &ctx, const dock_results &r, const std::string &filename) {
  dispatch(dock_results_handlers(ctx), filename, true, "write_dock_results",
           [&](const dock_results_file_io &h) { h.write(ctx, r, filename); });
}
void read_dock_input(app &ctx, const std::string &filename, dock_params &p, dock_inputs &in) {
  dispatch(dock_input_handlers(ctx), filename, false, "read_dock_input",
           [&](const dock_input_file_io &h) { h.read(ctx, filename, p, in); });
}
void write_dock_input(app &ctx, const dock_params &p, const dock_inputs &in,
                      const std::string &filename) {
  dispatch(dock_input_handlers(ctx), filename, true, "write_dock_input",
           [&](const dock_input_file_io &h) { h.write(ctx, p, in, filename); });
}
dock_input read_dock_input(app &ctx, const std::string &filename) {
  dock_input out;
  read_dock_input(ctx, filename, out.params, out.inputs);
  return out;
}
void write_dock_input(app &ctx, const dock_input &in, const std::string &filename) {
  write_dock_input(ctx, in.params, in.inputs, filename);
}

} // namespace mol
} // namespace cvc
