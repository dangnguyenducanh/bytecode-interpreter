/* memory.h: the only allocator and the garbage collector's entry points.
 *
 * Every byte the runtime owns goes through reallocate(), which keeps
 * vm.bytes_allocated and decides when to collect: before every growing
 * allocation in stress mode, otherwise when bytes_allocated > next_gc.
 * Rule that every caller must keep: an object has to be reachable from a root
 * (value stack, frames, open upvalues, globals, compiler chain) before the
 * next allocation, because that allocation may start a collection.
 */
#ifndef TARN_MEMORY_H
#define TARN_MEMORY_H

#include <stddef.h>

#include "value.h"

#define GROW_CAPACITY(c) ((c) < 8 ? 8 : (c)*2)
#define GROW_ARRAY(T, p, old, new_) (T*)reallocate((p), sizeof(T) * (size_t)(old), sizeof(T) * (size_t)(new_))
#define FREE_ARRAY(T, p, old) reallocate((p), sizeof(T) * (size_t)(old), 0)

void* reallocate(void* p, size_t old_size, size_t new_size);
void collect_garbage(void);
void free_objects(void);
void mark_value(Value v);
void mark_object(Obj* o);

#endif
