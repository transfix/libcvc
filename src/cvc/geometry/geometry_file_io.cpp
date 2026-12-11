#include <boost/foreach.hpp>
#include <boost/regex.hpp>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/volume/io_handlers.h>

namespace cvc {
// A regex to extract a filename extension
const char *const geometry_file_io::FILE_EXTENSION_EXPR = "^(.*)(\\.\\S*)$";

// -------------------------
// geometry_file_io::extents
// -------------------------
// Purpose:
//   Returns the smallest bounding box that includes all vertices in the file.
//   This default implementation reads the entire file and computes it.
// ---- Change History ----
// 01/11/2014 -- Joe R. -- Creation.
bounding_box geometry_file_io::extents(app &ctx, const std::string &filename) {
  return read(ctx, filename).extents();
}

// ----------------------------------
// geometry_file_io::read_from_memory
// ----------------------------------
// Purpose:
//   The default: this handler doesn't read from memory.
// ---- Change History ----
// 12/08/2026 -- Joe R. -- Creation.
geometry geometry_file_io::read_from_memory(app &, const void *, std::size_t,
                                            const std::string &name) const {
  throw read_error(id() + ": can't read '" + name + "' from memory");
}

// -------------
// read_geometry
// -------------
// Purpose:
//   The main read geometry function.  Refers to ctx's geometry handlers to choose
//   an appropriate IO object for reading the requested geometry file.
// ---- Change History ----
// 01/11/2014 -- Joe R. -- Creation.
// 11/09/2026 -- Joe R. -- The handlers come from ctx's own table (app::geometry_handlers()).
geometry read_geometry(app &ctx, const std::string &filename) {
  using namespace std;
  using namespace boost;
  string errors;
  smatch what;
  const regex file_extension(geometry_file_io::FILE_EXTENSION_EXPR);
  if (regex_match(filename, what, file_extension)) {
    const geometry_file_io::handlers h = ctx.geometry_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_geometry_file_type(string(BOOST_CURRENT_FUNCTION) +
                                           string(": Cannot read ") + filename);
    // use the first handler that succeds
    for (geometry_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i)
          return (*i)->read(ctx, filename);
      } catch (exception &e) {
        errors += string(" :: ") + e.what();
      }
  }
  throw unsupported_geometry_file_type(str(boost::format("%1% : Cannot read '%2%'%3%") %
                                           BOOST_CURRENT_FUNCTION % filename % errors));
}

// -------------------------
// read_geometry_from_memory
// -------------------------
// Purpose:
//   The geometry in bytes in memory, by the first of ctx's handlers for the name's extension that
//   reads from memory and succeeds.
// ---- Change History ----
// 12/08/2026 -- Joe R. -- Creation.
namespace {
geometry_file_io::handlers memory_readers(app &ctx, const std::string &name) {
  geometry_file_io::handlers out;
  boost::smatch what;
  const boost::regex file_extension(geometry_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(name, what, file_extension))
    for (const geometry_file_io::ptr &h : ctx.geometry_handlers().for_extension(what[2].str()))
      if (h && h->can_read_from_memory())
        out.push_back(h);
  return out;
}
} // namespace

geometry read_geometry_from_memory(app &ctx, const void *data, std::size_t size,
                                   const std::string &name) {
  std::string errors;
  for (const geometry_file_io::ptr &h : memory_readers(ctx, name))
    try {
      return h->read_from_memory(ctx, data, size, name);
    } catch (std::exception &e) {
      errors += std::string(" :: ") + e.what();
    }
  throw unsupported_geometry_file_type(
      boost::str(boost::format("%1% : Cannot read '%2%' from memory%3%") % BOOST_CURRENT_FUNCTION %
                 name % errors));
}

bool can_read_geometry_from_memory(app &ctx, const std::string &name) {
  return !memory_readers(ctx, name).empty();
}

// --------------
// write_geometry
// --------------
// Purpose:
//   The main write geometry function.  Refers to ctx's geometry handlers to choose
//   an appropriate IO object for writing the requested geometry file.
// ---- Change History ----
// 01/11/2014 -- Joe R. -- Creation.
// 11/09/2026 -- Joe R. -- The handlers come from ctx's own table (app::geometry_handlers()).
void write_geometry(app &ctx, const geometry &geo, const std::string &filename) {
  using namespace std;
  using namespace boost;
  string errors;
  smatch what;
  const regex file_extension(geometry_file_io::FILE_EXTENSION_EXPR);
  if (regex_match(filename, what, file_extension)) {
    const geometry_file_io::handlers h = ctx.geometry_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_geometry_file_type(string(BOOST_CURRENT_FUNCTION) +
                                           string(": Cannot write ") + filename);
    // use the first handler that succeds
    for (geometry_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i)
          return (*i)->write(ctx, geo, filename);
      } catch (exception &e) {
        errors += string(" :: ") + e.what();
      }
  }
  throw unsupported_geometry_file_type(str(boost::format("%1% : Cannot write '%2%'%3%") %
                                           BOOST_CURRENT_FUNCTION % filename % errors));
}

// -----------------------------------
// register_default_geometry_handlers
// -----------------------------------
// Purpose:
//   The built-in geometry handlers, into ctx's own table (app::registerDefaultHandlers()).
// ---- Change History ----
// 11/09/2026 -- Joe R. -- Takes the app. It used to fill a process-wide map on first use, and
//                         app's constructor added a second set of the same handlers to it.
void register_default_geometry_handlers(app &ctx) {
  register_bunny_io(ctx);
  register_off_io(ctx);
  register_cvcraw_io(ctx);
  register_assimp_geometry_io(ctx);
}
} // namespace cvc
