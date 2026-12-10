/* table.c: open-addressing hash table, see table.h for the invariants.
 *
 * find_entry returns the entry holding `key`, or the first tombstone seen on
 * the probe path (so deleted slots are reused), or the empty slot that ended
 * the probe. Because the table is never full (load <= 0.75 counting
 * tombstones) the probe always terminates.
 */
#include "table.h"

#include <string.h>

#include "memory.h"
#include "object.h"

#define MAX_LOAD_NUM 3
#define MAX_LOAD_DEN 4

void table_init(Table* t) {
  t->count = 0;
  t->capacity = 0;
  t->entries = NULL;
}

void table_free(Table* t) {
  FREE_ARRAY(Entry, t->entries, t->capacity);
  table_init(t);
}

static Entry* find_entry(Entry* entries, int capacity, ObjString* key) {
  uint32_t i = key->hash & (uint32_t)(capacity - 1);
  Entry* tomb = NULL;
  for (;;) {
    Entry* e = &entries[i];
    if (e->key == NULL) {
      if (IS_NIL(e->value)) return tomb ? tomb : e; /* empty */
      if (!tomb) tomb = e;                          /* tombstone */
    } else if (e->key == key) {
      return e;
    }
    i = (i + 1) & (uint32_t)(capacity - 1);
  }
}

bool table_get(Table* t, ObjString* key, Value* out) {
  if (t->count == 0) return false;
  Entry* e = find_entry(t->entries, t->capacity, key);
  if (e->key == NULL) return false;
  *out = e->value;
  return true;
}

static void adjust_capacity(Table* t, int capacity) {
  Entry* entries = GROW_ARRAY(Entry, NULL, 0, capacity);
  for (int i = 0; i < capacity; i++) {
    entries[i].key = NULL;
    entries[i].value = NIL_VAL;
  }
  t->count = 0;
  for (int i = 0; i < t->capacity; i++) {
    Entry* e = &t->entries[i];
    if (e->key == NULL) continue;
    Entry* dest = find_entry(entries, capacity, e->key);
    dest->key = e->key;
    dest->value = e->value;
    t->count++;
  }
  FREE_ARRAY(Entry, t->entries, t->capacity);
  t->entries = entries;
  t->capacity = capacity;
}

bool table_set(Table* t, ObjString* key, Value v) {
  if ((t->count + 1) * MAX_LOAD_DEN > t->capacity * MAX_LOAD_NUM) adjust_capacity(t, GROW_CAPACITY(t->capacity));
  Entry* e = find_entry(t->entries, t->capacity, key);
  bool is_new = e->key == NULL;
  if (is_new && IS_NIL(e->value)) t->count++; /* a reused tombstone is already counted */
  e->key = key;
  e->value = v;
  return is_new;
}

bool table_delete(Table* t, ObjString* key) {
  if (t->count == 0) return false;
  Entry* e = find_entry(t->entries, t->capacity, key);
  if (e->key == NULL) return false;
  e->key = NULL;
  e->value = BOOL_VAL(true); /* tombstone */
  return true;
}

ObjString* table_find_string(Table* t, const char* chars, size_t length, uint32_t hash) {
  if (t->count == 0) return NULL;
  uint32_t i = hash & (uint32_t)(t->capacity - 1);
  for (;;) {
    Entry* e = &t->entries[i];
    if (e->key == NULL) {
      if (IS_NIL(e->value)) return NULL;
    } else if (e->key->hash == hash && e->key->length == length && memcmp(e->key->chars, chars, length) == 0) {
      return e->key;
    }
    i = (i + 1) & (uint32_t)(t->capacity - 1);
  }
}

void table_remove_white(Table* t) {
  for (int i = 0; i < t->capacity; i++) {
    Entry* e = &t->entries[i];
    if (e->key != NULL && !e->key->obj.marked) table_delete(t, e->key);
  }
}

void table_mark(Table* t) {
  for (int i = 0; i < t->capacity; i++) {
    mark_object((Obj*)t->entries[i].key);
    mark_value(t->entries[i].value);
  }
}
