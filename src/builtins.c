/* builtins.c: print str len push pop join sub floor sqrt type_of clock error.
 *
 * A native is `bool fn(argc, args, &result)`; `args` points into the value
 * stack, so every argument stays reachable while the native allocates. A
 * native that fails calls vm_runtime_error (the line is the call's, because
 * the frame's ip is synced before any call) and returns false. Arity is
 * checked by the caller against min_args/max_args before the native runs.
 * Error texts are fixed by docs/ERRORS.md.
 */
#include "builtins.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include "memory.h"
#include "vm.h"

static ObjString* from_dbuf(void) { return copy_string(vm.dbuf.p, vm.dbuf.len); }

static bool is_int(Value v) { return IS_NUM(v) && isfinite(AS_NUM(v)) && AS_NUM(v) == floor(AS_NUM(v)); }

/* Display form of v into vm.dbuf; false (with the error raised) if it is too large. */
static bool display_to_dbuf(Value v) {
  vm.dbuf.len = 0;
  vm.display_overflow = false;
  display_value(&vm.dbuf, v, -1);
  if (vm.display_overflow) {
    vm_runtime_error("display form too large");
    return false;
  }
  return true;
}

static bool n_print(int argc, Value* args, Value* result) {
  for (int i = 0; i < argc; i++) {
    if (!display_to_dbuf(args[i])) return false;
    if (i) fputc(' ', vm.out);
    if (vm.dbuf.len) fwrite(vm.dbuf.p, 1, vm.dbuf.len, vm.out);
  }
  fputc('\n', vm.out);
  *result = NIL_VAL;
  return true;
}

static bool n_str(int argc, Value* args, Value* result) {
  (void)argc;
  if (!display_to_dbuf(args[0])) return false;
  *result = OBJ_VAL(from_dbuf());
  return true;
}

static bool n_len(int argc, Value* args, Value* result) {
  (void)argc;
  if (IS_STRING(args[0])) *result = NUM_VAL((double)AS_STRING(args[0])->length);
  else if (IS_LIST(args[0])) *result = NUM_VAL((double)AS_LIST(args[0])->count);
  else {
    vm_runtime_error("len() expects a string or list");
    return false;
  }
  return true;
}

static bool n_push(int argc, Value* args, Value* result) {
  (void)argc;
  if (!IS_LIST(args[0])) {
    vm_runtime_error("push() expects a list");
    return false;
  }
  list_append(AS_LIST(args[0]), args[1]);
  *result = NIL_VAL;
  return true;
}

static bool n_pop(int argc, Value* args, Value* result) {
  (void)argc;
  if (!IS_LIST(args[0])) {
    vm_runtime_error("pop() expects a list");
    return false;
  }
  ObjList* l = AS_LIST(args[0]);
  if (l->count == 0) {
    vm_runtime_error("pop from empty list");
    return false;
  }
  *result = l->items[--l->count];
  return true;
}

static bool n_join(int argc, Value* args, Value* result) {
  (void)argc;
  bool ok = IS_LIST(args[0]) && IS_STRING(args[1]);
  if (ok) {
    ObjList* l = AS_LIST(args[0]);
    for (int i = 0; i < l->count; i++) ok = ok && IS_STRING(l->items[i]);
  }
  if (!ok) {
    vm_runtime_error("join() expects a list of strings and a string");
    return false;
  }
  ObjList* l = AS_LIST(args[0]);
  ObjString* sep = AS_STRING(args[1]);
  size_t total = 0;
  for (int i = 0; i < l->count; i++) total += AS_STRING(l->items[i])->length;
  if (l->count > 1) total += sep->length * (size_t)(l->count - 1);
  ObjString* s = string_new(total); /* the list and separator stay rooted as arguments */
  size_t at = 0;
  for (int i = 0; i < l->count; i++) {
    if (i) {
      memcpy(s->chars + at, sep->chars, sep->length);
      at += sep->length;
    }
    ObjString* part = AS_STRING(l->items[i]);
    memcpy(s->chars + at, part->chars, part->length);
    at += part->length;
  }
  *result = OBJ_VAL(string_intern(s));
  return true;
}

static bool n_sub(int argc, Value* args, Value* result) {
  (void)argc;
  if (!IS_STRING(args[0]) || !is_int(args[1]) || !is_int(args[2])) {
    vm_runtime_error("sub() expects a string and integers");
    return false;
  }
  ObjString* s = AS_STRING(args[0]);
  double i = AS_NUM(args[1]);
  double j = AS_NUM(args[2]);
  if (!(i >= 0 && i <= j && j <= (double)s->length)) {
    vm_runtime_error("substring range out of bounds");
    return false;
  }
  *result = OBJ_VAL(copy_string(s->chars + (size_t)i, (size_t)(j - i)));
  return true;
}

static bool n_floor(int argc, Value* args, Value* result) {
  (void)argc;
  if (!IS_NUM(args[0])) {
    vm_runtime_error("floor() expects a number");
    return false;
  }
  double x = AS_NUM(args[0]);
  if (isfinite(x)) {
    x = floor(x);
    if (x == 0) x = 0.0; /* floor(-0.0) is 0 in the reference */
  }
  *result = NUM_VAL(x);
  return true;
}

static bool n_sqrt(int argc, Value* args, Value* result) {
  (void)argc;
  if (!IS_NUM(args[0])) {
    vm_runtime_error("sqrt() expects a number");
    return false;
  }
  if (AS_NUM(args[0]) < 0) {
    vm_runtime_error("sqrt of negative number");
    return false;
  }
  *result = NUM_VAL(sqrt(AS_NUM(args[0])));
  return true;
}

static bool n_type_of(int argc, Value* args, Value* result) {
  (void)argc;
  Value v = args[0];
  const char* name = "nil";
  switch (value_type(v)) {
    case VAL_NIL:
    case VAL_UNDEF: name = "nil"; break;
    case VAL_BOOL: name = "bool"; break;
    case VAL_NUM: name = "num"; break;
    case VAL_OBJ:
      switch (OBJ_TYPE(v)) {
        case OBJ_STRING: name = "str"; break;
        case OBJ_LIST: name = "list"; break;
        case OBJ_CLOSURE:
        case OBJ_NATIVE: name = "fn"; break;
        case OBJ_RECORD: name = "rec"; break;
        case OBJ_INSTANCE: *result = OBJ_VAL(AS_INSTANCE(v)->record->name); return true;
        default: name = "internal"; break;
      }
  }
  *result = OBJ_VAL(copy_string(name, strlen(name)));
  return true;
}

static bool n_clock(int argc, Value* args, Value* result) {
  (void)argc;
  (void)args;
  *result = NUM_VAL((double)clock() / (double)CLOCKS_PER_SEC);
  return true;
}

static bool n_error(int argc, Value* args, Value* result) {
  (void)argc;
  (void)result;
  if (!IS_STRING(args[0])) {
    vm_runtime_error("error() expects a string");
    return false;
  }
  vm_runtime_error_raw(AS_STRING(args[0])->chars, AS_STRING(args[0])->length);
  return false;
}

static void define_native(const char* name, NativeFn fn, int lo, int hi) {
  ObjString* s = copy_string(name, strlen(name));
  vm_push(OBJ_VAL(s));
  ObjNative* n = new_native(s, fn, lo, hi);
  vm_push(OBJ_VAL(n));
  int slot = vm_global_slot(s);
  vm.globals[slot] = OBJ_VAL(n);
  vm_pop();
  vm_pop();
}

void define_builtins(void) {
  define_native("print", n_print, 0, 255);
  define_native("str", n_str, 1, 1);
  define_native("len", n_len, 1, 1);
  define_native("push", n_push, 2, 2);
  define_native("pop", n_pop, 1, 1);
  define_native("join", n_join, 2, 2);
  define_native("sub", n_sub, 3, 3);
  define_native("floor", n_floor, 1, 1);
  define_native("sqrt", n_sqrt, 1, 1);
  define_native("type_of", n_type_of, 1, 1);
  define_native("clock", n_clock, 0, 0);
  define_native("error", n_error, 1, 1);
}
