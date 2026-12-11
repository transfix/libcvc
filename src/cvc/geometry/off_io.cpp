#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/utility/utility.h>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace cvc {
CVC_DEF_EXCEPTION(invalid_off_file);

struct off_io : public geometry_file_io {
  // --------------
  // off_io::off_io
  // --------------
  // Purpose:
  //   Initializes the extension list and id.
  // ---- Change History ----
  // 01/11/2014 -- Joe R. -- Creation.
  off_io() : _id("off_io : v1.0") { _extensions.push_back(".off"); }

  // ----------
  // off_io::id
  // ----------
  // Purpose:
  //   Returns a string that identifies this geometry_file_io object.  This should
  //   be unique, but is freeform.
  // ---- Change History ----
  // 01/11/2014 -- Joe R. -- Creation.
  virtual const std::string &id() const { return _id; }

  // ------------------
  // off_io::extensions
  // ------------------
  // Purpose:
  //   Returns a list of extensions that this geometry_file_io object supports.
  // ---- Change History ----
  // 01/11/2014 -- Joe R. -- Creation.
  virtual const extension_list &extensions() const { return _extensions; }

  // ---------------
  // off_io::read
  // ---------------
  // Purpose:
  //   Reads a geomview OFF file.  This is not fully functional but it does handle
  //   most common variants of off files...
  // ---- Change History ----
  // 11/16/2011 -- arand -- Creation.
  // 01/11/2014 -- Joe R. -- Adapted for geometry_file_io.
  // 12/08/2026 -- Joe R. -- parse reads it, from a file or from memory.
  virtual geometry read(app &, const std::string &filename) const {
    std::ifstream inf(filename.c_str());
    if (!inf)
      throw read_error(std::string("Could not open ") + filename);
    return parse(inf, filename);
  }

  // ------------------------
  // off_io::read_from_memory
  // ------------------------
  // Purpose:
  //   The geometry in a file's bytes, read as read() reads the file.
  // ---- Change History ----
  // 12/08/2026 -- Joe R. -- Creation.
  virtual bool can_read_from_memory() const { return true; }
  virtual geometry read_from_memory(app &, const void *data, std::size_t size,
                                    const std::string &name) const {
    std::istringstream inf(std::string(static_cast<const char *>(data), size));
    return parse(inf, name);
  }

  // The geometry in `inf`, the file `filename` (named in errors; its extension may say what a
  // line holds).
  static geometry parse(std::istream &inf, const std::string &filename) {
    using namespace std;
    using namespace boost;

    geometry geom;

    unsigned int num_verts, num_elems;
    string line;
    vector<std::string> split_line;
    int line_num = 0;

    getline(inf, line);
    line_num++; // junk the first line
    if (!inf)
      throw read_error(
          str(boost::format("Error reading file %1%, line %2%") % filename % line_num));

    // string headword;
    // inf >> headword;
    // if (headword.compare("OFF") != 0 &&
    //   headword.compare("COFF") != 0) {
    //   throw read_error(str(boost::format("Error reading header for file %1%")
    //                 % filename));
    // }

    getline(inf, line);
    line_num++;
    if (!inf)
      throw read_error(
          str(boost::format("Error reading file %1%, line %2%") % filename % line_num));
    trim(line);
    split(split_line, line, is_any_of(" "), token_compress_on);
    if (split_line.size() != 3)
      throw read_error(
          str(boost::format("Not an OFF file (wrong number of tokens in line 2: [%1%])") %
              split_line.size()));

    try {
      num_verts = lexical_cast<unsigned int>(split_line[0]);
      num_elems = split_line.size() > 1 ? lexical_cast<unsigned int>(split_line[1]) : 0;

      for (unsigned int vt = 0; vt < num_verts; vt++) {
        getline(inf, line);
        line_num++;
        if (!inf)
          throw read_error(
              str(boost::format("Error reading file %1%, line %2%") % filename % line_num));
        trim(line);
        split(split_line, line, is_any_of(" "), token_compress_on);

        switch (split_line.size()) {
        case 6: // colors
        case 7: // colors with alpha
          // arand: ignoring transparency...
          color_t color;
          for (int i = 3; i < 6; i++)
            color[i - 3] = lexical_cast<double>(split_line[i]);
          geom.colors().push_back(color);
        case 3: // no colors
          point_t point;
          for (int i = 0; i < 3; i++)
            point[i] = lexical_cast<double>(split_line[i]);
          geom.points().push_back(point);
          break;
        default:
          throw read_error(
              str(boost::format("Error reading file %1%, line %2%") % filename % line_num));
        }
      }
    } catch (std::exception &e) {
      throw read_error(
          str(boost::format("Error reading file %1%, line %2%, contents: '%3%', reason: %4%") %
              filename % line_num % line % string(e.what())));
    }

    for (unsigned int tri = 0; tri < num_elems; tri++) {
      getline(inf, line);
      line_num++;
      if (!inf)
        throw read_error(
            str(boost::format("Error reading file %1%, line %2%") % filename % line_num));
      trim(line);
      split(split_line, line, is_any_of(" "), token_compress_on);

      int size = lexical_cast<int>(split_line[0]);

      // don't handle segments yet... just planar facets
      if (size < 3) {
        throw read_error(
            str(boost::format("Error reading file %1%, line %2%") % filename % line_num));
      }

      // arand: just triangulate every surface so that
      //        we don't have special cases...
      for (int i = 2; i < split_line.size() - 1; i++) {
        tri_t tri;
        tri[0] = lexical_cast<unsigned int>(split_line[1]);
        tri[1] = lexical_cast<unsigned int>(split_line[i]);
        tri[2] = lexical_cast<unsigned int>(split_line[i + 1]);
        geom.tris().push_back(tri);
      }
    }

    return geom;
  }

  // -------------
  // off_io::write
  // -------------
  // Purpose:
  //   Writes geometry to OFF file format.
  // ---- Change History ----
  // 01/11/2014 -- Joe R. -- Creation.
  // 01/2025 -- Joe R. -- Implemented.
  virtual void write(app &, const geometry &geom, const std::string &filename) const {
    using namespace std;
    ofstream out(filename.c_str());
    if (!out)
      throw write_error(string(BOOST_CURRENT_FUNCTION) + string(": Could not open ") + filename);

    out << "OFF\n";
    out << geom.num_points() << " " << geom.num_tris() << " 0\n";

    out << fixed << setprecision(6);
    for (uint64 i = 0; i < geom.num_points(); i++)
      out << geom.const_points()[i][0] << " " << geom.const_points()[i][1] << " "
          << geom.const_points()[i][2] << "\n";

    for (uint64 i = 0; i < geom.num_tris(); i++)
      out << "3 " << geom.const_tris()[i][0] << " " << geom.const_tris()[i][1] << " "
          << geom.const_tris()[i][2] << "\n";
  }

protected:
  std::string _id;
  extension_list _extensions;
};
} // namespace cvc

namespace cvc {
void register_off_io(app &ctx) {
  ctx.geometry_handlers().insert(geometry_file_io::ptr(new off_io));
}
} // namespace cvc
