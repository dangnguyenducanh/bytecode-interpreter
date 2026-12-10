# Tarn build and test driver.
#   make                   build the release VM (build/release/tarn)
#   make all-variants      release, debug and asan builds, the C unit tests, the number-format tool
#   make test              golden suite on ref, tarn and tarn-tw, C unit tests, pytest
#   make test-asan-stress  golden suite on the ASan+UBSan build with --gc-stress
#   make gc-check          bounded-heap check of the collector (results/gc_bounded.txt)
#   make check             test + gc-check + differential smoke + number-format checks
#   make bless             rewrite tests/**/*.out/.err from the reference (review with git diff!)
#   make cov               line coverage of src/ by the golden suite and unit tests (results/coverage.txt)
#   make fuzz-build        libFuzzer harnesses (build/fuzz/)
#   make gen-report        coverage table of the random program generator
#   make ref-sanity        time of fib(22) on the reference interpreter, written to results/ref_sanity.txt
ENVDIR ?= $(or $(CONDA_PREFIX),$(HOME)/miniconda3/envs/tarn)
PY     ?= $(ENVDIR)/bin/python
LLVM   ?= $(ENVDIR)/bin
CC     := $(LLVM)/clang
CORES  ?= 3,4
JOBS   ?= 2
RUN     = taskset -c $(CORES)
export PYTHONNOUSERSITE = 1
export ENVDIR

WARN    = -std=gnu11 -Wall -Wextra -Wno-unused-parameter
SRC     = $(filter-out src/main.c,$(wildcard src/*.c))
TWSRC   = $(wildcard src/tw/*.c)
CFLAGS_release = -O2 -DNDEBUG
CFLAGS_debug   = -O0 -g -DTARN_TRACE=1
CFLAGS_asan    = -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
CFLAGS_cov     = -O0 -g -fprofile-instr-generate -fcoverage-mapping
# ablation variants (D13): every toggle set explicitly, so they do not depend on the defaults in config.h
T_OFF = -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=0
CFLAGS_base        = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=0
CFLAGS_goto        = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=0
CFLAGS_nanbox      = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=0
CFLAGS_ic          = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=1
CFLAGS_goto_nanbox = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=0
CFLAGS_goto_ic     = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=1
CFLAGS_nanbox_ic   = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=1
CFLAGS_all         = -O2 -DNDEBUG -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=1
# ASan+UBSan builds of every ablation variant (make test-variants runs the golden suite with --gc-stress and the unit tests on each)
CFLAGS_asan_base        = $(CFLAGS_asan) $(T_OFF)
CFLAGS_asan_goto        = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=0
CFLAGS_asan_nanbox      = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=0
CFLAGS_asan_ic          = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=1
CFLAGS_asan_goto_nanbox = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=0
CFLAGS_asan_goto_ic     = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=0 -DTARN_INLINE_CACHE=1
CFLAGS_asan_nanbox_ic   = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=0 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=1
CFLAGS_asan_all         = $(CFLAGS_asan) -DTARN_COMPUTED_GOTO=1 -DTARN_NANBOX=1 -DTARN_INLINE_CACHE=1
CFLAGS_stats       = -O2 -DNDEBUG -DTARN_STATS=1 $(T_OFF)
CFLAGS_cg         = -O2 -g -DNDEBUG $(T_OFF)
LDFLAGS_asan   = -fsanitize=address,undefined
LDFLAGS_asan_base = $(LDFLAGS_asan)
LDFLAGS_asan_goto = $(LDFLAGS_asan)
LDFLAGS_asan_nanbox = $(LDFLAGS_asan)
LDFLAGS_asan_ic = $(LDFLAGS_asan)
LDFLAGS_asan_goto_nanbox = $(LDFLAGS_asan)
LDFLAGS_asan_goto_ic = $(LDFLAGS_asan)
LDFLAGS_asan_nanbox_ic = $(LDFLAGS_asan)
LDFLAGS_asan_all = $(LDFLAGS_asan)
LDFLAGS_cov    = -fprofile-instr-generate

.PHONY: help all all-variants test-variants test test-golden test-pytest test-c test-asan-stress check bless gen-report \
        ref-sanity difftest-smoke fmt-selfcheck fmt-c cov fuzz-build fuzz-cov-build gc-check clean

all: build/release/tarn build/release/tarn-tw

# Each variant builds into build/<variant>/: obj/*.o, tarn, unit (C unit tests), fmt_c.
# -MMD keeps header dependencies in obj/*.d.
define VARIANT
build/$(1)/obj/%.o: src/%.c Makefile
	@mkdir -p $$(dir $$@)
	$(CC) $(WARN) $(CFLAGS_$(1)) -MMD -c $$< -o $$@
build/$(1)/tarn: $$(patsubst src/%.c,build/$(1)/obj/%.o,$(SRC) src/main.c)
	$(CC) $(LDFLAGS_$(1)) $$^ -o $$@ -lm
build/$(1)/unit: $$(patsubst src/%.c,build/$(1)/obj/%.o,$(SRC)) tests/c/unit.c
	$(CC) $(WARN) $(CFLAGS_$(1)) $(LDFLAGS_$(1)) -Isrc $$^ -o $$@ -lm
build/$(1)/obj/tw_%.o: src/tw/%.c $(wildcard src/tw/*.h) Makefile
	@mkdir -p $$(dir $$@)
	$(CC) $(WARN) $(CFLAGS_$(1)) -MMD -c $$< -o $$@
build/$(1)/tarn-tw: $$(patsubst src/%.c,build/$(1)/obj/%.o,$(SRC)) $$(patsubst src/tw/%.c,build/$(1)/obj/tw_%.o,$(TWSRC))
	$(CC) $(LDFLAGS_$(1)) $$^ -o $$@ -lm -lpthread
build/$(1)/fmt_c: $$(patsubst src/%.c,build/$(1)/obj/%.o,$(SRC)) tools/fmt_c.c
	$(CC) $(WARN) $(CFLAGS_$(1)) $(LDFLAGS_$(1)) -Isrc $$^ -o $$@ -lm
endef
ABL = base goto nanbox ic goto_nanbox goto_ic nanbox_ic all
$(foreach v,release debug asan cov $(ABL) $(addprefix asan_,$(ABL)) stats cg,$(eval $(call VARIANT,$(v))))
-include $(wildcard build/*/obj/*.d)

all-variants: build/release/tarn build/debug/tarn build/asan/tarn build/release/unit build/asan/unit build/release/fmt_c

help:
	@sed -n '2,12p' Makefile

test: test-golden test-c test-pytest

test-golden: build/release/tarn build/release/tarn-tw
	$(RUN) $(PY) tools/run_golden.py ref tarn tarn-tw --jobs $(JOBS)

test-pytest:
	$(RUN) $(PY) -m pytest -q ref/tests

test-c: build/release/unit build/asan/unit
	build/release/unit
	build/release/unit --stress
	build/asan/unit
	build/asan/unit --stress

# every combination of the three toggles: golden suite (also under ASan+UBSan with --gc-stress) and unit tests
test-variants: $(foreach v,$(ABL),build/$(v)/tarn build/asan_$(v)/tarn build/$(v)/unit build/asan_$(v)/unit)
	$(RUN) $(PY) tools/run_golden.py $(foreach v,$(ABL),tarn@$(v) tarn@asan_$(v):stress) --jobs $(JOBS)
	for v in $(ABL); do build/$$v/unit && build/asan_$$v/unit --stress || exit 1; done

test-asan-stress: build/asan/tarn build/asan/tarn-tw
	$(RUN) $(PY) tools/run_golden.py tarn-asan-stress tarn-tw@asan --jobs $(JOBS)

difftest-smoke: build/release/tarn build/release/tarn-tw
	$(RUN) $(PY) tools/difftest.py --n 200 ref tarn
	$(RUN) $(PY) tools/difftest.py --n 200 ref tarn-tw

fmt-selfcheck:
	$(RUN) $(PY) tools/fmt_check.py --selfcheck 100000

fmt-c: build/release/fmt_c
	$(PY) tools/fmt_check.py --emit 1000000 | build/release/fmt_c | $(PY) tools/fmt_check.py --compare-md5 results/fmt_python.md5

gc-check: build/release/tarn
	$(RUN) $(PY) tools/gc_check.py

check: test gc-check difftest-smoke fmt-selfcheck fmt-c

bless:
	$(RUN) $(PY) tools/run_golden.py ref --bless

cov: build/cov/tarn build/cov/unit build/cov/tarn-tw
	$(PY) tools/coverage.py

fuzz-build: build/fuzz/fuzz_compile build/fuzz/fuzz_vm

gen-report:
	$(PY) tools/gen_prog.py --report --n 5000 --write tools/GEN_COVERAGE.md

ref-sanity:
	$(RUN) $(PY) tools/ref_sanity.py

clean:
	$(RM) -r build

# libFuzzer harnesses (SPEC section 8): the whole runtime plus ASan, UBSan and a step limit.
FUZZ_CFLAGS = -O1 -g -fsanitize=fuzzer,address,undefined,float-cast-overflow -fno-sanitize-recover=all \
              -DTARN_STEP_LIMIT=1 -Isrc
build/fuzz/%: fuzz/%.c $(SRC) $(wildcard src/*.h)
	@mkdir -p build/fuzz
	$(CC) $(WARN) $(FUZZ_CFLAGS) fuzz/$*.c $(SRC) -o $@ -lm

# The same harnesses without sanitizers but with coverage counters, to replay a corpus and ask which lines of src/ it reaches
# (tools/fuzz_report.py --coverage).
build/fuzzcov/%: fuzz/%.c $(SRC) $(wildcard src/*.h)
	@mkdir -p build/fuzzcov
	$(CC) $(WARN) -O0 -g -fsanitize=fuzzer -fprofile-instr-generate -fcoverage-mapping -DTARN_STEP_LIMIT=1 -Isrc fuzz/$*.c $(SRC) -o $@ -lm

fuzz-cov-build: build/fuzzcov/fuzz_compile build/fuzzcov/fuzz_vm
