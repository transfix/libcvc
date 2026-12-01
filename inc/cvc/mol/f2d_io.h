/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D files (cvc/mol/f2d.h holds the data; T1 part 2): each app's own readers and writers
// for F2Dock's input and TexMol's points, as molecule.h's are for molecules.
//
//   cvc::mol::f2d_points pts = cvc::mol::read_f2d_points(app, "receptor.xyz");
//   cvc::mol::f2d_molecule f = cvc::mol::make_f2d(m, pts, {});
//   cvc::mol::write_f2d(app, f, "receptor.f2d");
//   cvc::mol::write_molecule(app, f.atoms, "receptor_f2d.pqr"); // the records as a PQR
//
// The built-in formats:
//   .f2d   F2Dock's input as TexMol's F2DGenerator wrote it: PDB-like, but the record name takes
//          seven columns, so each field sits a column right of PDB's. An atom's line is
//          "ATOM   %5d %s %3s  %4d    %8.3f%8.3f%8.3f % 6.4f%7.4f %c": its serial (mod 100000,
//          counting from 1), its name PDB style (" CA ", "HH22"), its residue as TexMol's residue
//          table gave it back (the twenty amino acids, the nucleotides "  A" .. "  U", anything
//          else XXX), no chain, its residue number, x y z, charge and radius (as floats) and I or
//          E. A skin atom's is "HETATM %5d  O   HOH  %4d    %8.3f%8.3f%8.3f  0.0000 %5.4f E".
//          The reader takes those lines back by their fields (the coordinates by their columns),
//          a HETATM record E as skin; a residue written XXX reads back as XXX;
//   .xyz   TexMol's points (SkinGenerator's, which F2DGenerator read): a count, then a point a
//          line, I or E, x, y, z and a charge, which is not read. The reader skips a point whose
//          kind is neither, as F2DGenerator did; the writer writes "I x y z 0.0" (%.3f).
// The data system decodes and encodes the same (cvc/ariadne/data.h: as f2d, by .f2d, and as
// f2d_points).
//
// Everything here holds no state of its own: no statics, no globals.

#ifndef CVC_MOL_F2D_IO_H
#define CVC_MOL_F2D_IO_H

#include <cvc/core/file_handler_registry.h>
#include <cvc/mol/f2d.h>
#include <iosfwd>
#include <string>
#include <vector>

namespace cvc {
class app;

namespace mol {

// One format's reader and writer of F2D records, as molecule_file_io is a molecule's. Errors are
// molecule_file_error.
struct f2d_file_io {
  virtual ~f2d_file_io() = default;
  virtual const std::string &id() const = 0;
  virtual const std::vector<std::string> &extensions() const = 0;
  virtual bool can_read() const = 0;
  virtual bool can_write() const { return false; }
  virtual f2d_molecule read(app &ctx, const std::string &filename) const; // throws "can't read"
  virtual void write(app &ctx, const f2d_molecule &f, const std::string &filename) const;
};

// The same for points.
struct f2d_points_file_io {
  virtual ~f2d_points_file_io() = default;
  virtual const std::string &id() const = 0;
  virtual const std::vector<std::string> &extensions() const = 0;
  virtual bool can_read() const = 0;
  virtual bool can_write() const { return false; }
  virtual f2d_points read(app &ctx, const std::string &filename) const;
  virtual void write(app &ctx, const f2d_points &p, const std::string &filename) const;
};

// The app's formats, the built-in ones registered the first time an app asks. Safe from any
// thread.
file_handler_registry<f2d_file_io> &f2d_handlers(app &ctx);
file_handler_registry<f2d_points_file_io> &f2d_points_handlers(app &ctx);

// Read or write with the first of the app's handlers for the file's extension that can. Throws
// molecule_file_error when none can, the file can't be opened or written, or a line can't be read.
f2d_molecule read_f2d(app &ctx, const std::string &filename);
void write_f2d(app &ctx, const f2d_molecule &f, const std::string &filename);
f2d_points read_f2d_points(app &ctx, const std::string &filename);
void write_f2d_points(app &ctx, const f2d_points &p, const std::string &filename);

// The built-in formats on streams, for the handlers and the data system's codecs; `name` is what
// an error message calls the stream. write_f2d throws std::invalid_argument when f's kinds don't
// match its atoms.
f2d_molecule read_f2d(std::istream &in, const std::string &name = "<f2d>");
void write_f2d(std::ostream &out, const f2d_molecule &f);
f2d_points read_f2d_points(std::istream &in, const std::string &name = "<points>");
void write_f2d_points(std::ostream &out, const f2d_points &p);

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_F2D_IO_H
