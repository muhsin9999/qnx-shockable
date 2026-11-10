# Host build (Linux) for testing the engine against PhysioNet data and for
# developing the monitor. The QNX build uses the same engine sources; see qnx/.
CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
INC     = -Isrc/engine -Isrc/telemetry
ENGINE  = src/engine/shock.c src/engine/advisor.c
HDRS    = src/engine/shock.h src/engine/shock_model.h src/engine/advisor.h

all: build/featdump build/replay

build/featdump: tools/host/featdump.c $(ENGINE) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ tools/host/featdump.c $(ENGINE) -lm

build/replay: tools/host/replay.c src/telemetry/sse.c src/telemetry/sse.h $(ENGINE) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -pthread -o $@ tools/host/replay.c src/telemetry/sse.c $(ENGINE) -lm

clean:
	rm -rf build

.PHONY: all clean

build/test_advisor: tests/test_advisor.c $(ENGINE) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -o $@ tests/test_advisor.c $(ENGINE) -lm

check: build/test_advisor
	./build/test_advisor

.PHONY: check
