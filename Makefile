# Dosewall - build for QNX OS 8.0 (SDP 8.0, qcc/gcc 12) and run host tests.
#
#   source ~/qnx800/qnxsdp-env.sh
#   make                 # QNX x86_64 binaries in build/x86_64/
#   make ARCH=aarch64le  # e.g. Raspberry Pi 4 running QNX 8.0
#   make test eval       # host-side unit tests and detector benchmark
#
# SPDX-License-Identifier: MIT

ARCH   ?= x86_64
QCC    ?= qcc
QFLAGS  = -Vgcc_nto$(ARCH) -O2 -g -Wall -Wextra -std=gnu11 -D_QNX_SOURCE \
          -Iinclude -Isrc/common -Ibuild/gen
OUT     = build/$(ARCH)
COMMON  = src/common/plant.c src/common/shm.c src/common/cmd.c
AI      = src/common/mlp.c src/common/copilot_core.c
HDRS    = include/dosewall.h src/common/*.h

BINS = $(OUT)/dosewalld $(OUT)/guardian $(OUT)/copilotd $(OUT)/dashd $(OUT)/vmidle

all: $(BINS)

$(OUT) build/gen:
	mkdir -p $@

build/gen/index_html.h: web/index.html tools/embed.py | build/gen
	python3 tools/embed.py $< index_html > $@

$(OUT)/dosewalld: src/dosewalld/main.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(QFLAGS) -o $@ src/dosewalld/main.c $(COMMON) -lm

$(OUT)/guardian: src/guardian/main.c $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(QFLAGS) -o $@ src/guardian/main.c $(COMMON) -lm

$(OUT)/copilotd: src/copilotd/main.c $(COMMON) $(AI) $(HDRS) | $(OUT)
	$(QCC) $(QFLAGS) -o $@ src/copilotd/main.c $(COMMON) $(AI) -lm

$(OUT)/vmidle: src/vmidle/main.c | $(OUT)
	$(QCC) $(QFLAGS) -o $@ src/vmidle/main.c

$(OUT)/dashd: src/dashd/main.c build/gen/index_html.h $(COMMON) $(HDRS) | $(OUT)
	$(QCC) $(QFLAGS) -o $@ src/dashd/main.c $(COMMON) -lm -lsocket

# ---- host side (macOS / Linux, no QNX needed) -----------------------------
HOSTCC ?= cc
HFLAGS  = -O2 -Wall -Wextra -std=gnu11 -Iinclude -Isrc/common

build/host:
	mkdir -p $@

build/host/test_host: tests/test_host.c $(AI) src/common/plant.c src/common/cmd.c tests/mlp_vectors.h | build/host
	$(HOSTCC) $(HFLAGS) -Itests -o $@ tests/test_host.c $(AI) src/common/plant.c src/common/cmd.c -lm

build/host/eval_detector: tools/eval_detector.c $(AI) src/common/plant.c | build/host
	$(HOSTCC) $(HFLAGS) -o $@ tools/eval_detector.c $(AI) src/common/plant.c -lm

build/host/gen_traces: tools/gen_traces.c src/common/plant.c | build/host
	$(HOSTCC) $(HFLAGS) -o $@ tools/gen_traces.c src/common/plant.c -lm

test: build/host/test_host
	build/host/test_host

eval: build/host/eval_detector
	build/host/eval_detector 40 6 | tee results/detector-eval.md

# Retrain the occlusion model (NumPy), regenerate weights + parity vectors.
model: build/host/gen_traces
	build/host/gen_traces 1200 1 > build/host/train.csv
	build/host/gen_traces 300 2 > build/host/val.csv
	python3 tools/train_occlusion.py build/host/train.csv build/host/val.csv \
	    src/common/model_weights.h tests/mlp_vectors.h

clean:
	rm -rf build

.PHONY: all test eval model clean
