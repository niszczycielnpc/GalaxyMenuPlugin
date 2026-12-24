# Builds the GalaxyMenu home-screen app (eboot.bin + sce_sys).
#
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make ONION_LIB=/path/to/onion/build/lib ONION_INC=/path/to/libonion_elfldr/include
#
# GLXY00001.elf (the plugin payload) must sit next to this Makefile; build it first
# with ../build.sh and copy it here.

ifndef PS5_PAYLOAD_SDK
    $(error PS5_PAYLOAD_SDK is undefined)
endif

CC      := $(PS5_PAYLOAD_SDK)/bin/prospero-clang
ELF2SELF := ./make_fself.py

TITLE_ID := GLXY00001
ONION_INC ?= ../../onionHEN/source/libonion_elfldr/include
ONION_LIB ?= ../build/lib

CFLAGS := -Wall -O2 -I$(ONION_INC)
LDLIBS := -L$(ONION_LIB) -lonion_elfldr -lonion_proc -lonion_platform -lonion_ipc -lonion_x64_reloc -lkernel_sys

# Fake-sign parameters, from the SDK install_app sample.
AUTHID   := 0x3800000000000022
PS4_SDK_VERSION ?= 0x07590001
AUTHINFO := 00 00 00 00 00 00 00 00 00 00 00 00 00 1C 00 40 00 FF 00 00 00 00 \
            00 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 80 \
            00 40 00 40 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00 08 00 40 \
            FF FF 00 00 00 F0 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 \
            00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 \
            00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 \
            00 00 00 00

all: eboot.bin

eboot.elf: eboot.c payload_blob.S GLXY00001.elf
	$(CC) $(CFLAGS) eboot.c payload_blob.S -o $@ $(LDLIBS)

# NOTE: make_fself needs an ET_EXEC / ET_SCE_* ELF with an SCE procparam segment.
# A plain SDK link is ET_DYN; see README.md for the linker wiring still to be done
# on hardware. This rule is the final step once eboot.elf is of the right type.
eboot.bin: eboot.elf
	$(ELF2SELF) --ptype fake --paid $(AUTHID) --auth-info "$(AUTHINFO)" \
	            --app-version $(PS4_SDK_VERSION) --fw-version $(PS4_SDK_VERSION) $< $@

clean:
	rm -f eboot.elf eboot.bin

.PHONY: all clean
