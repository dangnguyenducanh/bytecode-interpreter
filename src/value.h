/* value.h: the runtime Value and number formatting.
 *
 * Baseline representation (SPEC D13): a 16-byte tagged struct. All code goes
 * through the IS_/AS_/..._VAL macros so that the NaN-boxed variant of Step 3
 * only has to replace this file's representation.
 * Invariants: VAL_UNDEF exists only in global slots (a global that was never
 * defined); it never reaches the value stack. Strings are interned, so
 * values_equal on two string objects is a pointer compare.
 */
#ifndef TARN_VALUE_H
#define TARN_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Obj Obj;

typedef enum { VAL_NIL, VAL_BOOL, VAL_NUM, VAL_OBJ, VAL_UNDEF } ValueType;

typedef struct {
  ValueType type;
  union {
    bool boolean;
    double number;
    Obj* obj;
  } as;
} Value;

#define NIL_VAL ((Value){VAL_NIL, {.number = 0}})
#define UNDEF_VAL ((Value){VAL_UNDEF, {.number = 0}})
#define BOOL_VAL(b) ((Value){VAL_BOOL, {.boolean = (b)}})
#define NUM_VAL(n) ((Value){VAL_NUM, {.number = (n)}})
#define OBJ_VAL(o) ((Value){VAL_OBJ, {.obj = (Obj*)(o)}})

#define IS_NIL(v) ((v).type == VAL_NIL)
#define IS_BOOL(v) ((v).type == VAL_BOOL)
#define IS_NUM(v) ((v).type == VAL_NUM)
#define IS_OBJ(v) ((v).type == VAL_OBJ)
#define IS_UNDEF(v) ((v).type == VAL_UNDEF)
#define AS_BOOL(v) ((v).as.boolean)
#define AS_NUM(v) ((v).as.number)
#define AS_OBJ(v) ((v).as.obj)

/* Only nil and false are falsy (SPEC 3.3). */
#define IS_FALSY(v) (IS_NIL(v) || (IS_BOOL(v) && !AS_BOOL(v)))

typedef struct {
  int count;
  int capacity;
  Value* values;
} ValueArray;

void value_array_init(ValueArray* a);
void value_array_write(ValueArray* a, Value v);
void value_array_free(ValueArray* a);

/* == of the language: same type and equal; objects by identity. */
bool values_equal(Value a, Value b);

/* Display form of a number (SPEC 3.3) into buf (at least 32 bytes); returns the length. */
int fmt_num(double x, char* buf);

#endif
