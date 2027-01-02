/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
// cvc::mol in the DSL. See inc/cvc/mol/molecule_intrinsics.h.
#include <algorithm>
#include <cmath>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/param_dsl.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/dock_io.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/mol/pockets.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/skin.h>
#include <cvc/mol/surface.h>
#include <cvc/mol/surface_function.h>
#include <cvc/mol/torsions.h>
#include <cvc/mol/view.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/volume.h>
#include <iterator>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace se = state_exec;

namespace {

se::value_t number_or_nil(double v) { return std::isnan(v) ? se::value_t() : se::value_t(v); }

se::value_t text(char c) { return se::value_t(c == ' ' ? std::string() : std::string(1, c)); }

se::value_t info(const mol::molecule &m) {
  std::size_t residues = 0, hetero = 0;
  const mol::atom *last = nullptr;
  for (const mol::atom &a : m.atoms) {
    if (!last || last->model != a.model || last->chain != a.chain ||
        last->residue_seq != a.residue_seq || last->insertion != a.insertion)
      ++residues;
    last = &a;
    hetero += a.hetero ? 1 : 0;
  }
  std::int64_t helices = 0, sheets = 0, turns = 0;
  for (const mol::secondary_structure &s : m.structures) {
    helices += s.type == mol::secondary_structure::kind::helix ? 1 : 0;
    sheets += s.type == mol::secondary_structure::kind::sheet ? 1 : 0;
    turns += s.type == mol::secondary_structure::kind::turn ? 1 : 0;
  }
  std::vector<se::value_t> bounds;
  for (double b : m.bounds())
    bounds.emplace_back(b);
  std::vector<se::value_t> chains;
  for (std::string &c : mol::chain_ids(m))
    chains.emplace_back(std::move(c));
  return se::make_dict({{"id", se::value_t(m.id)},
                        {"title", se::value_t(m.title)},
                        {"atoms", se::value_t(static_cast<std::int64_t>(m.atoms.size()))},
                        {"models", se::value_t(static_cast<std::int64_t>(m.models))},
                        {"chains", se::make_list(std::move(chains))},
                        {"residues", se::value_t(static_cast<std::int64_t>(residues))},
                        {"helices", se::value_t(helices)},
                        {"sheets", se::value_t(sheets)},
                        {"turns", se::value_t(turns)},
                        {"hetero", se::value_t(static_cast<std::int64_t>(hetero))},
                        {"bounds", se::make_list(std::move(bounds))}});
}

se::value_t torsions_value(std::vector<mol::residue_torsions> &&rs) {
  std::vector<se::value_t> out;
  out.reserve(rs.size());
  for (const mol::residue_torsions &r : rs) {
    std::vector<std::pair<std::string, se::value_t>> d = {
        {"chain", se::value_t(r.chain)},
        {"seq", se::value_t(static_cast<std::int64_t>(r.residue_seq))},
        {"insertion", text(r.insertion)},
        {"residue", se::value_t(r.residue)}};
    switch (r.type) {
    case mol::residue_torsions::kind::amino_acid:
      d.push_back({"kind", se::value_t(std::string("amino_acid"))});
      d.push_back({"phi", number_or_nil(r.phi)});
      d.push_back({"psi", number_or_nil(r.psi)});
      d.push_back({"omega", number_or_nil(r.omega)});
      break;
    case mol::residue_torsions::kind::nucleotide: {
      d.push_back({"kind", se::value_t(std::string("nucleotide"))});
      d.push_back({"alpha", number_or_nil(r.alpha)});
      d.push_back({"beta", number_or_nil(r.beta)});
      d.push_back({"gamma", number_or_nil(r.gamma)});
      d.push_back({"delta", number_or_nil(r.delta)});
      d.push_back({"epsilon", number_or_nil(r.epsilon)});
      d.push_back({"zeta", number_or_nil(r.zeta)});
      std::vector<se::value_t> nu;
      for (double v : r.nu)
        nu.push_back(number_or_nil(v));
      d.push_back({"nu", se::make_list(std::move(nu))});
      d.push_back({"chi", number_or_nil(r.chi)});
      d.push_back({"eta", number_or_nil(r.eta)});
      d.push_back({"theta", number_or_nil(r.theta)});
      break;
    }
    default:
      d.push_back({"kind", se::value_t(std::string("other"))});
      break;
    }
    out.push_back(se::make_dict(std::move(d)));
  }
  return se::make_list(std::move(out));
}

se::value_t object(boost::any payload, const char *type) {
  auto obj = std::make_shared<se::data_object>();
  obj->payload = std::move(payload);
  obj->type_name = type;
  return se::value_t(std::move(obj));
}

// mol.f2d's points given as a list: ("I" x y z) or ("E" x y z) each.
mol::f2d_points points_from_list(const std::vector<se::value_t> &rows) {
  mol::f2d_points out;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::string where = "mol.f2d: point " + std::to_string(i + 1);
    const se::list_ptr *row = std::get_if<se::list_ptr>(&rows[i].v);
    if (!row || !*row || (*row)->size() != 4)
      throw se::dsl_error("TypeError", where + " is not (\"I\" or \"E\" x y z)", "native");
    const std::string *kind = std::get_if<std::string>(&(**row)[0].v);
    if (!kind || (*kind != "I" && *kind != "E"))
      throw se::dsl_error("ValueError", where + ": its kind is \"I\" or \"E\"", "native");
    double xyz[3];
    for (int k = 0; k < 3; ++k) {
      const se::value_t &v = (**row)[k + 1];
      if (const double *d = std::get_if<double>(&v.v))
        xyz[k] = *d;
      else if (const std::int64_t *n = std::get_if<std::int64_t>(&v.v))
        xyz[k] = static_cast<double>(*n);
      else
        throw se::dsl_error("TypeError", where + ": x, y and z are numbers", "native");
    }
    out.points.push_back({*kind == "I", xyz[0], xyz[1], xyz[2]});
  }
  return out;
}

std::string subject_of(const job_call &c, const char *what) {
  const std::string *path = std::get_if<std::string>(&c.input(0).v);
  return path ? *path : std::string(what);
}

// ---- docking (cvc/mol/dock.h, cvc/mol/dock_io.h) ----

se::value_t count_or_nil(int v) {
  return v < 0 ? se::value_t() : se::value_t(static_cast<std::int64_t>(v));
}

// One pose as a dict: its rank and score, the score's parts, its transform (a list of twelve),
// which conformation it came from and its RMSD. A column the file did not carry is nil, and a
// reranked table's four columns are there only where the pose has them.
se::value_t pose_value(const mol::dock_pose &p) {
  std::vector<se::value_t> transform;
  for (double v : p.transform)
    transform.emplace_back(v);
  std::vector<std::pair<std::string, se::value_t>> d = {
      {"rank", se::value_t(static_cast<std::int64_t>(p.rank))},
      {"score", number_or_nil(p.score)},
      {"shape", number_or_nil(p.shape)},
      {"ssr", number_or_nil(p.ssr)},
      {"ccr", number_or_nil(p.ccr)},
      {"scr", number_or_nil(p.scr)},
      {"ssi", number_or_nil(p.ssi)},
      {"cci", number_or_nil(p.cci)},
      {"sci", number_or_nil(p.sci)},
      {"elec", number_or_nil(p.elec)},
      {"hbond", number_or_nil(p.hbond)},
      {"hydrophobicity", number_or_nil(p.hydrophobicity)},
      {"simple_complementarity", number_or_nil(p.simple_complementarity)},
      {"vdw", number_or_nil(p.vdw)},
      {"clashes", count_or_nil(p.clashes)},
      {"pgsol", number_or_nil(p.pgsol)},
      {"pgsolh", number_or_nil(p.pgsolh)},
      {"del_disp_e", number_or_nil(p.del_disp_e)},
      {"conformation", se::value_t(static_cast<std::int64_t>(p.conformation))},
      {"rmsd", number_or_nil(p.rmsd)},
      {"transform", se::make_list(std::move(transform))},
  };
  if (p.new_rank > 0) {
    d.push_back({"new_rank", se::value_t(static_cast<std::int64_t>(p.new_rank))});
    d.push_back({"new_score", number_or_nil(p.new_score)});
    d.push_back({"del_gpol", number_or_nil(p.del_gpol)});
    d.push_back({"area_proportion", number_or_nil(p.area_proportion)});
  }
  return se::make_dict(std::move(d));
}

se::value_t statistics_value(const mol::dock_statistics &s) {
  std::vector<se::value_t> centers;
  for (const std::array<double, 3> &c : s.centers)
    centers.push_back(se::make_list({se::value_t(c[0]), se::value_t(c[1]), se::value_t(c[2])}));
  std::vector<se::value_t> hits;
  for (int h : s.hits_in_range)
    hits.push_back(count_or_nil(h));
  std::vector<std::pair<std::string, se::value_t>> parameters;
  for (const auto &kv : s.parameters)
    parameters.push_back({kv.first, se::value_t(kv.second)});
  return se::make_dict({{"columns", se::value_t(static_cast<std::int64_t>(s.columns))},
                        {"peaks", count_or_nil(s.peaks)},
                        {"rotations", count_or_nil(s.rotations)},
                        {"rotation_share", number_or_nil(s.rotation_share)},
                        {"grid_spacing", number_or_nil(s.grid_spacing)},
                        {"score_scale", number_or_nil(s.score_scale)},
                        {"compute_seconds", number_or_nil(s.compute_seconds)},
                        {"total_seconds", number_or_nil(s.total_seconds)},
                        {"rerank_seconds", number_or_nil(s.rerank_seconds)},
                        {"centers", se::make_list(std::move(centers))},
                        {"best_rmsd", number_or_nil(s.best_rmsd)},
                        {"best_rank", count_or_nil(s.best_rank)},
                        {"best_score", number_or_nil(s.best_score)},
                        {"good_peaks", count_or_nil(s.good_peaks)},
                        {"good_rmsd_cutoff", number_or_nil(s.good_rmsd_cutoff)},
                        {"highest_good_rank", count_or_nil(s.highest_good_rank)},
                        {"hits_in_range", se::make_list(std::move(hits))},
                        {"parameters", se::make_dict(std::move(parameters))}});
}

se::value_t results_object(std::shared_ptr<const mol::dock_results> r) {
  return object(std::move(r), "cvc::mol::dock_results");
}

// A results set and its counts, as mol.dock-read and mol.dock-results give them.
std::vector<std::pair<std::string, se::value_t>>
results_entries(const std::shared_ptr<const mol::dock_results> &r) {
  return {{"poses", results_object(r)},
          {"count", se::value_t(static_cast<std::int64_t>(r->poses.size()))},
          {"reranked", se::value_t(r->reranked)},
          {"statistics", statistics_value(r->statistics)}};
}

// A number out of a DSL value (an int is one too), or false when it is neither.
bool number_of(const se::value_t &v, double &out) {
  if (const double *d = std::get_if<double>(&v.v)) {
    out = *d;
    return true;
  }
  if (const std::int64_t *n = std::get_if<std::int64_t>(&v.v)) {
    out = static_cast<double>(*n);
    return true;
  }
  return false;
}

std::int64_t whole_arg(const se::value_t &v, const char *where) {
  double d = 0;
  if (!number_of(v, d))
    throw se::dsl_error("TypeError", std::string(where) + " is a number", "native");
  return static_cast<std::int64_t>(d);
}

// The twelve numbers of a transform out of a pose: a dict with a `transform` (mol.dock-pose's) or
// a list of twelve numbers.
mol::dock_pose pose_of_value(const se::value_t &v, const char *op) {
  const std::string where = std::string(op) + ": the pose";
  const se::list_ptr *list = std::get_if<se::list_ptr>(&v.v);
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v); d && *d) {
    for (const auto &kv : **d)
      if (kv.first == "transform")
        list = std::get_if<se::list_ptr>(&kv.second.v);
    if (!list)
      throw se::dsl_error("ValueError", where + " has no transform", "native");
  }
  if (!list || !*list)
    throw se::dsl_error("TypeError", where + " is a pose (mol.dock-pose's) or a list of twelve",
                        "native");
  if ((*list)->size() != 12)
    throw se::dsl_error(
        "ValueError",
        where + "'s transform is twelve numbers, not " + std::to_string((*list)->size()), "native");
  mol::dock_pose p;
  for (std::size_t i = 0; i < 12; ++i)
    if (!number_of((**list)[i], p.transform[i]))
      throw se::dsl_error("TypeError", where + "'s transform holds a value that is not a number",
                          "native");
  return p;
}

// mol.dock-input's second argument: the files a run names.
mol::dock_inputs inputs_of_value(const se::value_t &v) {
  mol::dock_inputs in;
  if (v.is_nil())
    return in;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    throw se::dsl_error("TypeError", "mol.dock-input: the files are a dict", "native");
  const std::pair<const char *, std::string *> paths[] = {
      {"receptor_f2d", &in.receptor_f2d},   {"ligand_f2d", &in.ligand_f2d},
      {"receptor_pqr", &in.receptor_pqr},   {"ligand_pqr", &in.ligand_pqr},
      {"receptor_quad", &in.receptor_quad}, {"ligand_quad", &in.ligand_quad},
      {"rmsd_atoms", &in.rmsd_atoms},       {"rotations_file", &in.rotations_file},
      {"grid_file", &in.grid_file},         {"output", &in.output},
  };
  for (const auto &kv : **d) {
    if (kv.first == "extra") { // any other engine key, as the file carries it
      const se::dict_ptr *extra = std::get_if<se::dict_ptr>(&kv.second.v);
      if (!extra || !*extra)
        throw se::dsl_error("TypeError", "mol.dock-input: extra is a dict", "native");
      for (const auto &e : **extra) {
        const std::string *text = std::get_if<std::string>(&e.second.v);
        double number = 0;
        if (text)
          in.extra.emplace_back(e.first, *text);
        else if (number_of(e.second, number))
          in.extra.emplace_back(e.first, param_detail::format_double(number));
        else
          throw se::dsl_error("TypeError", "mol.dock-input: extra." + e.first + " is a string",
                              "native");
      }
      continue;
    }
    bool found = false;
    for (const auto &p : paths) {
      if (kv.first != p.first)
        continue;
      found = true;
      const std::string *text = std::get_if<std::string>(&kv.second.v);
      if (!text)
        throw se::dsl_error("TypeError", "mol.dock-input: " + kv.first + " is a string", "native");
      *p.second = *text;
    }
    if (!found) {
      std::string why = "mol.dock-input: unknown file '" + kv.first + "'; valid: ";
      for (std::size_t i = 0; i < std::size(paths); ++i)
        why += (i ? ", " : "") + std::string(paths[i].first);
      throw se::dsl_error("ValueError", why + ", extra", "native");
    }
  }
  return in;
}

se::value_t inputs_value(const mol::dock_inputs &in) {
  std::vector<std::pair<std::string, se::value_t>> extra;
  for (const auto &kv : in.extra)
    extra.push_back({kv.first, se::value_t(kv.second)});
  return se::make_dict({{"receptor_f2d", se::value_t(in.receptor_f2d)},
                        {"ligand_f2d", se::value_t(in.ligand_f2d)},
                        {"receptor_pqr", se::value_t(in.receptor_pqr)},
                        {"ligand_pqr", se::value_t(in.ligand_pqr)},
                        {"receptor_quad", se::value_t(in.receptor_quad)},
                        {"ligand_quad", se::value_t(in.ligand_quad)},
                        {"rmsd_atoms", se::value_t(in.rmsd_atoms)},
                        {"rotations_file", se::value_t(in.rotations_file)},
                        {"grid_file", se::value_t(in.grid_file)},
                        {"output", se::value_t(in.output)},
                        {"extra", se::make_dict(std::move(extra))}});
}

} // namespace

job_op molecule_torsions_op(sliced_threading threading) {
  job_op op = make_job_op<no_params, std::vector<mol::residue_torsions>>(
      "mol.torsions", 1,
      [](const job_call &c, const no_params &) {
        return mol::torsions_job(c.input_as<mol::molecule>(0));
      },
      [](std::vector<mol::residue_torsions> &&r) { return torsions_value(std::move(r)); },
      [](const job_call &c, const no_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_blur_op(sliced_threading threading) {
  job_op op = make_job_op<mol::blur_params, volume>(
      "mol.blur", 1,
      [](const job_call &c, const mol::blur_params &p) {
        return mol::blur_job(c.app(), *c.input_as<mol::molecule>(0), p);
      },
      [](volume &&v) {
        return object(std::shared_ptr<const volume>(std::make_shared<volume>(std::move(v))),
                      "cvc::volume");
      },
      [](const job_call &c, const mol::blur_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_colored_blur_op(sliced_threading threading) {
  const auto vol = [](volume &&v) {
    return object(std::shared_ptr<const volume>(std::make_shared<volume>(std::move(v))),
                  "cvc::volume");
  };
  job_op op = make_job_op<mol::blur_params, mol::colored_density>(
      "mol.colored-blur", 1,
      [](const job_call &c, const mol::blur_params &p) {
        return mol::blur_with_colors_job(c.app(), *c.input_as<mol::molecule>(0), p);
      },
      [vol](mol::colored_density &&d) {
        return se::make_dict({{"density", vol(std::move(d.density))},
                              {"red", vol(std::move(d.colors.red))},
                              {"green", vol(std::move(d.colors.green))},
                              {"blue", vol(std::move(d.colors.blue))}});
      },
      [](const job_call &c, const mol::blur_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_ses_op(sliced_threading threading) {
  job_op op = make_job_op<mol::ses_params, volume>(
      "mol.ses", 1,
      [](const job_call &c, const mol::ses_params &p) {
        return mol::ses_job(c.app(), *c.input_as<mol::molecule>(0), p);
      },
      [](volume &&v) {
        return object(std::shared_ptr<const volume>(std::make_shared<volume>(std::move(v))),
                      "cvc::volume");
      },
      [](const job_call &c, const mol::ses_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_surface_op(sliced_threading threading) {
  job_op op = make_job_op<mol::surface_params, mol::molecular_surface>(
      "mol.surface", 1,
      [](const job_call &c, const mol::surface_params &p) {
        return mol::surface_job(*c.input_as<volume>(0), p);
      },
      [](mol::molecular_surface &&s) {
        const auto triangles = static_cast<std::int64_t>(s.mesh.num_tris());
        return se::make_dict({{"mesh", object(std::move(s.mesh), "cvc::geometry")},
                              {"triangles", se::value_t(triangles)},
                              {"area", se::value_t(s.area)},
                              {"volume", se::value_t(s.volume)},
                              {"isovalue", se::value_t(s.isovalue)}});
      },
      [](const job_call &c, const mol::surface_params &) { return subject_of(c, "a field"); });
  op.threading = threading;
  return op;
}

job_op molecule_pockets_op(sliced_threading threading) {
  job_op op = make_job_op<mol::pocket_params, mol::pocket_result>(
      "mol.pockets", 1,
      [](const job_call &c, const mol::pocket_params &p) {
        return mol::pockets_job(c.app(), c.input_as<geometry>(0), p);
      },
      [](mol::pocket_result &&r) {
        const auto triangles = static_cast<std::int64_t>(r.mesh.num_tris());
        std::vector<se::value_t> box;
        for (double v : r.box)
          box.emplace_back(v);
        return se::make_dict({{"mesh", object(std::move(r.mesh), "cvc::geometry")},
                              {"shell", object(std::move(r.shell), "cvc::geometry")},
                              {"field", object(std::shared_ptr<const volume>(
                                                   std::make_shared<volume>(std::move(r.field))),
                                               "cvc::volume")},
                              {"triangles", se::value_t(triangles)},
                              {"area", se::value_t(r.area)},
                              {"volume", se::value_t(r.volume)},
                              {"isovalue", se::value_t(r.isovalue)},
                              {"clipped", se::value_t(r.clipped)},
                              {"box", se::make_list(std::move(box))}});
      },
      [](const job_call &c, const mol::pocket_params &) { return subject_of(c, "a surface"); });
  op.threading = threading;
  return op;
}

job_op molecule_surface_function_op(sliced_threading threading) {
  job_op op = make_job_op<mol::surface_function_params, mol::surface_function_result>(
      "mol.surface-function", 2,
      [](const job_call &c, const mol::surface_function_params &p) {
        return mol::surface_function_job(c.app(), *c.input_as<mol::molecule>(0),
                                         c.input_as<geometry>(1), p);
      },
      [](mol::surface_function_result &&r) {
        return se::make_dict({{"surface", object(std::move(r.surface), "cvc::geometry")},
                              {"min", se::value_t(r.min)},
                              {"max", se::value_t(r.max)},
                              {"low", se::value_t(r.low)},
                              {"high", se::value_t(r.high)},
                              {"flat", se::value_t(static_cast<std::int64_t>(r.flat))}});
      },
      [](const job_call &c, const mol::surface_function_params &) {
        return subject_of(c, "a molecule");
      });
  op.threading = threading;
  return op;
}

// mol.skin's and mol.populate's points: a data object (what mol.f2d takes), and their counts.
std::vector<std::pair<std::string, se::value_t>> points_entries(mol::f2d_points &&p) {
  std::int64_t skin = 0;
  for (const mol::f2d_point &q : p.points)
    skin += q.interior ? 0 : 1;
  const auto all = static_cast<std::int64_t>(p.points.size());
  return {{"points", object(std::shared_ptr<const mol::f2d_points>(
                                std::make_shared<mol::f2d_points>(std::move(p))),
                            "cvc::mol::f2d_points")},
          {"interior", se::value_t(all - skin)},
          {"skin", se::value_t(skin)}};
}

job_op molecule_skin_op(sliced_threading threading) {
  job_op op = make_job_op<mol::skin_params, mol::f2d_points>(
      "mol.skin", 2,
      [](const job_call &c, const mol::skin_params &p) {
        return mol::skin_points_job(*c.input_as<mol::molecule>(0), *c.input_as<geometry>(1), p);
      },
      [](mol::f2d_points &&p) { return se::make_dict(points_entries(std::move(p))); },
      [](const job_call &c, const mol::skin_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_populate_op(sliced_threading threading) {
  job_op op = make_job_op<mol::populate_params, mol::populated_skin>(
      "mol.populate", 1,
      [](const job_call &c, const mol::populate_params &p) {
        return mol::populate_skin_job(*c.input_as<mol::molecule>(0), p);
      },
      [](mol::populated_skin &&s) {
        std::vector<std::pair<std::string, se::value_t>> d = points_entries(std::move(s.points));
        std::vector<se::value_t> dims;
        for (int n : s.dims)
          dims.emplace_back(static_cast<std::int64_t>(n));
        d.push_back({"boundary", se::value_t(static_cast<std::int64_t>(s.boundary.size()))});
        d.push_back({"dims", se::make_list(std::move(dims))});
        return se::make_dict(std::move(d));
      },
      [](const job_call &c, const mol::populate_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

job_op molecule_view_op(sliced_threading threading) {
  job_op op = make_job_op<mol::view_params, mol::molecule_view>(
      "mol.view", 1,
      [](const job_call &c, const mol::view_params &p) {
        return mol::build_view_job(c.app(), c.input_as<mol::molecule>(0), p);
      },
      [](mol::molecule_view &&v) {
        return se::make_dict({{"spheres", object(std::move(v.spheres), "cvc::geometry")},
                              {"sticks", object(std::move(v.sticks), "cvc::geometry")},
                              {"cartoon", object(std::move(v.cartoon), "cvc::geometry")},
                              {"atoms", se::value_t(static_cast<std::int64_t>(v.atoms_drawn))},
                              {"bonds", se::value_t(static_cast<std::int64_t>(v.bonds.size()))},
                              {"residues", se::value_t(static_cast<std::int64_t>(v.residues))}});
      },
      [](const job_call &c, const mol::view_params &) { return subject_of(c, "a molecule"); });
  op.threading = threading;
  return op;
}

// The docking intrinsics (cvc/mol/dock.h, dock_io.h): the run's input, its poses, and a pose
// applied to the ligand. None reads a file; a .inp and a .out go through the data system's codecs
// (as: dock_input, dock_results), and mol.dock-read parses a table a document already holds.
static void register_dock_intrinsics(const se::environment_ptr &env, se::intrinsics_context &ictx,
                                     cvc::app &app) {
  cvc::app *const a = &app;
  se::intrinsics_context *const c = &ictx;
  // (mol.dock-params [params]) -> the parameters, the complex type's preset set over any given.
  se::builtins::register_fn(env, "mol.dock-params", [](std::span<const se::value_t> args) {
    if (args.size() > 1)
      throw se::dsl_error("TypeError", "mol.dock-params: takes params", "native");
    const param_result<mol::dock_params> pr =
        params_from_value<mol::dock_params>(args.empty() ? se::value_t() : args[0]);
    if (!pr.ok())
      throw se::dsl_error("ValueError", "mol.dock-params: " + pr.message(), "native");
    mol::dock_params p = pr.value;
    mol::apply_complex_preset(p, p.complex);
    return params_to_dict(p);
  });
  // (mol.dock-input [params [files]]) -> a dict: input (a cvc::mol::dock_input, which data-save
  // writes as a .inp), text (the file's text, for a service that writes it itself), params and
  // files.
  se::builtins::register_fn(env, "mol.dock-input", [](std::span<const se::value_t> args) {
    if (args.size() > 2)
      throw se::dsl_error("TypeError", "mol.dock-input: takes params and the files", "native");
    const param_result<mol::dock_params> pr =
        params_from_value<mol::dock_params>(args.empty() ? se::value_t() : args[0]);
    if (!pr.ok())
      throw se::dsl_error("ValueError", "mol.dock-input: " + pr.message(), "native");
    mol::dock_input in;
    in.params = pr.value;
    in.inputs = inputs_of_value(args.size() > 1 ? args[1] : se::value_t());
    std::ostringstream text;
    mol::write_dock_input(text, in);
    const se::value_t params = params_to_dict(in.params);
    const se::value_t files = inputs_value(in.inputs);
    return se::make_dict({{"input", object(std::make_shared<const mol::dock_input>(std::move(in)),
                                           "cvc::mol::dock_input")},
                          {"text", se::value_t(text.str())},
                          {"params", params},
                          {"files", files}});
  });
  // (mol.dock-read TEXT) -> a dict: poses (a cvc::mol::dock_results), count, reranked and
  // statistics, from the text of F2Dock's pose table.
  se::builtins::register_fn(env, "mol.dock-read", [](std::span<const se::value_t> args) {
    const std::string *text = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
    if (!text)
      throw se::dsl_error("TypeError", "mol.dock-read: takes the table's text", "native");
    std::istringstream in(*text);
    try {
      auto r = std::make_shared<const mol::dock_results>(mol::read_dock_results(in, "<text>"));
      return se::make_dict(results_entries(r));
    } catch (const std::exception &e) {
      throw se::dsl_error("ValueError", std::string("mol.dock-read: ") + e.what(), "native");
    }
  });
  // (mol.dock-read-input TEXT) -> a dict as mol.dock-input's, from the text of a .inp.
  se::builtins::register_fn(env, "mol.dock-read-input", [](std::span<const se::value_t> args) {
    const std::string *text = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
    if (!text)
      throw se::dsl_error("TypeError", "mol.dock-read-input: takes the file's text", "native");
    std::istringstream in(*text);
    try {
      mol::dock_input read = mol::read_dock_input(in, "<text>");
      const se::value_t params = params_to_dict(read.params);
      const se::value_t files = inputs_value(read.inputs);
      return se::make_dict(
          {{"input", object(std::make_shared<const mol::dock_input>(std::move(read)),
                            "cvc::mol::dock_input")},
           {"params", params},
           {"files", files}});
    } catch (const std::exception &e) {
      throw se::dsl_error("ValueError", std::string("mol.dock-read-input: ") + e.what(), "native");
    }
  });
  // (mol.dock-results r) -> the run: count, reranked, statistics, and poses (the same data).
  se::builtins::register_fn(env, "mol.dock-results", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 1)
      throw se::dsl_error("TypeError", "mol.dock-results: takes a run's results", "native");
    const job_call call(*a, *c, "mol.dock-results",
                        std::vector<se::value_t>(args.begin(), args.end()), se::value_t());
    return se::make_dict(results_entries(call.input_as<mol::dock_results>(0)));
  });
  // (mol.dock-poses r [start [count]]) -> the poses, best first, a dict each: the table's rows.
  se::builtins::register_fn(env, "mol.dock-poses", [a, c](std::span<const se::value_t> args) {
    if (args.empty() || args.size() > 3)
      throw se::dsl_error("TypeError", "mol.dock-poses: takes a run's results, start and count",
                          "native");
    const job_call call(*a, *c, "mol.dock-poses",
                        std::vector<se::value_t>(args.begin(), args.begin() + 1), se::value_t());
    const std::shared_ptr<const mol::dock_results> r = call.input_as<mol::dock_results>(0);
    const auto all = static_cast<std::int64_t>(r->poses.size());
    std::int64_t start = args.size() > 1 ? whole_arg(args[1], "mol.dock-poses: start") : 0;
    if (start < 0)
      start = 0;
    std::int64_t count = args.size() > 2 ? whole_arg(args[2], "mol.dock-poses: count") : all;
    if (count < 0 || start + count > all)
      count = all - start;
    std::vector<se::value_t> out;
    for (std::int64_t i = start; i < start + std::max<std::int64_t>(count, 0) && i < all; ++i)
      out.push_back(pose_value(r->poses[static_cast<std::size_t>(i)]));
    return se::make_list(std::move(out));
  });
  // (mol.dock-pose r RANK) -> the pose whose rank (F2Dock's, not new_rank) is RANK, or nil.
  se::builtins::register_fn(env, "mol.dock-pose", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 2)
      throw se::dsl_error("TypeError", "mol.dock-pose: takes a run's results and a rank", "native");
    const job_call call(*a, *c, "mol.dock-pose",
                        std::vector<se::value_t>(args.begin(), args.begin() + 1), se::value_t());
    const std::shared_ptr<const mol::dock_results> r = call.input_as<mol::dock_results>(0);
    const mol::dock_pose *p =
        r->pose_of_rank(static_cast<int>(whole_arg(args[1], "mol.dock-pose: the rank")));
    return p ? pose_value(*p) : se::value_t();
  });
  // (mol.apply-pose m POSE) -> a dict: molecule (the ligand under the pose) and atoms. POSE is
  // mol.dock-pose's dict or a list of twelve numbers.
  se::builtins::register_fn(env, "mol.apply-pose", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 2)
      throw se::dsl_error("TypeError", "mol.apply-pose: takes a molecule and a pose", "native");
    const job_call call(*a, *c, "mol.apply-pose",
                        std::vector<se::value_t>(args.begin(), args.begin() + 1), se::value_t());
    const mol::dock_pose pose = pose_of_value(args[1], "mol.apply-pose");
    mol::molecule posed = mol::apply_pose(*call.input_as<mol::molecule>(0), pose);
    const auto atoms = static_cast<std::int64_t>(posed.atoms.size());
    return se::make_dict(
        {{"molecule",
          object(std::make_shared<const mol::molecule>(std::move(posed)), "cvc::mol::molecule")},
         {"atoms", se::value_t(atoms)}});
  });
  // (mol.pose-rmsd a b) -> the RMSD between two molecules' atoms, atom by atom.
  se::builtins::register_fn(env, "mol.pose-rmsd", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 2)
      throw se::dsl_error("TypeError", "mol.pose-rmsd: takes two molecules", "native");
    const job_call call(*a, *c, "mol.pose-rmsd", std::vector<se::value_t>(args.begin(), args.end()),
                        se::value_t());
    try {
      return se::value_t(
          mol::pose_rmsd(*call.input_as<mol::molecule>(0), *call.input_as<mol::molecule>(1)));
    } catch (const std::invalid_argument &e) {
      throw se::dsl_error("ValueError", std::string("mol.pose-rmsd: ") + e.what(), "native");
    }
  });
}

void register_molecule_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                  cvc::app &app) {
  register_job_op(env, ictx, app, molecule_torsions_op());
  register_job_op(env, ictx, app, molecule_blur_op());
  register_job_op(env, ictx, app, molecule_colored_blur_op());
  register_job_op(env, ictx, app, molecule_ses_op());
  register_job_op(env, ictx, app, molecule_surface_op());
  register_job_op(env, ictx, app, molecule_pockets_op());
  register_job_op(env, ictx, app, molecule_surface_function_op());
  register_job_op(env, ictx, app, molecule_skin_op());
  register_job_op(env, ictx, app, molecule_populate_op());
  register_job_op(env, ictx, app, molecule_view_op());
  register_job_intrinsics(env, app);
  cvc::app *const a = &app;
  se::intrinsics_context *const c = &ictx;
  se::builtins::register_fn(env, "mol.info", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 1)
      throw se::dsl_error("TypeError", "mol.info: takes a molecule", "native");
    const job_call call(*a, *c, "mol.info", std::vector<se::value_t>(args.begin(), args.end()),
                        se::value_t());
    return info(*call.input_as<mol::molecule>(0));
  });
  se::builtins::register_fn(env, "mol.f2d", [a, c](std::span<const se::value_t> args) {
    if (args.size() != 2 && args.size() != 3)
      throw se::dsl_error("TypeError", "mol.f2d: takes a molecule, its points and params",
                          "native");
    const param_result<mol::f2d_params> pr =
        params_from_value<mol::f2d_params>(args.size() == 3 ? args[2] : se::value_t());
    if (!pr.ok())
      throw se::dsl_error("ValueError", "mol.f2d: " + pr.message(), "native");
    const job_call call(*a, *c, "mol.f2d", std::vector<se::value_t>(args.begin(), args.begin() + 2),
                        se::value_t());
    const se::list_ptr *rows = std::get_if<se::list_ptr>(&args[1].v);
    const std::shared_ptr<const mol::f2d_points> points =
        rows && *rows ? std::make_shared<const mol::f2d_points>(points_from_list(**rows))
                      : call.input_as<mol::f2d_points>(1);
    mol::f2d_molecule f = mol::make_f2d(*call.input_as<mol::molecule>(0), *points, pr.value);
    const auto count = [&](mol::f2d_kind k) {
      return se::value_t(static_cast<std::int64_t>(f.count(k)));
    };
    se::value_t records(static_cast<std::int64_t>(f.size())),
        interior = count(mol::f2d_kind::interior), exterior = count(mol::f2d_kind::exterior),
        skin = count(mol::f2d_kind::skin);
    se::value_t atoms =
        object(std::make_shared<const mol::molecule>(f.atoms), "cvc::mol::molecule");
    return se::make_dict({{"f2d", object(std::make_shared<const mol::f2d_molecule>(std::move(f)),
                                         "cvc::mol::f2d_molecule")},
                          {"molecule", std::move(atoms)},
                          {"records", std::move(records)},
                          {"interior", std::move(interior)},
                          {"exterior", std::move(exterior)},
                          {"skin", std::move(skin)}});
  });
  register_dock_intrinsics(env, ictx, app);
  // A molecule, its points or a run's results may be a state path: @a.b is the path
  // (path_native).
  for (const char *name :
       {"mol.info", "mol.dock-results", "mol.dock-poses", "mol.dock-pose", "mol.apply-pose"})
    se::builtins::mark_path_args(env, name, 1);
  se::builtins::mark_path_args(env, "mol.pose-rmsd", 3);
  se::builtins::mark_path_args(env, "mol.f2d", 3);
}

void install_molecule_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.molecule", [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_molecule_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
