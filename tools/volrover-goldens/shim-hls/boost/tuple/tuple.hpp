// boost::tuple and boost::make_tuple as std::tuple, for legacy HLevelSet's return values, so
// hls_legacy needs no Boost. Only hls_legacy includes this directory (CMakeLists.txt): the CGAL
// targets use the real Boost. Part of tools/volrover-goldens: never built into libcvc.

#ifndef VOLROVER_GOLDENS_SHIM_HLS_BOOST_TUPLE_HPP
#define VOLROVER_GOLDENS_SHIM_HLS_BOOST_TUPLE_HPP

#include <tuple>

namespace boost {
using std::get;
using std::make_tuple;
using std::tuple;
} // namespace boost

#endif
