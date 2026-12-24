// Fuzz the glTF and mesh readers (fuzz_harness.h): a dataset's bytes through the data store's mesh
// decoder (data.cpp decode_mesh), as a sandboxed document's data: entry reaches it: a .glb, a .ply
// and an .stl through the in-memory model reader, an .off through libcvc's own. The input's first
// byte picks which (its low two bits: .off, .glb, .ply, .stl).

#include "fuzz_harness.h"

#include <cstring>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <memory>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 1)
    return 0;
  constexpr const char *kNames[] = {"fuzz.off", "fuzz.glb", "fuzz.ply", "fuzz.stl"};
  cvc::ariadne::DataSpec spec;
  spec.name = "m";
  spec.uri = kNames[data[0] & 3];
  spec.as = "mesh";
  std::vector<cvc::archive::file> files{
      {spec.uri,
       std::make_shared<const std::string>(reinterpret_cast<const char *>(data) + 1, size - 1)}};
  cvc::app app; // an app of its own each time: no state outlives an input (and no singleton)
  try {
    cvc::ariadne::DataStore::of(app)->put("fuzz", spec, std::move(files));
  } catch (const std::exception &) {
  }
  return 0;
}

// A tetrahedron as OFF, and one triangle as a binary glTF, an ASCII PLY and an ASCII STL; each led
// by the byte that picks it.
std::vector<std::string> cvc_fuzz_seeds() {
  const std::string off = std::string(1, '\0') +
                          "OFF\n4 4 0\n0 0 0\n1 0 0\n0 1 0\n0 0 1\n3 0 1 2\n3 0 1 3\n3 0 2 3\n"
                          "3 1 2 3\n";
  std::string json =
      R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36}],)"
      R"("bufferViews":[{"buffer":0,"byteLength":36}],)"
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
      R"("min":[0,0,0],"max":[1,1,0]}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)"
      R"("nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
  while (json.size() % 4)
    json += ' ';
  const float tri[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  const auto u32 = [](std::string &s, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
      s += static_cast<char>((v >> (8 * i)) & 0xFF);
  };
  std::string glb;
  u32(glb, 0x46546C67u); // "glTF"
  u32(glb, 2);
  u32(glb, static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + sizeof tri));
  u32(glb, static_cast<std::uint32_t>(json.size()));
  u32(glb, 0x4E4F534Au); // "JSON"
  glb += json;
  u32(glb, sizeof tri);
  u32(glb, 0x004E4942u); // "BIN"
  glb.append(reinterpret_cast<const char *>(tri), sizeof tri);
  const std::string ply = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\n"
                          "property float y\nproperty float z\nelement face 1\n"
                          "property list uchar int vertex_indices\nend_header\n"
                          "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  const std::string stl = "solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\n"
                          "vertex 0 1 0\nendloop\nendfacet\nendsolid t\n";
  return {off, std::string(1, '\1') + glb, std::string(1, '\2') + ply, std::string(1, '\3') + stl};
}
