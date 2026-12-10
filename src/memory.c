/* memory.c: allocator accounting and the mark-and-sweep collector.
 *
 * Tri-colour view: white = not marked, gray = marked and on the gray stack,
 * black = marked and traced. mark_object turns white into gray; the trace loop
 * pops a gray object and marks its children, which turns it black. The
 * invariant "no black object points to a white one" holds because a black
 * object's children were all marked before the next gray object is popped and
 * nothing mutates the graph during a collection (stop the world).
 * The gray stack is a plain malloc array (not counted, never collected), so
 * growing it cannot re-enter the collector.
 * Roots: value stack, call frames' closures, open upvalues, global slots and
 * names, the compiler chain. The string intern table is weak: before the sweep
 * its entries whose key is white are removed.
 */
#include "memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <time.h>

#include "compiler.h"
#include "object.h"
#include "vm.h"

static void oom(void) {
  if (vm.oom_jmp) longjmp(*vm.oom_jmp, 1);
  fprintf(stderr, "tarn: out of memory\n");
  exit(70);
}

void* reallocate(void* p, size_t old_size, size_t new_size) {
  vm.bytes_allocated += new_size;
  vm.bytes_allocated -= old_size;
  if (new_size > old_size) {
    if (vm.gc_stress) collect_garbage();
    else if (vm.bytes_allocated > vm.next_gc) collect_garbage();
    if (vm.heap_limit && vm.bytes_allocated > vm.heap_limit) {
      collect_garbage();
      if (vm.bytes_allocated > vm.heap_limit) {
        vm.bytes_allocated -= new_size - old_size; /* the allocation never happens */
        oom();
      }
    }
    if (vm.bytes_allocated > vm.max_bytes) vm.max_bytes = vm.bytes_allocated;
  }
  if (new_size == 0) {
    free(p);
    return NULL;
  }
  void* r = realloc(p, new_size);
  if (r == NULL) oom();
#if TARN_NANBOX
  /* NaN-boxed values keep pointers in 48 bits (value.h); stop on a machine that hands out more */
  if ((uintptr_t)r >> 48) {
    fputs("tarn: pointer does not fit in 48 bits, build with TARN_NANBOX=0\n", stderr);
    abort();
  }
#endif
  return r;
}

void mark_object(Obj* o) {
  if (o == NULL || o->marked) return;
  if (vm.gc_log) fprintf(vm.errout, "[gc] %p mark type %d\n", (void*)o, (int)o->type);
  o->marked = true;
  if (vm.gray_count + 1 > vm.gray_capacity) {
    vm.gray_capacity = vm.gray_capacity < 8 ? 8 : vm.gray_capacity * 2;
    Obj** g = (Obj**)realloc(vm.gray_stack, sizeof(Obj*) * (size_t)vm.gray_capacity);
    if (g == NULL) {
      fprintf(stderr, "tarn: out of memory\n");
      exit(70);
    }
    vm.gray_stack = g;
  }
  vm.gray_stack[vm.gray_count++] = o;
}

void mark_value(Value v) {
  if (IS_OBJ(v)) mark_object(AS_OBJ(v));
}

static void mark_array(ValueArray* a) {
  for (int i = 0; i < a->count; i++) mark_value(a->values[i]);
}

/* Mark everything `o` points to. */
static void blacken(Obj* o) {
  switch (o->type) {
    case OBJ_STRING:
    case OBJ_NATIVE:
      if (o->type == OBJ_NATIVE) mark_object((Obj*)((ObjNative*)o)->name);
      break;
    case OBJ_FUNCTION: {
      ObjFunction* f = (ObjFunction*)o;
      mark_object((Obj*)f->name);
      mark_array(&f->chunk.constants);
      break;
    }
    case OBJ_CLOSURE: {
      ObjClosure* c = (ObjClosure*)o;
      mark_object((Obj*)c->function);
      for (int i = 0; i < c->upvalue_count; i++) mark_object((Obj*)c->upvalues[i]);
      break;
    }
    case OBJ_UPVALUE: mark_value(((ObjUpvalue*)o)->closed); break;
    case OBJ_RECORD: {
      ObjRecord* r = (ObjRecord*)o;
      mark_object((Obj*)r->name);
      table_mark(&r->field_index);
      table_mark(&r->methods);
      break;
    }
    case OBJ_INSTANCE: {
      ObjInstance* in = (ObjInstance*)o;
      mark_object((Obj*)in->record);
      for (int i = 0; i < in->nfields; i++) mark_value(in->fields[i]);
      break;
    }
    case OBJ_LIST: {
      ObjList* l = (ObjList*)o;
      for (int i = 0; i < l->count; i++) mark_value(l->items[i]);
      break;
    }
  }
}

static void mark_roots(void) {
  for (Value* s = vm.stack; s < vm.sp; s++) mark_value(*s);
  for (int i = 0; i < vm.frame_count; i++) mark_object((Obj*)vm.frames[i].closure);
  for (ObjUpvalue* u = vm.open_upvalues; u != NULL; u = u->next) mark_object((Obj*)u);
  for (int i = 0; i < vm.global_count; i++) {
    mark_value(vm.globals[i]);
    mark_object((Obj*)vm.global_names[i]);
  }
  table_mark(&vm.global_index);
  compiler_mark_roots();
}

static void sweep(void) {
  Obj* prev = NULL;
  Obj* o = vm.objects;
  while (o != NULL) {
    if (o->marked) {
      o->marked = false;
      prev = o;
      o = o->next;
    } else {
      Obj* dead = o;
      o = o->next;
      if (prev) prev->next = o;
      else vm.objects = o;
      free_object(dead);
    }
  }
}

void collect_garbage(void) {
  if (vm.collecting) return; /* an allocation made by the collector itself */
  vm.collecting = true;
  size_t before = vm.bytes_allocated;
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  if (vm.gc_log) fprintf(vm.errout, "[gc] begin\n");

  mark_roots();
  while (vm.gray_count > 0) blacken(vm.gray_stack[--vm.gray_count]);
  table_remove_white(&vm.strings);
  sweep();

  vm.next_gc = vm.bytes_allocated * GC_HEAP_GROW;
  if (vm.next_gc < GC_FIRST_THRESHOLD) vm.next_gc = GC_FIRST_THRESHOLD;
  vm.gc_runs++;
  vm.gc_freed += before - vm.bytes_allocated;
  clock_gettime(CLOCK_MONOTONIC, &t1);
  vm.gc_ns += (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000u + (uint64_t)t1.tv_nsec - (uint64_t)t0.tv_nsec;
  if (vm.gc_log)
    fprintf(vm.errout, "[gc] end: collected %zu bytes (from %zu to %zu), next at %zu\n", before - vm.bytes_allocated,
            before, vm.bytes_allocated, vm.next_gc);
  vm.collecting = false;
}

void free_objects(void) {
  Obj* o = vm.objects;
  while (o != NULL) {
    Obj* next = o->next;
    free_object(o);
    o = next;
  }
  vm.objects = NULL;
  free(vm.gray_stack);
  vm.gray_stack = NULL;
  vm.gray_count = vm.gray_capacity = 0;
}
