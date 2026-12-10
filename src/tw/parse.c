/* tw/parse.c: Pratt parser that builds a syntax tree (tarn-tw).
 *
 * It is the tree-building twin of src/compiler.c and follows it handler by handler: the same rule table, the
 * same one-token lookahead, the same nesting counter, the same scope resolution (a local being initialised and
 * the bindings of a pattern are `pending`, loops and `match` own hidden locals that count toward the 256-local
 * limit) and the same error texts at the same token, so the first syntax error is identical in all three
 * implementations. Differences: handlers return a Node* (infix handlers also receive the left operand), and
 * the C-only limits of the bytecode (65536 constants, 16-bit jumps, inline-cache slots) do not exist here.
 * Nodes come from a bump arena freed by tw_free_ast().
 */
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../compiler.h"
#include "../lexer.h"
#include "../memory.h"
#include "../vm.h"
#include "ast.h"

typedef enum {
  PREC_NONE, PREC_ASSIGN, PREC_OR, PREC_AND, PREC_EQUALITY, PREC_COMPARISON, PREC_TERM, PREC_FACTOR,
  PREC_UNARY, PREC_CALL, PREC_PRIMARY
} Precedence;

typedef Node* (*ParseFn)(bool can_assign, Node* left);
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
  bool hidden;
} Local;

typedef struct Loop {
  struct Loop* enclosing;
} Loop;

typedef enum { FN_SCRIPT, FN_FUNCTION, FN_METHOD } FnKind;

typedef struct Compiler {
  struct Compiler* enclosing;
  TwFunc* tf;
  FnKind kind;
  Local locals[LOCALS_MAX];
  int local_count;
  int scope_depth;
  Loop* loop;
} Compiler;

typedef struct {
  Lexer lexer;
  Token current;
  Token previous;
  int depth;
  jmp_buf fail;
} Parser;

static Parser parser;
static Compiler* current = NULL;

/* ------------------------------------------------------------------ arena and scratch stack */

typedef struct Chunk_ {
  struct Chunk_* next;
  size_t used;
  size_t cap;
  char data[];
} ArenaChunk;

static ArenaChunk* arena = NULL;

static void* alloc(size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (!arena || arena->used + n > arena->cap) {
    size_t cap = n > (1u << 20) ? n : (1u << 20);
    ArenaChunk* c = (ArenaChunk*)malloc(sizeof(ArenaChunk) + cap);
    if (!c) {
      fprintf(stderr, "tarn-tw: out of memory\n");
      exit(70);
    }
    c->next = arena;
    c->used = 0;
    c->cap = cap;
    arena = c;
  }
  void* p = arena->data + arena->used;
  arena->used += n;
  memset(p, 0, n);
  return p;
}

void tw_free_ast(void) {
  while (arena) {
    ArenaChunk* n = arena->next;
    free(arena);
    arena = n;
  }
}

/* A stack of pointers: collect children while parsing, then copy them into the arena. */
static void** scratch = NULL;
static int scratch_n = 0, scratch_cap = 0;

static void spush(void* p) {
  if (scratch_n == scratch_cap) {
    scratch_cap = scratch_cap ? scratch_cap * 2 : 256;
    scratch = (void**)realloc(scratch, sizeof(void*) * (size_t)scratch_cap);
    if (!scratch) {
      fprintf(stderr, "tarn-tw: out of memory\n");
      exit(70);
    }
  }
  scratch[scratch_n++] = p;
}

static void** take(int base, int* count) {
  int n = scratch_n - base;
  void** out = (void**)alloc(sizeof(void*) * (size_t)(n ? n : 1));
  if (n) memcpy(out, scratch + base, sizeof(void*) * (size_t)n);
  scratch_n = base;
  *count = n;
  return out;
}

static Node* mk(NodeType t, int line) {
  Node* n = (Node*)alloc(sizeof(Node));
  n->type = t;
  n->line = line;
  n->slot = n->slot2 = n->slot3 = -1;
  return n;
}

static Node* mk_const(Value v, int line) {
  Node* n = mk(N_CONST, line);
  n->k = v;
  return n;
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

/* ------------------------------------------------------------------ scopes and variables */

static bool is_global_scope(void) { return current->scope_depth == 0; }

static void begin_scope(void) { current->scope_depth++; }

/* Leave a scope: forget its locals; report the first slot it used and whether any local was captured. */
static void end_scope(int* first_slot, bool* captured) {
  current->scope_depth--;
  int n = current->local_count;
  *captured = false;
  while (n > 0 && current->locals[n - 1].depth > current->scope_depth) {
    n--;
    if (current->locals[n].captured) *captured = true;
  }
  *first_slot = n;
  current->local_count = n;
}

static int add_local(Token name, bool pending, bool hidden) {
  if (current->local_count == LOCALS_MAX) err_prev("too many local variables in function");
  Local* l = &current->locals[current->local_count++];
  l->name = name;
  l->depth = current->scope_depth;
  l->captured = false;
  l->pending = pending;
  l->hidden = hidden;
  if (current->local_count > current->tf->max_locals) current->tf->max_locals = current->local_count;
  return current->local_count - 1;
}

static bool names_equal(const Token* a, const Token* b) {
  return a->length == b->length && memcmp(a->start, b->start, a->length) == 0;
}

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
  TwFunc* tf = c->tf;
  int n = tf->fn->upvalue_count;
  for (int i = 0; i < n; i++)
    if (tf->upvalues[i].index == index && tf->upvalues[i].is_local == is_local) return i;
  if (n == UPVALUES_MAX) err_prev("too many closure variables in function");
  tf->upvalues[n].is_local = is_local;
  tf->upvalues[n].index = (uint8_t)index;
  return tf->fn->upvalue_count++;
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

static Node* named_get(const Token* name) {
  int arg = resolve_local(current, name);
  Node* n;
  if (arg >= 0) {
    n = mk(N_GETL, name->line);
  } else if ((arg = resolve_upvalue(current, name)) >= 0) {
    n = mk(N_GETU, name->line);
  } else {
    arg = global_slot(name);
    n = mk(N_GETG, name->line);
  }
  n->slot = arg;
  return n;
}

static Node* named_set(const Token* name, Node* value) {
  int arg = resolve_local(current, name);
  Node* n;
  if (arg >= 0) {
    n = mk(N_SETL, name->line);
  } else if ((arg = resolve_upvalue(current, name)) >= 0) {
    n = mk(N_SETU, name->line);
  } else {
    arg = global_slot(name);
    n = mk(N_SETG, name->line);
  }
  n->slot = arg;
  n->a = value;
  return n;
}

/* ------------------------------------------------------------------ forward declarations */

static Node* expression(void);
static Node* declaration(void);
static Node* statement(void);
static Node* parse_precedence(Precedence prec);
static Node* block_rest(void);
static Node* block_after(const char* msg);
static Node* function(const Token* name, FnKind kind, const char* paren_msg);
static const ParseRule* get_rule(TokenType t);

/* ------------------------------------------------------------------ expressions */

static Node* p_number(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  return mk_const(NUM_VAL(compiler_parse_number(&parser.previous)), parser.previous.line);
}

static Node* p_string(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  return mk_const(compiler_string_constant(&parser.previous), parser.previous.line);
}

static Node* p_literal(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  Value v = parser.previous.type == T_TRUE ? BOOL_VAL(true) : parser.previous.type == T_FALSE ? BOOL_VAL(false) : NIL_VAL;
  return mk_const(v, parser.previous.line);
}

static Node* p_group(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  Node* e = expression();
  consume(T_RPAREN, "expected ')' after expression");
  return e;
}

static Node* p_list(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  int line = parser.previous.line;
  int base = scratch_n, n = 0;
  if (!check(T_RBRACKET)) {
    do {
      spush(expression());
      n++;
      if (n > 0xffff) err_prev("too many items in one list literal");
    } while (match(T_COMMA));
  }
  consume(T_RBRACKET, "expected ']' after list items");
  Node* l = mk(N_LIST, line);
  l->items = (Node**)take(base, &l->nitems);
  return l;
}

static Node* p_unary(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  Node* n = mk(op == T_MINUS ? N_NEG : N_NOT, line);
  n->a = parse_precedence(PREC_UNARY);
  return n;
}

static Node* p_fn(bool can_assign, Node* left) {
  (void)can_assign, (void)left;
  return function(NULL, FN_FUNCTION, "expected '(' after 'fn'");
}

static Node* p_variable(bool can_assign, Node* left) {
  (void)left;
  Token t = parser.previous;
  if (is_underscore(&t)) err_prev("'_' is reserved");
  if (can_assign && match(T_ASSIGN)) {
    Node* v = expression();
    return named_set(&t, v);
  }
  return named_get(&t);
}

static Node* i_binary(bool can_assign, Node* left) {
  (void)can_assign;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  Node* right = parse_precedence((Precedence)(get_rule(op)->prec + 1));
  NodeType t;
  switch (op) {
    case T_PLUS: t = N_ADD; break;
    case T_MINUS: t = N_SUB; break;
    case T_STAR: t = N_MUL; break;
    case T_SLASH: t = N_DIV; break;
    case T_PERCENT: t = N_MOD; break;
    case T_EQ: t = N_EQ; break;
    case T_NE: t = N_NE; break;
    case T_LT: t = N_LT; break;
    case T_LE: t = N_LE; break;
    case T_GT: t = N_GT; break;
    default: t = N_GE; break;
  }
  Node* n = mk(t, line);
  n->a = left;
  n->b = right;
  return n;
}

static Node* i_logical(bool can_assign, Node* left) {
  (void)can_assign;
  TokenType op = parser.previous.type;
  int line = parser.previous.line;
  Node* right = parse_precedence((Precedence)(get_rule(op)->prec + 1));
  Node* n = mk(op == T_AND ? N_AND : N_OR, line);
  n->a = left;
  n->b = right;
  return n;
}

/* Arguments after the opening parenthesis; they are left on the scratch stack from `base`. */
static int args(void) {
  int n = 0;
  if (!check(T_RPAREN)) {
    do {
      spush(expression());
      n++;
      if (n > ARGS_MAX) err_prev("can't have more than 255 arguments");
    } while (match(T_COMMA));
  }
  consume(T_RPAREN, "expected ')' after arguments");
  return n;
}

static Node* i_call(bool can_assign, Node* left) {
  (void)can_assign;
  int line = parser.previous.line;
  int base = scratch_n;
  args();
  Node* n = mk(N_CALL, line);
  n->a = left;
  n->items = (Node**)take(base, &n->nitems);
  return n;
}

static Node* i_dot(bool can_assign, Node* left) {
  int line = parser.previous.line;
  Token name = consume_ident("expected field name after '.'");
  ObjString* s = copy_string(name.start, name.length);
  if (can_assign && match(T_ASSIGN)) {
    Node* n = mk(N_SETF, line);
    n->a = left;
    n->b = expression();
    n->name = s;
    return n;
  }
  if (match(T_LPAREN)) {
    int base = scratch_n;
    args();
    Node* n = mk(N_INVOKE, line);
    n->a = left;
    n->name = s;
    n->items = (Node**)take(base, &n->nitems);
    return n;
  }
  Node* n = mk(N_GETF, line);
  n->a = left;
  n->name = s;
  return n;
}

static Node* i_index(bool can_assign, Node* left) {
  int line = parser.previous.line;
  Node* idx = expression();
  consume(T_RBRACKET, "expected ']' after index");
  if (can_assign && match(T_ASSIGN)) {
    Node* n = mk(N_INDEX_SET, line);
    n->a = left;
    n->b = idx;
    n->c = expression();
    return n;
  }
  Node* n = mk(N_INDEX, line);
  n->a = left;
  n->b = idx;
  return n;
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

/* Pratt's loop, as in compiler.c; the left operand is threaded through instead of living on a stack. */
static Node* parse_precedence(Precedence prec) {
  enter();
  ParseFn prefix = get_rule(parser.current.type)->prefix;
  if (prefix == NULL) err_cur("expected expression");
  bool can_assign = prec <= PREC_ASSIGN;
  advance();
  Node* left = prefix(can_assign, NULL);
  for (;;) {
    const ParseRule* r = get_rule(parser.current.type);
    if (r->infix == NULL || prec > r->prec) break;
    advance();
    left = r->infix(can_assign, left);
  }
  if (can_assign && check(T_ASSIGN)) {
    advance();
    err_prev("invalid assignment target");
  }
  leave();
  return left;
}

static Node* expression(void) { return parse_precedence(PREC_ASSIGN); }

/* ------------------------------------------------------------------ functions */

static void init_compiler(Compiler* c, FnKind kind) {
  c->enclosing = current;
  c->tf = (TwFunc*)alloc(sizeof(TwFunc));
  c->tf->fn = new_function();
  c->tf->fn->tw = c->tf;
  c->kind = kind;
  c->local_count = 0;
  c->scope_depth = kind == FN_SCRIPT ? 0 : 1; /* parameters and body share scope 1 (D22) */
  c->loop = NULL;
  current = c;
}

static Node* body_block(int line, int base) {
  Node* b = mk(N_BLOCK, line);
  b->items = (Node**)take(base, &b->nitems);
  b->slot = 0;
  return b;
}

static Node* function(const Token* name, FnKind kind, const char* paren_msg) {
  Compiler c;
  init_compiler(&c, kind);
  if (name) c.tf->fn->name = copy_string(name->start, name->length);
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
  c.tf->fn->arity = nparams;
  consume(T_LBRACE, "expected '{' before function body");
  int base = scratch_n;
  int body_line = parser.previous.line;
  while (!check(T_RBRACE) && !check(T_EOF)) spush(declaration());
  consume(T_RBRACE, "expected '}' after block");
  c.tf->body = body_block(body_line, base);
  current = c.enclosing;
  Node* n = mk(N_FN, parser.previous.line);
  n->fn = c.tf;
  return n;
}

/* ------------------------------------------------------------------ declarations */

static Node* let_decl(void) {
  Token name = consume_ident("expected variable name");
  bool global = is_global_scope();
  int slot;
  if (global) slot = global_slot(&name);
  else slot = declare(name, true, "variable '%.*s' already declared in this scope");
  Node* init;
  if (match(T_ASSIGN)) init = expression();
  else init = mk_const(NIL_VAL, parser.previous.line);
  consume(T_SEMI, "expected ';' after variable declaration");
  if (!global) current->locals[current->local_count - 1].pending = false;
  Node* n = mk(global ? N_LET_G : N_LET_L, parser.previous.line);
  n->slot = slot;
  n->a = init;
  return n;
}

static Node* fn_decl(void) {
  Token name = consume_ident("expected function name");
  bool global = is_global_scope();
  int slot;
  if (global) slot = global_slot(&name);
  else slot = declare(name, false, "variable '%.*s' already declared in this scope");
  Node* f = function(&name, FN_FUNCTION, "expected '(' after function name");
  Node* n = mk(global ? N_LET_G : N_LET_L, parser.previous.line);
  n->slot = slot;
  n->a = f;
  return n;
}

static bool names_have(ObjString** v, int n, ObjString* s) {
  for (int i = 0; i < n; i++)
    if (v[i] == s) return true;
  return false;
}

static Node* rec_decl(void) {
  Token name = consume_ident("expected record name");
  bool global = is_global_scope();
  int slot;
  if (global) slot = global_slot(&name);
  else slot = declare(name, false, "variable '%.*s' already declared in this scope");
  consume(T_LPAREN, "expected '(' after record name");
  int line = parser.previous.line;
  Node* n = mk(N_REC, line);
  n->name = copy_string(name.start, name.length);
  n->slot = slot;
  n->flag = global;
  int fbase = scratch_n;
  int nfields = 0;
  if (!check(T_RPAREN)) {
    do {
      Token f = consume_ident("expected field name");
      ObjString* fs = copy_string(f.start, f.length);
      if (names_have((ObjString**)(scratch + fbase), scratch_n - fbase, fs))
        err_prev("duplicate field '%.*s'", (int)f.length, f.start);
      spush(fs);
      if (++nfields > 0xffff) err_prev("too many fields in one record");
    } while (match(T_COMMA));
  }
  consume(T_RPAREN, "expected ')' after fields");
  int fcount;
  n->fields = (ObjString**)take(fbase, &fcount);
  n->nitems = fcount;
  /* methods: names seen so far are the fields (copied above), then the methods */
  int mbase = scratch_n;
  int mcount = 0;
  if (match(T_LBRACE)) {
    while (!check(T_RBRACE) && !check(T_EOF)) {
      consume(T_FN, "expected 'fn' or '}' in record body");
      Token m = consume_ident("expected method name");
      ObjString* ms = copy_string(m.start, m.length);
      bool is_field = names_have(n->fields, n->nitems, ms);
      bool is_method = false;
      for (int i = 0; i < mcount; i++)
        if (((MethodDecl*)scratch[mbase + i])->name == ms) is_method = true;
      if (is_field && !is_method) err_prev("method '%.*s' conflicts with a field", (int)m.length, m.start);
      if (is_method) err_prev("duplicate method '%.*s'", (int)m.length, m.start);
      Node* fnode = function(&m, FN_METHOD, "expected '(' after method name");
      MethodDecl* md = (MethodDecl*)alloc(sizeof(MethodDecl));
      md->name = ms;
      md->fn = fnode;
      spush(md);
      mcount++;
    }
    consume(T_RBRACE, "expected '}' after record body");
  }
  int mc;
  void** ms = take(mbase, &mc);
  n->methods = (MethodDecl*)alloc(sizeof(MethodDecl) * (size_t)(mc ? mc : 1));
  for (int i = 0; i < mc; i++) n->methods[i] = *(MethodDecl*)ms[i];
  n->nmethods = mc;
  return n;
}

static Node* declaration(void) {
  enter();
  Node* n;
  if (match(T_LET)) n = let_decl();
  else if (match(T_FN)) n = fn_decl();
  else if (match(T_REC)) n = rec_decl();
  else n = statement();
  leave();
  return n;
}

/* ------------------------------------------------------------------ statements */

static Node* block_rest(void) {
  int line = parser.previous.line;
  begin_scope();
  int base = scratch_n;
  while (!check(T_RBRACE) && !check(T_EOF)) spush(declaration());
  consume(T_RBRACE, "expected '}' after block");
  int first;
  bool captured;
  end_scope(&first, &captured);
  Node* b = mk(N_BLOCK, line);
  b->items = (Node**)take(base, &b->nitems);
  b->slot = first;
  b->flag = captured;
  return b;
}

static Node* block_after(const char* msg) {
  consume(T_LBRACE, msg);
  return block_rest();
}

static Node* if_stmt(void) {
  int line = parser.previous.line;
  Node* n = mk(N_IF, line);
  n->a = expression();
  n->b = block_after("expected '{' after if condition");
  if (match(T_ELSE)) {
    if (check(T_IF)) n->c = statement();
    else n->c = block_after("expected 'if' or '{' after 'else'");
  }
  return n;
}

static Node* while_stmt(void) {
  Node* n = mk(N_WHILE, parser.previous.line);
  n->a = expression();
  Loop loop;
  loop.enclosing = current->loop;
  current->loop = &loop;
  n->b = block_after("expected '{' after while condition");
  current->loop = loop.enclosing;
  return n;
}

static Node* for_stmt(void) {
  int line = parser.previous.line;
  Token var = consume_ident("expected loop variable name");
  consume(T_IN, "expected 'in' after loop variable");
  begin_scope(); /* outer scope: the hidden loop state */
  Node* first = expression();
  Node* n;
  if (match(T_DOTDOT)) {
    n = mk(N_FOR_RANGE, line);
    n->slot2 = add_local((Token){T_IDENT, "", 0, line}, false, true); /* cur */
    n->b = expression();
    n->slot3 = add_local((Token){T_IDENT, "", 0, line}, false, true); /* end */
  } else {
    n = mk(N_FOR_LIST, line);
    n->slot2 = add_local((Token){T_IDENT, "", 0, line}, false, true); /* the list */
    n->slot3 = add_local((Token){T_IDENT, "", 0, line}, false, true); /* the index */
  }
  n->a = first;
  consume(T_LBRACE, "expected '{' after for header");
  Loop loop;
  loop.enclosing = current->loop;
  current->loop = &loop;
  begin_scope(); /* the loop variable: a fresh copy per iteration */
  n->slot = declare(var, false, "variable '%.*s' already declared in this scope");
  n->c = block_rest();
  int fs;
  bool captured;
  end_scope(&fs, &captured);
  n->flag = captured;
  current->loop = loop.enclosing;
  end_scope(&fs, &captured); /* the hidden state holds no user variable */
  return n;
}

static Node* return_stmt(void) {
  if (current->kind == FN_SCRIPT) err_prev("'return' outside of a function");
  int line = parser.previous.line;
  Node* n = mk(N_RETURN, line);
  if (!check(T_SEMI)) n->a = expression();
  consume(T_SEMI, "expected ';' after return value");
  return n;
}

static Node* loop_jump(bool is_break) {
  const char* word = is_break ? "break" : "continue";
  if (current->loop == NULL) err_prev("'%s' outside of a loop", word);
  int line = parser.previous.line;
  consume(T_SEMI, is_break ? "expected ';' after 'break'" : "expected ';' after 'continue'");
  return mk(is_break ? N_BREAK : N_CONTINUE, line);
}

/* ------------------------------------------------------------------ match */

static Pattern* mk_pat(PatternType t, int line) {
  Pattern* p = (Pattern*)alloc(sizeof(Pattern));
  p->type = t;
  p->line = line;
  p->slot = -1;
  return p;
}

static Pattern* pattern(void);

static Pattern* bind_name(Token name) {
  int slot = declare(name, true, "duplicate binding '%.*s' in pattern");
  Pattern* p = mk_pat(P_BIND, name.line);
  p->slot = slot;
  return p;
}

static Pattern* literal_pattern(Value v, int line) {
  Pattern* p = mk_pat(P_LIT, line);
  p->k = v;
  return p;
}

static Pattern* list_pattern(void) {
  int line = parser.previous.line;
  Pattern* p = mk_pat(P_LIST, line);
  int base = scratch_n;
  int n = 0;
  if (!check(T_RBRACKET)) {
    for (;;) {
      if (match(T_DOTDOT)) {
        if (!check(T_IDENT)) err_cur("expected name or '_' after '..'");
        advance();
        p->has_rest = true;
        if (!is_underscore(&parser.previous)) p->slot = bind_name(parser.previous)->slot;
        if (check(T_COMMA)) err_cur("'..' must be the last element of a list pattern");
        break;
      }
      spush(pattern());
      n++;
      if (n > ARGS_MAX) err_prev("can't have more than 255 patterns in one list or record pattern");
      if (!match(T_COMMA)) break;
    }
  }
  consume(T_RBRACKET, "expected ']' after list pattern");
  p->subs = (Pattern**)take(base, &p->nsubs);
  return p;
}

static Pattern* record_pattern(Token name) {
  Pattern* p = mk_pat(P_REC, name.line);
  p->name_ref = named_get(&name); /* resolved before any binding of this pattern exists */
  p->name = copy_string(name.start, name.length);
  advance(); /* '(' */
  int base = scratch_n, n = 0;
  if (!check(T_RPAREN)) {
    do {
      spush(pattern());
      n++;
      if (n > ARGS_MAX) err_prev("can't have more than 255 patterns in one list or record pattern");
    } while (match(T_COMMA));
  }
  consume(T_RPAREN, "expected ')' after record pattern");
  p->subs = (Pattern**)take(base, &p->nsubs);
  return p;
}

static Pattern* pattern(void) {
  enter();
  Token t = parser.current;
  Pattern* p;
  switch (t.type) {
    case T_IDENT:
      advance();
      if (is_underscore(&t)) {
        p = mk_pat(P_WILD, t.line);
        break;
      }
      if (check(T_LPAREN)) p = record_pattern(t);
      else p = bind_name(t);
      break;
    case T_NUMBER:
      advance();
      p = literal_pattern(NUM_VAL(compiler_parse_number(&t)), t.line);
      break;
    case T_STRING:
      advance();
      p = literal_pattern(compiler_string_constant(&t), t.line);
      break;
    case T_TRUE:
    case T_FALSE:
    case T_NIL:
      advance();
      p = literal_pattern(t.type == T_TRUE ? BOOL_VAL(true) : t.type == T_FALSE ? BOOL_VAL(false) : NIL_VAL, t.line);
      break;
    case T_MINUS:
      advance();
      if (!check(T_NUMBER)) err_cur("expected number after '-'");
      advance();
      p = literal_pattern(NUM_VAL(-compiler_parse_number(&parser.previous)), parser.previous.line);
      break;
    case T_LBRACKET:
      advance();
      p = list_pattern();
      break;
    default: err_cur("expected pattern"); p = NULL;
  }
  leave();
  return p;
}

static Node* match_stmt(void) {
  int line = parser.previous.line;
  begin_scope();
  Node* n = mk(N_MATCH, line);
  n->a = expression(); /* the subject lives in a hidden local */
  n->slot = add_local((Token){T_IDENT, "", 0, line}, false, true);
  consume(T_LBRACE, "expected '{' after match value");
  int base = scratch_n;
  int count = 0;
  while (!check(T_RBRACE) && !check(T_EOF)) {
    Arm* arm = (Arm*)alloc(sizeof(Arm));
    begin_scope(); /* the arm's bindings */
    arm->base_slot = current->local_count;
    arm->pattern = pattern();
    unpend_all();
    if (match(T_IF)) arm->guard = expression();
    consume(T_ARROW, "expected '=>' after pattern");
    arm->body = block_after("expected '{' after '=>'");
    int fs;
    bool captured;
    end_scope(&fs, &captured);
    arm->captured = captured;
    spush(arm);
    count++;
  }
  consume(T_RBRACE, "expected '}' after match arms");
  int fs;
  bool captured;
  end_scope(&fs, &captured);
  n->arms = (Arm*)alloc(sizeof(Arm) * (size_t)(count ? count : 1));
  for (int i = 0; i < count; i++) n->arms[i] = *(Arm*)scratch[base + i];
  scratch_n = base;
  n->nitems = count;
  return n;
}

static Node* statement(void) {
  enter();
  Node* n;
  if (match(T_IF)) n = if_stmt();
  else if (match(T_WHILE)) n = while_stmt();
  else if (match(T_FOR)) n = for_stmt();
  else if (match(T_MATCH)) n = match_stmt();
  else if (match(T_RETURN)) n = return_stmt();
  else if (match(T_BREAK)) n = loop_jump(true);
  else if (match(T_CONTINUE)) n = loop_jump(false);
  else if (match(T_LBRACE)) n = block_rest();
  else {
    n = mk(N_EXPR, parser.current.line);
    n->a = expression();
    consume(T_SEMI, "expected ';' after expression");
    n->line = parser.previous.line;
  }
  leave();
  return n;
}

/* ------------------------------------------------------------------ entry point */

ObjFunction* tw_parse(const char* source, size_t length) {
  lexer_init(&parser.lexer, source, length);
  parser.depth = 0;
  memset(&parser.current, 0, sizeof parser.current);
  memset(&parser.previous, 0, sizeof parser.previous);
  scratch_n = 0;
  current = NULL;
  if (setjmp(parser.fail)) {
    current = NULL;
    return NULL;
  }
  Compiler script;
  init_compiler(&script, FN_SCRIPT);
  advance();
  int base = scratch_n;
  while (!check(T_EOF)) spush(declaration());
  script.tf->body = body_block(1, base);
  current = NULL;
  return script.tf->fn;
}
