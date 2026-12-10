/* tw/main_tw.c: command line of `tarn-tw`, the tree-walking baseline (SPEC M8).
 *
 * tarn-tw FILE   (FILE = `-` reads stdin). Same exit codes as `tarn`: 0 ok, 64 usage, 65 syntax error, 66
 * unreadable file, 70 runtime error. The collector is switched off (D15) and the evaluation runs in a thread
 * with a 1 GiB stack, because every Tarn call is several nested C calls and nesting depth is a language limit.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../vm.h"
#include "ast.h"

static char* read_file(const char* path, size_t* len) {
  FILE* f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "tarn-tw: cannot open '%s'\n", path);
    return NULL;
  }
  size_t cap = 4096, n = 0;
  char* buf = (char*)malloc(cap);
  for (;;) {
    if (n == cap) {
      cap *= 2;
      buf = (char*)realloc(buf, cap);
      if (!buf) return NULL;
    }
    size_t got = fread(buf + n, 1, cap - n, f);
    if (got == 0) break;
    n += got;
  }
  int bad = ferror(f);
  if (f != stdin) fclose(f);
  if (bad) {
    fprintf(stderr, "tarn-tw: cannot read '%s'\n", path);
    free(buf);
    return NULL;
  }
  *len = n;
  return buf;
}

typedef struct {
  const char* src;
  size_t len;
  int code;
} Job;

static void* run_job(void* arg) {
  Job* j = (Job*)arg;
  ObjFunction* script = tw_parse(j->src, j->len);
  if (script == NULL) {
    j->code = 65;
    return NULL;
  }
  j->code = tw_run(script) == INTERPRET_OK ? 0 : 70;
  return NULL;
}

int main(int argc, char** argv) {
  if (argc != 2 || (argv[1][0] == '-' && argv[1][1] != '\0')) {
    fputs("usage: tarn-tw FILE\n", stderr);
    return 64;
  }
  size_t len = 0;
  char* src = read_file(argv[1], &len);
  if (!src) return 66;
  static char outbuf[1 << 16];
  setvbuf(stdout, outbuf, _IOFBF, sizeof outbuf);
  vm_init();
  vm.next_gc = (size_t)-1; /* D15: no collections */
  Job job = {src, len, 0};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_t th;
  size_t stack = (size_t)1 << 30;
  while (pthread_attr_setstacksize(&attr, stack) != 0 || pthread_create(&th, &attr, run_job, &job) != 0) {
    stack >>= 1;
    if (stack < ((size_t)16 << 20)) {
      fputs("tarn-tw: cannot start the evaluation thread\n", stderr);
      return 70;
    }
  }
  pthread_join(th, NULL);
  fflush(stdout);
  free(src);
  tw_free_ast();
  vm_free();
  return job.code;
}
