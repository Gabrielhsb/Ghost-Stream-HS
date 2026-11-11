# Ghost Stream macOS viewer: universal (Apple Silicon + Intel), macOS 12 or later.
# SDL2 2.32.10 is built from source into sdl/ (tools/build_sdl.sh) and shipped
# beside the binary; the binary finds it through @executable_path.
SDL     := sdl
CC      := clang
ARCHS   := -arch arm64 -arch x86_64
CFLAGS  := -O2 -Wall -Wextra -fobjc-arc -mmacosx-version-min=12.0 $(ARCHS) -I$(SDL)/include
LDFLAGS := -mmacosx-version-min=12.0 $(ARCHS) -L$(SDL) -lSDL2-2.0.0 -Wl,-rpath,@executable_path \
           -framework Foundation -framework VideoToolbox -framework AudioToolbox \
           -framework CoreMedia -framework CoreVideo -framework CoreFoundation

ps5stream-view: ps5s_view.m ../proto/ps5stream_proto.h libSDL2-2.0.0.dylib
	$(CC) $(CFLAGS) ps5s_view.m -o $@ $(LDFLAGS)

libSDL2-2.0.0.dylib: $(SDL)/libSDL2-2.0.0.dylib
	cp $< $@

clean:
	rm -f ps5stream-view libSDL2-2.0.0.dylib
