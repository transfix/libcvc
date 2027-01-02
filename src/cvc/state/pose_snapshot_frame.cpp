/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::pose_snapshot as the bytes of one transport Frame (pose_snapshot.h).

#include <cvc/state/pose_snapshot.h>

#if defined(CVC_ENABLE_WS) || defined(CVC_ENABLE_GRPC)
#include "pose_snapshot_wire.h" // pose_wire (and the generated Frame)
#define CVC_POSE_FRAME_WIRE 1
#endif

#include <climits>

namespace cvc {

std::string encode_pose_snapshot_frame(const pose_snapshot &snap) {
#if defined(CVC_POSE_FRAME_WIRE)
  ::cvc::transport::v1::Frame frame;
  pose_wire::encode(snap, frame.mutable_pose_snapshot());
  std::string out;
  if (!frame.SerializeToString(&out))
    return {};
  return out;
#else
  (void)snap;
  return {};
#endif
}

bool decode_pose_snapshot_frame(const void *data, std::size_t n, pose_snapshot &out) {
#if defined(CVC_POSE_FRAME_WIRE)
  if (!data || n > static_cast<std::size_t>(INT_MAX))
    return false;
  ::cvc::transport::v1::Frame frame;
  if (!frame.ParseFromArray(data, static_cast<int>(n)) || !frame.has_pose_snapshot())
    return false;
  out = pose_wire::decode(frame.pose_snapshot());
  return true;
#else
  (void)data;
  (void)n;
  (void)out;
  return false;
#endif
}

} // namespace cvc
