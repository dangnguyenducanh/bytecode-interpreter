/* tw/ast.h: the syntax tree of the tree-walking interpreter `tarn-tw` (SPEC M8, D15).
 *
 * tarn-tw is the baseline for "how much does compiling to bytecode buy": it shares the whole C runtime with
 * the VM (values, strings, tables, records, closures, upvalues, builtins, display form, number formatting)
 * and differs only in how a program is executed: parse.c builds this tree (same Pratt rule table, same scope
 * resolution and same errors as src/compiler.c), eval.c walks it recursively.
 * Variables are resolved at parse time to a local slot, an upvalue index or a global slot, exactly like the
 * compiler does, so closures use the same open/closed upvalue objects as the VM.
 * Invariants: a Node is immutable after parsing; nodes live in an arena that is released at exit; the
 * collector is switched off for the whole run, so nothing here needs to be a GC root (D15).
 */
#ifndef TARN_TW_AST_H
#define TARN_TW_AST_H

#include "../object.h"

typedef enum {
  /* expressions */
  N_CONST, N_GETL, N_GETU, N_GETG, N_SETL, N_SETU, N_SETG,
  N_NEG, N_NOT, N_ADD, N_SUB, N_MUL, N_DIV, N_MOD, N_EQ, N_NE, N_LT, N_LE, N_GT, N_GE, N_AND, N_OR,
  N_CALL, N_GETF, N_SETF, N_INVOKE, N_INDEX, N_INDEX_SET, N_LIST, N_FN,
  /* statements */
  N_EXPR, N_LET_L, N_LET_G, N_REC, N_BLOCK, N_IF, N_WHILE, N_FOR_RANGE, N_FOR_LIST, N_RETURN, N_BREAK,
  N_CONTINUE, N_MATCH
} NodeType;

typedef struct Node Node;
typedef struct Pattern Pattern;
typedef struct TwFunc TwFunc;

typedef struct {
  ObjString* name;
  Node* fn; /* N_FN */
} MethodDecl;

typedef struct {
  Pattern* pattern;
  Node* guard;      /* NULL when there is none */
  Node* body;       /* N_BLOCK */
  int base_slot;    /* first local of the arm's bindings */
  bool captured;    /* a binding was captured by a closure: close upvalues when the arm ends or fails */
} Arm;

struct Node {
  NodeType type;
  int line;       /* the token that introduced the operation (SPEC D19) */
  int slot;       /* local slot, upvalue index, global slot; first slot of a block; loop-variable slot; match subject slot */
  int slot2, slot3; /* for loops: the two hidden slots (range: current, end; list: the list, the index) */
  bool flag;      /* block: a local of this block is captured (close upvalues on exit); loops: loop variable captured */
  Node *a, *b, *c;
  Node** items;   /* arguments, list items, statements */
  int nitems;
  Value k;        /* N_CONST */
  ObjString* name; /* field or method name, record name */
  TwFunc* fn;     /* N_FN */
  Arm* arms;      /* N_MATCH */
  ObjString** fields; /* N_REC: field names (nitems of them) */
  MethodDecl* methods; /* N_REC */
  int nmethods;
};

typedef enum { P_WILD, P_BIND, P_LIT, P_LIST, P_REC } PatternType;

struct Pattern {
  PatternType type;
  int line;
  int slot;         /* P_BIND: the local; P_LIST: slot of the rest binding or -1 */
  Value k;          /* P_LIT */
  bool has_rest;    /* P_LIST: `..rest` or `.._` present (length >= n) */
  Pattern** subs;
  int nsubs;
  Node* name_ref;   /* P_REC: the variable that holds the record, resolved before the pattern's bindings exist */
  ObjString* name;  /* P_REC: for error messages */
};

typedef struct {
  bool is_local;
  uint8_t index;
} UpvalueDesc;

struct TwFunc {
  ObjFunction* fn;      /* name, arity, upvalue_count; fn->tw points back here */
  Node* body;           /* N_BLOCK of the function's statements (parameters share its scope, D22) */
  int max_locals;       /* slots the frame needs: parameters, locals and the hidden loop/match slots */
  UpvalueDesc upvalues[UPVALUES_MAX];
};

/* Parse a whole program. Returns the script function (fn->tw set) or NULL after printing the first syntax
 * error to vm.errout. */
ObjFunction* tw_parse(const char* source, size_t length);
/* Release the arena that holds every node (after the run). */
void tw_free_ast(void);

/* Run the script function; the result is INTERPRET_OK or INTERPRET_RUNTIME_ERROR (message and trace already printed). */
int tw_run(ObjFunction* script);

#endif
