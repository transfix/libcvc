/*
  Copyright 2007-2025 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// cvc - Unified CLI for libcvc
//
// Consolidates the old libcvc CLI, volutils, and geometry/volume
// processing commands into a single tool with subcommands.

#include <algorithm>
#include <array>
#include <boost/filesystem.hpp>
#include <boost/format.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/program_options.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/doc_coverage.h> // cvc coverage report (ACV-3)
#include <cvc/ariadne/host_signals.h>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/ariadne/pose_stream.h>
#include <cvc/ariadne/proc_host.h>   // cvc exec --proc-*: proc-run (ARIADNE_STDIO.md 5.10)
#include <cvc/ariadne/script_args.h> // cvc exec: the script's argv and parse-args
#include <cvc/core/app.h>
#include <cvc/core/input_trace.h>
#include <cvc/core/jobs.h>
#include <cvc/core/param_cli.h>
#include <cvc/core/types.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/pocket_tunnel_params.h>
#include <cvc/geometry/secondary_structures.h>
#include <cvc/geometry/secondary_structures_params.h>
#include <cvc/geometry/skeleton.h>
#include <cvc/geometry/skeleton_params.h>
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_params.h>
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_params.h>
#include <cvc/geometry/tight_cocone.h>
#include <cvc/geometry/tight_cocone_params.h>
#include <cvc/geometry/tiler.h>
#include <cvc/geometry/tiler_params.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/dock_io.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/f2d_io.h>
#include <cvc/mol/groups.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/skin.h>
#include <cvc/mol/surface.h>
#include <cvc/mol/torsions.h>
#include <cvc/mol/view.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/nav_panels.h>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/run_collection.h>
#include <cvc/nav/run_log.h>
#include <cvc/nav/sim_world_trace.h>
#include <cvc/ph/compose.h>
#include <cvc/ph/go2_push.h>
#include <cvc/ph/mechanical.h>
#include <cvc/ph/microgrid.h>
#include <cvc/ph/se2_train.h>
#include <cvc/ph/train.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/plant_log_scene.h>
#include <cvc/physics/scrub_plant.h>
#include <cvc/state/distributed_state_session.h>
#include <cvc/state/pose_snapshot.h>
#include <cvc/state/state.h>
#include <cvc/state/state_distributed_admin.h>
#include <cvc/state/state_exec/builtins.h>        // cvc exec: the default environment
#include <cvc/state/state_exec/coverage.h>        // cvc exec --coverage (ACV-3)
#include <cvc/state/state_exec/coverage_file.h>   // its shard
#include <cvc/state/state_exec/coverage_report.h> // dsl_shard
#include <cvc/state/state_exec/exec_coordinator.h>
#include <cvc/state/state_exec/intrinsics.h> // cvc exec: the state intrinsics
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/printer.h>          // cvc exec --print
#include <cvc/state/state_exec/process_snapshot.h> // kMovedExitError
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_edge.h> // cvc exec: the script's stdin, stdout and stderr
#include <cvc/state/state_exec/stdio_pump.h>
#if defined(CVC_ENABLE_WS)
#include <cvc/state/state_transport_ws.h>
#endif
#include <cvc/utility/algorithm.h>
#include <cvc/utility/utility.h>
#include <cvc/volume/dicom.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_params.h>
#include <cvc/volume/mat_file.h>
#include <cvc/volume/material_classes.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/seed_generators.h>
#include <cvc/volume/seed_generators_params.h>
#include <cvc/volume/segmentation.h>
#include <cvc/volume/segmentation_params.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_info.h>
#include <cvc/volume/volume_file_io.h>
#include <cvc/volume/volume_filter.h>
#include <cvc/volume/volume_ops.h>
#include <cvc/world/world_family.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace po = boost::program_options;
namespace fs = boost::filesystem;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static cvc::data_type string_to_type(const std::string &s) {
  static const struct {
    const char *alias;
    cvc::data_type dt;
  } type_map[] = {
      {"UChar", cvc::UChar},           {"unsigned char", cvc::UChar}, {"UShort", cvc::UShort},
      {"unsigned short", cvc::UShort}, {"UInt", cvc::UInt},           {"unsigned int", cvc::UInt},
      {"Float", cvc::Float},           {"float", cvc::Float},         {"Double", cvc::Double},
      {"double", cvc::Double},
  };
  for (const auto &t : type_map)
    if (s == t.alias)
      return t.dt;
  throw std::runtime_error("Unknown voxel type: " + s +
                           ". Valid: UChar, UShort, UInt, Float, Double");
}

// ---------------------------------------------------------------------------
// File information commands
// ---------------------------------------------------------------------------

static int cmd_info(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc info - display file metadata (volume or geometry)");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input file");

  po::positional_options_description pos;
  pos.add("input", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  std::string input = vm["input"].as<std::string>();

  if (cvc::is_geometry_filename(app, input)) {
    cvc::geometry geo(app, input);
    if (geo.num_points() > 0)
      std::cout << "Vertices:  " << geo.num_points() << "\n";
    if (geo.num_lines() > 0)
      std::cout << "Lines:     " << geo.num_lines() << "\n";
    if (geo.num_tris() > 0)
      std::cout << "Triangles: " << geo.num_tris() << "\n";
    if (geo.num_quads() > 0)
      std::cout << "Quads:     " << geo.num_quads() << "\n";

    auto pmin = geo.min_point();
    auto pmax = geo.max_point();
    std::cout << "BBox min:  " << pmin[0] << ", " << pmin[1] << ", " << pmin[2] << "\n";
    std::cout << "BBox max:  " << pmax[0] << ", " << pmax[1] << ", " << pmax[2] << "\n";
  } else if (cvc::is_volume_filename(app, input)) {
    cvc::volume_file_info vfi;
    vfi.read(app, input);
    std::cout << "File:       " << vfi.filename() << "\n"
              << "Dimensions: " << vfi.XDim() << " x " << vfi.YDim() << " x " << vfi.ZDim() << "\n"
              << "BBox:       [" << vfi.boundingBox().minx << ", " << vfi.boundingBox().miny << ", "
              << vfi.boundingBox().minz << "] - [" << vfi.boundingBox().maxx << ", "
              << vfi.boundingBox().maxy << ", " << vfi.boundingBox().maxz << "]\n"
              << "Span:       " << vfi.XSpan() << " x " << vfi.YSpan() << " x " << vfi.ZSpan()
              << "\n"
              << "Variables:  " << vfi.numVariables() << "\n"
              << "Timesteps:  " << vfi.numTimesteps() << "\n";

    for (unsigned v = 0; v < vfi.numVariables(); ++v) {
      std::cout << "  Var " << v << ": name=" << vfi.name(v) << " type=" << vfi.voxelTypeStr(v);
      for (unsigned t = 0; t < vfi.numTimesteps(); ++t) {
        std::cout << " min=" << vfi.min(v, t) << " max=" << vfi.max(v, t);
      }
      std::cout << "\n";
    }
  } else {
    throw std::runtime_error("Unknown file type: " + input);
  }
  return 0;
}

static int cmd_stats(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc stats - compute volume statistics");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "region,r", po::value<std::string>(),
      "restrict stats to an object-space region \"minx,miny,minz,maxx,maxy,maxz\"");

  po::positional_options_description pos;
  pos.add("input", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume_stats s =
      vm.count("region")
          ? cvc::compute_stats(vol, cvc::bounding_box(vm["region"].as<std::string>()))
          : cvc::compute_stats(vol);

  std::cout << std::setprecision(12) << "Min:     " << s.min << "\n"
            << "Max:     " << s.max << "\n"
            << "Mean:    " << s.mean << "\n"
            << "StdDev:  " << s.std_dev << "\n"
            << "Voxels:  " << s.num_voxels << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// File conversion / copy
// ---------------------------------------------------------------------------

static int cmd_copy(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc copy - copy/convert files (auto-detects volume or geometry)");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input file")(
      "output,o", po::value<std::string>()->required(), "output file");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::save(app, cvc::load(app, vm["input"].as<std::string>()), vm["output"].as<std::string>());
  return 0;
}

static int cmd_convert(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc convert - convert between volume formats or voxel types");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "type,t", po::value<std::string>(), "output voxel type (UChar, UShort, UInt, Float, Double)");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  if (vm.count("type"))
    vol.voxelType(string_to_type(vm["type"].as<std::string>()));
  vol.write(vm["output"].as<std::string>());
  return 0;
}

// ---------------------------------------------------------------------------
// Geometry commands  (SDF, isosurface, tetrahedralize, hexahedralize)
// ---------------------------------------------------------------------------

#ifdef CVC_ENABLE_SDF
static int cmd_sdf(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc sdf - compute signed distance field from geometry\n\n"
                               "Algorithms:\n"
                               "  v1   Original SDFLibrary (octree-based, thread-safe) [default]\n"
                               "  v2   DistanceTransform (brute-force)\n"
                               "  igl  libigl exact distance, winding-number sign (any dims)\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("dim,d", po::value<std::string>()->default_value("64,64,64"),
                            "output dimensions (NxNxN or X,Y,Z)")(
      "bbox,b", po::value<std::string>(),
      "bounding box (minx,miny,minz,maxx,maxy,maxz); defaults to geometry extents")(
      "algorithm,a", po::value<std::string>()->default_value("v1"),
      "SDF algorithm: v1, v2 or igl")("flip-normals", "flip normals to invert inside/outside");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::geometry geom(app, vm["input"].as<std::string>());

  // Parse dimension string
  cvc::dimension dim(vm["dim"].as<std::string>());

  // Parse bounding box
  cvc::bounding_box bbox = geom.extents();
  if (vm.count("bbox"))
    bbox = cvc::bounding_box(vm["bbox"].as<std::string>());

  // Parse algorithm
  cvc::sdf_algorithm algo = cvc::SDF_V1;
  std::string algo_str = vm["algorithm"].as<std::string>();
  if (algo_str == "v2" || algo_str == "V2")
    algo = cvc::SDF_V2;
  else if (algo_str == "igl" || algo_str == "IGL")
    algo = cvc::SDF_IGL;

  bool flip = vm.count("flip-normals") > 0;

  cvc::volume result = cvc::sdf(app, geom, dim, bbox, algo, flip);
  result.write(vm["output"].as<std::string>());
  std::cout << "Wrote SDF volume to " << vm["output"].as<std::string>() << "\n";
  return 0;
}
#endif // CVC_ENABLE_SDF

#ifdef CVC_ENABLE_MESHER
static int cmd_iso(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc iso - extract isosurface geometry from a volume\n\n"
                               "Extraction methods:\n"
                               "  duallib         Dual contouring library [default]\n"
                               "  fastcontouring  Fast contouring\n"
                               "  libisocontour   ISO contouring library\n\n"
                               "Normal types:\n"
                               "  bspline-conv    B-spline convolution [default]\n"
                               "  central-diff    Central difference\n"
                               "  bspline-interp  B-spline interpolation\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output geometry file")("isovalue,v", po::value<double>()->required(), "isovalue")(
      "method,m", po::value<std::string>()->default_value("duallib"), "extraction method")(
      "improve,q", po::value<int>()->default_value(0), "quality improvement iterations (0 = none)")(
      "normals,n", po::value<std::string>()->default_value("bspline-conv"),
      "normal computation method")("property-vol,p", po::value<std::string>(),
                                   "optional property volume for interpolation");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  // Parse extraction method
  cvc::extraction_method method = cvc::DUALLIB;
  std::string mstr = vm["method"].as<std::string>();
  if (mstr == "fastcontouring")
    method = cvc::FASTCONTOURING;
  else if (mstr == "libisocontour")
    method = cvc::LIBISOCONTOUR;

  // Parse normal type
  cvc::normal_type normals = cvc::BSPLINE_CONVOLUTION;
  std::string nstr = vm["normals"].as<std::string>();
  if (nstr == "central-diff")
    normals = cvc::CENTRAL_DIFFERENCE;
  else if (nstr == "bspline-interp")
    normals = cvc::BSPLINE_INTERPOLATION;

  int improve = vm["improve"].as<int>();
  double isovalue = vm["isovalue"].as<double>();

  cvc::geometry result;
  if (vm.count("property-vol")) {
    cvc::volume prop(app);
    prop.read(vm["property-vol"].as<std::string>());
    result = cvc::iso(vol, isovalue, method, improve, normals, prop);
  } else {
    result = cvc::iso(vol, isovalue, method, improve, normals);
  }

  cvc::write_geometry(app, result, vm["output"].as<std::string>());
  std::cout << "Wrote isosurface (" << result.num_points() << " verts, " << result.num_tris()
            << " tris) to " << vm["output"].as<std::string>() << "\n";
  return 0;
}

static int cmd_tetrahedralize(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc tetrahedralize - extract tetrahedral mesh from volume\n\n"
                               "Improvement methods:\n"
                               "  none          No improvement [default]\n"
                               "  geo-flow      Geometric flow smoothing\n"
                               "  edge-contract Edge contraction\n"
                               "  joe-liu       Joe-Liu method\n"
                               "  minimal-vol   Minimal volume\n"
                               "  optimization  Optimization-based\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output geometry file")("isovalue,v", po::value<double>()->required(), "isovalue")(
      "method,m", po::value<std::string>()->default_value("duallib"),
      "extraction method (duallib, fastcontouring, libisocontour)")(
      "improve", po::value<std::string>()->default_value("none"),
      "improvement method")("normals,n", po::value<std::string>()->default_value("bspline-conv"),
                            "normal type (bspline-conv, central-diff, bspline-interp)")(
      "iterations,q", po::value<int>()->default_value(0), "improvement iterations")(
      "property-vol,p", po::value<std::string>(), "optional property volume");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  cvc::extraction_method method = cvc::DUALLIB;
  std::string mstr = vm["method"].as<std::string>();
  if (mstr == "fastcontouring")
    method = cvc::FASTCONTOURING;
  else if (mstr == "libisocontour")
    method = cvc::LIBISOCONTOUR;

  cvc::improvement_method improve = cvc::NO_IMPROVE;
  std::string istr = vm["improve"].as<std::string>();
  if (istr == "geo-flow")
    improve = cvc::GEO_FLOW;
  else if (istr == "edge-contract")
    improve = cvc::EDGE_CONTRACT;
  else if (istr == "joe-liu")
    improve = cvc::JOE_LIU;
  else if (istr == "minimal-vol")
    improve = cvc::MINIMAL_VOL;
  else if (istr == "optimization")
    improve = cvc::OPTIMIZATION;

  cvc::normal_type normals = cvc::BSPLINE_CONVOLUTION;
  std::string nstr = vm["normals"].as<std::string>();
  if (nstr == "central-diff")
    normals = cvc::CENTRAL_DIFFERENCE;
  else if (nstr == "bspline-interp")
    normals = cvc::BSPLINE_INTERPOLATION;

  int iters = vm["iterations"].as<int>();
  double isovalue = vm["isovalue"].as<double>();

  cvc::geometry result;
  if (vm.count("property-vol")) {
    cvc::volume prop(app);
    prop.read(vm["property-vol"].as<std::string>());
    result = cvc::tetrahedralize(vol, isovalue, method, improve, normals, iters, prop);
  } else {
    result = cvc::tetrahedralize(vol, isovalue, method, improve, normals, iters);
  }

  cvc::write_geometry(app, result, vm["output"].as<std::string>());
  std::cout << "Wrote tetrahedral mesh (" << result.num_points() << " verts) to "
            << vm["output"].as<std::string>() << "\n";
  return 0;
}

static int cmd_hexahedralize(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc hexahedralize - extract hexahedral mesh from volume");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output geometry file")("isovalue,v", po::value<double>()->required(), "isovalue")(
      "method,m", po::value<std::string>()->default_value("duallib"),
      "extraction method (duallib, fastcontouring, libisocontour)")(
      "improve", po::value<std::string>()->default_value("none"),
      "improvement method (none, geo-flow, edge-contract, joe-liu, minimal-vol, optimization)")(
      "normals,n", po::value<std::string>()->default_value("bspline-conv"),
      "normal type (bspline-conv, central-diff, bspline-interp)")(
      "iterations,q", po::value<int>()->default_value(0), "improvement iterations")(
      "property-vol,p", po::value<std::string>(), "optional property volume");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  cvc::extraction_method method = cvc::DUALLIB;
  std::string mstr = vm["method"].as<std::string>();
  if (mstr == "fastcontouring")
    method = cvc::FASTCONTOURING;
  else if (mstr == "libisocontour")
    method = cvc::LIBISOCONTOUR;

  cvc::improvement_method improve = cvc::NO_IMPROVE;
  std::string istr = vm["improve"].as<std::string>();
  if (istr == "geo-flow")
    improve = cvc::GEO_FLOW;
  else if (istr == "edge-contract")
    improve = cvc::EDGE_CONTRACT;
  else if (istr == "joe-liu")
    improve = cvc::JOE_LIU;
  else if (istr == "minimal-vol")
    improve = cvc::MINIMAL_VOL;
  else if (istr == "optimization")
    improve = cvc::OPTIMIZATION;

  cvc::normal_type normals = cvc::BSPLINE_CONVOLUTION;
  std::string nstr = vm["normals"].as<std::string>();
  if (nstr == "central-diff")
    normals = cvc::CENTRAL_DIFFERENCE;
  else if (nstr == "bspline-interp")
    normals = cvc::BSPLINE_INTERPOLATION;

  int iters = vm["iterations"].as<int>();
  double isovalue = vm["isovalue"].as<double>();

  cvc::geometry result;
  if (vm.count("property-vol")) {
    cvc::volume prop(app);
    prop.read(vm["property-vol"].as<std::string>());
    result = cvc::hexahedralize(vol, isovalue, method, improve, normals, iters, prop);
  } else {
    result = cvc::hexahedralize(vol, isovalue, method, improve, normals, iters);
  }

  cvc::write_geometry(app, result, vm["output"].as<std::string>());
  std::cout << "Wrote hexahedral mesh (" << result.num_points() << " verts) to "
            << vm["output"].as<std::string>() << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc skeleton: cvc::skeletonize (cvc/geometry/skeleton.h), the VolumeRover Skeletonization port
// ---------------------------------------------------------------------------

// The legacy Skeletonization tool's flags (its main.cpp), rewritten to this command's: -r
// (--robust), -bbr r (--big-ball-ratio r^2), -thif / -thff degrees (--theta-if / --theta-ff in
// radians), -plc n (--sheet-count), -medth (--medial-theta), -medr (--medial-ratio). -mr and -hc
// took a value the legacy code never used; they are accepted and ignored.
static std::vector<std::string> skeleton_legacy_flags(int argc, char **argv,
                                                      std::vector<std::string> &notes) {
  std::vector<std::string> out;
  const double deg = 3.14159265358979323846 / 180.0;
  auto value = [&](int &i, const std::string &flag) -> std::string {
    if (i + 1 >= argc)
      throw std::runtime_error("cvc skeleton: " + flag + " needs a value");
    return argv[++i];
  };
  // argv[0] is the command, as command_line_parser(argc, argv) skips it.
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "-r") {
      out.push_back("--robust");
    } else if (a == "-bbr") {
      const double r = std::stod(value(i, a));
      out.push_back("--big-ball-ratio=" + boost::lexical_cast<std::string>(r * r));
    } else if (a == "-thif" || a == "-thff") {
      const double d = std::stod(value(i, a));
      out.push_back(std::string(a == "-thif" ? "--theta-if=" : "--theta-ff=") +
                    boost::lexical_cast<std::string>(d * deg));
    } else if (a == "-plc") {
      out.push_back("--sheet-count=" + value(i, a));
    } else if (a == "-medth") {
      out.push_back("--medial-theta=" + value(i, a));
    } else if (a == "-medr") {
      out.push_back("--medial-ratio=" + value(i, a));
    } else if (a == "-mr" || a == "-hc") {
      value(i, a);
      notes.push_back(a + " is accepted and ignored, as the legacy tool ignored it");
    } else {
      out.push_back(a);
    }
  }
  return out;
}

static int cmd_skeleton(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc skeleton - the skeleton of a point cloud or a mesh's vertices (the VolumeRover "
      "Skeletonization port)\n\n"
      "Writes the strands (lines: the polylines and the stars of small planar clusters) to the "
      "output, and the sheets (triangles) beside it as <stem>_sheets<ext>, unless --sheets says "
      "where. .rawc keeps the colours. The legacy flags -r -bbr -thif -thff -plc -medth -medr "
      "(and the ignored -mr -hc) are accepted.\n\n"
      "Example:\n"
      "  cvc skeleton points.off -o skel.rawc --robust\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (only its points are read)")(
      "output,o", po::value<std::string>()->required(), "output geometry for the strands")(
      "sheets", po::value<std::string>(), "output geometry for the sheets")(
      "helix", po::value<std::string>(),
      "output geometry for the helix strips")("seconds", po::value<double>()->default_value(0.0),
                                              "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::skeleton_params>(desc);

  std::vector<std::string> notes;
  const std::vector<std::string> args = skeleton_legacy_flags(argc, argv, notes);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  for (const std::string &n : notes)
    std::cerr << "cvc skeleton: " << n << "\n";
  const cvc::param_result<cvc::skeleton_params> pr =
      cvc::params_from_options<cvc::skeleton_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc skeleton: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc skeleton: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::skeleton_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc skeleton: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::skeleton s = stepper.take();

  std::string sheets = vm.count("sheets") ? vm["sheets"].as<std::string>() : std::string();
  if (sheets.empty()) {
    const std::size_t dot = output.find_last_of('.');
    const std::size_t sep = output.find_last_of("/\\");
    const bool has_ext = dot != std::string::npos && (sep == std::string::npos || dot > sep);
    sheets = has_ext ? output.substr(0, dot) + "_sheets" + output.substr(dot) : output + "_sheets";
  }
  cvc::write_geometry(app, s.strands, output);
  cvc::write_geometry(app, s.sheets, sheets);
  if (vm.count("helix"))
    cvc::write_geometry(app, s.helix, vm["helix"].as<std::string>());
  for (const std::string &w : s.warnings)
    std::cerr << "cvc skeleton: warning: " << w << "\n";
  std::cout << "Wrote " << s.polylines << " strands (" << s.strands.num_lines() << " lines) to "
            << output << " and " << s.sheet_clusters << " sheets (" << s.sheets.num_tris()
            << " triangles, of " << s.clusters << " planar clusters) to " << sheets << "\n";
  return 0;
}

static int cmd_tetrahedralize2(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc tetrahedralize2 - extract dual tetrahedral (tet2) mesh from volume\n\n"
      "Produces a dual tetrahedral mesh (TETRA2 element type).\n\n"
      "Improvement methods:\n"
      "  none          No improvement [default]\n"
      "  geo-flow      Geometric flow smoothing\n"
      "  edge-contract Edge contraction\n"
      "  joe-liu       Joe-Liu method\n"
      "  minimal-vol   Minimal volume\n"
      "  optimization  Optimization-based\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output geometry file")("isovalue,v", po::value<double>()->required(), "isovalue")(
      "method,m", po::value<std::string>()->default_value("duallib"),
      "extraction method (duallib, fastcontouring, libisocontour)")(
      "improve", po::value<std::string>()->default_value("none"),
      "improvement method")("normals,n", po::value<std::string>()->default_value("bspline-conv"),
                            "normal type (bspline-conv, central-diff, bspline-interp)")(
      "iterations,q", po::value<int>()->default_value(0), "improvement iterations");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  cvc::extraction_method method = cvc::DUALLIB;
  std::string mstr = vm["method"].as<std::string>();
  if (mstr == "fastcontouring")
    method = cvc::FASTCONTOURING;
  else if (mstr == "libisocontour")
    method = cvc::LIBISOCONTOUR;

  cvc::improvement_method improve = cvc::NO_IMPROVE;
  std::string istr = vm["improve"].as<std::string>();
  if (istr == "geo-flow")
    improve = cvc::GEO_FLOW;
  else if (istr == "edge-contract")
    improve = cvc::EDGE_CONTRACT;
  else if (istr == "joe-liu")
    improve = cvc::JOE_LIU;
  else if (istr == "minimal-vol")
    improve = cvc::MINIMAL_VOL;
  else if (istr == "optimization")
    improve = cvc::OPTIMIZATION;

  cvc::normal_type normals = cvc::BSPLINE_CONVOLUTION;
  std::string nstr = vm["normals"].as<std::string>();
  if (nstr == "central-diff")
    normals = cvc::CENTRAL_DIFFERENCE;
  else if (nstr == "bspline-interp")
    normals = cvc::BSPLINE_INTERPOLATION;

  int iters = vm["iterations"].as<int>();
  double isovalue = vm["isovalue"].as<double>();

  cvc::geometry result = cvc::tetrahedralize2(vol, isovalue, method, improve, normals, iters);

  cvc::write_geometry(app, result, vm["output"].as<std::string>());
  std::cout << "Wrote dual-tet mesh (" << result.num_points() << " verts) to "
            << vm["output"].as<std::string>() << "\n";
  return 0;
}

static int cmd_layer_mesh(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc layer-mesh - extract tetrahedral mesh of layer between two isosurfaces\n\n"
      "Produces a volumetric tet2 mesh of the region between an outer and inner\n"
      "isovalue. Useful for meshing shells, cortical layers, or material boundaries.\n\n"
      "Improvement methods:\n"
      "  none          No improvement [default]\n"
      "  geo-flow      Geometric flow smoothing\n"
      "  edge-contract Edge contraction\n"
      "  joe-liu       Joe-Liu method\n"
      "  minimal-vol   Minimal volume\n"
      "  optimization  Optimization-based\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output geometry file")("isovalue-outer", po::value<double>()->required(), "outer isovalue")(
      "isovalue-inner", po::value<double>()->required(),
      "inner isovalue")("method,m", po::value<std::string>()->default_value("duallib"),
                        "extraction method (duallib, fastcontouring, libisocontour)")(
      "improve", po::value<std::string>()->default_value("none"),
      "improvement method")("normals,n", po::value<std::string>()->default_value("bspline-conv"),
                            "normal type (bspline-conv, central-diff, bspline-interp)")(
      "iterations,q", po::value<int>()->default_value(0), "improvement iterations");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  cvc::extraction_method method = cvc::DUALLIB;
  std::string mstr = vm["method"].as<std::string>();
  if (mstr == "fastcontouring")
    method = cvc::FASTCONTOURING;
  else if (mstr == "libisocontour")
    method = cvc::LIBISOCONTOUR;

  cvc::improvement_method improve = cvc::NO_IMPROVE;
  std::string istr = vm["improve"].as<std::string>();
  if (istr == "geo-flow")
    improve = cvc::GEO_FLOW;
  else if (istr == "edge-contract")
    improve = cvc::EDGE_CONTRACT;
  else if (istr == "joe-liu")
    improve = cvc::JOE_LIU;
  else if (istr == "minimal-vol")
    improve = cvc::MINIMAL_VOL;
  else if (istr == "optimization")
    improve = cvc::OPTIMIZATION;

  cvc::normal_type normals = cvc::BSPLINE_CONVOLUTION;
  std::string nstr = vm["normals"].as<std::string>();
  if (nstr == "central-diff")
    normals = cvc::CENTRAL_DIFFERENCE;
  else if (nstr == "bspline-interp")
    normals = cvc::BSPLINE_INTERPOLATION;

  int iters = vm["iterations"].as<int>();
  double iso_outer = vm["isovalue-outer"].as<double>();
  double iso_inner = vm["isovalue-inner"].as<double>();

  cvc::geometry result =
      cvc::tetrahedralize2(vol, iso_outer, iso_inner, method, improve, normals, iters);

  cvc::write_geometry(app, result, vm["output"].as<std::string>());
  std::cout << "Wrote layer mesh (" << result.num_points() << " verts) to "
            << vm["output"].as<std::string>() << "\n";
  return 0;
}
#endif // CVC_ENABLE_MESHER

// ---------------------------------------------------------------------------
// cvc cocone: cvc::tight_cocone (cvc/geometry/tight_cocone.h), the VolumeRover TightCocone port
// ---------------------------------------------------------------------------

// The legacy TightCocone tool's flags (its main.cpp), rewritten to this command's: -r (--robust),
// -bbr r (--big-ball-ratio r^2), -thif / -thff degrees (--theta-if / --theta-ff in radians). -medr
// and -medth set the legacy tool's medial axis, which the surface does not use; they are accepted
// and ignored.
static std::vector<std::string> cocone_legacy_flags(int argc, char **argv,
                                                    std::vector<std::string> &notes) {
  std::vector<std::string> out;
  const double deg = 3.14159265358979323846 / 180.0;
  auto value = [&](int &i, const std::string &flag) -> std::string {
    if (i + 1 >= argc)
      throw std::runtime_error("cvc cocone: " + flag + " needs a value");
    return argv[++i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "-r") {
      out.push_back("--robust");
    } else if (a == "-bbr") {
      const double r = std::stod(value(i, a));
      out.push_back("--big-ball-ratio=" + boost::lexical_cast<std::string>(r * r));
    } else if (a == "-thif" || a == "-thff") {
      const double d = std::stod(value(i, a));
      out.push_back(std::string(a == "-thif" ? "--theta-if=" : "--theta-ff=") +
                    boost::lexical_cast<std::string>(d * deg));
    } else if (a == "-medr" || a == "-medth") {
      value(i, a);
      notes.push_back(a + " is accepted and ignored: the surface has no medial axis");
    } else {
      out.push_back(a);
    }
  }
  return out;
}

static int cmd_cocone(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc cocone - a watertight surface through a point cloud or a mesh's vertices (Tight "
      "Cocone; the VolumeRover TightCocone port)\n\n"
      "Writes the surface's triangles, facing out, over the input points they use. --robust "
      "first leaves out the points off a smooth surface (Robust Cocone), for a noisy sample. The "
      "legacy flags -r -bbr -thif -thff (and the ignored -medr -medth) are accepted.\n\n"
      "Example:\n"
      "  cvc cocone scan.off -o surface.off --robust\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (only its points are read)")(
      "output,o", po::value<std::string>()->required(),
      "output geometry for the surface")("seconds", po::value<double>()->default_value(0.0),
                                         "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::tight_cocone_params>(desc);

  std::vector<std::string> notes;
  const std::vector<std::string> args = cocone_legacy_flags(argc, argv, notes);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  for (const std::string &n : notes)
    std::cerr << "cvc cocone: " << n << "\n";
  const cvc::param_result<cvc::tight_cocone_params> pr =
      cvc::params_from_options<cvc::tight_cocone_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc cocone: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc cocone: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::tight_cocone_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc cocone: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::tight_cocone_result r = stepper.take();
  cvc::write_geometry(app, r.surface, output);
  for (const std::string &w : r.warnings)
    std::cerr << "cvc cocone: warning: " << w << "\n";
  std::cout << "Wrote " << r.surface.num_tris() << " triangles over " << r.surface.num_points()
            << " of " << r.points << " points to " << output << " (" << r.inside_cells << " of "
            << r.cells << " Delaunay cells inside)\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc hls: cvc::hls_surface (cvc/volume/hls_surface.h), the HLevelSet port
// ---------------------------------------------------------------------------

// VolumeRover2's HLS Surface had a dialog, TexMol's T2 a menu item and MMHLS a command line of its
// own (its multi-domain scheme, here --scheme multi_domain), so there are no legacy flags to take.
// A molecule's file, read with the read flags (defined with the molecule commands below).
static cvc::mol::molecule read_molecule_arg(cvc::app &app, const po::variables_map &vm,
                                            const char *cmd);

static int cmd_hls(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc hls - a higher-order level set's field through a point cloud or a molecule's atoms "
      "(cvc::hls_surface; the HLevelSet port, VolumeRover2's Tools > HLS Surface and TexMol's "
      "T2)\n\n"
      "Writes the level-set function as a volume, larger outside; its isosurface at the printed "
      "isovalue is the surface (cvc iso OUTPUT surface.off --isovalue X draws it). Points: the "
      "Xu-Li method, --edge-length their spacing; atoms: each atom's Gaussian at its radius, "
      "TexMol's SES, --dim the grid's size. --source auto reads a molecule file (PDB, PQR, XYZR) "
      "as atoms and anything else, a .pts included, as points.\n\n"
      "Examples:\n"
      "  cvc hls scan.off scan_hls.rawiv --iterations 2 --edge-length 0.8 --max-dim 64\n"
      "  cvc hls 1grl.pdb 1grl_hls.rawiv --dim 64 --iterations 2\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (its points) or molecule (its atoms)")(
      "output,o", po::value<std::string>()->required(),
      "output volume")("source", po::value<std::string>()->default_value("auto"),
                       "auto, points or atoms: how the input is read")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::hls_surface_params>(desc);
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::hls_surface_params> pr =
      cvc::params_from_options<cvc::hls_surface_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc hls: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  std::string source = vm["source"].as<std::string>();
  if (source == "auto") {
    std::string ext = std::filesystem::path(input).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    const std::vector<std::string> mol_exts = cvc::mol::molecule_read_extensions(app);
    const bool molecule =
        ext != ".pts" && std::find(mol_exts.begin(), mol_exts.end(), ext) != mol_exts.end();
    source = molecule ? "atoms" : "points";
  }
  if (source != "points" && source != "atoms")
    throw std::runtime_error("cvc hls: --source is auto, points or atoms, not '" + source + "'");

  // The stepper, so a long run can report its progress.
  std::unique_ptr<cvc::hls_surface_stepper> stepper;
  if (source == "atoms") {
    stepper = std::make_unique<cvc::hls_surface_stepper>(app, read_molecule_arg(app, vm, "hls"),
                                                         pr.value);
  } else {
    cvc::geometry in(app, input);
    if (in.num_points() == 0)
      throw std::runtime_error("cvc hls: " + input + " has no points");
    stepper = std::make_unique<cvc::hls_surface_stepper>(app, in, pr.value);
  }
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper->step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc hls: " << stepper->status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  cvc::hls_surface_result r = stepper->take();
  r.field.write(output);
  std::cout << "Wrote a " << r.field.XDim() << "x" << r.field.YDim() << "x" << r.field.ZDim()
            << " level-set field of " << r.inputs << " " << cvc::to_string(r.source) << " ("
            << r.iterations << " iterations) to " << output << "; its surface is at isovalue "
            << std::setprecision(9) << r.isovalue << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc pockets: cvc::pocket_tunnel (cvc/geometry/pocket_tunnel.h), the PocketTunnel port
// ---------------------------------------------------------------------------

// The path beside `output` with `suffix` before its extension: out.rawc -> out_sheets.rawc.
static std::string beside_output(const std::string &output, const std::string &suffix) {
  const std::size_t dot = output.find_last_of('.');
  const std::size_t sep = output.find_last_of("/\\");
  const bool has_ext = dot != std::string::npos && (sep == std::string::npos || dot > sep);
  return has_ext ? output.substr(0, dot) + suffix + output.substr(dot) : output + suffix;
}

// The legacy library had no command line (PocketTunnel's main.cpp was never built), so there are
// no legacy flags to take.
static int cmd_pockets(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc pockets - the pockets, tunnels and voids of a surface (the VolumeRover and TexMol "
      "PocketTunnel port)\n\n"
      "Reads the input's points (a molecule's surface, or any closed mesh's vertices) and writes "
      "the boundary facets of the largest features to the output over every input point, "
      "coloured as the legacy library coloured them: a tunnel's facets on the surface yellow and "
      "its mouths red, a pocket's green and its mouth purple, a void's purple and blue (.rawc "
      "keeps the colours). Prints every feature, the largest first: its kind (a void has no "
      "mouth, a pocket one, a tunnel more), mouths, volume, cells and rank among those shown; "
      "--features writes the same lines to a file.\n\n"
      "Example:\n"
      "  cvc pockets surface.off -o pockets.rawc --pockets 5 --tunnels 2\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (only its points are read)")(
      "output,o", po::value<std::string>()->required(), "output geometry for the features' facets")(
      "features", po::value<std::string>(), "a text file listing every feature, a line each")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::pocket_tunnel_params>(desc);

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::pocket_tunnel_params> pr =
      cvc::params_from_options<cvc::pocket_tunnel_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc pockets: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc pockets: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::pocket_tunnel_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc pockets: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::pocket_tunnels r = stepper.take();
  cvc::write_geometry(app, r.surface, output);

  std::ostringstream list;
  list.precision(10);
  for (std::size_t k = 0; k < r.features.size(); ++k) {
    const cvc::pocket_feature &f = r.features[k];
    list << k << " " << cvc::to_string(f.kind) << " mouths " << f.mouths << " volume " << f.volume
         << " cells " << f.cells << " maxima " << f.maxima << " shown " << f.shown << "\n";
  }
  if (vm.count("features")) {
    const std::string path = vm["features"].as<std::string>();
    std::ofstream f(path);
    if (!f)
      throw std::runtime_error("cvc pockets: cannot write " + path);
    f << "# cvc pockets " << input << ": index kind mouths volume cells maxima shown\n"
      << list.str();
  }
  for (const std::string &w : r.warnings)
    std::cerr << "cvc pockets: warning: " << w << "\n";
  std::cout << list.str();
  int shown = 0;
  for (const cvc::pocket_feature &f : r.features)
    shown += f.shown >= 0;
  std::cout << "Wrote " << shown << " of " << r.features.size() << " features (" << r.tunnels
            << " tunnels, " << r.pockets << " pockets, " << r.voids << " voids; "
            << r.surface.num_tris() << " triangles) over " << r.points << " points to " << output
            << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc curate: cvc::surface_curation (cvc/geometry/surface_curation.h), the Curation port
// ---------------------------------------------------------------------------

// The legacy library's main() was compiled out (#if 0 in src/Curation/main.cpp), so there are no
// legacy flags to take.
static int cmd_curate(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc curate - a surface with all but its largest pockets and tunnels filled (the "
      "VolumeRover Curation port)\n\n"
      "Reads the input's points (a closed mesh's vertices), finds the pockets, tunnels and voids "
      "outside its Tight Cocone surface, fills every one but the largest --pockets pockets and "
      "--tunnels tunnels and voids, and writes the curated surface, facing out, over the input "
      "points it uses. Two neighbouring clusters merge into one feature when each maximum's "
      "squared radius over the squared circumradius of the facet between them is below "
      "--merge-ratio. Prints every feature, the largest first: its kind (a void has no mouth, a "
      "pocket one, a tunnel more), mouths, volume, cells, and whether it was kept or filled; "
      "--features writes the same lines to a file.\n\n"
      "Example:\n"
      "  cvc curate surface.off -o curated.off --pockets 1 --tunnels 0\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (only its points are read)")(
      "output,o", po::value<std::string>()->required(), "output geometry for the curated surface")(
      "features", po::value<std::string>(), "a text file listing every feature, a line each")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::surface_curation_params>(desc);

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::surface_curation_params> pr =
      cvc::params_from_options<cvc::surface_curation_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc curate: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc curate: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::surface_curation_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc curate: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::surface_curation_result r = stepper.take();
  cvc::write_geometry(app, r.surface, output);

  std::ostringstream list;
  list.precision(10);
  for (std::size_t k = 0; k < r.features.size(); ++k) {
    const cvc::curation_feature &f = r.features[k];
    list << k << " " << cvc::to_string(f.kind) << " mouths " << f.mouths << " volume " << f.volume
         << " cells " << f.cells << " maxima " << f.maxima << (f.kept ? " kept" : " filled")
         << "\n";
  }
  if (vm.count("features")) {
    const std::string path = vm["features"].as<std::string>();
    std::ofstream f(path);
    if (!f)
      throw std::runtime_error("cvc curate: cannot write " + path);
    f << "# cvc curate " << input << ": index kind mouths volume cells maxima kept|filled\n"
      << list.str();
  }
  for (const std::string &w : r.warnings)
    std::cerr << "cvc curate: warning: " << w << "\n";
  std::cout << list.str();
  std::cout << "Filled " << r.filled << " of " << r.features.size() << " features (" << r.tunnels
            << " tunnels, " << r.pockets << " pockets, " << r.voids << " voids; " << r.filled_cells
            << " cells); wrote " << r.surface.num_tris() << " triangles over "
            << r.surface.num_points() << " of " << r.points << " points to " << output << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc supersecondary: cvc::super_secondary_structures (cvc/geometry/super_secondary.h), the
// SuperSecondaryStructures port
// ---------------------------------------------------------------------------

// The legacy flags of SuperSecondaryStructures' command line (its main(), commented out in
// supersecondary_structures.cpp): -rc (Robust Cocone), -thif and -thff (degrees), -mr (the merge
// ratio, which the library squares, as the port does), -opc (the segments written), and -L (a
// longer banner: accepted and ignored). The rest passes through.
static std::vector<std::string> supersecondary_legacy_flags(int argc, char **argv,
                                                            std::vector<std::string> &notes) {
  std::vector<std::string> out;
  const double deg = 3.14159265358979323846 / 180.0;
  auto value = [&](int &i, const std::string &flag) -> std::string {
    if (i + 1 >= argc)
      throw std::runtime_error("cvc supersecondary: " + flag + " needs a value");
    return argv[++i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "-rc") {
      out.push_back("--robust");
    } else if (a == "-thif" || a == "-thff") {
      const double d = std::stod(value(i, a));
      out.push_back(std::string(a == "-thif" ? "--theta-if=" : "--theta-ff=") +
                    boost::lexical_cast<std::string>(d * deg));
    } else if (a == "-mr") {
      out.push_back("--merge-ratio=" + value(i, a));
    } else if (a == "-opc") {
      out.push_back("--segments=" + value(i, a));
    } else if (a == "-L") {
      notes.push_back("-L is accepted and ignored: there is no banner");
    } else {
      out.push_back(a);
    }
  }
  return out;
}

static int cmd_supersecondary(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc supersecondary - a shape's inside split into segments (super-secondary structures; the "
      "VolumeRover SuperSecondaryStructures port)\n\n"
      "Reads the input's points (a molecule's surface, or any closed mesh's vertices), runs Tight "
      "Cocone through them, and splits the inside into the stable manifolds of the distance "
      "function's maxima, merging two neighbours when each maximum's radius over the circumradius "
      "of the facet between them is below --merge-ratio. Writes the largest --segments segments to "
      "the output in one geometry, each in its own colour (.rawc keeps the colours), and with "
      "--each, each to a file of its own beside the output (out_00.rawc, ...); --surface writes "
      "Tight Cocone's watertight surface. Prints every segment, the largest first: its volume, "
      "cells and maxima; --features writes the same lines to a file. The legacy flags -rc -thif "
      "-thff -mr -opc (and the ignored -L) are accepted.\n\n"
      "Example:\n"
      "  cvc supersecondary surface.off -o segments.rawc --segments 5 --each\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input geometry (only its points are read)")(
      "output,o", po::value<std::string>()->required(),
      "output geometry for the segments, each in its colour")(
      "each", "also write each segment beside the output, out_NN.<ext>")(
      "surface", po::value<std::string>(), "an output geometry for the watertight surface")(
      "features", po::value<std::string>(), "a text file listing every segment, a line each")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::super_secondary_params>(desc);

  std::vector<std::string> notes;
  const std::vector<std::string> args = supersecondary_legacy_flags(argc, argv, notes);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  for (const std::string &n : notes)
    std::cerr << "cvc supersecondary: " << n << "\n";
  const cvc::param_result<cvc::super_secondary_params> pr =
      cvc::params_from_options<cvc::super_secondary_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc supersecondary: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc supersecondary: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::super_secondary_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc supersecondary: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::super_secondary_result r = stepper.take();
  // The segments in one geometry, each in its colour (as super-secondary.compute's "all").
  cvc::geometry all;
  for (const cvc::geometry &g : r.segments) {
    const auto base = cvc::geometry::index_t(all.points().size());
    all.points().insert(all.points().end(), g.const_points().begin(), g.const_points().end());
    all.colors().insert(all.colors().end(), g.const_colors().begin(), g.const_colors().end());
    for (const cvc::geometry::tri_t &t : g.const_tris())
      all.tris().push_back(cvc::geometry::tri_t{{t[0] + base, t[1] + base, t[2] + base}});
  }
  cvc::write_geometry(app, all, output);
  if (vm.count("each"))
    for (std::size_t k = 0; k < r.segments.size(); ++k) {
      char suffix[16];
      std::snprintf(suffix, sizeof suffix, "_%02zu", k);
      cvc::write_geometry(app, r.segments[k], beside_output(output, suffix));
    }
  if (vm.count("surface"))
    cvc::write_geometry(app, r.surface, vm["surface"].as<std::string>());

  std::ostringstream list;
  list.precision(10);
  for (std::size_t k = 0; k < r.features.size(); ++k) {
    const cvc::super_secondary_segment &f = r.features[k];
    list << k << " volume " << f.volume << " cells " << f.cells << " maxima " << f.maxima
         << " shown " << f.shown << "\n";
  }
  if (vm.count("features")) {
    const std::string path = vm["features"].as<std::string>();
    std::ofstream f(path);
    if (!f)
      throw std::runtime_error("cvc supersecondary: cannot write " + path);
    f << "# cvc supersecondary " << input << ": index volume cells maxima shown\n" << list.str();
  }
  for (const std::string &w : r.warnings)
    std::cerr << "cvc supersecondary: warning: " << w << "\n";
  std::cout << list.str();
  std::cout << "Wrote " << r.segments.size() << " of " << r.features.size() << " segments ("
            << all.num_tris() << " triangles) from " << r.points << " points to " << output << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc secondary: cvc::find_secondary_structures (cvc/geometry/secondary_structures.h), the
// SecondaryStructures port
// ---------------------------------------------------------------------------

// The legacy library's argument parser (skel.cpp, compute_secondary_structures) read a fixed argv,
// so no command line ever reached it; its flags are accepted here, rewritten to this command's:
// -medr r (--medial-ratio r^2), -medth degrees (--medial-theta in radians), -hc n (--helix-count),
// -bc n (--sheet-count). -r, -bbr, -thif and -thff set its Robust Cocone, which the port leaves
// out (its filtered points never reached the second triangulation); they are accepted and ignored.
static std::vector<std::string> secondary_legacy_flags(int argc, char **argv,
                                                       std::vector<std::string> &notes) {
  std::vector<std::string> out;
  const double deg = 3.14159265358979323846 / 180.0;
  auto value = [&](int &i, const std::string &flag) -> std::string {
    if (i + 1 >= argc)
      throw std::runtime_error("cvc secondary: " + flag + " needs a value");
    return argv[++i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "-medr") {
      const double r = std::stod(value(i, a));
      out.push_back("--medial-ratio=" + boost::lexical_cast<std::string>(r * r));
    } else if (a == "-medth") {
      out.push_back("--medial-theta=" +
                    boost::lexical_cast<std::string>(std::stod(value(i, a)) * deg));
    } else if (a == "-hc") {
      out.push_back("--helix-count=" + value(i, a));
    } else if (a == "-bc") {
      out.push_back("--sheet-count=" + value(i, a));
    } else if (a == "-r") {
      notes.push_back(a + " is accepted and ignored: the port has no Robust Cocone");
    } else if (a == "-bbr" || a == "-thif" || a == "-thff") {
      value(i, a);
      notes.push_back(a + " is accepted and ignored: the port has no Robust Cocone");
    } else {
      out.push_back(a);
    }
  }
  return out;
}

static int cmd_secondary(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc secondary - a protein's helices and sheets from its density map's isosurface, "
      "through the surface's medial axis (the VolumeRover and TexMol SecondaryStructures port)\n\n"
      "Reads the vertices the input's triangles and quads use (all of its points when it has "
      "neither): an isosurface of the map (cvc iso), in its units, Å for a molecule. Writes the "
      "helices' cylinders (triangles, magenta) to the output, the sheets' polygons (a colour per "
      "sheet) beside it as <stem>_sheets<ext> unless --sheets says where, and with --skeleton the "
      "skeleton graph's edges (lines); .rawc keeps the colours. Prints each helix's axis and "
      "length and each sheet's area. The legacy flags -medr -medth -hc -bc (and the ignored -r "
      "-bbr -thif -thff) are accepted.\n\n"
      "Example:\n"
      "  cvc iso map.rawiv -v 12 -o surface.off\n"
      "  cvc secondary surface.off -o helices.rawc --helix-count 10\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input surface")(
      "output,o", po::value<std::string>()->required(), "output geometry for the helices")(
      "sheets", po::value<std::string>(), "output geometry for the sheets")(
      "skeleton", po::value<std::string>(), "output geometry for the skeleton graph's edges")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::secondary_params>(desc);

  std::vector<std::string> notes;
  const std::vector<std::string> args = secondary_legacy_flags(argc, argv, notes);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  for (const std::string &n : notes)
    std::cerr << "cvc secondary: " << n << "\n";
  const cvc::param_result<cvc::secondary_params> pr =
      cvc::params_from_options<cvc::secondary_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc secondary: " + pr.message());

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::geometry in(app, input);
  if (in.num_points() == 0)
    throw std::runtime_error("cvc secondary: " + input + " has no points");

  // The stepper, so a long run can report its progress.
  cvc::secondary_stepper stepper(app, in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc secondary: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const cvc::secondary_structures s = stepper.take();
  const std::string sheets =
      vm.count("sheets") ? vm["sheets"].as<std::string>() : beside_output(output, "_sheets");
  cvc::write_geometry(app, s.helix_geometry, output);
  cvc::write_geometry(app, s.sheet_geometry, sheets);
  if (vm.count("skeleton"))
    cvc::write_geometry(app, s.skeleton_geometry, vm["skeleton"].as<std::string>());
  for (const std::string &w : s.warnings)
    std::cerr << "cvc secondary: warning: " << w << "\n";
  std::ostringstream o;
  o.precision(6);
  for (std::size_t k = 0; k < s.helices.size(); ++k) {
    const cvc::secondary_helix &h = s.helices[k];
    o << "helix " << k << " length " << h.length << " from " << h.start[0] << " " << h.start[1]
      << " " << h.start[2] << " to " << h.end[0] << " " << h.end[1] << " " << h.end[2] << "\n";
  }
  for (std::size_t k = 0; k < s.sheets.size(); ++k)
    o << "sheet " << k << " area " << s.sheets[k].area << " polygons " << s.sheets[k].polygons
      << "\n";
  std::cout << o.str() << "Wrote " << s.helices.size() << " helices (of " << s.helix_candidates
            << " candidates) to " << output << " and " << s.sheets.size() << " sheets (of "
            << s.sheet_candidates << ") to " << sheets << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc tile: cvc::tile_contours (cvc/geometry/tiler.h), the VolumeRover ContourTiler port
// ---------------------------------------------------------------------------

// A component name as a regular expression matching exactly it, quoted for a list flag's value.
static std::string tile_name_item(const std::string &name) {
  std::string re;
  for (char ch : name) {
    if (std::strchr("\\^$.|?*+()[]{}", ch))
      re += '\\';
    re += ch;
  }
  std::string quoted = "\"";
  for (char ch : re) {
    if (ch == '\\' || ch == '"')
      quoted += '\\';
    quoted += ch;
  }
  return quoted + "\"";
}

// The legacy contour_tiler's flags (its cl_options.cpp), rewritten to this command's:
//   -C/--curationdelta d, -e/--collinearepsilon e, -r/--removeintersections and
//   -v/--correspondoverlap a are the tiling parameters; -c/--componentname and
//   -x/--componentskip (each repeatable, an exact name) become --include and --exclude;
//   -s/--slices first last is --z-first and --z-last; -z/--zscale s is --z-spacing (the slice
//   spacing); --color r g b (0-255) is --color; -d/--outdir, -b/--basename and -n/--indir keep
//   their meaning; -o raw is --extension rawc; --printcomponents is --print-components.
// Accepted and ignored, with a note: -f (the reader goes by the input's extension), -m (the
// legacy read it only for its .dat inputs), -F (the legacy never read it), -S -1, and the debug
// outputs -i -p -R (each with a value) and -B -T -O -P -V -U. Refused: -o gnuplot, -I and any
// other -S, which the port does not do.
static std::vector<std::string> tile_legacy_flags(int argc, char **argv,
                                                  std::vector<std::string> &notes) {
  std::vector<std::string> out, include, exclude;
  auto value = [&](int &i, const std::string &flag) -> std::string {
    if (i + 1 >= argc)
      throw std::runtime_error("cvc tile: " + flag + " needs a value");
    return argv[++i];
  };
  auto is = [](const std::string &a, const char *s, const char *l) { return a == s || a == l; };
  // argv[0] is the command, as command_line_parser(argc, argv) skips it.
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (is(a, "-C", "--curationdelta")) {
      out.push_back("--curation-delta=" + value(i, a));
    } else if (is(a, "-e", "--collinearepsilon")) {
      out.push_back("--collinear-epsilon=" + value(i, a));
    } else if (is(a, "-r", "--removeintersections")) {
      out.push_back("--remove-intersections");
    } else if (is(a, "-v", "--correspondoverlap")) {
      out.push_back("--correspondence-overlap=" + value(i, a));
    } else if (is(a, "-c", "--componentname")) {
      include.push_back(tile_name_item(value(i, a)));
    } else if (is(a, "-x", "--componentskip")) {
      exclude.push_back(tile_name_item(value(i, a)));
    } else if (is(a, "-s", "--slices")) {
      out.push_back("--z-first=" + value(i, a));
      out.push_back("--z-last=" + value(i, a));
    } else if (is(a, "-z", "--zscale")) {
      out.push_back("--z-spacing=" + value(i, a));
    } else if (a == "--color") {
      std::string c = "--color=[";
      for (int k = 0; k < 3; ++k)
        c += (k ? ", " : "") + boost::lexical_cast<std::string>(std::stod(value(i, a)) / 255.0);
      out.push_back(c + "]");
    } else if (is(a, "-d", "--outdir")) {
      out.push_back("--outdir=" + value(i, a));
    } else if (is(a, "-b", "--basename")) {
      out.push_back("--basename=" + value(i, a));
    } else if (is(a, "-n", "--indir")) {
      out.push_back("--indir=" + value(i, a));
    } else if (is(a, "-o", "--outformat")) {
      const std::string f = value(i, a);
      if (f != "raw")
        throw std::runtime_error("cvc tile: " + a + " " + f +
                                 " is not supported: the surfaces are geometry files "
                                 "(--extension rawc, off, ply, ...)");
      out.push_back("--extension=rawc");
    } else if (a == "--printcomponents") {
      out.push_back("--print-components");
    } else if (is(a, "-f", "--format")) {
      value(i, a);
      notes.push_back(a + " is accepted and ignored: the input's extension picks its reader");
    } else if (is(a, "-m", "--multi") || is(a, "-F", "--nointerpur")) {
      notes.push_back(a + " is accepted and ignored, as the legacy tool ignored it for a series");
    } else if (is(a, "-S", "--smoothingfactor")) {
      const std::string s = value(i, a);
      if (std::stod(s) != -1)
        throw std::runtime_error("cvc tile: " + a + " " + s +
                                 " is not supported: the port does not smooth contours");
    } else if (is(a, "-I", "--2dintremove")) {
      throw std::runtime_error("cvc tile: " + a +
                               " (2D intersection removal only) is not supported");
    } else if (is(a, "-i", "--intformat") || is(a, "-p", "--phaseformat") ||
               is(a, "-R", "--defaultprecision")) {
      value(i, a);
      notes.push_back(a + " (debug output) is accepted and ignored");
    } else if (is(a, "-B", "--outputbottom") || is(a, "-T", "--outputtop") ||
               is(a, "-O", "--outputotv") || is(a, "-P", "--outputotvpairs") ||
               is(a, "-V", "--outputvertexlabels") || is(a, "-U", "--outputuntiledregions")) {
      notes.push_back(a + " (debug output) is accepted and ignored");
    } else {
      out.push_back(a);
    }
  }
  auto list = [](const std::vector<std::string> &items) {
    std::string s = "[";
    for (std::size_t k = 0; k < items.size(); ++k)
      s += (k ? ", " : "") + items[k];
    return s + "]";
  };
  if (!include.empty())
    out.push_back("--include=" + list(include));
  if (!exclude.empty())
    out.push_back("--exclude=" + list(exclude));
  return out;
}

// ── Molecules (cvc::mol; the TexMol ports) ──────────────────────────────────────────────────────

// A molecule's file, read with the read flags (cvc::molecule_read_params' table).
static cvc::mol::molecule read_molecule_arg(cvc::app &app, const po::variables_map &vm,
                                            const char *cmd) {
  const cvc::param_result<cvc::mol::molecule_read_params> pr =
      cvc::params_from_options<cvc::mol::molecule_read_params>(vm);
  if (!pr.ok())
    throw std::runtime_error(std::string("cvc ") + cmd + ": " + pr.message());
  return cvc::mol::read_molecule(app, vm["input"].as<std::string>(), pr.value);
}

static std::string degrees(double radians) {
  if (std::isnan(radians))
    return "-";
  std::ostringstream s;
  s << std::fixed << std::setprecision(1) << radians * 180.0 / 3.14159265358979323846;
  return s.str();
}

static int cmd_mol_info(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-info - what a molecule file holds (PDB, mmCIF, PQR, XYZR, PTS)\n\n"
      "Prints the entry, its atoms, models, chains, residues and secondary structures, and its "
      "bounds. --tree prints TexMol's PDBParser group tree (cvc::mol::build_group_tree); "
      "--torsions each residue's torsion angles in degrees (cvc::mol::torsions).\n\n"
      "Example:\n"
      "  cvc mol-info 1grl.pdb --torsions\n"
      "  cvc mol-info 9dyz.cif\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "tree", po::bool_switch(), "print the group tree")("torsions", po::bool_switch(),
                                                         "print each residue's torsion angles");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-info");
  std::size_t residues = 0, hetero = 0, helices = 0, sheets = 0, turns = 0;
  const cvc::mol::atom *last = nullptr;
  for (const cvc::mol::atom &a : m.atoms) {
    if (!last || last->model != a.model || last->chain != a.chain ||
        last->residue_seq != a.residue_seq || last->insertion != a.insertion)
      ++residues;
    last = &a;
    hetero += a.hetero ? 1 : 0;
  }
  for (const cvc::mol::secondary_structure &s : m.structures) {
    helices += s.type == cvc::mol::secondary_structure::kind::helix ? 1 : 0;
    sheets += s.type == cvc::mol::secondary_structure::kind::sheet ? 1 : 0;
    turns += s.type == cvc::mol::secondary_structure::kind::turn ? 1 : 0;
  }
  // Each chain once, in file order, by its whole name (mmCIF's can be longer than one character).
  std::string chains;
  for (const std::string &c : cvc::mol::chain_ids(m))
    chains += (chains.empty() ? "" : " ") + cvc::mol::chain_label(c);
  const std::array<double, 6> b = m.bounds();
  std::cout << "entry:      " << (m.id.empty() ? "-" : m.id) << "\n";
  if (!m.title.empty())
    std::cout << "title:      " << m.title << "\n";
  std::cout << "atoms:      " << m.atoms.size() << " (" << hetero << " hetero)\n"
            << "models:     " << m.models << "\n"
            << "chains:     " << chains << "\n"
            << "residues:   " << residues << "\n"
            << "structures: " << helices << " helices, " << sheets << " sheet strands, " << turns
            << " turns\n"
            << "bounds:     " << b[0] << " " << b[1] << " " << b[2] << " - " << b[3] << " " << b[4]
            << " " << b[5] << "\n";
  if (vm["tree"].as<bool>())
    std::cout << cvc::mol::describe(cvc::mol::build_group_tree(m));
  if (vm["torsions"].as<bool>()) {
    std::cout << "chain seq residue kind phi psi omega\n";
    for (const cvc::mol::residue_torsions &r : cvc::mol::torsions(m)) {
      const char *kind = r.type == cvc::mol::residue_torsions::kind::amino_acid   ? "amino_acid"
                         : r.type == cvc::mol::residue_torsions::kind::nucleotide ? "nucleotide"
                                                                                  : "other";
      std::cout << cvc::mol::chain_label(r.chain) << " " << r.residue_seq
                << (r.insertion == ' ' ? std::string() : std::string(1, r.insertion)) << " "
                << (r.residue.empty() ? "-" : r.residue) << " " << kind << " ";
      if (r.type == cvc::mol::residue_torsions::kind::nucleotide)
        std::cout << "alpha " << degrees(r.alpha) << " beta " << degrees(r.beta) << " gamma "
                  << degrees(r.gamma) << " delta " << degrees(r.delta) << " epsilon "
                  << degrees(r.epsilon) << " zeta " << degrees(r.zeta) << " chi " << degrees(r.chi)
                  << "\n";
      else
        std::cout << degrees(r.phi) << " " << degrees(r.psi) << " " << degrees(r.omega) << "\n";
    }
  }
  return 0;
}

static int cmd_mol_convert(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-convert - write a molecule in another format (PDB, PQR, XYZR, PTS), by the "
      "output's extension; it reads mmCIF too\n\n"
      "The read flags choose what is read (a model, hetero atoms, water, hydrogens) and the "
      "radii a PDB file lacks (from TexMol's residue-atom table).\n\n"
      "Example:\n"
      "  cvc mol-convert 1grl.pdb 1grl.xyzr --hydrogens 0\n"
      "  cvc mol-convert 9dyz.cif 9dyz.pdb\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "output,o", po::value<std::string>()->required(), "output molecule");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-convert");
  const std::string out = vm["output"].as<std::string>();
  cvc::mol::write_molecule(app, m, out);
  std::cout << "Wrote " << m.atoms.size() << " atoms to " << out << "\n";
  return 0;
}

static int cmd_mol_view(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-view - a molecule's view as a mesh (cvc::mol::build_view): its spheres "
      "(tessellated), bond cylinders and cartoon, merged into one geometry with per-vertex "
      "colours\n\n"
      "The view flags are the molecule node's parameters (cvc::mol::view_params): --style "
      "ball_and_stick | spacefill | sticks | cartoon, --color-by element | chain | residue | "
      "b_factor | structure, and the sizes.\n\n"
      "Example:\n"
      "  cvc mol-view 1grl.pdb 1grl_cartoon.rawc --style cartoon --color-by structure\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule (read whole)")(
      "output,o", po::value<std::string>()->required(), "output geometry");
  cvc::add_param_options<cvc::mol::view_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  cvc::param_result<cvc::mol::view_params> pr = cvc::params_from_options<cvc::mol::view_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc mol-view: " + pr.message());
  pr.value.sphere_mesh = true; // a file has no impostors
  const cvc::mol::molecule m = cvc::mol::read_molecule(app, vm["input"].as<std::string>());
  const cvc::mol::molecule_view v = cvc::mol::build_view(app, m, pr.value);
  cvc::geometry g(app);
  for (const cvc::geometry *part : {&v.spheres, &v.sticks, &v.cartoon})
    if (part->num_points() > 0)
      g.merge(*part);
  if (g.num_tris() == 0)
    throw std::runtime_error("cvc mol-view: the view draws nothing (" +
                             std::to_string(v.atoms_drawn) + " atoms drawn)");
  const std::string out = vm["output"].as<std::string>();
  cvc::write_geometry(app, g, out);
  std::cout << "Wrote " << g.num_tris() << " triangles (" << v.atoms_drawn << " atoms, "
            << v.bonds.size() << " bonds, " << v.residues << " residues) to " << out << "\n";
  return 0;
}

static int cmd_mol_blur(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-blur - a molecule's density as a volume (cvc::mol::blur, TexMol's GOABlur)\n\n"
      "Each atom adds w exp(B (r^2/R^2 - 1)); --blobbiness is B (negative; nearer 0 blurs more), "
      "--resolution the grid's spacing in Å, and --function what w is: 1 (electron_density), "
      "the residue-atom table's atom_hydrophobicity or residue_hydrophobicity, or the atom's "
      "charge. --color-by colours the grid by the atom giving each point the most and writes "
      "four variables, red, green, blue and the density (a .rawv, as TexMol's coloured maps).\n\n"
      "Examples:\n"
      "  cvc mol-blur 1grl.pdb 1grl.rawiv --resolution 2 --blobbiness -0.5\n"
      "  cvc mol-blur 1abc.pqr charge.rawiv --function charge\n"
      "  cvc mol-blur 1grl.pdb 1grl.rawv --color-by chain\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "output,o", po::value<std::string>()->required(), "output volume");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::blur_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::blur_params> pb =
      cvc::params_from_options<cvc::mol::blur_params>(vm);
  if (!pb.ok())
    throw std::runtime_error("cvc mol-blur: " + pb.message());
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-blur");
  const std::string out = vm["output"].as<std::string>();
  if (!pb.value.color_by.empty()) {
    cvc::mol::colored_density d = cvc::mol::blur_with_colors(app, m, pb.value);
    cvc::writeVolumeFile(app, {d.colors.red, d.colors.green, d.colors.blue, d.density}, out);
    std::cout << "Wrote a " << d.density.XDim() << "x" << d.density.YDim() << "x"
              << d.density.ZDim() << " density of " << m.atoms.size() << " atoms, coloured by "
              << pb.value.color_by << ", to " << out << "\n";
    return 0;
  }
  cvc::volume v = cvc::mol::blur(app, m, pb.value);
  v.write(out);
  std::cout << "Wrote a " << v.XDim() << "x" << v.YDim() << "x" << v.ZDim() << " density of "
            << m.atoms.size() << " atoms to " << out << "\n";
  return 0;
}

static int cmd_mol_ses(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-ses - a molecule's solvent-excluded surface as a distance field (cvc::mol::ses, "
      "TexMol's SkinRegion2)\n\n"
      "Each grid point holds -probe outside the solvent-accessible surface, 10 probe radii "
      "inside an atom, and between, its distance to that surface: the isosurface at "
      "--probe-radius is the SES. --color-by writes four variables, red, green, blue and the "
      "field.\n\n"
      "Examples:\n"
      "  cvc mol-ses 1grl.pdb 1grl_ses.rawiv --dims 96,96,96\n"
      "  cvc mol-ses 1grl.pdb 1grl_ses.rawv --color-by chain\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "output,o", po::value<std::string>()->required(), "output volume");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::ses_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::ses_params> ps =
      cvc::params_from_options<cvc::mol::ses_params>(vm);
  if (!ps.ok())
    throw std::runtime_error("cvc mol-ses: " + ps.message());
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-ses");
  const std::string out = vm["output"].as<std::string>();
  cvc::mol::ses_stepper s(app, m, ps.value);
  s.step(0);
  cvc::volume field = s.take();
  if (!ps.value.color_by.empty()) {
    cvc::mol::blur_colors c = s.take_colors();
    cvc::writeVolumeFile(app, {c.red, c.green, c.blue, field}, out);
  } else {
    field.write(out);
  }
  std::cout << "Wrote a " << field.XDim() << "x" << field.YDim() << "x" << field.ZDim()
            << " SES field of " << m.atoms.size() << " atoms (probe " << ps.value.probe_radius
            << " A) to " << out << "\n";
  return 0;
}

static int cmd_mol_surface(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-surface - a molecule's surface, its area and the volume it encloses "
      "(cvc::mol::surface)\n\n"
      "A molecule is surfaced as TexMol did: its SES field (cvc mol-ses's flags) contoured at the "
      "probe radius. Any other input is a field to contour at --isovalue (a cvc mol-blur density's "
      "surface is at 1), its inside where it is at least that. Prints the area (A^2) and the "
      "enclosed volume (A^3), and writes the triangles to the output, if one is given; --mesh "
      "false only measures (a build without isosurfacing can do no more).\n\n"
      "Examples:\n"
      "  cvc mol-surface 1grl.pdb 1grl_ses.rawn --dims 65,65,65\n"
      "  cvc mol-surface 1grl_blur.rawiv 1grl_blur.raw --isovalue 1\n"
      "  cvc mol-surface 1grl.pdb --mesh false\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule, or a field (a volume)")(
      "output,o", po::value<std::string>(), "output geometry (optional)");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::ses_params>(desc);
  cvc::add_param_options<cvc::mol::surface_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::ses_params> ps =
      cvc::params_from_options<cvc::mol::ses_params>(vm);
  if (!ps.ok())
    throw std::runtime_error("cvc mol-surface: " + ps.message());
  cvc::param_result<cvc::mol::surface_params> pu =
      cvc::params_from_options<cvc::mol::surface_params>(vm);
  if (!pu.ok())
    throw std::runtime_error("cvc mol-surface: " + pu.message());
  const std::string in = vm["input"].as<std::string>();
  const bool isovalue_given = vm.count("isovalue") && !vm["isovalue"].defaulted();
  std::string ext = std::filesystem::path(in).extension().string();
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const std::vector<std::string> mol_exts = cvc::mol::molecule_read_extensions(app);
  const bool is_molecule = std::find(mol_exts.begin(), mol_exts.end(), ext) != mol_exts.end();
  std::string what;
  std::optional<cvc::volume> field;
  if (is_molecule) {
    const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-surface");
    field.emplace(cvc::mol::ses(app, m, ps.value));
    if (!isovalue_given)
      pu.value.isovalue = ps.value.probe_radius;
    what = std::to_string(m.atoms.size()) + " atoms' SES";
  } else {
    field.emplace(app, in);
    what = "the field";
  }
  const cvc::mol::molecular_surface s = cvc::mol::surface(*field, pu.value);
  std::cout << "Surface of " << what << " at isovalue " << s.isovalue << ": area " << s.area
            << " A^2, enclosed volume " << s.volume << " A^3";
  if (pu.value.mesh)
    std::cout << ", " << s.mesh.num_tris() << " triangles";
  std::cout << "\n";
  if (vm.count("output")) {
    if (!pu.value.mesh)
      throw std::runtime_error("cvc mol-surface: --mesh false makes no triangles to write");
    const std::string out = vm["output"].as<std::string>();
    cvc::write_geometry(app, s.mesh, out);
    std::cout << "Wrote " << s.mesh.num_tris() << " triangles to " << out << "\n";
  }
  return 0;
}

static int cmd_mol_skin(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-skin - a receptor's skin points from its surface (cvc::mol::skin_points, TexMol's "
      "SkinGenerator)\n\n"
      "Each vertex of the surface, moved along its normal by --probe-radius plus --band-width, "
      "is a skin point unless one already taken lies within --clash-distance. The surface is "
      "--surface (any geometry with normals or faces), else the molecule's SES (cvc mol-ses's "
      "defaults) contoured at its probe radius, which needs a build with isosurfacing. Writes "
      "TexMol's points file (.xyz: the atoms' centres as I lines, then the skin as E lines), "
      "which cvc mol-f2d reads.\n\n"
      "Examples:\n"
      "  cvc mol-skin receptor.pqr receptor.xyz --surface receptor_ses.rawn\n"
      "  cvc mol-skin receptor.pqr receptor.xyz --probe-radius 1.1 --band-width 0.6\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "output,o", po::value<std::string>()->required(), "output points file (.xyz)")(
      "surface,s", po::value<std::string>(), "the surface (a geometry file)");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::skin_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::skin_params> pk =
      cvc::params_from_options<cvc::mol::skin_params>(vm);
  if (!pk.ok())
    throw std::runtime_error("cvc mol-skin: " + pk.message());
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-skin");
  cvc::geometry surface;
  std::string from;
  if (vm.count("surface")) {
    from = vm["surface"].as<std::string>();
    surface = cvc::read_geometry(app, from);
  } else {
    const cvc::mol::ses_params ses{};
    cvc::mol::surface_params sp;
    sp.isovalue = ses.probe_radius;
    surface = cvc::mol::surface(cvc::mol::ses(app, m, ses), sp).mesh;
    from = "its SES";
  }
  const cvc::mol::f2d_points pts = cvc::mol::skin_points(m, surface, pk.value);
  const std::string out = vm["output"].as<std::string>();
  cvc::mol::write_f2d_points(app, pts, out);
  std::cout << "Wrote " << out << ": " << m.atoms.size() << " atoms and "
            << pts.points.size() - m.atoms.size() << " skin points from " << from << "'s "
            << surface.num_points() << " vertices\n";
  return 0;
}

static int cmd_mol_populate(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-populate - a receptor's skin points on a grid (cvc::mol::populate_skin, TexMol's "
      "AtomPopulator)\n\n"
      "The cells of a grid over the molecule that its solvent-accessible surface (each atom "
      "grown by --probe-radius) crosses, visited in an order --seed shuffles, each become a skin "
      "point at the cell's centre unless one already taken lies within the probe's reach. "
      "Writes TexMol's points file (.xyz: the atoms' centres as I lines, then the skin as E "
      "lines), which cvc mol-f2d reads.\n\n"
      "Example:\n"
      "  cvc mol-populate receptor.pqr receptor.xyz --dims 64,64,64 --seed 1\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule")(
      "output,o", po::value<std::string>()->required(), "output points file (.xyz)");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::populate_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::populate_params> pp =
      cvc::params_from_options<cvc::mol::populate_params>(vm);
  if (!pp.ok())
    throw std::runtime_error("cvc mol-populate: " + pp.message());
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-populate");
  const cvc::mol::populated_skin s = cvc::mol::populate_skin(m, pp.value);
  const std::string out = vm["output"].as<std::string>();
  cvc::mol::write_f2d_points(app, s.points, out);
  std::cout << "Wrote " << out << ": " << m.atoms.size() << " atoms and " << s.skin.size()
            << " skin points from " << s.boundary.size() << " boundary cells of a " << s.dims[0]
            << "x" << s.dims[1] << "x" << s.dims[2] << " grid\n";
  return 0;
}

static int cmd_mol_f2d(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-f2d - F2Dock's input file from a molecule and its points (cvc::mol::make_f2d, "
      "TexMol's F2DGenerator)\n\n"
      "The points file is TexMol's .xyz: a count, then I (an interior atom's centre) or E (a "
      "skin point), x, y, z and a charge a line. Writes the .f2d and, as TexMol did, the records "
      "as a PQR beside it (--pqr, else <points minus its extension>_f2d.pqr; any molecule format "
      "by its extension).\n\n"
      "Example:\n"
      "  cvc mol-f2d receptor.pqr receptor.xyz receptor.f2d --role receptor --skin-radius 1.1\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input molecule (a PQR file has the charges)")(
      "points,p", po::value<std::string>()->required(), "TexMol's points file (.xyz)")(
      "output,o", po::value<std::string>()->required(),
      "output .f2d")("pqr", po::value<std::string>(), "the records' molecule file beside it");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  cvc::add_param_options<cvc::mol::f2d_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("points", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::mol::f2d_params> pf =
      cvc::params_from_options<cvc::mol::f2d_params>(vm);
  if (!pf.ok())
    throw std::runtime_error("cvc mol-f2d: " + pf.message());
  const cvc::mol::molecule m = read_molecule_arg(app, vm, "mol-f2d");
  const std::string points_path = vm["points"].as<std::string>();
  const cvc::mol::f2d_points points = cvc::mol::read_f2d_points(app, points_path);
  const cvc::mol::f2d_molecule f = cvc::mol::make_f2d(m, points, pf.value);
  const std::string out = vm["output"].as<std::string>();
  const std::string pqr = vm.count("pqr") ? vm["pqr"].as<std::string>()
                          : points_path.size() > 4
                              ? points_path.substr(0, points_path.size() - 4) + "_f2d.pqr"
                              : points_path + "_f2d.pqr";
  cvc::mol::write_f2d(app, f, out);
  cvc::mol::write_molecule(app, f.atoms, pqr);
  std::cout << "Wrote " << out << " and " << pqr << " (" << f.size() << " records from "
            << m.atoms.size() << " atoms and " << points.points.size() << " points)\n";
  return 0;
}

// The file names a docking run gives the engine, as flags.
static void add_dock_input_options(po::options_description &desc) {
  desc.add_options()("receptor-f2d", po::value<std::string>(),
                     "the receptor's .f2d (staticMolecule)")("ligand-f2d", po::value<std::string>(),
                                                             "the ligand's .f2d (movingMolecule)")(
      "receptor-pqr", po::value<std::string>(), "the receptor's PQR (staticMoleculePQR)")(
      "ligand-pqr", po::value<std::string>(), "the ligand's PQR (movingMoleculePQR)")(
      "receptor-quad", po::value<std::string>(),
      "the receptor's quadrature points (staticMoleculeQUAD)")(
      "ligand-quad", po::value<std::string>(),
      "the ligand's quadrature points")("rmsd-atoms", po::value<std::string>(),
                                        "the RMSD reference a redocking run measures against")(
      "rotations-file", po::value<std::string>(),
      "the rotation set (rotFile; by default deg<rotation-separation>.mtx)")(
      "grid-file", po::value<std::string>(), "the efficient grid sizes (effGridFile)")(
      "pose-table", po::value<std::string>(), "where the engine writes its pose table (outFile)");
}

static void dock_inputs_from_options(const po::variables_map &vm, cvc::mol::dock_inputs &in) {
  const std::pair<const char *, std::string *> paths[] = {
      {"receptor-f2d", &in.receptor_f2d},   {"ligand-f2d", &in.ligand_f2d},
      {"receptor-pqr", &in.receptor_pqr},   {"ligand-pqr", &in.ligand_pqr},
      {"receptor-quad", &in.receptor_quad}, {"ligand-quad", &in.ligand_quad},
      {"rmsd-atoms", &in.rmsd_atoms},       {"rotations-file", &in.rotations_file},
      {"grid-file", &in.grid_file},         {"pose-table", &in.output},
  };
  for (const auto &p : paths)
    if (vm.count(p.first))
      *p.second = vm[p.first].as<std::string>();
}

static int cmd_mol_dock_input(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-dock-input - F2Dock's parameter file for a docking run (cvc::mol::dock_params, "
      "TexMol's F2DockClient)\n\n"
      "Writes the .inp F2Dock reads: a key and a value a line. The parameter flags are "
      "dock_params' fields (docs/PORT_PARAMETERS.md); --preset sets the weights and the peak "
      "count of --complex first, so a flag after it still wins. --from reads an existing .inp and "
      "writes it again, keeping every key dock_params does not model, which is how a legacy job's "
      "file is brought up to date. Nothing here runs a docking: the engine is F2Dock's own.\n\n"
      "Examples:\n"
      "  cvc mol-dock-input 1ACB.inp --receptor-f2d 1ACB_r.f2d --ligand-f2d 1ACB_l.f2d \\\n"
      "      --pose-table 1ACB_out.txt --complex enzyme --preset\n"
      "  cvc mol-dock-input new.inp --from old.inp --threads 8 --rerank\n");
  desc.add_options()("help,h", "show help")("output,o", po::value<std::string>()->required(),
                                            "the .inp to write ('-' writes to stdout)")(
      "from", po::value<std::string>(), "an existing .inp the parameters start from")(
      "preset", "apply the complex type's preset weights before the other flags");
  add_dock_input_options(desc);
  cvc::add_param_options<cvc::mol::dock_params>(desc);
  po::positional_options_description pos;
  pos.add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  cvc::mol::dock_input in;
  if (vm.count("from"))
    in = cvc::mol::read_dock_input(app, vm["from"].as<std::string>());
  // --complex first, so --preset knows which preset, then the preset, then every flag over it.
  const cvc::param_result<cvc::mol::dock_params> named =
      cvc::params_from_options<cvc::mol::dock_params>(vm, std::string(), in.params);
  if (!named.ok())
    throw std::runtime_error("cvc mol-dock-input: " + named.message());
  cvc::mol::dock_params base = in.params;
  base.complex = named.value.complex;
  if (vm.count("preset"))
    cvc::mol::apply_complex_preset(base, base.complex);
  const cvc::param_result<cvc::mol::dock_params> p =
      cvc::params_from_options<cvc::mol::dock_params>(vm, std::string(), base);
  if (!p.ok())
    throw std::runtime_error("cvc mol-dock-input: " + p.message());
  in.params = p.value;
  dock_inputs_from_options(vm, in.inputs);
  const std::string out = vm["output"].as<std::string>();
  if (out == "-") {
    cvc::mol::write_dock_input(std::cout, in);
    return 0;
  }
  cvc::mol::write_dock_input(app, in, out);
  std::cout << "Wrote " << out << ": a " << cvc::param_detail::scalar_text(in.params.complex)
            << " run of " << in.params.rotations << " rotations at " << in.params.grid_spacing
            << " A, keeping " << in.params.solutions << " poses"
            << (in.inputs.extra.empty()
                    ? std::string()
                    : " (" + std::to_string(in.inputs.extra.size()) + " other engine keys kept)")
            << "\n";
  return 0;
}

static int cmd_mol_dock_results(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc mol-dock-results - F2Dock's pose table: its poses, its statistics, and a pose applied "
      "to the ligand (cvc::mol::dock_results)\n\n"
      "Reads the table F2Dock writes (its runs name it <name>_out.txt) and prints the run's "
      "statistics and the best --top poses, best first; the columns are read by the file's COLNAME "
      "lines, so the 32-column table, the 29-column one and GB-Rerank's all read. With --ligand "
      "and --output it writes that ligand under the pose of --rank (x' = M x + t), the file's "
      "format by its extension, and prints the RMSD against --reference when there is one.\n\n"
      "Examples:\n"
      "  cvc mol-dock-results 1ACB_out.txt --top 20\n"
      "  cvc mol-dock-results 1ACB_out.txt --ligand 1ACB_l.pdb --rank 1 --output pose1.pdb\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "the pose table (F2Dock's .out)")(
      "top", po::value<int>()->default_value(10), "how many poses to print (0: none, -1: all)")(
      "csv", "print the poses as CSV, one row a pose")("ligand", po::value<std::string>(),
                                                       "a ligand molecule to put under a pose")(
      "rank", po::value<int>()->default_value(1),
      "which pose --ligand is put under: the one whose F2Dock rank this is (not GB-Rerank's "
      "new_rank)")("output,o", po::value<std::string>(), "where the posed ligand is written")(
      "reference", po::value<std::string>(),
      "a molecule the posed ligand's RMSD is measured against");
  cvc::add_param_options<cvc::mol::molecule_read_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const std::string input = vm["input"].as<std::string>();
  const cvc::mol::dock_results r = cvc::mol::read_dock_results(app, input);
  const cvc::mol::dock_statistics &s = r.statistics;
  std::cout << input << ": " << r.poses.size() << " poses in " << s.columns << " columns"
            << (r.reranked ? ", reranked by GB-Rerank" : "") << "\n";
  if (!std::isnan(s.grid_spacing))
    std::cout << "  grid spacing " << s.grid_spacing << " A";
  if (s.rotations >= 0)
    std::cout << (std::isnan(s.grid_spacing) ? "  " : ", ") << s.rotations << " rotations";
  if (!std::isnan(s.compute_seconds))
    std::cout << ", " << s.compute_seconds << " s of computation";
  if (!std::isnan(s.total_seconds))
    std::cout << ", " << s.total_seconds << " s in all";
  if (!std::isnan(s.grid_spacing) || s.rotations >= 0 || !std::isnan(s.compute_seconds))
    std::cout << "\n";
  if (s.best_rank >= 0)
    std::cout << "  best peak: rank " << s.best_rank << ", RMSD " << s.best_rmsd << " A\n";
  const int top = vm["top"].as<int>();
  const std::size_t rows =
      top < 0 ? r.poses.size() : std::min<std::size_t>(r.poses.size(), std::size_t(top));
  const bool csv = vm.count("csv") > 0;
  if (rows > 0 && csv)
    std::cout << "rank,score,shape,elec,hbond,vdw,clashes,conformation,rmsd\n";
  else if (rows > 0)
    std::cout << "    rank            score            shape  clashes      rmsd\n";
  for (std::size_t i = 0; i < rows; ++i) {
    const cvc::mol::dock_pose &p = r.poses[i];
    if (csv) {
      std::cout << p.rank << "," << p.score << "," << p.shape << "," << p.elec << "," << p.hbond
                << "," << p.vdw << "," << p.clashes << "," << p.conformation << "," << p.rmsd
                << "\n";
      continue;
    }
    std::cout << std::setw(8) << p.rank << std::setw(17) << std::fixed << std::setprecision(5)
              << p.score << std::setw(17) << p.shape << std::setw(9) << p.clashes << std::setw(10)
              << std::setprecision(2) << p.rmsd << std::defaultfloat << "\n";
  }
  if (!vm.count("ligand"))
    return 0;
  const cvc::param_result<cvc::mol::molecule_read_params> pr =
      cvc::params_from_options<cvc::mol::molecule_read_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc mol-dock-results: " + pr.message());
  const int rank = vm["rank"].as<int>();
  const cvc::mol::dock_pose *pose = r.pose_of_rank(rank);
  if (!pose)
    throw std::runtime_error("cvc mol-dock-results: " + input + " has no pose of rank " +
                             std::to_string(rank));
  const cvc::mol::molecule ligand =
      cvc::mol::read_molecule(app, vm["ligand"].as<std::string>(), pr.value);
  const cvc::mol::molecule posed = cvc::mol::apply_pose(ligand, *pose);
  if (vm.count("output")) {
    const std::string out = vm["output"].as<std::string>();
    cvc::mol::write_molecule(app, posed, out);
    std::cout << "Wrote " << out << ": " << posed.atoms.size() << " atoms of "
              << vm["ligand"].as<std::string>() << " under the pose of rank " << pose->rank << "\n";
  }
  if (vm.count("reference")) {
    const cvc::mol::molecule reference =
        cvc::mol::read_molecule(app, vm["reference"].as<std::string>(), pr.value);
    std::cout << "  RMSD against " << vm["reference"].as<std::string>() << ": "
              << cvc::mol::pose_rmsd(posed, reference) << " A\n";
  }
  return 0;
}

static int cmd_tile(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc tile - surfaces between the contours of a stack of slices (the VolumeRover "
      "ContourTiler port)\n\n"
      "Reads a contour stack (a Reconstruct .ser series, .contour, .cvcc, ...) and writes one "
      "surface per component, <outdir>/<basename><component>_tiles.<ext>, and every component "
      "together as <outdir>/<basename>_tiles.<ext>. .rawc keeps the colours. The legacy flags "
      "-C -e -r -v -c -x -s -z --color -d -b -n -o raw --printcomponents are accepted (and the "
      "debug flags, ignored).\n\n"
      "Examples:\n"
      "  cvc tile series.ser -d out -C 0.01 -e 1e-15 -o raw\n"
      "  cvc tile series.ser --outdir out --include a001 --z-first 40 --z-last 80\n");
  desc.add_options()("help,h", "show help")("input", po::value<std::string>()->required(),
                                            "the contour stack")(
      "outdir", po::value<std::string>()->default_value("."), "directory for the surfaces")(
      "basename", po::value<std::string>()->default_value(""),
      "prefix of the surfaces' file names")("indir", po::value<std::string>()->default_value(""),
                                            "directory the input is in")(
      "extension", po::value<std::string>()->default_value("rawc"),
      "the surfaces' format, as a file extension (rawc, off, ply, ...)")(
      "z-spacing", po::value<double>()->default_value(0.0),
      "the slice spacing in world units, in place of the file's (0: the file's)")(
      "print-components", po::bool_switch(),
      "list the stack's components and stop")("seconds", po::value<double>()->default_value(0.0),
                                              "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::tile_params>(desc);

  std::vector<std::string> notes;
  const std::vector<std::string> args = tile_legacy_flags(argc, argv, notes);
  po::positional_options_description pos;
  pos.add("input", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  for (const std::string &n : notes)
    std::cerr << "cvc tile: " << n << "\n";
  const cvc::param_result<cvc::tile_params> pr = cvc::params_from_options<cvc::tile_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc tile: " + pr.message());
  const cvc::tile_params &p = pr.value;

  std::string input = vm["input"].as<std::string>();
  const std::string indir = vm["indir"].as<std::string>();
  if (!indir.empty())
    input = (fs::path(indir) / input).string();
  cvc::contour_read_params rp;
  rp.first = p.z_first;
  rp.last = p.z_last;
  rp.include = p.include;
  rp.exclude = p.exclude;
  rp.z_spacing = vm["z-spacing"].as<double>();
  const cvc::contour_stack stack = cvc::read_contours(app, input, rp);
  if (vm["print-components"].as<bool>()) {
    for (const std::string &name : stack.component_names())
      std::cout << name << "\n";
    return 0;
  }
  if (stack.empty())
    throw std::runtime_error("cvc tile: " + input + " has no contours in the slices asked for");

  // The stepper, so a long run can report its progress.
  cvc::tile_stepper stepper(stack, p);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(4096)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc tile: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  cvc::tile_result r = stepper.take();

  const fs::path outdir(vm["outdir"].as<std::string>());
  if (!outdir.empty())
    fs::create_directories(outdir);
  const std::string base = vm["basename"].as<std::string>();
  const std::string ext = "." + vm["extension"].as<std::string>();
  cvc::geometry all(app);
  std::uint64_t triangles = 0;
  for (auto &[name, g] : r.components) {
    const std::string file = (outdir / (base + name + "_tiles" + ext)).string();
    cvc::write_geometry(app, g, file);
    std::cout << "  " << name << ": " << g.num_tris() << " triangles to " << file << "\n";
    triangles += g.num_tris();
    all.merge(g);
  }
  for (const std::string &w : r.warnings)
    std::cerr << "cvc tile: warning: " << w << "\n";
  const std::string file = (outdir / (base + "_tiles" + ext)).string();
  cvc::write_geometry(app, all, file);
  std::cout << "Wrote " << r.components.size() << " surfaces (" << triangles << " triangles) to "
            << file << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// Volume arithmetic commands
// ---------------------------------------------------------------------------

static int cmd_add(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc add - add two volumes element-wise");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two input volume files")("output,o", po::value<std::string>()->required(),
                                "output volume file");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 2)
    throw std::runtime_error("add requires exactly 2 input files");

  cvc::volume a(app), b(app);
  a.read(inputs[0]);
  b.read(inputs[1]);
  cvc::volume result = cvc::vol_add(a, b);
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_subtract(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc subtract - subtract second volume from first");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two input volume files")("output,o", po::value<std::string>()->required(),
                                "output volume file");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 2)
    throw std::runtime_error("subtract requires exactly 2 input files");

  cvc::volume a(app), b(app);
  a.read(inputs[0]);
  b.read(inputs[1]);
  cvc::volume result = cvc::vol_subtract(a, b);
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_scale(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc scale - multiply volume by scalar");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("factor,f", po::value<double>()->required(), "scale factor");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume result = cvc::vol_scale(vol, vm["factor"].as<double>());
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_normalize(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc normalize - remap voxel values to [min, max]");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("min", po::value<double>()->default_value(0.0), "new minimum")(
      "max", po::value<double>()->default_value(1.0), "new maximum");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume result = cvc::vol_normalize(vol, vm["min"].as<double>(), vm["max"].as<double>());
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_clip(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc clip - zero voxels above threshold");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("threshold,t", po::value<double>()->required(), "clipping threshold");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume result = cvc::vol_clip(vol, vm["threshold"].as<double>());
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_negate(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc negate - negate all voxel values");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume result = cvc::vol_negate(vol);
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_mask(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc mask - zero voxels where mask is nonzero");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "mask,m", po::value<std::string>()->required(),
      "mask volume file")("output,o", po::value<std::string>()->required(), "output volume file")(
      "inverse", "use inverse mask (zero where mask IS zero)");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app), mask_vol(app);
  vol.read(vm["input"].as<std::string>());
  mask_vol.read(vm["mask"].as<std::string>());

  cvc::volume result =
      vm.count("inverse") ? cvc::vol_inverse_mask(vol, mask_vol) : cvc::vol_mask(vol, mask_vol);
  result.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_downsample(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc downsample - reduce volume resolution");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "factor,f", po::value<unsigned int>()->default_value(2), "downsample factor");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  unsigned int f = vm["factor"].as<unsigned int>();
  cvc::volume result = cvc::vol_downsample(vol, f, f, f);
  result.write(vm["output"].as<std::string>());
  return 0;
}

// ---------------------------------------------------------------------------
// Volume transform commands
// ---------------------------------------------------------------------------

static int cmd_rotate(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc rotate - rotate volume around Z-axis");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "angle,a", po::value<double>()->required(), "rotation angle in degrees")(
      "count,n", po::value<int>()->default_value(1), "number of evenly-spaced rotations");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  std::string output = vm["output"].as<std::string>();
  int count = vm["count"].as<int>();

  if (count <= 1) {
    double angle_rad = vm["angle"].as<double>() * M_PI / 180.0;
    cvc::volume result = cvc::vol_rotate_z(vol, angle_rad);
    result.write(output);
    std::cout << "Rotated " << vm["angle"].as<double>() << " degrees -> " << output << "\n";
  } else {
    for (int n = 0; n < count; n++) {
      double angle_rad = 2.0 * M_PI * n / count;
      cvc::volume result = cvc::vol_rotate_z(vol, angle_rad);
      std::ostringstream ss;
      ss << output << "." << std::setw(4) << std::setfill('0') << n << ".rawiv";
      result.write(ss.str());
    }
    std::cout << "Wrote " << count << " rotations\n";
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Analysis commands
// ---------------------------------------------------------------------------

static int cmd_ssim(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc ssim - compute Structural Similarity Index (SSIM)");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two input volume files")("output,o", po::value<std::string>(),
                                "output SSIM map volume file")(
      "window,w", po::value<int>()->default_value(11), "Gaussian window size (odd)")(
      "sigma,s", po::value<double>()->default_value(1.5), "Gaussian sigma");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 2)
    throw std::runtime_error("ssim requires exactly 2 input files");

  cvc::volume a(app), b(app);
  a.read(inputs[0]);
  b.read(inputs[1]);

  cvc::ssim_result result = cvc::vol_ssim(a, b, vm["window"].as<int>(), vm["sigma"].as<double>());
  std::cout << std::setprecision(12) << "Mean SSIM: " << result.mean_ssim << "\n";

  if (vm.count("output")) {
    result.ssim_map.write(vm["output"].as<std::string>());
    std::cout << "Wrote SSIM map to " << vm["output"].as<std::string>() << "\n";
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Projection / reconstruction commands
// ---------------------------------------------------------------------------

static int cmd_project(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc project - forward ray projection of volume");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output projection volume")(
      "angles,a", po::value<std::string>()->required(),
      "file with angles in degrees (one per line)")("step", po::value<double>()->default_value(0.5),
                                                    "ray step size");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  std::vector<double> angles;
  {
    std::ifstream f(vm["angles"].as<std::string>());
    if (!f)
      throw std::runtime_error("Cannot open angles file");
    double deg;
    while (f >> deg)
      angles.push_back(deg * M_PI / 180.0);
  }

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::volume result = cvc::vol_project(vol, angles, vm["step"].as<double>());
  result.write(vm["output"].as<std::string>());
  std::cout << "Projected " << angles.size() << " angles -> " << vm["output"].as<std::string>()
            << "\n";
  return 0;
}

static int cmd_backproject(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc backproject - filtered back-projection (tomographic reconstruction)");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input projection volume")(
      "output,o", po::value<std::string>()->required(),
      "output reconstructed volume")("angles,a", po::value<std::string>()->required(),
                                     "file with angles in degrees (one per line)")(
      "dim,d", po::value<unsigned int>()->required(),
      "output cube dimension")("no-filter", "disable FFT ramp filter");

  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  std::vector<double> angles;
  {
    std::ifstream f(vm["angles"].as<std::string>());
    if (!f)
      throw std::runtime_error("Cannot open angles file");
    double deg;
    while (f >> deg)
      angles.push_back(deg * M_PI / 180.0);
  }

  cvc::volume proj(app);
  proj.read(vm["input"].as<std::string>());
  bool filter = !vm.count("no-filter");
  cvc::volume result = cvc::vol_back_project(proj, angles, vm["dim"].as<unsigned int>(), filter);
  result.write(vm["output"].as<std::string>());
  std::cout << "Reconstructed " << vm["dim"].as<unsigned int>() << "^3 volume -> "
            << vm["output"].as<std::string>() << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// Image / slice commands
// ---------------------------------------------------------------------------

static int cmd_vol2img(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc vol2img - export volume slices as images");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "dir,d", po::value<std::string>()->required(),
      "output directory")("format,f", po::value<std::string>()->default_value("slice_%05d.png"),
                          "filename pattern (printf-style)");

  po::positional_options_description pos;
  pos.add("input", 1).add("dir", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());

  std::string dir = vm["dir"].as<std::string>();
  fs::create_directories(dir);

  cvc::vol_to_slices(vol, dir, vm["format"].as<std::string>());
  std::cout << "Exported " << vol.ZDim() << " slices to " << dir << "/\n";
  return 0;
}

static int cmd_img2vol(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc img2vol - import image stack into volume");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "input image files (in Z order)")("output,o", po::value<std::string>()->required(),
                                        "output volume file");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  cvc::volume result = cvc::slices_to_volume(app, inputs);
  result.write(vm["output"].as<std::string>());
  std::cout << "Imported " << inputs.size() << " images -> " << vm["output"].as<std::string>()
            << "\n";
  return 0;
}

// A DICOM series (a folder, or one file) or a MATLAB .mat array as a volume (cvc/volume/dicom.h,
// cvc/volume/mat_file.h). With --like, a .mat array goes onto a DICOM series' grid: its spacing,
// origin and slice order, the array's slices taken in the series' InstanceNumber order (as FUMPE's
// masks are stored) or already in the grid's.
static int cmd_import(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc import - a DICOM series or a MATLAB .mat array as a volume");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::string>()->required(),
      "a folder holding one DICOM series, a DICOM file, or a .mat file")(
      "output,o", po::value<std::string>()->required(), "output volume file (.rawiv, .mrc, ...)")(
      "voxels", po::value<std::string>()->default_value("rescaled"),
      "DICOM: rescaled (Float, stored x slope + intercept: CT in HU) or stored (the stored "
      "values, UChar or UShort)")("variable", po::value<std::string>(),
                                  ".mat: the array to import (default: the only one)")(
      "like", po::value<std::string>(), ".mat: a DICOM series folder whose grid the array goes on")(
      "slice-order", po::value<std::string>()->default_value("instance"),
      ".mat with --like: instance (the array's slices follow the series' InstanceNumber order) "
      "or grid (they follow the grid already)");
  po::positional_options_description pos;
  pos.add("input", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  namespace fs = std::filesystem;
  std::string ext = fs::path(input).extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  cvc::volume out(app);
  if (ext == ".mat") {
    const cvc::mat_file f = cvc::read_mat_file(input);
    const cvc::mat_array *a = nullptr;
    if (vm.count("variable")) {
      a = &f.array(vm["variable"].as<std::string>());
    } else if (f.arrays.size() == 1) {
      a = &f.arrays.front();
    } else {
      std::string names;
      for (const auto &x : f.arrays)
        names += (names.empty() ? "" : ", ") + x.name;
      throw std::runtime_error(input + " holds " + std::to_string(f.arrays.size()) +
                               " numeric arrays (" + names + "): name one with --variable");
    }
    if (!vm.count("like")) {
      out = cvc::mat_volume(app, *a);
    } else {
      const cvc::dicom_series s = cvc::read_dicom_series(vm["like"].as<std::string>());
      const cvc::dicom_slice &first = s.slices.front();
      const auto dim = [&](std::size_t i) -> std::uint64_t {
        return i < a->dims.size() ? a->dims[i] : 1;
      };
      if (dim(0) != first.rows || dim(1) != first.columns || dim(2) != s.slices.size())
        throw std::runtime_error(
            a->name + " is " + std::to_string(dim(0)) + " x " + std::to_string(dim(1)) + " x " +
            std::to_string(dim(2)) + " (rows x columns x slices), the series " +
            std::to_string(first.rows) + " x " + std::to_string(first.columns) + " x " +
            std::to_string(s.slices.size()));
      const std::string order = vm["slice-order"].as<std::string>();
      if (order != "instance" && order != "grid")
        throw std::runtime_error("--slice-order is instance or grid, not " + order);
      const cvc::volume v = cvc::mat_volume(app, *a, cvc::dicom_box(s));
      if (order == "grid") {
        out = v;
      } else {
        // Grid slice k is the array's slice instance_rank()[k].
        const std::vector<std::size_t> rank = s.instance_rank();
        out = cvc::volume(app, cvc::dimension(v.XDim(), v.YDim(), v.ZDim()), v.voxelType(),
                          v.boundingBox());
        const std::size_t plane = std::size_t(v.XDim()) * v.YDim() * v.voxelSize();
        const unsigned char *src = *v;
        unsigned char *dst = *out;
        for (std::size_t k = 0; k < rank.size(); ++k)
          std::memcpy(dst + k * plane, src + rank[k] * plane, plane);
        out.desc(v.desc() + ", slices reordered from InstanceNumber order");
        out.unsetMinMax();
      }
    }
  } else {
    const std::string voxels = vm["voxels"].as<std::string>();
    if (voxels != "rescaled" && voxels != "stored")
      throw std::runtime_error("--voxels is rescaled or stored, not " + voxels);
    const cvc::dicom_series s = fs::is_directory(input)
                                    ? cvc::read_dicom_series(input)
                                    : cvc::read_dicom_series(std::vector<std::string>{input});
    out = cvc::dicom_volume(
        app, s, voxels == "stored" ? cvc::dicom_voxels::stored : cvc::dicom_voxels::rescaled);
    std::cout << s.slices.size() << " slices, " << s.slices.front().transfer_syntax
              << ", slice spacing " << s.slice_spacing << " mm (largest deviation "
              << s.max_spacing_error << " mm)" << (cvc::dicom_is_axial(s) ? "" : ", not axial")
              << "\n";
  }
  out.write(output);
  std::cout << "Imported " << input << " -> " << output << ": " << out.XDim() << " x " << out.YDim()
            << " x " << out.ZDim() << " " << out.voxelTypeStr() << ", values " << out.min()
            << " .. " << out.max() << " (" << out.desc() << ")\n";
  return 0;
}

// EM material classification (cvc/volume/material_classes.h): a labels volume, the classes'
// Gaussians and roles printed as a table, and with --json all of it as one JSON object.
static int cmd_materials(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc materials - classify a volume's materials by EM, each with a role from its values");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume")(
      "output,o", po::value<std::string>(),
      "output volume for the labels (UChar: each voxel's class)")(
      "json", po::value<std::string>(), "write the classes, roles and histogram to this JSON file")(
      "role-labels", po::value<std::string>(),
      "with CT roles: write each voxel's role index (0 air .. 6 bone) to this volume");
  cvc::add_param_options<cvc::material_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::material_params> pr =
      cvc::params_from_options<cvc::material_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc materials: " + pr.message());

  auto vol = std::make_shared<cvc::volume>(app);
  vol->read(vm["input"].as<std::string>());
  const cvc::material_classes m = cvc::classify_materials(*vol, pr.value);
  std::cout << m.classes.size() << " materials (init " << m.init << ", " << m.iterations
            << " EM steps" << (m.converged ? "" : ", not converged") << ")"
            << (m.roles.empty() ? "" : ", roles " + m.roles) << "\n";
  std::cout << std::setw(6) << "class" << std::setw(12) << "mean" << std::setw(10) << "sigma"
            << std::setw(9) << "weight" << std::setw(24) << "likeliest" << std::setw(12) << "voxels"
            << "  role\n";
  for (std::size_t k = 0; k < m.classes.size(); ++k) {
    const cvc::material_class &c = m.classes[k];
    std::ostringstream range;
    range << c.lo << " .. " << c.hi;
    std::cout << std::setw(6) << k << std::setw(12) << c.mean << std::setw(10) << c.sigma
              << std::setw(9) << std::setprecision(3) << c.weight << std::setprecision(6)
              << std::setw(24) << range.str() << std::setw(12) << c.voxels << "  " << c.role
              << "\n";
  }
  if (vm.count("output")) {
    cvc::volume(*m.labels).write(vm["output"].as<std::string>());
    std::cout << "labels -> " << vm["output"].as<std::string>() << "\n";
  }
  if (vm.count("role-labels")) {
    if (!m.role_labels)
      throw std::runtime_error("cvc materials: --role-labels needs CT roles (--roles ct, or HU)");
    cvc::volume(*m.role_labels).write(vm["role-labels"].as<std::string>());
    std::cout << "role labels -> " << vm["role-labels"].as<std::string>() << "\n";
  }
  if (vm.count("json")) {
    std::ofstream out(vm["json"].as<std::string>());
    if (!out)
      throw std::runtime_error("cvc materials: cannot write " + vm["json"].as<std::string>());
    out << std::setprecision(17) << "{\"roles\": \"" << m.roles << "\", \"init\": \"" << m.init
        << "\", \"iterations\": " << m.iterations
        << ", \"converged\": " << (m.converged ? "true" : "false") << ", \"seeds\": " << m.seeds
        << ", \"min\": " << m.min << ", \"max\": " << m.max << ",\n \"classes\": [";
    for (std::size_t k = 0; k < m.classes.size(); ++k) {
      const cvc::material_class &c = m.classes[k];
      out << (k ? ",\n  " : "\n  ") << "{\"mean\": " << c.mean << ", \"sigma\": " << c.sigma
          << ", \"weight\": " << c.weight << ", \"lo\": " << c.lo << ", \"hi\": " << c.hi
          << ", \"member_lo\": " << c.member_lo << ", \"member_hi\": " << c.member_hi
          << ", \"voxels\": " << c.voxels << ", \"role\": \"" << c.role << "\"}";
    }
    out << "],\n \"role_ranges\": [";
    for (std::size_t k = 0; k < m.role_ranges.size(); ++k)
      out << (k ? ", " : "") << "{\"role\": \"" << m.role_ranges[k].role
          << "\", \"lo\": " << m.role_ranges[k].lo << ", \"hi\": " << m.role_ranges[k].hi << "}";
    out << "],\n \"initial_means\": [";
    for (std::size_t k = 0; k < m.initial_means.size(); ++k)
      out << (k ? ", " : "") << m.initial_means[k];
    out << "],\n \"histogram\": [";
    for (std::size_t b = 0; b < m.histogram.size(); ++b)
      out << (b ? ", " : "") << m.histogram[b];
    out << "]}\n";
  }
  return 0;
}

static int cmd_rgba_merge(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc rgba-merge - merge 4 volumes into RGBA");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "4 input volume files (R G B A)")("output,o", po::value<std::string>()->required(),
                                        "output volume file");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 4)
    throw std::runtime_error("rgba-merge requires exactly 4 input files (R G B A)");

  cvc::volume r(app), g(app), b(app), a(app);
  r.read(inputs[0]);
  g.read(inputs[1]);
  b.read(inputs[2]);
  a.read(inputs[3]);
  cvc::volume result = cvc::vol_rgba_merge(r, g, b, a);
  result.write(vm["output"].as<std::string>());
  return 0;
}

// ---------------------------------------------------------------------------
// Built-in test data
// ---------------------------------------------------------------------------

static int cmd_bunny(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc bunny - output Stanford bunny geometry or SDF volume");
  desc.add_options()("help,h",
                     "show help")("output,o", po::value<std::string>()->required(),
                                  "output file (.off for geometry, .rawiv/.mrc for volume)")(
      "volume", "output SDF volume instead of geometry")(
      "dims,d", po::value<unsigned int>()->default_value(64), "volume dimensions (cube)")(
      "padding,p", po::value<double>()->default_value(0.1),
      "bounding box padding factor")("algorithm,a", po::value<std::string>()->default_value("v1"),
                                     "SDF algorithm: v1 (octree), v2 (distance transform) or "
                                     "igl (libigl exact distance)");

  po::positional_options_description pos;
  pos.add("output", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  std::string output = vm["output"].as<std::string>();

  cvc::geometry bunny(app); // its app's handlers read and write it
  bunny.read("builtin.bunny");

  if (vm.count("volume")) {
    unsigned int d = vm["dims"].as<unsigned int>();
    double pad = vm["padding"].as<double>();

    auto pmin = bunny.min_point();
    auto pmax = bunny.max_point();
    double ext[3];
    for (int i = 0; i < 3; ++i)
      ext[i] = pmax[i] - pmin[i];
    double max_ext = std::max({ext[0], ext[1], ext[2]});
    double half = max_ext * (1.0 + pad) * 0.5;
    double cx = (pmin[0] + pmax[0]) * 0.5;
    double cy = (pmin[1] + pmax[1]) * 0.5;
    double cz = (pmin[2] + pmax[2]) * 0.5;
    cvc::bounding_box bbox(cx - half, cy - half, cz - half, cx + half, cy + half, cz + half);

#ifdef CVC_ENABLE_SDF
    cvc::sdf_algorithm algo = cvc::SDF_V1;
    std::string algo_str = vm["algorithm"].as<std::string>();
    if (algo_str == "v2" || algo_str == "V2")
      algo = cvc::SDF_V2;
    else if (algo_str == "igl" || algo_str == "IGL")
      algo = cvc::SDF_IGL;
    cvc::volume sdf_vol = cvc::sdf(app, bunny, cvc::dimension(d, d, d), bbox, algo);
    sdf_vol.write(output);
#else
    throw std::runtime_error("SDF support not enabled (CVC_ENABLE_SDF=OFF)");
#endif
    std::cout << "Wrote bunny SDF volume " << d << "^3 to " << output << "\n";
  } else {
    bunny.write(output);
    std::cout << "Wrote bunny geometry (" << bunny.num_points() << " verts, " << bunny.num_tris()
              << " tris) to " << output << "\n";
  }
  return 0;
}

// ---------------------------------------------------------------------------
// State server (distributed_state_session)
// ---------------------------------------------------------------------------

static int cmd_serve(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc serve - run a headless CVC state server\n\n"
      "Starts a distributed state server that volrover3 instances (or other\n"
      "cvc clients) can connect to. Supports standalone, peer clustering,\n"
      "TLS, bearer-token auth, and subtree delegation.\n\n"
      "Transport modes:\n"
      "  ipc    Unix domain socket (same host)\n"
      "  grpc   gRPC over TCP (networked, requires CVC_ENABLE_GRPC)\n");
  desc.add_options()("help,h",
                     "show help")("listen,l", po::value<std::string>()->required(),
                                  "listen address (socket path for ipc, host:port for grpc)")(
      "transport,t", po::value<std::string>()->default_value("grpc"), "transport: ipc or grpc")(
      "cluster-id", po::value<std::string>()->default_value("cvc_cluster"), "cluster identifier")(
      "node-id", po::value<std::string>(), "node identifier (default: random UUID)")(
      "seed,s", po::value<std::vector<std::string>>()->multitoken(),
      "peer endpoint(s) to connect to for clustering")("root-path",
                                                       po::value<std::string>()->default_value(""),
                                                       "subtree to replicate (empty = whole tree)")(
      "sync-mode", po::value<std::string>()->default_value("read-write"),
      "default sync mode: read-only, read-write, authoritative")(
      "enforce-authority", "enforce authority map on remote mutations")("enforce-write-policy",
                                                                        "enforce write policies")(
      "resolve-conflicts", "enable LWW conflict resolution")("tls-cert", po::value<std::string>(),
                                                             "TLS server certificate PEM file")(
      "tls-key", po::value<std::string>(), "TLS server private key PEM file")(
      "tls-ca", po::value<std::string>(), "TLS root CA PEM file")("tls-require-client-auth",
                                                                  "require mutual TLS")(
      "auth-token", po::value<std::string>(),
      "bearer token for authentication (both expected and outbound)")(
      "enable-exec", "enable state_exec script execution engine")(
      "blob-store-path", po::value<std::string>(), "path for blob storage (default: memory-only)")(
      "pump-interval", po::value<int>()->default_value(10),
      "pump loop interval in ms (0 = no pump thread)")(
      "delegate", po::value<std::vector<std::string>>()->multitoken(),
      "delegate subtree: path:cluster_id:endpoint[:lease_seconds]");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::distributed_state_config cfg;
  cfg.cluster_id = vm["cluster-id"].as<std::string>();

  if (vm.count("node-id")) {
    cfg.node_id = vm["node-id"].as<std::string>();
  } else {
    // Generate a simple unique node ID. Must be a valid C identifier
    // (state::isValidStateName forbids '-'), so use an underscore separator.
    std::ostringstream oss;
    oss << "node_" << std::chrono::steady_clock::now().time_since_epoch().count();
    cfg.node_id = oss.str();
  }

  cfg.root_path = vm["root-path"].as<std::string>();
  cfg.listen_address = vm["listen"].as<std::string>();

  std::string tstr = vm["transport"].as<std::string>();
  if (tstr == "ipc")
    cfg.transport = cvc::transport_kind::ipc;
  else if (tstr == "grpc")
    cfg.transport = cvc::transport_kind::grpc;
  else
    throw std::runtime_error("Unknown transport: " + tstr + " (use ipc or grpc)");

  if (vm.count("seed"))
    cfg.seeds = vm["seed"].as<std::vector<std::string>>();

  // Parse sync mode
  cvc::sync_mode smode = cvc::sync_mode::read_write;
  std::string sstr = vm["sync-mode"].as<std::string>();
  if (sstr == "read-only")
    smode = cvc::sync_mode::read_only;
  else if (sstr == "authoritative")
    smode = cvc::sync_mode::authoritative;
  cfg.mounts.push_back({cfg.root_path, smode});

  cfg.enforce_authority = vm.count("enforce-authority");
  cfg.enforce_write_policy = vm.count("enforce-write-policy");
  cfg.resolve_conflicts = vm.count("resolve-conflicts");

  // TLS
  auto read_file_to_string = [](const std::string &path) -> std::string {
    std::ifstream f(path);
    if (!f)
      throw std::runtime_error("Cannot read file: " + path);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  };
  if (vm.count("tls-cert"))
    cfg.tls_server_cert_pem = read_file_to_string(vm["tls-cert"].as<std::string>());
  if (vm.count("tls-key"))
    cfg.tls_server_key_pem = read_file_to_string(vm["tls-key"].as<std::string>());
  if (vm.count("tls-ca"))
    cfg.tls_root_ca_pem = read_file_to_string(vm["tls-ca"].as<std::string>());
  cfg.tls_require_client_auth = vm.count("tls-require-client-auth") > 0;

  // Auth
  if (vm.count("auth-token")) {
    std::string token = vm["auth-token"].as<std::string>();
    cfg.auth_expected_token = token;
    cfg.auth_outbound_token = token;
  }

  if (vm.count("blob-store-path"))
    cfg.blob_store_path = vm["blob-store-path"].as<std::string>();
  cfg.pump_interval_ms = static_cast<uint32_t>(vm["pump-interval"].as<int>());

  // Join session
  std::cout << "Starting CVC state server...\n"
            << "  cluster: " << cfg.cluster_id << "\n"
            << "  node:    " << cfg.node_id << "\n"
            << "  listen:  " << cfg.listen_address << "\n"
            << "  transport: " << tstr << "\n";
  if (!cfg.seeds.empty()) {
    std::cout << "  seeds:";
    for (auto &s : cfg.seeds)
      std::cout << " " << s;
    std::cout << "\n";
  }

  // Install the shutdown handlers BEFORE join() binds the listening socket.
  // The socket appearing is what tells the outside world this server exists,
  // so anything watching for it can signal us the instant it shows up. With
  // the handlers installed afterwards there is a window -- join() returning,
  // through delegation parsing and exec-coordinator startup, to the old
  // install site below -- in which SIGINT still had its default disposition
  // and killed the process outright, discarding the buffered log with it. They set this app's
  // stop flag (host_signals.h), which the loop below polls; the route goes before the app.
  cvc::ariadne::signal_route stopRoute(app, cvc::ariadne::signal_route::mode::stop);
  const cvc::ariadne::host_signals &signals = cvc::ariadne::signals_of(app);

  auto session = cvc::distributed_state_session::join(app, cfg);
  // Flush the readiness banner: stdout is fully buffered when it is a file or
  // a pipe, so without this the startup lines exist only in memory and are
  // lost if the process is later killed hard.
  std::cout << "Server running." << std::endl;

  // Process delegations
  if (vm.count("delegate")) {
    for (auto &spec : vm["delegate"].as<std::vector<std::string>>()) {
      // Parse path:cluster_id:endpoint[:lease_seconds]
      std::vector<std::string> parts;
      std::istringstream ss(spec);
      std::string part;
      while (std::getline(ss, part, ':'))
        parts.push_back(part);
      if (parts.size() < 3)
        throw std::runtime_error("Invalid delegation spec: " + spec +
                                 " (expected path:cluster_id:endpoint[:lease_seconds])");
      cvc::delegation_target dt;
      dt.cluster_id = parts[1];
      dt.endpoint = parts[2];
      if (parts.size() > 3)
        dt.lease_duration_ns = std::stoull(parts[3]) * 1000000000ULL;
      session->delegate(parts[0], dt);
      std::cout << "  delegated " << parts[0] << " -> " << dt.cluster_id << " @ " << dt.endpoint
                << "\n";
    }
  }

  // Optional exec coordinator
  std::unique_ptr<cvc::state_exec::scheduler> sched;
  std::unique_ptr<cvc::state_exec::exec_coordinator> coord;
  if (vm.count("enable-exec")) {
    sched = std::make_unique<cvc::state_exec::scheduler>();
    sched->set_watch_root(&cvc::state::instance(app));
    sched->set_id("serve");
    sched->load_settings();
    coord = std::make_unique<cvc::state_exec::exec_coordinator>();
    coord->set_node_id(cfg.node_id);
    coord->set_cluster_id(cfg.cluster_id);
    coord->attach_scheduler(sched.get());
    coord->attach_shard(&session->shard());
    coord->attach_message_bus(&session->shard().message_bus());
    coord->start();
    std::cout << "  exec coordinator: enabled\n";
  }

  // Block until SIGINT/SIGTERM (handlers were installed before join() above).
  std::cout << "Press Ctrl+C to stop." << std::endl;
  while (!signals.stop_requested()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    // If exec enabled, step the scheduler: for a runnable process, or for a command posted to it
    // (the coordinator's bus threads post_control), which only a step applies.
    if (sched && (sched->has_runnable() || sched->has_pending_control())) {
      try {
        sched->step();
      } catch (const std::exception &e) {
        // A posted command that throws (a kill whose lock release or tree write a slot refuses),
        // or a step's own error: logged, and the server goes on. The commands after it stay
        // queued for the next step.
        std::cerr << "exec: " << e.what() << "\n";
      }
    }
  }

  std::cout << "\nShutting down...\n";
  if (coord)
    coord->stop();
  session->stop();
  std::cout << "Server stopped.\n";
  return 0;
}

// ---------------------------------------------------------------------------
// State exec — run scripts locally or submit to cluster
// ---------------------------------------------------------------------------

// The option of `desc` a token names ("--file", "--file=x", "-f", "-fx", and with `approx` "--fi"
// as boost guesses it), and whether the token holds its value too. Null for anything else, an
// ambiguous guess included: boost reports those when it parses.
static const po::option_description *exec_option(const po::options_description &desc,
                                                 const std::string &tok, bool approx,
                                                 bool &value_in_token) {
  value_in_token = false;
  try {
    if (tok.size() > 2 && tok.rfind("--", 0) == 0) {
      const std::size_t eq = tok.find('=');
      value_in_token = eq != std::string::npos;
      return desc.find_nothrow(tok.substr(2, eq == std::string::npos ? eq : eq - 2), approx);
    }
    if (tok.size() >= 2 && tok[0] == '-' && tok[1] != '-') {
      value_in_token = tok.size() > 2;
      return desc.find_nothrow(tok.substr(0, 2), false);
    }
  } catch (const po::error &) {
  }
  return nullptr;
}

// Where the script's own arguments start: after the -f FILE or -e TEXT that names the script.
// Everything after it is the script's, as with `python script.py args` and a document's argv
// (`ari run doc.ari args`), an option of cvc exec's own included. argc when nothing names one.
static int exec_script_args_at(const po::options_description &desc, int argc, char **argv) {
  for (int i = 1; i < argc; ++i) {
    bool value_in_token = false;
    const po::option_description *opt = exec_option(desc, argv[i], true, value_in_token);
    if (!opt)
      continue;
    if (opt->semantic()->max_tokens() > 0 && !value_in_token)
      ++i; // its value is the next token
    if (opt->long_name() == "file" || opt->long_name() == "expression")
      return std::min(i + 1, argc);
  }
  return argc;
}

static int cmd_exec(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc exec - run state_exec scripts\n\n"
      "Executes a state_exec (Scheme-like) script against the local state\n"
      "tree. The script can read/write state values, perform computations,\n"
      "and interact with the CVC data model.\n\n"
      "Examples:\n"
      "  cvc exec -e '(+ 1 2 3)'\n"
      "  cvc exec -f script.sx\n"
      "  cvc exec -f script.clew                (a *.clew file is read as clew, docs/CLEW.md)\n"
      "  cvc exec -e '(<- @scene.camera.x 1.5)'  (the script reads and writes the state tree)\n"
      "  cvc exec --print clew -f script.sx    (the script written as clew; nothing runs)\n"
      "  cvc exec --print sexp -f script.clew  (and a clew script as s-expressions)\n"
      "  cvc exec --proc-allow 'git log -n {int}' -f s.sx  (a program s.sx may run: proc-run)\n"
      "  cvc exec -f filter.sx < in.txt > out.txt   (its read-line and print)\n"
      "  cvc exec -f greet.clew Ada --times 2   (the script's own arguments)\n\n"
      "Everything after -f FILE or -e TEXT is the script's: (state-data-get \"argv\") lists it,\n"
      "and (parse-args ...) checks it against the arguments the script declares, with --help\n"
      "and a usage (exit status 0) and an error for a bad one (exit status 2). This command's\n"
      "own options go before -f or -e.\n\n"
      "The script's stdin, stdout and stderr are this command's: print, eprint, read-line,\n"
      "and the msg verbs on \"stdin\", \"stdout\" and \"stderr\". stdin is read only once\n"
      "the script asks for it, a line at a time (--stdin bytes: in chunks). A print waits\n"
      "while stdout's reader is behind, and raises once that reader has gone (the exit\n"
      "status is then 1). Toward a terminal, control characters are written escaped (\\xNN)\n"
      "unless --stdio-raw; pipes and files get every byte as it was written. The run ends\n"
      "when every process has ended, or when those left wait for what nothing can send: each\n"
      "is said on stderr, and the status is 1 if the script's own process is one. A read of\n"
      "stdin is never one of them: input, or its end, can still come.\n");
  desc.add_options()("help,h", "show help")("expression,e", po::value<std::string>(),
                                            "expression to evaluate")(
      "file,f", po::value<std::string>(), "script file to execute")(
      "max-steps", po::value<uint64_t>()->default_value(0), "max steps (0 = unlimited)")(
      "max-time", po::value<double>()->default_value(0.0), "max time in seconds (0 = unlimited)")(
      "name,n", po::value<std::string>()->default_value("cli"), "process name")(
      "coverage", po::value<std::string>(),
      "DSL coverage: write an ari-coverage/1 shard into DIR (CVC_ARI_COVERAGE=DIR does too); "
      "cvc coverage report adds shards up")(
      "dialect", po::value<std::string>(),
      "how the script is written: sexp or clew (docs/CLEW.md); by default a file named *.clew "
      "is clew and anything else s-expressions")(
      "print", po::value<std::string>(),
      "write the script to stdout as sexp or clew (docs/CLEW.md), instead of running it, with "
      "its comments where they were")(
      "width", po::value<std::size_t>()->default_value(96),
      "with --print: the columns a line may take before a list breaks")(
      "stdin", po::value<std::string>()->default_value("lines"),
      "how the script's stdin comes: lines (a string a line; read-line drops its line end, and "
      "msg-recv keeps it) or bytes (bytes, in chunks of at most 64 KiB)")(
      "stdio-raw", po::bool_switch(),
      "write control characters to a terminal as they are (by default they are escaped there, "
      "as \\xNN)");
  // ARIADNE_STDIO.md 5.10 the programs the script may run with (proc-run), as Ariadne's hosts take
  // them (proc_host.h): none without one of these.
  po::options_description proc("Programs (proc-run)");
  for (const char *f : cvc::ariadne::kProcValueFlags)
    proc.add_options()(f + 2, po::value<std::vector<std::string>>()->composing());
  proc.add_options()(cvc::ariadne::kProcAllowAnyFlag + 2, po::bool_switch());
  desc.add(proc);

  // The script's own arguments follow it, and go to it, not to this command.
  const int script_args_at = exec_script_args_at(desc, argc, argv);
  cvc::ariadne::ScriptArgs script_args;
  script_args.argv.assign(argv + script_args_at, argv + argc);

  po::variables_map vm;
  po::store(po::command_line_parser(script_args_at, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n" << cvc::ariadne::proc_flags_help();
    return 0;
  }
  po::notify(vm);

  if (!vm.count("expression") && !vm.count("file"))
    throw std::runtime_error("Either -e <expression> or -f <file> is required");
  const std::string stdin_mode = vm["stdin"].as<std::string>();
  if (stdin_mode != "lines" && stdin_mode != "bytes")
    throw std::runtime_error("--stdin takes lines or bytes, not " + stdin_mode);
  script_args.invocation = vm.count("file") ? "cvc exec -f " + vm["file"].as<std::string>()
                                            : std::string("cvc exec -e <expression>");

  cvc::ariadne::ProcHostConfig proc_config;
  proc_config.allow_any = vm[cvc::ariadne::kProcAllowAnyFlag + 2].as<bool>();
  for (const char *f : cvc::ariadne::kProcValueFlags)
    if (vm.count(f + 2))
      for (const std::string &v : vm[f + 2].as<std::vector<std::string>>())
        if (std::string why = cvc::ariadne::apply_proc_flag(proc_config, f, v); !why.empty())
          throw std::runtime_error(why);

  // DSL coverage (ACV-3): --coverage DIR, else CVC_ARI_COVERAGE. Off, nothing below is made.
  std::string coverage_dir = vm.count("coverage") ? vm["coverage"].as<std::string>() : "";
  if (coverage_dir.empty())
    if (const char *env = std::getenv(cvc::state_exec::kCoverageEnv))
      coverage_dir = env;

  std::string script;
  if (vm.count("file")) {
    std::ifstream f(vm["file"].as<std::string>());
    if (!f)
      throw std::runtime_error("Cannot read file: " + vm["file"].as<std::string>());
    script = std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  } else {
    script = vm["expression"].as<std::string>();
  }

  // How the script is written: --dialect, else clew for a *.clew file, else s-expressions.
  const auto dialect_named = [](const std::string &option, const std::string &name) {
    if (name == "clew")
      return cvc::state_exec::text_dialect::clew;
    if (name != "sexp")
      throw std::runtime_error(option + " takes sexp or clew, not " + name);
    return cvc::state_exec::text_dialect::sexp;
  };
  cvc::state_exec::text_dialect dialect = cvc::state_exec::text_dialect::sexp;
  if (vm.count("dialect"))
    dialect = dialect_named("--dialect", vm["dialect"].as<std::string>());
  else if (vm.count("file") &&
           std::filesystem::path(vm["file"].as<std::string>()).extension() == ".clew")
    dialect = cvc::state_exec::text_dialect::clew;

  if (vm.count("print")) {
    cvc::state_exec::print_options popts;
    popts.dialect = dialect_named("--print", vm["print"].as<std::string>());
    popts.width = vm["width"].as<std::size_t>();
    std::cout << cvc::state_exec::convert_source(script, dialect, popts);
    return 0;
  }

  // The registry outlives the scheduler, which merges its counts into it as it goes.
  std::unique_ptr<cvc::state_exec::coverage_registry> coverage;
  if (!coverage_dir.empty()) {
    coverage = std::make_unique<cvc::state_exec::coverage_registry>();
    // A script file's forms are keyed by where they are written; an expression is anonymous.
    if (vm.count("file")) {
      const std::string file = vm["file"].as<std::string>();
      std::error_code ec;
      const std::filesystem::path p =
          std::filesystem::weakly_canonical(std::filesystem::absolute(file, ec), ec);
      coverage->add_text(script, coverage->add_origin({ec ? file : p.generic_string(), 1, 1,
                                                       cvc::state_exec::source_style::none, ""}));
    }
  }

  // The script gets the state intrinsics over this app's tree (state-ref, state-set, @path and
  // its <- place, ...), as an Ariadne program does. They outlive the scheduler's processes.
  cvc::state_exec::memory_tracker tracker;
  cvc::state_exec::intrinsics_context ictx;
  cvc::state_exec::scheduler sched;
  ictx.sched = &sched;
  ictx.root = &cvc::state::instance(app);
  ictx.tracker = &tracker;
  // A placeholder: the intrinsics reach the running process through sched.current_process().
  ictx.proc = cvc::state_exec::make_process();
  ictx.proc->status = cvc::state_exec::process_status::ready;
  // A spawned child gets the intrinsics too, over a frozen base of builtins (make_spawn_context's
  // default), as a host's children do: it can send messages, and siblings share no scope, so a
  // program can snapshot and restore one (docs/STATE_EXEC_DEVELOPER_GUIDE.md 9).
  ictx.spawn_context = cvc::state_exec::make_spawn_context();
  sched.set_watch_root(&cvc::state::instance(app));
  sched.set_id("exec");
  sched.load_settings();
  if (coverage)
    sched.set_coverage(coverage.get());

  cvc::state_exec::execute_options opts;
  opts.name = vm["name"].as<std::string>();
  opts.max_steps = vm["max-steps"].as<uint64_t>();
  opts.max_time = vm["max-time"].as<double>();
  opts.dialect = dialect;
  opts.env = cvc::state_exec::builtins::make_default_environment();
  cvc::state_exec::register_intrinsics(opts.env, &ictx);
  // The script's command line (script_args.h): argv on the tree before it runs, and parse-args.
  cvc::ariadne::publish_script_argv(app, script_args);
  cvc::ariadne::bind_parse_args(app, opts.env, sched, script_args);

  // The script's stdin, stdout and stderr are this command's fds 0, 1 and 2 (IO-2d): the edge
  // reads and writes them on its own threads, the pump moves messages between it and the three
  // keys, and every process the script starts takes the binding with it. What this command says
  // itself goes through the edge too, after what the script wrote. SIGPIPE is ignored meanwhile:
  // a reader that has gone is an error on the write (the edge's writer holds it in its own mask
  // as well), and proc-run's programs start with it back at its default (IO-9a).
#if defined(SIGPIPE)
  struct sigpipe_ignored {
    void (*old)(int) = std::signal(SIGPIPE, SIG_IGN);
    ~sigpipe_ignored() {
      if (old != SIG_ERR)
        std::signal(SIGPIPE, old);
    }
  } sigpipe_guard;
#endif
  cvc::state_exec::stdio_edge_options edge_options;
  edge_options.raw = vm["stdio-raw"].as<bool>();
  edge_options.stdin_bytes = stdin_mode == "bytes";
  cvc::state_exec::stdio_edge edge(edge_options);
  cvc::state_exec::stdio_pump pump(sched, {"stdin", "stdout", "stderr"});
  opts.stdio = pump.binding();
  using cvc::state_exec::stdio_name;
  const auto say = [&edge](const std::string &line) { edge.write(stdio_name::err, line + "\n"); };

  // proc-run (ARIADNE_STDIO.md 5.10), when a flag allows a program: added over the script's env
  // above (the default and the state intrinsics), run inline on this scheduler (its call parks the
  // script until the program ends). The warnings for --proc-allow-any and `*` lines, now and at
  // the end.
  cvc::state_exec::async_host proc_async(&sched);
  const std::string proc_document =
      vm.count("file") ? vm["file"].as<std::string>() : std::string("the script");
  std::vector<std::string> proc_warned;
  if (proc_config.enabled()) {
    if (std::string why = cvc::ariadne::enable_proc(app, proc_config); !why.empty())
      throw std::runtime_error(why);
    proc_warned =
        cvc::ariadne::proc_warnings(cvc::ariadne::proc_host_status(app), "cvc exec", proc_document);
    for (const std::string &w : proc_warned)
      say(w);
    edge.flush(); // before anything the script writes
    opts.env = cvc::state_exec::environment::extend(opts.env);
    cvc::ariadne::bind_proc_verbs(app, opts.env, proc_async, opts.name);
  }

  int pid = sched.execute(script, opts);

  // Run until no process can go on: every one has ended, or those left wait, with no time limit,
  // for what nothing can bring. This command has no other thread that sends, so a msg-recv that
  // nothing sends to would wait forever: the run ends there instead, and says so below. The edge
  // ends some waits itself (stdio_pump::waits_on_edge), and the run waits for those: a read of
  // stdin (a line, or the input's end) and a print parked on a full stdout or stderr (room, or
  // the reader gone). A sleeper's or a timed wait's deadline is waited for too.
  cvc::state_exec::run_with_stdio(sched, pump, edge, nullptr, [&sched, &pump] {
    for (const cvc::state_exec::process_info &p : sched.list_processes())
      if (pump.waits_on_edge(p))
        return false;
    return true;
  });
  // parse-args ended the run (script_args.h): --help, its usage on stdout and exit status 0; or
  // arguments that don't match, the errors and the usage on stderr and status 2, as ari says a
  // document's. The processes it killed are not reported below.
  std::optional<int> args_status;
  if (const std::optional<cvc::ariadne::ScriptArgs::Exit> &exit = script_args.exit) {
    if (exit->help) {
      edge.write(stdio_name::out, exit->usage);
      args_status = 0;
    } else {
      edge.flush(); // what the script wrote before it, first
      say("cvc exec: " + proc_document + ": " + exit->what);
      // An option of this command's own after the script went to the script.
      for (const std::string &a : script_args.argv) {
        if (a == "--")
          break;
        bool value_in_token = false;
        if (a.rfind("--", 0) == 0 && exec_option(desc, a, false, value_in_token)) {
          say("cvc exec: note: '" + a.substr(0, a.find('=')) +
              "' comes after the script, so the script gets it, not cvc exec; put cvc "
              "exec's own options before -f or -e");
          break;
        }
      }
      edge.write(stdio_name::err, "\n" + exit->usage);
      args_status = 2;
    }
  }
  auto result = sched.get_result(pid);
  if (result) {
    std::string output = cvc::state_exec::to_string(*result);
    if (!output.empty() && output != "nil")
      edge.write(stdio_name::out, output + "\n");
  }
  // The script's output and its result are written before anything is said on stderr: with
  // 2>&1, the edge keeps order within stdout and within stderr, not across them.
  edge.flush();

  auto info = sched.get_process_info(pid);
  if (proc_config.enabled()) { // the exit summary: the warnings again, and the starts counted
    for (const std::string &w : proc_warned)
      say(w);
    say("cvc exec: " + proc_document + ": " +
        cvc::ariadne::proc_starts_line(cvc::ariadne::proc_host_status(app)));
  }
  if (coverage) {
    sched.merge_coverage();
    cvc::state_exec::coverage_file shard = cvc::state_exec::dsl_shard(*coverage, "cvc");
    std::string error;
    if (cvc::state_exec::write_shard(coverage_dir, shard, &error).empty())
      say("cvc exec: coverage: " + error);
  }
  // stdout's reader left before everything was written: what was left is lost, and a status of 0
  // becomes 1.
  const auto stdout_lost = [&] {
    edge.flush();
    return edge.gone(stdio_name::out);
  };
  const std::string lost_line =
      "cvc exec: stdout: its reader has gone, and what was left to write is lost";
  if (args_status) {
    if (*args_status == 0 && stdout_lost()) {
      say(lost_line);
      args_status = 1;
    }
    edge.shutdown();
    return *args_status;
  }
  // The script's other processes (its forks): an error one didn't catch, or a limit that killed
  // it, is said on stderr as the script's own is, but leaves the exit status alone. A kill that a
  // program asked for ((kill pid)) is not reported, nor the end of a process snapshot moved.
  const std::vector<cvc::state_exec::process_info> procs = sched.list_processes();
  for (const cvc::state_exec::process_info &p : procs) {
    if (p.pid == pid || !p.exit_error)
      continue;
    if (p.status == cvc::state_exec::process_status::failed)
      say("cvc exec: process " + std::to_string(p.pid) + " failed: " + *p.exit_error);
    else if (p.status == cvc::state_exec::process_status::killed &&
             *p.exit_error != "killed_by_user" && *p.exit_error != "SIGKILL" &&
             *p.exit_error != cvc::state_exec::kMovedExitError)
      say("cvc exec: process " + std::to_string(p.pid) + " was killed: " + *p.exit_error);
  }
  // Then each process the run left waiting (for a message or a lock, with no time limit), which
  // nothing could wake: the script's own one means it never finished, and the exit status is 1.
  bool script_waits = false;
  for (const cvc::state_exec::process_info &p : procs) {
    if (p.status != cvc::state_exec::process_status::waiting)
      continue;
    say("cvc exec: process " + std::to_string(p.pid) + " waits for " +
        p.waiting_on.value_or(std::string("something")) + ", and nothing can wake it");
    script_waits = script_waits || p.pid == pid;
  }
  // An error the script didn't catch, or a limit that killed it: said on stderr, and the exit
  // status is 1.
  int status = script_waits ? 1 : 0;
  const bool script_failed = info && (info->status == cvc::state_exec::process_status::failed ||
                                      info->status == cvc::state_exec::process_status::killed);
  if (script_failed) {
    say("cvc exec: " + (info->exit_error ? *info->exit_error
                        : info->status == cvc::state_exec::process_status::failed
                            ? std::string("the script failed")
                            : std::string("the script was killed")));
    status = 1;
  }
  // A print raised when stdout's reader left, and a script that didn't catch it has said so; one
  // that did, or a result line that found the reader gone, is said here.
  if (stdout_lost()) {
    if (!script_failed)
      say(lost_line);
    status = 1;
  }
  edge.shutdown();
  return status;
}

// ---------------------------------------------------------------------------
// Coverage — the shards cvc exec --coverage (and Ariadne's hosts) write, reported
// ---------------------------------------------------------------------------

static int cmd_coverage(cvc::app &, int argc, char **argv) {
  // argv[0] is the command's own name: the arguments follow it.
  const std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
  return cvc::ariadne::coverage_command(args, "cvc");
}

// ---------------------------------------------------------------------------
// State tree commands — get/set/list/export
// ---------------------------------------------------------------------------

static int cmd_state(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc state - query and modify the state tree\n\n"
                               "Operations:\n"
                               "  get <path>            get state value at path\n"
                               "  set <path> <value>    set state value at path\n"
                               "  list [path]           list children of a state node\n"
                               "  json [path]           export subtree as JSON\n"
                               "  delete <path>         delete a state node\n");
  desc.add_options()("help,h", "show help")("op", po::value<std::string>()->required(),
                                            "operation: get, set, list, json, delete")(
      "path", po::value<std::string>()->default_value(""), "state path (dot-separated)")(
      "value", po::value<std::string>(), "value to set (for 'set' operation)")(
      "args", po::value<std::vector<std::string>>(), "additional arguments");

  po::positional_options_description pos;
  pos.add("op", 1).add("path", 1).add("value", 1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto &root = cvc::state::instance(app);
  std::string op = vm["op"].as<std::string>();
  std::string path = vm["path"].as<std::string>();

  if (op == "get") {
    if (path.empty())
      throw std::runtime_error("Path required for 'get'");
    auto &node = root(path);
    if (!node.initialized())
      throw std::runtime_error("State path not initialized: " + path);
    std::cout << node.value() << "\n";
  } else if (op == "set") {
    if (path.empty())
      throw std::runtime_error("Path required for 'set'");
    if (!vm.count("value"))
      throw std::runtime_error("Value required for 'set'");
    root(path).value(vm["value"].as<std::string>());
    std::cout << "Set " << path << " = " << vm["value"].as<std::string>() << "\n";
  } else if (op == "list") {
    auto &node = path.empty() ? root : root(path);
    auto children = node.children();
    for (auto &child : children)
      std::cout << child << "\n";
    if (children.empty())
      std::cout << "(no children)\n";
  } else if (op == "json") {
    auto &node = path.empty() ? root : root(path);
    std::cout << node.json() << "\n";
  } else if (op == "delete") {
    if (path.empty())
      throw std::runtime_error("Path required for 'delete'");
    // Touch with empty to mark; actual deletion depends on state impl
    root(path).value(std::string(""));
    std::cout << "Cleared " << path << "\n";
  } else {
    throw std::runtime_error("Unknown state operation: " + op +
                             " (use get, set, list, json, or delete)");
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Cluster status — admin report
// ---------------------------------------------------------------------------

static int cmd_cluster_status(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc cluster-status - display cluster health report\n\n"
                               "Starts a temporary session connected to a cluster and prints\n"
                               "the admin status report (peers, delegations, blob store, etc.).\n");
  desc.add_options()("help,h", "show help")("listen,l", po::value<std::string>()->required(),
                                            "listen address for temporary session")(
      "transport,t", po::value<std::string>()->default_value("grpc"), "transport: ipc or grpc")(
      "cluster-id", po::value<std::string>()->default_value("cvc_cluster"), "cluster identifier")(
      "seed,s", po::value<std::vector<std::string>>()->multitoken()->required(),
      "peer endpoint(s) to connect to")("auth-token", po::value<std::string>(), "bearer token");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::distributed_state_config cfg;
  cfg.cluster_id = vm["cluster-id"].as<std::string>();
  {
    // Node id must be a valid C identifier (state::isValidStateName forbids
    // '-'), so use an underscore separator.
    std::ostringstream oss;
    oss << "status_" << std::chrono::steady_clock::now().time_since_epoch().count();
    cfg.node_id = oss.str();
  }
  cfg.listen_address = vm["listen"].as<std::string>();
  std::string tstr = vm["transport"].as<std::string>();
  if (tstr == "ipc")
    cfg.transport = cvc::transport_kind::ipc;
  else if (tstr == "grpc")
    cfg.transport = cvc::transport_kind::grpc;
  else
    throw std::runtime_error("Unknown transport: " + tstr);
  cfg.seeds = vm["seed"].as<std::vector<std::string>>();
  cfg.mounts.push_back({"", cvc::sync_mode::read_only});
  if (vm.count("auth-token")) {
    std::string t = vm["auth-token"].as<std::string>();
    cfg.auth_expected_token = t;
    cfg.auth_outbound_token = t;
  }
  cfg.pump_interval_ms = 50;

  auto session = cvc::distributed_state_session::join(app, cfg);

  // Give the session a moment to sync
  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  auto &admin = session->admin();
  std::cout << admin.to_text() << "\n";

  auto status = session->status();
  std::cout << "Session status:\n"
            << "  running:     " << (status.running ? "yes" : "no") << "\n"
            << "  peers:       " << status.peer_count << "\n"
            << "  local seq:   " << status.local_sequence << "\n"
            << "  pump cycles: " << status.pump_cycles << "\n";

  session->stop();
  return 0;
}

// ---------------------------------------------------------------------------
// Process listing (state_exec scheduler)
// ---------------------------------------------------------------------------

static int cmd_ps(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc ps - list running state_exec processes\n\n"
      "Shows processes managed by the local state_exec scheduler.\n"
      "Use with 'cvc serve --enable-exec' to see cluster-wide processes.\n");
  desc.add_options()("help,h", "show help");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }

  // Create a scheduler and report (useful mainly for embedded use;
  // in standalone mode there are no persistent processes)
  cvc::state_exec::scheduler sched;
  sched.set_watch_root(&cvc::state::instance(app));
  sched.set_id("ps");
  sched.load_settings();
  auto procs = sched.list_processes();
  if (procs.empty()) {
    std::cout << "No running processes.\n";
    return 0;
  }
  std::cout << std::left << std::setw(6) << "PID" << std::setw(16) << "NAME" << std::setw(12)
            << "STATUS" << std::setw(10) << "STEPS" << std::setw(10) << "TIME" << std::setw(10)
            << "MEM" << "\n";
  for (auto &p : procs) {
    const char *status_str = "unknown";
    switch (p.status) {
    case cvc::state_exec::process_status::ready:
      status_str = "ready";
      break;
    case cvc::state_exec::process_status::running:
      status_str = "running";
      break;
    case cvc::state_exec::process_status::paused:
      status_str = "paused";
      break;
    case cvc::state_exec::process_status::waiting:
      status_str = "waiting";
      break;
    case cvc::state_exec::process_status::terminated:
      status_str = "done";
      break;
    case cvc::state_exec::process_status::killed:
      status_str = "killed";
      break;
    }
    std::cout << std::left << std::setw(6) << p.pid << std::setw(16) << p.name << std::setw(12)
              << status_str << std::setw(10) << p.step_count << std::setw(10) << std::fixed
              << std::setprecision(2) << p.elapsed_time << std::setw(10) << p.current_memory
              << "\n";
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Jobs (cvc/core/jobs.h; TEXMOL-F2DOCK-ARISRV-ROADMAP.md row J0)
// ---------------------------------------------------------------------------

static const char *job_state_word(cvc::job_state s) { return cvc::to_string(s); }

static int cmd_jobs(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc jobs - the job layer's kinds and a store's records (cvc/core/jobs.h)\n\n"
      "Operations:\n"
      "  kinds              the kinds this build can run, with their inputs and parameters\n"
      "  list               a store's records, newest first\n"
      "  show <id>          one record in full\n"
      "  result <id>        its summary, or one page with --page\n"
      "  forget <id>        take it out of the store\n\n"
      "A job runs inside an app: a document's (jobs.submit ...), or a server's submit call. This\n"
      "process has no jobs of its own, so every operation but `kinds` reads a store directory\n"
      "(--store, or CVC_JOB_STORE).\n\n"
      "  cvc jobs kinds\n"
      "  cvc jobs list --store ~/.cvc/jobs --state failed\n"
      "  cvc jobs result j7 --page 0 --store ~/.cvc/jobs\n");
  std::string op, id, store_dir, kind, owner, room, state;
  int page = -1;
  std::size_t limit = 0;
  // clang-format off
  desc.add_options()
    ("help,h", "show help")
    ("op", po::value<std::string>(&op)->required(), "kinds, list, show, result or forget")
    ("id", po::value<std::string>(&id), "show, result, forget: the job's id")
    ("store", po::value<std::string>(&store_dir), "the store's directory (default: $CVC_JOB_STORE)")
    ("kind", po::value<std::string>(&kind), "list: only this kind")
    ("owner", po::value<std::string>(&owner), "list: only this owner")
    ("room", po::value<std::string>(&room), "list: only this room")
    ("state", po::value<std::string>(&state), "list: queued, running, done, cancelled or failed")
    ("limit", po::value<std::size_t>(&limit)->default_value(0), "list: at most this many (0: all)")
    ("page", po::value<int>(&page)->default_value(-1), "result: the page, counting from 0 (default: the summary)");
  // clang-format on
  po::positional_options_description pos;
  pos.add("op", 1).add("id", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::register_default_job_kinds(app);

  if (op == "kinds") {
    const std::vector<std::string> names = cvc::job_kind_names(app);
    std::cout << std::left << std::setw(34) << "KIND" << std::setw(8) << "INPUTS" << "PARAMETERS"
              << "\n";
    for (const std::string &name : names) {
      const std::shared_ptr<const cvc::job_kind> k = cvc::find_job_kind(app, name);
      std::cout << std::left << std::setw(34) << name << std::setw(8) << k->inputs
                << (k->params ? k->params->name : std::string("(none)")) << "\n";
    }
    std::cout << names.size() << " kinds\n";
    return 0;
  }

  if (store_dir.empty())
    if (const char *from_env = std::getenv("CVC_JOB_STORE"))
      store_dir = from_env;
  if (store_dir.empty()) {
    std::cerr << "cvc jobs " << op
              << ": this process has no jobs of its own; pass --store DIR (or set CVC_JOB_STORE) "
                 "to read a store a running app wrote\n";
    return 1;
  }
  auto store = std::make_shared<cvc::file_job_store>(store_dir);
  cvc::job_service &svc = cvc::jobs(app);
  svc.store(store);
  if (store->skipped() > 0)
    std::cerr << "warning: " << store->skipped() << " record(s) in " << store_dir
              << " could not be read\n";

  if (op == "list") {
    cvc::job_filter f;
    f.kind = kind;
    f.owner = owner;
    f.room = room;
    f.limit = limit;
    if (!state.empty()) {
      f.state = cvc::job_state_from_string(state);
      if (!f.state) {
        std::cerr << "cvc jobs list: --state " << state
                  << " is no state (queued, running, done, cancelled, failed)\n";
        return 1;
      }
    }
    const std::vector<cvc::job_record> records = svc.list(f);
    std::cout << std::left << std::setw(8) << "ID" << std::setw(26) << "KIND" << std::setw(11)
              << "STATE" << std::setw(9) << "PROGRESS" << std::setw(7) << "PAGES" << "OWNER"
              << "\n";
    for (const cvc::job_record &r : records) {
      std::ostringstream progress;
      progress << std::fixed << std::setprecision(0) << r.progress * 100.0 << "%";
      std::cout << std::left << std::setw(8) << r.id << std::setw(26) << r.kind << std::setw(11)
                << job_state_word(r.state) << std::setw(9) << progress.str() << std::setw(7)
                << r.pages << r.owner << "\n";
    }
    std::cout << records.size() << " job(s)\n";
    return 0;
  }

  if (id.empty()) {
    std::cerr << "cvc jobs " << op << ": takes a job's id\n";
    return 1;
  }

  if (op == "show") {
    const std::optional<cvc::job_record> r = svc.record(id);
    if (!r) {
      std::cerr << "cvc jobs show: " << store_dir << " holds no job " << id << "\n";
      return 1;
    }
    std::cout << "id:        " << r->id << "\n"
              << "kind:      " << r->kind << "\n"
              << "state:     " << job_state_word(r->state) << "\n"
              << "phase:     " << r->phase << "\n"
              << "progress:  " << std::fixed << std::setprecision(1) << r->progress * 100.0 << "%\n"
              << "owner:     " << r->owner << "\n"
              << "room:      " << r->room << "\n"
              << "created:   " << r->created_ms << " ms\n"
              << "started:   " << r->started_ms << " ms\n"
              << "finished:  " << r->finished_ms << " ms\n"
              << "work:      " << r->work_ms << " ms\n"
              << "pages:     " << r->pages << " (" << r->pages_stored << " stored)\n";
    if (!r->error.empty())
      std::cout << "error:     " << r->error << "\n";
    if (!r->summary_text.empty())
      std::cout << "summary:   " << r->summary_text << "\n";
    return 0;
  }

  if (op == "result") {
    if (page < -1) {
      std::cerr << "cvc jobs result: --page counts from 0\n";
      return 2;
    }
    if (!svc.record(id)) {
      std::cerr << "cvc jobs result: " << store_dir << " holds no job " << id << "\n";
      return 1;
    }
    const cvc::state_exec::value_t value =
        page < 0 ? svc.summary(id) : svc.page(id, static_cast<std::size_t>(page));
    if (value.is_nil()) {
      std::cerr << "cvc jobs result: " << id
                << (page < 0 ? " has no summary" : " has no page " + std::to_string(page))
                << " in this store\n";
      return 1;
    }
    cvc::state_exec::print_options popts;
    popts.strict = false;
    std::cout << cvc::state_exec::print_source(value, popts) << "\n";
    return 0;
  }

  if (op == "forget") {
    if (!svc.forget(id)) {
      std::cerr << "cvc jobs forget: " << store_dir << " holds no job " << id << "\n";
      return 1;
    }
    std::cout << "forgot " << id << "\n";
    return 0;
  }

  std::cerr << "cvc jobs: " << op << " is no operation (kinds, list, show, result, forget)\n";
  return 1;
}

// ---------------------------------------------------------------------------
// XMLRPC commands (conditional)
// ---------------------------------------------------------------------------

#ifdef USING_XMLRPC
#include <cvc/state/state.h>

static int cmd_server(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc server - start XMLRPC server");
  desc.add_options()("help,h", "show help")(
      "port,p", po::value<int>()->default_value(cvc::XMLRPC_DEFAULT_PORT), "server port");

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  int port = vm["port"].as<int>();
  cvc::state::instance(app)("__system.xmlrpc.port").value(port);
  cvc::state::instance(app)("__system.xmlrpc").value(int(1));
  app.wait();
  return 0;
}

static int cmd_client(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc client - call XMLRPC method on remote server");
  desc.add_options()("help,h", "show help")("host", po::value<std::string>()->required(),
                                            "host:port")(
      "method", po::value<std::string>()->required(), "RPC method name")(
      "args", po::value<std::vector<std::string>>()->multitoken(), "method arguments");

  po::positional_options_description pos;
  pos.add("host", 1).add("method", 1).add("args", -1);

  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  std::vector<std::string> rpc_args;
  if (vm.count("args"))
    rpc_args = vm["args"].as<std::vector<std::string>>();
  std::string result =
      cvc::rpc(app, vm["host"].as<std::string>(), vm["method"].as<std::string>(), rpc_args);
  if (!result.empty())
    std::cout << result << "\n";
  return 0;
}
#endif // USING_XMLRPC

// ===========================================================================
// VolUtils capability wrappers (issue #123)
//
// Part A — expose existing libcvc capabilities as `cvc` subcommands: the noise
// filters (voxels.h), arbitrary resample-to-dims (volume::resize), the trivial
// volume-op wrappers (volume_ops.h), and variable/timestep extraction.  Region-
// restricted stats is wired into `stats --region` above.  Part B novel bit:
// `compare` — a voxel abs-diff pass/fail with a nonzero exit code, the CI-checker
// contract that the similarity-scored `ssim` does not provide.
// ===========================================================================

// ── Filters (voxels.h; legacy VolUtils defaults) ──

static int cmd_bilateral(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc bilateral - edge-preserving bilateral noise filter");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "radiometric", po::value<double>()->default_value(200.0),
      "radiometric sigma")("spatial", po::value<double>()->default_value(1.5), "spatial sigma")(
      "radius", po::value<unsigned int>()->default_value(2), "filter radius in voxels");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  vol.bilateralFilter(vm["radiometric"].as<double>(), vm["spatial"].as<double>(),
                      vm["radius"].as<unsigned int>());
  vol.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_contrast(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc contrast - Zeyun's contrast enhancement");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "resistor", po::value<double>()->default_value(0.95), "resistor in [0, 1]");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  vol.contrastEnhancement(vm["resistor"].as<double>());
  vol.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_anisotropic(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc anisotropic - Zeyun's anisotropic diffusion (edge-preserving)");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "iterations,n", po::value<unsigned int>()->default_value(20), "diffusion iterations");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  vol.anisotropicDiffusion(vm["iterations"].as<unsigned int>());
  vol.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_gdtv(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc gdtv - Dr. Zhang's GDTV filter");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "q", po::value<double>()->default_value(1.5), "parameter q (nonlinearity)")(
      "lambda", po::value<double>()->default_value(0.3), "lambda (data fidelity)")(
      "iterations,n", po::value<unsigned int>()->default_value(3),
      "filter iterations")("neighbours", po::value<unsigned int>()->default_value(0),
                           "neighbourhood mode (0 = 6-neighbour)");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  vol.gdtvFilter(vm["q"].as<double>(), vm["lambda"].as<double>(),
                 vm["iterations"].as<unsigned int>(), vm["neighbours"].as<unsigned int>());
  vol.write(vm["output"].as<std::string>());
  return 0;
}

// ── The filter jobs (cvc/volume/volume_filter.h; VOLROVER-TEXMOL-APPS-ROADMAP.md V0) ──
//
// The four filters above through cvc::volume_filter_stepper, the resumable form the DSL's
// volume.filter, pycvc and Ariadne's volume_filters component run: flags and defaults from the
// parameter table (VolumeRover2's dialogs' defaults), every value in the volume's own voxel type.
// The legacy commands keep VolUtils' flags and defaults.

static int cmd_filter(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc filter - VolumeRover2's volume filters (bilateral, contrast, anisotropic, gdtv) as a "
      "resumable job\n\n"
      "--filter picks one; each reads only its own flags. The defaults are VolumeRover2's "
      "dialogs'. "
      "Each value is written in the input's voxel type, and the result equals the legacy commands' "
      "(bilateral, contrast, anisotropic, gdtv) voxel for voxel, but bilateral's on a type other "
      "than float and double, which the legacy writes as bytes.\n\n"
      "Examples:\n"
      "  cvc filter ct.rawiv smooth.rawiv --filter anisotropic --anisotropic-iterations 10\n"
      "  cvc filter ct.rawiv tv.rawiv --filter gdtv --gdtv-exponent 1 --gdtv-iterations 3\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("seconds", po::value<double>()->default_value(0.0),
                            "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::volume_filter_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::volume_filter_params> pr =
      cvc::params_from_options<cvc::volume_filter_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc filter: " + pr.message());

  const std::string output = vm["output"].as<std::string>();
  auto in = std::make_shared<cvc::volume>(app);
  in->read(vm["input"].as<std::string>());
  cvc::volume_filter_stepper stepper(in, pr.value);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(65536)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc filter: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  const std::shared_ptr<const cvc::volume> out = stepper.take();
  cvc::volume result(*out);
  result.write(output);
  std::cout << "Wrote " << output << ": " << stepper.status() << "\n";
  return 0;
}

// ── Arbitrary resample-to-dims (volume::resize) ──

static int cmd_resize(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc resize - resample a volume to new voxel dimensions");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(), "output volume file")(
      "dims,d", po::value<std::vector<cvc::uint64>>()->multitoken()->required(),
      "target dimensions: X Y Z");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto d = vm["dims"].as<std::vector<cvc::uint64>>();
  if (d.size() != 3)
    throw std::runtime_error("resize requires exactly 3 dimensions: --dims X Y Z");

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  vol.resize(cvc::dimension(d[0], d[1], d[2]));
  vol.write(vm["output"].as<std::string>());
  return 0;
}

// ── Trivial op wrappers (volume_ops.h) ──

static int cmd_difference(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc difference - absolute difference |a - b| of two volumes");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two input volume files")("output,o", po::value<std::string>()->required(),
                                "output volume file");
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 2)
    throw std::runtime_error("difference requires exactly 2 input files");

  cvc::volume a(app), b(app);
  a.read(inputs[0]);
  b.read(inputs[1]);
  cvc::vol_difference(a, b).write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_clamp_min(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc clamp-min - raise voxels below a floor up to that floor");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("min,m", po::value<double>()->required(), "minimum value floor");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::vol_clamp_min(vol, vm["min"].as<double>()).write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_average(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc average - element-wise average of N volumes (pairwise fold)");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two or more input volume files")("output,o", po::value<std::string>()->required(),
                                        "output volume file");
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() < 2)
    throw std::runtime_error("average requires at least 2 input files");

  cvc::volume acc(app);
  acc.read(inputs[0]);
  // N-way fold over the pairwise vol_average, matching the legacy VolUtils
  // behaviour: acc <- avg(acc, next) for each subsequent input.
  for (std::size_t i = 1; i < inputs.size(); ++i) {
    cvc::volume next(app);
    next.read(inputs[i]);
    acc = cvc::vol_average(acc, next);
  }
  acc.write(vm["output"].as<std::string>());
  return 0;
}

static int cmd_extract(cvc::app &app, int argc, char **argv) {
  po::options_description desc("cvc extract - extract a variable/timestep from a multi-var volume");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume file")(
      "output,o", po::value<std::string>()->required(),
      "output volume file")("var", po::value<unsigned int>()->default_value(0), "variable index")(
      "time,t", po::value<unsigned int>()->default_value(0), "timestep index");
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>(), vm["var"].as<unsigned int>(),
           vm["time"].as<unsigned int>());
  vol.write(vm["output"].as<std::string>());
  return 0;
}

// ── compare (Part B): voxel abs-diff pass/fail with a nonzero exit code ──

static int cmd_compare(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc compare - exact voxel comparison; exits nonzero on any mismatch");
  desc.add_options()("help,h", "show help")(
      "input,i", po::value<std::vector<std::string>>()->multitoken()->required(),
      "two input volume files")("tolerance,t", po::value<double>()->default_value(0.0),
                                "max allowed absolute per-voxel difference");
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  auto inputs = vm["input"].as<std::vector<std::string>>();
  if (inputs.size() != 2)
    throw std::runtime_error("compare requires exactly 2 input files");

  cvc::volume a(app), b(app);
  a.read(inputs[0]);
  b.read(inputs[1]);

  if (a.voxel_dimensions() != b.voxel_dimensions()) {
    std::cerr << "MISMATCH: dimensions differ (" << a.XDim() << "x" << a.YDim() << "x" << a.ZDim()
              << " vs " << b.XDim() << "x" << b.YDim() << "x" << b.ZDim() << ")\n";
    return 1;
  }

  const double tol = vm["tolerance"].as<double>();
  cvc::uint64 mismatches = 0;
  double max_diff = 0.0;
  for (cvc::uint64 k = 0; k < a.ZDim(); ++k)
    for (cvc::uint64 j = 0; j < a.YDim(); ++j)
      for (cvc::uint64 i = 0; i < a.XDim(); ++i) {
        double diff = std::abs(a(i, j, k) - b(i, j, k));
        if (diff > max_diff)
          max_diff = diff;
        if (diff > tol)
          ++mismatches;
      }

  if (mismatches > 0) {
    std::cerr << std::setprecision(12) << "MISMATCH: " << mismatches
              << " voxel(s) exceed tolerance " << tol << " (max abs diff " << max_diff << ")\n";
    return 1;
  }
  std::cout << std::setprecision(12) << "OK: volumes match within tolerance " << tol
            << " (max abs diff " << max_diff << ")\n";
  return 0;
}

// ---------------------------------------------------------------------------
// Vehicle physics
// ---------------------------------------------------------------------------

static int cmd_plant_log(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc plant-log - nav driving physics vehicles on Jolt, logged for fitting a plant model\n\n"
      "Logs every vehicle tick by tick as a planar rigid body, cuts the runs into flights\n"
      "(flights.npy, meta.json; tools/liesphgp_pack.py packs them as a LieSPHGP dataset) and\n"
      "reports the dynamic single-track model's one-tick residual against them\n"
      "(residual.json). Scenes (cvc/physics/plant_log_scene.h):\n"
      "  swerve  open flat ground, each agent slaloming\n"
      "  city    the coef trainer's city, scaled to the vehicle\n"
      "  bundle  a cvc::world city bundle (--bundle DIR), driven on vehicle routes\n\n"
      "  cvc plant-log --vehicle humvee --scene swerve --seeds 100,101,102 --out runs/swerve\n");
  cvc::physics::plant_log_options o;
  std::string seeds = "100,101,102,103", steer = "actual", policy;
  desc.add_options()("help,h", "show help")("out,o", po::value<std::string>(&o.out)->required(),
                                            "output directory")(
      "vehicle", po::value<std::string>(&o.vehicle)->default_value(o.vehicle),
      "humvee or roboracer")("scene", po::value<std::string>(&o.scene)->default_value(o.scene),
                             "swerve, city or bundle")("bundle", po::value<std::string>(&o.bundle),
                                                       "city bundle directory (--scene bundle)")(
      "seeds", po::value<std::string>(&seeds)->default_value(seeds),
      "comma-separated seeds, one run per agent each")(
      "agents", po::value<int>(&o.agents)->default_value(o.agents),
      "vehicles per seed (< 0: 4 in swerve, 8 otherwise)")(
      "seconds", po::value<double>(&o.seconds)->default_value(o.seconds),
      "seconds per seed")("dt", po::value<double>(&o.dt)->default_value(o.dt),
                          "nav's tick, a whole number of 0.01 s physics steps")(
      "mu", po::value<double>(&o.mu)->default_value(o.mu), "the ground's friction")(
      "lateral-g", po::value<double>(&o.lateral_g)->default_value(o.lateral_g),
      "nav's corner cap in g (< 0: 0.9 in swerve, 0.5 otherwise)")(
      "flight-seconds", po::value<double>(&o.flight_seconds)->default_value(o.flight_seconds),
      "a flight's length")("stride-seconds",
                           po::value<double>(&o.stride_seconds)->default_value(o.stride_seconds),
                           "from one flight's start to the next's")(
      "steer", po::value<std::string>(&steer)->default_value(steer),
      "the steer input: actual (the road-wheel angle's mean over the tick) or command")(
      "nsub", po::value<int>(&o.nsub)->default_value(o.nsub),
      "residual substeps a tick (0: the physics steps a tick)")(
      "grid", po::value<int>(&o.grid)->default_value(o.grid),
      "bundle: grid cells a side")("inflate", po::value<int>(&o.inflate)->default_value(o.inflate),
                                   "bundle: obstacle inflation in cells")(
      "accel-margin", po::value<double>(&o.accel_margin)->default_value(o.accel_margin),
      "the share of the vehicle's acceleration nav plans with (<= 0: the plant's)")(
      "brake-margin", po::value<double>(&o.brake_margin)->default_value(o.brake_margin),
      "the share of its braking (<= 0: the plant's)")(
      "policy", po::value<std::string>(&policy), "a .cvcnav policy (default: the built-in one)")(
      "verbose", po::bool_switch(&o.verbose), "every agent's state every 5 s")(
      "samples", po::bool_switch(&o.samples), "also write samples.csv, every tick of every run")(
      "keep-contact", po::bool_switch(&o.keep_contact),
      "keep the flights with a contact or an impact, with a last column, the contact feature "
      "(the contacts the interval began; cut_flights says what a learned plant can learn from "
      "it)")(
      "wide", po::bool_switch(&o.wide),
      "flights.npy in the wide layout: also the attitude, the wheels' speeds, the pedals and the "
      "ledger's shaft and brake power (18 columns; meta.json's layout names them)")(
      "fit-dyn", po::bool_switch(&o.fit_dyn),
      "fit dyn_bike to every seed but the last and report the last")(
      "fit-power", po::bool_switch(&o.fit_power),
      "fit the power model (P8c) to the ledger of every seed but the last and report the last");

  po::variables_map vm;
  po::store(po::parse_command_line(argc, argv, desc), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  o.seeds.clear();
  std::stringstream ss(seeds);
  for (std::string t; std::getline(ss, t, ',');)
    o.seeds.push_back(static_cast<unsigned>(std::stoul(t)));
  if (steer == "actual")
    o.steer = cvc::physics::steer_input::actual;
  else if (steer == "command")
    o.steer = cvc::physics::steer_input::command;
  else
    throw std::invalid_argument("--steer is actual or command");
  o.resolve();
  o.report = stdout;
  const cvc::nav::coef_mlp net =
      policy.empty() ? cvc::nav::coef_mlp::default_biased() : cvc::nav::coef_mlp::load(policy);
  cvc::physics::write_plant_log(o, cvc::physics::drive_plant_log_scene(app, o, net));
  return 0;
}

// ── trace: an input trace (cvc.input_trace/v1), what it holds and whether it replays ──

static int cmd_trace(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc trace - an input trace (cvc.input_trace/v1, docs/INPUT_TRACE.md)\n\n"
      "Operations:\n"
      "  info <file>      what it holds: the world, the step, the span, the agents and their\n"
      "                   policies, and the inputs by key and verb\n"
      "  verify <file>    replay it headlessly (a kinematic cvc.nav.sim_world/v1 world) and\n"
      "                   compare every state hash it holds; exit 1 when the replay departs\n\n"
      "  cvc trace verify session.trace\n"
      "  cvc trace verify session.trace --policy 1=other.cvcnav   # another build of policy 1\n");
  std::string op, file;
  std::vector<std::string> policies;
  int threads = 0;
  desc.add_options()("help,h", "show help")("op", po::value<std::string>(&op)->required(),
                                            "info or verify")(
      "file", po::value<std::string>(&file)->required(), "the trace")(
      "policy", po::value<std::vector<std::string>>(&policies)->composing(),
      "verify: INDEX=FILE, a .cvcnav in place of the recorded policy INDEX (repeatable)")(
      "threads", po::value<int>(&threads)->default_value(0),
      "verify: threads a step runs on (0: the trace's)");
  po::positional_options_description pos;
  pos.add("op", 1).add("file", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  const cvc::input_trace t = cvc::input_trace::read(file);
  if (op == "info") {
    std::cout << cvc::describe(t);
    return 0;
  }
  if (op != "verify")
    throw std::runtime_error("Unknown trace operation: " + op + " (use info or verify)");
  cvc::nav::replay_options o;
  o.num_threads = threads;
  for (const std::string &p : policies) {
    const std::size_t eq = p.find('=');
    if (eq == std::string::npos || eq == 0 || eq + 1 == p.size())
      throw std::invalid_argument("--policy is INDEX=FILE, not " + p);
    o.policy_files[std::stoi(p.substr(0, eq))] = p.substr(eq + 1);
  }
  const cvc::nav::replay_result r = cvc::nav::replay_trace(app, t, o);
  std::cout << cvc::nav::describe(r);
  return r.matched ? 0 : 1;
}

// ── terrain: a generated world's identity (docs/roadmap/WORLD_IDENTITY.md) ──

static int cmd_terrain(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc terrain - a generated world's identity: its spec, its id and its digest; families,\n"
      "splits and sealed sets of worlds (docs/roadmap/WORLD_IDENTITY.md)\n\n"
      "Operations:\n"
      "  hash <spec.json>     the spec's id (the SHA-256 of its canonical bytes); --params reads "
      "a\n"
      "                       generated_world params JSON (a bundle's generator params) instead\n"
      "  resolve <id>         the spec of an id or an id prefix (at least 8 characters), from the\n"
      "                       --registry files\n"
      "  verify <id|spec>     make the world and print its digest and each layer's; exit 1 when\n"
      "                       --digest is given and differs\n"
      "  family <family>      its members, \"<index> <world id>\" a line (--range A..B for some;\n"
      "                       --specs for one spec a line, a registry file); --id prints the\n"
      "                       family's id. A family is a family file or cvc:<name>, one of\n"
      "                       libcvc's own (families)\n"
      "  families [name]      libcvc's own families: each name, id, seeds, ranges and base\n"
      "                       (--json: one JSON object a line); with a name, its file\n"
      "  split <split.json>   the split's id and each role's size, or --role R's world ids;\n"
      "                       --family F checks it against its family (needed to list a role of\n"
      "                       index ranges, unless the split's family is one of libcvc's own)\n"
      "  seal <manifest.json> write a cvc.world_manifest/1 into --store DIR; prints its digest\n"
      "  open <digest>        print a sealed manifest for --campaign NAME, logged in the store's\n"
      "                       open.log; a campaign's second open is refused unless --again\n\n"
      "  cvc terrain hash world.json\n"
      "  cvc terrain hash --params params.json --input building_library=buildings.glb\n"
      "  cvc terrain resolve ad2ab8577294 --registry worlds.jsonl\n"
      "  cvc terrain verify ad2ab8577294 --registry worlds.jsonl --digest <64 hex>\n"
      "  cvc terrain family family.json --range 1..100 --specs > worlds.jsonl\n"
      "  cvc terrain family cvc:town --range 100000..100031\n"
      "  cvc terrain families\n"
      "  cvc terrain split split.json --family family.json --role train\n"
      "  cvc terrain seal test.json --store /campaigns/sealed\n"
      "  cvc terrain open <64 hex> --store /campaigns/sealed --campaign spring-run\n");
  std::string op, what, expect, range, role, family_file, store, campaign;
  std::vector<std::string> registries, inputs;
  bool params = false, canonical = false, specs = false, family_id = false, again = false,
       json = false;
  desc.add_options()("help,h",
                     "show help")("op", po::value<std::string>(&op)->required(),
                                  "hash, resolve, verify, family, families, split, seal or open")(
      "what", po::value<std::string>(&what),
      "a spec, family, split or manifest file, cvc:<name>, an id or an id prefix, or a sealed "
      "digest")("params", po::bool_switch(&params),
                "hash/verify: the file is generated_world params JSON")(
      "input", po::value<std::vector<std::string>>(&inputs)->composing(),
      "NAME=PATH: an input file (building_library, terrain_file); repeatable")(
      "registry", po::value<std::vector<std::string>>(&registries)->composing(),
      "a JSON-lines file of specs (repeatable)")("digest", po::value<std::string>(&expect),
                                                 "verify: the digest the world must have")(
      "canonical", po::bool_switch(&canonical),
      "hash, family --id, split: also print the canonical bytes")(
      "range", po::value<std::string>(&range), "family: A..B, the members to list")(
      "specs", po::bool_switch(&specs), "family: print each member's spec, one a line")(
      "id", po::bool_switch(&family_id), "family: print the family's id")(
      "json", po::bool_switch(&json), "families: one JSON object a line")(
      "role", po::value<std::string>(&role),
      "split: list this role's world ids")("family", po::value<std::string>(&family_file),
                                           "split: the split's family (a file or cvc:<name>)")(
      "store", po::value<std::string>(&store), "seal/open: the sealed store's directory")(
      "campaign", po::value<std::string>(&campaign), "open: the campaign opening it")(
      "again", po::bool_switch(&again), "open: open it though the campaign has (logged)");
  po::positional_options_description pos;
  pos.add("op", 1).add("what", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  if (what.empty() && op != "families")
    throw std::invalid_argument("terrain " + op + " needs a file, an id or a digest");

  namespace w = cvc::world;
  std::map<std::string, std::string> paths; // name -> path
  for (const std::string &i : inputs) {
    const std::size_t eq = i.find('=');
    if (eq == std::string::npos || eq == 0 || eq + 1 == i.size())
      throw std::invalid_argument("--input is NAME=PATH, not " + i);
    paths[i.substr(0, eq)] = i.substr(eq + 1);
  }
  w::world_registry &reg = w::world_registry_of(app);
  for (const std::string &r : registries)
    reg.load_jsonl(r);

  const auto read_text = [](const std::string &file) {
    std::ifstream f(file, std::ios::binary);
    if (!f)
      throw std::runtime_error("cannot read " + file);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  };
  // A spec from a file (a spec, or params plus --input files), else an id from the registry.
  const auto spec_of_file = [&](const std::string &file) {
    const std::string text = read_text(file);
    if (!params)
      return w::world_spec_from_json(text);
    std::map<std::string, w::world_input> in;
    for (const auto &[name, path] : paths)
      in[name] = w::file_input(path);
    return w::world_spec_of(w::generated_world_params_from_json(text), in);
  };
  const auto looks_like_id = [](const std::string &s) {
    return s.size() >= 8 && s.size() <= 64 &&
           s.find_first_not_of("0123456789abcdef") == std::string::npos;
  };

  if (op == "hash") {
    const w::world_spec s = spec_of_file(what);
    std::cout << w::world_id(s) << "\n";
    if (canonical)
      std::cout << w::world_spec_canonical(s) << "\n";
    return 0;
  }
  if (op == "resolve") {
    std::cout << w::world_spec_json(w::resolve_world(app, what)) << "\n";
    return 0;
  }
  if (op == "families") {
    if (what.empty()) {
      std::cout << w::world_families_listing(json);
      return 0;
    }
    w::world_family_named(what); // for a name libcvc does not ship, throws naming the ones it does
    std::cout << *w::world_family_text(what);
    return 0;
  }
  if (op == "family") {
    const w::world_family f = w::world_family_from_ref(what);
    if (family_id) {
      std::cout << f.id() << "\n";
      if (canonical)
        std::cout << f.canonical() << "\n";
      return 0;
    }
    std::uint64_t first = f.first(), last = f.last();
    if (!range.empty()) {
      const auto index = [&](const std::string &t) {
        if (t.empty() || t.size() > 20 || t.find_first_not_of("0123456789") != std::string::npos)
          throw std::invalid_argument("--range is A..B, not " + range);
        return std::uint64_t(std::stoull(t));
      };
      const std::size_t dots = range.find("..");
      first = index(range.substr(0, dots));
      last = dots == std::string::npos ? first : index(range.substr(dots + 2));
      if (first > last || !f.contains(first) || !f.contains(last))
        throw std::invalid_argument("--range " + range + " is not inside the family's seeds [" +
                                    std::to_string(f.first()) + ", " + std::to_string(f.last()) +
                                    "]");
    }
    for (std::uint64_t i = first;; ++i) {
      const w::world_spec s = f.member(i);
      if (specs)
        std::cout << w::world_spec_json(s) << "\n";
      else
        std::cout << i << " " << w::world_id(s) << "\n";
      if (i == last)
        break;
    }
    return 0;
  }
  if (op == "split") {
    const w::world_split sp = w::world_split_from_json(read_text(what));
    std::optional<w::world_family> fam =
        family_file.empty() ? w::world_split_family(sp) : w::world_family_from_ref(family_file);
    if (fam)
      w::world_split_check(sp, *fam);
    if (!role.empty()) {
      for (const std::string &id : w::world_split_members(sp, role, fam ? &*fam : nullptr))
        std::cout << id << "\n";
      return 0;
    }
    std::cout << "split   " << w::world_split_id(sp) << "\n";
    if (!sp.family.empty()) {
      const std::string name = w::world_family_name_of(sp.family);
      std::cout << "family  " << sp.family;
      if (!name.empty())
        std::cout << " (" << w::world_family_name_prefix() << name << ")";
      std::cout << (fam ? " (checked)" : "") << "\n";
    }
    for (const auto &[name, r] : sp.roles) {
      std::cout << "  " << name << std::string(name.size() < 12 ? 12 - name.size() : 1, ' ');
      if (!r.sealed.empty())
        std::cout << "sealed " << r.sealed << "\n";
      else
        std::cout << w::world_split_count(sp, name) << " worlds\n";
    }
    if (canonical)
      std::cout << w::world_split_canonical(sp) << "\n";
    return 0;
  }
  if (op == "seal" || op == "open") {
    if (store.empty())
      throw std::invalid_argument(op + " needs --store DIR");
    w::sealed_store sealed(store);
    if (op == "seal") {
      std::cout << sealed.seal(read_text(what)) << "\n";
      return 0;
    }
    if (campaign.empty())
      throw std::invalid_argument("open needs --campaign NAME");
    try {
      std::cout << sealed.open(what, campaign, again);
    } catch (const w::sealed_open_refused &e) {
      throw std::runtime_error(std::string(e.what()) + "; --again opens it again");
    }
    return 0;
  }
  if (op != "verify")
    throw std::runtime_error("Unknown terrain operation: " + op +
                             " (use hash, resolve, verify, family, families, split, seal or "
                             "open)");
  const w::world_spec s = looks_like_id(what) && !std::ifstream(what) ? w::resolve_world(app, what)
                                                                      : spec_of_file(what);
  const w::world_input_resolver here = [&](const std::string &name, const w::world_input &in) {
    const auto it = paths.find(name);
    return it != paths.end() ? it->second : in.uri;
  };
  const w::world_digest_result d = w::world_digest(w::generate_world(app, s, here));
  std::cout << "id      " << w::world_id(s) << "\n";
  std::cout << "digest  " << d.digest << "\n";
  for (const auto &[name, digest] : d.layers)
    std::cout << "  " << name << std::string(name.size() < 10 ? 10 - name.size() : 1, ' ') << digest
              << "\n";
  if (!expect.empty() && expect != d.digest) {
    std::cout << "differs from " << expect << "\n";
    return 1;
  }
  return 0;
}

// ── mujoco walk: the G1 on a script of commands, as a relay's pose stream (docs/MUJOCO.md) ──

struct mujoco_walk_options {
  std::string script = "tour";
  double seconds = 0.0;
  bool loop = false;
  std::string listen, viewer = "unreal", record, bodies, pid = "g1";
  int tick_hz = 120;
  int send_every = 2;
  int bodies_every = 1;
};

// A velocity command from time t (s) until the next one's: forward and leftward speed (m/s) and
// yaw rate (rad/s), in the robot's heading frame, as g1_walker::set_command takes them.
struct walk_command {
  double t = 0.0, vx = 0.0, vy = 0.0, wz = 0.0;
};

static std::vector<walk_command> walk_script(const std::string &name) {
  if (name == "tour") // stand, walk, walk turning, run, turn the other way, step aside, stop
    return {{0.0, 0.0, 0.0, 0.0},  {2.0, 0.5, 0.0, 0.0},   {8.0, 0.5, 0.0, 0.5},
            {12.0, 1.0, 0.0, 0.0}, {17.0, 0.6, 0.0, -0.6}, {21.0, 0.0, 0.3, 0.0},
            {24.0, 0.0, 0.0, 0.0}, {28.0, 0.0, 0.0, 0.0}};
  std::ifstream in(name);
  if (!in)
    throw std::runtime_error("walk: cannot read the script " + name);
  std::vector<walk_command> out;
  std::string line;
  while (std::getline(in, line)) {
    const std::string::size_type hash = line.find('#');
    if (hash != std::string::npos)
      line.erase(hash);
    std::istringstream ls(line);
    walk_command c;
    if (!(ls >> c.t))
      continue; // a blank line
    if (!(ls >> c.vx >> c.vy >> c.wz))
      throw std::invalid_argument("walk: a script line is `t vx vy wz`, not: " + line);
    if (!out.empty() && !(c.t > out.back().t))
      throw std::invalid_argument("walk: a script's times must increase: " + line);
    out.push_back(c);
  }
  if (out.size() < 2)
    throw std::invalid_argument(
        "walk: a script needs two lines at least (the last one's t ends it)");
  return out;
}

static const walk_command &walk_command_at(const std::vector<walk_command> &script, double t) {
  std::size_t i = 0;
  while (i + 1 < script.size() && script[i + 1].t <= t)
    ++i;
  return script[i];
}

static void put_u32le(std::ostream &o, std::uint32_t v) {
  const char b[4] = {static_cast<char>(v & 0xff), static_cast<char>((v >> 8) & 0xff),
                     static_cast<char>((v >> 16) & 0xff), static_cast<char>((v >> 24) & 0xff)};
  o.write(b, 4);
}

// The G1 walking SCRIPT on the model's floor, driven as a room drives a humanoid@1 avatar
// (avatar_world::drive_humanoid: the MuJoCo steps each holon tick reaches, a fall stood up again
// where it fell), and its pose sent as the relay sends a viewer's (room_pose_relay): a
// pose_stream_encoder's snapshots every SEND_EVERY ticks, the avatar's feet as its pose and the
// humanoid@1 joint block about 30 times a second, a keyframe every 2 s.
static int mujoco_walk(const std::string &model, const mujoco_walk_options &w) {
  namespace ph = cvc::physics;
  namespace ar = cvc::ariadne;
  if (!ph::g1_walker::available())
    throw std::runtime_error(
        "walk: this libcvc was built without the G1's policy (CVC_WITH_MUJOCO)");
  if (w.tick_hz < 1 || w.send_every < 1 || w.bodies_every < 1)
    throw std::invalid_argument("walk: --rate, --send-every and --bodies-every must be 1 or more");
  if (w.listen.empty() && w.record.empty() && w.bodies.empty())
    throw std::invalid_argument("walk: give --listen, --record or --bodies");
  const std::vector<walk_command> script = walk_script(w.script);
  const double length = script.back().t;
  double seconds = w.seconds;
  if (!(seconds > 0.0) && !w.loop)
    seconds = length;
  if (!(seconds > 0.0) && w.listen.empty())
    throw std::invalid_argument("walk: --loop without --seconds runs for ever: only with --listen");

  ph::g1_walker_options o;
  o.model = model;
  ph::g1_walker g(o);
  // The G1's bodies in MuJoCo, in g1_body_name's order (the joint block's kinematics), for
  // --bodies.
  std::array<int, ph::g1_body_count> body{};
  for (int b = 0; b < ph::g1_body_count; ++b) {
    body[static_cast<std::size_t>(b)] = g.robot().body(ph::g1_body_name(b));
    if (body[static_cast<std::size_t>(b)] < 0)
      throw std::invalid_argument("walk: " + model + " has no body " + ph::g1_body_name(b) +
                                  ": not the Menagerie's G1");
  }

  std::ofstream rec, csv;
  if (!w.record.empty()) {
    if (cvc::encode_pose_snapshot_frame(cvc::pose_snapshot{}).empty())
      throw std::runtime_error("walk: --record needs a libcvc built with the transports' protobuf "
                               "(CVC_ENABLE_WS or CVC_ENABLE_GRPC)");
    rec.open(w.record, std::ios::binary);
    if (!rec)
      throw std::runtime_error("walk: cannot write " + w.record);
    std::ostringstream header;
    header << "{\"format\":\"cvcpose\",\"version\":1,\"tick_hz\":" << w.tick_hz << ",\"pid\":\""
           << w.pid << "\",\"skeleton\":\"g1\",\"source\":\"cvc mujoco walk\"}";
    rec.write("CVCPOSE1", 8);
    put_u32le(rec, static_cast<std::uint32_t>(header.str().size()));
    rec << header.str();
  }
  if (!w.bodies.empty()) {
    csv.open(w.bodies);
    if (!csv)
      throw std::runtime_error("walk: cannot write " + w.bodies);
    csv << "tick,body,x,y,z,qw,qx,qy,qz\n" << std::setprecision(9);
  }

#if defined(CVC_ENABLE_WS)
  std::unique_ptr<cvc::state_transport_ws> ws;
  if (!w.listen.empty()) {
    ws = std::make_unique<cvc::state_transport_ws>();
    ws->start(w.listen, "cvc-mujoco-walk", "cvc-mujoco-walk");
    std::cerr << "cvc mujoco walk: the pose stream of " << w.pid << " on ws://"
              << ws->listen_address() << "/ to connections whose Hello is " << w.viewer << "\n";
  }
#else
  if (!w.listen.empty())
    throw std::runtime_error("walk: --listen needs a libcvc built with CVC_ENABLE_WS");
#endif

  // room_pose_relay's cadences at 120 Hz, in this run's ticks.
  const std::uint64_t hz = static_cast<std::uint64_t>(w.tick_hz);
  const std::uint64_t joints_interval = std::max<std::uint64_t>(1, (hz + 15) / 30);
  const std::uint64_t heartbeat = hz, keyframe = 2 * hz;
  ar::pose_stream_encoder enc;
  enc.set_joints_interval(joints_interval);

  const double dt = 1.0 / static_cast<double>(w.tick_hz);
  const double h = ph::g1_walk_policy::physics_step;
  const std::uint64_t ticks = seconds > 0.0 ? static_cast<std::uint64_t>(std::llround(seconds * hz))
                                            : std::numeric_limits<std::uint64_t>::max();
  const auto start = std::chrono::steady_clock::now();
  std::int64_t drives = 0;
  std::uint64_t last_keyframe = 0, snapshots = 0, blocks = 0, falls = 0;
  std::size_t viewers = 0;
  double walked = 0.0;
  for (std::uint64_t tick = 1; tick <= ticks; ++tick) {
    double t = static_cast<double>(tick - 1) * dt;
    if (w.loop)
      t = std::fmod(t, length);
    const walk_command &c = walk_command_at(script, t);
    g.set_command(c.vx, c.vy, c.wz);
    // The MuJoCo steps this tick reaches, as avatar_world::drive_humanoid counts them.
    ++drives;
    const auto due =
        static_cast<std::int64_t>(std::floor(static_cast<double>(drives) * dt / h + 1e-9));
    const ph::vec3 from = g.pelvis_position();
    if (due > g.steps())
      g.advance(static_cast<int>(due - g.steps()));
    const ph::vec3 to = g.pelvis_position();
    walked += std::hypot(to.x - from.x, to.y - from.y);
    if (g.fallen()) { // it cannot get up: it stands again where it fell
      g.reset(to.x, to.y, g.heading());
      drives = 0;
      ++falls;
    }
    if (tick % static_cast<std::uint64_t>(w.send_every) != 0)
      continue;

    // The avatar's pose: its feet, as avatar_world::walker_feet; and its joint block, as
    // holon::humanoid_pose.
    const ph::vec3 p = g.pelvis_position(), v = g.robot().base_velocity();
    double ground = g.ground_at(p.x, p.y);
    if (!std::isfinite(ground))
      ground = 0.0;
    ph::body_state feet;
    feet.position = {p.x, p.y, ground};
    const double half = 0.5 * g.heading();
    feet.rotation = {std::cos(half), 0.0, 0.0, std::sin(half)};
    feet.linear_velocity = {v.x, v.y, 0.0};
    ar::humanoid_pose hp;
    hp.skeleton = "g1";
    hp.tick = tick;
    hp.pelvis = p - feet.position;
    hp.pelvis_rotation = g.pelvis_rotation();
    const ph::g1_joints q = g.joint_angles();
    hp.joints.assign(q.begin(), q.end());
    ar::pose_subject s;
    s.pid = w.pid;
    s.state = feet;
    s.joints = ar::encode_humanoid_pose(hp);

    if (tick - last_keyframe >= keyframe) { // a restart, for a viewer that came in between
      enc.reset();
      last_keyframe = tick;
    }
    const cvc::pose_snapshot snap = enc.encode(tick, {s}, heartbeat);
    bool restart = false;
#if defined(CVC_ENABLE_WS)
    if (ws) {
      std::this_thread::sleep_until(
          start + std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::duration<double>(static_cast<double>(tick) * dt)));
      const std::size_t n = ws->push_pose_snapshot_to(w.viewer, snap);
      if (n != viewers) { // one came or went: start every viewer's stream again
        std::cerr << "cvc mujoco walk: " << n << " viewer connection(s)\n";
        viewers = n;
        restart = true;
      }
    }
#endif
    enc.commit();
    if (restart) {
      enc.reset();
      last_keyframe = tick;
    }
    ++snapshots;
    if (rec.is_open()) {
      const std::string frame = cvc::encode_pose_snapshot_frame(snap);
      put_u32le(rec, static_cast<std::uint32_t>(frame.size()));
      rec.write(frame.data(), static_cast<std::streamsize>(frame.size()));
    }
    const bool block = !snap.entries.empty() && !snap.entries.front().joints.empty();
    if (block)
      ++blocks;
    if (block && csv.is_open() && (blocks - 1) % static_cast<std::uint64_t>(w.bodies_every) == 0)
      for (int b = 0; b < ph::g1_body_count; ++b) {
        const int id = body[static_cast<std::size_t>(b)];
        const ph::vec3 bp = g.robot().body_position(id);
        const ph::quat bq = g.robot().body_rotation(id);
        csv << tick << ',' << ph::g1_body_name(b) << ',' << bp.x << ',' << bp.y << ',' << bp.z
            << ',' << bq.w << ',' << bq.x << ',' << bq.y << ',' << bq.z << '\n';
      }
  }
  if (rec.is_open() && !rec)
    throw std::runtime_error("walk: writing " + w.record + " failed");
  std::cout << "{\"ticks\":" << ticks << ",\"tick_hz\":" << w.tick_hz
            << ",\"snapshots\":" << snapshots << ",\"joint_blocks\":" << blocks
            << ",\"falls\":" << falls << ",\"walked_m\":" << walked << "}\n";
  return 0;
}

// ── mujoco: a MuJoCo robot (cvc::physics::mujoco_robot) on libcvc terrain ──

static int cmd_mujoco(cvc::app &, int argc, char **argv) {
  po::options_description desc(
      "cvc mujoco - a MuJoCo robot on a libcvc height field (docs/MUJOCO.md); needs a libcvc\n"
      "built with CVC_WITH_MUJOCO\n\n"
      "Operations:\n"
      "  info <model>     the model: MuJoCo's version, sizes, mass, step, actuators, bodies\n"
      "  stand <model>    a standing trial on a plane, settled under the servos, then pushed on\n"
      "                   its base: prints the result and the energy books as JSON\n"
      "  walk <model>     the Unitree G1 (unitree_g1/scene.xml) walking a script of velocity\n"
      "                   commands with its policy (cvc::physics::g1_walker), its poses and\n"
      "                   joints as a relay's pose stream (humanoid@1): served on a WebSocket\n"
      "                   (--listen), written to a file (--record), or both\n\n"
      "  cvc mujoco info  <prefix>/share/mujoco-menagerie/unitree_go2/scene.xml\n"
      "  cvc mujoco stand <...>/unitree_go2/scene.xml --slope 10 --push 0,60,0\n"
      "  cvc mujoco walk  <...>/unitree_g1/scene.xml --listen 127.0.0.1:7465 --loop\n"
      "  cvc mujoco walk  <...>/unitree_g1/scene.xml --record tour.cvcpose --bodies tour.csv\n");
  std::string op, model, push;
  cvc::physics::mujoco_trial_options t;
  mujoco_walk_options walk;
  // clang-format off
  desc.add_options()
    ("help,h", "show help")
    ("op", po::value<std::string>(&op)->required(), "info, stand or walk")
    ("model", po::value<std::string>(&model)->required(), "the MJCF file")
    ("slope", po::value<double>(&t.slope_deg)->default_value(0.0), "stand: the plane's slope (degrees, rising along +x)")
    ("yaw", po::value<double>(&t.yaw)->default_value(0.0), "stand: the robot's heading (rad; 0 faces uphill)")
    ("push", po::value<std::string>(&push)->default_value("0,0,0"), "stand: FX,FY,FZ on the base (N, world axes)")
    ("push-at", po::value<double>(&t.settle)->default_value(1.0), "stand: when the push starts (s)")
    ("push-for", po::value<double>(&t.push_duration)->default_value(0.1), "stand: how long it lasts (s)")
    ("duration", po::value<double>(&t.duration)->default_value(4.0), "stand: the trial's length (s)")
    ("kp", po::value<double>(&t.kp)->default_value(60.0), "stand: the servos' stiffness (N m / rad)")
    ("kd", po::value<double>(&t.kd)->default_value(2.0), "stand: their damping (N m s / rad)")
    ("timestep", po::value<double>(&t.timestep)->default_value(0.0), "stand: the step (s; 0: the model's)")
    ("script", po::value<std::string>(&walk.script)->default_value("tour"), "walk: the commands: tour (built in, 28 s), or a file of lines `t vx vy wz` (s, m/s, m/s, rad/s; each holds until the next, the last one's t ends it)")
    ("seconds", po::value<double>(&walk.seconds)->default_value(0.0), "walk: how long (s; 0: the script's length, or forever with --loop)")
    ("loop", po::bool_switch(&walk.loop), "walk: start the script again at its end")
    ("listen", po::value<std::string>(&walk.listen), "walk: serve the stream at HOST:PORT on a WebSocket, each binary message one transport Frame, as a relay sends it; runs at the wall clock's pace")
    ("viewer", po::value<std::string>(&walk.viewer)->default_value("unreal"), "walk: the node id (its Hello) of the connections served")
    ("record", po::value<std::string>(&walk.record), "walk: write the stream to FILE (docs/MUJOCO.md: a .cvcpose recording)")
    ("bodies", po::value<std::string>(&walk.bodies), "walk: write a CSV of MuJoCo's pose of every G1 body at each joint block's tick (world axes, m)")
    ("bodies-every", po::value<int>(&walk.bodies_every)->default_value(1), "walk: --bodies at every Nth joint block's tick")
    ("pid", po::value<std::string>(&walk.pid)->default_value("g1"), "walk: the participant's id in the stream")
    ("rate", po::value<int>(&walk.tick_hz)->default_value(120), "walk: the holon's ticks a second (a room's is 120)")
    ("send-every", po::value<int>(&walk.send_every)->default_value(2), "walk: a snapshot every N ticks");
  // clang-format on
  po::positional_options_description pos;
  pos.add("op", 1).add("model", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  if (!cvc::physics::mujoco_robot::available())
    throw std::runtime_error("this libcvc was built without MuJoCo (CVC_WITH_MUJOCO)");
  if (op == "walk")
    return mujoco_walk(model, walk);
  if (op == "info") {
    cvc::physics::mujoco_robot_options o;
    o.model = model;
    o.keyframe.clear(); // the model as written
    std::cout << cvc::physics::describe(cvc::physics::mujoco_robot(o));
    return 0;
  }
  if (op != "stand")
    throw std::runtime_error("Unknown mujoco operation: " + op + " (use info, stand or walk)");
  double f[3];
  char tail = 0;
  if (std::sscanf(push.c_str(), "%lf,%lf,%lf%c", &f[0], &f[1], &f[2], &tail) != 3)
    throw std::invalid_argument("--push is FX,FY,FZ, not " + push);
  t.model = model;
  t.push = {f[0], f[1], f[2]};
  std::cout << cvc::physics::to_json(cvc::physics::run_mujoco_trial(t));
  return 0;
}

// ── ph: composed port-Hamiltonian systems (cvc::ph composition) ──

static std::vector<double> ph_numbers(const std::string &s, const char *what) {
  std::vector<double> out;
  std::stringstream in(s);
  std::string item;
  while (std::getline(in, item, ',')) {
    if (item.find_first_not_of(" \t") == std::string::npos)
      continue;
    try {
      out.push_back(std::stod(item));
    } catch (const std::exception &) {
      throw std::invalid_argument(std::string("--") + what + ": '" + item + "' is not a number");
    }
  }
  return out;
}

static int cmd_ph(cvc::app &, int argc, char **argv) {
  po::options_description desc(
      "cvc ph - composed port-Hamiltonian systems (cvc-ph-system/1, docs/PH_COMPOSE.md)\n\n"
      "Operations:\n"
      "  info <system>       the blocks, their state, ports and inputs, and the pairing\n"
      "  simulate <system>   roll it out from --x0 under --u held (or one row per step) and\n"
      "                      print the energy books; --csv writes every state\n"
      "  check <system>      the power balance at random states: exit 1 when\n"
      "                      the pairing does work or dH/dt departs from -loss + supplied\n"
      "  microgrid <out>     write a DC microgrid (DGUs and RL lines, docs/PH_COMPOSE.md) as a\n"
      "                      system file\n"
      "  train-dgu <out>     fit a DGU law to trajectories of the reference nonlinear DGU (the\n"
      "                      C-PHAST electrical calibration), score it on held-out rollouts\n"
      "                      against the fitted-linear control, and write it as cvc-ph-law/1\n"
      "  arm <out>           the planar arm's count transfer (C-PHAST Table 10, known joint\n"
      "                      laws): fit the skew coupling at --train-n joints, score takeover\n"
      "                      from joint positions at every --test-n, write the fitted arm\n"
      "  leg <out>           a Go2 leg on a test rig dropped onto compliant ground under a foot\n"
      "                      load: the contact force and the books; writes the system\n"
      "  go2-push <model>    the Go2 push study (C-PHAST Fig. 6, native; needs MuJoCo): MuJoCo's\n"
      "                      Go2 pushed under its stance servos, and the floating Go2's forecast\n"
      "                      from the measured state, joint by joint, with both energy books;\n"
      "                      one JSON line per --pushes value, a summary on stderr\n\n"
      "  cvc ph microgrid grid.json --dgus 4 --edges 0-1,1-2,2-3 --line-r 0.3,0.4,0.5\n"
      "  cvc ph simulate grid.json --physical 1,0,1.1,0,0.9,0,1,0,0,0,0 --u "
      "-0.1,1,-0.1,1,-0.1,1,-0.1,1\n");
  std::string op, file, x0s, physical, us, csv, coupling, scheme, edges, line_r, line_l, dgu_kind;
  std::string v_hidden, m_hidden, d_hidden, order, test_n, observer, leg_name;
  std::string pushes = "0.5,1,1.5,2.25,3", push_axis = "y";
  double forecast = 0.48;
  int train_n = 4, arm_train = 200, arm_test = 20, arm_steps = 200, context = 5, horizon = 50;
  double load = 20.0, stiffness = 2.0e4, contact_damping = 2.0e5, clearance = 0.02;
  int steps = 100, substeps = 2, local = 1, samples = 100, max_iter = 10, dgus = 4;
  int updates = 2000, constraint_first = 0, batch = 128, threads = 1, train_runs = 32,
      test_runs = 16;
  int transitions = 200, test_transitions = 500, log_every = 0;
  unsigned data_seed = 1, init_seed = 7;
  double lr = 1e-4;
  unsigned seed = 1;
  double dt = 0.01, tol = 1e-6, scale = 1.0, dgu_c = 2.2, dgu_l = 1.8, dgu_r = 1.2;
  // clang-format off
  desc.add_options()
    ("help,h", "show help")
    ("op", po::value<std::string>(&op)->required(), "info, simulate, check, microgrid, train-dgu, arm, leg or go2-push")
    ("file", po::value<std::string>(&file)->required(), "the system file (microgrid: the one to write; go2-push: the Go2's scene.xml)")
    ("x0", po::value<std::string>(&x0s), "simulate: the start state, comma separated (default zeros)")
    ("physical", po::value<std::string>(&physical), "simulate: the start as every block's efforts instead (a DGU's v and i, a line's i), mapped to its state")
    ("u", po::value<std::string>(&us), "simulate: the inputs, one row held or one row per step (default zeros)")
    ("steps", po::value<int>(&steps)->default_value(100), "simulate: steps")
    ("dt", po::value<double>(&dt)->default_value(0.01), "simulate: step (s)")
    ("scheme", po::value<std::string>(&scheme)->default_value("split"), "simulate: split, rk4 or implicit_midpoint")
    ("coupling", po::value<std::string>(&coupling)->default_value("midpoint"), "simulate: the split step's coupling, euler, midpoint or cayley")
    ("order", po::value<std::string>(&order)->default_value("coupling_outside"), "simulate: where the inputs sit, coupling_outside, inputs_outside (Algorithm 2) or inputs_with_coupling")
    ("substeps", po::value<int>(&substeps)->default_value(2), "simulate: the split step's substeps")
    ("local-substeps", po::value<int>(&local)->default_value(1), "simulate: each block's own substeps")
    ("max-iter", po::value<int>(&max_iter)->default_value(10), "simulate: Picard iterations at most")
    ("tol", po::value<double>(&tol)->default_value(1e-6), "simulate: Picard tolerance")
    ("csv", po::value<std::string>(&csv), "simulate: write t, the state, H and the books per step")
    ("samples", po::value<int>(&samples)->default_value(100), "check: random states")
    ("seed", po::value<unsigned>(&seed)->default_value(1), "check: their seed")
    ("scale", po::value<double>(&scale)->default_value(1.0), "check: their standard deviation")
    ("updates", po::value<int>(&updates)->default_value(2000), "train-dgu: combined-loss updates (the paper: 100000, or 75000 after the constraint-first ones)")
    ("constraint-first", po::value<int>(&constraint_first)->default_value(0), "train-dgu: constraint-only updates before them (the paper's staged schedule: 25000)")
    ("batch", po::value<int>(&batch)->default_value(128), "train-dgu: samples per update")
    ("lr", po::value<double>(&lr)->default_value(1e-4), "train-dgu: Adam's step")
    ("threads", po::value<int>(&threads)->default_value(1), "train-dgu: threads for the gradient")
    ("train-runs", po::value<int>(&train_runs)->default_value(32), "train-dgu: training trajectories")
    ("transitions", po::value<int>(&transitions)->default_value(200), "train-dgu: transitions per training trajectory")
    ("test-runs", po::value<int>(&test_runs)->default_value(16), "train-dgu: held-out trajectories")
    ("test-transitions", po::value<int>(&test_transitions)->default_value(500), "train-dgu: transitions per held-out trajectory (5 s at 0.01 s)")
    ("data-seed", po::value<unsigned>(&data_seed)->default_value(1), "train-dgu: the data's seed (held-out: data-seed + 1)")
    ("init-seed", po::value<unsigned>(&init_seed)->default_value(7), "train-dgu: the nets' and the batches' seed")
    ("v-hidden", po::value<std::string>(&v_hidden)->default_value("32,32"), "train-dgu: the potential net's hidden widths")
    ("m-hidden", po::value<std::string>(&m_hidden)->default_value("32,32"), "train-dgu: the mass net's hidden widths")
    ("d-hidden", po::value<std::string>(&d_hidden)->default_value("32"), "train-dgu: the damping net's hidden widths")
    ("log-every", po::value<int>(&log_every)->default_value(0), "train-dgu: print the batch losses every this many updates")
    ("dgus", po::value<int>(&dgus)->default_value(4), "microgrid: buses, one DGU each")
    ("edges", po::value<std::string>(&edges), "microgrid: lines as FROM-TO, comma separated (default a chain)")
    ("line-r", po::value<std::string>(&line_r)->default_value("0.3,0.4,0.5"), "microgrid: line resistances (ohm), one or one per line (the last repeats)")
    ("line-l", po::value<std::string>(&line_l)->default_value("0.8"), "microgrid: line inductances (H), likewise")
    ("dgu", po::value<std::string>(&dgu_kind)->default_value("reference"), "microgrid: reference (q = 2.2 (v + v^3/3), 1.8 H, 1.2 ohm) or linear")
    ("dgu-c", po::value<double>(&dgu_c)->default_value(2.2), "microgrid: a linear DGU's capacitance (F)")
    ("dgu-l", po::value<double>(&dgu_l)->default_value(1.8), "microgrid: a linear DGU's inductance (H)")
    ("dgu-r", po::value<double>(&dgu_r)->default_value(1.2), "microgrid: a linear DGU's resistance (ohm)")
    ("train-n", po::value<int>(&train_n)->default_value(4), "arm: the joints the coupling is fitted at")
    ("test-n", po::value<std::string>(&test_n)->default_value("2,3,4,5,6,8"), "arm: the joint counts it is scored at")
    ("arm-train", po::value<int>(&arm_train)->default_value(200), "arm: training trajectories")
    ("arm-test", po::value<int>(&arm_test)->default_value(20), "arm: test trajectories per count")
    ("arm-steps", po::value<int>(&arm_steps)->default_value(200), "arm: steps per trajectory (0.02 s each)")
    ("context", po::value<int>(&context)->default_value(5), "arm: observed position frames per window")
    ("horizon", po::value<int>(&horizon)->default_value(50), "arm: predicted steps per window")
    ("observer", po::value<std::string>(&observer)->default_value("fit"), "arm: the state from positions, fit (the window through the model) or fd (finite differences)")
    ("leg", po::value<std::string>(&leg_name)->default_value("FL"), "leg: FL, FR, RL or RR")
    ("load", po::value<double>(&load)->default_value(20.0), "leg: the foot's load (N, down)")
    ("stiffness", po::value<double>(&stiffness)->default_value(2.0e4), "leg: the ground's stiffness (N/m)")
    ("contact-damping", po::value<double>(&contact_damping)->default_value(2.0e5), "leg: its Hunt-Crossley damping (N s/m per m of compression)")
    ("clearance", po::value<double>(&clearance)->default_value(0.02), "leg: the foot's height above the ground at the start (m)")
    ("pushes", po::value<std::string>(&pushes)->default_value(pushes), "go2-push: the body's velocity changes (m/s), comma separated")
    ("axis", po::value<std::string>(&push_axis)->default_value(push_axis), "go2-push: along x or y (lateral, the paper's)")
    ("forecast", po::value<double>(&forecast)->default_value(forecast), "go2-push: the forecast's horizon (s; a whole number of 0.02 s control steps)")
    ("no-dry-friction", "go2-push: leave the joints' dry friction out of the model")
    ("no-body-contacts", "go2-push: leave the body points' contacts out of the model (feet only)");
  // clang-format on
  po::positional_options_description pos;
  pos.add("op", 1).add("file", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  if (op == "train-dgu") {
    auto widths = [](const std::string &s, const char *what) {
      std::vector<int> w;
      for (double v : ph_numbers(s, what))
        w.push_back(static_cast<int>(v));
      return w;
    };
    const cvc::ph::law_ptr ref = cvc::ph::reference_dgu();
    cvc::ph::dgu_dataset_options d;
    d.trajectories = train_runs;
    d.transitions = transitions;
    d.seed = data_seed;
    const cvc::ph::dgu_dataset train = cvc::ph::make_dgu_dataset(*ref, d);
    d.trajectories = test_runs;
    d.transitions = test_transitions;
    d.seed = data_seed + 1;
    const cvc::ph::dgu_dataset test = cvc::ph::make_dgu_dataset(*ref, d);
    const cvc::ph::linear_fit fit = cvc::ph::fit_linear_dgu(train);
    cvc::ph::dgu_family fam;
    fam.v_hidden = widths(v_hidden, "v-hidden");
    fam.m_hidden = widths(m_hidden, "m-hidden");
    fam.d_hidden = widths(d_hidden, "d-hidden");
    fam.seed = init_seed;
    const cvc::ph::canonical_spec init = cvc::ph::warm_start_dgu(fit, fam);
    cvc::ph::dgu_train_options o;
    o.updates = updates;
    o.constraint_first = constraint_first;
    o.batch = batch;
    o.lr = lr;
    o.threads = threads;
    o.log_every = log_every;
    o.seed = init_seed + 1000;
    std::cout << std::setprecision(4) << "train-dgu: " << train.samples.size()
              << " training samples (" << train_runs << " x " << transitions << "), " << test_runs
              << " held-out runs of " << test_transitions << "\n  linear fit: C " << fit.C
              << " F, L " << fit.L << " H, R " << fit.R << " ohm\n  "
              << cvc::ph::trainable_parameters(init).size() << " parameters, " << constraint_first
              << " constraint-first + " << updates << " combined updates\n";
    const auto t0 = std::chrono::steady_clock::now();
    const cvc::ph::dgu_train_result r = cvc::ph::train_dgu(init, train, o);
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const cvc::ph::dgu_train_record &h : r.history)
      std::cout << "  update " << h.update << ": step " << h.batch.step << ", constraint "
                << h.batch.constraint << ", total " << h.batch.total << "\n";
    const cvc::ph::canonical_law trained(r.law), linear(cvc::ph::linear_dgu_spec(fit));
    const cvc::ph::dgu_eval el = cvc::ph::evaluate_dgu(linear, *ref, test),
                            et = cvc::ph::evaluate_dgu(trained, *ref, test);
    std::cout << "  trained in " << secs
              << " s\n  held-out rollouts, capacitor voltage / inductor current RMSE:\n"
              << "    fitted linear: " << 1e3 * el.voltage_rmse << " mV / " << 1e3 * el.current_rmse
              << " mA\n"
              << "    trained:       " << 1e3 * et.voltage_rmse << " mV / " << 1e3 * et.current_rmse
              << " mA" << (et.finite ? "" : " (a rollout left the reals)") << "\n";
    std::ofstream out(file);
    if (!out)
      throw std::runtime_error("cannot write " + file);
    out << cvc::ph::law_json(trained) << "\n";
    std::cout << "  wrote " << file << "\n";
    return et.finite ? 0 : 1;
  }
  if (op == "microgrid") {
    std::vector<cvc::ph::line_spec> lines;
    if (edges.empty())
      for (int i = 0; i + 1 < dgus; ++i)
        lines.push_back({i, i + 1, 0.0, 1.0});
    else {
      std::stringstream in(edges);
      std::string item;
      while (std::getline(in, item, ',')) {
        const size_t dash = item.find('-');
        if (dash == std::string::npos)
          throw std::invalid_argument("--edges: '" + item + "' is not FROM-TO");
        lines.push_back(
            {std::stoi(item.substr(0, dash)), std::stoi(item.substr(dash + 1)), 0.0, 1.0});
      }
    }
    const std::vector<double> rs = ph_numbers(line_r, "line-r"), ls = ph_numbers(line_l, "line-l");
    if (rs.empty() || ls.empty())
      throw std::invalid_argument("--line-r and --line-l need at least one value");
    for (size_t k = 0; k < lines.size(); ++k) {
      lines[k].R = rs[std::min(k, rs.size() - 1)];
      lines[k].L = ls[std::min(k, ls.size() - 1)];
    }
    cvc::ph::law_ptr dgu;
    if (dgu_kind == "reference")
      dgu = cvc::ph::reference_dgu();
    else if (dgu_kind == "linear")
      dgu = cvc::ph::linear_dgu(dgu_c, dgu_l, dgu_r);
    else
      throw std::invalid_argument("--dgu: '" + dgu_kind + "' (use reference or linear)");
    const cvc::ph::microgrid g = cvc::ph::make_microgrid(dgu, dgus, lines);
    std::ofstream out(file);
    if (!out)
      throw std::runtime_error("cannot write " + file);
    out << cvc::ph::system_json(g.system) << "\n";
    std::cout << cvc::ph::describe(g.system) << "  wrote " << file << "\n";
    return 0;
  }
  if (op == "arm") {
    const cvc::ph::arm_params p;
    const cvc::ph::law_ptr joint = cvc::ph::arm_joint(p);
    const cvc::ph::transition_opts o = cvc::ph::arm_transition(p);
    std::vector<int> counts;
    for (double v : ph_numbers(test_n, "test-n"))
      counts.push_back(static_cast<int>(v));
    cvc::ph::coupling_fit_options f;
    f.takeover.context = context;
    f.takeover.horizon = horizon;
    if (observer == "fd")
      f.takeover.observer.kind = cvc::ph::observer_kind::finite_difference;
    else if (observer != "fit")
      throw std::invalid_argument("--observer: '" + observer + "' (use fit or fd)");
    f.smax = train_n;
    for (int n : counts)
      f.smax = std::max(f.smax, n);
    const auto t0 = std::chrono::steady_clock::now();
    const cvc::ph::coupling_fit_result fit = cvc::ph::fit_arm_coupling(
        joint, train_n, cvc::ph::arm_dataset(train_n, arm_train, arm_steps, data_seed, p), o, f);
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << std::setprecision(4) << "arm: coupling fitted at N = " << train_n << " on "
              << arm_train << " trajectories in " << secs << " s; takeover MSE " << fit.mse_start
              << " -> " << fit.mse << "\n  N    no coupling   fitted\n";
    for (int n : counts) {
      const std::vector<cvc::ph::arm_trajectory> test =
          cvc::ph::arm_dataset(n, arm_test, arm_steps, data_seed + 100 + n, p);
      const double a = cvc::ph::takeover_mse(cvc::ph::arm_system(joint, n), o, test, f.takeover);
      const double b = cvc::ph::takeover_mse(
          cvc::ph::arm_system(joint, n, cvc::ph::count_coupling(fit.U, fit.smax, n)), o, test,
          f.takeover);
      std::cout << "  " << n << "    " << a << "     " << b << "\n";
    }
    std::ofstream out(file);
    if (!out)
      throw std::runtime_error("cannot write " + file);
    out << cvc::ph::system_json(cvc::ph::arm_system(
               joint, train_n, cvc::ph::count_coupling(fit.U, fit.smax, train_n)))
        << "\n";
    std::cout << "  wrote " << file << " (simulate it with --coupling cayley --order "
              << "inputs_outside --substeps 1 --dt " << p.dt << ")\n";
    return 0;
  }
  if (op == "go2-push") {
    if (push_axis != "x" && push_axis != "y")
      throw std::invalid_argument("--axis is x or y, not " + push_axis);
    cvc::ph::go2_push_options o;
    o.model = file;
    o.axis = push_axis == "x" ? 0 : 1;
    o.horizon = forecast;
    o.evaluate = std::max(o.evaluate, o.delay + o.horizon);
    if (!vm["substeps"].defaulted())
      o.substeps = substeps;
    o.dry_friction = vm.count("no-dry-friction") == 0;
    o.body_contacts = vm.count("no-body-contacts") == 0;
    for (double p : ph_numbers(pushes, "pushes")) {
      o.push = p;
      const cvc::ph::go2_push_result r = cvc::ph::go2_push_study(o);
      std::cout << cvc::ph::to_json(r) << std::endl;
      std::ostringstream to_failure; // MuJoCo's failure inside the horizon, when it fails there
      to_failure << std::setprecision(3);
      if (r.truth_failure >= 0)
        to_failure << r.forecast_rmse_to_failure << " over the " << r.compared
                   << " control steps to MuJoCo's failure; ";
      std::cerr << std::setprecision(3) << "go2-push " << push_axis << " " << p << " m/s: MuJoCo "
                << (r.fell ? "falls at control step " + std::to_string(r.failure_step)
                           : std::string("recovers"))
                << "; forecast: joints " << r.forecast_rmse << " rad over the horizon ("
                << to_failure.str() << "replay " << r.replay_rmse << "), base "
                << 1e3 * r.height_error << " mm; failure in the horizon " << r.truth_failure
                << " / forecast " << r.forecast_failure << "; energy " << r.truth.energy << " / "
                << r.forecast.energy << " J\n";
    }
    return 0;
  }
  if (op == "leg") {
    const cvc::ph::go2_leg which = cvc::ph::go2_leg_of(leg_name);
    cvc::ph::composite s;
    const int leg = s.add_block(cvc::ph::go2_leg_law(which), leg_name);
    const int ground = cvc::ph::attach_contact(s, leg, 2, stiffness, contact_damping, "ground");
    std::vector<double> x(s.state_dim(), 0.0), u(s.input_dim(), 0.0);
    const std::vector<double> q0 = {0.0, 0.9, -1.8};
    for (int j = 0; j < 3; ++j)
      x[s.state_offset(leg) + j] = q0[j];
    x[s.state_offset(ground)] = -clearance;
    u[s.input_offset(leg) + 5] = -load;
    cvc::ph::transition_opts o;
    o.dt = vm["dt"].defaulted() ? 5e-4 : dt;
    o.substeps = 1;
    o.coupling = cvc::ph::coupling_scheme::cayley;
    o.order = vm["order"].defaulted() ? cvc::ph::split_order::inputs_with_coupling
                                      : cvc::ph::split_order_of(order);
    const int n = vm["steps"].defaulted() ? static_cast<int>(std::lround(4.0 / o.dt)) : steps;
    const cvc::ph::rollout_result r = cvc::ph::rollout(s, o, x, u, n);
    std::vector<double> e(s.state_dim());
    s.effort(r.x.back().data(), e.data());
    std::cout << cvc::ph::describe(s, o, r) << std::setprecision(6) << "  the ground carries "
              << e[s.state_offset(ground)] << " N of the " << load << " N load ("
              << cvc::ph::to_string(o.order) << ")\n";
    std::ofstream out(file);
    if (!out)
      throw std::runtime_error("cannot write " + file);
    out << cvc::ph::system_json(s) << "\n";
    std::cout << "  wrote " << file << "\n";
    return 0;
  }
  const cvc::ph::composite s = cvc::ph::load_system(file);
  if (op == "info") {
    std::cout << cvc::ph::describe(s);
    return 0;
  }
  if (op == "check") {
    const cvc::ph::balance_summary b = cvc::ph::check_balance_random(s, samples, seed, scale);
    std::cout << std::setprecision(3) << "ph check: " << b.samples << " states\n"
              << "  dH/dt against -loss + supplied: " << b.worst.rate_error << " (relative)\n"
              << "  the pairing's net power:        " << b.worst.internal_error << " (relative)\n"
              << "  max |C + C^T|:                  " << b.worst.skew_error << "\n";
    const bool ok =
        b.worst.rate_error < 1e-10 && b.worst.internal_error < 1e-12 && b.worst.skew_error == 0;
    std::cout << (ok ? "  balanced\n" : "  NOT balanced\n");
    return ok ? 0 : 1;
  }
  if (op != "simulate")
    throw std::runtime_error("Unknown ph operation: " + op +
                             " (use info, simulate, check, microgrid, train-dgu, arm, leg or "
                             "go2-push)");
  cvc::ph::transition_opts o;
  o.dt = dt;
  o.substeps = substeps;
  o.local_substeps = local;
  o.coupling = cvc::ph::coupling_scheme_of(coupling);
  o.scheme = cvc::ph::step_scheme_of(scheme);
  o.order = cvc::ph::split_order_of(order);
  o.solve.max_iter = max_iter;
  o.solve.tol = tol;
  std::vector<double> x0 = ph_numbers(x0s, "x0"), u = ph_numbers(us, "u");
  if (!physical.empty()) {
    if (!x0.empty())
      throw std::invalid_argument("give --x0 or --physical, not both");
    const cvc::ph::storage_result st =
        cvc::ph::storage_from_efforts(s, ph_numbers(physical, "physical"));
    if (!st.converged)
      throw std::runtime_error("--physical: no state reaches those efforts (residual " +
                               std::to_string(st.residual) + " after " +
                               std::to_string(st.iterations) + " iterations)");
    std::cout << "start from efforts: " << st.iterations << " Newton iterations, residual "
              << st.residual << "\n";
    x0 = st.x;
  }
  if (x0.empty())
    x0.assign(s.state_dim(), 0.0);
  if (u.empty())
    u.assign(s.input_dim(), 0.0);
  const cvc::ph::rollout_result r = cvc::ph::rollout(s, o, x0, u, steps);
  std::cout << cvc::ph::describe(s, o, r);
  if (!csv.empty()) {
    std::ofstream out(csv);
    if (!out)
      throw std::runtime_error("cannot write " + csv);
    cvc::ph::write_csv(out, s, o, r);
    std::cout << "  wrote " << csv << "\n";
  }
  return 0;
}

// ── nav: cvc::nav's lab (docs/NAV_LAB.md): a run log's Stats ──

// A run log's arms, legs and Stats rows at its last tick, as the Stats window shows them.
static void print_run_log(const cvc::nav::run_log &log, std::ostream &out) {
  const cvc::nav::run_log_header &h = log.header();
  out << "run log " << cvc::nav::kRunLogSchema << " (libcvc " << h.libcvc << "): " << log.arms()
      << (log.arms() == 1 ? " arm, " : " arms, ") << h.agents
      << (h.agents == 1 ? " agent each, " : " agents each, ") << log.ticks() << " ticks of " << h.dt
      << " s, " << log.legs().size() << (log.legs().size() == 1 ? " leg" : " legs")
      << (log.finished() ? "" : ", not finished") << "\n";
  out << "  scene " << (h.scene.empty() ? "-" : h.scene) << " on "
      << (h.plant.empty() ? "kinematic" : h.plant) << ", seed " << h.seed << "\n";
  for (const cvc::nav::run_log_arm &a : h.arms)
    out << "  arm " << a.slot << " " << a.name << ": "
        << (a.uri.empty() ? std::string("the built-in policy") : a.uri)
        << (a.sha256.empty() ? std::string() : " (sha256 " + a.sha256.substr(0, 16) + ")") << "\n";
  if (!log.pair_columns().empty()) {
    long with = 0;
    for (long k = 0; k < log.ticks(); ++k)
      with += log.has_pair(k);
    out << "  pair columns:";
    for (const std::string &c : log.pair_columns())
      out << " " << c;
    out << " (" << with << " of " << log.ticks() << " ticks)\n";
  }
  if (!log.events().empty()) {
    out << "  events: " << log.events().size() << ",";
    for (const std::string &k : log.event_kinds())
      out << " " << k;
    out << "\n";
  }
  const std::vector<cvc::nav::panel_table> t = cvc::nav::arms_tables(log, log.ticks() - 1, 0);
  const cvc::nav::panel_table &stats = t.front();
  out << "  Stats, the last leg:\n   ";
  for (const std::string &c : stats.columns)
    out << " " << std::setw(c == "arm" ? 14 : 10) << c;
  out << "\n";
  for (const std::vector<std::string> &r : stats.rows) {
    out << "   ";
    for (std::size_t c = 0; c < r.size(); ++c)
      out << " " << std::setw(stats.columns[c] == "arm" ? 14 : 10) << r[c];
    out << "\n";
  }
  for (const std::string &n : log.notes())
    out << "  note: " << n << "\n";
}

// ── nav runs: run collections (docs/roadmap/NAV_RUN_COLLECTIONS.md) ──

static std::vector<std::string> nav_runs_list(const std::string &csv) {
  std::vector<std::string> out;
  std::stringstream ss(csv);
  std::string item;
  while (std::getline(ss, item, ','))
    if (!item.empty())
      out.push_back(item);
  return out;
}

static std::string nav_runs_num(double d) {
  if (std::isnan(d))
    return "-";
  std::ostringstream o;
  o << std::setprecision(4) << d;
  return o.str();
}

static void nav_runs_table(const std::vector<std::string> &head,
                           const std::vector<std::vector<std::string>> &rows, std::ostream &out) {
  std::vector<std::size_t> w(head.size());
  for (std::size_t c = 0; c < head.size(); ++c) {
    w[c] = head[c].size();
    for (const auto &r : rows)
      w[c] = std::max(w[c], r[c].size());
  }
  for (std::size_t c = 0; c < head.size(); ++c)
    out << (c ? "  " : "") << std::left << std::setw(static_cast<int>(w[c])) << head[c];
  out << std::right << "\n";
  for (const auto &r : rows) {
    for (std::size_t c = 0; c < r.size(); ++c)
      out << (c ? "  " : "") << std::left << std::setw(static_cast<int>(w[c])) << r[c];
    out << std::right << "\n";
  }
}

static int cmd_nav_runs(int argc, char **argv) {
  po::options_description desc(
      "cvc nav runs - read many training runs and episodes by world "
      "(docs/roadmap/NAV_RUN_COLLECTIONS.md)\n\n"
      "Operations:\n"
      "  index DIR            write DIR's cvc.nav.runs/1 index from its run logs and histories\n"
      "  ls RUNS...           the episodes (and trainings), filtered with --where\n"
      "  agg RUNS...          a metric's mean per group and bin, the interval over worlds\n"
      "  contrast RUNS...     B - A on a metric, paired on the collection's keys, per bin\n\n"
      "RUNS are cvc.nav.runs/1 indexes, directories, run logs or histories.\n\n"
      "  cvc nav runs index runs/b2 --out runs/b2/index.jsonl\n"
      "  cvc nav runs ls runs/b2 --where \"world.role == 'test'\" --columns "
      "world.short,policy,metrics.reach\n"
      "  cvc nav runs agg runs/b2 --metric metrics.reach --group policy --bin world.amp_m --each\n"
      "  cvc nav runs contrast runs/b2 --metric metrics.reach --a const --b state --bin "
      "world.buildings "
      "--quantiles 4 --trend world.buildings\n");
  std::string op, where, metric, columns, group, bin, edges, a, b, by = "policy", trend, json, out,
                                                                   cluster = "world";
  std::vector<std::string> paths;
  bool each = false;
  int quantiles = 0, resamples = 2000, limit = 50;
  std::uint64_t seed = 1;
  double level = 0.95;
  desc.add_options()("help,h", "show help")("op", po::value<std::string>(&op)->required(),
                                            "index, ls, agg or contrast")(
      "paths", po::value<std::vector<std::string>>(&paths)->required(), "the runs")(
      "where", po::value<std::string>(&where), "keep the episodes for which this holds")(
      "metric", po::value<std::string>(&metric), "agg, contrast: the column to average")(
      "columns", po::value<std::string>(&columns), "ls: the columns to print (comma-separated)")(
      "limit", po::value<int>(&limit)->default_value(50), "ls: at most this many rows (0: all)")(
      "group", po::value<std::string>(&group), "agg: group by these columns (comma-separated)")(
      "bin", po::value<std::string>(&bin), "agg, contrast: bin on this column")(
      "each", po::bool_switch(&each), "each value of --bin its own bin")(
      "edges", po::value<std::string>(&edges), "the bins' edges (comma-separated)")(
      "quantiles", po::value<int>(&quantiles)->default_value(0),
      "bins at this many quantiles of the per-world values")(
      "a", po::value<std::string>(&a), "contrast: the baseline (a value of --by)")(
      "b", po::value<std::string>(&b), "contrast: the one compared with it")(
      "by", po::value<std::string>(&by)->default_value(by), "contrast: the column naming A and B")(
      "trend", po::value<std::string>(&trend), "contrast: the slope of B - A against this column")(
      "resamples", po::value<int>(&resamples)->default_value(2000), "bootstrap resamples")(
      "seed", po::value<std::uint64_t>(&seed)->default_value(1),
      "bootstrap seed")("level", po::value<double>(&level)->default_value(0.95), "interval level")(
      "cluster", po::value<std::string>(&cluster)->default_value(cluster),
      "the column whose values the bootstrap resamples")(
      "json", po::value<std::string>(&json), "agg, contrast: also write the result here")(
      "out", po::value<std::string>(&out), "index: the file to write (default: stdout)");
  po::positional_options_description pos;
  pos.add("op", 1).add("paths", -1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);

  if (op == "index") {
    if (paths.size() != 1)
      throw std::invalid_argument("index takes one directory");
    const std::string text = cvc::nav::index_directory(paths[0]);
    if (out.empty()) {
      std::cout << text;
    } else {
      std::ofstream f(out);
      if (!f)
        throw std::runtime_error("cannot write " + out);
      f << text;
      std::cerr << "wrote " << out << "\n";
    }
    return 0;
  }

  const cvc::nav::run_collection c = cvc::nav::run_collection::open(paths);
  const std::vector<std::size_t> rows = c.where(where);
  for (const std::string &n : c.notes())
    std::cerr << "note: " << n << "\n";
  cvc::nav::run_bins bins;
  bins.column = bin;
  bins.each = each;
  bins.quantiles = quantiles;
  for (const std::string &e : nav_runs_list(edges))
    bins.edges.push_back(std::stod(e));
  cvc::nav::run_ci ci;
  ci.resamples = resamples;
  ci.seed = seed;
  ci.level = level;
  ci.cluster = cluster;
  auto write_json = [&](const std::string &text) {
    if (json.empty())
      return;
    std::ofstream f(json);
    if (!f)
      throw std::runtime_error("cannot write " + json);
    f << text << "\n";
  };

  if (op == "ls") {
    std::vector<std::string> cols = nav_runs_list(columns);
    if (cols.empty())
      cols = {"world.short", "world.role", "policy", "seed"};
    if (columns.empty())
      for (const cvc::nav::run_metric &m : c.metrics())
        cols.push_back("metrics." + m.name);
    std::vector<std::vector<std::string>> table;
    for (std::size_t i : rows) {
      if (limit > 0 && static_cast<int>(table.size()) >= limit)
        break;
      std::vector<std::string> r;
      for (const std::string &col : cols) {
        const cvc::nav::run_value *v = c.episodes()[i].get(col);
        r.push_back(!v ? "-" : (v->text ? v->str : nav_runs_num(v->num)));
      }
      table.push_back(std::move(r));
    }
    std::cout << rows.size() << " of " << c.episodes().size() << " episodes, "
              << c.trainings().size() << " trainings\n";
    nav_runs_table(cols, table, std::cout);
    return 0;
  }
  if (metric.empty())
    throw std::invalid_argument(op + " needs --metric");
  const std::string lvl = nav_runs_num(100.0 * level) + "%";
  if (op == "agg") {
    const cvc::nav::run_aggregate g =
        cvc::nav::aggregate(c, rows, metric, nav_runs_list(group), bins, ci);
    std::vector<std::string> head = nav_runs_list(group);
    if (!bin.empty())
      head.push_back(bin);
    for (const char *h : {"worlds", "n", "mean"})
      head.push_back(h);
    head.push_back(lvl + " interval");
    std::vector<std::vector<std::string>> table;
    for (const cvc::nav::run_cell &cell : g.cells) {
      std::vector<std::string> r = cell.group;
      if (!bin.empty())
        r.push_back(cell.bin);
      r.push_back(std::to_string(cell.clusters));
      r.push_back(std::to_string(cell.n));
      r.push_back(nav_runs_num(cell.mean));
      r.push_back("[" + nav_runs_num(cell.lo) + ", " + nav_runs_num(cell.hi) + "]");
      table.push_back(std::move(r));
    }
    std::cout << metric << " over " << rows.size() << " episodes (" << g.missing
              << " without it)\n";
    nav_runs_table(head, table, std::cout);
    write_json(g.to_json());
    return 0;
  }
  if (op == "contrast") {
    if (a.empty() || b.empty())
      throw std::invalid_argument("contrast needs --a and --b");
    const cvc::nav::run_contrast k = cvc::nav::contrast(c, rows, metric, a, b, bins, ci, trend, by);
    std::vector<std::string> head;
    if (!bin.empty())
      head.push_back(bin);
    for (const char *h : {"worlds", "pairs", "B - A"})
      head.push_back(h);
    head.push_back(lvl + " interval");
    head.push_back("p");
    head.push_back("p (Holm)");
    head.push_back("all bins together");
    std::vector<std::vector<std::string>> table;
    for (const cvc::nav::run_cell &cell : k.cells) {
      std::vector<std::string> r;
      if (!bin.empty())
        r.push_back(cell.bin);
      r.push_back(std::to_string(cell.clusters));
      r.push_back(std::to_string(cell.n));
      r.push_back(nav_runs_num(cell.mean));
      r.push_back("[" + nav_runs_num(cell.lo) + ", " + nav_runs_num(cell.hi) + "]");
      r.push_back(nav_runs_num(cell.p));
      r.push_back(nav_runs_num(cell.p_holm));
      r.push_back("[" + nav_runs_num(cell.lo_all) + ", " + nav_runs_num(cell.hi_all) + "]");
      table.push_back(std::move(r));
    }
    std::cout << metric << ": " << b << " - " << a << " by " << by << ", paired on";
    for (const std::string &key : k.keys)
      std::cout << " " << key;
    std::cout << " (" << k.unpaired_a << " of " << a << " and " << k.unpaired_b << " of " << b
              << " unpaired, " << k.duplicate << " repeated)\n";
    nav_runs_table(head, table, std::cout);
    if (!trend.empty())
      std::cout << "trend over " << trend << ": slope " << nav_runs_num(k.trend.slope) << " ["
                << nav_runs_num(k.trend.lo) << ", " << nav_runs_num(k.trend.hi) << "] per unit, "
                << k.trend.clusters << " worlds, " << k.trend.n << " pairs\n";
    write_json(k.to_json());
    return 0;
  }
  throw std::runtime_error("Unknown nav runs operation: " + op +
                           " (use index, ls, agg or contrast)");
}

static int cmd_nav(cvc::app &, int argc, char **argv) {
  if (argc >= 2 && std::string(argv[1]) == "runs")
    return cmd_nav_runs(argc - 1, argv + 1);
  po::options_description desc(
      "cvc nav - cvc::nav's lab: policies side by side, and watching one learn "
      "(docs/NAV_LAB.md)\n\n"
      "Operations:\n"
      "  log <file>        a run log (cvc.nav.run_log/v1): its arms, legs and Stats rows\n"
      "  scrub <history>   deploy every checkpoint a training history names on one scenario\n"
      "                    (cached at <history>.scrub/), and print each one's metrics\n"
      "  runs <op> ...     many runs and episodes by world: index, ls, agg, contrast\n"
      "                    (cvc nav runs --help)\n\n"
      "  cvc nav log run.cvcrun\n"
      "  cvc nav scrub run/history.jsonl --agents 8 --ticks 900 --report scrub.json\n"
      "  cvc nav scrub run/history.jsonl --plant kinematic\n");
  std::string op, file, scenario, report, plant = cvc::physics::scrub_default_plant();
  int run = -1, agents = 4;
  unsigned seed = 0;
  long ticks = 600;
  bool no_cache = false;
  desc.add_options()("help,h", "show help")("op", po::value<std::string>(&op)->required(),
                                            "log or scrub")(
      "file", po::value<std::string>(&file)->required(),
      "the run log, or the training history")("run", po::value<int>(&run)->default_value(-1),
                                              "scrub: which run of the history (-1: the last)")(
      "scenario", po::value<std::string>(&scenario),
      "scrub: an input trace whose world and agents to deploy on (default: the built-in blocks)")(
      "agents", po::value<int>(&agents)->default_value(4), "scrub: the built-in scenario's agents")(
      "seed", po::value<unsigned>(&seed)->default_value(0), "scrub: the built-in scenario's seed")(
      "ticks", po::value<long>(&ticks)->default_value(600), "scrub: each checkpoint's ticks")(
      "plant", po::value<std::string>(&plant)->default_value(plant),
      "scrub: what the agents drive: humvee (Jolt, colliding with the walls; the default with "
      "Jolt), roboracer, dynamic:humvee, ..., or kinematic (nav's bicycle, which drives through "
      "walls)")("report", po::value<std::string>(&report),
                "scrub: write every checkpoint's metrics here (cvc.nav.scrub/v1)")(
      "no-cache", po::bool_switch(&no_cache),
      "scrub: deploy every checkpoint again, cache nothing");
  po::positional_options_description pos;
  pos.add("op", 1).add("file", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  if (op == "log") {
    print_run_log(cvc::nav::run_log::read(file), std::cout);
    return 0;
  }
  if (op != "scrub")
    throw std::runtime_error("Unknown nav operation: " + op + " (use log or scrub)");
  const cvc::nav::training_history h = cvc::nav::read_training_history(file, run);
  for (const std::string &m : h.missing)
    std::cerr << "cvc nav scrub: not there: " << m << "\n";
  for (const std::string &s : h.skipped)
    std::cerr << "cvc nav scrub: not a .cvcnav, skipped: " << s << "\n";
  if (h.checkpoints.empty()) {
    std::cerr << "cvc nav scrub: " << file << " names no checkpoint (a .cvcnav) that is there\n";
    return 2;
  }
  cvc::nav::scrub_scenario s = scenario.empty() ? cvc::nav::default_scenario(agents, seed, ticks)
                                                : cvc::nav::scenario_from_trace(scenario, ticks);
  cvc::physics::plant_host::check(plant);
  s.plant = plant;
  cvc::nav::scrub_options o;
  o.use_cache = !no_cache;
  o.say = [](const std::string &line) { std::cout << line << "\n"; };
  o.plant = cvc::physics::scrub_plant();
  std::cout << "cvc nav scrub: " << h.checkpoints.size() << " checkpoints of " << file << " (run "
            << h.run + 1 << " of " << h.runs << ") on " << s.name << ", on " << s.plant << ", "
            << s.ticks << " ticks (scenario " << cvc::nav::scenario_hash(s) << ")\n";
  const std::vector<cvc::nav::scrub_entry> e = cvc::nav::scrub(h, s, o);
  const cvc::nav::panel_table t = cvc::nav::scrub_table(e, -1);
  for (const std::string &c : t.columns)
    std::cout << " " << std::setw(c == "at" ? 2 : 11) << (c == "at" ? "" : c);
  std::cout << "\n";
  for (const std::vector<std::string> &r : t.rows) {
    for (std::size_t c = 0; c < r.size(); ++c)
      std::cout << " " << std::setw(t.columns[c] == "at" ? 2 : 11) << r[c];
    std::cout << "\n";
  }
  if (!report.empty()) {
    std::ofstream out(report);
    out << cvc::nav::scrub_report_json(h, s, e) << "\n";
    if (!out)
      throw std::runtime_error("cannot write " + report);
    std::cout << "cvc nav scrub: the report is " << report << "\n";
  }
  return 0;
}

// ── ph-train: fit the learned port-Hamiltonian vehicle (cvc::ph) to plant logs ──

static int cmd_ph_train(cvc::app &, int argc, char **argv) {
  po::options_description desc(
      "cvc ph-train - fit cvc::ph's learned SE(2) port-Hamiltonian vehicle to cvc-plant-log runs\n"
      "(LieSPHGP's SE(2) recipe with its rollout loss; no Python)");
  // clang-format off
  desc.add_options()
    ("help,h", "show help")
    ("runs", po::value<std::vector<std::string>>()->multitoken()->required(),
     "cvc-plant-log --out directories (flights.npy + meta.json)")
    ("out,o", po::value<std::string>()->required(),
     "the fitted model (JSON, cvc-ph-se2/1; /2 with --steer-modulates)")
    ("steer-modulates",
     "steering (the runs' last input) modulates D and G instead of being a port, so only the "
     "drive supplies power; fit it to runs logged with --steer actual")
    ("inputs", po::value<std::string>(),
     "the inputs, comma-separated column names of the runs' layout (meta.json), ports first and "
     "the steering last (e.g. drive,steer or rim_front,rim_rear,steer from plant-log --wide); "
     "default: every input column")
    ("potential", po::value<std::string>()->default_value("world"),
     "world: V(x, y), learned on world position; none: no potential; terrain: the ground's logged "
     "slope under the wheels (ground_grade, ground_roll; else the body's grade, roll) times two "
     "learned coefficients (needs plant-log --wide runs)")
    ("eval-runs", po::value<std::vector<std::string>>()->multitoken(),
     "after training, report the mean model's rollout loss on these runs' windows (every seed, "
     "no noise): another environment's, held out")
    ("test-seeds", po::value<std::vector<int>>()->multitoken()->default_value({101}, "101"),
     "seeds held out: monitored, never trained on")
    ("noise", po::value<double>()->default_value(0.05, "0.05"), "observation noise sigma added to x, y, psi, v")
    ("noise-seed", po::value<std::uint64_t>()->default_value(0), "the noise's random seed")
    ("seed", po::value<std::uint64_t>()->default_value(0), "features, initial values, batches, draws")
    ("steps", po::value<int>()->default_value(5000), "optimizer steps")
    ("batch", po::value<int>()->default_value(16), "windows per step")
    ("window-points", po::value<int>()->default_value(101), "samples per training window")
    ("window-stride", po::value<int>()->default_value(75), "samples between window starts")
    ("substeps", po::value<int>()->default_value(1), "Lie-IMEX steps per sample interval")
    ("features", po::value<int>()->default_value(64), "random features per GP")
    ("no-v-gp", "V(x, y) linear only (no GP)")
    ("v-length", po::value<double>()->default_value(50.0), "V's GP length scale (m)")
    ("lr", po::value<double>()->default_value(3e-3), "Adam's learning rate (cosine-decayed)")
    ("level-lr", po::value<double>()->default_value(0.25), "Prodigy's schedule on the levels")
    ("final-lr-fraction", po::value<double>()->default_value(0.1), "the decay's floor")
    ("clip", po::value<double>()->default_value(1.0), "global gradient-norm clip (0: none)")
    ("kl-beta-max", po::value<double>()->default_value(1.0), "the KL weight's final value")
    ("kl-anneal", po::value<int>()->default_value(1000), "steps for the KL weight to rise")
    ("eval-every", po::value<int>()->default_value(500), "steps between monitor evaluations")
    ("eval-windows", po::value<int>()->default_value(64), "held-out windows the monitor reads")
    ("threads", po::value<int>()->default_value(0), "worker threads (0: all cores)")
    ("init", po::value<std::string>(), "continue from this model instead of a fresh one")
    ("dump-dataset", po::value<std::string>(),
     "also write the noisy train/test flights (npy) and their statistics to this directory")
    ("log-every", po::value<int>()->default_value(50), "steps between log lines");
  // clang-format on
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  namespace ph = cvc::ph;
  const auto runs = vm["runs"].as<std::vector<std::string>>();
  const auto test_seeds = vm["test-seeds"].as<std::vector<int>>();
  const double noise = vm["noise"].as<double>();
  const std::uint64_t noise_seed = vm["noise-seed"].as<std::uint64_t>();

  const std::string potential = vm["potential"].as<std::string>();
  if (potential != "world" && potential != "none" && potential != "terrain")
    throw std::invalid_argument("--potential is world, none or terrain");
  // The inputs: the named columns (and the attitude's, last, for the terrain potential).
  std::vector<std::string> inputs;
  if (vm.count("inputs")) {
    std::stringstream in(vm["inputs"].as<std::string>());
    for (std::string t; std::getline(in, t, ',');)
      if (!t.empty())
        inputs.push_back(t);
  }
  const auto pick = [&](const ph::se2_flights &f) {
    if (inputs.empty() && potential != "terrain")
      return f;
    std::vector<std::string> cols = inputs;
    if (cols.empty()) {
      if (f.columns.size() != static_cast<std::size_t>(f.width))
        throw std::runtime_error("--potential terrain needs runs whose meta.json names columns");
      cols.assign(f.columns.begin() + 6, f.columns.end());
    }
    if (potential == "terrain") {
      // The ground's slope under the wheels where the runs have it; else the body's attitude,
      // which also carries the suspension's pitch and roll.
      const bool ground =
          std::find(f.columns.begin(), f.columns.end(), "ground_grade") != f.columns.end();
      cols.push_back(ground ? "ground_grade" : "grade");
      cols.push_back(ground ? "ground_roll" : "roll");
    }
    return ph::select_inputs(f, cols);
  };
  const ph::se2_flights all = pick(ph::load_plant_log_runs(runs));
  const int terrain_dim = potential == "terrain" ? 2 : 0;
  const ph::se2_flights noisy =
      noise > 0.0 ? ph::add_observation_noise(all, noise, noise_seed) : all;
  const ph::se2_flights train_f = ph::select_seeds(noisy, test_seeds, false);
  const ph::se2_flights test_f = ph::select_seeds(noisy, test_seeds, true);
  if (train_f.count == 0)
    throw std::runtime_error("every flight is held out");
  const std::array<double, 3> twist = ph::twist_rms(train_f);
  std::vector<double> control = ph::control_rms(train_f);
  // An input that never moved in training (the ground's slope on flat ground, round-off of order
  // 1e-8) keeps a unit scale: dividing by an RMS of about zero would blow up every run where it
  // does move.
  for (double &c : control)
    if (!(c > 1e-6))
      c = 1.0;
  if (vm.count("dump-dataset")) {
    const fs::path dir(vm["dump-dataset"].as<std::string>());
    fs::create_directories(dir);
    const auto shape = [](const ph::se2_flights &f) {
      return std::vector<std::size_t>{f.count, f.rows, static_cast<std::size_t>(f.width)};
    };
    ph::write_npy((dir / "train.npy").string(), train_f.data, shape(train_f));
    ph::write_npy((dir / "test_noisy.npy").string(), test_f.data, shape(test_f));
    const ph::se2_flights clean = ph::select_seeds(all, test_seeds, true);
    ph::write_npy((dir / "test.npy").string(), clean.data, shape(clean));
    std::ofstream js((dir / "dataset.json").string());
    js << std::setprecision(17) << "{\"dt\": " << all.dt << ", \"noise\": " << noise
       << ", \"noise_seed\": " << noise_seed << ", \"train_flights\": " << train_f.count
       << ", \"test_flights\": " << test_f.count << "}\n";
  }

  const int points = vm["window-points"].as<int>();
  const int stride = vm["window-stride"].as<int>();
  ph::se2_model model;
  if (vm.count("init")) {
    // A model continues with its own scales: the inputs are divided by the RMS it was fit with.
    model = ph::se2_model::load(vm["init"].as<std::string>());
    if (model.setup.input_dim() != all.control_dim())
      throw std::runtime_error("--init's model has " + std::to_string(model.setup.input_dim()) +
                               " inputs; the runs have " + std::to_string(all.control_dim()));
    if ((model.setup.modulation_dim > 0) != (vm.count("steer-modulates") > 0))
      throw std::runtime_error("--init's model and --steer-modulates disagree on the steering");
    if (model.setup.terrain_dim() != terrain_dim)
      throw std::runtime_error("--init's model and --potential disagree");
  } else {
    ph::se2_init init;
    const int inputs_dim = all.control_dim() - terrain_dim; // the ports and the steering
    init.control_dim = inputs_dim;
    if (vm.count("steer-modulates")) {
      if (inputs_dim < 2)
        throw std::runtime_error("--steer-modulates needs a drive and a steering input");
      init.control_dim = inputs_dim - 1;
      init.modulation_dim = 1;
    }
    init.potential = potential == "none" ? ph::se2_potential::none
                                         : (potential == "terrain" ? ph::se2_potential::terrain
                                                                   : ph::se2_potential::world);
    init.features = vm["features"].as<int>();
    init.v_gp = !vm.count("no-v-gp");
    init.v_length = vm["v-length"].as<double>();
    model = ph::se2_model::initialize(init, vm["seed"].as<std::uint64_t>(), twist, control, all.dt,
                                      vm["substeps"].as<int>());
  }
  const ph::se2_windows train =
      ph::cut_windows(ph::scale_controls(train_f, model.control_scale), points, stride);
  const ph::se2_windows test =
      test_f.count
          ? ph::cut_windows(ph::scale_controls(test_f, model.control_scale), points, stride)
          : ph::se2_windows{};
  ph::se2_train_config cfg;
  cfg.seed = vm["seed"].as<std::uint64_t>();
  cfg.total_steps = vm["steps"].as<int>();
  cfg.batch_size = vm["batch"].as<int>();
  cfg.kl_beta_max = vm["kl-beta-max"].as<double>();
  cfg.kl_anneal_steps = vm["kl-anneal"].as<int>();
  cfg.eval_every = vm["eval-every"].as<int>();
  cfg.eval_windows = vm["eval-windows"].as<int>();
  cfg.threads = vm["threads"].as<int>();
  cfg.optimizer.learning_rate = vm["lr"].as<double>();
  cfg.optimizer.level_learning_rate = vm["level-lr"].as<double>();
  cfg.optimizer.final_learning_fraction = vm["final-lr-fraction"].as<double>();
  cfg.optimizer.gradient_clip_norm = vm["clip"].as<double>();
  const int log_every = std::max(1, vm["log-every"].as<int>());

  std::cout << std::setprecision(6) << "ph-train: " << all.count << " flights x " << all.rows
            << " rows at dt " << all.dt << " s; " << train_f.count << " train / " << test_f.count
            << " held out; windows " << train.count << " / " << test.count << " of " << points
            << " points\n  twist scale " << model.twist_scale[0] << " " << model.twist_scale[1]
            << " " << model.twist_scale[2] << "; control scale";
  for (double c : model.control_scale)
    std::cout << " " << c;
  std::cout << "; parameters " << model.params.size() << "\n";
  const auto started = std::chrono::steady_clock::now();
  const std::size_t batch = std::min<std::size_t>(std::max(cfg.batch_size, 1), train.count);
  std::size_t dropped = 0; // training windows whose rollout left the finite numbers
  ph::se2_train_rollout(
      model, train, test.count ? &test : nullptr, cfg, [&](const ph::se2_train_event &ev) {
        if (ev.objective.healthy < batch) {
          dropped += batch - ev.objective.healthy;
          std::cout << "step " << ev.step << ": " << batch - ev.objective.healthy
                    << " window(s) diverged; left out of the loss and the gradient\n";
        }
        if (ev.step % log_every && ev.step != 1 && !ev.evaluated)
          return;
        const double s =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << "step " << std::setw(6) << ev.step << " loss " << ev.objective.value
                  << " rollout " << ev.objective.rollout << " kl " << ev.objective.kl << " beta "
                  << ev.beta << " |g| " << ev.gradient_norm << " (" << s << " s)";
        if (ev.evaluated)
          std::cout << "  MONITOR test " << ev.test_loss << " train subset " << ev.train_loss
                    << " prodigy d " << ev.prodigy_d[0] << " " << ev.prodigy_d[1] << " "
                    << ev.prodigy_d[2] << " " << ev.prodigy_d[3];
        std::cout << "\n" << std::flush;
      });
  // The mean model's rollout loss on clean windows: the training seeds', the held-out seeds' and,
  // with --eval-runs, another environment's.
  // The rollout loss averages the windows that stayed finite: each is reported with how many did.
  std::size_t finite = 0, windows = 0;
  const auto loss_on = [&](const ph::se2_flights &f) {
    finite = windows = 0;
    if (f.count == 0)
      return std::numeric_limits<double>::quiet_NaN();
    const ph::se2_windows w =
        ph::cut_windows(ph::scale_controls(f, model.control_scale), points, stride);
    const ph::se2_objective o = ph::se2_rollout_objective(model, w, nullptr, nullptr, 0.0);
    finite = o.healthy;
    windows = w.count;
    return o.healthy ? o.rollout : std::numeric_limits<double>::quiet_NaN();
  };
  const auto count = [&]() {
    return " (" + std::to_string(finite) + " of " + std::to_string(windows) + " windows finite)";
  };
  const double final_train = loss_on(ph::select_seeds(all, test_seeds, false));
  std::cout << "final, the mean model on clean windows: train " << final_train << count();
  const double final_test = loss_on(ph::select_seeds(all, test_seeds, true));
  std::cout << ", held-out seeds " << final_test << count();
  double final_eval = std::numeric_limits<double>::quiet_NaN();
  if (vm.count("eval-runs")) {
    final_eval =
        loss_on(pick(ph::load_plant_log_runs(vm["eval-runs"].as<std::vector<std::string>>())));
    std::cout << ", eval runs " << final_eval << count();
  }
  std::cout << "\n";
  std::string run_list;
  for (const auto &r : runs)
    run_list += (run_list.empty() ? "" : ";") + r;
  std::string seeds;
  for (int s : test_seeds)
    seeds += (seeds.empty() ? "" : ",") + std::to_string(s);
  model.provenance = {{"source", "cvc ph-train (libcvc cvc::ph, rollout loss)"},
                      {"runs", run_list},
                      {"test_seeds", seeds},
                      {"noise", std::to_string(noise)},
                      {"noise_seed", std::to_string(noise_seed)},
                      {"seed", std::to_string(cfg.seed)},
                      {"steps", std::to_string(cfg.total_steps)},
                      {"batch", std::to_string(cfg.batch_size)},
                      {"window_points", std::to_string(points)},
                      {"window_stride", std::to_string(stride)}};
  model.provenance.emplace_back("diverged_windows", std::to_string(dropped));
  model.provenance.emplace_back("steering", model.setup.modulation_dim > 0 ? "modulation" : "port");
  if (vm.count("inputs"))
    model.provenance.emplace_back("inputs", vm["inputs"].as<std::string>());
  model.provenance.emplace_back("potential", potential);
  model.provenance.emplace_back("final_train_loss", std::to_string(final_train));
  model.provenance.emplace_back("final_test_loss", std::to_string(final_test));
  if (vm.count("eval-runs"))
    model.provenance.emplace_back("final_eval_loss", std::to_string(final_eval));
  model.save(vm["out"].as<std::string>());
  std::cout << "wrote " << vm["out"].as<std::string>() << " (" << dropped
            << " diverged training windows left out)\n";
  return 0;
}

// ===========================================================================
// Command dispatch table
// ===========================================================================

// ---------------------------------------------------------------------------
// cvc segment: cvc::segment_seeded (cvc/volume/segmentation.h), the VolumeRover GenSeg port
// ---------------------------------------------------------------------------

// The legacy flags: VolumeGridRover's Segmentation tab and GenSeg's entry took the thresholds as
// integers on the 0..255 scale the volume is rescaled to. --tlow v / --thigh v become
// --t-low=v / --t-high=v with --normalized-thresholds.
static std::vector<std::string> segment_legacy_flags(int argc, char **argv) {
  std::vector<std::string> out;
  bool normalized = false;
  // argv[0] is the command, as command_line_parser(argc, argv) skips it.
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool low = a == "--tlow" || a.rfind("--tlow=", 0) == 0;
    const bool high = a == "--thigh" || a.rfind("--thigh=", 0) == 0;
    if (!low && !high) {
      out.push_back(a);
      continue;
    }
    std::string v;
    const std::size_t eq = a.find('=');
    if (eq != std::string::npos) {
      v = a.substr(eq + 1);
    } else {
      if (i + 1 >= argc)
        throw std::runtime_error("cvc segment: " + a + " needs a value");
      v = argv[++i];
    }
    out.push_back(std::string(low ? "--t-low=" : "--t-high=") + v);
    if (!normalized) {
      out.push_back("--normalized-thresholds");
      normalized = true;
    }
  }
  return out;
}

// "name:i,j,k" (or "name=i,j,k"): one seed of class `name`.
static void add_seed_arg(cvc::point_classes &pc, const std::string &s, int variable, int timestep) {
  const std::size_t sep = s.find_last_of(":=");
  int ijk[3];
  char tail = 0;
  if (sep == std::string::npos || sep == 0 ||
      std::sscanf(s.c_str() + sep + 1, "%d,%d,%d%c", &ijk[0], &ijk[1], &ijk[2], &tail) != 3)
    throw std::runtime_error("cvc segment: --seed " + s + " is not name:i,j,k");
  pc.add(s.substr(0, sep), ijk[0], ijk[1], ijk[2], variable, timestep);
}

static int cmd_segment(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc segment - seeded segmentation of a volume (the VolumeRover GenSeg port, Bajaj, Yu and "
      "Auer, J. Struct. Biol. 2003)\n\n"
      "Fronts grow from each point class's seeds by fast marching, slowing at edges, and stop "
      "where they meet another class's front or a voxel below --t-low; the smoothed volume's "
      "local maxima above --t-high join the class whose front reaches them first. Writes the "
      "labels (UChar: the class index, 255 for none) to the output, and each class's voxels "
      "(zero elsewhere) beside it as <stem>_class_<n><ext>. The seeds come from a point-class "
      "file (--seeds: VolumeGridRover's .vgr, or .pts) or the command line (--seed). The legacy "
      "--tlow / --thigh take the thresholds on the 0..255 scale the volume is rescaled to.\n\n"
      "--automatic critical-points is the paper's automatic mode: the critical points of the "
      "volume's gradient field after anisotropic gradient vector diffusion seed two more "
      "classes, \"feature\" (maxima) and \"background\" (minima), so no seeds are needed; the "
      "--cp-* flags tune it (--cp-feature-threshold moves dim maxima to the background, "
      "--cp-background-threshold bright minima to the feature).\n\n"
      "Examples:\n"
      "  cvc segment map.rawiv --seeds classes.vgr --tlow 40 --thigh 200 -o labels.rawiv\n"
      "  cvc segment map.mrc --seed virus:40,40,40 --seed solvent:2,2,2 --t-low 0.1 --t-high "
      "0.8 -o labels.rawiv\n"
      "  cvc segment map.rawiv --automatic critical-points -o labels.rawiv\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume")(
      "output,o", po::value<std::string>()->required(), "output volume for the labels")(
      "seeds,s", po::value<std::string>(), "point-class file of the seeds (.vgr, .pts)")(
      "seed", po::value<std::vector<std::string>>()->composing(),
      "a seed, name:i,j,k (repeatable): a voxel of class `name`")(
      "border", po::value<std::string>(),
      "write the border voxels (where a front stopped), \"i j k\" a line, to this file")(
      "seconds", po::value<double>()->default_value(0.0),
      "report progress every this many seconds (0: never)");
  cvc::add_param_options<cvc::seeded_segmentation_params>(desc);

  const std::vector<std::string> args = segment_legacy_flags(argc, argv);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(args).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const cvc::param_result<cvc::seeded_segmentation_params> pr =
      cvc::params_from_options<cvc::seeded_segmentation_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc segment: " + pr.message());
  const cvc::seeded_segmentation_params &p = pr.value;

  const std::string input = vm["input"].as<std::string>();
  const std::string output = vm["output"].as<std::string>();
  cvc::volume vol(app);
  vol.read(input);

  cvc::point_classes seeds;
  if (vm.count("seeds")) {
    cvc::point_class_read_params rp;
    rp.dims = {int(vol.XDim()), int(vol.YDim()), int(vol.ZDim())};
    rp.bbox = {vol.XMin(), vol.YMin(), vol.ZMin(), vol.XMax(), vol.YMax(), vol.ZMax()};
    rp.variable = p.variable;
    rp.timestep = p.timestep;
    seeds = cvc::read_point_classes(app, vm["seeds"].as<std::string>(), rp);
  }
  if (vm.count("seed"))
    for (const std::string &s : vm["seed"].as<std::vector<std::string>>())
      add_seed_arg(seeds, s, p.variable, p.timestep);
  if (seeds.point_count() == 0 && p.automatic != cvc::seed_mode::critical_points)
    throw std::runtime_error("cvc segment: no seeds: give --seeds <file> or --seed name:i,j,k "
                             "(or --automatic critical-points, which needs none)");

  // The stepper, so a long run can report its progress. A step of 2^18 units is a few hundredths
  // of a second, and big enough for the per-voxel passes to spread over the app's compute pool
  // (a smaller one runs them on this thread).
  cvc::segment_stepper stepper(vol, std::move(seeds), p);
  const double every = vm["seconds"].as<double>();
  auto last = std::chrono::steady_clock::now();
  while (!stepper.step(std::size_t(1) << 18)) {
    if (every > 0 &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count() >= every) {
      std::cerr << "cvc segment: " << stepper.status() << "\n";
      last = std::chrono::steady_clock::now();
    }
  }
  cvc::seeded_segmentation r = stepper.take();

  r.labels.write(output);
  const std::size_t dot = output.find_last_of('.');
  const std::size_t sep = output.find_last_of("/\\");
  const bool has_ext = dot != std::string::npos && (sep == std::string::npos || dot > sep);
  const std::string stem = has_ext ? output.substr(0, dot) : output;
  const std::string ext = has_ext ? output.substr(dot) : std::string();
  for (std::size_t c = 0; c < r.classes.size(); ++c) {
    char n[16];
    std::snprintf(n, sizeof n, "_class_%02zu", c);
    r.classes[c].write(stem + n + ext);
  }
  if (vm.count("border")) {
    const std::string file = vm["border"].as<std::string>();
    std::ofstream b(file);
    if (!b)
      throw std::runtime_error("cvc segment: cannot write " + file);
    for (const auto &v : r.border)
      b << v[0] << " " << v[1] << " " << v[2] << "\n";
  }
  for (const std::string &w : r.warnings)
    std::cerr << "cvc segment: warning: " << w << "\n";
  std::size_t labelled = 0;
  for (std::size_t n : r.class_voxels)
    labelled += n;
  std::cout << "Wrote the labels of " << r.class_names.size() << " classes (" << labelled
            << " voxels labelled, " << r.border.size() << " on borders, " << r.classified_seeds
            << " of " << r.automatic_seeds << " automatic seeds classified) to " << output;
  if (!r.classes.empty())
    std::cout << ", and the class volumes to " << stem << "_class_NN" << ext;
  std::cout << "\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cvc capsid-seeds / cvc rotate-seeds: VolUtils' seed generators (cvc/volume/seed_generators.h,
// transfix/libcvc#123)
// ---------------------------------------------------------------------------

static int cmd_capsid_seeds(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc capsid-seeds - seeds for a virus map (VolUtils' criticalPntsToSeed, SegSubunit's "
      "FindCriticalPoints)\n\n"
      "The map's local maxima above --t-low, thresholded so that about 3000 T of them are kept "
      "(T = h^2 + hk + k^2, the capsid's triangulation number), as class \"maxima\"; when there "
      "are few, its gradient magnitude's local maxima too, as class \"saddles\". Writes them as "
      "point classes (.vgr, or .pts) for cvc segment --seeds or rotate-seeds.\n\n"
      "Examples:\n"
      "  cvc capsid-seeds map.rawiv -o seeds.vgr --h 2 --k 1 --t-low 40\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "input volume")(
      "output,o", po::value<std::string>()->required(), "output point classes (.vgr, .pts)");
  cvc::add_param_options<cvc::capsid_seed_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const auto pr = cvc::params_from_options<cvc::capsid_seed_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc capsid-seeds: " + pr.message());
  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  const cvc::point_classes pc = cvc::capsid_critical_points(vol, pr.value);
  const std::string out = vm["output"].as<std::string>();
  cvc::write_point_classes(app, pc, out);
  std::cout << "Wrote " << pc.classes.at(0).size() << " maxima and " << pc.classes.at(1).size()
            << " saddles to " << out << "\n";
  return 0;
}

static int cmd_rotate_seeds(cvc::app &app, int argc, char **argv) {
  po::options_description desc(
      "cvc rotate-seeds - N-fold rotational copies of seeds (VolUtils' SeedProduce, "
      "SeedProduceRegardingAxis)\n\n"
      "Every point of --seeds, rotated by 2 pi n / --folds about an axis (--axis x,y,z through "
      "--center x,y,z, world units; by default z through the volume's centre), as the nearest "
      "voxel of the volume: class \"Class n\" holds the n-th rotation. --from names the volume "
      "the seeds were marked on, when that is a cut of this one. Writes point classes.\n\n"
      "Examples:\n"
      "  cvc rotate-seeds map.rawiv --seeds one_unit.vgr --folds 5 -o five.vgr\n"
      "  cvc rotate-seeds map.rawiv --seeds s.vgr --from cut.rawiv --folds 3 --axis [0,1,1] "
      "-o three.vgr\n");
  desc.add_options()("help,h", "show help")("input,i", po::value<std::string>()->required(),
                                            "the volume the copies are voxels of")(
      "output,o", po::value<std::string>()->required(), "output point classes (.vgr, .pts)")(
      "seeds,s", po::value<std::string>()->required(), "the seeds' point classes (.vgr, .pts)")(
      "from", po::value<std::string>(), "the volume the seeds were marked on (default: input)");
  cvc::add_param_options<cvc::rotation_seed_params>(desc);
  po::positional_options_description pos;
  pos.add("input", 1).add("output", 1);
  po::variables_map vm;
  po::store(po::command_line_parser(argc, argv).options(desc).positional(pos).run(), vm);
  if (vm.count("help")) {
    std::cout << desc << "\n";
    return 0;
  }
  po::notify(vm);
  const auto pr = cvc::params_from_options<cvc::rotation_seed_params>(vm);
  if (!pr.ok())
    throw std::runtime_error("cvc rotate-seeds: " + pr.message());
  cvc::volume vol(app);
  vol.read(vm["input"].as<std::string>());
  cvc::dimension from_dims = vol.voxel_dimensions();
  cvc::bounding_box from_box = vol.boundingBox();
  if (vm.count("from")) {
    const cvc::volume_file_info info(app, vm["from"].as<std::string>());
    from_dims = info.voxel_dimensions();
    from_box = info.boundingBox();
  }
  cvc::point_class_read_params rp;
  rp.dims = {int(from_dims.XDim()), int(from_dims.YDim()), int(from_dims.ZDim())};
  rp.bbox = {from_box.minx, from_box.miny, from_box.minz,
             from_box.maxx, from_box.maxy, from_box.maxz};
  rp.variable = pr.value.variable;
  rp.timestep = pr.value.timestep;
  const cvc::point_classes seeds = cvc::read_point_classes(app, vm["seeds"].as<std::string>(), rp);
  const cvc::point_classes pc = cvc::rotated_seeds(seeds, from_dims, from_box, vol, pr.value);
  const std::string out = vm["output"].as<std::string>();
  cvc::write_point_classes(app, pc, out);
  std::cout << "Wrote " << pc.point_count() << " points in " << pc.classes.size() << " classes to "
            << out << "\n";
  return 0;
}

struct command_entry {
  const char *name;
  const char *category;
  const char *help;
  int (*func)(cvc::app &, int, char **);
};

// clang-format off
static const command_entry commands[] = {
  // ── File info ──
  {"info",           "File Info",       "display file metadata (volume or geometry)",     cmd_info},
  {"stats",          "File Info",       "compute volume statistics",                      cmd_stats},

  // ── File conversion ──
  {"copy",           "Conversion",      "copy/convert files (auto-detects type)",         cmd_copy},
  {"convert",        "Conversion",      "convert volume format or voxel type",            cmd_convert},
  {"extract",        "Conversion",      "extract a variable/timestep from a volume",      cmd_extract},

  // ── Geometry processing ──
#ifdef CVC_ENABLE_SDF
  {"sdf",            "Geometry",        "compute signed distance field from geometry",    cmd_sdf},
#endif
#ifdef CVC_ENABLE_MESHER
  {"iso",            "Geometry",        "extract isosurface from volume",                 cmd_iso},
  {"tetrahedralize", "Geometry",        "extract tetrahedral mesh from volume",           cmd_tetrahedralize},
  {"skeleton",       "Geometry",        "skeleton of a point cloud (strands and sheets)", cmd_skeleton},
  {"hexahedralize",  "Geometry",        "extract hexahedral mesh from volume",            cmd_hexahedralize},
  {"tetrahedralize2","Geometry",        "extract dual-tet (tet2) mesh from volume",       cmd_tetrahedralize2},
  {"layer-mesh",     "Geometry",        "mesh layer between two isosurfaces",             cmd_layer_mesh},
#endif
  {"tile",           "Geometry",        "surfaces between a contour stack's slices",      cmd_tile},
  {"cocone",         "Geometry",        "watertight surface through a point cloud",       cmd_cocone},
  {"hls",            "Geometry",        "level-set field through points or a molecule's atoms", cmd_hls},
  {"pockets",        "Geometry",        "pockets, tunnels and voids of a surface",        cmd_pockets},
  {"curate",         "Geometry",        "fill a surface's small pockets and tunnels",     cmd_curate},
  {"supersecondary", "Geometry",        "a shape's inside split into segments",            cmd_supersecondary},
  {"secondary",      "Geometry",        "helices and sheets of a map's isosurface",       cmd_secondary},

  // ── Molecules ──
  {"mol-info",       "Molecules",       "what a molecule file holds (tree, torsions)",    cmd_mol_info},
  {"mol-convert",    "Molecules",       "write a molecule as PDB, PQR, XYZR or PTS",      cmd_mol_convert},
  {"mol-view",       "Molecules",       "a molecule as a mesh: spheres, sticks, cartoon", cmd_mol_view},
  {"mol-blur",       "Molecules",       "a molecule's density as a volume",                cmd_mol_blur},
  {"mol-ses",        "Molecules",       "a molecule's solvent-excluded surface field",     cmd_mol_ses},
  {"mol-surface",    "Molecules",       "a molecule's surface, its area and volume",        cmd_mol_surface},
  {"mol-skin",       "Molecules",       "a receptor's skin points from its surface",       cmd_mol_skin},
  {"mol-populate",   "Molecules",       "a receptor's skin points on a grid",              cmd_mol_populate},
  {"mol-f2d",        "Molecules",       "F2Dock's input file from a molecule and its points", cmd_mol_f2d},
  {"mol-dock-input", "Molecules",       "F2Dock's parameter file for a docking run", cmd_mol_dock_input},
  {"mol-dock-results", "Molecules",     "F2Dock's pose table and a posed ligand", cmd_mol_dock_results},

  // ── Volume arithmetic ──
  {"add",            "Vol Arithmetic",  "add two volumes element-wise",                   cmd_add},
  {"subtract",       "Vol Arithmetic",  "subtract two volumes element-wise",              cmd_subtract},
  {"scale",          "Vol Arithmetic",  "multiply volume by scalar",                      cmd_scale},
  {"normalize",      "Vol Arithmetic",  "remap voxel values to [min, max]",               cmd_normalize},
  {"clip",           "Vol Arithmetic",  "zero voxels above threshold",                    cmd_clip},
  {"negate",         "Vol Arithmetic",  "negate all voxel values",                        cmd_negate},
  {"mask",           "Vol Arithmetic",  "apply mask volume",                              cmd_mask},
  {"downsample",     "Vol Arithmetic",  "reduce volume resolution",                      cmd_downsample},
  {"difference",     "Vol Arithmetic",  "absolute difference |a - b| of two volumes",    cmd_difference},
  {"clamp-min",      "Vol Arithmetic",  "raise voxels below a floor up to it",           cmd_clamp_min},
  {"average",        "Vol Arithmetic",  "element-wise average of N volumes",             cmd_average},

  // ── Volume transforms ──
  {"rotate",         "Vol Transform",   "rotate volume around Z-axis",                   cmd_rotate},
  {"resize",         "Vol Transform",   "resample volume to new voxel dimensions",       cmd_resize},

  // ── Filters ──
  {"bilateral",      "Filters",         "edge-preserving bilateral noise filter",        cmd_bilateral},
  {"contrast",       "Filters",         "Zeyun's contrast enhancement",                  cmd_contrast},
  {"anisotropic",    "Filters",         "anisotropic diffusion (edge-preserving)",       cmd_anisotropic},
  {"gdtv",           "Filters",         "Dr. Zhang's GDTV filter",                       cmd_gdtv},
  {"filter",         "Filters",         "the four filters as a resumable job (VolumeRover2's defaults)", cmd_filter},

  // ── Analysis ──
  {"ssim",           "Analysis",        "compute SSIM between two volumes",              cmd_ssim},
  {"compare",        "Analysis",        "exact voxel comparison (nonzero exit on mismatch)", cmd_compare},
  {"segment",        "Analysis",        "seeded segmentation (GenSeg): labels and class volumes", cmd_segment},
  {"materials",      "Analysis",        "EM material classification: labels, Gaussians and roles", cmd_materials},
  {"capsid-seeds",   "Analysis",        "seeds for a virus map: maxima kept for its T-number (VolUtils)", cmd_capsid_seeds},
  {"rotate-seeds",   "Analysis",        "N-fold rotational copies of seeds about an axis (VolUtils)", cmd_rotate_seeds},

  // ── Projection / Reconstruction ──
  {"project",        "Projection",      "forward ray projection",                        cmd_project},
  {"backproject",    "Projection",      "filtered back-projection (FBP)",                cmd_backproject},

  // ── Image I/O ──
  {"vol2img",        "Image I/O",       "export volume slices as images",                cmd_vol2img},
  {"img2vol",        "Image I/O",       "import image stack as volume",                  cmd_img2vol},
  {"import",         "Image I/O",       "a DICOM series or a MATLAB .mat array as a volume", cmd_import},
  {"rgba-merge",     "Image I/O",       "merge 4 volumes into RGBA",                     cmd_rgba_merge},

  // ── Test data ──
  {"bunny",          "Test Data",       "output Stanford bunny geometry or SDF",         cmd_bunny},

  // ── State & Distributed ──
  {"serve",          "State Server",    "run headless CVC state server",                 cmd_serve},
  {"exec",           "State Exec",      "run state_exec script",                         cmd_exec},
  {"coverage",       "State Exec",      "report DSL coverage (cvc coverage report)",     cmd_coverage},
  {"state",          "State",           "get/set/list state tree values",                cmd_state},
  {"cluster-status", "State Server",    "display cluster health report",                 cmd_cluster_status},
  {"ps",             "State Exec",      "list state_exec processes",                     cmd_ps},
  {"jobs",           "State Exec",      "the job layer: its kinds, and a store's records",cmd_jobs},

  // ── Vehicle physics ──
  {"plant-log",      "Vehicle Physics", "log nav driving Jolt vehicles for plant fitting", cmd_plant_log},
  {"ph-train",       "Vehicle Physics", "fit the learned port-Hamiltonian vehicle to plant logs", cmd_ph_train},
  {"ph",             "Vehicle Physics", "composed port-Hamiltonian systems: info, simulate, check", cmd_ph},

  // ── Robots ──
  {"mujoco",         "Robots",          "a MuJoCo robot on libcvc terrain: info, or a stand and push trial", cmd_mujoco},

  // ── Replay ──
  {"trace",          "Replay",          "an input trace: info, or verify by replaying it", cmd_trace},
  {"nav",            "Replay",          "cvc::nav's lab: a run log's Stats, or scrub a training run's checkpoints", cmd_nav},

  // ── Worlds ──
  {"terrain",        "Worlds",          "a generated world's identity: hash, resolve, verify; families, splits, sealed sets", cmd_terrain},

  // ── Network (legacy XMLRPC) ──
#ifdef USING_XMLRPC
  {"server",         "Network",         "start XMLRPC server",                           cmd_server},
  {"client",         "Network",         "call XMLRPC method on remote server",           cmd_client},
#endif
};
// clang-format on

static const int num_commands = sizeof(commands) / sizeof(commands[0]);

static void print_usage() {
  std::cout << "cvc - Unified CLI for the CVC computational geometry library\n\n"
            << "Usage: cvc <command> [options]\n\n";

  // Print commands grouped by category
  std::string current_category;
  for (int i = 0; i < num_commands; ++i) {
    if (current_category != commands[i].category) {
      current_category = commands[i].category;
      std::cout << "  " << current_category << ":\n";
    }
    std::cout << "    " << std::left << std::setw(18) << commands[i].name << commands[i].help
              << "\n";
  }
  std::cout << "\nRun 'cvc <command> --help' for command-specific options.\n";
}

int main(int argc, char **argv) {
  if (argc < 2) {
    print_usage();
    return 1;
  }

  std::string cmd = argv[1];
  if (cmd == "--help" || cmd == "-h") {
    print_usage();
    return 0;
  }
  if (cmd == "--version" || cmd == "-V") {
    std::cout << "cvc (libcvc) built " << __DATE__ << "\n";
    return 0;
  }

  for (int i = 0; i < num_commands; ++i) {
    if (cmd == commands[i].name) {
      try {
        cvc::app app; // the command's, gone (its threads joined) before main returns
        return commands[i].func(app, argc - 1, argv + 1);
      } catch (const std::exception &e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
      }
    }
  }

  std::cerr << "Unknown command: " << cmd << "\n\n";
  print_usage();
  return 1;
}
