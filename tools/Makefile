# NOTE: refrun/lrrun are the DEPRECATED emulated genuine-CPU reference harnesses.
# They are retained only as historical/reference tooling; do not add features or
# fixes here. The supported target is the strict native build:
#   bash tools/phase9_native.sh   (builds/verifies build/srrun_native)
#   bash tools/play_native.sh     (launches build/srrun_native)
CC ?= gcc
CFLAGS ?= -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter
INCLUDES = -I ../third_party/lakesnes/snes
LR_INCLUDES = -I ../third_party/bsnes-libretro/bsnes/target-libretro
LDLIBS = -lm
LS_DIR = ../third_party/lakesnes/snes
LS_SRC = $(LS_DIR)/spc.c $(LS_DIR)/dsp.c $(LS_DIR)/apu.c $(LS_DIR)/cpu.c \
         $(LS_DIR)/dma.c $(LS_DIR)/ppu.c $(LS_DIR)/cart.c $(LS_DIR)/cx4.c \
         $(LS_DIR)/input.c $(LS_DIR)/statehandler.c $(LS_DIR)/snes.c $(LS_DIR)/snes_other.c

all: ../build/refrun ../build/lrrun

../build/refrun: refrun.c $(LS_SRC)
	mkdir -p ../build
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ refrun.c $(LS_SRC) $(LDLIBS)

../build/lrrun: lrrun.c
	mkdir -p ../build
	$(CC) $(CFLAGS) $(LR_INCLUDES) -o $@ lrrun.c -ldl

clean:
	rm -f ../build/refrun ../build/lrrun

.PHONY: all clean
