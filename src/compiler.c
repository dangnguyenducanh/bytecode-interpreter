/* compiler.c: Pratt parser fused with a single-pass bytecode emitter.
 *
 * It is the C twin of ref/tarn_ref/parser.py: the same rule table, the same
 * one-token lookahead, the same nesting counter (`depth`, incremented on entry
 * of parse_precedence, declaration, statement and pattern) and the same checks
 * at the same points of the token stream, so the *first* syntax error is
 * identical in both. There is no AST: each handler emits bytecode while it
 * parses. Because a single pass cannot know a count before it has parsed the
 * items (`[a, b, ..r]`, `Name(p, q)`), those instructions are emitted with a
 * placeholder operand that is patched afterwards.
 *
 * Compile-time structure (SPEC 4.2): one Compiler per function holds the
 * locals (slot = position in the array = position on the stack, because every
 * statement leaves the stack at exactly the number of live locals), the
 * upvalue descriptors and the scope depth. Name resolution order: local,
 * upvalue, global slot. A local being initialised is `pending` and invisible
 * (`let x = x;` reads the outer x), as are the bindings of a pattern until the
 * pattern is complete.
 * Error handling: the first error prints the message and longjmps out of the
 * whole parse (no panic-mode recovery, D8); every structure on the C stack is
 * simply abandoned. Scratch lists live in `lists[]` and are freed by
 * compiler_release().
 * Stack depth: each function records `max_stack` = locals + operands pending
 * at once + STACK_SLACK, so the VM can refuse a call that would overflow the
 * value stack instead of checking on every push.
 */
#include "compiler.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chunk.h"
#include "lexer.h"
#include "memory.h"
#include "object.h"
#include "vm.h"

typedef enum {
  PREC_NONE,
  PREC_ASSIGN,
  PREC_OR,
  PREC_AND,
  PREC_EQUALITY,
  PREC_COMPARISON,
  PREC_TERM,
  PREC_FACTOR,
  PREC_UNARY,
  PREC_CALL,
  PREC_PRIMARY
} Precedence;

typedef void (*ParseFn)(bool can_assign);
typedef struct {
  ParseFn prefix;
  ParseFn infix;
  Precedence prec;
} ParseRule;

typedef struct {
  Token name;
  int depth;
  bool captured;
  bool pending;
  bool hidden; /* compiler temporaries (loop state, match subject) have no name */
} Local;

typedef struct {
  uint8_t index;
  bool is_local;
} Upvalue;

typedef struct Loop {
  struct Loop* enclosing;
  int scope_depth; /* locals deeper than this are dropped by break/continue */
  int start;       /* LOOP target, or -1 when continue jumps forward */
  int break_base;
  int cont_base;
} Loop;

typedef enum { FN_SCRIPT, FN_FUNCTION, FN_METHOD } FnKind;

typedef struct Compiler {
  struct Compiler* enclosing;
  ObjFunction* function;
  FnKind kind;
  Local locals[LOCALS_MAX];
  int local_count;
  Upvalue upvalues[UPVALUES_MAX];
  int scope_depth;
  Loop* loop;
  int pending; /* operands on the stack above the locals while parsing an expression */
} Compiler;

typedef struct {
  Lexer lexer;
  Token current;
  Token previous;
  int depth;
  jmp_buf fail;
} Parser;

/* Scratch lists of integers (jump offsets, interned-string pointers). */
enum { L_BREAK, L_CONT, L_EXIT, L_FAIL, L_NAMES, L_COUNT };
typedef struct {
  size_t* items;
  int count;
  int capacity;
} List;

static Parser parser;
static Compiler* current = NULL;
static List lists[L_COUNT];

/* ------------------------------------------------------------------ scratch lists */

static void list_push(int which, size_t v) {
  List* l = &lists[which];
  if (l->count == l->capacity) {
    int cap = l->capacity ? l->capacity * 2 : 16;
    size_t* p = (size_t*)realloc(l->items, sizeof(size_t) * (size_t)cap);
    if (!p) {
      fprintf(stderr, "tarn: out of memory\n");
      exit(70);
    }
    l->items = p;
    l->capacity = cap;
  }
  l->items[l->count++] = v;
}

void compiler_release(void) {
  for (int i = 0; i < L_COUNT; i++) {
    free(lists[i].items);
    lists[i].items = NULL;
    lists[i].count = lists[i].capacity = 0;
  }
  current = NULL;
}

void compiler_mark_roots(void) {
  for (Compiler* c = current; c != NULL; c = c->enclosing) mark_object((Obj*)c->function);
}

/* ------------------------------------------------------------------ errors and tokens */

static void print_where(const Token* t) {
  if (t->type == T_EOF) fprintf(vm.errout, "[line %d] syntax error at end: ", t->line);
  else {
    fprintf(vm.errout, "[line %d] syntax error at '", t->line);
    fwrite(t->start, 1, t->length, vm.errout);
    fprintf(vm.errout, "': ");
  }
}

static void fail_at(const Token* t, const char* fmt, ...) {
  print_where(t);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(vm.errout, fmt, ap);
  va_end(ap);
  fputc('\n', vm.errout);
  longjmp(parser.fail, 1);
}

#define err_cur(...) fail_at(&parser.current, __VA_ARGS__)
#define err_prev(...) fail_at(&parser.previous, __VA_ARGS__)

static void advance(void) {
  parser.previous = parser.current;
  parser.current = scan_token(&parser.lexer);
  if (parser.current.type == T_ERROR) {
    /* lexical errors have no `at`: they are reported where the token is scanned */
    fprintf(vm.errout, "[line %d] syntax error: %.*s\n", parser.current.line, (int)parser.current.length,
            parser.current.start);
    longjmp(parser.fail, 1);
  }
}

static bool check(TokenType t) { return parser.current.type == t; }

static bool match(TokenType t) {
  if (!check(t)) return false;
  advance();
  return true;
}

static void consume(TokenType t, const char* msg) {
  if (!check(t)) err_cur("%s", msg);
  advance();
}

static bool is_underscore(const Token* t) { return t->length == 1 && t->start[0] == '_'; }

static Token consume_ident(const char* msg) {
  if (!check(T_IDENT)) err_cur("%s", msg);
  advance();
  if (is_underscore(&parser.previous)) err_prev("'_' is reserved");
  return parser.previous;
}

static void enter(void) {
  if (++parser.depth > NEST_LIMIT) err_cur("nesting too deep");
}

static void leave(void) { parser.depth--; }

/* ------------------------------------------------------------------ emitting */

static Chunk* chunk(void) { return &current->function->chunk; }

static void emit_byte(int b, int line) { chunk_write(chunk(), (uint8_t)b, line); }
static void emit_op(OpCode op, int line) { emit_byte(op, line); }
static void emit_u16(int v, int line) {
  emit_byte(v & 0xff, line);
  emit_byte((v >> 8) & 0xff, line);
}

static void note_stack(void) {
  int need = current->local_count + current->pending + STACK_SLACK;
  if (need > current->function->max_stack) current->function->max_stack = need;
}

static void push_pending(int n) {
  current->pending += n;
  note_stack();
}

static int make_constant(Value v) {
  int idx = chunk_add_constant(chunk(), v);
  if (idx >= CONSTANTS_MAX) err_prev("too many constants in one function");
  return idx;
}

static void emit_constant(Value v, int line) {
  int idx = make_constant(v);
  emit_op(OP_CONST, line);
  emit_u16(idx, line);
}

static int identifier_constant(const Token* name) {
  return make_constant(OBJ_VAL(copy_string(name->start, name->length)));
}

static int emit_jump(OpCode op, int line) {
  emit_op(op, line);
  emit_u16(0xffff, line);
  return chunk()->count - 2;
}

static void patch_jump(int offset) {
  int jump = chunk()->count - offset - 2;
  if (jump > 0xffff) err_prev("too much code to jump over");
  chunk()->code[offset] = (uint8_t)(jump & 0xff);
  chunk()->code[offset + 1] = (uint8_t)((jump >> 8) & 0xff);
}

static void emit_loop(int start, int line) {
  emit_op(OP_LOOP, line);
  int offset = chunk()->count - start + 2;
  if (offset > 0xffff) err_prev("loop body too large");
  emit_u16(offset, line);
}

static void patch_list(int which, int base) {
  List* l = &lists[which];
  while (l->count > base) patch_jump((int)l->items[--l->count]);
}

static int ic_slot(void) {
  if (current->function->ic_count >= 0xffff) err_prev("too many property accesses in one function");
  return current->function->ic_count++;
}

/* ------------------------------------------------------------------ scopes and variables */

static bool is_global_scope(void) { return current->scope_depth == 0; }

static void begin_scope(void) { current->scope_depth++; }

/* Emit the code that drops every local deeper than `depth`; the compile-time
 * locals stay (break/continue leave them for the code that follows). */
static void discard_locals(int depth) {
  int run = 0;
  for (int i = current->local_count - 1; i >= 0 && current->locals[i].depth > depth; i--) {
    if (current->locals[i].captured) {
      if (run == 1) emit_op(OP_POP, parser.previous.line);
      else if (run > 1) {
        emit_op(OP_POPN, parser.previous.line);
        emit_byte(run, parser.previous.line);
      }
      run = 0;
      emit_op(OP_CLOSE_UPVAL, parser.previous.line);
    } else {
      run++;
      if (run == 255) {
        emit_op(OP_POPN, parser.previous.line);
        emit_byte(run, parser.previous.line);
        run = 0;
      }
    }
  }
  if (run == 1) emit_op(OP_POP, parser.previous.line);
  else if (run > 1) {
    emit_op(OP_POPN, parser.previous.line);
    emit_byte(run, parser.previous.line);
  }
}

static void end_scope(void) {
  current->scope_depth--;
  discard_locals(current->scope_depth);
  while (current->local_count > 0 && current->locals[current->local_count - 1].depth > current->scope_depth)
    current->local_count--;
}

static int add_local(Token name, bool pending, bool hidden) {
  if (current->local_count == LOCALS_MAX) err_prev("too many local variables in function");
  Local* l = &current->locals[current->local_count++];
  l->name = name;
  l->depth = current->scope_depth;
  l->captured = false;
  l->pending = pending;
  l->hidden = hidden;
  note_stack();
  return current->local_count - 1;
}

static bool names_equal(const Token* a, const Token* b) {
  return a->length == b->length && memcmp(a->start, b->start, a->length) == 0;
}

/* Declare `name` in the innermost scope. `dup_fmt` has one %.*s for the name. */
static int declare(Token name, bool pending, const char* dup_fmt) {
  for (int i = current->local_count - 1; i >= 0; i--) {
    Local* l = &current->locals[i];
    if (l->depth < current->scope_depth) break;
    if (!l->hidden && names_equal(&name, &l->name)) err_prev(dup_fmt, (int)name.length, name.start);
  }
  return add_local(name, pending, false);
}

static void unpend_all(void) {
  for (int i = current->local_count - 1; i >= 0 && current->locals[i].depth == current->scope_depth; i--)
    current->locals[i].pending = false;
}

static int resolve_local(Compiler* c, const Token* name) {
  for (int i = c->local_count - 1; i >= 0; i--) {
    Local* l = &c->locals[i];
    if (!l->hidden && !l->pending && names_equal(name, &l->name)) return i;
  }
  return -1;
}

static int add_upvalue(Compiler* c, int index, bool is_local) {
  int n = c->function->upvalue_count;
  for (int i = 0; i < n; i++)
    if (c->upvalues[i].index == index && c->upvalues[i].is_local == is_local) return i;
  if (n == UPVALUES_MAX) err_prev("too many closure variables in function");
  c->upvalues[n].is_local = is_local;
  c->upvalues[n].index = (uint8_t)index;
  return c->function->upvalue_count++;
}

static int resolve_upvalue(Compiler* c, const Token* name) {
  if (c->enclosing == NULL) return -1;
  int local = resolve_local(c->enclosing, name);
  if (local >= 0) {
    c->enclosing->locals[local].captured = true;
    return add_upvalue(c, local, true);
  }
  int up = resolve_upvalue(c->enclosing, name);
  if (up >= 0) return add_upvalue(c, up, false);
  return -1;
}

static int global_slot(const Token* name) {
  int slot = vm_global_slot(copy_string(name->start, name->length));
  if (slot < 0) err_prev("too many global variables");
  return slot;
}

/* Emit a read (set = false) of the variable `name`; returns nothing, line is the name's. */
static void named_get(const Token* name) {
  int line = name->line;
  int arg = resolve_local(current, name);
  if (arg >= 0) {
    emit_op(OP_GETL, line);
    emit_byte(arg, line);
  } else if ((arg = resolve_upvalue(current, name)) >= 0) {
    emit_op(OP_GETU, line);
    emit_byte(arg, line);
  } else {
    emit_op(OP_GETG, line);
    emit_u16(global_slot(name), line);
  }
}

static void named_set(const Token* name) {
  int line = name->line;
  int arg = resolve_local(current, name);
  if (arg >= 0) {
    emit_op(OP_SETL, line);
    emit_byte(arg, line);
  } else if ((arg = resolve_upvalue(current, name)) >= 0) {
    emit_op(OP_SETU, line);
    emit_byte(arg, line);
  } else {
    emit_op(OP_SETG, line);
    emit_u16(global_slot(name), line);
  }
}

/* ------------------------------------------------------------------ forward declarations */

static void expression(void);
static void declaration(void);
static void statement(void);
static void parse_precedence(Precedence prec);
static void block_rest(void);
static void block_after(const char* msg);
static void function(const Token* name, FnKind kind, const char* paren_msg);
static const ParseRule* get_rule(TokenType t);

/* ------------------------------------------------------------------ literals */

double compiler_parse_number(const Token* t) {
  char small[64];
  char* buf = small;
  if (t->length >= sizeof small) buf = (char*)malloc(t->length + 1);
  if (!buf) {
    fprintf(stderr, "tarn: out of memory\n");
    exit(70);
  }
  memcpy(buf, t->start, t->length);
  buf[t->length] = '\0';
  double v = strtod(buf, NULL);
  if (buf != small) free(buf);
  return v;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return c - 'A' + 10;
}

/* The lexer has validated the escapes, so decoding cannot fail. */
Value compiler_string_constant(const Token* t) {
  const char* s = t->start + 1;
  const char* end = t->start + t->length - 1;
  size_t n = 0;
  for (const char* p = s; p < end; n++) {
    if (*p == '\\') p += (p[1] == 'x') ? 4 : 2;
    else p++;
  }
  ObjString* str = string_new(n);
  size_t k = 0;
  for (const char* p = s; p < end; k++) {
    if (*p != '\\') {
      str->chars[k] = *p++;
      continue;
    }
    switch (p[1]) {
      case 'n': str->chars[k] = '\n'; p += 2; break;
      case 't': str->chars[k] = '\t'; p += 2; break;
      case 'r': str->chars[k] = '\r'; p += 2; break;
      case '0': str->chars[k] = '\0'; p += 2; break;
      case 'x': str->chars[k] = (char)(hex_val(p[2]) * 16 + hex_val(p[3])); p += 4; break;
      default: str->chars[k] = p[1]; p += 2; break; /* \\ and \" */
    }
  }
  return OBJ_VAL(string_intern(str));
}

/* ------------------------------------------------------------------ expressions */

static void p_number(bool can_assign) {
  (void)can_assign;
  emit_constant(NUM_VAL(compiler_parse_number(&parser.previous)), parser.previous.line);
}

static void p_string(bool can_assign) {
  (void)can_assign;
  emit_constant(compiler_string_constant(&parser.previous), parser.previous.line);
}

static void p_literal(bool can_assign) {
  (void)can_assign;
  int line = parser.previous.line;
  switch (parser.previous.type) {
    case T_TRUE: emit_op(OP_TRUE, line); break;
    case T_FALSE: emit_op(OP_FALSE, line); break;
    default: emit_op(OP_NIL, line); break;
  }
}

static void p_group(bool can_assign) {
  (void)can_assign;
  expression();
  consume(T_RPAREN, "expected ')' after expression");
}

static void p_list(bool can_assign) {
  (void)can_assign;
  int line = parser.previous.line;
  int n = 0;
  if (!check(T_RBRACKET)) {
    do {
      expression();
      n++;
      push_pending(1);
      if (n > 0xffff) err_prev("too many items in one list literal");
    } while (match(T_COMMA));
  }
  consume(T_RBRACKET, "expected ']' after list items");
  current->pending -= n;
  emit_op(OP_LIST, line);
  emit_u16(n, line);
}

static void p_unary(bool can_assign) {
  (void)can_assign;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  parse_precedence(PREC_UNARY);
  emit_op(op == T_MINUS ? OP_NEG : OP_NOT, line);
}

static void p_fn(bool can_assign) {
  (void)can_assign;
  function(NULL, FN_FUNCTION, "expected '(' after 'fn'");
}

static void p_variable(bool can_assign) {
  Token t = parser.previous;
  if (is_underscore(&t)) err_prev("'_' is reserved");
  if (can_assign && match(T_ASSIGN)) {
    expression();
    named_set(&t);
  } else {
    named_get(&t);
  }
}

static void i_binary(bool can_assign) {
  (void)can_assign;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  push_pending(1); /* the left operand */
  parse_precedence((Precedence)(get_rule(op)->prec + 1));
  current->pending--;
  switch (op) {
    case T_PLUS: emit_op(OP_ADD, line); break;
    case T_MINUS: emit_op(OP_SUB, line); break;
    case T_STAR: emit_op(OP_MUL, line); break;
    case T_SLASH: emit_op(OP_DIV, line); break;
    case T_PERCENT: emit_op(OP_MOD, line); break;
    case T_EQ: emit_op(OP_EQ, line); break;
    case T_NE: emit_op(OP_NE, line); break;
    case T_LT: emit_op(OP_LT, line); break;
    case T_LE: emit_op(OP_LE, line); break;
    case T_GT: emit_op(OP_GT, line); break;
    default: emit_op(OP_GE, line); break;
  }
}

/* `and` / `or` keep the operand that decided the result (SPEC 3.3). */
static void i_logical(bool can_assign) {
  (void)can_assign;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  int end = emit_jump(op == T_AND ? OP_JMPF : OP_JMPT, line);
  emit_op(OP_POP, line);
  parse_precedence((Precedence)(get_rule(op)->prec + 1));
  patch_jump(end);
}

/* Arguments after the opening parenthesis; the callee (or receiver) is already pushed. */
static int args(void) {
  int n = 0;
  push_pending(1); /* callee / receiver */
  if (!check(T_RPAREN)) {
    do {
      expression();
      n++;
      push_pending(1);
      if (n > ARGS_MAX) err_prev("can't have more than 255 arguments");
    } while (match(T_COMMA));
  }
  consume(T_RPAREN, "expected ')' after arguments");
  current->pending -= n + 1;
  return n;
}

static void i_call(bool can_assign) {
  (void)can_assign;
  int line = parser.previous.line;
  int argc = args();
  emit_op(OP_CALL, line);
  emit_byte(argc, line);
}

static void i_dot(bool can_assign) {
  int line = parser.previous.line;
  Token name = consume_ident("expected field name after '.'");
  int k = identifier_constant(&name);
  if (can_assign && match(T_ASSIGN)) {
    push_pending(1);
    expression();
    current->pending--;
    emit_op(OP_SETF, line);
    emit_u16(k, line);
    emit_u16(ic_slot(), line);
  } else if (match(T_LPAREN)) {
    int argc = args();
    emit_op(OP_INVOKE, line);
    emit_u16(k, line);
    emit_byte(argc, line);
    emit_u16(ic_slot(), line);
  } else {
    emit_op(OP_GETF, line);
    emit_u16(k, line);
    emit_u16(ic_slot(), line);
  }
}

static void i_index(bool can_assign) {
  int line = parser.previous.line;
  push_pending(1);
  expression();
  consume(T_RBRACKET, "expected ']' after index");
  if (can_assign && match(T_ASSIGN)) {
    push_pending(1);
    expression();
    current->pending -= 2;
    emit_op(OP_INDEX_SET, line);
  } else {
    current->pending--;
    emit_op(OP_INDEX, line);
  }
}

static const ParseRule rules[T_COUNT] = {
    [T_LPAREN] = {p_group, i_call, PREC_CALL},
    [T_LBRACKET] = {p_list, i_index, PREC_CALL},
    [T_DOT] = {NULL, i_dot, PREC_CALL},
    [T_MINUS] = {p_unary, i_binary, PREC_TERM},
    [T_PLUS] = {NULL, i_binary, PREC_TERM},
    [T_SLASH] = {NULL, i_binary, PREC_FACTOR},
    [T_STAR] = {NULL, i_binary, PREC_FACTOR},
    [T_PERCENT] = {NULL, i_binary, PREC_FACTOR},
    [T_NOT] = {p_unary, NULL, PREC_NONE},
    [T_EQ] = {NULL, i_binary, PREC_EQUALITY},
    [T_NE] = {NULL, i_binary, PREC_EQUALITY},
    [T_LT] = {NULL, i_binary, PREC_COMPARISON},
    [T_LE] = {NULL, i_binary, PREC_COMPARISON},
    [T_GT] = {NULL, i_binary, PREC_COMPARISON},
    [T_GE] = {NULL, i_binary, PREC_COMPARISON},
    [T_AND] = {NULL, i_logical, PREC_AND},
    [T_OR] = {NULL, i_logical, PREC_OR},
    [T_FN] = {p_fn, NULL, PREC_NONE},
    [T_TRUE] = {p_literal, NULL, PREC_NONE},
    [T_FALSE] = {p_literal, NULL, PREC_NONE},
    [T_NIL] = {p_literal, NULL, PREC_NONE},
    [T_IDENT] = {p_variable, NULL, PREC_NONE},
    [T_NUMBER] = {p_number, NULL, PREC_NONE},
    [T_STRING] = {p_string, NULL, PREC_NONE},
};

static const ParseRule* get_rule(TokenType t) { return &rules[t]; }

/* Pratt's loop: consume a prefix, then keep consuming infix operators whose
 * precedence is at least `prec`. Left associativity is obtained by the infix
 * handlers asking for prec + 1 on their right side; assignment passes ASSIGN
 * itself (right associative). can_assign is true only at assignment level, so
 * `a + b = c` leaves a dangling `=` that is reported here. */
static void parse_precedence(Precedence prec) {
  enter();
  ParseFn prefix = get_rule(parser.current.type)->prefix;
  if (prefix == NULL) err_cur("expected expression");
  bool can_assign = prec <= PREC_ASSIGN;
  advance();
  prefix(can_assign);
  for (;;) {
    const ParseRule* r = get_rule(parser.current.type);
    if (r->infix == NULL || prec > r->prec) break;
    advance();
    r->infix(can_assign);
  }
  if (can_assign && check(T_ASSIGN)) {
    advance();
    err_prev("invalid assignment target");
  }
  leave();
}

static void expression(void) { parse_precedence(PREC_ASSIGN); }

/* ------------------------------------------------------------------ functions */

static void init_compiler(Compiler* c, FnKind kind) {
  c->enclosing = current;
  c->function = NULL; /* the collector skips NULL while new_function allocates */
  c->kind = kind;
  c->local_count = 0;
  c->scope_depth = kind == FN_SCRIPT ? 0 : 1; /* parameters and body share scope 1 (D22) */
  c->loop = NULL;
  c->pending = 0;
  current = c;
  c->function = new_function();
}

static ObjFunction* end_compiler(void) {
  emit_op(OP_NIL, parser.previous.line);
  emit_op(OP_RET, parser.previous.line);
  ObjFunction* f = current->function;
#if TARN_INLINE_CACHE
  /* f is still reachable through the compiler chain while this allocation may collect */
  if (f->ic_count > 0) {
    f->ics = GROW_ARRAY(InlineCache, NULL, 0, f->ic_count);
    memset(f->ics, 0, sizeof(InlineCache) * (size_t)f->ic_count);
  }
#endif
  current = current->enclosing;
  return f;
}

static void function(const Token* name, FnKind kind, const char* paren_msg) {
  Compiler c;
  init_compiler(&c, kind);
  if (name) c.function->name = copy_string(name->start, name->length);
  consume(T_LPAREN, paren_msg);
  int nparams = 0;
  if (kind == FN_METHOD) {
    if (!check(T_IDENT)) err_cur("first parameter of a method must be 'self'");
    advance();
    if (parser.previous.length != 4 || memcmp(parser.previous.start, "self", 4) != 0)
      err_prev("first parameter of a method must be 'self'");
    declare(parser.previous, false, "variable '%.*s' already declared in this scope");
    nparams = 1;
    if (match(T_COMMA)) goto more;
    consume(T_RPAREN, "expected ')' after parameters");
    goto body;
  }
  if (match(T_RPAREN)) goto body;
more:
  do {
    Token p = consume_ident("expected parameter name");
    declare(p, false, "duplicate parameter '%.*s'");
    nparams++;
    if (nparams > ARGS_MAX) err_prev("can't have more than 255 parameters");
  } while (match(T_COMMA));
  consume(T_RPAREN, "expected ')' after parameters");
body:
  c.function->arity = nparams;
  consume(T_LBRACE, "expected '{' before function body");
  while (!check(T_RBRACE) && !check(T_EOF)) declaration();
  consume(T_RBRACE, "expected '}' after block");
  ObjFunction* f = end_compiler();
  int line = parser.previous.line;
  int k = make_constant(OBJ_VAL(f)); /* roots f before anything else can allocate */
  emit_op(OP_CLOSURE, line);
  emit_u16(k, line);
  for (int i = 0; i < f->upvalue_count; i++) {
    emit_byte(c.upvalues[i].is_local ? 1 : 0, line);
    emit_byte(c.upvalues[i].index, line);
  }
}

/* ------------------------------------------------------------------ declarations */

static void let_decl(void) {
  Token name = consume_ident("expected variable name");
  bool global = is_global_scope();
  int slot = 0;
  if (global) slot = global_slot(&name);
  else declare(name, true, "variable '%.*s' already declared in this scope");
  if (match(T_ASSIGN)) expression();
  else emit_op(OP_NIL, parser.previous.line);
  consume(T_SEMI, "expected ';' after variable declaration");
  if (global) {
    emit_op(OP_DEFG, parser.previous.line);
    emit_u16(slot, parser.previous.line);
  } else {
    current->locals[current->local_count - 1].pending = false;
  }
}

static void fn_decl(void) {
  Token name = consume_ident("expected function name");
  bool global = is_global_scope();
  int slot = 0;
  if (global) slot = global_slot(&name);
  else declare(name, false, "variable '%.*s' already declared in this scope");
  function(&name, FN_FUNCTION, "expected '(' after function name");
  if (global) {
    emit_op(OP_DEFG, parser.previous.line);
    emit_u16(slot, parser.previous.line);
  }
}

static bool list_has(int which, int base, ObjString* s) {
  for (int i = base; i < lists[which].count; i++)
    if ((ObjString*)lists[which].items[i] == s) return true;
  return false;
}

static ObjString* constant_string(int idx) { return AS_STRING(chunk()->constants.values[idx]); }

static void rec_decl(void) {
  Token name = consume_ident("expected record name");
  bool global = is_global_scope();
  int slot = 0;
  if (global) slot = global_slot(&name);
  else declare(name, false, "variable '%.*s' already declared in this scope");
  consume(T_LPAREN, "expected '(' after record name");
  int line = parser.previous.line;
  int name_k = identifier_constant(&name);
  int base = lists[L_NAMES].count;
  emit_op(OP_REC, line);
  emit_u16(name_k, line);
  int count_at = chunk()->count;
  emit_u16(0, line); /* field count, patched below */
  int nfields = 0;
  if (!check(T_RPAREN)) {
    do {
      Token f = consume_ident("expected field name");
      int k = identifier_constant(&f);
      ObjString* fs = constant_string(k);
      if (list_has(L_NAMES, base, fs)) err_prev("duplicate field '%.*s'", (int)f.length, f.start);
      list_push(L_NAMES, (size_t)fs);
      if (++nfields > 0xffff) err_prev("too many fields in one record");
      emit_u16(k, line);
    } while (match(T_COMMA));
  }
  chunk()->code[count_at] = (uint8_t)(nfields & 0xff);
  chunk()->code[count_at + 1] = (uint8_t)((nfields >> 8) & 0xff);
  consume(T_RPAREN, "expected ')' after fields");
  int mbase = lists[L_NAMES].count;
  if (match(T_LBRACE)) {
    while (!check(T_RBRACE) && !check(T_EOF)) {
      consume(T_FN, "expected 'fn' or '}' in record body");
      Token m = consume_ident("expected method name");
      int mk = identifier_constant(&m);
      ObjString* ms = constant_string(mk);
      if (list_has(L_NAMES, base, ms) && !list_has(L_NAMES, mbase, ms))
        err_prev("method '%.*s' conflicts with a field", (int)m.length, m.start);
      if (list_has(L_NAMES, mbase, ms)) err_prev("duplicate method '%.*s'", (int)m.length, m.start);
      list_push(L_NAMES, (size_t)ms);
      function(&m, FN_METHOD, "expected '(' after method name");
      emit_op(OP_METHOD, m.line);
      emit_u16(mk, m.line);
    }
    consume(T_RBRACE, "expected '}' after record body");
  }
  lists[L_NAMES].count = base;
  if (global) {
    emit_op(OP_DEFG, parser.previous.line);
    emit_u16(slot, parser.previous.line);
  }
}

static void declaration(void) {
  enter();
  if (match(T_LET)) let_decl();
  else if (match(T_FN)) fn_decl();
  else if (match(T_REC)) rec_decl();
  else statement();
  leave();
}

/* ------------------------------------------------------------------ statements */

static void block_rest(void) {
  begin_scope();
  while (!check(T_RBRACE) && !check(T_EOF)) declaration();
  consume(T_RBRACE, "expected '}' after block");
  end_scope();
}

static void block_after(const char* msg) {
  consume(T_LBRACE, msg);
  block_rest();
}

static void if_stmt(void) {
  expression();
  int then_jump = emit_jump(OP_JMPF_POP, parser.previous.line);
  block_after("expected '{' after if condition");
  if (match(T_ELSE)) {
    int else_jump = emit_jump(OP_JMP, parser.previous.line);
    patch_jump(then_jump);
    if (check(T_IF)) statement();
    else block_after("expected 'if' or '{' after 'else'");
    patch_jump(else_jump);
  } else {
    patch_jump(then_jump);
  }
}

static void loop_enter(Loop* l, int scope_depth, int start) {
  l->enclosing = current->loop;
  l->scope_depth = scope_depth;
  l->start = start;
  l->break_base = lists[L_BREAK].count;
  l->cont_base = lists[L_CONT].count;
  current->loop = l;
}

static void while_stmt(void) {
  int top = chunk()->count;
  expression();
  int exit_jump = emit_jump(OP_JMPF_POP, parser.previous.line);
  Loop loop;
  loop_enter(&loop, current->scope_depth, top);
  block_after("expected '{' after while condition");
  emit_loop(top, parser.previous.line);
  patch_jump(exit_jump);
  patch_list(L_BREAK, loop.break_base);
  current->loop = loop.enclosing;
}

static void for_stmt(void) {
  int line = parser.previous.line;
  Token var = consume_ident("expected loop variable name");
  consume(T_IN, "expected 'in' after loop variable");
  begin_scope(); /* outer scope: the hidden loop state */
  expression();
  bool range = false;
  int a, b = 0; /* hidden slots: (cur, end) or (list, index) */
  if (match(T_DOTDOT)) {
    range = true;
    a = add_local((Token){T_IDENT, "", 0, line}, false, true);
    expression();
    b = add_local((Token){T_IDENT, "", 0, line}, false, true);
    emit_op(OP_RANGE_CHECK, line);
  } else {
    emit_op(OP_LIST_CHECK, line);
    a = add_local((Token){T_IDENT, "", 0, line}, false, true);
    emit_constant(NUM_VAL(0), line);
    b = add_local((Token){T_IDENT, "", 0, line}, false, true);
  }
  consume(T_LBRACE, "expected '{' after for header");
  int top = chunk()->count;
  if (range) { /* cur < end */
    emit_op(OP_GETL, line); emit_byte(a, line);
    emit_op(OP_GETL, line); emit_byte(b, line);
  } else { /* index < len(list) */
    emit_op(OP_GETL, line); emit_byte(b, line);
    emit_op(OP_GETL, line); emit_byte(a, line);
    emit_op(OP_LEN, line);
  }
  emit_op(OP_LT, line);
  int exit_jump = emit_jump(OP_JMPF_POP, line);

  Loop loop;
  loop_enter(&loop, current->scope_depth, -1);
  begin_scope(); /* the loop variable: a fresh copy per iteration */
  declare(var, false, "variable '%.*s' already declared in this scope");
  if (range) {
    emit_op(OP_GETL, line); emit_byte(a, line);
  } else {
    emit_op(OP_GETL, line); emit_byte(a, line);
    emit_op(OP_GETL, line); emit_byte(b, line);
    emit_op(OP_INDEX, line);
  }
  block_rest();
  end_scope(); /* closes the variable if a closure captured it */
  patch_list(L_CONT, loop.cont_base);
  int idx = range ? a : b; /* the counter that advances */
  emit_op(OP_GETL, line); emit_byte(idx, line);
  emit_constant(NUM_VAL(1), line);
  emit_op(OP_ADD, line);
  emit_op(OP_SETL, line); emit_byte(idx, line);
  emit_op(OP_POP, line);
  emit_loop(top, line);
  patch_jump(exit_jump);
  patch_list(L_BREAK, loop.break_base);
  current->loop = loop.enclosing;
  end_scope();
}

static void return_stmt(void) {
  if (current->kind == FN_SCRIPT) err_prev("'return' outside of a function");
  int line = parser.previous.line;
  if (check(T_SEMI)) emit_op(OP_NIL, line);
  else expression();
  consume(T_SEMI, "expected ';' after return value");
  emit_op(OP_RET, line);
}

static void loop_jump(bool is_break) {
  const char* word = is_break ? "break" : "continue";
  if (current->loop == NULL) err_prev("'%s' outside of a loop", word);
  int line = parser.previous.line;
  consume(T_SEMI, is_break ? "expected ';' after 'break'" : "expected ';' after 'continue'");
  discard_locals(current->loop->scope_depth);
  if (is_break) {
    list_push(L_BREAK, (size_t)emit_jump(OP_JMP, line));
  } else if (current->loop->start >= 0) {
    emit_loop(current->loop->start, line);
  } else {
    list_push(L_CONT, (size_t)emit_jump(OP_JMP, line));
  }
}

/* ------------------------------------------------------------------ match */

typedef struct {
  int s_slot;    /* local slot of the hidden subject */
  int arm_base;  /* locals before the arm's bindings */
  int path_len;  /* steps from the subject to the value being tested */
  uint8_t path_kind[256]; /* 0 = list element, 1 = record field */
  uint8_t path_idx[256];
} MatchCtx;

static void emit_path(MatchCtx* m, int line) {
  emit_op(OP_GETL, line);
  emit_byte(m->s_slot, line);
  for (int i = 0; i < m->path_len; i++) {
    emit_op(m->path_kind[i] ? OP_FIELDC : OP_INDEXC, line);
    emit_byte(m->path_idx[i], line);
  }
}

/* A failed test unwinds the bindings made so far in this arm and jumps to the next arm. */
static void emit_fail(MatchCtx* m, int line) {
  int k = current->local_count - m->arm_base;
  emit_op(OP_JMPF_UNWIND, line);
  emit_byte(k, line);
  emit_u16(0xffff, line);
  list_push(L_FAIL, (size_t)(chunk()->count - 2));
}

static void path_step(MatchCtx* m, int kind, int idx) {
  m->path_kind[m->path_len] = (uint8_t)kind;
  m->path_idx[m->path_len] = (uint8_t)idx;
  m->path_len++;
}

static void pattern(MatchCtx* m);

static void bind_name(MatchCtx* m, Token name) {
  declare(name, true, "duplicate binding '%.*s' in pattern");
  emit_path(m, name.line); /* the value stays on the stack as the new local */
}

static void literal_test(MatchCtx* m, Value v, int line) {
  int k = make_constant(v); /* roots a string literal before emitting can allocate */
  emit_path(m, line);
  emit_op(OP_CONST, line);
  emit_u16(k, line);
  emit_op(OP_EQ, line);
  emit_fail(m, line);
}

static void list_pattern(MatchCtx* m) {
  int line = parser.previous.line;
  emit_path(m, line);
  emit_op(OP_LEN_EQ, line);
  int len_at = chunk()->count;
  emit_byte(0, line); /* length, patched; the opcode becomes LEN_GE when there is a rest */
  emit_fail(m, line);
  int n = 0;
  bool rest = false;
  if (!check(T_RBRACKET)) {
    for (;;) {
      if (match(T_DOTDOT)) {
        if (!check(T_IDENT)) err_cur("expected name or '_' after '..'");
        advance();
        if (!is_underscore(&parser.previous)) {
          bind_name(m, parser.previous);
          /* bind_name pushed the list; turn it into the rest */
          emit_op(OP_SLICE, parser.previous.line);
          emit_byte(n, parser.previous.line);
        }
        rest = true;
        if (check(T_COMMA)) err_cur("'..' must be the last element of a list pattern");
        break;
      }
      path_step(m, 0, n);
      pattern(m);
      m->path_len--;
      n++;
      if (n > ARGS_MAX) err_prev("can't have more than 255 patterns in one list or record pattern");
      if (!match(T_COMMA)) break;
    }
  }
  consume(T_RBRACKET, "expected ']' after list pattern");
  chunk()->code[len_at - 1] = (uint8_t)(rest ? OP_LEN_GE : OP_LEN_EQ);
  chunk()->code[len_at] = (uint8_t)n;
}

static void record_pattern(MatchCtx* m, Token name) {
  int line = name.line;
  emit_path(m, line);
  named_get(&name); /* resolved before any binding of this pattern exists */
  emit_op(OP_REC_TEST, line);
  int n_at = chunk()->count;
  emit_byte(0, line); /* sub-pattern count, patched */
  emit_u16(identifier_constant(&name), line);
  emit_fail(m, line);
  advance(); /* '(' */
  int n = 0;
  if (!check(T_RPAREN)) {
    do {
      path_step(m, 1, n);
      pattern(m);
      m->path_len--;
      n++;
      if (n > ARGS_MAX) err_prev("can't have more than 255 patterns in one list or record pattern");
    } while (match(T_COMMA));
  }
  consume(T_RPAREN, "expected ')' after record pattern");
  chunk()->code[n_at] = (uint8_t)n;
}

static void pattern(MatchCtx* m) {
  enter();
  Token t = parser.current;
  switch (t.type) {
    case T_IDENT:
      advance();
      if (is_underscore(&t)) break;
      if (check(T_LPAREN)) record_pattern(m, t);
      else bind_name(m, t);
      break;
    case T_NUMBER:
      advance();
      literal_test(m, NUM_VAL(compiler_parse_number(&t)), t.line);
      break;
    case T_STRING:
      advance();
      literal_test(m, compiler_string_constant(&t), t.line);
      break;
    case T_TRUE:
    case T_FALSE:
    case T_NIL: {
      advance();
      emit_path(m, t.line);
      emit_op(t.type == T_TRUE ? OP_TRUE : t.type == T_FALSE ? OP_FALSE : OP_NIL, t.line);
      emit_op(OP_EQ, t.line);
      emit_fail(m, t.line);
      break;
    }
    case T_MINUS:
      advance();
      if (!check(T_NUMBER)) err_cur("expected number after '-'");
      advance();
      literal_test(m, NUM_VAL(-compiler_parse_number(&parser.previous)), parser.previous.line);
      break;
    case T_LBRACKET:
      advance();
      list_pattern(m);
      break;
    default: err_cur("expected pattern");
  }
  leave();
}

static void arm(MatchCtx* m) {
  begin_scope(); /* the arm's bindings */
  m->arm_base = current->local_count;
  m->path_len = 0;
  int fail_base = lists[L_FAIL].count;
  pattern(m);
  unpend_all();
  if (match(T_IF)) {
    int line = parser.previous.line;
    expression();
    int k = current->local_count - m->arm_base;
    emit_op(OP_JMPF_UNWIND, line);
    emit_byte(k, line);
    emit_u16(0xffff, line);
    list_push(L_FAIL, (size_t)(chunk()->count - 2));
  }
  consume(T_ARROW, "expected '=>' after pattern");
  block_after("expected '{' after '=>'");
  end_scope();
  list_push(L_EXIT, (size_t)emit_jump(OP_JMP, parser.previous.line));
  patch_list(L_FAIL, fail_base); /* a failing arm continues with the next one */
}

static void match_stmt(void) {
  int line = parser.previous.line;
  begin_scope();
  expression(); /* the subject stays on the stack as a hidden local */
  MatchCtx m;
  m.s_slot = add_local((Token){T_IDENT, "", 0, line}, false, true);
  int exit_base = lists[L_EXIT].count;
  consume(T_LBRACE, "expected '{' after match value");
  while (!check(T_RBRACE) && !check(T_EOF)) arm(&m);
  consume(T_RBRACE, "expected '}' after match arms");
  emit_op(OP_MATCH_FAIL, line);
  patch_list(L_EXIT, exit_base);
  end_scope();
}

static void statement(void) {
  enter();
  if (match(T_IF)) if_stmt();
  else if (match(T_WHILE)) while_stmt();
  else if (match(T_FOR)) for_stmt();
  else if (match(T_MATCH)) match_stmt();
  else if (match(T_RETURN)) return_stmt();
  else if (match(T_BREAK)) loop_jump(true);
  else if (match(T_CONTINUE)) loop_jump(false);
  else if (match(T_LBRACE)) block_rest();
  else {
    expression();
    consume(T_SEMI, "expected ';' after expression");
    emit_op(OP_POP, parser.previous.line);
  }
  leave();
}

/* ------------------------------------------------------------------ entry point */

ObjFunction* compile(const char* source, size_t length) {
  lexer_init(&parser.lexer, source, length);
  parser.depth = 0;
  memset(&parser.current, 0, sizeof parser.current);
  memset(&parser.previous, 0, sizeof parser.previous);
  for (int i = 0; i < L_COUNT; i++) lists[i].count = 0;
  current = NULL;
  if (setjmp(parser.fail)) {
    current = NULL;
    return NULL;
  }
  Compiler script;
  init_compiler(&script, FN_SCRIPT);
  advance();
  while (!check(T_EOF)) declaration();
  ObjFunction* f = end_compiler();
  return f;
}
