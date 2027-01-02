/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of VolMagick.

  VolMagick is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  VolMagick is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// OpenDX ("dx") regular scalar fields, the format APBS and Delphi write their potentials in and the
// one README.md has listed among the volume formats all along. TexMol read them with
// VolumeFileTypes/DXFile.cpp; this is that format, not that code:
//
//   - DXFile parsed positionally -- the first non-comment line had to be the counts, the next the
//     origin, the next three the deltas -- because every one of its sscanf tests compared against
//     EOF, which a non-matching line does not return. A file whose lines come in another order, or
//     which carries an `object "name" class field` header first, was read as garbage dimensions.
//     This reads by keyword rather than by position, so those headers and a file that puts the
//     origin after the deltas read correctly. Two orderings it still asks for: the three `delta`
//     lines name x, y and z in that order (one of them off its own axis is a shear, which is an
//     error either way), and the values' own `class array ... data follows` line comes last, since
//     that is where the values begin.
//   - A count or an item count is held to a million points an axis and 1e12 values: a cast of
//     something larger (a header saying `counts 1e30 1 1`) would be undefined rather than merely
//     wrong, and the product of the three must not wrap.
//   - DXFile only ever made FLOAT volumes and read the values with fscanf("%lf"). So does this, and
//     it keeps the legacy's data order: OpenDX varies its last index fastest, so the value at
//     (i, j, k) is item ((i * ny) + j) * nz + k. Writing is float as well, whatever the volume
//     holds: a Double volume comes back as the floats written, which is what the format's own
//     "type double" would avoid -- no reader in this tree asks for it.
//   - Writing patches: a text file cannot be seeked into, so writeVolumeFile reads the file back,
//     puts the subvolume in and writes the whole of it again. With volume::write (which creates
//     then writes) a whole grid is therefore written, parsed and written once more. Nothing here
//     is on a hot path, and it keeps one writer for both cases.
//   - `delta` lines off the axes (a sheared grid) are not a bounding box, and neither DXFile nor
//     cvc::volume can hold one: the diagonal is taken, as DXFile took it, and a shear is an error
//     rather than a silently wrong box.
//   - Binary dx ("data follows" replaced by a `data file` or `data mode binary` clause) is not
//     read; the error says so rather than returning an empty volume.
//
// Writing is new here (DXFile::saveFile wrote one too): it is what makes the round trip testable,
// and what lets `cvc volume-convert something.rawiv out.dx` feed APBS' own tools.

#include <algorithm>
#include <boost/current_function.hpp>
#include <boost/format.hpp>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/volume/volmagick.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace cvc {
CVC_DEF_EXCEPTION(invalid_dx_file);

namespace {

// What a .dx file's header says about its grid: the counts, the origin, the steps along each axis
// and where the values start.
struct dx_header {
  uint64 dim[3] = {0, 0, 0};
  double origin[3] = {0.0, 0.0, 0.0};
  double span[3] = {0.0, 0.0, 0.0};
  std::uint64_t items = 0;
  std::streampos data_at = 0; // the first value's offset, past "data follows"
};

bool skippable(const std::string &line) {
  for (const char c : line) {
    if (c == '#')
      return true;
    if (!std::isspace(static_cast<unsigned char>(c)))
      return false;
  }
  return true;
}

// The words of a line, lowercased, with the quotes OpenDX puts around names dropped: enough to tell
// `object 1 class gridpositions counts 65 65 65` from `object "out" class field`.
std::vector<std::string> words_of(const std::string &line) {
  std::vector<std::string> out;
  std::istringstream in(line);
  std::string w;
  while (in >> w) {
    std::string clean;
    for (const char c : w)
      if (c != '"')
        clean += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    out.push_back(clean);
  }
  return out;
}

bool has_word(const std::vector<std::string> &w, const std::string &what) {
  for (const std::string &s : w)
    if (s == what)
      return true;
  return false;
}

// The three numbers after `what` in a line's words, as doubles. False if they are not all there.
bool numbers_after(const std::vector<std::string> &w, const std::string &what, double *out,
                   int how_many = 3) {
  for (std::size_t i = 0; i < w.size(); ++i)
    if (w[i] == what) {
      if (w.size() < i + 1 + static_cast<std::size_t>(how_many))
        return false;
      for (int j = 0; j < how_many; ++j) {
        const std::string &s = w[i + 1 + static_cast<std::size_t>(j)];
        char *end = nullptr;
        out[j] = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || *end != '\0')
          return false;
      }
      return true;
    }
  return false;
}

// -------------
// read_dx_header
// -------------
// Purpose:
//   Reads a .dx file's grid description, leaving `in` on the first value.
// ---- Change History ----
// 01/02/2027 -- Joe R. -- Creation (T6, TexMol's DXFile as a cvc handler).
// The stream is opened BINARY by every caller: with MSVC, tellg() after a getline() on a text-mode
// stream gives an offset that seekg() then lands in the wrong place from (193 where the data begins
// at 215, in the four-by-three-by-five file volume_io_test writes), so the values read as none at
// all. Nothing is lost by it: words_of() splits on whitespace, and a CR at the end of a line from
// another platform is whitespace to it.
dx_header read_dx_header(std::ifstream &in, const std::string &filename) {
  dx_header h;
  bool counts_set = false, origin_set = false;
  int deltas = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (skippable(line))
      continue;
    const std::vector<std::string> w = words_of(line);
    double v[3] = {0.0, 0.0, 0.0};
    if (!counts_set && has_word(w, "gridpositions") && numbers_after(w, "counts", v)) {
      // A count is a whole number of points this machine can index: a cast of anything else (a
      // count of 1e30, say) would be undefined rather than large, and the product below must not
      // wrap. kMaxDim is far past any grid a volume of floats fits in memory.
      const double kMaxDim = 1.0e6;
      if (v[0] < 1 || v[1] < 1 || v[2] < 1)
        throw invalid_dx_file(filename + ": a grid of " + line);
      if (v[0] > kMaxDim || v[1] > kMaxDim || v[2] > kMaxDim)
        throw invalid_dx_file(filename + ": a grid too large to hold (" + line + ")");
      for (int i = 0; i < 3; ++i)
        h.dim[i] = static_cast<uint64>(v[i]);
      counts_set = true;
    } else if (!origin_set && !w.empty() && w[0] == "origin" && numbers_after(w, "origin", v)) {
      for (int i = 0; i < 3; ++i)
        h.origin[i] = v[i];
      origin_set = true;
    } else if (deltas < 3 && !w.empty() && w[0] == "delta" && numbers_after(w, "delta", v)) {
      // The axis this delta is along, and its step. A sheared grid has no bounding box.
      for (int i = 0; i < 3; ++i)
        if (i != deltas && v[i] != 0.0)
          throw invalid_dx_file(filename + ": the grid is sheared or rotated (" + line +
                                "), which cvc::volume cannot hold");
      h.span[deltas] = v[deltas];
      ++deltas;
    } else if (has_word(w, "array") && has_word(w, "items")) {
      if (has_word(w, "binary") || has_word(w, "lsb") || has_word(w, "msb") || !has_word(w, "data"))
        throw invalid_dx_file(filename + ": only text dx (\"data follows\") is read, not " + line);
      if (!has_word(w, "follows"))
        throw invalid_dx_file(filename + ": the values are not in the file (" + line + ")");
      // The same for the item count, which read_dx_values reserves on.
      if (!numbers_after(w, "items", v, 1) || v[0] < 1)
        throw invalid_dx_file(filename + ": no item count in " + line);
      if (v[0] > 1.0e12)
        throw invalid_dx_file(filename + ": " + line + " promises more values than a file holds");
      h.items = static_cast<std::uint64_t>(v[0]);
      h.data_at = in.tellg();
      break;
    }
  }
  if (!counts_set)
    throw invalid_dx_file(filename + ": no \"class gridpositions counts\" line");
  if (h.items == 0)
    throw invalid_dx_file(filename + ": no \"class array ... data follows\" line");
  const std::uint64_t want = static_cast<std::uint64_t>(h.dim[0]) * h.dim[1] * h.dim[2];
  if (h.items != want)
    throw invalid_dx_file(boost::str(boost::format("%1%: %2% items for a %3%x%4%x%5% grid") %
                                     filename % h.items % h.dim[0] % h.dim[1] % h.dim[2]));
  if (deltas < 3) // no deltas: a unit grid, which is what DXFile's uninitialised spans were not
    for (int i = deltas; i < 3; ++i)
      h.span[i] = 1.0;
  return h;
}

bounding_box box_of(const dx_header &h) {
  return bounding_box(h.origin[0], h.origin[1], h.origin[2],
                      h.origin[0] + h.span[0] * static_cast<double>(h.dim[0] - 1),
                      h.origin[1] + h.span[1] * static_cast<double>(h.dim[1] - 1),
                      h.origin[2] + h.span[2] * static_cast<double>(h.dim[2] - 1));
}

// ---------------
// read_dx_values
// ---------------
// Purpose:
//   The file's values, in its own order (z fastest), read as the legacy read them.
// ---- Change History ----
// 01/02/2027 -- Joe R. -- Creation.
std::vector<float> read_dx_values(std::ifstream &in, const dx_header &h,
                                  const std::string &filename) {
  std::vector<float> values;
  // Room for what a file this size can plausibly hold, not for what its header promises: a header
  // is free to claim 1e12 values, and this is read before a single one of them is in hand.
  values.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(h.items, 1u << 22)));
  in.clear();
  in.seekg(h.data_at);
  double d = 0.0;
  while (values.size() < h.items && (in >> d))
    values.push_back(static_cast<float>(d));
  if (values.size() != h.items)
    throw invalid_dx_file(boost::str(boost::format("%1%: %2% values, not the %3% it promised") %
                                     filename % values.size() % h.items));
  return values;
}

struct dx_io : public volume_file_io {
  // ------------
  // dx_io::dx_io
  // ------------
  // Purpose:
  //   Initializes the extension list and id.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  dx_io() : _id("dx_io : v1.0") {
    _extensions.push_back(".dx");
    _extensions.push_back(".DX");
  }

  // ---------
  // dx_io::id
  // ---------
  // Purpose:
  //   Returns a string that identifies this volume_file_io object.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual const std::string &id() const { return _id; }

  // -----------------
  // dx_io::extensions
  // -----------------
  // Purpose:
  //   Returns a list of extensions that this volume_file_io object supports.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual const extension_list &extensions() const { return _extensions; }

  // ------------------------
  // dx_io::getVolumeFileInfo
  // ------------------------
  // Purpose:
  //   Writes to a structure containing all info that VolMagick needs from a volume file. The values
  //   are not read for this: a dx file's header says everything but the min and the max, which
  //   volume_file_info works out for itself when something asks.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual void getVolumeFileInfo(app &ctx, volume_file_info::data &data,
                                 const std::string &filename) const {
    thread_info ti(ctx, BOOST_CURRENT_FUNCTION);
    std::ifstream in(filename.c_str(), std::ios::binary); // binary: see read_dx_header
    if (!in)
      throw read_error(filename + ": cannot open");
    const dx_header h = read_dx_header(in, filename);

    data._filename = filename;
    data._numVariables = 1;
    data._numTimesteps = 1;
    data._tmin = data._tmax = 0.0;
    data._dimension = dimension(h.dim);
    data._boundingBox = box_of(h);
    data._voxelTypes.clear();
    data._voxelTypes.push_back(Float);
    data._names.clear();
    data._names.push_back("No Name");

    data._minIsSet.assign(data._numVariables, std::vector<bool>(data._numTimesteps, false));
    data._min.assign(data._numVariables, std::vector<double>(data._numTimesteps, 0.0));
    data._maxIsSet.assign(data._numVariables, std::vector<bool>(data._numTimesteps, false));
    data._max.assign(data._numVariables, std::vector<double>(data._numTimesteps, 0.0));
  }

  // ----------------------
  // dx_io::readVolumeFile
  // ----------------------
  // Purpose:
  //   Writes to a volume object after reading from a dx file. The whole grid is read whatever the
  //   subvolume asked for: the values are text, so there is nothing to seek to.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual void readVolumeFile(app &ctx, volume &vol, const std::string &filename, unsigned int var,
                              unsigned int time, uint64 off_x, uint64 off_y, uint64 off_z,
                              const dimension &subvoldim) const {
    thread_info ti(ctx, BOOST_CURRENT_FUNCTION);
    check_indices(var, time);
    if (subvoldim.isNull())
      throw index_out_of_bounds("Specified subvolume dimension is null.");
    std::ifstream in(filename.c_str(), std::ios::binary); // binary: see read_dx_header
    if (!in)
      throw read_error(filename + ": cannot open");
    const dx_header h = read_dx_header(in, filename);
    if (off_x + subvoldim[0] > h.dim[0] || off_y + subvoldim[1] > h.dim[1] ||
        off_z + subvoldim[2] > h.dim[2])
      throw index_out_of_bounds("The subvolume is not inside " + filename + "'s grid.");
    const std::vector<float> values = read_dx_values(in, h, filename);

    const bounding_box whole = box_of(h);
    const double sx = h.span[0], sy = h.span[1], sz = h.span[2];
    vol.voxelType(Float);
    vol.voxel_dimensions(subvoldim);
    vol.boundingBox(bounding_box(whole.minx + sx * static_cast<double>(off_x),
                                 whole.miny + sy * static_cast<double>(off_y),
                                 whole.minz + sz * static_cast<double>(off_z),
                                 whole.minx + sx * static_cast<double>(off_x + subvoldim[0] - 1),
                                 whole.miny + sy * static_cast<double>(off_y + subvoldim[1] - 1),
                                 whole.minz + sz * static_cast<double>(off_z + subvoldim[2] - 1)));
    for (uint64 k = 0; k < subvoldim[2]; ++k)
      for (uint64 j = 0; j < subvoldim[1]; ++j)
        for (uint64 i = 0; i < subvoldim[0]; ++i) {
          // OpenDX varies its last index fastest: x is the slowest here, not the fastest.
          const std::size_t at =
              static_cast<std::size_t>(((off_x + i) * h.dim[1] + off_y + j) * h.dim[2] + off_z + k);
          // The header's own strides index a vector sized from its own item count, which
          // read_dx_header has held to the product of the counts; this says so in one place
          // rather than trusting that check from here.
          if (at >= values.size())
            throw invalid_dx_file(filename + ": the grid's own indices run past its values");
          vol(i, j, k, values[at]);
        }
  }

  // ------------------------
  // dx_io::createVolumeFile
  // ------------------------
  // Purpose:
  //   Creates a dx file of zeros for writeVolumeFile to fill in. One variable and one timestep: the
  //   format has no place for more.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual void createVolumeFile(app &ctx, const std::string &filename,
                                const bounding_box &boundingBox, const dimension &dimension_,
                                const std::vector<data_type> &voxelTypes, unsigned int numVariables,
                                unsigned int numTimesteps, double /*min_time*/,
                                double /*max_time*/) const {
    thread_info ti(ctx, BOOST_CURRENT_FUNCTION);
    if (dimension_.isNull())
      throw invalid_dx_file("A dx file needs a grid.");
    if (numVariables != 1 || numTimesteps != 1)
      throw invalid_dx_file("A dx file holds one variable at one time, not " +
                            std::to_string(numVariables) + " at " + std::to_string(numTimesteps) +
                            ".");
    if (voxelTypes.size() != 1)
      throw invalid_dx_file("A dx file holds one variable's type, not " +
                            std::to_string(voxelTypes.size()) + ".");
    const std::vector<float> zeros(
        static_cast<std::size_t>(dimension_[0] * dimension_[1] * dimension_[2]), 0.0f);
    write_dx(filename, boundingBox, dimension_, zeros);
  }

  // -----------------------
  // dx_io::writeVolumeFile
  // -----------------------
  // Purpose:
  //   Writes a volume, or a part of one, into a dx file createVolumeFile made. A text file cannot
  //   be patched in place, so a partial write reads what is there, puts the subvolume in and writes
  //   the whole file again.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  virtual void writeVolumeFile(app &ctx, const volume &wvol, const std::string &filename,
                               unsigned int var, unsigned int time, uint64 off_x, uint64 off_y,
                               uint64 off_z) const {
    thread_info ti(ctx, BOOST_CURRENT_FUNCTION);
    check_indices(var, time);
    std::ifstream in(filename.c_str(), std::ios::binary); // binary: see read_dx_header
    if (!in)
      throw write_error(filename + ": cannot open (createVolumeFile makes it)");
    const dx_header h = read_dx_header(in, filename);
    const dimension dim = wvol.voxel_dimensions();
    if (off_x + dim[0] > h.dim[0] || off_y + dim[1] > h.dim[1] || off_z + dim[2] > h.dim[2])
      throw index_out_of_bounds("The volume does not fit inside " + filename + "'s grid.");
    std::vector<float> values = read_dx_values(in, h, filename);
    in.close();
    for (uint64 k = 0; k < dim[2]; ++k)
      for (uint64 j = 0; j < dim[1]; ++j)
        for (uint64 i = 0; i < dim[0]; ++i) {
          const std::size_t at =
              static_cast<std::size_t>(((off_x + i) * h.dim[1] + off_y + j) * h.dim[2] + off_z + k);
          if (at >= values.size()) // as in readVolumeFile: the header's strides, checked here
            throw invalid_dx_file(filename + ": the grid's own indices run past its values");
          values[at] = static_cast<float>(wvol(i, j, k));
        }
    write_dx(filename, box_of(h), dimension(h.dim), values);
  }

protected:
  // ---------------------
  // dx_io::check_indices
  // ---------------------
  // Purpose:
  //   A dx file holds one variable at one time, so any index past the first is out of bounds.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  static void check_indices(unsigned int var, unsigned int time) {
    if (var > 0)
      throw index_out_of_bounds("Variable index out of bounds.");
    if (time > 0)
      throw index_out_of_bounds("Timestep index out of bounds.");
  }

  // ------------------
  // dx_io::write_dx
  // ------------------
  // Purpose:
  //   The file itself: OpenDX's regular positions, regular connections field, values and all.
  // ---- Change History ----
  // 01/02/2027 -- Joe R. -- Creation.
  static void write_dx(const std::string &filename, const bounding_box &box, const dimension &dim,
                       const std::vector<float> &values) {
    std::ofstream out(filename.c_str(), std::ios::binary); // binary: "\n", on every platform
    if (!out)
      throw write_error(filename + ": cannot write");
    const double span[3] = {
        dim[0] > 1 ? (box.maxx - box.minx) / static_cast<double>(dim[0] - 1) : 1,
        dim[1] > 1 ? (box.maxy - box.miny) / static_cast<double>(dim[1] - 1) : 1,
        dim[2] > 1 ? (box.maxz - box.minz) / static_cast<double>(dim[2] - 1) : 1};
    // The grid to all seventeen digits a double has, the values to the nine a float needs: a box
    // that comes back as the one that went in.
    out << "# written by libcvc (cvc::dx_io)\n";
    out << "object 1 class gridpositions counts " << dim[0] << " " << dim[1] << " " << dim[2]
        << "\n";
    out << boost::format("origin %1$.17g %2$.17g %3$.17g\n") % box.minx % box.miny % box.minz;
    out << boost::format("delta %1$.17g 0 0\n") % span[0];
    out << boost::format("delta 0 %1$.17g 0\n") % span[1];
    out << boost::format("delta 0 0 %1$.17g\n") % span[2];
    out << "object 2 class gridconnections counts " << dim[0] << " " << dim[1] << " " << dim[2]
        << "\n";
    out << "object 3 class array type double rank 0 items " << values.size() << " data follows\n";
    // Three to a line, as APBS writes them, each to nine significant digits: what a float needs to
    // come back bit for bit.
    for (std::size_t i = 0; i < values.size(); ++i)
      out << boost::format("%1$.9g%2%") % values[i] % ((i + 1) % 3 == 0 ? "\n" : " ");
    if (values.size() % 3 != 0)
      out << "\n";
    out << "attribute \"dep\" string \"positions\"\n";
    out << "object \"regular positions regular connections\" class field\n";
    out << "component \"positions\" value 1\n";
    out << "component \"connections\" value 2\n";
    out << "component \"data\" value 3\n";
    if (!out)
      throw write_error(filename + ": the write failed");
  }

  std::string _id;
  std::list<std::string> _extensions;
};
} // namespace

void register_dx_io(app &ctx) { ctx.volume_handlers().insert(volume_file_io::ptr(new dx_io)); }
} // namespace cvc
