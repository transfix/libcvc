/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Jose Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of Volume Rover.

  Volume Rover is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  Volume Rover is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include <boost/filesystem/operations.hpp>
#include <boost/foreach.hpp>
#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/core/file_handler_registry.h>
#include <cvc/utility/utility.h>
#include <cvc/volume/io_handlers.h>
#include <cvc/volume/volume_file_io.h>

namespace cvc {
// 09/05/2011 -- Joe R. -- moved the following 2 const vars from HDF5_IO
// The group where volumes are stored in files that support hierarchical data structures
const char *const volume_file_io::CVC_VOLUME_GROUP = "/cvc/volumes";

// The name to use when no volume name is specified
const char *const volume_file_io::DEFAULT_VOLUME_NAME = "volume";

// A regex to extract a filename extension
const char *const volume_file_io::FILE_EXTENSION_EXPR = "^(.*)(\\.\\S*)$";

// -------------------------------
// volume_file_io::splitRawFilename
// -------------------------------
// Purpose:
//   Splits a filename into an actual file name and an object
//   path.
// ---- Change History ----
// 07/24/2011 -- Joe R. -- Creation.
// 08/05/2011 -- Joe R. -- Using a '|' instead of ':'
// 09/05/2011 -- Joe R. -- Moved here from HDF5_IO
boost::tuple<std::string, /* actual file name */
             std::string  /* hdf5 object name */
             >
volume_file_io::splitRawFilename(const std::string &filename) {
  typedef std::vector<std::string> split_vector_type;
  split_vector_type names;
  boost::algorithm::split(names, filename, boost::algorithm::is_any_of("|"));
  names.resize(2);

  // Use default name if no object name was specified
  if (names[1].empty())
    names[1] = std::string(CVC_VOLUME_GROUP) + "/" + std::string(DEFAULT_VOLUME_NAME);

  return boost::make_tuple(names[0], names[1]);
}

// -------------------------------------
// volume_file_io::read_volume_from_memory
// -------------------------------------
// Purpose:
//   The default: this handler doesn't read from memory.
// ---- Change History ----
// 12/08/2026 -- Joe R. -- Creation.
void volume_file_io::read_volume_from_memory(app &, volume &, const unsigned char *, std::size_t,
                                             const std::string &name, unsigned int,
                                             unsigned int) const {
  throw read_error(id() + ": can't read '" + name + "' from memory");
}

// -----------------------------
// volume_file_io::readVolumeFile
// -----------------------------
// Purpose:
//   Same as above except uses a bounding box for specifying the
//   subvol.  A default implementation is provided.
// ---- Change History ----
// 01/03/2010 -- Joe R. -- Creation.
// 05/11/2010 -- Joe R. -- Fixing off-by-one indexing problem.
void volume_file_io::readVolumeFile(app &ctx, volume &vol, const std::string &filename,
                                    unsigned int var, unsigned int time,
                                    const bounding_box &subvolbox) const {
  volume_file_info volinfo(ctx, filename);
  if (!subvolbox.isWithin(volinfo.boundingBox()))
    throw sub_volume_out_of_bounds(
        "The subvolume bounding box must be within the file's bounding box.");
  uint64 off_x = uint64((subvolbox.minx - volinfo.XMin()) / volinfo.XSpan());
  uint64 off_y = uint64((subvolbox.miny - volinfo.YMin()) / volinfo.YSpan());
  uint64 off_z = uint64((subvolbox.minz - volinfo.ZMin()) / volinfo.ZSpan());
  dimension dim;
  dim[0] = uint64((subvolbox.maxx - subvolbox.minx) / volinfo.XSpan()) + 1;
  dim[1] = uint64((subvolbox.maxy - subvolbox.miny) / volinfo.YSpan()) + 1;
  dim[2] = uint64((subvolbox.maxz - subvolbox.minz) / volinfo.ZSpan()) + 1;
  for (int i = 0; i < 3; i++)
    if (dim[i] == 0)
      dim[i] = 1;
  if (dim[0] + off_x > volinfo.XDim())
    dim[0] = volinfo.XDim() - off_x;
  if (dim[1] + off_y > volinfo.YDim())
    dim[1] = volinfo.YDim() - off_y;
  if (dim[2] + off_z > volinfo.ZDim())
    dim[2] = volinfo.ZDim() - off_z;
  readVolumeFile(ctx, vol, filename, var, time, off_x, off_y, off_z, dim);
  // vol.sub(subvolbox,dim); //get a subvolume that is exactly the size of subvolbox
  // just force the bounding box for now.. this might lead to aliasing errors
  vol.boundingBox(subvolbox);
}

// --------------------------------
// volume_file_io::writeBoundingBox
// --------------------------------
// Purpose:
//   Writes the specified bounding box to the file.  The default implementation is slow
//   because it has to read the entire file.  This can be sped up on an individual file type
//   basis.
// ---- Change History ----
// 04/06/2012 -- Joe R. -- Creation.
void volume_file_io::writeBoundingBox(app &ctx, const bounding_box &bbox,
                                      const std::string &filename) const {
  std::vector<volume> vols;
  volume_file_info vfi(ctx, filename);
  vfi.boundingBox(bbox);
  cvc::readVolumeFile(ctx, vols, filename);
  BOOST_FOREACH (volume &vol, vols)
    vol.boundingBox(bbox);
  cvc::createVolumeFile(
      ctx, filename, vfi); // TODO: don't overwrite existing file until temp file write is complete
  cvc::writeVolumeFile(ctx, vols, filename);
}

// --------------
// readVolumeFile
// --------------
// Purpose:
//   The main readVolumeFile function.  Refers to the handler map to choose
//   an appropriate IO object for reading the requested volume file.
// ---- Change History ----
// ??/??/2007 -- Joe R. -- Creation.
// 11/13/2009 -- Joe R. -- Re-implemented using volume_file_io handler map.
// 12/28/2009 -- Joe R. -- Collecting exception error strings
// 09/05/2011 -- Joe R. -- Using splitRawFilename to extract real filename
//                         if the provided filename is a file|obj tuple.
// 11/09/2026 -- Joe R. -- The handlers come from ctx's own table (app::volume_handlers()).
// --------------
// readVolumeFile (ctx-aware)
// --------------
void readVolumeFile(app &ctx, volume &vol, const std::string &filename, unsigned int var,
                    unsigned int time, uint64 off_x, uint64 off_y, uint64 off_z,
                    const dimension &subvoldim) {
  vol.unsetMinMax();

  std::string errors;
  boost::smatch what;

  std::string actualFileName;
  std::string objectName;

  boost::tie(actualFileName, objectName) = volume_file_io::splitRawFilename(filename);

  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(actualFileName, what, file_extension)) {
    const volume_file_io::handlers h = ctx.volume_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_volume_file_type(std::string(BOOST_CURRENT_FUNCTION) +
                                         std::string(": Cannot read ") + filename);
    // use the first handler that succeds
    for (volume_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i) {
          (*i)->readVolumeFile(ctx, vol, filename, var, time, off_x, off_y, off_z, subvoldim);
          return;
        }
      } catch (exception &e) {
        errors += std::string(" :: ") + e.what();
      }
  }
  throw unsupported_volume_file_type(boost::str(boost::format("%1% : Cannot read '%2%'%3%") %
                                                BOOST_CURRENT_FUNCTION % filename % errors));
}

// --------------
// readVolumeFile
// --------------
// Purpose:
//    Same as above except it uses a bounding box.
//
// ---- Change History ----
// ??/??/2009 -- Joe R. -- Creation.
// 01/03/2010 -- Joe R. -- Re-implemented using volume_file_io handler map.
// 09/05/2011 -- Joe R. -- Using splitRawFilename to extract real filename
//                         if the provided filename is a file|obj tuple.
// --------------
// readVolumeFile (ctx-aware, bbox)
// --------------
void readVolumeFile(app &ctx, volume &vol, const std::string &filename, unsigned int var,
                    unsigned int time, const bounding_box &subvolbox) {
  vol.unsetMinMax();

  std::string errors;
  boost::smatch what;

  std::string actualFileName;
  std::string objectName;

  boost::tie(actualFileName, objectName) = volume_file_io::splitRawFilename(filename);

  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(actualFileName, what, file_extension)) {
    const volume_file_io::handlers h = ctx.volume_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_volume_file_type(std::string(BOOST_CURRENT_FUNCTION) +
                                         std::string(": Cannot read ") + filename);
    // use the first handler that succeds
    for (volume_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i) {
          (*i)->readVolumeFile(ctx, vol, filename, var, time, subvolbox);
          return;
        }
      } catch (exception &e) {
        errors += std::string(" :::: ") + e.what();
      }
  }
  throw unsupported_volume_file_type(boost::str(boost::format("%1% : Cannot read '%2%'%3%") %
                                                BOOST_CURRENT_FUNCTION % filename % errors));
}

// ---------------
// writeVolumeFile
// ---------------
// Purpose:
//   The main writeVolumeFile function.  Refers to the handler map to choose
//   an appropriate IO object for writing to the requested volume file.
// ---- Change History ----
// ??/??/2007 -- Joe R. -- Creation.
// 11/13/2009 -- Joe R. -- Re-implemented using volume_file_io handler map.
// 12/28/2009 -- Joe R. -- Collecting exception error strings
// 09/05/2011 -- Joe R. -- Using splitRawFilename to extract real filename
//                         if the provided filename is a file|obj tuple.
// ---------------
// writeVolumeFile (ctx-aware, offset)
// ---------------
void writeVolumeFile(app &ctx, const volume &vol, const std::string &filename, unsigned int var,
                     unsigned int time, uint64 off_x, uint64 off_y, uint64 off_z) {
  std::string errors;
  boost::smatch what;

  std::string actualFileName;
  std::string objectName;

  boost::tie(actualFileName, objectName) = volume_file_io::splitRawFilename(filename);

  // Writing a whole volume to a target that does not exist yet: create the
  // file first from this volume's own metadata, then fall through to fill it
  // in. The format handlers write *into* an already-existing file, so without
  // this the handler fails to open the missing file and the error surfaces
  // (misleadingly) as unsupported_volume_file_type. This mirrors what
  // volume::write() and the std::vector<volume> overload already do, making
  // the single-volume call robust for every SDK consumer. Partial writes
  // (nonzero offset/var/time) still require the file to be created up front
  // via createVolumeFile(), since a single chunk does not describe the full
  // target geometry; those fall straight through to the handler as before.
  if (var == 0 && time == 0 && off_x == 0 && off_y == 0 && off_z == 0 &&
      !boost::filesystem::exists(actualFileName)) {
    createVolumeFile(ctx, filename, vol.boundingBox(), vol.voxel_dimensions(),
                     std::vector<data_type>(1, vol.voxelType()));
  }

  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(actualFileName, what, file_extension)) {
    const volume_file_io::handlers h = ctx.volume_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_volume_file_type(std::string(BOOST_CURRENT_FUNCTION) +
                                         std::string(": Cannot write ") + filename);
    // use the first handler that succeds
    for (volume_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i) {
          (*i)->writeVolumeFile(ctx, vol, filename, var, time, off_x, off_y, off_z);
          return;
        }
      } catch (exception &e) {
        errors += std::string(" :: ") + e.what();
      }
  }
  throw unsupported_volume_file_type(boost::str(boost::format("%1% : Cannot read '%2%'%3%") %
                                                BOOST_CURRENT_FUNCTION % filename % errors));
}

// ---------------
// writeVolumeFile
// ---------------
// Purpose:
//   Writes a volume to the specified filename, using the specified bounding box
//   as the target to fill in the write volume.  Interpolates the input volume
//   appropriately.
// ---- Change History ----
// ??/??/2010 -- Joe R. -- I think this came about sometime in 2010.  It's a nasty
//                         and slow function but I think it does the trick.
// 09/10/2011 -- Joe R. -- Adding thread progress feedback.
// 09/11/2011 -- Joe R. -- Fixing an indexing bug.
void writeVolumeFile(app &ctx, const volume &vol, const std::string &filename, unsigned int var,
                     unsigned int time, const bounding_box &subvolbox) {
  thread_info ti(ctx, BOOST_CURRENT_FUNCTION);

  volume localvol(vol);
  volume_file_info volinfo(ctx, filename);
  if (!subvolbox.isWithin(volinfo.boundingBox()))
    throw sub_volume_out_of_bounds(
        "The subvolume bounding box must be within the file's bounding box.");

  // set up a subvolume to represent the chunk we are writing to in the file
  uint64 off_x = uint64((subvolbox.minx - volinfo.XMin()) / volinfo.XSpan());
  uint64 off_y = uint64((subvolbox.miny - volinfo.YMin()) / volinfo.YSpan());
  uint64 off_z = uint64((subvolbox.minz - volinfo.ZMin()) / volinfo.ZSpan());
  dimension dim;
  dim[0] = uint64((subvolbox.maxx - subvolbox.minx) / volinfo.XSpan() + 1);
  dim[1] = uint64((subvolbox.maxy - subvolbox.miny) / volinfo.YSpan() + 1);
  dim[2] = uint64((subvolbox.maxz - subvolbox.minz) / volinfo.ZSpan() + 1);
  if (dim[0] + off_x > volinfo.XDim())
    dim[0] = volinfo.XDim() <= 1 ? 1 : volinfo.XDim() - off_x;
  if (dim[1] + off_y > volinfo.YDim())
    dim[1] = volinfo.YDim() <= 1 ? 1 : volinfo.YDim() - off_y;
  if (dim[2] + off_z > volinfo.ZDim())
    dim[2] = volinfo.ZDim() <= 1 ? 1 : volinfo.ZDim() - off_z;

  volume subvol(ctx, dim, volinfo.voxelTypes(var),
                bounding_box(volinfo.XMin() + off_x * volinfo.XSpan(),
                             volinfo.YMin() + off_y * volinfo.YSpan(),
                             volinfo.ZMin() + off_z * volinfo.ZSpan(),
                             volinfo.XMin() + (off_x + dim[0]) * volinfo.XSpan(),
                             volinfo.YMin() + (off_y + dim[1]) * volinfo.YSpan(),
                             volinfo.ZMin() + (off_z + dim[2]) * volinfo.ZSpan()));

  // reset the bounding box for easy interpolation
  localvol.boundingBox(bounding_box(0.0, 0.0, 0.0, 1.0, 1.0, 1.0));

  double xmax = subvol.XDim() > 1 ? double(subvol.XDim() - 1) : 1.0;
  double ymax = subvol.YDim() > 1 ? double(subvol.YDim() - 1) : 1.0;
  double zmax = subvol.ZDim() > 1 ? double(subvol.ZDim() - 1) : 1.0;
  for (uint64 k = 0; k < subvol.ZDim(); k++) {
    for (uint64 j = 0; j < subvol.YDim(); j++)
      for (uint64 i = 0; i < subvol.XDim(); i++) {
        subvol(i, j, k, localvol.interpolate(double(i) / xmax, double(j) / ymax, double(k) / zmax));
      }
    ctx.threadProgress(float(k) / float(subvol.ZDim()));
  }

  ctx.threadProgress(1.0);
  writeVolumeFile(ctx, subvol, filename, var, time, off_x, off_y, off_z);
}

// ---------------
// writeVolumeFile
// ---------------
// Purpose:
//   Writes a collection of volumes to the specified file if the file type supports
//   such an operation.
// ---- Change History ----
// ??/??/2007 -- Joe R. -- Creation.

// ----------------
// createVolumeFile
// ----------------
// Purpose:
//   The main createVolumeFile function.  Refers to the handler map to choose
//   an appropriate IO object for creating the requested volume file.
// ---- Change History ----
// ??/??/2007 -- Joe R. -- Creation.
// 11/13/2009 -- Joe R. -- Re-implemented using volume_file_io handler map.
// 12/28/2009 -- Joe R. -- Collecting exception error strings
// 09/05/2011 -- Joe R. -- Using splitRawFilename to extract real filename
//                         if the provided filename is a file|obj tuple.

// ---------------
// readBoundingBox
// ---------------
// Purpose:
//  Returns a volume file's bounding box.
// ---- Change History ----
// 04/06/2012 -- Joe R. -- Creation.
bounding_box readBoundingBox(app &ctx, const std::string &filename) {
  return volume_file_info(ctx, filename).boundingBox();
}

// ----------------
// writeBoundingBox
// ----------------
// Purpose:
//  Changes a volume file's bounding box.
// ---- Change History ----
// 04/06/2012 -- Joe R. -- Creation.
void writeBoundingBox(app &ctx, const bounding_box &bbox, const std::string &filename) {
  std::string errors;
  boost::smatch what;

  std::string actualFileName;
  std::string objectName;

  boost::tie(actualFileName, objectName) = volume_file_io::splitRawFilename(filename);

  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(actualFileName, what, file_extension)) {
    const volume_file_io::handlers h = ctx.volume_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_volume_file_type(std::string(BOOST_CURRENT_FUNCTION) +
                                         std::string(": Cannot write ") + filename);
    // use the first handler that succeds
    for (volume_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i) {
          (*i)->writeBoundingBox(ctx, bbox, filename);
          return;
        }
      } catch (exception &e) {
        errors += std::string(" :: ") + e.what();
      }
  }
  throw unsupported_volume_file_type(boost::str(boost::format("%1% : Cannot write '%2%'%3%") %
                                                BOOST_CURRENT_FUNCTION % filename % errors));
}

// -----------------------
// read_volume_from_memory
// -----------------------
// Purpose:
//   The volume in bytes in memory, by the first of ctx's handlers for the name's extension that
//   reads from memory and succeeds.
// ---- Change History ----
// 12/08/2026 -- Joe R. -- Creation.
namespace {
volume_file_io::handlers memory_readers(app &ctx, const std::string &name) {
  volume_file_io::handlers out;
  boost::smatch what;
  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(name, what, file_extension))
    for (const volume_file_io::ptr &h : ctx.volume_handlers().for_extension(what[2].str()))
      if (h && h->can_read_from_memory())
        out.push_back(h);
  return out;
}
} // namespace

void read_volume_from_memory(app &ctx, volume &vol, const void *data, std::size_t size,
                             const std::string &name, unsigned int var, unsigned int time) {
  vol.unsetMinMax();
  std::string errors;
  for (const volume_file_io::ptr &h : memory_readers(ctx, name))
    try {
      h->read_volume_from_memory(ctx, vol, static_cast<const unsigned char *>(data), size, name,
                                 var, time);
      return;
    } catch (exception &e) {
      errors += std::string(" :: ") + e.what();
    }
  throw unsupported_volume_file_type(
      boost::str(boost::format("%1% : Cannot read '%2%' from memory%3%") % BOOST_CURRENT_FUNCTION %
                 name % errors));
}

bool can_read_volume_from_memory(app &ctx, const std::string &name) {
  return !memory_readers(ctx, name).empty();
}

// ---- app& overloads ----
// Convenience overloads that fill in defaulted args / build composite
// behavior on top of the primary ctx-aware bridges defined above.

void readVolumeFile(app &ctx, volume &vol, const std::string &filename, unsigned int var,
                    unsigned int time) {
  volume_file_info volinfo(ctx, filename);
  readVolumeFile(ctx, vol, filename, var, time, 0, 0, 0, volinfo.voxel_dimensions());
}

void readVolumeFile(app &ctx, std::vector<volume> &vols, const std::string &filename) {
  volume_file_info volinfo(ctx, filename);
  volume vol(ctx);
  vols.clear();
  for (unsigned int var = 0; var < volinfo.numVariables(); var++)
    for (unsigned int time = 0; time < volinfo.numTimesteps(); time++) {
      readVolumeFile(ctx, vol, filename, var, time);
      vols.push_back(vol);
    }
}

void writeVolumeFile(app &ctx, const std::vector<volume> &vols, const std::string &filename) {
  uint64 i;

  if (vols.size() == 0)
    return;

  std::vector<data_type> voxelTypes;
  for (i = 0; i < vols.size(); i++)
    voxelTypes.push_back(vols[i].voxelType());

  createVolumeFile(ctx, filename, vols[0].boundingBox(), vols[0].voxel_dimensions(), voxelTypes,
                   vols.size());
  for (i = 0; i < vols.size(); i++)
    writeVolumeFile(ctx, vols[i], filename, i);
}

void createVolumeFile(app &ctx, const std::string &filename, const bounding_box &boundingBox,
                      const dimension &dimension, const std::vector<data_type> &voxelTypes,
                      unsigned int numVariables, unsigned int numTimesteps, double min_time,
                      double max_time) {
  std::string errors;
  boost::smatch what;

  std::string actualFileName;
  std::string objectName;

  boost::tie(actualFileName, objectName) = volume_file_io::splitRawFilename(filename);

  const boost::regex file_extension(volume_file_io::FILE_EXTENSION_EXPR);
  if (boost::regex_match(actualFileName, what, file_extension)) {
    const volume_file_io::handlers h = ctx.volume_handlers().for_extension(what[2].str());
    if (h.empty())
      throw unsupported_volume_file_type(std::string(BOOST_CURRENT_FUNCTION) +
                                         std::string(": Cannot create ") + filename);
    // use the first handler that succeds
    for (volume_file_io::handlers::const_iterator i = h.begin(); i != h.end(); i++)
      try {
        if (*i) {
          (*i)->createVolumeFile(ctx, filename, boundingBox, dimension, voxelTypes, numVariables,
                                 numTimesteps, min_time, max_time);
          return;
        }
      } catch (exception &e) {
        errors += std::string(" :: ") + e.what();
      }
  }
  throw unsupported_volume_file_type(boost::str(boost::format("%1% : Cannot read '%2%'%3%") %
                                                BOOST_CURRENT_FUNCTION % filename % errors));
}

// --------------------------------
// register_default_volume_handlers
// --------------------------------
// Purpose:
//   The built-in volume handlers, into ctx's own table (app::registerDefaultHandlers()).
// ---- Change History ----
// 11/09/2026 -- Joe R. -- Creation; the handlers used to go into a process-wide map, once more
//                         for every app made.
void register_default_volume_handlers(app &ctx) {
  register_rawiv_io(ctx);
  register_rawv_io(ctx);
  register_mrc_io(ctx);
  register_vtk_io(ctx);
  register_dx_io(ctx);
  register_spider_io(ctx);
  register_null_io(ctx);
#ifdef CVC_USING_HDF5
  register_hdf5_io(ctx);
#endif
}

} // namespace cvc
