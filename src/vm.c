/* vm.c: the stack machine.
 *
 * run() is one `for (;;) switch (op)` loop. `ip` and `frame` are cached in
 * locals; `frame->ip` is written back before anything that can fail or call,
 * which is what makes error lines and the call trace correct. The value stack
 * is vm.sp-based and shared by all frames; a function declares how many slots
 * it can need (compiler.c) and push_frame refuses a call that would not fit,
 * so the loop itself never checks for overflow.
 * Evaluation order is the contract of DESIGN.md section 5: operands are
 * evaluated before the checks of the operation, errors name the line of the
 * instruction (the token that introduced the operation).
 * GC rule: operands stay on the stack until the result exists (concatenation,
 * list slices, instances), so every allocation here is safe.
 */
#include "vm.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "builtins.h"
#include "compiler.h"
#include "debug.h"
#include "memory.h"

VM vm;

/* ------------------------------------------------------------------ setup */

void vm_push(Value v) { *vm.sp++ = v; }
Value vm_pop(void) { return *--vm.sp; }

void vm_init(void) {
  vm.sp = vm.stack;
  vm.frame_count = 0;
  vm.global_count = 0;
  table_init(&vm.global_index);
  table_init(&vm.strings);
  vm.open_upvalues = NULL;
  vm.objects = NULL;
  vm.bytes_allocated = 0;
  vm.next_gc = GC_FIRST_THRESHOLD;
  vm.max_bytes = 0;
  vm.gray_stack = NULL;
  vm.gray_count = vm.gray_capacity = 0;
  vm.collecting = false;
  vm.next_shape_id = 1;
  vm.gc_runs = vm.gc_freed = vm.gc_ns = 0;
  vm.gc_stress = vm.gc_log = vm.trace = false;
  vm.heap_limit = 0;
  vm.max_steps = vm.steps = 0;
  vm.out = stdout;
  vm.errout = stderr;
  vm.oom_jmp = NULL;
  vm.dbuf.p = NULL;
  vm.dbuf.len = vm.dbuf.cap = 0;
  vm.display_limit = (size_t)1 << 30;
  vm.display_overflow = false;
  define_builtins();
}

void vm_free(void) {
  free_objects();
  table_free(&vm.strings);
  table_free(&vm.global_index);
  buf_free(&vm.dbuf);
  compiler_release();
  vm.sp = vm.stack;
  vm.frame_count = 0;
  vm.open_upvalues = NULL;
  vm.global_count = 0;
}

int vm_global_slot(ObjString* name) {
  Value v;
  if (table_get(&vm.global_index, name, &v)) return (int)AS_NUM(v);
  if (vm.global_count >= GLOBALS_MAX) return -1;
  int slot = vm.global_count;
  vm_push(OBJ_VAL(name)); /* table_set may collect and the intern table is weak */
  table_set(&vm.global_index, name, NUM_VAL(slot));
  vm.global_names[slot] = name;
  vm.globals[slot] = UNDEF_VAL;
  vm.global_count++;
  vm_pop();
  return slot;
}

void vm_print_stats(FILE* f) {
  fprintf(f, "gc: %llu collections, %llu bytes freed, %.3f ms; heap now %zu bytes, peak %zu, next gc at %zu\n",
          (unsigned long long)vm.gc_runs, (unsigned long long)vm.gc_freed, (double)vm.gc_ns / 1e6, vm.bytes_allocated,
          vm.max_bytes, vm.next_gc);
}

/* ------------------------------------------------------------------ errors */

void vm_runtime_error_raw(const char* msg, size_t len) {
  fflush(vm.out);
  fputs("runtime error: ", vm.errout);
  fwrite(msg, 1, len, vm.errout);
  fputc('\n', vm.errout);
  for (int i = vm.frame_count - 1; i >= 0; i--) {
    CallFrame* f = &vm.frames[i];
    ObjFunction* fn = f->closure->function;
    int line = line_at(&fn->chunk, (int)(f->ip - fn->chunk.code) - 1);
    if (i == 0) {
      fprintf(vm.errout, "  [line %d] in <script>\n", line);
    } else if (fn->name) {
      fprintf(vm.errout, "  [line %d] in ", line);
      fwrite(fn->name->chars, 1, fn->name->length, vm.errout);
      fputs("()\n", vm.errout);
    } else {
      fprintf(vm.errout, "  [line %d] in <anonymous>()\n", line);
    }
  }
  fflush(vm.errout);
  vm.sp = vm.stack;
  vm.frame_count = 0;
  vm.open_upvalues = NULL;
}

void vm_runtime_error(const char* fmt, ...) {
  char small[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(small, sizeof small, fmt, ap);
  va_end(ap);
  if (n < (int)sizeof small) {
    vm_runtime_error_raw(small, (size_t)n);
    return;
  }
  char* big = (char*)malloc((size_t)n + 1);
  if (!big) {
    vm_runtime_error_raw(small, sizeof small - 1);
    return;
  }
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  vm_runtime_error_raw(big, (size_t)n);
  free(big);
}

/* ------------------------------------------------------------------ calls */

static bool push_frame(ObjClosure* c, Value* slots, Value* ret_sp) {
  ObjFunction* f = c->function;
  /* FRAMES_MAX frames besides the script (D11); checked after the arity check (D26) */
  if (vm.frame_count - 1 >= FRAMES_MAX || slots + f->max_stack > vm.stack + STACK_MAX) {
    vm_runtime_error("stack overflow");
    return false;
  }
  CallFrame* fr = &vm.frames[vm.frame_count++];
  fr->closure = c;
  fr->ip = f->chunk.code;
  fr->slots = slots;
  fr->ret_sp = ret_sp;
  return true;
}

static bool call_value(Value callee, int argc) {
  if (IS_OBJ(callee)) {
    switch (OBJ_TYPE(callee)) {
      case OBJ_CLOSURE: {
        ObjClosure* c = AS_CLOSURE(callee);
        if (argc != c->function->arity) {
          vm_runtime_error("expected %d arguments but got %d", c->function->arity, argc);
          return false;
        }
        return push_frame(c, vm.sp - argc, vm.sp - argc - 1);
      }
      case OBJ_NATIVE: {
        ObjNative* n = AS_NATIVE(callee);
        if (argc < n->min_args || argc > n->max_args) {
          vm_runtime_error("expected %d arguments but got %d", n->min_args, argc);
          return false;
        }
        Value result = NIL_VAL;
        if (!n->fn(argc, vm.sp - argc, &result)) return false;
        vm.sp -= argc + 1;
        vm_push(result);
        return true;
      }
      case OBJ_RECORD: {
        ObjRecord* r = AS_RECORD(callee);
        if (argc != r->nfields) {
          vm_runtime_error("expected %d arguments but got %d", r->nfields, argc);
          return false;
        }
        ObjInstance* in = new_instance(r); /* the arguments stay rooted on the stack */
        for (int i = 0; i < argc; i++) in->fields[i] = vm.sp[-argc + i];
        vm.sp -= argc + 1;
        vm_push(OBJ_VAL(in));
        return true;
      }
      default: break;
    }
  }
  vm_runtime_error("can only call functions and records");
  return false;
}

/* recv.name(args): a method gets the receiver as its slot 0; a field holding a
 * function is called as an ordinary function and the receiver is dropped. */
static bool invoke(ObjString* name, int argc) {
  Value recv = vm.sp[-argc - 1];
  if (!IS_INSTANCE(recv)) {
    vm_runtime_error("only record instances have fields");
    return false;
  }
  ObjInstance* in = AS_INSTANCE(recv);
  Value v;
  if (table_get(&in->record->methods, name, &v)) {
    ObjClosure* c = AS_CLOSURE(v);
    if (argc + 1 != c->function->arity) {
      vm_runtime_error("expected %d arguments but got %d", c->function->arity - 1, argc);
      return false;
    }
    return push_frame(c, vm.sp - argc - 1, vm.sp - argc - 1);
  }
  if (table_get(&in->record->field_index, name, &v)) {
    Value field = in->fields[(int)AS_NUM(v)];
    vm.sp[-argc - 1] = field;
    return call_value(field, argc);
  }
  vm_runtime_error("record '%s' has no method or field '%s'", in->record->name->chars, name->chars);
  return false;
}

/* ------------------------------------------------------------------ upvalues */

static ObjUpvalue* capture_upvalue(Value* local) {
  ObjUpvalue* prev = NULL;
  ObjUpvalue* u = vm.open_upvalues;
  while (u != NULL && u->location > local) {
    prev = u;
    u = u->next;
  }
  if (u != NULL && u->location == local) return u; /* share the existing one */
  ObjUpvalue* created = new_upvalue(local);
  created->next = u;
  if (prev == NULL) vm.open_upvalues = created;
  else prev->next = created;
  return created;
}

/* Close every open upvalue that points at `last` or above: copy the value into
 * the upvalue and redirect `location` to it. */
static void close_upvalues(Value* last) {
  while (vm.open_upvalues != NULL && vm.open_upvalues->location >= last) {
    ObjUpvalue* u = vm.open_upvalues;
    u->closed = *u->location;
    u->location = &u->closed;
    vm.open_upvalues = u->next;
  }
}

/* ------------------------------------------------------------------ run loop */

static bool is_index(Value v) { return IS_NUM(v) && isfinite(AS_NUM(v)) && AS_NUM(v) == floor(AS_NUM(v)); }

#define READ_BYTE() (*ip++)
#define READ_U16() (ip += 2, (uint16_t)(ip[-2] | (ip[-1] << 8)))
#define READ_CONST() (frame->closure->function->chunk.constants.values[READ_U16()])
#define READ_STRING() AS_STRING(READ_CONST())
#define PUSH(v) (*vm.sp++ = (v))
#define POP() (*--vm.sp)
#define PEEK(n) (vm.sp[-1 - (n)])
#define FAIL(...)                    \
  do {                               \
    frame->ip = ip;                  \
    vm_runtime_error(__VA_ARGS__);   \
    return INTERPRET_RUNTIME_ERROR;  \
  } while (0)
#define REFRESH() \
  do {            \
    frame = &vm.frames[vm.frame_count - 1]; \
    ip = frame->ip; \
  } while (0)

static InterpretResult run(void) {
  CallFrame* frame = &vm.frames[vm.frame_count - 1];
  uint8_t* ip = frame->ip;

  for (;;) {
#if TARN_STEP_LIMIT
    if (++vm.steps > vm.max_steps) FAIL("step limit exceeded");
#endif
#if TARN_TRACE
    if (vm.trace) {
      fprintf(vm.errout, "          ");
      for (Value* s = vm.stack; s < vm.sp; s++) {
        Buf b = {0};
        display_value(&b, *s, 0);
        fprintf(vm.errout, "[ %.*s ]", (int)b.len, b.p ? b.p : "");
        buf_free(&b);
      }
      fprintf(vm.errout, "\n");
      disassemble_instruction(&frame->closure->function->chunk, (int)(ip - frame->closure->function->chunk.code),
                              vm.errout);
    }
#endif
    uint8_t op = READ_BYTE();
    switch (op) {
      case OP_CONST: PUSH(READ_CONST()); break;
      case OP_NIL: PUSH(NIL_VAL); break;
      case OP_TRUE: PUSH(BOOL_VAL(true)); break;
      case OP_FALSE: PUSH(BOOL_VAL(false)); break;
      case OP_POP: vm.sp--; break;
      case OP_POPN: vm.sp -= READ_BYTE(); break;

      case OP_GETL: PUSH(frame->slots[READ_BYTE()]); break;
      case OP_SETL: frame->slots[READ_BYTE()] = PEEK(0); break;
      case OP_GETG: {
        uint16_t slot = READ_U16();
        if (IS_UNDEF(vm.globals[slot])) FAIL("undefined variable '%s'", vm.global_names[slot]->chars);
        PUSH(vm.globals[slot]);
        break;
      }
      case OP_SETG: {
        uint16_t slot = READ_U16();
        if (IS_UNDEF(vm.globals[slot])) FAIL("undefined variable '%s'", vm.global_names[slot]->chars);
        vm.globals[slot] = PEEK(0);
        break;
      }
      case OP_DEFG: {
        uint16_t slot = READ_U16();
        vm.globals[slot] = PEEK(0);
        vm.sp--;
        break;
      }
      case OP_GETU: PUSH(*frame->closure->upvalues[READ_BYTE()]->location); break;
      case OP_SETU: *frame->closure->upvalues[READ_BYTE()]->location = PEEK(0); break;
      case OP_CLOSE_UPVAL:
        close_upvalues(vm.sp - 1);
        vm.sp--;
        break;

      case OP_ADD: {
        if (IS_NUM(PEEK(0)) && IS_NUM(PEEK(1))) {
          double b = AS_NUM(POP());
          PEEK(0) = NUM_VAL(AS_NUM(PEEK(0)) + b);
        } else if (IS_STRING(PEEK(0)) && IS_STRING(PEEK(1))) {
          ObjString* b = AS_STRING(PEEK(0));
          ObjString* a = AS_STRING(PEEK(1));
          ObjString* s = string_new(a->length + b->length); /* a and b stay rooted on the stack */
          memcpy(s->chars, a->chars, a->length);
          memcpy(s->chars + a->length, b->chars, b->length);
          s = string_intern(s);
          vm.sp -= 2;
          PUSH(OBJ_VAL(s));
        } else {
          FAIL("operands must be two numbers or two strings");
        }
        break;
      }
#define NUM_BINARY(wrap, expr)                                       \
  do {                                                               \
    if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers"); \
    double b = AS_NUM(POP());                                        \
    double a = AS_NUM(PEEK(0));                                      \
    PEEK(0) = wrap(expr);                                            \
  } while (0)
      case OP_SUB: NUM_BINARY(NUM_VAL, a - b); break;
      case OP_MUL: NUM_BINARY(NUM_VAL, a * b); break;
      case OP_LT: NUM_BINARY(BOOL_VAL, a < b); break;
      case OP_LE: NUM_BINARY(BOOL_VAL, a <= b); break;
      case OP_GT: NUM_BINARY(BOOL_VAL, a > b); break;
      case OP_GE: NUM_BINARY(BOOL_VAL, a >= b); break;
      case OP_DIV: {
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers");
        double b = AS_NUM(PEEK(0));
        if (b == 0) FAIL("division by zero");
        vm.sp--;
        PEEK(0) = NUM_VAL(AS_NUM(PEEK(0)) / b);
        break;
      }
      case OP_MOD: {
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers");
        double b = AS_NUM(PEEK(0));
        double a = AS_NUM(PEEK(1));
        if (b == 0) FAIL("modulo by zero");
        if (!isfinite(a) || !isfinite(b)) FAIL("operands of '%%' must be finite");
        vm.sp--;
        PEEK(0) = NUM_VAL(fmod(a, b));
        break;
      }
      case OP_NEG:
        if (!IS_NUM(PEEK(0))) FAIL("operand must be a number");
        PEEK(0) = NUM_VAL(-AS_NUM(PEEK(0)));
        break;
      case OP_NOT: PEEK(0) = BOOL_VAL(IS_FALSY(PEEK(0))); break;
      case OP_EQ: {
        Value b = POP();
        PEEK(0) = BOOL_VAL(values_equal(PEEK(0), b));
        break;
      }
      case OP_NE: {
        Value b = POP();
        PEEK(0) = BOOL_VAL(!values_equal(PEEK(0), b));
        break;
      }

      case OP_JMP: {
        uint16_t off = READ_U16();
        ip += off;
        break;
      }
      case OP_LOOP: {
        uint16_t off = READ_U16();
        ip -= off;
        break;
      }
      case OP_JMPF: {
        uint16_t off = READ_U16();
        if (IS_FALSY(PEEK(0))) ip += off;
        break;
      }
      case OP_JMPT: {
        uint16_t off = READ_U16();
        if (!IS_FALSY(PEEK(0))) ip += off;
        break;
      }
      case OP_JMPF_POP: {
        uint16_t off = READ_U16();
        Value cond = POP();
        if (IS_FALSY(cond)) ip += off;
        break;
      }
      case OP_JMPF_UNWIND: {
        uint8_t k = READ_BYTE();
        uint16_t off = READ_U16();
        Value cond = POP();
        if (IS_FALSY(cond)) {
          close_upvalues(vm.sp - k); /* a guard may have captured a binding */
          vm.sp -= k;
          ip += off;
        }
        break;
      }

      case OP_CALL: {
        int argc = READ_BYTE();
        frame->ip = ip;
        if (!call_value(PEEK(argc), argc)) return INTERPRET_RUNTIME_ERROR;
        REFRESH();
        break;
      }
      case OP_INVOKE: {
        ObjString* name = READ_STRING();
        int argc = READ_BYTE();
        (void)READ_U16(); /* inline-cache slot, unused in the baseline */
        frame->ip = ip;
        if (!invoke(name, argc)) return INTERPRET_RUNTIME_ERROR;
        REFRESH();
        break;
      }
      case OP_RET: {
        Value result = POP();
        close_upvalues(frame->slots);
        vm.frame_count--;
        if (vm.frame_count == 0) {
          vm.sp = vm.stack;
          return INTERPRET_OK;
        }
        vm.sp = frame->ret_sp;
        PUSH(result);
        REFRESH();
        break;
      }
      case OP_CLOSURE: {
        ObjFunction* fn = (ObjFunction*)AS_OBJ(READ_CONST());
        ObjClosure* c = new_closure(fn);
        PUSH(OBJ_VAL(c));
        for (int i = 0; i < c->upvalue_count; i++) {
          uint8_t is_local = READ_BYTE();
          uint8_t index = READ_BYTE();
          c->upvalues[i] = is_local ? capture_upvalue(frame->slots + index) : frame->closure->upvalues[index];
        }
        break;
      }

      case OP_REC: {
        ObjString* name = READ_STRING();
        int n = READ_U16();
        ObjRecord* r = new_record(name);
        PUSH(OBJ_VAL(r));
        for (int i = 0; i < n; i++) {
          ObjString* f = READ_STRING();
          table_set(&r->field_index, f, NUM_VAL(i));
          r->nfields = i + 1;
        }
        break;
      }
      case OP_METHOD: {
        ObjString* name = READ_STRING();
        table_set(&AS_RECORD(PEEK(1))->methods, name, PEEK(0));
        vm.sp--;
        break;
      }
      case OP_GETF: {
        ObjString* name = READ_STRING();
        (void)READ_U16();
        if (!IS_INSTANCE(PEEK(0))) FAIL("only record instances have fields");
        ObjInstance* in = AS_INSTANCE(PEEK(0));
        Value idx;
        if (!table_get(&in->record->field_index, name, &idx))
          FAIL("record '%s' has no field '%s'", in->record->name->chars, name->chars);
        PEEK(0) = in->fields[(int)AS_NUM(idx)];
        break;
      }
      case OP_SETF: {
        ObjString* name = READ_STRING();
        (void)READ_U16();
        if (!IS_INSTANCE(PEEK(1))) FAIL("only record instances have fields");
        ObjInstance* in = AS_INSTANCE(PEEK(1));
        Value idx;
        if (!table_get(&in->record->field_index, name, &idx))
          FAIL("record '%s' has no field '%s'", in->record->name->chars, name->chars);
        in->fields[(int)AS_NUM(idx)] = PEEK(0);
        Value v = POP();
        PEEK(0) = v;
        break;
      }

      case OP_LIST: {
        int n = READ_U16();
        ObjList* l = new_list();
        PUSH(OBJ_VAL(l));
        if (n > 0) {
          l->items = GROW_ARRAY(Value, NULL, 0, n); /* may collect: l is rooted, its count is 0 */
          l->capacity = n;
          memcpy(l->items, vm.sp - 1 - n, sizeof(Value) * (size_t)n);
          l->count = n;
        }
        vm.sp -= n + 1;
        PUSH(OBJ_VAL(l));
        break;
      }
      case OP_INDEX: {
        Value obj = PEEK(1);
        Value idx = PEEK(0);
        if (IS_LIST(obj)) {
          ObjList* l = AS_LIST(obj);
          if (!is_index(idx)) FAIL("index must be an integer");
          double d = AS_NUM(idx);
          if (d < 0 || d >= l->count) FAIL("index out of range");
          vm.sp -= 2;
          PUSH(l->items[(int)d]);
        } else if (IS_STRING(obj)) {
          ObjString* s = AS_STRING(obj);
          if (!is_index(idx)) FAIL("index must be an integer");
          double d = AS_NUM(idx);
          if (d < 0 || d >= (double)s->length) FAIL("index out of range");
          ObjString* c = copy_string(s->chars + (size_t)d, 1);
          vm.sp -= 2;
          PUSH(OBJ_VAL(c));
        } else {
          FAIL("can only index lists and strings");
        }
        break;
      }
      case OP_INDEX_SET: {
        Value obj = PEEK(2);
        Value idx = PEEK(1);
        if (IS_LIST(obj)) {
          ObjList* l = AS_LIST(obj);
          if (!is_index(idx)) FAIL("index must be an integer");
          double d = AS_NUM(idx);
          if (d < 0 || d >= l->count) FAIL("index out of range");
          l->items[(int)d] = PEEK(0);
        } else if (IS_STRING(obj)) {
          FAIL("can't assign to a string index");
        } else {
          FAIL("can only index lists and strings");
        }
        Value v = PEEK(0);
        vm.sp -= 3;
        PUSH(v);
        break;
      }
      case OP_LEN: PEEK(0) = NUM_VAL((double)AS_LIST(PEEK(0))->count); break;

      case OP_RANGE_CHECK:
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("range bounds must be numbers");
        break;
      case OP_LIST_CHECK:
        if (!IS_LIST(PEEK(0))) FAIL("can only iterate over lists and ranges");
        break;

      case OP_LEN_EQ: {
        int n = READ_BYTE();
        PEEK(0) = BOOL_VAL(IS_LIST(PEEK(0)) && AS_LIST(PEEK(0))->count == n);
        break;
      }
      case OP_LEN_GE: {
        int n = READ_BYTE();
        PEEK(0) = BOOL_VAL(IS_LIST(PEEK(0)) && AS_LIST(PEEK(0))->count >= n);
        break;
      }
      case OP_INDEXC: {
        int i = READ_BYTE();
        PEEK(0) = AS_LIST(PEEK(0))->items[i];
        break;
      }
      case OP_FIELDC: {
        int i = READ_BYTE();
        PEEK(0) = AS_INSTANCE(PEEK(0))->fields[i];
        break;
      }
      case OP_SLICE: {
        int n = READ_BYTE();
        ObjList* src = AS_LIST(PEEK(0));
        ObjList* r = new_list();
        PUSH(OBJ_VAL(r));
        int cnt = src->count - n;
        if (cnt > 0) {
          r->items = GROW_ARRAY(Value, NULL, 0, cnt);
          r->capacity = cnt;
          memcpy(r->items, src->items + n, sizeof(Value) * (size_t)cnt);
          r->count = cnt;
        }
        vm.sp[-2] = vm.sp[-1];
        vm.sp--;
        break;
      }
      case OP_REC_TEST: {
        int n = READ_BYTE();
        ObjString* name = READ_STRING();
        Value rt = PEEK(0);
        Value v = PEEK(1);
        /* D26: the name and the arity are checked before the subject is looked at */
        if (!IS_RECORD(rt)) FAIL("'%s' is not a record", name->chars);
        ObjRecord* r = AS_RECORD(rt);
        if (r->nfields != n)
          FAIL("record pattern '%s' has %d sub-patterns but the record has %d fields", name->chars, n, r->nfields);
        bool ok = IS_INSTANCE(v) && AS_INSTANCE(v)->record == r;
        vm.sp -= 2;
        PUSH(BOOL_VAL(ok));
        break;
      }
      case OP_MATCH_FAIL: FAIL("no match arm matched");

      default: FAIL("internal error: bad opcode %d", op);
    }
  }
}

InterpretResult vm_interpret(const char* source, size_t length) {
  ObjFunction* fn = compile(source, length);
  if (fn == NULL) return INTERPRET_COMPILE_ERROR;
  vm_push(OBJ_VAL(fn));
  ObjClosure* c = new_closure(fn);
  vm_pop();
  vm_push(OBJ_VAL(c));
  CallFrame* fr = &vm.frames[vm.frame_count++];
  fr->closure = c;
  fr->ip = fn->chunk.code;
  fr->slots = vm.sp;
  fr->ret_sp = vm.sp - 1;
  if (fr->slots + fn->max_stack > vm.stack + STACK_MAX) {
    vm_runtime_error("stack overflow");
    return INTERPRET_RUNTIME_ERROR;
  }
  return run();
}
