#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
#
# Builds the Windows viewer (x86_64) with mingw-w64 on the Mac or Linux: SDL2 2.32.10's mingw release,
# the minimal FFmpeg (build_ffmpeg.sh windows: D3D11VA and DXVA2) and gs_view. Output: out/windows/.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
W=${GS_WIN_WORK:-${TMPDIR:-/tmp}/gs-windows}
mkdir -p "$W" && cd "$W"
V=2.32.10
[ -f SDL2-devel-$V-mingw.tar.gz ] || curl -sL -o SDL2-devel-$V-mingw.tar.gz \
  https://github.com/libsdl-org/SDL/releases/download/release-$V/SDL2-devel-$V-mingw.tar.gz
rm -rf sdl && mkdir sdl && tar xzf SDL2-devel-$V-mingw.tar.gz -C sdl
SD="$W/sdl/SDL2-$V/x86_64-w64-mingw32"
[ -f ffmpeg/lib/libavcodec.dll.a ] || FFMPEG_WORK="$W/ffwork" sh "$HERE/build_ffmpeg.sh" windows "$W/ffmpeg"
OUT="$HERE/out/windows"
rm -rf "$OUT" && mkdir -p "$OUT"
x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -std=c11 -I"$SD/include/SDL2" -I"$W/ffmpeg/include" "$HERE/gs_view.c" \
  -o "$OUT/GhostStreamViewer.exe" -L"$SD/lib" -lSDL2 -L"$W/ffmpeg/lib" -lavcodec -lavutil -lws2_32 \
  -static-libgcc -Wl,-Bstatic -lpthread -Wl,-Bdynamic
x86_64-w64-mingw32-strip "$OUT/GhostStreamViewer.exe"
cp "$SD/bin/SDL2.dll" "$W/ffmpeg/bin/avcodec-62.dll" "$W/ffmpeg/bin/avutil-60.dll" "$OUT/"
ls -la "$OUT"
