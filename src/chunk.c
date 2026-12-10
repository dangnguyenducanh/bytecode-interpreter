/* chunk.c: growable bytecode array, run-length line table, constants.
 * Invariant: the sum of the run lengths equals `count`. */
#include "chunk.h"

#include "memory.h"
#include "vm.h"

void chunk_init(Chunk* c) {
  c->count = c->capacity = 0;
  c->code = NULL;
  c->line_count = c->line_capacity = 0;
  c->lines = NULL;
  value_array_init(&c->constants);
}

void chunk_free(Chunk* c) {
  FREE_ARRAY(uint8_t, c->code, c->capacity);
  FREE_ARRAY(int, c->lines, 2 * c->line_capacity);
  value_array_free(&c->constants);
  chunk_init(c);
}

void chunk_write(Chunk* c, uint8_t byte, int line) {
  if (c->capacity < c->count + 1) {
    int old = c->capacity;
    c->capacity = GROW_CAPACITY(old);
    c->code = GROW_ARRAY(uint8_t, c->code, old, c->capacity);
  }
  c->code[c->count++] = byte;
  if (c->line_count > 0 && c->lines[2 * (c->line_count - 1)] == line) {
    c->lines[2 * (c->line_count - 1) + 1]++;
    return;
  }
  if (c->line_capacity < c->line_count + 1) {
    int old = c->line_capacity;
    c->line_capacity = GROW_CAPACITY(old);
    c->lines = GROW_ARRAY(int, c->lines, 2 * old, 2 * c->line_capacity);
  }
  c->lines[2 * c->line_count] = line;
  c->lines[2 * c->line_count + 1] = 1;
  c->line_count++;
}

int chunk_add_constant(Chunk* c, Value v) {
  vm_push(v); /* the array may grow, which may collect */
  value_array_write(&c->constants, v);
  vm_pop();
  return c->constants.count - 1;
}

int line_at(const Chunk* c, int offset) {
  int seen = 0;
  for (int i = 0; i < c->line_count; i++) {
    seen += c->lines[2 * i + 1];
    if (offset < seen) return c->lines[2 * i];
  }
  return c->line_count ? c->lines[2 * (c->line_count - 1)] : 0;
}
