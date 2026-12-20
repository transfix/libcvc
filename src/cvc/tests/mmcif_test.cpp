/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol's mmCIF reader (cvc/mol/cif.h, read_mmcif in cvc/mol/molecule.h):
//   - the CIF syntax: data blocks, items, loops over many lines, quoted values (a quote inside one,
//     an empty one), text fields, comments, the null values ? and . (and the quoted "?" and "."),
//     case-insensitive tags and reserved words, save frames, CRLF and tabs, the first data block
//     only; and each malformed file's error, naming its line;
//   - read_mmcif on a small file the same as read_pdb on the same molecule in PDB columns (atoms,
//     HETATM, alternate locations, models, the helix, sheet and turn, the id and the title), under
//     every filter;
//   - the author's names and numbers, else the label's; label_asym_id; hetero atoms without
//     group_PDB; one model reading as none; an atom given as items outside a loop;
//   - chains longer than one character: their whole names (the secondary structures' too), every
//     chain kept apart past the 90 characters a PDB file's chain column has; write_pdb's stand-ins
//     for them while they last, and its refusal past that; write_pqr's whole names;
//   - the A/B: PDB entries 1GRL (chain A), 1BNA, 1EJG and 3PTB in both formats, read the same by
//     both readers (src/cvc/tests/data/mmcif); and 9DYZ, which the archive has only as mmCIF;
//   - read_molecule by extension (.cif, .mmcif) through the app's handlers.

#include "temp_path.h"

#include <algorithm>
#include <cvc/core/app.h>
#include <cvc/mol/cif.h>
#include <cvc/mol/groups.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/torsions.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <sstream>
#include <string>

namespace mol = cvc::mol;
namespace fs = std::filesystem;

namespace {

const std::string kData = std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/mmcif/";

std::vector<mol::cif_table> tables(const std::string &text) {
  std::istringstream in(text);
  return mol::read_cif_tables(in, "test.cif");
}

// The message of the molecule_file_error `f` throws, or "" when it throws none.
template <class F> std::string error_of(F f) {
  try {
    f();
  } catch (const mol::molecule_file_error &e) {
    return e.what();
  }
  return "";
}

std::string cif_error(const std::string &text) {
  return error_of([&] { tables(text); });
}

// Every event a parse gives, one line each, for the order and the values.
struct recorder : mol::cif_handler {
  std::vector<std::string> events;
  bool stop_at_second = false;
  int blocks = 0;
  bool block(const std::string &name) override {
    events.push_back("block " + name);
    return !(stop_at_second && ++blocks == 2);
  }
  void item(const std::string &tag, const mol::cif_value &v) override {
    events.push_back("item " + tag + " = " + v.text + (v.quoted ? " (quoted)" : ""));
  }
  void loop(const std::vector<std::string> &tags) override {
    std::string s = "loop";
    for (const std::string &t : tags)
      s += " " + t;
    events.push_back(s);
  }
  void row(const std::vector<mol::cif_value> &values) override {
    std::string s = "row";
    for (const mol::cif_value &v : values)
      s += " [" + v.text + "]";
    events.push_back(s);
  }
  void end_loop() override { events.push_back("end"); }
};

std::vector<std::string> events(const std::string &text, bool stop_at_second = false) {
  std::istringstream in(text);
  recorder r;
  r.stop_at_second = stop_at_second;
  mol::parse_cif(in, r, "test.cif");
  return r.events;
}

} // namespace

// ---- the CIF syntax ----

TEST(CifSyntax, ItemsAndLoopsByCategory) {
  const auto t = tables("data_1ABC\n"
                        "_entry.id 1ABC\n"
                        "_cell.length_a 10.5\n"
                        "_cell.length_b 11\n"
                        "loop_\n"
                        "_atom_type.symbol\n"
                        "_atom_type.radius\n"
                        "C 1.7 N 1.55\n"
                        "O\n"
                        "1.52\n");
  ASSERT_EQ(t.size(), 3u);
  EXPECT_EQ(t[0].category, "entry");
  ASSERT_EQ(t[0].rows.size(), 1u);
  EXPECT_EQ(t[0].rows[0][0].text, "1ABC");
  EXPECT_EQ(t[1].category, "cell"); // consecutive items of a category make one table
  EXPECT_EQ(t[1].items, (std::vector<std::string>{"length_a", "length_b"}));
  EXPECT_EQ(t[1].rows.at(0).at(1).text, "11");
  EXPECT_EQ(t[2].category, "atom_type");
  ASSERT_EQ(t[2].rows.size(), 3u); // a row's values over as many lines as they take
  EXPECT_EQ(t[2].rows[2][0].text, "O");
  EXPECT_EQ(t[2].rows[2][1].text, "1.52");
  EXPECT_EQ(t[2].rows[2][1].line, 10u);
  EXPECT_EQ(t[2].column("radius"), 1);
  EXPECT_EQ(t[2].column("color"), -1);
}

TEST(CifSyntax, TagsAndReservedWordsIgnoreCase) {
  const auto t = tables("DATA_x\n_Atom_Site.Cartn_X 1\nLoop_\n_A.B\n2\n");
  ASSERT_EQ(t.size(), 2u);
  EXPECT_EQ(t[0].category, "atom_site");
  EXPECT_EQ(t[0].items[0], "cartn_x");
  EXPECT_EQ(t[1].category, "a");
  EXPECT_EQ(t[1].rows.at(0).at(0).text, "2");
}

TEST(CifSyntax, QuotedValues) {
  const auto t = tables("data_q\n"
                        "loop_\n_a.v\n"
                        "'O5''\n"       // the quote ends only before whitespace
                        "\"it's\"\n"    // the other quote inside
                        "'two words'\n" // spaces inside
                        "O5'\n"         // unquoted, a quote inside
                        "''\n"          // empty
                        "'a'b'\n"       // a quote then a letter is inside
                        "\"#not a comment\"\n"
                        "\t'tab'\t\n");
  ASSERT_EQ(t.size(), 1u);
  std::vector<std::string> got;
  for (const auto &r : t[0].rows)
    got.push_back(r[0].text);
  EXPECT_EQ(got, (std::vector<std::string>{"O5'", "it's", "two words", "O5'", "", "a'b",
                                           "#not a comment", "tab"}));
  EXPECT_TRUE(t[0].rows[0][0].quoted);
  EXPECT_FALSE(t[0].rows[3][0].quoted);
  EXPECT_TRUE(t[0].rows[4][0].quoted);
}

TEST(CifSyntax, NullValuesUnquotedOnly) {
  const auto t = tables("data_n\nloop_\n_a.v\n? . '?' \".\" ?x .5\n");
  ASSERT_EQ(t.at(0).rows.size(), 6u);
  const auto &r = t[0].rows;
  EXPECT_TRUE(r[0][0].unknown());
  EXPECT_TRUE(r[0][0].null());
  EXPECT_TRUE(r[1][0].inapplicable());
  EXPECT_FALSE(r[2][0].null()); // the text "?"
  EXPECT_EQ(r[2][0].text, "?");
  EXPECT_FALSE(r[3][0].null());
  EXPECT_FALSE(r[4][0].null());
  EXPECT_FALSE(r[5][0].null());
}

TEST(CifSyntax, Comments) {
  const auto t = tables("# a file\n"
                        "data_c # after the block\n"
                        "_a.x 1 # after a value\n"
                        "_a.y a#b\n" // inside a value: the value's
                        "#_a.z 3\n"  // a whole line
                        "_a.w 'x' #\n");
  ASSERT_EQ(t.size(), 1u);
  EXPECT_EQ(t[0].items, (std::vector<std::string>{"x", "y", "w"}));
  EXPECT_EQ(t[0].rows[0][1].text, "a#b");
}

TEST(CifSyntax, TextFields) {
  const auto t = tables("data_t\n"
                        "_a.empty_first\n"
                        ";\n"
                        "line one\n"
                        "  line two; not the end\n"
                        ";\n"
                        "_a.text_first\n"
                        ";first line\n"
                        "second\n"
                        "; _a.after 3\n" // what follows the closing ; is read on
                        "_a.one\n"
                        ";only\n"
                        ";\n"
                        "_a.blank\n"
                        ";\n"
                        ";\n");
  ASSERT_EQ(t.size(), 1u);
  const auto &r = t[0].rows.at(0);
  EXPECT_EQ(t[0].items,
            (std::vector<std::string>{"empty_first", "text_first", "after", "one", "blank"}));
  EXPECT_EQ(r[0].text, "line one\n  line two; not the end");
  EXPECT_TRUE(r[0].quoted);
  EXPECT_EQ(r[0].line, 3u);
  EXPECT_EQ(r[1].text, "first line\nsecond");
  EXPECT_EQ(r[2].text, "3");
  EXPECT_EQ(r[3].text, "only");
  EXPECT_EQ(r[4].text, "");
  EXPECT_FALSE(r[4].null());
}

TEST(CifSyntax, TextFieldsInALoop) {
  const auto t = tables("data_t\nloop_\n_a.id\n_a.text\n1\n;one\ntwo\n;\n2 'three'\n");
  ASSERT_EQ(t.at(0).rows.size(), 2u);
  EXPECT_EQ(t[0].rows[0][1].text, "one\ntwo");
  EXPECT_EQ(t[0].rows[1][0].text, "2");
}

TEST(CifSyntax, CrlfLines) {
  const auto t =
      tables("data_w\r\n_a.x 'q'\r\n_a.t\r\n;one\r\ntwo\r\n;\r\nloop_\r\n_b.v\r\n1 2\r\n");
  ASSERT_EQ(t.size(), 2u);
  EXPECT_EQ(t[0].rows[0][0].text, "q");
  EXPECT_EQ(t[0].rows[0][1].text, "one\ntwo");
  ASSERT_EQ(t[1].rows.size(), 2u);
  EXPECT_EQ(t[1].rows[1][0].text, "2");
}

TEST(CifSyntax, TheFirstBlockOnly) {
  const auto t = tables("data_one\n_a.x 1\ndata_two\n_a.x 2\n");
  ASSERT_EQ(t.size(), 1u);
  EXPECT_EQ(t[0].rows[0][0].text, "1");
  // The handler is told of the second, and stops there when it says so.
  EXPECT_EQ(events("data_one\n_a.x 1\ndata_two\n_a.x 2\n", true),
            (std::vector<std::string>{"block one", "item _a.x = 1", "block two"}));
  EXPECT_EQ(events("data_one\ndata_two\n_a.x 2\n").back(), "item _a.x = 2");
}

TEST(CifSyntax, TheEventsInOrder) {
  EXPECT_EQ(events("data_e\n_a.x 'v'\nloop_\n_b.p\n_b.q\n1 2 3 4\n_c.y 5\nloop_\n_d.z\n"),
            (std::vector<std::string>{"block e", "item _a.x = v (quoted)", "loop _b.p _b.q",
                                      "row [1] [2]", "row [3] [4]", "end", "item _c.y = 5",
                                      "loop _d.z", "end"})); // a loop with no rows
}

TEST(CifSyntax, SaveFramesAndReservedWordsSkipped) {
  const auto t = tables("data_s\nsave_frame\n_a.x 1\nsave_\nglobal_\n_a.y 2\nstop_\n");
  ASSERT_EQ(t.size(), 1u);
  EXPECT_EQ(t[0].items, (std::vector<std::string>{"x", "y"}));
}

TEST(CifSyntax, TagsWithoutACategoryAndRepeatedItems) {
  const auto t = tables("data_d\n_cell_length_a 5\n_cell_length_b 6\n_a.x 1\n_a.x 2\n");
  ASSERT_EQ(t.size(), 4u);
  EXPECT_EQ(t[0].category, "cell_length_a");
  EXPECT_EQ(t[0].items, (std::vector<std::string>{""}));
  EXPECT_EQ(t[1].category, "cell_length_b");
  EXPECT_EQ(t[2].rows[0][0].text, "1"); // an item given again begins another table
  EXPECT_EQ(t[3].rows[0][0].text, "2");
}

TEST(CifSyntax, EmptyAndCommentOnlyFiles) {
  EXPECT_TRUE(tables("").empty());
  EXPECT_TRUE(tables("# nothing\n\n   \n").empty());
  EXPECT_TRUE(tables("data_empty\n").empty());
}

TEST(CifSyntax, ErrorsNameTheLine) {
  const auto has = [](const std::string &e, const std::string &what) {
    return e.find(what) != std::string::npos;
  };
  std::string e = cif_error("data_x\n_a.x 'open\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "no closing '")) << e;
  e = cif_error("data_x\n_a.x \"open'\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "no closing \"")) << e;
  e = cif_error("data_x\n_a.x\n;never\nclosed\n");
  EXPECT_TRUE(has(e, "test.cif:3") && has(e, "text field")) << e;
  e = cif_error("data_x\n_a.x 1 2\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "'2' has no tag")) << e;
  e = cif_error("data_x\n_a.x\n_a.y 1\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "_a.x has no value")) << e;
  e = cif_error("data_x\n_a.x 1\n_a.y\n");
  EXPECT_TRUE(has(e, "test.cif:3") && has(e, "_a.y has no value")) << e;
  e = cif_error("data_x\n_a.x\nloop_\n_b.y 1\n");
  EXPECT_TRUE(has(e, "_a.x has no value")) << e;
  e = cif_error("data_x\nloop_\n1 2\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "no tags")) << e;
  e = cif_error("data_x\nloop_\nloop_\n_a.x 1\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "no tags")) << e;
  e = cif_error("data_x\nloop_\n_a.x\n_a.y\n1 2\n3\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "2 tags") && has(e, "1 into a row")) << e;
  e = cif_error("_a.x 1\ndata_x\n");
  EXPECT_TRUE(has(e, "test.cif:1") && has(e, "before any data_")) << e;
  e = cif_error("# fine\nloop_\n");
  EXPECT_TRUE(has(e, "test.cif:2") && has(e, "before any data_")) << e;
  e = cif_error("value\n");
  EXPECT_TRUE(has(e, "before any data_")) << e;
  // A CIF error is a molecule_file_error, so read_molecule's callers catch it.
  std::istringstream in("data_x\n_a.x 'open\n");
  EXPECT_THROW(mol::read_mmcif(in), mol::cif_error);
}

// ---- read_mmcif ----

namespace {

// A small molecule in PDB columns (as molecule_test's) and the same in mmCIF: two models, the
// helix, sheet and turn, an alternate location, a hydrogen, a heme iron and a water.
const char *const kPdb =
    "HEADER    TEST PROTEIN                            20-NOV-26   9ZZZ              \n"
    "TITLE     A TEST MOLECULE                                                       \n"
    "TITLE    2 WITH TWO TITLE LINES                                                 \n"
    "HELIX    1   1 ALA A    1  GLY A    2  1                                   2    \n"
    "SHEET    1   S 2 SER B  10  SER B  11  0                                        \n"
    "SHEET    2   S 2 ALA A  20A ALA A  21 -1                                        \n"
    "TURN     1 T1  ALA A   3  ALA A   3                                             \n"
    "MODEL        1                                                                  \n"
    "ATOM      1  N   ALA A   1      11.104   6.134  -6.504  1.00  0.00           N  \n"
    "ATOM      2  CA  ALA A   1      11.639   6.071  -5.147  1.00  0.00           C  \n"
    "ATOM      3  CA AGLY A   2      12.000   7.000  -4.000  0.60 10.00           C  \n"
    "ATOM      4  CA BGLY A   2      12.100   7.100  -4.100  0.40 10.00           C  \n"
    "ATOM      5  H   GLY A   2      12.500   7.500  -3.500  1.00  0.00           H  \n"
    "ATOM      6  CA  SER B  10      20.000  20.000  20.000  1.00  0.00              \n"
    "ATOM      7  CA  ALA A  20A     21.000  21.000  21.000  1.00  0.00           C  \n"
    "HETATM    8 FE   HEM A 100      15.000  15.000  15.000  1.00  0.00          FE  \n"
    "HETATM    9  O   HOH A 201      30.000  30.000  30.000  1.00  0.00           O  \n"
    "ENDMDL                                                                          \n"
    "MODEL        2                                                                  \n"
    "ATOM     10  N   ALA A   1      11.204   6.234  -6.604  1.00  0.00           N  \n"
    "ENDMDL                                                                          \n"
    "END                                                                             \n";

const char *const kCif =
    "data_9ZZZ\n"
    "#\n"
    "_entry.id   9ZZZ\n"
    "#\n"
    "_struct.title\n"
    ";A TEST MOLECULE\n"
    "WITH TWO TITLE LINES\n"
    ";\n"
    "#\n"
    "loop_\n"
    "_struct_conf.conf_type_id\n"
    "_struct_conf.id\n"
    "_struct_conf.pdbx_PDB_helix_id\n"
    "_struct_conf.beg_auth_asym_id\n"
    "_struct_conf.beg_auth_seq_id\n"
    "_struct_conf.pdbx_beg_PDB_ins_code\n"
    "_struct_conf.end_auth_asym_id\n"
    "_struct_conf.end_auth_seq_id\n"
    "_struct_conf.pdbx_end_PDB_ins_code\n"
    "_struct_conf.pdbx_PDB_helix_class\n"
    "HELX_P HELX_P1 1  A 1 ? A 2 ? 1\n"
    "TURN_P TURN_P1 T1 A 3 ? A 3 ? ?\n"
    "STRN   STRN1   ?  A 9 ? A 9 ? ?\n" // a strand here is not read
    "#\n"
    "loop_\n"
    "_struct_sheet_range.sheet_id\n"
    "_struct_sheet_range.id\n"
    "_struct_sheet_range.beg_auth_asym_id\n"
    "_struct_sheet_range.beg_auth_seq_id\n"
    "_struct_sheet_range.pdbx_beg_PDB_ins_code\n"
    "_struct_sheet_range.end_auth_asym_id\n"
    "_struct_sheet_range.end_auth_seq_id\n"
    "_struct_sheet_range.pdbx_end_PDB_ins_code\n"
    "S 1 B 10 ? B 11 ?\n"
    "S 2 A 20 A A 21 ?\n"
    "#\n"
    "_struct_sheet_order.sheet_id     S\n"
    "_struct_sheet_order.range_id_1   1\n"
    "_struct_sheet_order.range_id_2   2\n"
    "_struct_sheet_order.sense        anti-parallel\n"
    "#\n"
    "loop_\n"
    "_atom_site.group_PDB\n"
    "_atom_site.id\n"
    "_atom_site.type_symbol\n"
    "_atom_site.label_atom_id\n"
    "_atom_site.label_alt_id\n"
    "_atom_site.label_comp_id\n"
    "_atom_site.label_asym_id\n"
    "_atom_site.label_entity_id\n"
    "_atom_site.label_seq_id\n"
    "_atom_site.pdbx_PDB_ins_code\n"
    "_atom_site.Cartn_x\n"
    "_atom_site.Cartn_y\n"
    "_atom_site.Cartn_z\n"
    "_atom_site.occupancy\n"
    "_atom_site.B_iso_or_equiv\n"
    "_atom_site.pdbx_formal_charge\n"
    "_atom_site.auth_seq_id\n"
    "_atom_site.auth_comp_id\n"
    "_atom_site.auth_asym_id\n"
    "_atom_site.auth_atom_id\n"
    "_atom_site.pdbx_PDB_model_num\n"
    "ATOM   1  N  N  . ALA A 1 1  ? 11.104 6.134  -6.504 1.00 0.00  ? 1   ALA A N  1\n"
    "ATOM   2  C  CA . ALA A 1 1  ? 11.639 6.071  -5.147 1.00 0.00  ? 1   ALA A CA 1\n"
    "ATOM   3  C  CA A GLY A 1 2  ? 12.000 7.000  -4.000 0.60 10.00 ? 2   GLY A CA 1\n"
    "ATOM   4  C  CA B GLY A 1 2  ? 12.100 7.100  -4.100 0.40 10.00 ? 2   GLY A CA 1\n"
    "ATOM   5  H  H  . GLY A 1 2  ? 12.500 7.500  -3.500 1.00 0.00  ? 2   GLY A H  1\n"
    "ATOM   6  ?  CA . SER B 1 10 ? 20.000 20.000 20.000 1.00 0.00  ? 10  SER B CA 1\n"
    "ATOM   7  C  CA . ALA A 1 20 A 21.000 21.000 21.000 1.00 0.00  ? 20  ALA A CA 1\n"
    "HETATM 8  FE FE . HEM C 2 .  ? 15.000 15.000 15.000 1.00 0.00  ? 100 HEM A FE 1\n"
    "HETATM 9  O  O  . HOH D 3 .  ? 30.000 30.000 30.000 1.00 0.00  ? 201 HOH A O  1\n"
    "ATOM   10 N  N  . ALA A 1 1  ? 11.204 6.234  -6.604 1.00 0.00  ? 1   ALA A N  2\n"
    "#\n";

mol::molecule pdb(const std::string &text, const mol::molecule_read_params &p = {}) {
  std::istringstream in(text);
  return mol::read_pdb(in, p, "test.pdb");
}

mol::molecule cif(const std::string &text, const mol::molecule_read_params &p = {}) {
  std::istringstream in(text);
  return mol::read_mmcif(in, p, "test.cif");
}

// An entry of `chains` chains named C0, C1, ..., as a large entry's author chains run past one
// character: each one alanine's N, CA and C at residue 1, 10 Å from the chain before, and a sheet
// strand on chain C<strand_on>'s residue. data/mmcif/long_chains.cif is many_long_chains(120, 95).
std::string many_long_chains(int chains, int strand_on) {
  const std::string on = "C" + std::to_string(strand_on);
  std::string s = "data_LONG\n_entry.id LONG\n#\n"
                  "loop_\n_struct_sheet_range.sheet_id\n_struct_sheet_range.id\n"
                  "_struct_sheet_range.beg_auth_asym_id\n_struct_sheet_range.beg_auth_seq_id\n"
                  "_struct_sheet_range.end_auth_asym_id\n_struct_sheet_range.end_auth_seq_id\n"
                  "S 1 " +
                  on + " 1 " + on + " 1\n#\nloop_\n";
  for (const char *item :
       {"group_PDB", "id", "type_symbol", "label_atom_id", "label_comp_id", "label_asym_id",
        "label_seq_id", "Cartn_x", "Cartn_y", "Cartn_z", "auth_seq_id", "auth_asym_id"})
    s += std::string("_atom_site.") + item + "\n";
  const struct {
    const char *name, *element;
    double x, dy;
  } backbone[] = {{"N", "N", 0.0, 0.0}, {"CA", "C", 1.458, 0.0}, {"C", "C", 2.0, 1.42}};
  int serial = 0;
  char b[160];
  for (int c = 0; c < chains; ++c)
    for (const auto &a : backbone) {
      const std::string chain = "C" + std::to_string(c);
      std::snprintf(b, sizeof b, "ATOM %d %s %s ALA %s 1 %.3f %.3f 0.000 1 %s\n", ++serial,
                    a.element, a.name, chain.c_str(), a.x, 10.0 * c + a.dy, chain.c_str());
      s += b;
    }
  return s + "#\n";
}

mol::molecule read_file(const std::string &path, const mol::molecule_read_params &p = {}) {
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in) << path;
  const bool is_cif = path.size() > 4 && path.substr(path.size() - 4) == ".cif";
  return is_cif ? mol::read_mmcif(in, p, path) : mol::read_pdb(in, p, path);
}

// The two readers' molecules are the same: every atom's names, numbers, chain, place, occupancy,
// B-factor, element, model, radius and charge; the secondary structures; the id, title and models.
// Serials only rise in both: a PDB file's TER records take one, so they are labels, not the same.
void expect_same(const mol::molecule &a, const mol::molecule &b) {
  ASSERT_EQ(a.atoms.size(), b.atoms.size());
  for (std::size_t i = 0; i < a.atoms.size(); ++i) {
    const mol::atom &p = a.atoms[i], &q = b.atoms[i];
    SCOPED_TRACE("atom " + std::to_string(i) + " (" + p.name + " " + p.residue + " " +
                 std::to_string(p.residue_seq) + ")");
    if (i > 0) {
      EXPECT_GT(p.serial, a.atoms[i - 1].serial);
      EXPECT_GT(q.serial, b.atoms[i - 1].serial);
    }
    EXPECT_EQ(p.name, q.name);
    EXPECT_EQ(p.alt_loc, q.alt_loc);
    EXPECT_EQ(p.residue, q.residue);
    EXPECT_EQ(p.chain, q.chain);
    EXPECT_EQ(p.residue_seq, q.residue_seq);
    EXPECT_EQ(p.insertion, q.insertion);
    EXPECT_EQ(p.x, q.x);
    EXPECT_EQ(p.y, q.y);
    EXPECT_EQ(p.z, q.z);
    EXPECT_EQ(p.occupancy, q.occupancy);
    EXPECT_EQ(p.b_factor, q.b_factor);
    EXPECT_EQ(p.element, q.element);
    EXPECT_EQ(p.hetero, q.hetero);
    EXPECT_EQ(p.model, q.model);
    EXPECT_EQ(p.radius, q.radius);
    EXPECT_EQ(p.charge, q.charge);
    EXPECT_EQ(p.table_row, q.table_row);
  }
  EXPECT_EQ(a.id, b.id);
  EXPECT_EQ(a.title, b.title);
  EXPECT_EQ(a.models, b.models);
  ASSERT_EQ(a.structures.size(), b.structures.size());
  for (std::size_t i = 0; i < a.structures.size(); ++i) {
    const mol::secondary_structure &s = a.structures[i], &t = b.structures[i];
    SCOPED_TRACE("structure " + std::to_string(i) + " (" + s.id + ")");
    EXPECT_EQ(s.type, t.type);
    EXPECT_EQ(s.id, t.id);
    EXPECT_EQ(s.chain, t.chain);
    EXPECT_EQ(s.start_seq, t.start_seq);
    EXPECT_EQ(s.start_insertion, t.start_insertion);
    EXPECT_EQ(s.end_seq, t.end_seq);
    EXPECT_EQ(s.end_insertion, t.end_insertion);
    EXPECT_EQ(s.helix_class, t.helix_class);
    EXPECT_EQ(s.strand, t.strand);
    EXPECT_EQ(s.sense, t.sense);
  }
}

// read_pdb's and read_mmcif's molecules under each filter read_molecule takes.
std::vector<std::pair<std::string, mol::molecule_read_params>> every_filter() {
  std::vector<std::pair<std::string, mol::molecule_read_params>> out;
  out.emplace_back("defaults", mol::molecule_read_params());
  mol::molecule_read_params p;
  p.model = 0;
  out.emplace_back("every model", p);
  p = {};
  p.model = 2;
  out.emplace_back("model 2", p);
  p = {};
  p.hetero = false;
  out.emplace_back("no hetero", p);
  p = {};
  p.water = false;
  out.emplace_back("no water", p);
  p = {};
  p.hydrogens = false;
  out.emplace_back("no hydrogens", p);
  p = {};
  p.alt_locs = false;
  out.emplace_back("one location", p);
  p = {};
  p.radii = mol::radius_kind::solvent_enlarged;
  p.unknown_radius = 1.25;
  out.emplace_back("solvent radii", p);
  return out;
}

const mol::secondary_structure *find_structure(const mol::molecule &m, const std::string &id) {
  for (const mol::secondary_structure &s : m.structures)
    if (s.id == id)
      return &s;
  return nullptr;
}

} // namespace

TEST(MolMmcif, ReadsAsReadPdbReadsTheSameMolecule) {
  for (const auto &[what, p] : every_filter()) {
    SCOPED_TRACE(what);
    const mol::molecule c = cif(kCif, p);
    expect_same(pdb(kPdb, p), c);
    EXPECT_EQ(c.atoms.size() > 0, true);
  }
}

TEST(MolMmcif, ReadsTheRecords) {
  const mol::molecule m = cif(kCif);
  EXPECT_EQ(m.id, "9ZZZ");
  EXPECT_EQ(m.title, "A TEST MOLECULE WITH TWO TITLE LINES");
  EXPECT_EQ(m.models, 2);
  ASSERT_EQ(m.atoms.size(), 9u); // the first model
  const mol::atom &fe = m.atoms[7];
  EXPECT_TRUE(fe.hetero);
  EXPECT_EQ(fe.element, "FE");
  EXPECT_EQ(fe.chain, "A");           // the author's chain
  EXPECT_EQ(fe.label_chain, "C");     // the archive's
  EXPECT_EQ(fe.residue_seq, 100);     // the author's number (its label_seq_id is '.')
  EXPECT_EQ(fe.radius, 2.0);          // not in the table
  EXPECT_EQ(m.atoms[5].element, "C"); // type_symbol '?': from the name, as read_pdb
  EXPECT_EQ(m.atoms[2].alt_loc, 'A');
  EXPECT_EQ(m.atoms[2].occupancy, 0.6);
  EXPECT_EQ(m.atoms[6].insertion, 'A');
  ASSERT_EQ(m.structures.size(), 4u); // the helix, the sheet's strands, then the turn
  EXPECT_EQ(m.structures[0].type, mol::secondary_structure::kind::helix);
  EXPECT_EQ(m.structures[0].helix_class, 1);
  EXPECT_EQ(m.structures[1].type, mol::secondary_structure::kind::sheet);
  EXPECT_EQ(m.structures[2].sense, -1);
  EXPECT_EQ(m.structures[2].start_insertion, 'A');
  EXPECT_EQ(m.structures[3].type, mol::secondary_structure::kind::turn);
  EXPECT_EQ(m.structures[3].id, "T1");
  EXPECT_EQ(m.structures[3].chain, "A");
  EXPECT_EQ(m.structure_of(m.atoms[6]), 2);
}

TEST(MolMmcif, ModelsByTheirNumberInFileOrder) {
  // Models numbered 5 and 3, in that order: the first read is the one first in the file.
  const std::string text = "data_m\nloop_\n_atom_site.id\n_atom_site.label_atom_id\n"
                           "_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
                           "_atom_site.pdbx_PDB_model_num\n"
                           "1 CA 1 0 0 5\n2 CB 2 0 0 5\n3 CA 3 0 0 3\n";
  const mol::molecule first = cif(text);
  EXPECT_EQ(first.models, 2);
  ASSERT_EQ(first.atoms.size(), 2u);
  EXPECT_EQ(first.atoms[0].model, 1);
  mol::molecule_read_params p;
  p.model = 2;
  const mol::molecule second = cif(text, p);
  ASSERT_EQ(second.atoms.size(), 1u);
  EXPECT_EQ(second.atoms[0].x, 3.0);
  EXPECT_EQ(second.atoms[0].model, 2);
  p.model = 0;
  EXPECT_EQ(cif(text, p).atoms.size(), 3u);
  p.model = 3;
  EXPECT_TRUE(cif(text, p).empty());
  // One model, or none given, reads as a PDB file without MODEL records.
  const mol::molecule one = cif("data_o\nloop_\n_atom_site.label_atom_id\n_atom_site.Cartn_x\n"
                                "_atom_site.Cartn_y\n_atom_site.Cartn_z\nCA 1 2 3\nCB 4 5 6\n");
  EXPECT_EQ(one.models, 0);
  ASSERT_EQ(one.atoms.size(), 2u);
  EXPECT_EQ(one.atoms[1].model, 0);
  EXPECT_EQ(one.atoms[1].serial, 2); // no id: counted
  p.model = 2;
  EXPECT_TRUE(cif("data_o\nloop_\n_atom_site.label_atom_id\n_atom_site.Cartn_x\n"
                  "_atom_site.Cartn_y\n_atom_site.Cartn_z\nCA 1 2 3\n",
                  p)
                  .empty());
}

TEST(MolMmcif, LabelsWhereTheAuthorsAreMissing) {
  // No auth_ columns, no group_PDB: the label's names, and hetero for an atom of no polymer.
  const mol::molecule m = cif("data_l\nloop_\n_atom_site.label_atom_id\n_atom_site.label_comp_id\n"
                              "_atom_site.label_asym_id\n_atom_site.label_seq_id\n"
                              "_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
                              "CA ALA A 7 0 0 0\nZN ZN B . 1 1 1\n");
  ASSERT_EQ(m.atoms.size(), 2u);
  EXPECT_EQ(m.atoms[0].name, "CA");
  EXPECT_EQ(m.atoms[0].residue, "ALA");
  EXPECT_EQ(m.atoms[0].chain, "A");
  EXPECT_EQ(m.atoms[0].label_chain, "A");
  EXPECT_EQ(m.atoms[0].residue_seq, 7);
  EXPECT_FALSE(m.atoms[0].hetero);
  EXPECT_TRUE(m.atoms[1].hetero);
  EXPECT_EQ(m.atoms[1].residue_seq, 0);
  EXPECT_EQ(m.atoms[0].occupancy, 1.0);
  EXPECT_EQ(m.atoms[0].b_factor, 0.0);
  EXPECT_EQ(m.atoms[0].element, "C"); // from the name
  // Quoted values are values: an atom name with a prime, a residue number given as '?' is none.
  const mol::molecule q = cif("data_q\nloop_\n_atom_site.auth_atom_id\n_atom_site.auth_seq_id\n"
                              "_atom_site.type_symbol\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n"
                              "_atom_site.Cartn_z\n\"O5'\" ? O1- 1 2 3\n");
  ASSERT_EQ(q.atoms.size(), 1u);
  EXPECT_EQ(q.atoms[0].name, "O5'");
  EXPECT_EQ(q.atoms[0].residue_seq, 0);
  EXPECT_EQ(q.atoms[0].element, "O"); // a charge after the symbol is not read
}

TEST(MolMmcif, AnAtomGivenAsItems) {
  const mol::molecule m = cif("data_i\n_entry.id 1XYZ\n_atom_site.id 1\n_atom_site.type_symbol N\n"
                              "_atom_site.auth_atom_id N\n_atom_site.auth_comp_id GLY\n"
                              "_atom_site.auth_asym_id A\n_atom_site.auth_seq_id 1\n"
                              "_atom_site.Cartn_x 1.5\n_atom_site.Cartn_y 2.5\n"
                              "_atom_site.Cartn_z 3.5\n_struct.title 'One atom'\n");
  EXPECT_EQ(m.id, "1XYZ");
  EXPECT_EQ(m.title, "One atom");
  ASSERT_EQ(m.atoms.size(), 1u);
  EXPECT_EQ(m.atoms[0].z, 3.5);
  EXPECT_GE(m.atoms[0].table_row, 0); // GLY's N is in the table
}

TEST(MolMmcif, TheFirstDataBlockOnly) {
  const mol::molecule m = cif("data_ONE\nloop_\n_atom_site.label_atom_id\n_atom_site.Cartn_x\n"
                              "_atom_site.Cartn_y\n_atom_site.Cartn_z\nCA 1 2 3\n"
                              "data_TWO\nloop_\n_atom_site.label_atom_id\n_atom_site.Cartn_x\n"
                              "_atom_site.Cartn_y\n_atom_site.Cartn_z\nCB 4 5 6\n");
  EXPECT_EQ(m.id, "ONE"); // no _entry.id: the block's name
  ASSERT_EQ(m.atoms.size(), 1u);
  EXPECT_EQ(m.atoms[0].name, "CA");
}

TEST(MolMmcif, LongChainNamesAreWhole) {
  // Chains "AA", "AB" and "A": each keeps its whole name; the sheet's strand on AB names AB, and
  // one on a chain with no atoms keeps its name too.
  const std::string text =
      "data_c\nloop_\n_struct_sheet_range.sheet_id\n_struct_sheet_range.id\n"
      "_struct_sheet_range.beg_auth_asym_id\n_struct_sheet_range.beg_auth_seq_id\n"
      "_struct_sheet_range.end_auth_asym_id\n_struct_sheet_range.end_auth_seq_id\n"
      "S 1 AB 1 AB 2\nS 2 ZZZ 5 ZZZ 6\n"
      "loop_\n_atom_site.auth_atom_id\n_atom_site.auth_asym_id\n_atom_site.label_asym_id\n"
      "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
      "CA AA A 1 0 0 0\nCA AB B 1 1 0 0\nCA A C 1 2 0 0\nCB AA A 1 3 0 0\n";
  const mol::molecule m = cif(text);
  ASSERT_EQ(m.atoms.size(), 4u);
  EXPECT_EQ(m.atoms[0].chain, "AA");
  EXPECT_EQ(m.atoms[1].chain, "AB");
  EXPECT_EQ(m.atoms[2].chain, "A");
  EXPECT_EQ(m.atoms[3].chain, "AA");
  EXPECT_EQ(m.atoms[1].label_chain, "B");
  ASSERT_EQ(m.structures.size(), 2u);
  EXPECT_EQ(m.structures[0].chain, "AB");
  EXPECT_EQ(m.structures[1].chain, "ZZZ");
  EXPECT_EQ(m.structure_of(m.atoms[1]), 0);
  EXPECT_EQ(m.structure_of(m.atoms[0]), -1);
  EXPECT_EQ(m.structure_of(m.atoms[2]), -1); // A is not AB
  // Alternate locations are told apart by the whole chain name.
  mol::molecule_read_params p;
  p.alt_locs = false;
  const mol::molecule alt =
      cif("data_a\nloop_\n_atom_site.auth_atom_id\n_atom_site.label_alt_id\n"
          "_atom_site.auth_asym_id\n_atom_site.auth_seq_id\n_atom_site.Cartn_x\n"
          "_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
          "CA A AA 1 0 0 0\nCA B AA 1 1 0 0\nCA B AB 1 2 0 0\n",
          p);
  ASSERT_EQ(alt.atoms.size(), 2u);
  EXPECT_EQ(alt.atoms[1].chain, "AB");
}

TEST(MolMmcif, PastNinetyLongChainsEachKeepsItsOwn) {
  // 120 chains C0 .. C119, more than a PDB file's chain column has characters for: every one keeps
  // its name, and the group tree, torsions and structure_of keep each apart.
  const mol::molecule m = cif(many_long_chains(120, 95));
  ASSERT_EQ(m.atoms.size(), 360u);
  std::set<std::string> seen;
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    EXPECT_EQ(m.atoms[i].chain, "C" + std::to_string(i / 3)) << i;
    seen.insert(m.atoms[i].chain);
  }
  EXPECT_EQ(seen.size(), 120u);
  ASSERT_EQ(m.structures.size(), 1u);
  EXPECT_EQ(m.structures[0].chain, "C95");
  for (std::size_t i = 0; i < m.atoms.size(); ++i)
    EXPECT_EQ(m.structure_of(m.atoms[i]), m.atoms[i].chain == "C95" ? 0 : -1) << i;

  const mol::group_tree t = mol::build_group_tree(m);
  std::size_t chains = 0;
  for (const mol::group &g : t.groups)
    chains += g.type == mol::group::kind::chain ? 1 : 0;
  EXPECT_EQ(chains, 120u);
  const std::string tree = mol::describe(t);
  EXPECT_NE(tree.find("chain C95 protein 1"), std::string::npos) << tree;
  EXPECT_NE(tree.find("residue C119 1 _ 3"), std::string::npos) << tree;

  const std::vector<mol::residue_torsions> ts = mol::torsions(m);
  ASSERT_EQ(ts.size(), 120u); // a residue a chain, none joined to another chain's
  EXPECT_EQ(ts[95].chain, "C95");
  EXPECT_EQ(mol::chain_label(ts[95].chain), "C95");
  EXPECT_EQ(mol::chain_label(""), "_");
}

TEST(MolMmcif, TheLongChainsFixtureIsTheGenerators) {
  // The other suites' 120 chains (molecule_view_test, molecule_intrinsics_test, cvcgl_molecule,
  // test_pycvc_mol.py) read the file. Its lines, not their ends: a Windows checkout gives it CRLF.
  std::ifstream in(kData + "long_chains.cif", std::ios::binary);
  ASSERT_TRUE(in);
  std::ostringstream text;
  text << in.rdbuf();
  std::string lines = text.str();
  lines.erase(std::remove(lines.begin(), lines.end(), '\r'), lines.end());
  EXPECT_EQ(lines, many_long_chains(120, 95));
}

TEST(MolMmcif, ChainsOfOneFirstCharacterStayApart) {
  // Two chains whose names start alike, side by side, each a residue 1: the groups, the torsions
  // and structure_of tell them apart by their whole names.
  mol::molecule m;
  const char *names[] = {"N", "CA", "C"};
  for (const char *chain : {"C0", "C90"})
    for (int k = 0; k < 3; ++k) {
      mol::atom a;
      a.name = names[k];
      a.element = k == 0 ? "N" : "C";
      a.residue = "ALA";
      a.chain = chain;
      a.residue_seq = 1;
      a.x = 1.4 * k + (chain[1] == '9' ? 3.8 : 0.0);
      m.atoms.push_back(a);
    }
  mol::secondary_structure h;
  h.chain = "C90";
  h.start_seq = h.end_seq = 1;
  m.structures.push_back(h);
  EXPECT_EQ(m.structure_of(m.atoms[0]), -1);
  EXPECT_EQ(m.structure_of(m.atoms[3]), 0);
  EXPECT_FALSE(h.contains("C", 1));
  EXPECT_TRUE(h.contains("C90", 1));

  const std::string tree = mol::describe(mol::build_group_tree(m));
  EXPECT_NE(tree.find("chain C0 protein 1"), std::string::npos) << tree;
  EXPECT_NE(tree.find("chain C90 protein 1"), std::string::npos) << tree;
  EXPECT_NE(tree.find("residue C0 1 _ 3"), std::string::npos) << tree;
  EXPECT_NE(tree.find("residue C90 1 _ 3"), std::string::npos) << tree;

  const std::vector<mol::residue_torsions> t = mol::torsions(m);
  ASSERT_EQ(t.size(), 2u);
  EXPECT_EQ(t[0].chain, "C0");
  EXPECT_EQ(t[1].chain, "C90");
}

TEST(MolMmcif, WritePdbGivesLongChainsStandInsWhileTheyLast) {
  // 70 long chains and the one-character chain "A": each long one gets a character no other chain
  // uses, the strand's too, and the file reads back with 71 chains apart.
  mol::molecule m = cif(many_long_chains(70, 69));
  mol::atom a = m.atoms[0];
  a.chain = "A";
  a.residue_seq = 7;
  m.atoms.push_back(a);
  std::ostringstream out;
  mol::write_pdb(out, m);
  std::istringstream in(out.str());
  const mol::molecule back = mol::read_pdb(in);
  ASSERT_EQ(back.atoms.size(), m.atoms.size());
  std::map<std::string, std::string> stand_in; // whole name -> its character in the file
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    ASSERT_EQ(back.atoms[i].chain.size(), 1u) << i;
    const auto it = stand_in.emplace(m.atoms[i].chain, back.atoms[i].chain).first;
    EXPECT_EQ(it->second, back.atoms[i].chain) << i << ": one chain, one character";
  }
  std::set<std::string> characters;
  for (const auto &[name, c] : stand_in)
    characters.insert(c);
  EXPECT_EQ(stand_in.size(), 71u);
  EXPECT_EQ(characters.size(), 71u); // no two chains share one
  EXPECT_EQ(stand_in.at("A"), "A");
  EXPECT_EQ(stand_in.at("C0"), "B"); // A is taken
  EXPECT_EQ(stand_in.at("C25"), "a");
  ASSERT_EQ(back.structures.size(), 1u);
  EXPECT_EQ(back.structures[0].chain, stand_in.at("C69")); // the strand's chain, as its atoms'
}

TEST(MolMmcif, WritePdbRefusesMoreLongChainsThanStandIns) {
  // 120 long chains: past the 90 characters, stand-ins would make two chains one. write_pdb throws
  // before a line is written, and write_molecule leaves no file; a PQR keeps every whole name.
  const mol::molecule m = cif(many_long_chains(120, 95));
  std::ostringstream out;
  const std::string e = error_of([&] { mol::write_pdb(out, m); });
  EXPECT_NE(e.find("120 chains have names longer than a PDB file's one character (\"C0\" the "
                   "first), and only 90 characters are free"),
            std::string::npos)
      << e;
  EXPECT_TRUE(out.str().empty());

  cvc::app app;
  const fs::path d = cvc_test::process_temp_path("cvc_mmcif_test_long_chains");
  fs::create_directories(d);
  const std::string pdb = (d / "long.pdb").string(), pqr = (d / "long.pqr").string();
  EXPECT_NE(error_of([&] { mol::write_molecule(app, m, pdb); }).find("120 chains"),
            std::string::npos);
  EXPECT_FALSE(fs::exists(pdb));
  mol::write_molecule(app, m, pqr);
  const mol::molecule back = mol::read_molecule(app, pqr);
  ASSERT_EQ(back.atoms.size(), m.atoms.size());
  for (std::size_t i = 0; i < m.atoms.size(); ++i)
    EXPECT_EQ(back.atoms[i].chain, m.atoms[i].chain) << i;
  fs::remove_all(d);
}

TEST(MolMmcif, ErrorsNameTheLine) {
  const std::string head = "data_e\nloop_\n_atom_site.id\n_atom_site.label_atom_id\n"
                           "_atom_site.label_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n"
                           "_atom_site.Cartn_z\n";
  const auto err = [](const std::string &text) { return error_of([&] { cif(text); }); };
  std::string e = err(head + "1 CA 1 1.0 2.0 3.0\n2 CB 1 x 2.0 3.0\n");
  EXPECT_NE(e.find("test.cif:10: the atom's x 'x' is not a number"), std::string::npos) << e;
  e = err(head + "1 CA 1 1.0 2.0 ?\n");
  EXPECT_NE(e.find("test.cif:9: the atom has no z"), std::string::npos) << e;
  e = err(head + "1 CA 1.5 1.0 2.0 3.0\n");
  EXPECT_NE(e.find("test.cif:9: the residue number '1.5' is not a whole number"), std::string::npos)
      << e;
  e = err(head + "1 . 1 1.0 2.0 3.0\n");
  EXPECT_NE(e.find("test.cif:9: the atom has no name"), std::string::npos) << e;
  e = err(
      "data_e\nloop_\n_atom_site.label_atom_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\nCA 1 2\n");
  EXPECT_NE(e.find("_atom_site has no Cartn_z"), std::string::npos) << e;
  e = err("data_e\nloop_\n_atom_site.id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n"
          "_atom_site.Cartn_z\n1 1 2 3\n");
  EXPECT_NE(e.find("neither auth_atom_id nor label_atom_id"), std::string::npos) << e;
  e = err("data_e\nloop_\n_struct_conf.conf_type_id\n_struct_conf.beg_auth_seq_id\nHELX_P x\n");
  EXPECT_NE(e.find("test.cif:5: the helix's first residue 'x' is not a whole number"),
            std::string::npos)
      << e;
  // Bad parameters, as read_pdb.
  mol::molecule_read_params p;
  p.unknown_radius = 0;
  std::istringstream in(kCif);
  EXPECT_THROW(mol::read_mmcif(in, p), std::invalid_argument);
  // A file without atoms is not an error here (read_molecule's is).
  EXPECT_TRUE(cif("data_e\n_entry.id X\n").empty());
}

TEST(MolMmcif, CrlfFiles) {
  std::string crlf;
  for (const char *c = kCif; *c; ++c)
    crlf += *c == '\n' ? std::string("\r\n") : std::string(1, *c);
  expect_same(cif(kCif), cif(crlf));
}

// ---- the A/B: the archive's entries in both formats ----

TEST(MolMmcifAB, EveryEntryReadsTheSameAsItsPdbFile) {
  for (const char *entry : {"1grl_a", "1bna", "1ejg", "3ptb"}) {
    for (const auto &[what, p] : every_filter()) {
      SCOPED_TRACE(std::string(entry) + ", " + what);
      const mol::molecule a = read_file(kData + entry + ".pdb", p);
      const mol::molecule b = read_file(kData + entry + ".cif", p);
      if (p.model == 2) {
        EXPECT_TRUE(a.empty());
        EXPECT_TRUE(b.empty());
        continue;
      }
      ASSERT_FALSE(a.empty());
      expect_same(a, b);
    }
  }
}

TEST(MolMmcifAB, TheEntriesFacts) {
  const mol::molecule grl = read_file(kData + "1grl_a.cif");
  EXPECT_EQ(grl.id, "1GRL");
  EXPECT_EQ(grl.atoms.size(), 4182u);
  EXPECT_EQ(grl.structures.size(), 210u); // 133 helices and 77 strands over the seven chains
  std::size_t helices = 0;
  for (const auto &s : grl.structures)
    helices += s.type == mol::secondary_structure::kind::helix ? 1 : 0;
  EXPECT_EQ(helices, 133u);
  EXPECT_EQ(grl.title, "THE CRYSTAL STRUCTURE OF THE BACTERIAL CHAPERONIN GROEL AT 2.8 ANGSTROMS");

  const mol::molecule dna = read_file(kData + "1bna.cif");
  ASSERT_EQ(dna.atoms.size(), 566u);
  EXPECT_EQ(dna.atoms[0].name, "O5'");
  EXPECT_EQ(dna.atoms[0].residue, "DC");
  std::size_t waters = 0;
  for (const auto &a : dna.atoms)
    waters += a.residue == "HOH" && a.hetero ? 1 : 0;
  EXPECT_EQ(waters, 80u);

  const mol::molecule crambin = read_file(kData + "1ejg.cif");
  std::size_t alt = 0;
  for (const auto &a : crambin.atoms)
    alt += a.alt_loc != ' ' ? 1 : 0;
  EXPECT_EQ(alt, 381u);
  mol::molecule_read_params one;
  one.alt_locs = false;
  const mol::molecule first = read_file(kData + "1ejg.cif", one);
  EXPECT_LT(first.atoms.size(), crambin.atoms.size());
  // Residue 22: its first location is a proline, its others a serine; the serine's OG, which the
  // proline hasn't, comes from them.
  for (const auto &a : first.atoms)
    if (a.residue_seq == 22)
      EXPECT_EQ(a.residue, a.name == "OG" ? "SER" : "PRO") << a.name << " " << a.alt_loc;

  const mol::molecule trypsin = read_file(kData + "3ptb.cif");
  std::size_t inserted = 0;
  for (const auto &a : trypsin.atoms)
    inserted += a.insertion != ' ' ? 1 : 0;
  EXPECT_EQ(inserted, 13u);
  const mol::secondary_structure *h2 = find_structure(trypsin, "H2");
  ASSERT_NE(h2, nullptr);
  EXPECT_EQ(h2->helix_class, 5);
  EXPECT_EQ(h2->start_seq, 230);
}

TEST(MolMmcifAB, AnEntryOnlyInMmcif) {
  const mol::molecule m = read_file(kData + "9dyz.cif");
  EXPECT_EQ(m.id, "9DYZ");
  ASSERT_EQ(m.atoms.size(), 94u);
  EXPECT_EQ(m.models, 0);
  for (const auto &a : m.atoms) {
    EXPECT_EQ(a.chain, "AAA");
    EXPECT_FALSE(a.label_chain.empty());
  }
  EXPECT_EQ(m.atoms[0].alt_loc, 'A');
  EXPECT_EQ(m.atoms[0].residue, "VAL");
  EXPECT_NE(m.title.find("cyclic peptide"), std::string::npos) << m.title;
}

// ---- read_molecule by extension ----

TEST(MolMmcifFiles, ByExtensionThroughTheApp) {
  cvc::app app;
  const auto exts = mol::molecule_read_extensions(app);
  EXPECT_NE(std::find(exts.begin(), exts.end(), ".cif"), exts.end());
  EXPECT_NE(std::find(exts.begin(), exts.end(), ".mmcif"), exts.end());
  const auto writes = mol::molecule_write_extensions(app);
  EXPECT_EQ(std::find(writes.begin(), writes.end(), ".cif"), writes.end()); // read only
  const mol::molecule pdb_file = mol::read_molecule(app, kData + "3ptb.pdb");
  expect_same(pdb_file, mol::read_molecule(app, kData + "3ptb.cif"));

  const fs::path d = cvc_test::process_temp_path("cvc_mmcif_test_files");
  fs::create_directories(d);
  {
    std::ofstream out(d / "small.MMCIF", std::ios::binary);
    out << kCif;
  }
  {
    std::ofstream out(d / "none.cif", std::ios::binary);
    out << "data_none\n_entry.id NONE\n";
  }
  {
    std::ofstream out(d / "bad.cif", std::ios::binary);
    out << "data_bad\n_entry.id 'open\n";
  }
  EXPECT_EQ(mol::read_molecule(app, (d / "small.MMCIF").string()).atoms.size(), 9u);
  mol::molecule_read_params p;
  p.model = 3;
  std::string e = error_of([&] { mol::read_molecule(app, (d / "small.MMCIF").string(), p); });
  EXPECT_NE(e.find("in MODEL 3 (it has 2 models)"), std::string::npos) << e;
  e = error_of([&] { mol::read_molecule(app, (d / "none.cif").string()); });
  EXPECT_NE(e.find("has no atoms"), std::string::npos) << e;
  e = error_of([&] { mol::read_molecule(app, (d / "bad.cif").string()); });
  EXPECT_NE(e.find("bad.cif:2"), std::string::npos) << e;
  e = error_of([&] { mol::write_molecule(app, pdb_file, (d / "out.cif").string()); });
  EXPECT_NE(e.find("no writer"), std::string::npos) << e;
  fs::remove_all(d);
}
