/* table.h: open-addressing hash table keyed by interned strings.
 *
 * Linear probing, power-of-two capacity (index = hash & (cap - 1)), load
 * factor 0.75, tombstones for deleted entries (key NULL, value true).
 * `count` includes tombstones so that probe sequences always end at an empty
 * slot. Keys are compared by pointer: they are interned, so equal strings are
 * the same object. table_find_string is the one lookup by content (used by
 * the intern table itself).
 */
#ifndef TARN_TABLE_H
#define TARN_TABLE_H

#include "value.h"

typedef struct ObjString ObjString;

typedef struct {
  ObjString* key;
  Value value;
} Entry;

typedef struct {
  int count; /* live entries plus tombstones */
  int capacity;
  Entry* entries;
} Table;

void table_init(Table* t);
void table_free(Table* t);
bool table_get(Table* t, ObjString* key, Value* out);
bool table_set(Table* t, ObjString* key, Value v); /* true if the key is new */
bool table_delete(Table* t, ObjString* key);
ObjString* table_find_string(Table* t, const char* chars, size_t length, uint32_t hash);
void table_remove_white(Table* t); /* weak table: drop keys that were not marked */
void table_mark(Table* t);

#endif
