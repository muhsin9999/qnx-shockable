# Host build (Linux) for testing the engine against PhysioNet data and for
# developing the monitor. The QNX build uses the same engine sources; see the
# qnx target at the end of this file.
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

# ---- QNX 8.0 build (x86_64 target). Needs: source ~/qnx800/qnxsdp-env.sh ----
QCC     = qcc -Vgcc_ntox86_64
QCFLAGS = -std=gnu99 -O2 -Wall -Wextra
QOUT    = build/qnx
QBINS   = $(QOUT)/ecg-adc $(QOUT)/shockable $(QOUT)/telemetry $(QOUT)/hog

qnx: $(QBINS)

$(QOUT)/ecg-adc: src/qnx/ecg-adc.c src/qnx/ipc.h
	@mkdir -p $(QOUT)
	$(QCC) $(QCFLAGS) -Isrc/qnx -o $@ src/qnx/ecg-adc.c

$(QOUT)/shockable: src/qnx/shockable.c src/qnx/ipc.h $(ENGINE) $(HDRS)
	@mkdir -p $(QOUT)
	$(QCC) $(QCFLAGS) -Isrc/qnx $(INC) -o $@ src/qnx/shockable.c $(ENGINE) -lm

$(QOUT)/telemetry: src/qnx/telemetry.c src/qnx/ipc.h src/telemetry/sse.c src/telemetry/sse.h
	@mkdir -p $(QOUT)
	$(QCC) $(QCFLAGS) -Isrc/qnx $(INC) -o $@ src/qnx/telemetry.c src/telemetry/sse.c -lsocket

$(QOUT)/hog: src/qnx/hog.c
	@mkdir -p $(QOUT)
	$(QCC) $(QCFLAGS) -o $@ src/qnx/hog.c

.PHONY: qnx
