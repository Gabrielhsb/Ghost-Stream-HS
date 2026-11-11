ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif
# x264 (AVX2 build) from the SDK's homebrew prefix.
HBREW := $(PS5_PAYLOAD_SDK)/target/user/homebrew
ELF := ps5stream-engine.elf
CFLAGS := -Wall -O2 -I$(PS5_PAYLOAD_SDK)/target/include -I$(HBREW)/include
all: $(ELF)
$(ELF): engine.c ../ps5s_avcap.h ../ps5s_packetize.h ../ps5s_mpegts.h ../../proto/ps5stream_proto.h
	$(CC) $(CFLAGS) -o $@ engine.c -L$(HBREW)/lib -lx264 -lkernel_sys -lpthread -lm
clean:
	rm -f $(ELF)
