/* main.c: command line of `tarn`.
 *
 * tarn [--dis] [--trace] [--gc-stress] [--gc-log] [--stats] [--heap-limit-mb N] FILE
 * FILE = `-` reads stdin. Exit codes: 0 ok, 64 usage, 65 syntax error,
 * 66 unreadable file, 70 runtime error (SPEC D8). stdout gets a large buffer
 * and is flushed before any error text is written, so program output and
 * error output never interleave differently from the reference.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "debug.h"
#include "vm.h"

static void usage(void) {
  fputs("usage: tarn [--dis] [--trace] [--gc-stress] [--gc-log] [--stats] [--heap-limit-mb N] FILE\n", stderr);
}

static char* read_file(const char* path, size_t* len) {
  FILE* f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "tarn: cannot open '%s'\n", path);
    return NULL;
  }
  size_t cap = 4096, n = 0;
  char* buf = (char*)malloc(cap);
  for (;;) {
    if (n == cap) {
      cap *= 2;
      char* nb = (char*)realloc(buf, cap);
      if (!nb) {
        free(buf);
        fprintf(stderr, "tarn: out of memory\n");
        return NULL;
      }
      buf = nb;
    }
    size_t got = fread(buf + n, 1, cap - n, f);
    if (got == 0) break;
    n += got;
  }
  if (ferror(f)) {
    fprintf(stderr, "tarn: cannot read '%s'\n", path);
    free(buf);
    if (f != stdin) fclose(f);
    return NULL;
  }
  if (f != stdin) fclose(f);
  *len = n;
  return buf;
}

int main(int argc, char** argv) {
  bool dis = false, stats = false, gc_stress = false, gc_log = false, trace = false;
  size_t heap_mb = 0;
  const char* path = NULL;
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (strcmp(a, "--dis") == 0) dis = true;
    else if (strcmp(a, "--trace") == 0) trace = true;
    else if (strcmp(a, "--gc-stress") == 0) gc_stress = true;
    else if (strcmp(a, "--gc-log") == 0) gc_log = true;
    else if (strcmp(a, "--stats") == 0) stats = true;
    else if (strcmp(a, "--heap-limit-mb") == 0 && i + 1 < argc) heap_mb = (size_t)strtoul(argv[++i], NULL, 10);
    else if (a[0] == '-' && a[1] != '\0') {
      usage();
      return 64;
    } else if (path == NULL) path = a;
    else {
      usage();
      return 64;
    }
  }
  if (path == NULL) {
    usage();
    return 64;
  }
  if (trace && !TARN_TRACE) {
    fputs("tarn: this build has no --trace (use the debug build)\n", stderr);
    return 64;
  }
  size_t len = 0;
  char* src = read_file(path, &len);
  if (!src) return 66;

  static char outbuf[1 << 16];
  setvbuf(stdout, outbuf, _IOFBF, sizeof outbuf);
  vm_init();
  vm.gc_stress = gc_stress;
  vm.gc_log = gc_log;
  vm.trace = trace;
  vm.heap_limit = heap_mb << 20;
  int code = 0;
  if (dis) {
    ObjFunction* f = compile(src, len);
    if (f == NULL) code = 65;
    else disassemble_function(f, stdout);
  } else {
    InterpretResult r = vm_interpret(src, len);
    code = r == INTERPRET_COMPILE_ERROR ? 65 : r == INTERPRET_RUNTIME_ERROR ? 70 : 0;
  }
  fflush(stdout);
  if (stats) vm_print_stats(stderr);
  free(src);
  vm_free();
  return code;
}
