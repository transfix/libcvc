/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol's CIF reader: the syntax of CIF 1.1 (the Crystallographic Information File), which
// PDBx/mmCIF files are written in, read as it streams, so that a file of millions of atoms is never
// held whole. read_mmcif (molecule.h) is built on it.
//
//   struct atoms : cvc::mol::cif_handler {
//     void loop(const std::vector<std::string> &tags) override { ... }      // "_atom_site.id", ...
//     void row(const std::vector<cvc::mol::cif_value> &values) override { ... } // one per tag
//   } h;
//   cvc::mol::parse_cif(in, h, "1abc.cif");
//
//   // or, for a small file, each category of its first data block as a table:
//   for (const cvc::mol::cif_table &t : cvc::mol::read_cif_tables(in, "1abc.cif"))
//     use(t.category, t.items, t.rows);
//
// What it reads:
//   - data blocks: data_NAME, each item after it the block's until the next;
//   - items: a tag (_category.item) and its value; loops: loop_, its tags, then their values, a
//     row's values one per tag, in order, over as many lines as they take;
//   - values: unquoted, up to whitespace; quoted with ' or ", up to the same quote followed by
//     whitespace or the line's end (so 'O5'' reads O5', and "it's" it's); and text fields, from a
//     line beginning with ; to the next line beginning with ;, their lines joined by '\n' (the
//     first line's text after the ;, when there is any, is the value's first line);
//   - comments: # where a value could begin, to the line's end (a # inside a value is the value's);
//   - the null values: ? (unknown) and . (inapplicable), unquoted; quoted they are text;
//   - save frames (save_NAME ... save_): their items, as any other item; global_ and stop_, which
//     CIF reserves and doesn't use, are skipped;
//   - LF and CRLF line ends.
// Tags are case-insensitive in CIF: the reader gives them in lower case. So are the reserved words
// (data_, loop_, save_, global_, stop_).
//
// What it refuses, with cif_error naming the file and line: a quoted value or text field that isn't
// closed, a value with no tag, a tag with no value, a loop with no tags, a loop whose values don't
// fill its last row, and anything but comments before the first data_.
//
// It holds no state of its own: no statics, no globals.

#ifndef CVC_MOL_CIF_H
#define CVC_MOL_CIF_H

#include <cstddef>
#include <cvc/mol/molecule.h> // molecule_file_error
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
namespace mol {

// A CIF file that can't be read. A molecule_file_error, so read_molecule's callers catch it too.
class cif_error : public molecule_file_error {
public:
  explicit cif_error(const std::string &what) : molecule_file_error(what) {}
};

// One value: its text, and whether it was quoted ('...', "..." or a text field), which tells the
// null values ? and . from the text "?" and ".".
struct cif_value {
  std::string text;
  bool quoted = false;
  std::size_t line = 0; // the line it begins on, counting from 1

  bool unknown() const { return !quoted && text == "?"; }
  bool inapplicable() const { return !quoted && text == "."; }
  bool null() const { return unknown() || inapplicable(); }
};

// What parse_cif calls as it reads, in the file's order. Each does nothing unless overridden.
class cif_handler {
public:
  virtual ~cif_handler() = default;
  // A data block begins: data_NAME's NAME, as written. Return false to stop reading there.
  virtual bool block(const std::string &name);
  // A tag and its value, outside a loop. The tag in lower case, with its _: "_entry.id".
  virtual void item(const std::string &tag, const cif_value &value);
  // A loop's tags, in lower case, before its first row.
  virtual void loop(const std::vector<std::string> &tags);
  // One row of the loop: a value for each of its tags, in their order.
  virtual void row(const std::vector<cif_value> &values);
  // The loop has ended: the next item, loop or data block begins, or the file ends.
  virtual void end_loop();
};

// Read `in` as CIF, calling `h` for each block, item, loop and row. `name` is what an error calls
// the file. Throws cif_error.
void parse_cif(std::istream &in, cif_handler &h, const std::string &name = "<cif>");

// One category of a data block: a loop's, or the items of one category outside a loop, as a table
// of one row.
struct cif_table {
  std::string category;                     // lower case, without the _: "atom_site"
  std::vector<std::string> items;           // lower case: "id", "type_symbol", "cartn_x"
  std::vector<std::vector<cif_value>> rows; // a value for each item, in their order

  // The column of `item` (lower case), or -1 when the table hasn't it.
  int column(std::string_view item) const;
};

// Each category of the first data block of `in`, in the file's order: a loop's table, or the items
// of one category outside a loop as a table of one row (consecutive items of a category make one
// table). A tag without a '.' (CIF's core dictionary writes _cell_length_a) is a category of its
// own with the item "". For small files and tests: read_mmcif streams its atoms instead. Throws
// cif_error.
std::vector<cif_table> read_cif_tables(std::istream &in, const std::string &name = "<cif>");

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_CIF_H
