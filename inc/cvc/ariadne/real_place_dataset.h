/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The data generator `real_place` (register_data_generator's built-in;
// docs/roadmap/REAL-PLACES.md): a real place's world, fetched and built as a version 2 city bundle
// (cvc/world/real_place.h).
//
//   data: { austin: { generate: real_place,
//                     params: { bbox: { south: 30.25, west: -97.76, north: 30.27, east: -97.74 } }
//                     } }
//   (data-generate austin real_place "{\"bbox\": [30.25, -97.76, 30.27, -97.74]}")
//
// It runs in two steps, as a download and then a decode do. real_place_sources is the first: the
// services' replies, on the load's worker thread and holding no app, each request sent under the
// store's network (off, or by its policy, as a uri's is). real_place_dataset is the second: it
// builds the bundle from those files alone.
//
// d.spec.params is real_place_params_from_json's object. The services' replies are kept in
// data_cache_dir()/real_place, so a place fetched once builds again without the network. Where
// the app has no HTTP backend, or its client is the browser's, only a cached place builds: a
// browser loads a real place's bundle by its bytes (REAL-PLACES.md section 2).

#ifndef CVC_ARIADNE_REAL_PLACE_DATASET_H
#define CVC_ARIADNE_REAL_PLACE_DATASET_H

#include <cvc/ariadne/data.h>
#include <cvc/net/http_client.h>
#include <cvc/utility/archive.h>
#include <functional>
#include <vector>

namespace cvc {
namespace ariadne {

std::vector<cvc::archive::file> real_place_sources(
    const DataSpec &spec,
    const std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)> &send);
// d.files are real_place_sources'.
std::vector<cvc::archive::file> real_place_dataset(DataDecode &d);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_REAL_PLACE_DATASET_H
