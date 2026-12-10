/* fuzz_vm: libFuzzer target for the whole pipeline (compile, then run).
 *
 * Bounds that keep one execution short and memory-safe to test: at most
 * 200000 instructions, 20000 in gc-stress mode (TARN_STEP_LIMIT build), 64 MB heap, a 16 MB cap on the
 * display form of one value, output to /dev/null. Inputs whose length is
 * divisible by 8 also run with --gc-stress semantics.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>

#include "vm.h"

static FILE* sink;

int LLVMFuzzerInitialize(int* argc, char*** argv) {
  (void)argc;
  (void)argv;
  sink = fopen("/dev/null", "w");
  return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static const char empty[1] = {0};
  vm_init();
  vm.out = sink;
  vm.errout = sink;
  vm.gc_stress = (size % 8) == 0;
  vm.heap_limit = (size_t)64 << 20;
  /* stress mode collects before every allocation, so a program that keeps allocating costs
   * O(live objects) per step (a 184-byte input took 12 s at 200000 steps); a smaller budget keeps
   * an execution under a second. */
  vm.max_steps = vm.gc_stress ? 20000 : 200000;
  vm.display_limit = (size_t)16 << 20;
  jmp_buf jb;
  vm.oom_jmp = &jb;
  if (setjmp(jb) == 0) vm_interpret(data ? (const char*)data : empty, size);
  vm_free();
  return 0;
}
