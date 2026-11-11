#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
#
# Builds the Linux viewer (x86_64) in an Ubuntu 22.04 container, so it runs on any distro with glibc
# 2.35 or newer: SDL2 2.32.10 (loads X11, Wayland, PulseAudio, PipeWire and ALSA when they're there),
# the minimal FFmpeg with VAAPI, and gs_view, all with an $ORIGIN rpath. Output: out/linux/.
#
#   build-linux.sh            (on the Mac: runs itself inside docker)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
if [ ! -f /.dockerenv ] && [ -z "$GS_IN_CONTAINER" ]; then
  exec docker run --rm --platform linux/amd64 -e GS_IN_CONTAINER=1 -v "$ROOT":/src -w /src/viewer/portable \
    ubuntu:22.04 sh /src/viewer/portable/build-linux.sh
fi
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq build-essential pkg-config nasm curl xz-utils cmake ninja-build ca-certificates \
  libva-dev libdrm-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxinerama-dev \
  libxss-dev libxfixes-dev libwayland-dev libxkbcommon-dev wayland-protocols libdecor-0-dev \
  libpulse-dev libasound2-dev libpipewire-0.3-dev libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev \
  libdbus-1-dev libudev-dev >/dev/null
P=/opt/gs
W=/tmp/gs-build
mkdir -p $W $P
cd $W
V=2.32.10
[ -f SDL2-$V.tar.gz ] || curl -sL -o SDL2-$V.tar.gz https://github.com/libsdl-org/SDL/releases/download/release-$V/SDL2-$V.tar.gz
echo "5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165  SDL2-$V.tar.gz" | sha256sum -c -
tar xzf SDL2-$V.tar.gz
cmake -S SDL2-$V -B sdl-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$P \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST=OFF >/dev/null
ninja -C sdl-build install >/dev/null
FFMPEG_WORK=$W/ffmpeg sh /src/viewer/portable/build_ffmpeg.sh linux $P >/dev/null
OUT=/src/viewer/portable/out/linux
rm -rf $OUT && mkdir -p $OUT/lib/fallback
gcc -O2 -Wall -Wextra -std=c11 -I$P/include/SDL2 -I$P/include /src/viewer/portable/gs_view.c \
  -o $OUT/lib/ghost-stream-viewer -L$P/lib -lSDL2 -lavcodec -lavutil -lpthread -lm -Wl,-rpath,'$ORIGIN'
cp -L $P/lib/libSDL2-2.0.so.0 $P/lib/libavcodec.so.62 $P/lib/libavutil.so.60 $OUT/lib/
# libva only when the system has none: the system's own libva matches its VAAPI drivers.
cp -L /lib/x86_64-linux-gnu/libva.so.2 /lib/x86_64-linux-gnu/libva-drm.so.2 /lib/x86_64-linux-gnu/libdrm.so.2 $OUT/lib/fallback/
strip $OUT/lib/ghost-stream-viewer $OUT/lib/*.so* $OUT/lib/fallback/*.so*
cat > $OUT/ghost-stream-viewer <<'SH'
#!/bin/sh
d=$(dirname "$(readlink -f "$0")")
if ! { ldconfig -p 2>/dev/null || /sbin/ldconfig -p 2>/dev/null; } | grep -q 'libva-drm\.so\.2 '; then
  LD_LIBRARY_PATH="$d/lib/fallback${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"; export LD_LIBRARY_PATH
fi
exec "$d/lib/ghost-stream-viewer" "$@"
SH
chmod +x $OUT/ghost-stream-viewer
ldd $OUT/lib/ghost-stream-viewer
ls -la $OUT
