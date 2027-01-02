/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
// cvc::mol in the DSL (TexMol plan M0 part 2; docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6):
//
//   (mol.info m)                     a dict: id, title, atoms, models, chains (a list of their
//                                    whole names in file order, "" for none), residues, helices,
//                                    sheets, turns, hetero (atoms), bounds (min x y z, max x y z,
//                                    a list); at once
//   (mol.torsions m)                 a list, a dict a residue: chain (its whole name), seq,
//                                    insertion, residue, kind (amino_acid, nucleotide or other),
//                                    and its angles (radians; nil where undefined): an amino
//                                    acid's phi, psi and omega, a nucleotide's alpha .. zeta, nu
//                                    (a list of five), chi, eta and theta (cvc/mol/torsions.h)
//   (mol.blur m [params])            its density, a cvc::volume (cvc/mol/blur.h); params
//                                    blur_params' fields (function: electron_density,
//                                    atom_hydrophobicity, residue_hydrophobicity or charge; box)
//   (mol.colored-blur m params)      a dict: density, and red, green and blue (UChar volumes on its
//                                    grid), the colour of the atom giving each point the most;
//                                    params as mol.blur's, with color_by (element, chain,
//                                    residue, b_factor or structure)
//   (mol.f2d m points [params])      F2Dock's input (cvc/mol/f2d.h, TexMol's F2DGenerator): a dict,
//                                    f2d (a cvc::mol::f2d_molecule) and molecule (its records), and
//                                    the counts records, interior, exterior and skin; points a
//                                    cvc::mol::f2d_points (a data: entry as f2d_points, or a state
//                                    path) or a list of ("I" or "E" x y z); params f2d_params'
//                                    fields (role, skin_radius); at once. data-save writes the f2d
//                                    as .f2d and the molecule as a PQR
//   (mol.ses m [params])             its solvent-excluded surface's distance field, a cvc::volume
//                                    (cvc/mol/ses.h; its isosurface at probe_radius is the SES);
//                                    params ses_params' fields
//   (mol.surface field [params])     a field's surface (cvc/mol/surface.h): a dict, mesh (a
//                                    cvc::geometry; empty with mesh false), triangles, area (Å²),
//                                    volume (Å³, where the field is at least the isovalue) and
//                                    isovalue; field a cvc::volume (mol.ses's or mol.blur's) or a
//                                    state path holding one; params surface_params' fields
//                                    (isovalue, default 1.4, an SES's probe; a blur's surface is
//                                    at 1; mesh, which needs a build with isosurfacing)
//   (mol.pockets surface [params])   the pockets a closing of that surface adds (cvc/mol/pockets.h,
//                                    TexMol's Pocket): a dict, mesh and shell (cvc::geometry: the
//                                    pockets' surfaces and the dilation's edge), field (the
//                                    cvc::volume they are an isosurface of), triangles, area (Å²),
//                                    volume (Å³, what the pockets hold), isovalue, clipped (the
//                                    shell reached the grid's faces) and box; surface a
//                                    cvc::geometry (mol.surface's mesh) or a state path holding
//                                    one; params pocket_params' fields (dims, distance, isovalue,
//                                    scale, box, mesh, texmol_quirks)
//   (mol.surface-function m surface [params])
//                                    a number at every point of that surface, and the colours for
//                                    it (cvc/mol/surface_function.h, TexMol's Curvatures and
//                                    ColorSurfaceByFunction): a dict, surface (a cvc::geometry: the
//                                    one given, with the values on its scalar channel and any
//                                    colours, normals and curvatures), min and max (the values'),
//                                    low and high (what the colours' ends stand for) and flat (the
//                                    points without a value); surface a cvc::geometry or a state
//                                    path holding one; params surface_function_params' fields
//                                    (value, blobbiness, cutoff, distance, colormap, range,
//                                    robust, normals, curvatures)
//   (mol.skin m surface [params])    a receptor's skin points from its surface (cvc/mol/skin.h,
//                                    TexMol's SkinGenerator): a dict, points (a
//                                    cvc::mol::f2d_points: the atoms' centres, then each vertex
//                                    moved out along its normal unless one taken lies within
//                                    clash_distance), interior and skin (their counts); surface a
//                                    cvc::geometry with normals or faces (mol.surface's mesh) or a
//                                    state path holding one; params skin_params' fields
//                                    (probe_radius, band_width, clash_distance)
//   (mol.populate m [params])        the skin points on a grid (TexMol's AtomPopulator): a dict,
//                                    points, interior and skin as mol.skin's, boundary (the cells
//                                    the solvent-accessible surface crosses, a count) and dims;
//                                    params populate_params' fields (probe_radius, dims, seed)
//   (mol.view m [params])            a dict: spheres, sticks and cartoon (cvc::geometry, the meshes
//                                    cvc/mol/view.h builds; spheres only with sphere_mesh), atoms,
//                                    bonds and residues; params view_params' fields
//
// Docking (cvc/mol/dock.h, dock_io.h; TexMol roadmap T4), none of them a job:
//
//   (mol.dock-params [params])       dock_params as a dict, the complex type's preset (antibody,
//                                    enzyme, generic or unknown) set over any value given
//   (mol.dock-input [params [files]]) F2Dock's run input: a dict, input (a cvc::mol::dock_input,
//                                    which data-save writes as a .inp), text (the file's text, for
//                                    a service that writes it itself), params and files; files a
//                                    dict of receptor_f2d, ligand_f2d, receptor_pqr, ligand_pqr,
//                                    receptor_quad, ligand_quad, rmsd_atoms, rotations_file,
//                                    grid_file, output and extra (any other engine key)
//   (mol.dock-read TEXT)             the pose table in TEXT: a dict, poses (a
//                                    cvc::mol::dock_results), count, reranked and statistics
//   (mol.dock-read-input TEXT)       a .inp's text: a dict, input, params and files
//   (mol.dock-results r)             the run: count, reranked, statistics (the header's and the
//                                    footer's numbers, with the parameters it echoed) and poses
//   (mol.dock-poses r [start [n]])   its poses, best first, a dict each: rank, score and the
//                                    score's parts, clashes, conformation, rmsd, transform (twelve
//                                    numbers, row by row) and, in a reranked table, new_rank,
//                                    new_score, del_gpol and area_proportion. A column the file
//                                    did not carry is nil. start and n page the table
//   (mol.dock-pose r RANK)           the pose whose rank (F2Dock's, not new_rank) is RANK, or nil
//   (mol.apply-pose m POSE)          a dict: molecule (the ligand under the pose: x' = M x + t) and
//                                    atoms; POSE mol.dock-pose's dict or a list of twelve numbers
//   (mol.pose-rmsd a b)              the RMSD between two molecules' atoms, atom by atom
//
// `r` is a run's results: a data object holding a cvc::mol::dock_results (a document's
// data.<name>.poses, from a .out) or a state path naming the node whose data channel does.
//
// mol.torsions, mol.blur, mol.colored-blur, mol.ses, mol.surface, mol.pockets,
// mol.surface-function, mol.skin, mol.populate and mol.view are jobs, each in
// cvc/core/job_intrinsics.h's three forms:
// `(op ...)` waits, `(op-async ...)` gives a future, `(op-start ... target)` the task's pid at
// once, the task publishing its keys under `target` and its result at `target.result` (the form for
// an Ariadne action). `m` is a molecule: a data object holding one, or a state path naming the node
// whose data channel does (a document's data.<name>.molecule, a molecule node's published
// molecule). The results are fresh values; the molecule is never written. A program stores them
// where nodes follow them:
//
//   (mol.blur-start "data.grl.molecule" (dict "resolution" 2.0 "blobbiness" -0.2) "blurring")
//   ... once (state-get "blurring.status") is "done":
//   (data-put "density" "volume" (state-data-get "blurring.result"))
//
// Like every intrinsic, none of these reads or writes a file.
#ifndef CVC_MOL_MOLECULE_INTRINSICS_H
#define CVC_MOL_MOLECULE_INTRINSICS_H
#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>
namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}
// The ops, for a host that registers ops itself.
job_op molecule_torsions_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_blur_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_colored_blur_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_ses_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_surface_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_pockets_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_surface_function_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_skin_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_populate_op(sliced_threading threading = sliced_threading::automatic);
job_op molecule_view_op(sliced_threading threading = sliced_threading::automatic);
// mol.info, mol.f2d, the docking verbs, the eight ops' forms, job.cancel and params.*, in `env`.
void register_molecule_intrinsics(state_exec::environment_ptr env,
                                  state_exec::intrinsics_context &ictx, cvc::app &app);
// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.molecule" (registering again replaces it), so no other app sees them. cvcGL's
// register_cvcgl_extensions installs it.
void install_molecule_intrinsics(cvc::app &app);
} // namespace cvc
#endif // CVC_MOL_MOLECULE_INTRINSICS_H
