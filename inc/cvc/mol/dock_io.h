/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol docking files (cvc/mol/dock.h holds the data; TexMol roadmap T4): F2Dock's parameter
// file and its pose table, each app's own readers and writers, as cvc/mol/f2d_io.h's are for F2D.
//
//   cvc::mol::dock_params p;
//   cvc::mol::dock_inputs in;  in.receptor_f2d = "r.f2d";  in.output = "r_out.txt";
//   cvc::mol::write_dock_input(app, p, in, "job.inp");            // F2Dock's .inp
//   cvc::mol::dock_results r = cvc::mol::read_dock_results(app, "r_out.txt");
//
// The built-in formats:
//   .inp   F2Dock's parameter file: "<key> <value>" a line, # a comment. The writer writes what
//          F2DockClient's DockingParams::prepareInputFile wrote, in its order, with the input
//          files first (as its dockControl copied them in) and the keys the engine reads for
//          every value of dock_params. The reader takes those keys back, case ignored, as
//          F2Dock's own parser does. A key it does not know goes to the inputs' extra, as it
//          is, and the writer writes it last, so a file read and written again keeps it. The
//          reader gives the parameters and the inputs it found.
//   .out   F2Dock's pose table, as src/f2dock/Docking.cpp's printInputParamters and
//          printIntermediateStats wrote it: the echoed parameters, "# OUTPUT FORMAT: <n>" and one
//          "# COLNAME <name> <type> <doc>" a column, then the rows between "# START PEAKS" and
//          "# END PEAKS", then the run's statistics. The reader reads the columns by their
//          COLNAME lines, as TexMol's F2DockClient did, so the 32-column table, the 29-column one
//          and GB-Rerank's (four columns more) all read; a row is split on whitespace. It keeps
//          the poses best first (rank 1 first), where the file writes them worst first. F2Dock
//          names each column once, in the order the rows carry: a file whose COLNAME lines are
//          not one a column (an old antibody build wrote a line a column it might write, 57 of
//          them over 32 values) is refused, naming both counts, rather than read wrongly.
//
// The data system decodes and encodes the same (cvc/ariadne/data.h: as dock_results, by .out, and
// as dock_input).
//
// Everything here holds no state of its own: no statics, no globals.

#ifndef CVC_MOL_DOCK_IO_H
#define CVC_MOL_DOCK_IO_H

#include <cvc/core/file_handler_registry.h>
#include <cvc/mol/dock.h>
#include <iosfwd>
#include <string>
#include <vector>

namespace cvc {
class app;

namespace mol {

// One format's reader and writer of docking results, as f2d_file_io is F2D's. Errors are
// molecule_file_error.
struct dock_results_file_io {
  virtual ~dock_results_file_io() = default;
  virtual const std::string &id() const = 0;
  virtual const std::vector<std::string> &extensions() const = 0;
  virtual bool can_read() const = 0;
  virtual bool can_write() const { return false; }
  virtual dock_results read(app &ctx, const std::string &filename) const; // throws "can't read"
  virtual void write(app &ctx, const dock_results &r, const std::string &filename) const;
};

// The same for a run's parameters and its input files.
struct dock_input_file_io {
  virtual ~dock_input_file_io() = default;
  virtual const std::string &id() const = 0;
  virtual const std::vector<std::string> &extensions() const = 0;
  virtual bool can_read() const = 0;
  virtual bool can_write() const { return false; }
  virtual void read(app &ctx, const std::string &filename, dock_params &p,
                    dock_inputs &in) const; // throws "can't read"
  virtual void write(app &ctx, const dock_params &p, const dock_inputs &in,
                     const std::string &filename) const;
};

// The app's formats, the built-in ones registered the first time an app asks. Safe from any
// thread.
file_handler_registry<dock_results_file_io> &dock_results_handlers(app &ctx);
file_handler_registry<dock_input_file_io> &dock_input_handlers(app &ctx);

// Read or write with the first of the app's handlers for the file's extension that can. Throws
// molecule_file_error when none can, the file can't be opened or written, or a line can't be read.
dock_results read_dock_results(app &ctx, const std::string &filename);
void write_dock_results(app &ctx, const dock_results &r, const std::string &filename);
dock_input read_dock_input(app &ctx, const std::string &filename);
void write_dock_input(app &ctx, const dock_input &in, const std::string &filename);
// The same, with the parameters and the files apart.
void read_dock_input(app &ctx, const std::string &filename, dock_params &p, dock_inputs &in);
void write_dock_input(app &ctx, const dock_params &p, const dock_inputs &in,
                      const std::string &filename);

// The built-in formats on streams, for the handlers and the data system's codecs; `name` is what
// an error message calls the stream.
dock_results read_dock_results(std::istream &in, const std::string &name = "<out>");
// The table again, in F2Dock's shape: the parameters it echoed, the COLNAME lines for the columns
// the poses carry, the rows worst first, and the statistics. A file read and written again holds
// the same poses, columns and statistics, though not every comment line.
void write_dock_results(std::ostream &out, const dock_results &r);
dock_input read_dock_input(std::istream &in, const std::string &name = "<inp>");
void write_dock_input(std::ostream &out, const dock_input &in);
void read_dock_input(std::istream &in, dock_params &p, dock_inputs &inputs,
                     const std::string &name = "<inp>");
void write_dock_input(std::ostream &out, const dock_params &p, const dock_inputs &inputs);

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_DOCK_IO_H
