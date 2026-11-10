# Host build (Linux) for testing the engine against PhysioNet data.
# The QNX build uses the same sources; see the qnx/ folder.
CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
INC     = -Isrc/engine

build/featdump: tools/host/featdump.c src/engine/shock.c src/engine/shock.h src/engine/shock_model.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ tools/host/featdump.c src/engine/shock.c -lm

clean:
	rm -rf build

.PHONY: clean
