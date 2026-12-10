/* fuzz_compile: libFuzzer target for the lexer and compiler.
 *
 * Input bytes are a Tarn source. Each execution starts a fresh VM, compiles,
 * and frees everything, so LeakSanitizer sees every leak and ASan every
 * overread (the buffer is exactly `size` bytes: the lexer must use its end
 * pointer). Inputs whose length is divisible by 4 run with --gc-stress
 * semantics, so collections happen *during* compilation (the compiler chain
 * and the constants being built are the roots under test). The heap limit
 * turns an out-of-memory condition into a clean unwind.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>

#include "compiler.h"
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
  vm.gc_stress = (size % 4) == 0;
  vm.heap_limit = (size_t)256 << 20;
  jmp_buf jb;
  vm.oom_jmp = &jb;
  if (setjmp(jb) == 0) compile(data ? (const char*)data : empty, size);
  vm_free();
  return 0;
}
