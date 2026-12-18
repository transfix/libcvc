#!/usr/bin/env bash
# cvcpkg/recipes/ari-media/build.sh — build ari-media (ari with cvcMedia's SDL3 audio) standalone
# against an installed libcvc SDK and the sdl3 package. Compiles src/ari and src/cvcMedia (static,
# linked into the binary), so libcvc is NOT rebuilt. Installs bin/ari-media and
# bin/ari-sandbox-media, the sandbox process whose players decode a sandboxed application's media.
set -euo pipefail

: "${CVC_SOURCE_DIR:?CVC_SOURCE_DIR must be set}"   # libcvc repo root (vendored)
: "${CVC_BUILD_DIR:?CVC_BUILD_DIR must be set}"
: "${CVC_INSTALL_DIR:?CVC_INSTALL_DIR must be set}"

CVC_BUILD_TYPE="${CVC_BUILD_TYPE:-Release}"
# OpenBSD has no nproc; sysctl hw.ncpu answers on every BSD and macOS.
CVC_JOBS="${CVC_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

# NetBSD: pkgsrc's clang, which built cvcpkg's NetBSD deps (_common/env-netbsd.sh), not base GCC 10.
if [[ "$(uname -s)" == NetBSD && -z "${CXX:-}" && -x /usr/pkg/bin/clang++ ]]; then
  export CC=/usr/pkg/bin/clang CXX=/usr/pkg/bin/clang++
fi

case "$(echo "$CVC_BUILD_TYPE" | tr '[:upper:]' '[:lower:]')" in
  debug) CMAKE_BUILD_TYPE=Debug ;;
  *) CMAKE_BUILD_TYPE=Release ;;
esac

CMAKE_ARGS=(
  -G Ninja
  -S "$CVC_SOURCE_DIR/src/ari"
  -B "$CVC_BUILD_DIR"
  -DCMAKE_INSTALL_PREFIX="$CVC_INSTALL_DIR"
  -DCMAKE_BUILD_TYPE="$CMAKE_BUILD_TYPE"
  -DARI_WITH_MEDIA=ON
  # ari-sandbox-media beside it (src/ari/CMakeLists.txt): without it the shell starts ari-sandbox
  # for a sandboxed application, whose videos then fail, saying its process plays no media.
  -DARI_WITH_SANDBOX_MEDIA=ON
)

# The deps prefix carries the installed libcvc SDK and SDL3 (find_package(cvc), find_package(SDL3)),
# and FFmpeg (ffmpeg-lgpl) for the player.
if [[ -n "${CVC_DEPS_PREFIX:-}" ]]; then
  CMAKE_ARGS+=("-DCMAKE_PREFIX_PATH=$CVC_DEPS_PREFIX")
fi
# Or FFmpeg in a prefix of its own (CVC_FFMPEG_PREFIX, as publish-cvcpkg.yml installs it), named
# outright so that FFmpeg, and no other, is linked (src/cvcMedia/CMakeLists.txt).
if [[ -n "${CVC_FFMPEG_PREFIX:-}" ]]; then
  case "$(uname -s)" in Darwin) _so=dylib ;; *) _so=so ;; esac
  CMAKE_ARGS+=("-DCVC_FFMPEG_INCLUDE_DIR=$CVC_FFMPEG_PREFIX/include")
  for _lib in avformat avcodec swscale swresample avutil; do
    CMAKE_ARGS+=("-DCVC_FFMPEG_${_lib}_LIBRARY=$CVC_FFMPEG_PREFIX/lib/lib$_lib.$_so")
  done
fi

cmake "${CMAKE_ARGS[@]}"
# Every target, as build.ps1 builds: the ari install component holds bin/ari too, and installing it
# fails on a bin/ari that was never built.
cmake --build "$CVC_BUILD_DIR" -j "$CVC_JOBS"
cmake --install "$CVC_BUILD_DIR" --component ari
# The ari component holds bin/ari too; this package is bin/ari-media and bin/ari-sandbox-media.
rm -f "$CVC_INSTALL_DIR/bin/ari" "$CVC_INSTALL_DIR/bin/ari.exe"
