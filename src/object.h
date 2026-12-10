/* object.h: heap objects.
 *
 * Every object starts with the header {type, marked, next}; `next` links all
 * objects into one intrusive list that the sweep walks. Strings are interned
 * (one object per content), so equality is a pointer compare. Records have a
 * monotonic `shape_id` (SPEC D18) that a pointer-free inline cache will key on.
 * Instances store their field count themselves because the sweep may free the
 * record before the instance.
 */
#ifndef TARN_OBJECT_H
#define TARN_OBJECT_H

#include "chunk.h"
#include "table.h"
#include "value.h"

typedef enum {
  OBJ_STRING,
  OBJ_FUNCTION,
  OBJ_CLOSURE,
  OBJ_UPVALUE,
  OBJ_RECORD,
  OBJ_INSTANCE,
  OBJ_LIST,
  OBJ_NATIVE
} ObjType;

struct Obj {
  ObjType type;
  bool marked;
  struct Obj* next;
};

struct ObjString {
  Obj obj;
  size_t length;
  uint32_t hash;
  char chars[]; /* length bytes plus a NUL (strings may also contain NUL bytes) */
};

/* One property-access site of a function (TARN_INLINE_CACHE). `shape` is the record's monotonic shape id
 * (SPEC D18) seen last time, 0 = empty. GETF/SETF keep the field number in `index`; INVOKE keeps either the
 * method closure (`method`) or, when the name is a field holding a function, the field number. No pointer
 * here is a GC root: a hit needs an instance of the record with that shape id, and that record owns the
 * method, so the pointer is alive whenever the shape id matches (ids are never reused). */
typedef struct {
  uint32_t shape;
  uint32_t index;
  struct ObjClosure* method;
} InlineCache;

typedef struct {
  Obj obj;
  int arity;         /* parameters, `self` included for methods */
  int upvalue_count;
  int ic_count;      /* property-access sites: operand of GETF/SETF/INVOKE indexes `ics` */
  InlineCache* ics;  /* ic_count zero-filled entries, allocated by the compiler; NULL unless TARN_INLINE_CACHE */
  int max_stack;     /* value-stack slots the frame can need (see compiler.c) */
  Chunk chunk;
  ObjString* name;   /* NULL: anonymous or script */
  void* tw;          /* tarn-tw: the function's AST (src/tw/ast.h); NULL for the bytecode VM */
} ObjFunction;

typedef struct ObjUpvalue {
  Obj obj;
  Value* location; /* the stack slot while open, &closed afterwards */
  Value closed;
  struct ObjUpvalue* next; /* open list, sorted by stack address, highest first */
} ObjUpvalue;

typedef struct ObjClosure {
  Obj obj;
  ObjFunction* function;
  ObjUpvalue** upvalues;
  int upvalue_count;
} ObjClosure;

typedef struct {
  Obj obj;
  ObjString* name;
  uint32_t shape_id;
  int nfields;
  Table field_index; /* name -> field number */
  Table methods;     /* name -> closure */
} ObjRecord;

typedef struct {
  Obj obj;
  ObjRecord* record;
  int nfields;
  Value fields[];
} ObjInstance;

typedef struct {
  Obj obj;
  int count;
  int capacity;
  Value* items;
} ObjList;

typedef bool (*NativeFn)(int argc, Value* args, Value* result);

typedef struct {
  Obj obj;
  NativeFn fn;
  ObjString* name;
  int min_args;
  int max_args;
} ObjNative;

/* Growable byte buffer owned by the VM (never leaks when a fatal error unwinds). */
typedef struct {
  char* p;
  size_t len;
  size_t cap;
} Buf;

void buf_free(Buf* b);
void buf_put(Buf* b, const char* s, size_t n);

#define OBJ_TYPE(v) (AS_OBJ(v)->type)
#define IS_OBJ_TYPE(v, t) (IS_OBJ(v) && AS_OBJ(v)->type == (t))
#define IS_STRING(v) IS_OBJ_TYPE(v, OBJ_STRING)
#define IS_LIST(v) IS_OBJ_TYPE(v, OBJ_LIST)
#define IS_INSTANCE(v) IS_OBJ_TYPE(v, OBJ_INSTANCE)
#define IS_RECORD(v) IS_OBJ_TYPE(v, OBJ_RECORD)
#define IS_CLOSURE(v) IS_OBJ_TYPE(v, OBJ_CLOSURE)
#define IS_NATIVE(v) IS_OBJ_TYPE(v, OBJ_NATIVE)
#define AS_STRING(v) ((ObjString*)AS_OBJ(v))
#define AS_LIST(v) ((ObjList*)AS_OBJ(v))
#define AS_INSTANCE(v) ((ObjInstance*)AS_OBJ(v))
#define AS_RECORD(v) ((ObjRecord*)AS_OBJ(v))
#define AS_CLOSURE(v) ((ObjClosure*)AS_OBJ(v))
#define AS_NATIVE(v) ((ObjNative*)AS_OBJ(v))

uint32_t hash_bytes(const char* chars, size_t length);

/* Strings. string_new allocates an unlinked, unfilled string of `length` bytes;
 * after filling chars, string_intern(s) returns the unique interned string with
 * that content (freeing s if the content already existed). */
ObjString* string_new(size_t length);
ObjString* string_intern(ObjString* s);
ObjString* copy_string(const char* chars, size_t length);

ObjFunction* new_function(void);
ObjClosure* new_closure(ObjFunction* f);
ObjUpvalue* new_upvalue(Value* slot);
ObjRecord* new_record(ObjString* name);
ObjInstance* new_instance(ObjRecord* r);
ObjList* new_list(void);
void list_append(ObjList* l, Value v);
ObjNative* new_native(ObjString* name, NativeFn fn, int min_args, int max_args);

void free_object(Obj* o);
size_t object_size(const Obj* o);

/* Appends the display form of v (SPEC 3.3) to b. depth < 0: top level (strings raw). */
void display_value(Buf* b, Value v, int depth);

#endif
