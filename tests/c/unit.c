/* Unit tests of the C runtime (plain asserts, no framework).
 *
 *   unit            run every test with the normal collector
 *   unit --stress   run them with --gc-stress semantics (collect before every allocation)
 *
 * What is covered: table (insert, overwrite, delete, tombstone reuse, growth,
 * find_string), string interning (identity, embedded NUL), chunk line table,
 * number formatting, the lexer, value equality, GC (random object graphs,
 * cycles, weak intern table, bounded heap under garbage, no leak after
 * vm_free, record shape ids, heap-limit unwind) and a few whole programs.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "lexer.h"
#include "memory.h"
#include "object.h"
#include "vm.h"

static int failures = 0, checks = 0;
static bool stress = false;

#define CHECK(cond)                                                          \
  do {                                                                       \
    checks++;                                                                \
    if (!(cond)) {                                                           \
      failures++;                                                            \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
    }                                                                        \
  } while (0)

static void begin(void) {
  vm_init();
  vm.gc_stress = stress;
}

/* After vm_free every byte the runtime allocated must have been returned. */
static void end(void) {
  vm_free();
  CHECK(vm.bytes_allocated == 0);
}

static char* run_capture(const char* src, int* code, char** err_out) {
  char* out = NULL;
  char* err = NULL;
  size_t outlen = 0, errlen = 0;
  vm.out = open_memstream(&out, &outlen);
  vm.errout = open_memstream(&err, &errlen);
  InterpretResult r = vm_interpret(src, strlen(src));
  fclose(vm.out);
  fclose(vm.errout);
  vm.out = stdout;
  vm.errout = stderr;
  *code = r == INTERPRET_OK ? 0 : r == INTERPRET_COMPILE_ERROR ? 65 : 70;
  if (err_out) *err_out = err;
  else free(err);
  return out;
}

static void expect_program(const char* src, const char* want_out, int want_code, const char* want_err_prefix) {
  begin();
  int code;
  char* err;
  char* out = run_capture(src, &code, &err);
  CHECK(code == want_code);
  CHECK(strcmp(out, want_out) == 0);
  if (strcmp(out, want_out) != 0) fprintf(stderr, "  got stdout: %s\n", out);
  if (want_err_prefix) {
    CHECK(strncmp(err, want_err_prefix, strlen(want_err_prefix)) == 0);
    if (strncmp(err, want_err_prefix, strlen(want_err_prefix)) != 0) fprintf(stderr, "  got stderr: %s\n", err);
  }
  free(out);
  free(err);
  end();
}

/* ---------------------------------------------------------------- table */

static void test_table(void) {
  begin();
  Table t;
  table_init(&t);
  enum { N = 500 };
  ObjString* keys[N];
  for (int i = 0; i < N; i++) {
    char b[16];
    int n = snprintf(b, sizeof b, "key%d", i);
    keys[i] = copy_string(b, (size_t)n);
    vm_push(OBJ_VAL(keys[i])); /* keep alive: the intern table is weak */
  }
  for (int i = 0; i < N; i++) CHECK(table_set(&t, keys[i], NUM_VAL(i)));
  for (int i = 0; i < N; i++) {
    Value v;
    CHECK(table_get(&t, keys[i], &v) && AS_NUM(v) == i);
  }
  CHECK(!table_set(&t, keys[7], NUM_VAL(-7))); /* overwrite: not new */
  Value v;
  CHECK(table_get(&t, keys[7], &v) && AS_NUM(v) == -7);
  for (int i = 0; i < N; i += 2) CHECK(table_delete(&t, keys[i]));
  CHECK(!table_delete(&t, keys[0]));
  for (int i = 0; i < N; i++) CHECK(table_get(&t, keys[i], &v) == (i % 2 == 1));
  for (int i = 0; i < N; i += 2) CHECK(table_set(&t, keys[i], NUM_VAL(i))); /* tombstones reused or skipped */
  for (int i = 0; i < N; i++) CHECK(table_get(&t, keys[i], &v));
  CHECK(table_find_string(&t, "key42", 5, hash_bytes("key42", 5)) == keys[42]);
  CHECK(table_find_string(&t, "nokey", 5, hash_bytes("nokey", 5)) == NULL);
  table_free(&t);
  vm.sp = vm.stack;
  end();
}

/* ---------------------------------------------------------------- strings */

/* The hash indexes tables by its low bits: short keys, long keys that differ in one byte, and numbered keys must
 * spread over the buckets (longest chain in a table with load factor 1/2 stays small). */
static void test_hash_spread(void) {
  enum { N = 1 << 16, M = 1 << 17 };
  static unsigned bucket[M];
  char key[64];
  for (int pass = 0; pass < 3; pass++) {
    memset(bucket, 0, sizeof bucket);
    unsigned worst = 0;
    for (int i = 0; i < N; i++) {
      int len;
      if (pass == 0) len = snprintf(key, sizeof key, "k%d", i);
      else if (pass == 1) len = snprintf(key, sizeof key, "%d_the_quick_brown_fox_jumps_over_the_lazy_dog", i);
      else {
        memset(key, 'x', 40);
        key[i % 40] = (char)('a' + i % 26);
        key[(i / 40) % 40] = (char)('A' + (i / 7) % 26);
        len = 40;
        if (i >= 40 * 26) break;
      }
      unsigned b = hash_bytes(key, (size_t)len) & (M - 1);
      if (++bucket[b] > worst) worst = bucket[b];
    }
    CHECK(worst <= 12);
  }
  CHECK(hash_bytes("abc", 3) != hash_bytes("abc\0", 4));
  CHECK(hash_bytes("", 0) != hash_bytes("\0", 1));
}

static void test_intern(void) {
  begin();
  ObjString* a = copy_string("hello", 5);
  vm_push(OBJ_VAL(a));
  ObjString* b = copy_string("hello", 5);
  CHECK(a == b); /* one object per content */
  ObjString* c = copy_string("hellO", 5);
  vm_push(OBJ_VAL(c));
  CHECK(a != c);
  ObjString* z1 = copy_string("a\0b", 3);
  vm_push(OBJ_VAL(z1));
  ObjString* z2 = copy_string("a\0c", 3);
  vm_push(OBJ_VAL(z2));
  CHECK(z1 != z2 && z1->length == 3 && z2->length == 3); /* NUL bytes are ordinary bytes */
  ObjString* e1 = copy_string("", 0);
  CHECK(e1 == copy_string(NULL, 0) && e1->length == 0);
  /* string_new + string_intern frees the duplicate and returns the existing one */
  ObjString* d = string_new(5);
  memcpy(d->chars, "hello", 5);
  CHECK(string_intern(d) == a);
  CHECK(a->hash == hash_bytes("hello", 5));
  CHECK(hash_bytes("a", 1) == hash_bytes("a\0", 1)); /* only `length` bytes are read */
  vm.sp = vm.stack;
  end();
}

/* ---------------------------------------------------------------- chunk */

static void test_chunk(void) {
  begin();
  Chunk c;
  chunk_init(&c);
  for (int i = 0; i < 10; i++) chunk_write(&c, OP_NIL, 1);
  for (int i = 0; i < 3; i++) chunk_write(&c, OP_POP, 7);
  chunk_write(&c, OP_RET, 1);
  CHECK(c.count == 14);
  CHECK(c.line_count == 3); /* run-length encoded: 1x10, 7x3, 1x1 */
  CHECK(line_at(&c, 0) == 1 && line_at(&c, 9) == 1 && line_at(&c, 10) == 7 && line_at(&c, 12) == 7);
  CHECK(line_at(&c, 13) == 1);
  int k = chunk_add_constant(&c, NUM_VAL(3.5));
  CHECK(k == 0 && AS_NUM(c.constants.values[0]) == 3.5);
  chunk_free(&c);
  end();
}

/* ---------------------------------------------------------------- numbers and values */

static void test_numbers(void) {
  char b[32];
  fmt_num(3, b); CHECK(strcmp(b, "3") == 0);
  fmt_num(-0.0, b); CHECK(strcmp(b, "0") == 0);
  fmt_num(0.1, b); CHECK(strcmp(b, "0.1") == 0);
  fmt_num(1.0 / 3, b); CHECK(strcmp(b, "0.3333333333333333") == 0);
  fmt_num(1e15, b); CHECK(strcmp(b, "1e+15") == 0);
  fmt_num(123456789012345.0, b); CHECK(strcmp(b, "123456789012345") == 0);
  fmt_num(1e-7, b); CHECK(strcmp(b, "1e-07") == 0);
  fmt_num(NAN, b); CHECK(strcmp(b, "nan") == 0);
  fmt_num(-INFINITY, b); CHECK(strcmp(b, "-inf") == 0);
  fmt_num(0.1 + 0.2, b); CHECK(strcmp(b, "0.30000000000000004") == 0);
  /* the hand-written integer path must print exactly what "%.0f" prints */
  uint64_t r = 0x2545F4914F6CDD1Dull;
  for (int k = -3000; k < 200000; k++) {
    r ^= r << 13, r ^= r >> 7, r ^= r << 17;
    double x = k < 3000 ? (double)k : (double)(int64_t)(r % 2000000000000000ull) - 1000000000000000.0;
    if (x >= 1e15 || x <= -1e15 || x == 0) continue;
    char want[32];
    snprintf(want, sizeof want, "%.0f", x);
    fmt_num(x, b);
    CHECK(strcmp(b, want) == 0);
  }
  fmt_num(999999999999999.0, b); CHECK(strcmp(b, "999999999999999") == 0);
  fmt_num(-999999999999999.0, b); CHECK(strcmp(b, "-999999999999999") == 0);
  CHECK(values_equal(NUM_VAL(1), NUM_VAL(1)));
  CHECK(!values_equal(NUM_VAL(NAN), NUM_VAL(NAN)));
  CHECK(!values_equal(NIL_VAL, BOOL_VAL(false)));
  CHECK(!values_equal(BOOL_VAL(false), NUM_VAL(0)));
  CHECK(IS_FALSY(NIL_VAL) && IS_FALSY(BOOL_VAL(false)) && !IS_FALSY(NUM_VAL(0)));
}

/* tarn_fmod must agree with fmod bit for bit (also the sign of a zero result), whichever path it takes. */
static void test_fmod(void) {
  uint64_t x = 88172645463325252ull;
  double specials[] = {0.5, -0.5, 1, -1, 2, -2, 3, 7, -7, 1e15, -1e15, 9007199254740991.0, -9007199254740991.0,
                       9007199254740992.0, 9007199254740993.0, 1e300, -1e300, 0.1, 123456.789, 4503599627370496.0};
  int n = (int)(sizeof specials / sizeof specials[0]);
  for (int i = 0; i < n; i++)
    for (int j = 0; j < n; j++) {
      double a = specials[i], b = specials[j];
      double want = fmod(a, b), got = tarn_fmod(a, b);
      CHECK(memcmp(&want, &got, sizeof want) == 0);
    }
  for (int k = 0; k < 200000; k++) {
    x ^= x << 13, x ^= x >> 7, x ^= x << 17; /* xorshift64 */
    uint64_t y = x * 0x9E3779B97F4A7C15ull;
    double a = (double)(int64_t)(x >> (x & 31)) * ((x & 1) ? 1 : -1);
    double b = (double)(int64_t)((y >> (y & 31)) | 1) * ((y & 1) ? 1 : -1);
    if (k % 7 == 0) a += 0.5;
    if (k % 11 == 0) b *= 0.25;
    double want = fmod(a, b), got = tarn_fmod(a, b);
    CHECK(memcmp(&want, &got, sizeof want) == 0);
  }
}

/* Value round trips; the interesting cases are the ones a NaN-boxed uint64_t could confuse: the
 * hardware NaNs, infinities, -0, denormals, the largest finite double and pointers (TARN_NANBOX=1). */
static void test_values(void) {
  begin();
  double nums[] = {0.0, -0.0, 1.0, -1.0, 0.1, 1e308, -1e308, 5e-324, 2.2250738585072014e-308, INFINITY, -INFINITY,
                   9007199254740993.0, 123456.789};
  for (size_t i = 0; i < sizeof nums / sizeof nums[0]; i++) {
    Value v = NUM_VAL(nums[i]);
    CHECK(IS_NUM(v) && !IS_OBJ(v) && !IS_NIL(v) && !IS_BOOL(v) && !IS_UNDEF(v));
    CHECK(memcmp(&(double){AS_NUM(v)}, &nums[i], sizeof(double)) == 0);
    CHECK(value_type(v) == VAL_NUM);
  }
  volatile double zero = 0.0, inf = INFINITY;
  double nans[] = {zero / zero, -(zero / zero), inf - inf, inf * zero, fmod(inf, 3.0), sqrt(-1.0), NAN, -NAN};
  for (size_t i = 0; i < sizeof nans / sizeof nans[0]; i++) {
    Value v = NUM_VAL(nans[i]);
    CHECK(IS_NUM(v) && !IS_OBJ(v) && !IS_NIL(v) && !IS_BOOL(v) && !IS_UNDEF(v));
    CHECK(AS_NUM(v) != AS_NUM(v));
  }
  CHECK(IS_NIL(NIL_VAL) && !IS_NUM(NIL_VAL) && !IS_BOOL(NIL_VAL) && value_type(NIL_VAL) == VAL_NIL);
  CHECK(IS_BOOL(BOOL_VAL(true)) && IS_BOOL(BOOL_VAL(false)) && AS_BOOL(BOOL_VAL(true)) && !AS_BOOL(BOOL_VAL(false)));
  CHECK(!IS_NUM(BOOL_VAL(true)) && !IS_OBJ(BOOL_VAL(false)) && !IS_NIL(BOOL_VAL(false)));
  CHECK(IS_UNDEF(UNDEF_VAL) && value_type(UNDEF_VAL) == VAL_UNDEF && !IS_NIL(UNDEF_VAL));
  CHECK(values_equal(BOOL_VAL(true), BOOL_VAL(true)) && !values_equal(BOOL_VAL(true), BOOL_VAL(false)));
  CHECK(values_equal(NUM_VAL(0.0), NUM_VAL(-0.0)));
  CHECK(!values_equal(NUM_VAL(1), BOOL_VAL(true)) && !values_equal(NIL_VAL, NUM_VAL(0)));
  ObjString* s = copy_string("abc", 3);
  vm_push(OBJ_VAL(s));
  Value sv = OBJ_VAL(s);
  CHECK(IS_OBJ(sv) && !IS_NUM(sv) && !IS_NIL(sv) && !IS_BOOL(sv) && AS_OBJ(sv) == (Obj*)s && value_type(sv) == VAL_OBJ);
  CHECK(values_equal(sv, OBJ_VAL(copy_string("abc", 3))));
  vm_pop();
  end();
}

static void test_lexer(void) {
  const char* src = "let x = 0..10; # c\n\"a\\n\" 1.5e3 != =>";
  Lexer lx;
  lexer_init(&lx, src, strlen(src));
  TokenType want[] = {T_LET, T_IDENT, T_ASSIGN, T_NUMBER, T_DOTDOT, T_NUMBER, T_SEMI, T_STRING, T_NUMBER, T_NE, T_ARROW, T_EOF};
  for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) CHECK(scan_token(&lx).type == want[i]);
  Token t = scan_token(&lx);
  CHECK(t.type == T_EOF && t.line == 2);
  lexer_init(&lx, "12abc", 5);
  t = scan_token(&lx);
  CHECK(t.type == T_ERROR && strcmp(lx.errbuf, "malformed number") == 0);
  lexer_init(&lx, "a\0b", 3); /* NUL is an ordinary unexpected byte, not the end */
  CHECK(scan_token(&lx).type == T_IDENT);
  t = scan_token(&lx);
  CHECK(t.type == T_ERROR && strcmp(lx.errbuf, "unexpected byte 0x00") == 0);
}

/* ---------------------------------------------------------------- garbage collector */

static unsigned rng_state = 12345;
static unsigned rnd(void) {
  rng_state = rng_state * 1664525u + 1013904223u;
  return rng_state >> 8;
}

static int count_objects(void) {
  int n = 0;
  for (Obj* o = vm.objects; o; o = o->next) n++;
  return n;
}

/* Random graph of lists (with cycles); keep a random subset reachable and check that exactly the
 * reachable lists survive a collection. */
static void test_gc_random_graphs(void) {
  for (int round = 0; round < 20; round++) {
    begin();
    int base = count_objects();
    enum { N = 60 };
    ObjList* nodes[N];
    ObjList* holder = new_list();
    vm_push(OBJ_VAL(holder)); /* root: holds the live nodes */
    for (int i = 0; i < N; i++) {
      nodes[i] = new_list();
      vm_push(OBJ_VAL(nodes[i]));
      for (int e = 0; e < 3; e++) list_append(nodes[i], OBJ_VAL(nodes[rnd() % (unsigned)(i + 1)])); /* edges to older nodes and itself */
      list_append(holder, OBJ_VAL(nodes[i])); /* everything is reachable for now */
      vm_pop(); /* only after the append: it allocates, and the node must stay rooted until then */
    }
    /* decide the roots: keep nodes whose index is chosen, drop the rest from the holder */
    bool keep[N];
    ObjList* roots = new_list();
    vm_push(OBJ_VAL(roots));
    for (int i = 0; i < N; i++) {
      keep[i] = rnd() % 4 == 0;
      if (keep[i]) list_append(roots, OBJ_VAL(nodes[i]));
    }
    holder->count = 0; /* drop the holder's references: only `roots` keeps nodes alive */
    /* expected live set: closure of kept nodes under edges */
    bool live[N] = {false};
    bool changed = true;
    for (int i = 0; i < N; i++) live[i] = keep[i];
    while (changed) {
      changed = false;
      for (int i = 0; i < N; i++) {
        if (!live[i]) continue;
        for (int e = 0; e < nodes[i]->count; e++) {
          ObjList* t = AS_LIST(nodes[i]->items[e]);
          for (int j = 0; j < N; j++)
            if (nodes[j] == t && !live[j]) live[j] = changed = true;
        }
      }
    }
    int expect = 0;
    for (int i = 0; i < N; i++) expect += live[i];
    collect_garbage();
    int survivors = count_objects() - base - 2; /* minus holder and roots */
    CHECK(survivors == expect);
    vm.sp = vm.stack;
    end();
  }
}

static void test_gc_weak_strings(void) {
  begin();
  int before = vm.strings.count;
  ObjString* keep = copy_string("keep me", 7);
  vm_push(OBJ_VAL(keep));
  for (int i = 0; i < 100; i++) {
    char b[32];
    int n = snprintf(b, sizeof b, "temp string %d", i);
    copy_string(b, (size_t)n);
  }
  collect_garbage();
  /* the unreferenced strings are gone from the intern table, the referenced one is still found */
  int alive = 0;
  for (int i = 0; i < vm.strings.capacity; i++)
    if (vm.strings.entries[i].key) alive++;
  CHECK(alive == before + 1);
  CHECK(copy_string("keep me", 7) == keep);
  vm.sp = vm.stack;
  end();
}

static void test_gc_bounded_heap(void) {
  begin();
  vm.gc_stress = false; /* measuring the normal policy */
  int code;
  char* err;
  /* 40 MB of string garbage: each iteration builds a 40 KB string and drops it */
  char* out = run_capture(
      "let s = \"x\"; for i in 0..14 { s = s + s; }\n"
      "let n = 0; for i in 0..1000 { let t = s + str(i); n = n + len(t); }\n"
      "print(n > 0);\n",
      &code, &err);
  CHECK(code == 0);
  CHECK(strcmp(out, "true\n") == 0);
  CHECK(vm.gc_runs > 0);
  CHECK(vm.max_bytes < 6u * GC_FIRST_THRESHOLD); /* bounded: far below the 16 MB allocated in total */
  CHECK(vm.gc_freed > 10u * GC_FIRST_THRESHOLD);
  free(out);
  free(err);
  end();
}

static void test_shape_ids(void) {
  /* D18: a record declared in a loop gets a new shape id each time, even when the address is reused */
  begin();
  uint32_t first = 0, prev = 0;
  for (int i = 0; i < 50; i++) {
    ObjString* n = copy_string("R", 1);
    vm_push(OBJ_VAL(n));
    ObjRecord* r = new_record(n);
    if (i == 0) first = r->shape_id;
    CHECK(r->shape_id > prev);
    prev = r->shape_id;
    vm_pop();
    collect_garbage(); /* frees r; the next allocation may reuse its address */
  }
  CHECK(prev == first + 49);
  end();
}

static void test_heap_limit(void) {
  begin();
  vm.heap_limit = 4u << 20;
  jmp_buf jb;
  vm.oom_jmp = &jb;
  bool hit = false;
  if (setjmp(jb) == 0) {
    const char* prog = "let s = \"x\"; while true { s = s + s; }";
    vm_interpret(prog, strlen(prog));
  } else {
    hit = true;
  }
  CHECK(hit);
  vm.oom_jmp = NULL;
  vm.heap_limit = 0;
  end(); /* nothing leaks after the unwind */
}

/* ---------------------------------------------------------------- whole programs */

static void test_programs(void) {
  expect_program("print(1 + 2 * 3, \"a\" + \"b\", [1, [2, \"x\"]]);", "7 ab [1, [2, \"x\"]]\n", 0, NULL);
  expect_program("fn mk() { let n = 0; return fn() { n = n + 1; return n; }; }\n"
                 "let a = mk(); let b = mk(); a(); a(); print(a(), b());",
                 "3 1\n", 0, NULL);
  expect_program("let fs = []; for i in 0..3 { push(fs, fn() { return i; }); }\n"
                 "print(fs[0](), fs[1](), fs[2]());",
                 "0 1 2\n", 0, NULL);
  expect_program("rec P(x, y) { fn sum(self) { return self.x + self.y; } }\n"
                 "let p = P(3, 4); p.x = 10; print(p.sum(), p);",
                 "14 P(10, 4)\n", 0, NULL);
  expect_program("fn f(xs) { match xs { [] => { return 0; } [h, ..t] => { return h + f(t); } } }\n"
                 "print(f([1, 2, 3, 4]));",
                 "10\n", 0, NULL);
  /* a guard that captures a binding and fails must not leave a dangling open upvalue */
  expect_program("let fs = [];\n"
                 "match [1, 2] { [a, b] if push(fs, fn() { return a + b; }) == 5 => { print(\"no\"); }\n"
                 "               [c, d] => { print(c, d); } }\n"
                 "let x = 100; let y = 200; print(fs[0]());",
                 "1 2\n3\n", 0, NULL);
  expect_program("print(1 +", "", 65, "[line 1] syntax error at end: expected expression");
  expect_program("let a = [1]; a[3];", "", 70, "runtime error: index out of range\n  [line 1] in <script>");
  expect_program("fn f() { f(); } f();", "", 70, "runtime error: stack overflow");
  expect_program("error(\"a\\0b\");", "", 70, "runtime error: a");
  expect_program("print(\"\\x41\\n\\t\", sub(\"hello\", 1, 3), join([\"a\", \"b\"], \"-\"), type_of(1), floor(-0.5));",
                 "A\n\t el a-b num -1\n", 0, NULL);
}

int main(int argc, char** argv) {
  for (int i = 1; i < argc; i++)
    if (strcmp(argv[i], "--stress") == 0) stress = true;
  test_table();
  test_hash_spread();
  test_intern();
  test_chunk();
  test_numbers();
  test_values();
  test_fmod();
  test_lexer();
  test_gc_random_graphs();
  test_gc_weak_strings();
  test_gc_bounded_heap();
  test_shape_ids();
  test_heap_limit();
  test_programs();
  printf("unit%s: %d checks, %d failures\n", stress ? " --stress" : "", checks, failures);
  return failures ? 1 : 0;
}
