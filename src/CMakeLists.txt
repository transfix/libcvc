cmake_minimum_required(VERSION 3.15)

# Build options
option(CVC_USING_XMLRPC "Enable cvc::state network sharing with XMLRPC" OFF)

add_subdirectory(cvc)
# ari-sandbox: a sandboxed application's own process, beside libcvc wherever a shell can start one
# (docs/roadmap/ARIADNE_SHELL_SH17.md, SH17a). A browser build starts no process, and a build
# without protobuf has no pipe to talk to one over (SH17b: src/cvc/CMakeLists.txt's
# CVC_SANDBOX_PROCESSES), so its shell runs sandboxed documents in process, "not isolated".
if(NOT EMSCRIPTEN AND CVC_SANDBOX_PROCESSES_ENABLED)
  add_subdirectory(ari-sandbox)
endif()
if(CVC_BUILD_CLI)
  add_subdirectory(cvc-cli)
endif()
# cvcMedia (src/cvcMedia): the GL-free media library, SDL3 audio output today. Its own package, like
# cvcGL, so the libcvc SDK itself never links SDL: built here only for what uses it, cvcGL (which
# links it) and ari-media (ari with sound, CVC_BUILD_ARI_MEDIA).
option(CVC_BUILD_ARI_MEDIA "Build ari-media: ari with cvcMedia (sound through SDL3's audio, no GL)" OFF)
if((CVC_BUILD_CVCGL OR CVC_BUILD_ARI_MEDIA) AND NOT TARGET cvcMedia)
  add_subdirectory(cvcMedia)
endif()
if(CVC_BUILD_ARI)
  add_subdirectory(ari)
endif()
# The conference relay needs the gRPC transport: its room-tree and media planes are gRPC, and the
# WebSocket transport, when it is on too, bridges browser clients onto them. WebSocket alone does
# not link it, so a build without gRPC leaves it out and says how to get gRPC (from cvcpkg).
if(CVC_BUILD_ARISRV AND CVC_ENABLE_GRPC)
  add_subdirectory(arisrv)
elseif(CVC_BUILD_ARISRV AND CVC_ENABLE_WS AND NOT EMSCRIPTEN)
  message(STATUS "arisrv: not built: the relay needs CVC_ENABLE_GRPC, and WebSocket alone does "
                 "not link it. Get gRPC from cvcpkg (cvcpkg install grpc protobuf --prefix <p>), "
                 "add <p> to CMAKE_PREFIX_PATH and configure with -DCVC_ENABLE_GRPC=ON")
endif()

if(CVC_USING_XMLRPC)
  add_subdirectory(xmlrpc)
endif()

# Note: CUDA is now integrated via native CMake support (3.17+)
# No special clean targets needed - handled automatically

# Note: the VolRover3 application moved to the volrover repository
# (https://github.com/transfix/volrover), where it consumes libcvc as
# an external SDK via find_package(cvc CONFIG).
