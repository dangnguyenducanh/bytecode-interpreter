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
  vm.trace_hook = NULL;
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

#if TARN_STATS
/* Top opcodes and top opcode pairs of the run, as a share of all executed instructions. */
static void print_histogram(FILE* f) {
  uint64_t total = 0;
  for (int i = 0; i < OP_COUNT; i++) total += vm.op_count[i];
  if (total == 0) return;
  fprintf(f, "opcodes executed: %llu\n", (unsigned long long)total);
  for (int rank = 0; rank < 14; rank++) {
    int best = -1;
    for (int i = 0; i < OP_COUNT; i++)
      if (vm.op_count[i] && (best < 0 || vm.op_count[i] > vm.op_count[best])) best = i;
    if (best < 0) break;
    fprintf(f, "  op   %-13s %12llu  %5.1f%%\n", opcode_name(best), (unsigned long long)vm.op_count[best],
            100.0 * (double)vm.op_count[best] / (double)total);
    vm.op_count[best] = 0;
  }
  for (int rank = 0; rank < 14; rank++) {
    int ba = -1, bb = -1;
    for (int a = 0; a < OP_COUNT; a++)
      for (int b = 0; b < OP_COUNT; b++)
        if (vm.pair_count[a][b] && (ba < 0 || vm.pair_count[a][b] > vm.pair_count[ba][bb])) ba = a, bb = b;
    if (ba < 0) break;
    fprintf(f, "  pair %-13s %-13s %12llu  %5.1f%%\n", opcode_name(ba), opcode_name(bb),
            (unsigned long long)vm.pair_count[ba][bb], 100.0 * (double)vm.pair_count[ba][bb] / (double)total);
    vm.pair_count[ba][bb] = 0;
  }
}
#endif

void vm_print_stats(FILE* f) {
  fprintf(f, "gc: %llu collections, %llu bytes freed, %.3f ms; heap now %zu bytes, peak %zu, next gc at %zu\n",
          (unsigned long long)vm.gc_runs, (unsigned long long)vm.gc_freed, (double)vm.gc_ns / 1e6, vm.bytes_allocated,
          vm.max_bytes, vm.next_gc);
#if TARN_STATS
  print_histogram(f);
#endif
}

/* ------------------------------------------------------------------ errors */

void vm_runtime_error_raw(const char* msg, size_t len) {
  fflush(vm.out);
  fputs("runtime error: ", vm.errout);
  fwrite(msg, 1, len, vm.errout);
  fputc('\n', vm.errout);
  if (vm.trace_hook) vm.trace_hook(vm.errout);
  for (int i = vm.frame_count - 1; i >= 0 && !vm.trace_hook; i--) {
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

/* Call method `c` with the receiver already in slot 0 (D26: the arity check counts `self`, the message does not). */
static bool call_method(ObjClosure* c, int argc) {
  if (argc + 1 != c->function->arity) {
    vm_runtime_error("expected %d arguments but got %d", c->function->arity - 1, argc);
    return false;
  }
  return push_frame(c, vm.sp - argc - 1, vm.sp - argc - 1);
}

/* recv.name(args): a method gets the receiver as its slot 0; a field holding a
 * function is called as an ordinary function and the receiver is dropped.
 * `ic` (TARN_INLINE_CACHE, else NULL) remembers the last record shape seen at this call site:
 * on a hit the two table lookups are skipped. Errors are never cached. */
static bool invoke(CallFrame* frame, uint16_t name_const, int argc, InlineCache* ic) {
  Value recv = vm.sp[-argc - 1];
  if (!IS_INSTANCE(recv)) {
    vm_runtime_error("only record instances have fields");
    return false;
  }
  ObjInstance* in = AS_INSTANCE(recv);
  ObjRecord* rec = in->record;
#if TARN_INLINE_CACHE
  if (ic->shape == rec->shape_id) {
    if (ic->method) return call_method(ic->method, argc);
    Value field = in->fields[ic->index];
    vm.sp[-argc - 1] = field;
    return call_value(field, argc);
  }
#endif
  ObjString* name = AS_STRING(frame->closure->function->chunk.constants.values[name_const]);
  Value v;
  if (table_get(&rec->methods, name, &v)) {
    ObjClosure* c = AS_CLOSURE(v);
#if TARN_INLINE_CACHE
    ic->shape = rec->shape_id;
    ic->method = c;
#endif
    return call_method(c, argc);
  }
  if (table_get(&rec->field_index, name, &v)) {
#if TARN_INLINE_CACHE
    ic->shape = rec->shape_id;
    ic->method = NULL;
    ic->index = (uint32_t)AS_NUM(v);
#endif
    Value field = in->fields[(int)AS_NUM(v)];
    vm.sp[-argc - 1] = field;
    return call_value(field, argc);
  }
  vm_runtime_error("record '%s' has no method or field '%s'", rec->name->chars, name->chars);
  return false;
}

/* ------------------------------------------------------------------ upvalues */

ObjUpvalue* vm_capture_upvalue(Value* local) {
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
void vm_close_upvalues(Value* last) {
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
#define MAYBE_UNUSED __attribute__((unused))
#define CONST_AT(k) (frame->closure->function->chunk.constants.values[(k)])
#if TARN_INLINE_CACHE
#define IC_AT(i) (&frame->closure->function->ics[(i)])
#else
#define IC_AT(i) ((InlineCache*)NULL)
#endif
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

/* Work done before every instruction: step limit (fuzzing), statistics, --trace. */
#if TARN_STEP_LIMIT
#define PRELUDE_STEP if (++vm.steps > vm.max_steps) FAIL("step limit exceeded");
#else
#define PRELUDE_STEP
#endif
#if TARN_STATS
#define PRELUDE_STATS         \
  vm.op_count[*ip]++;         \
  vm.pair_count[vm.prev_op][*ip]++; \
  vm.prev_op = *ip;
#else
#define PRELUDE_STATS
#endif
#if TARN_TRACE
#define PRELUDE_TRACE                                                                                 \
  if (vm.trace) {                                                                                     \
    fprintf(vm.errout, "          ");                                                                 \
    for (Value* s = vm.stack; s < vm.sp; s++) {                                                       \
      Buf b = {0};                                                                                    \
      display_value(&b, *s, 0);                                                                       \
      fprintf(vm.errout, "[ %.*s ]", (int)b.len, b.p ? b.p : "");                                     \
      buf_free(&b);                                                                                   \
    }                                                                                                 \
    fprintf(vm.errout, "\n");                                                                         \
    disassemble_instruction(&frame->closure->function->chunk,                                         \
                            (int)(ip - frame->closure->function->chunk.code), vm.errout);             \
  }
#else
#define PRELUDE_TRACE
#endif
#define PRELUDE do { PRELUDE_STEP PRELUDE_STATS PRELUDE_TRACE } while (0)

#if TARN_COMPUTED_GOTO
  /* Threaded dispatch (GCC/clang "labels as values"): every handler ends with its own indirect
   * jump, so the branch predictor sees one jump per opcode instead of one shared by all. */
  static const void* const dispatch_table[OP_COUNT] = {
#define X(name, layout) [OP_##name] = &&L_##name,
      OPCODES(X)
#undef X
  };
#define CASE(name) L_##name
#define NEXT() do { PRELUDE; goto *dispatch_table[READ_BYTE()]; } while (0)
#define DEFAULT_CASE /* the compiler only emits valid opcodes; the table has no entry for anything else */
  NEXT();
  {
#else
#define CASE(name) case OP_##name
#define NEXT() break
#define DEFAULT_CASE default: FAIL("internal error: bad opcode %d", op);
  for (;;) {
    PRELUDE;
    uint8_t op = READ_BYTE();
    switch (op) {
#endif
      CASE(CONST): PUSH(READ_CONST()); NEXT();
      CASE(NIL): PUSH(NIL_VAL); NEXT();
      CASE(TRUE): PUSH(BOOL_VAL(true)); NEXT();
      CASE(FALSE): PUSH(BOOL_VAL(false)); NEXT();
      CASE(POP): vm.sp--; NEXT();
      CASE(POPN): vm.sp -= READ_BYTE(); NEXT();

      CASE(GETL): PUSH(frame->slots[READ_BYTE()]); NEXT();
      CASE(SETL): frame->slots[READ_BYTE()] = PEEK(0); NEXT();
      CASE(GETG): {
        uint16_t slot = READ_U16();
        if (IS_UNDEF(vm.globals[slot])) FAIL("undefined variable '%s'", vm.global_names[slot]->chars);
        PUSH(vm.globals[slot]);
        NEXT();
      }
      CASE(SETG): {
        uint16_t slot = READ_U16();
        if (IS_UNDEF(vm.globals[slot])) FAIL("undefined variable '%s'", vm.global_names[slot]->chars);
        vm.globals[slot] = PEEK(0);
        NEXT();
      }
      CASE(DEFG): {
        uint16_t slot = READ_U16();
        vm.globals[slot] = PEEK(0);
        vm.sp--;
        NEXT();
      }
      CASE(GETU): PUSH(*frame->closure->upvalues[READ_BYTE()]->location); NEXT();
      CASE(SETU): *frame->closure->upvalues[READ_BYTE()]->location = PEEK(0); NEXT();
      CASE(CLOSE_UPVAL):
        vm_close_upvalues(vm.sp - 1);
        vm.sp--;
        NEXT();

      CASE(ADD): {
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
        NEXT();
      }
#define NUM_BINARY(wrap, expr)                                       \
  do {                                                               \
    if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers"); \
    double b = AS_NUM(POP());                                        \
    double a = AS_NUM(PEEK(0));                                      \
    PEEK(0) = wrap(expr);                                            \
  } while (0)
      CASE(SUB): NUM_BINARY(NUM_VAL, a - b); NEXT();
      CASE(MUL): NUM_BINARY(NUM_VAL, a * b); NEXT();
      CASE(LT): NUM_BINARY(BOOL_VAL, a < b); NEXT();
      CASE(LE): NUM_BINARY(BOOL_VAL, a <= b); NEXT();
      CASE(GT): NUM_BINARY(BOOL_VAL, a > b); NEXT();
      CASE(GE): NUM_BINARY(BOOL_VAL, a >= b); NEXT();
      CASE(DIV): {
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers");
        double b = AS_NUM(PEEK(0));
        if (b == 0) FAIL("division by zero");
        vm.sp--;
        PEEK(0) = NUM_VAL(AS_NUM(PEEK(0)) / b);
        NEXT();
      }
      CASE(MOD): {
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("operands must be numbers");
        double b = AS_NUM(PEEK(0));
        double a = AS_NUM(PEEK(1));
        if (b == 0) FAIL("modulo by zero");
        if (!isfinite(a) || !isfinite(b)) FAIL("operands of '%%' must be finite");
        vm.sp--;
        PEEK(0) = NUM_VAL(tarn_fmod(a, b));
        NEXT();
      }
      CASE(NEG):
        if (!IS_NUM(PEEK(0))) FAIL("operand must be a number");
        PEEK(0) = NUM_VAL(-AS_NUM(PEEK(0)));
        NEXT();
      CASE(NOT): PEEK(0) = BOOL_VAL(IS_FALSY(PEEK(0))); NEXT();
      CASE(EQ): {
        Value b = POP();
        PEEK(0) = BOOL_VAL(values_equal(PEEK(0), b));
        NEXT();
      }
      CASE(NE): {
        Value b = POP();
        PEEK(0) = BOOL_VAL(!values_equal(PEEK(0), b));
        NEXT();
      }

      CASE(JMP): {
        uint16_t off = READ_U16();
        ip += off;
        NEXT();
      }
      CASE(LOOP): {
        uint16_t off = READ_U16();
        ip -= off;
        NEXT();
      }
      CASE(JMPF): {
        uint16_t off = READ_U16();
        if (IS_FALSY(PEEK(0))) ip += off;
        NEXT();
      }
      CASE(JMPT): {
        uint16_t off = READ_U16();
        if (!IS_FALSY(PEEK(0))) ip += off;
        NEXT();
      }
      CASE(JMPF_POP): {
        uint16_t off = READ_U16();
        Value cond = POP();
        if (IS_FALSY(cond)) ip += off;
        NEXT();
      }
      CASE(JMPF_UNWIND): {
        uint8_t k = READ_BYTE();
        uint16_t off = READ_U16();
        Value cond = POP();
        if (IS_FALSY(cond)) {
          vm_close_upvalues(vm.sp - k); /* a guard may have captured a binding */
          vm.sp -= k;
          ip += off;
        }
        NEXT();
      }

      CASE(CALL): {
        int argc = READ_BYTE();
        frame->ip = ip;
        if (!call_value(PEEK(argc), argc)) return INTERPRET_RUNTIME_ERROR;
        REFRESH();
        NEXT();
      }
      CASE(INVOKE): {
        uint16_t name_const = READ_U16();
        int argc = READ_BYTE();
        uint16_t ic MAYBE_UNUSED = READ_U16(); /* inline-cache slot; unused (and the array absent) without TARN_INLINE_CACHE */
        frame->ip = ip;
        if (!invoke(frame, name_const, argc, IC_AT(ic))) return INTERPRET_RUNTIME_ERROR;
        REFRESH();
        NEXT();
      }
      CASE(RET): {
        Value result = POP();
        vm_close_upvalues(frame->slots);
        vm.frame_count--;
        if (vm.frame_count == 0) {
          vm.sp = vm.stack;
          return INTERPRET_OK;
        }
        vm.sp = frame->ret_sp;
        PUSH(result);
        REFRESH();
        NEXT();
      }
      CASE(CLOSURE): {
        ObjFunction* fn = (ObjFunction*)AS_OBJ(READ_CONST());
        ObjClosure* c = new_closure(fn);
        PUSH(OBJ_VAL(c));
        for (int i = 0; i < c->upvalue_count; i++) {
          uint8_t is_local = READ_BYTE();
          uint8_t index = READ_BYTE();
          c->upvalues[i] = is_local ? vm_capture_upvalue(frame->slots + index) : frame->closure->upvalues[index];
        }
        NEXT();
      }

      CASE(REC): {
        ObjString* name = READ_STRING();
        int n = READ_U16();
        ObjRecord* r = new_record(name);
        PUSH(OBJ_VAL(r));
        for (int i = 0; i < n; i++) {
          ObjString* f = READ_STRING();
          table_set(&r->field_index, f, NUM_VAL(i));
          r->nfields = i + 1;
        }
        NEXT();
      }
      CASE(METHOD): {
        ObjString* name = READ_STRING();
        table_set(&AS_RECORD(PEEK(1))->methods, name, PEEK(0));
        vm.sp--;
        NEXT();
      }
      CASE(GETF): {
        uint16_t name_const = READ_U16();
        uint16_t ic MAYBE_UNUSED = READ_U16();
        if (!IS_INSTANCE(PEEK(0))) FAIL("only record instances have fields");
        ObjInstance* in = AS_INSTANCE(PEEK(0));
#if TARN_INLINE_CACHE
        InlineCache* cache = IC_AT(ic);
        if (cache->shape == in->record->shape_id) {
          PEEK(0) = in->fields[cache->index];
          NEXT();
        }
#endif
        ObjString* name = AS_STRING(CONST_AT(name_const));
        Value idx;
        if (!table_get(&in->record->field_index, name, &idx))
          FAIL("record '%s' has no field '%s'", in->record->name->chars, name->chars);
#if TARN_INLINE_CACHE
        cache->shape = in->record->shape_id;
        cache->index = (uint32_t)AS_NUM(idx);
#endif
        PEEK(0) = in->fields[(int)AS_NUM(idx)];
        NEXT();
      }
      CASE(SETF): {
        uint16_t name_const = READ_U16();
        uint16_t ic MAYBE_UNUSED = READ_U16();
        if (!IS_INSTANCE(PEEK(1))) FAIL("only record instances have fields");
        ObjInstance* in = AS_INSTANCE(PEEK(1));
        int field;
#if TARN_INLINE_CACHE
        InlineCache* cache = IC_AT(ic);
        if (cache->shape == in->record->shape_id) {
          field = (int)cache->index;
        } else
#endif
        {
          ObjString* name = AS_STRING(CONST_AT(name_const));
          Value idx;
          if (!table_get(&in->record->field_index, name, &idx))
            FAIL("record '%s' has no field '%s'", in->record->name->chars, name->chars);
          field = (int)AS_NUM(idx);
#if TARN_INLINE_CACHE
          cache->shape = in->record->shape_id;
          cache->index = (uint32_t)field;
#endif
        }
        in->fields[field] = PEEK(0);
        Value v = POP();
        PEEK(0) = v;
        NEXT();
      }

      CASE(LIST): {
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
        NEXT();
      }
      CASE(INDEX): {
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
        NEXT();
      }
      CASE(INDEX_SET): {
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
        NEXT();
      }
      CASE(LEN): PEEK(0) = NUM_VAL((double)AS_LIST(PEEK(0))->count); NEXT();

      CASE(RANGE_CHECK):
        if (!IS_NUM(PEEK(0)) || !IS_NUM(PEEK(1))) FAIL("range bounds must be numbers");
        NEXT();
      CASE(LIST_CHECK):
        if (!IS_LIST(PEEK(0))) FAIL("can only iterate over lists and ranges");
        NEXT();

      CASE(LEN_EQ): {
        int n = READ_BYTE();
        PEEK(0) = BOOL_VAL(IS_LIST(PEEK(0)) && AS_LIST(PEEK(0))->count == n);
        NEXT();
      }
      CASE(LEN_GE): {
        int n = READ_BYTE();
        PEEK(0) = BOOL_VAL(IS_LIST(PEEK(0)) && AS_LIST(PEEK(0))->count >= n);
        NEXT();
      }
      CASE(INDEXC): {
        int i = READ_BYTE();
        PEEK(0) = AS_LIST(PEEK(0))->items[i];
        NEXT();
      }
      CASE(FIELDC): {
        int i = READ_BYTE();
        PEEK(0) = AS_INSTANCE(PEEK(0))->fields[i];
        NEXT();
      }
      CASE(SLICE): {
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
        NEXT();
      }
      CASE(REC_TEST): {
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
        NEXT();
      }
      CASE(MATCH_FAIL): FAIL("no match arm matched");

      DEFAULT_CASE
#if TARN_COMPUTED_GOTO
  }
#else
    }
  }
#endif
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
