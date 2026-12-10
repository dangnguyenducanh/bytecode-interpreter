/* object.c: constructors, sizes and the display form of heap objects.
 *
 * Constructors follow the GC rule of memory.h: each one finishes with every
 * pointer field either valid or NULL before the next allocation, and callers
 * keep their inputs reachable (usually on the value stack) while it runs.
 * Strings are created in two steps (string_new then string_intern) so the
 * content can be written in place without a temporary buffer.
 */
#include "object.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory.h"
#include "vm.h"

void buf_free(Buf* b) {
  free(b->p);
  b->p = NULL;
  b->len = b->cap = 0;
}

void buf_put(Buf* b, const char* s, size_t n) {
  if (b->len + n > b->cap) {
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + n) cap *= 2;
    char* p = realloc(b->p, cap);
    if (!p) {
      fprintf(stderr, "tarn: out of memory\n");
      exit(70);
    }
    b->p = p;
    b->cap = cap;
  }
  if (n) memcpy(b->p + b->len, s, n);
  b->len += n;
}

static Obj* allocate_object(size_t size, ObjType type) {
  Obj* o = (Obj*)reallocate(NULL, 0, size);
  o->type = type;
  o->marked = false;
  o->next = vm.objects;
  vm.objects = o;
  if (vm.gc_log) fprintf(vm.errout, "[gc] %p allocate %zu type %d\n", (void*)o, size, (int)type);
  return o;
}

#define ALLOC(T, type) ((T*)allocate_object(sizeof(T), (type)))

/* String hash: eight bytes per step. Every string is hashed once when it is interned, and a concatenation
 * result is as long as the string it extends, so `s = s + "x"` hashes O(n^2) bytes; byte-at-a-time FNV-1a
 * (the first version) has a 4-cycle dependency chain per byte, this has about one cycle per byte. The length
 * is mixed in first (so zero padding of the last word is unambiguous) and a final avalanche makes the low
 * bits, which index the tables, depend on every input byte. Not a cryptographic hash. */
uint32_t hash_bytes(const char* chars, size_t length) {
  const uint64_t k1 = 0x9E3779B97F4A7C15ull, k2 = 0xC2B2AE3D27D4EB4Full;
  uint64_t h = k1 ^ ((uint64_t)length * k2);
  const uint8_t* p = (const uint8_t*)chars;
  size_t n = length;
  while (n >= 8) {
    uint64_t w;
    memcpy(&w, p, 8);
    h ^= w * k2;
    h = ((h << 27) | (h >> 37)) * k1;
    p += 8;
    n -= 8;
  }
  if (n) {
    uint64_t w = 0;
    memcpy(&w, p, n);
    h ^= w * k2;
    h = ((h << 27) | (h >> 37)) * k1;
  }
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  return (uint32_t)h;
}

ObjString* string_new(size_t length) {
  ObjString* s = (ObjString*)reallocate(NULL, 0, sizeof(ObjString) + length + 1);
  s->obj.type = OBJ_STRING;
  s->obj.marked = false;
  s->obj.next = NULL; /* not linked until interned */
  s->length = length;
  s->hash = 0;
  s->chars[length] = '\0';
  return s;
}

ObjString* string_intern(ObjString* s) {
  uint32_t h = hash_bytes(s->chars, s->length);
  ObjString* existing = table_find_string(&vm.strings, s->chars, s->length, h);
  if (existing) {
    reallocate(s, sizeof(ObjString) + s->length + 1, 0);
    return existing;
  }
  s->hash = h;
  s->obj.next = vm.objects;
  vm.objects = &s->obj;
  vm_push(OBJ_VAL(s)); /* table_set may grow the table and collect */
  table_set(&vm.strings, s, NIL_VAL);
  vm_pop();
  return s;
}

ObjString* copy_string(const char* chars, size_t length) {
  if (chars == NULL) chars = "";
  uint32_t h = hash_bytes(chars, length);
  ObjString* existing = table_find_string(&vm.strings, chars, length, h);
  if (existing) return existing;
  ObjString* s = string_new(length);
  memcpy(s->chars, chars, length);
  return string_intern(s);
}

ObjFunction* new_function(void) {
  ObjFunction* f = ALLOC(ObjFunction, OBJ_FUNCTION);
  f->arity = 0;
  f->upvalue_count = 0;
  f->ic_count = 0;
  f->ics = NULL;
  f->tw = NULL;
  f->max_stack = 0;
  f->name = NULL;
  chunk_init(&f->chunk);
  return f;
}

ObjClosure* new_closure(ObjFunction* fn) {
  ObjUpvalue** ups = NULL;
  if (fn->upvalue_count > 0) {
    ups = GROW_ARRAY(ObjUpvalue*, NULL, 0, fn->upvalue_count);
    for (int i = 0; i < fn->upvalue_count; i++) ups[i] = NULL;
  }
  ObjClosure* c = ALLOC(ObjClosure, OBJ_CLOSURE);
  c->function = fn;
  c->upvalues = ups;
  c->upvalue_count = fn->upvalue_count;
  return c;
}

ObjUpvalue* new_upvalue(Value* slot) {
  ObjUpvalue* u = ALLOC(ObjUpvalue, OBJ_UPVALUE);
  u->location = slot;
  u->closed = NIL_VAL;
  u->next = NULL;
  return u;
}

ObjRecord* new_record(ObjString* name) {
  ObjRecord* r = ALLOC(ObjRecord, OBJ_RECORD);
  r->name = name;
  r->shape_id = vm.next_shape_id++;
  r->nfields = 0;
  table_init(&r->field_index);
  table_init(&r->methods);
  return r;
}

ObjInstance* new_instance(ObjRecord* r) {
  ObjInstance* i = (ObjInstance*)allocate_object(sizeof(ObjInstance) + sizeof(Value) * (size_t)r->nfields, OBJ_INSTANCE);
  i->record = r;
  i->nfields = r->nfields;
  for (int k = 0; k < i->nfields; k++) i->fields[k] = NIL_VAL;
  return i;
}

ObjList* new_list(void) {
  ObjList* l = ALLOC(ObjList, OBJ_LIST);
  l->count = 0;
  l->capacity = 0;
  l->items = NULL;
  return l;
}

void list_append(ObjList* l, Value v) {
  if (l->capacity < l->count + 1) {
    int old = l->capacity;
    int cap = GROW_CAPACITY(old);
    l->items = GROW_ARRAY(Value, l->items, old, cap);
    l->capacity = cap;
  }
  l->items[l->count++] = v;
}

ObjNative* new_native(ObjString* name, NativeFn fn, int min_args, int max_args) {
  ObjNative* n = ALLOC(ObjNative, OBJ_NATIVE);
  n->fn = fn;
  n->name = name;
  n->min_args = min_args;
  n->max_args = max_args;
  return n;
}

size_t object_size(const Obj* o) {
  switch (o->type) {
    case OBJ_STRING: return sizeof(ObjString) + ((const ObjString*)o)->length + 1;
    case OBJ_FUNCTION: return sizeof(ObjFunction);
    case OBJ_CLOSURE: return sizeof(ObjClosure);
    case OBJ_UPVALUE: return sizeof(ObjUpvalue);
    case OBJ_RECORD: return sizeof(ObjRecord);
    case OBJ_INSTANCE: return sizeof(ObjInstance) + sizeof(Value) * (size_t)((const ObjInstance*)o)->nfields;
    case OBJ_LIST: return sizeof(ObjList);
    case OBJ_NATIVE: return sizeof(ObjNative);
  }
  return 0;
}

void free_object(Obj* o) {
  if (vm.gc_log) fprintf(vm.errout, "[gc] %p free type %d\n", (void*)o, (int)o->type);
  switch (o->type) {
    case OBJ_FUNCTION: {
      ObjFunction* f = (ObjFunction*)o;
      FREE_ARRAY(InlineCache, f->ics, f->ics ? f->ic_count : 0);
      chunk_free(&f->chunk);
      break;
    }
    case OBJ_CLOSURE: {
      ObjClosure* c = (ObjClosure*)o;
      FREE_ARRAY(ObjUpvalue*, c->upvalues, c->upvalue_count);
      break;
    }
    case OBJ_RECORD: {
      ObjRecord* r = (ObjRecord*)o;
      table_free(&r->field_index);
      table_free(&r->methods);
      break;
    }
    case OBJ_LIST: {
      ObjList* l = (ObjList*)o;
      FREE_ARRAY(Value, l->items, l->capacity);
      break;
    }
    default: break;
  }
  reallocate(o, object_size(o), 0);
}

/* ---- display form ---- */

static void put_str(Buf* b, const char* s) { buf_put(b, s, strlen(s)); }

static void put_quoted(Buf* b, const ObjString* s) {
  buf_put(b, "\"", 1);
  for (size_t i = 0; i < s->length; i++) {
    char c = s->chars[i];
    switch (c) {
      case '"': buf_put(b, "\\\"", 2); break;
      case '\\': buf_put(b, "\\\\", 2); break;
      case '\n': buf_put(b, "\\n", 2); break;
      case '\t': buf_put(b, "\\t", 2); break;
      default: buf_put(b, &c, 1);
    }
  }
  buf_put(b, "\"", 1);
}

void display_value(Buf* b, Value v, int depth) {
  char tmp[32];
  /* A list that contains itself several times has an exponentially large display form
   * (depth is capped, breadth is not): stop at a fixed size, the caller reports the error. */
  if (b->len > vm.display_limit) {
    vm.display_overflow = true;
    return;
  }
  switch (value_type(v)) {
    case VAL_NIL: put_str(b, "nil"); return;
    case VAL_BOOL: put_str(b, AS_BOOL(v) ? "true" : "false"); return;
    case VAL_NUM: buf_put(b, tmp, (size_t)fmt_num(AS_NUM(v), tmp)); return;
    case VAL_UNDEF: put_str(b, "<undefined>"); return;
    case VAL_OBJ: break;
  }
  switch (OBJ_TYPE(v)) {
    case OBJ_STRING:
      if (depth < 0) buf_put(b, AS_STRING(v)->chars, AS_STRING(v)->length);
      else put_quoted(b, AS_STRING(v));
      return;
    case OBJ_LIST: {
      if (depth + 1 > DISPLAY_DEPTH_MAX) {
        put_str(b, "...");
        return;
      }
      ObjList* l = AS_LIST(v);
      buf_put(b, "[", 1);
      for (int i = 0; i < l->count; i++) {
        if (i) put_str(b, ", ");
        display_value(b, l->items[i], depth + 1);
      }
      buf_put(b, "]", 1);
      return;
    }
    case OBJ_INSTANCE: {
      if (depth + 1 > DISPLAY_DEPTH_MAX) {
        put_str(b, "...");
        return;
      }
      ObjInstance* in = AS_INSTANCE(v);
      buf_put(b, in->record->name->chars, in->record->name->length);
      buf_put(b, "(", 1);
      for (int i = 0; i < in->nfields; i++) {
        if (i) put_str(b, ", ");
        display_value(b, in->fields[i], depth + 1);
      }
      buf_put(b, ")", 1);
      return;
    }
    case OBJ_CLOSURE: {
      ObjString* n = AS_CLOSURE(v)->function->name;
      if (n) {
        put_str(b, "<fn ");
        buf_put(b, n->chars, n->length);
        put_str(b, ">");
      } else {
        put_str(b, "<fn>");
      }
      return;
    }
    case OBJ_NATIVE:
      put_str(b, "<native ");
      buf_put(b, AS_NATIVE(v)->name->chars, AS_NATIVE(v)->name->length);
      put_str(b, ">");
      return;
    case OBJ_RECORD:
      put_str(b, "<rec ");
      buf_put(b, AS_RECORD(v)->name->chars, AS_RECORD(v)->name->length);
      put_str(b, ">");
      return;
    case OBJ_FUNCTION: {
      ObjString* n = ((ObjFunction*)AS_OBJ(v))->name;
      if (n) {
        put_str(b, "<fn ");
        buf_put(b, n->chars, n->length);
        put_str(b, ">");
      } else {
        put_str(b, "<fn>");
      }
      return;
    }
    case OBJ_UPVALUE: put_str(b, "<upvalue>"); return;
  }
}
