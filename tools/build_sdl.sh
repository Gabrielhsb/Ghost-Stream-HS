#!/bin/sh
# Builds SDL2 2.32.10 universal for macOS 12+ into viewer/sdl (headers + dylib).
set -e
V=2.32.10
W=${TMPDIR:-/tmp}/sdl2-$V
mkdir -p "$W" && cd "$W"
[ -f SDL2-$V.tar.gz ] || curl -sL -o SDL2-$V.tar.gz https://github.com/libsdl-org/SDL/releases/download/release-$V/SDL2-$V.tar.gz
echo "5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165  SDL2-$V.tar.gz" | shasum -a 256 -c
tar xzf SDL2-$V.tar.gz
cmake -S SDL2-$V -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST=OFF -DCMAKE_INSTALL_PREFIX="$W/install"
ninja -C build install
OUT="$(cd "$(dirname "$0")/../viewer" && pwd)/sdl"
rm -rf "$OUT" && mkdir -p "$OUT"
cp -R "$W/install/include" "$OUT/" && cp "$W/install/lib/libSDL2-2.0.0.dylib" "$OUT/"
