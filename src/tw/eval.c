/* tw/eval.c: the tree-walking evaluator of `tarn-tw` (SPEC M8).
 *
 * eval() returns the value of an expression, exec() runs a statement and returns how it ended (normally, break,
 * continue, return). Everything else is shared with the bytecode VM on purpose, so that the benchmark ratio
 * measures dispatch and not a different runtime: the same Value, the same strings and tables, the same
 * closures with open and closed upvalues (vm_capture_upvalue / vm_close_upvalues), the same natives, the same
 * value stack for locals and arguments. A call frame is `slots` = the first argument on the value stack (for a
 * method the receiver), followed by the function's other locals, so a call allocates nothing.
 * The collector is off for the whole run (D15): no value needs rooting, and memory is only returned at exit.
 * Evaluation order and error texts follow DESIGN.md section 5 and docs/ERRORS.md, the same as vm.c; every
 * error names the line of the node that raised it, and each frame remembers the line of the call in progress
 * for the stack trace. A runtime error longjmps to tw_run.
 * C recursion: one Tarn call is a few nested C calls, so main_tw.c runs this in a thread with a large stack.
 */
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "../builtins.h"
#include "../memory.h"
#include "../vm.h"
#include "ast.h"

typedef struct {
  ObjFunction* fn;
  ObjClosure* closure;
  Value* slots;
  int line; /* line of the call or operation in progress in this frame */
} TwFrame;

typedef enum { S_NORMAL, S_BREAK, S_CONTINUE, S_RETURN } Sig;

static TwFrame frames[FRAMES_MAX + 2];
static int nframes;
static TwFrame* cur;
static jmp_buf err_jmp;
static Value ret_val;

static Value eval(Node* n);
static Sig exec(Node* n);

/* IS_FALSY is a macro that mentions its argument three times: never pass it a call. */
static inline bool falsy(Value v) { return IS_FALSY(v); }

/* ------------------------------------------------------------------ errors */

static void print_trace(FILE* out) {
  for (int i = nframes - 1; i >= 0; i--) {
    TwFrame* f = &frames[i];
    if (i == 0) {
      fprintf(out, "  [line %d] in <script>\n", f->line);
    } else if (f->fn->name) {
      fprintf(out, "  [line %d] in ", f->line);
      fwrite(f->fn->name->chars, 1, f->fn->name->length, out);
      fputs("()\n", out);
    } else {
      fprintf(out, "  [line %d] in <anonymous>()\n", f->line);
    }
  }
}

static void fail(int line, const char* fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void fail(int line, const char* fmt, ...) {
  cur->line = line;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char* buf = (char*)malloc((size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(buf, (size_t)n + 1, fmt, ap);
  va_end(ap);
  vm_runtime_error_raw(buf, (size_t)n);
  free(buf);
  longjmp(err_jmp, 1);
}

/* ------------------------------------------------------------------ calls */

static bool is_index(Value v) { return IS_NUM(v) && isfinite(AS_NUM(v)) && AS_NUM(v) == floor(AS_NUM(v)); }

static ObjClosure* make_closure(Node* fn_node) {
  TwFunc* tf = fn_node->fn;
  ObjClosure* c = new_closure(tf->fn);
  for (int i = 0; i < tf->fn->upvalue_count; i++)
    c->upvalues[i] = tf->upvalues[i].is_local ? vm_capture_upvalue(cur->slots + tf->upvalues[i].index)
                                              : cur->closure->upvalues[tf->upvalues[i].index];
  return c;
}

/* Run a closure whose arguments are already at slots[0..arity). The result is the return value. */
static Value call_closure(ObjClosure* c, Value* slots, int line) {
  ObjFunction* f = c->function;
  TwFunc* tf = (TwFunc*)f->tw;
  cur->line = line;
  /* D11/D26: FRAMES_MAX frames besides the script, checked after the arity check */
  if (nframes - 1 >= FRAMES_MAX || slots + tf->max_locals + STACK_SLACK + ARGS_MAX > vm.stack + STACK_MAX)
    fail(line, "stack overflow");
  TwFrame* fr = &frames[nframes++];
  fr->fn = f;
  fr->closure = c;
  fr->slots = slots;
  fr->line = 0;
  cur = fr;
  vm.sp = slots + tf->max_locals;
  Value result = NIL_VAL;
  Node* body = tf->body;
  for (int i = 0; i < body->nitems; i++) {
    if (exec(body->items[i]) == S_RETURN) {
      result = ret_val;
      break;
    }
  }
  vm_close_upvalues(slots);
  nframes--;
  cur = &frames[nframes - 1];
  vm.sp = slots;
  return result;
}

/* callee is called with `argc` arguments at args[0..argc). */
static Value call_value(Value callee, Value* args, int argc, int line) {
  cur->line = line;
  if (IS_OBJ(callee)) {
    switch (OBJ_TYPE(callee)) {
      case OBJ_CLOSURE: {
        ObjClosure* c = AS_CLOSURE(callee);
        if (argc != c->function->arity) fail(line, "expected %d arguments but got %d", c->function->arity, argc);
        return call_closure(c, args, line);
      }
      case OBJ_NATIVE: {
        ObjNative* nat = AS_NATIVE(callee);
        if (argc < nat->min_args || argc > nat->max_args)
          fail(line, "expected %d arguments but got %d", nat->min_args, argc);
        Value result = NIL_VAL;
        if (!nat->fn(argc, args, &result)) longjmp(err_jmp, 1); /* the native has printed the error */
        return result;
      }
      case OBJ_RECORD: {
        ObjRecord* r = AS_RECORD(callee);
        if (argc != r->nfields) fail(line, "expected %d arguments but got %d", r->nfields, argc);
        ObjInstance* in = new_instance(r);
        for (int i = 0; i < argc; i++) in->fields[i] = args[i];
        return OBJ_VAL(in);
      }
      default: break;
    }
  }
  fail(line, "can only call functions and records");
}

/* ------------------------------------------------------------------ patterns */

static bool match_pat(Pattern* p, Value v) {
  Value* slots = cur->slots;
  switch (p->type) {
    case P_WILD: return true;
    case P_BIND: slots[p->slot] = v; return true;
    case P_LIT: return values_equal(v, p->k);
    case P_LIST: {
      if (!IS_LIST(v)) return false;
      ObjList* l = AS_LIST(v);
      if (p->has_rest ? l->count < p->nsubs : l->count != p->nsubs) return false;
      for (int i = 0; i < p->nsubs; i++)
        if (!match_pat(p->subs[i], l->items[i])) return false;
      if (p->has_rest && p->slot >= 0) {
        ObjList* rest = new_list();
        int cnt = l->count - p->nsubs;
        for (int i = 0; i < cnt; i++) list_append(rest, l->items[p->nsubs + i]);
        slots[p->slot] = OBJ_VAL(rest);
      }
      return true;
    }
    case P_REC: {
      Value rt = eval(p->name_ref);
      /* D26: the name and the arity are checked before the subject is looked at */
      if (!IS_RECORD(rt)) fail(p->line, "'%s' is not a record", p->name->chars);
      ObjRecord* r = AS_RECORD(rt);
      if (r->nfields != p->nsubs)
        fail(p->line, "record pattern '%s' has %d sub-patterns but the record has %d fields", p->name->chars, p->nsubs,
             r->nfields);
      if (!IS_INSTANCE(v) || AS_INSTANCE(v)->record != r) return false;
      ObjInstance* in = AS_INSTANCE(v);
      for (int i = 0; i < p->nsubs; i++)
        if (!match_pat(p->subs[i], in->fields[i])) return false;
      return true;
    }
  }
  return false;
}

/* ------------------------------------------------------------------ expressions */

static Value eval(Node* n) {
  switch (n->type) {
    case N_CONST: return n->k;
    case N_GETL: return cur->slots[n->slot];
    case N_GETU: return *cur->closure->upvalues[n->slot]->location;
    case N_GETG: {
      Value v = vm.globals[n->slot];
      if (IS_UNDEF(v)) fail(n->line, "undefined variable '%s'", vm.global_names[n->slot]->chars);
      return v;
    }
    case N_SETL: {
      Value v = eval(n->a);
      cur->slots[n->slot] = v;
      return v;
    }
    case N_SETU: {
      Value v = eval(n->a);
      *cur->closure->upvalues[n->slot]->location = v;
      return v;
    }
    case N_SETG: {
      Value v = eval(n->a);
      if (IS_UNDEF(vm.globals[n->slot])) fail(n->line, "undefined variable '%s'", vm.global_names[n->slot]->chars);
      vm.globals[n->slot] = v;
      return v;
    }
    case N_NEG: {
      Value v = eval(n->a);
      if (!IS_NUM(v)) fail(n->line, "operand must be a number");
      return NUM_VAL(-AS_NUM(v));
    }
    case N_NOT: return BOOL_VAL(falsy(eval(n->a)));
    case N_ADD: {
      Value a = eval(n->a);
      Value b = eval(n->b);
      if (IS_NUM(a) && IS_NUM(b)) return NUM_VAL(AS_NUM(a) + AS_NUM(b));
      if (IS_STRING(a) && IS_STRING(b)) {
        ObjString* x = AS_STRING(a);
        ObjString* y = AS_STRING(b);
        ObjString* s = string_new(x->length + y->length);
        memcpy(s->chars, x->chars, x->length);
        memcpy(s->chars + x->length, y->chars, y->length);
        return OBJ_VAL(string_intern(s));
      }
      fail(n->line, "operands must be two numbers or two strings");
    }
#define ARITH(NT, wrap, expr)                                              \
  case NT: {                                                               \
    Value va = eval(n->a);                                                 \
    Value vb = eval(n->b);                                                 \
    if (!IS_NUM(va) || !IS_NUM(vb)) fail(n->line, "operands must be numbers"); \
    double a = AS_NUM(va), b = AS_NUM(vb);                                 \
    return wrap(expr);                                                     \
  }
    ARITH(N_SUB, NUM_VAL, a - b)
    ARITH(N_MUL, NUM_VAL, a * b)
    ARITH(N_LT, BOOL_VAL, a < b)
    ARITH(N_LE, BOOL_VAL, a <= b)
    ARITH(N_GT, BOOL_VAL, a > b)
    ARITH(N_GE, BOOL_VAL, a >= b)
    case N_DIV: {
      Value va = eval(n->a);
      Value vb = eval(n->b);
      if (!IS_NUM(va) || !IS_NUM(vb)) fail(n->line, "operands must be numbers");
      if (AS_NUM(vb) == 0) fail(n->line, "division by zero");
      return NUM_VAL(AS_NUM(va) / AS_NUM(vb));
    }
    case N_MOD: {
      Value va = eval(n->a);
      Value vb = eval(n->b);
      if (!IS_NUM(va) || !IS_NUM(vb)) fail(n->line, "operands must be numbers");
      double a = AS_NUM(va), b = AS_NUM(vb);
      if (b == 0) fail(n->line, "modulo by zero");
      if (!isfinite(a) || !isfinite(b)) fail(n->line, "operands of '%%' must be finite");
      return NUM_VAL(tarn_fmod(a, b));
    }
    case N_EQ: {
      Value a = eval(n->a);
      Value b = eval(n->b);
      return BOOL_VAL(values_equal(a, b));
    }
    case N_NE: {
      Value a = eval(n->a);
      Value b = eval(n->b);
      return BOOL_VAL(!values_equal(a, b));
    }
    case N_AND: {
      Value a = eval(n->a);
      return IS_FALSY(a) ? a : eval(n->b);
    }
    case N_OR: {
      Value a = eval(n->a);
      return IS_FALSY(a) ? eval(n->b) : a;
    }
    case N_CALL: {
      Value callee = eval(n->a);
      Value* base = vm.sp;
      for (int i = 0; i < n->nitems; i++) {
        Value v = eval(n->items[i]);
        *vm.sp++ = v;
      }
      Value r = call_value(callee, base, n->nitems, n->line);
      vm.sp = base;
      return r;
    }
    case N_INVOKE: {
      Value recv = eval(n->a);
      Value* base = vm.sp;
      *vm.sp++ = recv;
      for (int i = 0; i < n->nitems; i++) {
        Value v = eval(n->items[i]);
        *vm.sp++ = v;
      }
      int argc = n->nitems;
      cur->line = n->line;
      if (!IS_INSTANCE(recv)) fail(n->line, "only record instances have fields");
      ObjInstance* in = AS_INSTANCE(recv);
      Value v;
      Value r;
      if (table_get(&in->record->methods, n->name, &v)) {
        ObjClosure* c = AS_CLOSURE(v);
        if (argc + 1 != c->function->arity) fail(n->line, "expected %d arguments but got %d", c->function->arity - 1, argc);
        r = call_closure(c, base, n->line);
      } else if (table_get(&in->record->field_index, n->name, &v)) {
        r = call_value(in->fields[(int)AS_NUM(v)], base + 1, argc, n->line);
      } else {
        fail(n->line, "record '%s' has no method or field '%s'", in->record->name->chars, n->name->chars);
      }
      vm.sp = base;
      return r;
    }
    case N_GETF: {
      Value o = eval(n->a);
      if (!IS_INSTANCE(o)) fail(n->line, "only record instances have fields");
      ObjInstance* in = AS_INSTANCE(o);
      Value idx;
      if (!table_get(&in->record->field_index, n->name, &idx))
        fail(n->line, "record '%s' has no field '%s'", in->record->name->chars, n->name->chars);
      return in->fields[(int)AS_NUM(idx)];
    }
    case N_SETF: {
      Value o = eval(n->a);
      Value v = eval(n->b);
      if (!IS_INSTANCE(o)) fail(n->line, "only record instances have fields");
      ObjInstance* in = AS_INSTANCE(o);
      Value idx;
      if (!table_get(&in->record->field_index, n->name, &idx))
        fail(n->line, "record '%s' has no field '%s'", in->record->name->chars, n->name->chars);
      in->fields[(int)AS_NUM(idx)] = v;
      return v;
    }
    case N_INDEX: {
      Value obj = eval(n->a);
      Value idx = eval(n->b);
      if (IS_LIST(obj)) {
        ObjList* l = AS_LIST(obj);
        if (!is_index(idx)) fail(n->line, "index must be an integer");
        double d = AS_NUM(idx);
        if (d < 0 || d >= l->count) fail(n->line, "index out of range");
        return l->items[(int)d];
      }
      if (IS_STRING(obj)) {
        ObjString* s = AS_STRING(obj);
        if (!is_index(idx)) fail(n->line, "index must be an integer");
        double d = AS_NUM(idx);
        if (d < 0 || d >= (double)s->length) fail(n->line, "index out of range");
        return OBJ_VAL(copy_string(s->chars + (size_t)d, 1));
      }
      fail(n->line, "can only index lists and strings");
    }
    case N_INDEX_SET: {
      Value obj = eval(n->a);
      Value idx = eval(n->b);
      Value v = eval(n->c);
      if (IS_LIST(obj)) {
        ObjList* l = AS_LIST(obj);
        if (!is_index(idx)) fail(n->line, "index must be an integer");
        double d = AS_NUM(idx);
        if (d < 0 || d >= l->count) fail(n->line, "index out of range");
        l->items[(int)d] = v;
        return v;
      }
      if (IS_STRING(obj)) fail(n->line, "can't assign to a string index");
      fail(n->line, "can only index lists and strings");
    }
    case N_LIST: {
      Value* base = vm.sp;
      for (int i = 0; i < n->nitems; i++) {
        Value v = eval(n->items[i]);
        *vm.sp++ = v;
      }
      ObjList* l = new_list();
      for (int i = 0; i < n->nitems; i++) list_append(l, base[i]);
      vm.sp = base;
      return OBJ_VAL(l);
    }
    case N_FN: return OBJ_VAL(make_closure(n));
    default: break;
  }
  fail(n->line, "internal error: bad expression node %d", (int)n->type);
}

/* ------------------------------------------------------------------ statements */

static Sig exec_block(Node* b) {
  Sig s = S_NORMAL;
  for (int i = 0; i < b->nitems; i++) {
    s = exec(b->items[i]);
    if (s != S_NORMAL) break;
  }
  if (b->flag) vm_close_upvalues(cur->slots + b->slot);
  return s;
}

static Sig exec(Node* n) {
  switch (n->type) {
    case N_EXPR: eval(n->a); return S_NORMAL;
    case N_LET_L: {
      Value v = eval(n->a);
      cur->slots[n->slot] = v;
      return S_NORMAL;
    }
    case N_LET_G: vm.globals[n->slot] = eval(n->a); return S_NORMAL;
    case N_REC: {
      ObjRecord* r = new_record(n->name);
      for (int i = 0; i < n->nitems; i++) {
        table_set(&r->field_index, n->fields[i], NUM_VAL(i));
        r->nfields = i + 1;
      }
      Value rv = OBJ_VAL(r);
      if (!n->flag) cur->slots[n->slot] = rv;
      for (int i = 0; i < n->nmethods; i++)
        table_set(&r->methods, n->methods[i].name, OBJ_VAL(make_closure(n->methods[i].fn)));
      if (n->flag) vm.globals[n->slot] = rv;
      return S_NORMAL;
    }
    case N_BLOCK: return exec_block(n);
    case N_IF: {
      if (!falsy(eval(n->a))) return exec(n->b);
      return n->c ? exec(n->c) : S_NORMAL;
    }
    case N_WHILE: {
      for (;;) {
        if (falsy(eval(n->a))) break;
        Sig s = exec(n->b);
        if (s == S_BREAK) break;
        if (s == S_RETURN) return s;
      }
      return S_NORMAL;
    }
    case N_FOR_RANGE: {
      Value a = eval(n->a);
      Value b = eval(n->b);
      if (!IS_NUM(b) || !IS_NUM(a)) fail(n->line, "range bounds must be numbers");
      Value* slots = cur->slots;
      slots[n->slot2] = a;
      slots[n->slot3] = b;
      for (;;) {
        double c = AS_NUM(slots[n->slot2]);
        if (!(c < AS_NUM(slots[n->slot3]))) break;
        slots[n->slot] = slots[n->slot2];
        Sig s = exec(n->c);
        if (n->flag) vm_close_upvalues(slots + n->slot);
        if (s == S_BREAK) break;
        if (s == S_RETURN) return s;
        slots[n->slot2] = NUM_VAL(AS_NUM(slots[n->slot2]) + 1);
      }
      return S_NORMAL;
    }
    case N_FOR_LIST: {
      Value l = eval(n->a);
      if (!IS_LIST(l)) fail(n->line, "can only iterate over lists and ranges");
      Value* slots = cur->slots;
      slots[n->slot2] = l;
      slots[n->slot3] = NUM_VAL(0);
      for (;;) {
        double i = AS_NUM(slots[n->slot3]);
        ObjList* list = AS_LIST(slots[n->slot2]);
        if (!(i < list->count)) break;
        slots[n->slot] = list->items[(int)i];
        Sig s = exec(n->c);
        if (n->flag) vm_close_upvalues(slots + n->slot);
        if (s == S_BREAK) break;
        if (s == S_RETURN) return s;
        slots[n->slot3] = NUM_VAL(AS_NUM(slots[n->slot3]) + 1);
      }
      return S_NORMAL;
    }
    case N_RETURN: ret_val = n->a ? eval(n->a) : NIL_VAL; return S_RETURN;
    case N_BREAK: return S_BREAK;
    case N_CONTINUE: return S_CONTINUE;
    case N_MATCH: {
      Value subject = eval(n->a);
      Value* slots = cur->slots;
      slots[n->slot] = subject;
      for (int i = 0; i < n->nitems; i++) {
        Arm* arm = &n->arms[i];
        bool ok = match_pat(arm->pattern, subject);
        if (ok && arm->guard) ok = !falsy(eval(arm->guard));
        if (!ok) {
          if (arm->captured) vm_close_upvalues(slots + arm->base_slot);
          continue;
        }
        Sig s = exec(arm->body);
        if (arm->captured) vm_close_upvalues(slots + arm->base_slot);
        return s;
      }
      fail(n->line, "no match arm matched");
    }
    default: break;
  }
  fail(n->line, "internal error: bad statement node %d", (int)n->type);
}

/* ------------------------------------------------------------------ entry point */

int tw_run(ObjFunction* script) {
  TwFunc* tf = (TwFunc*)script->tw;
  vm.trace_hook = print_trace;
  ObjClosure* c = new_closure(script);
  nframes = 1;
  cur = &frames[0];
  cur->fn = script;
  cur->closure = c;
  cur->slots = vm.stack;
  cur->line = 0;
  vm.sp = vm.stack + tf->max_locals;
  if (setjmp(err_jmp)) return INTERPRET_RUNTIME_ERROR;
  for (int i = 0; i < tf->body->nitems; i++) exec(tf->body->items[i]);
  vm_close_upvalues(vm.stack);
  return INTERPRET_OK;
}
