#!/bin/sh
# Build m72host on Linux (GCC >= 12 or Clang >= 15, CMake >= 3.24, Ninja, Boost headers).
# usage: ./build.sh [RelWithDebInfo|Debug|Release]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
CONFIG="${1:-RelWithDebInfo}"
BOOST="${BOOST_ROOT:-$HERE/../tools/boost/boost-1.92.0}"
cmake -S "$HERE" -B "$HERE/build-linux" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIG" -DBOOST_ROOT="$BOOST"
cmake --build "$HERE/build-linux" --parallel
