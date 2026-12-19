# ports/rgdsplus/Makefile
# Cross-compile dispatcher for the Anbernic RG DS Plus on xylem, in the same
# xylem-toolchain container as the MLP1 (the same Cortex-A55 cores).

SHELL := /bin/bash

JAWAKA_DIR ?= /workspace/Jawaka
BUILD ?= build/rgdsplus-xylem
CATASTROPHE_DIR ?= /workspace/Catastrophe
MLP1_BUILD_PROFILE ?= release
I18N_COVERAGE ?= 0

.PHONY: all clean

all:
	$(MAKE) -C "$(JAWAKA_DIR)" \
		BUILD="$(BUILD)" \
		CSTD="-std=gnu11" \
		PLATFORM=rgdsplus \
		MLP1_BUILD_PROFILE="$(MLP1_BUILD_PROFILE)" \
		I18N_COVERAGE="$(I18N_COVERAGE)" \
		CATASTROPHE_DIR="$(CATASTROPHE_DIR)" \
		all

clean:
	$(MAKE) -C "$(JAWAKA_DIR)" BUILD="$(BUILD)" clean
