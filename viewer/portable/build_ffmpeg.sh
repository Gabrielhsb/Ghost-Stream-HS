#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
#
# A minimal FFmpeg for the viewer: the H.264, HEVC and AAC decoders and the platform's hardware decode
# path, as LGPL shared libraries (libavcodec, libavutil). About 5 MB instead of 90.
#
#   build_ffmpeg.sh windows <prefix>   cross-compiled with mingw-w64 (D3D11VA, DXVA2)
#   build_ffmpeg.sh linux <prefix>     native, in the Linux build container (VAAPI)
#
# Source: the FFmpeg 8.1.1 release tarball, signature checked against FFmpeg's release key.
set -e
TARGET=${1:?windows or linux}
PREFIX=${2:?install prefix}
V=8.1.1
SHA=b6863adde98898f42602017462871b5f6333e65aec803fdd7a6308639c52edf3
W=${FFMPEG_WORK:-${TMPDIR:-/tmp}/gs-ffmpeg-$TARGET}
mkdir -p "$W" && cd "$W"
[ -f ffmpeg-$V.tar.xz ] || curl -sL -o ffmpeg-$V.tar.xz https://ffmpeg.org/releases/ffmpeg-$V.tar.xz
echo "$SHA  ffmpeg-$V.tar.xz" | shasum -a 256 -c - 2>/dev/null || echo "$SHA  ffmpeg-$V.tar.xz" | sha256sum -c -
rm -rf ffmpeg-$V && tar xJf ffmpeg-$V.tar.xz && cd ffmpeg-$V

COMMON="--prefix=$PREFIX --enable-shared --disable-static --disable-programs --disable-doc --disable-debug
  --disable-autodetect --disable-everything --disable-avdevice --disable-avformat --disable-avfilter
  --disable-swscale --disable-swresample --disable-network
  --enable-decoder=h264,hevc,aac --enable-parser=h264,hevc,aac"

case "$TARGET" in
windows)
  ./configure $COMMON --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- \
    --enable-w32threads --enable-d3d11va --enable-dxva2 \
    --enable-hwaccel=h264_d3d11va,h264_d3d11va2,hevc_d3d11va,hevc_d3d11va2,h264_dxva2,hevc_dxva2 \
    --extra-ldflags=-static-libgcc ;;
linux)
  ./configure $COMMON --enable-pthreads --enable-vaapi --enable-hwaccel=h264_vaapi,hevc_vaapi \
    --extra-ldflags='-Wl,-rpath,$$ORIGIN' ;;
*) echo "unknown target $TARGET"; exit 2 ;;
esac
make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
make install
