/* value.h: the runtime Value and number formatting.
 *
 * Two representations (SPEC D13), chosen at compile time by TARN_NANBOX: a
 * 16-byte tagged struct (baseline) or a NaN-boxed uint64_t. All code goes
 * through the IS_/AS_/..._VAL macros and value_type(), never through fields,
 * so this file is the only place that knows which one is in use.
 * Invariants: VAL_UNDEF exists only in global slots (a global that was never
 * defined); it never reaches the value stack. Strings are interned, so
 * values_equal on two string objects is a pointer compare.
 */
#ifndef TARN_VALUE_H
#define TARN_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "config.h"

typedef struct Obj Obj;

typedef enum { VAL_NIL, VAL_BOOL, VAL_NUM, VAL_OBJ, VAL_UNDEF } ValueType;

#if TARN_NANBOX
/* NaN-boxed (SPEC 5.8, TARN_NANBOX=1): a Value is one uint64_t. Every double that is not a quiet NaN
 * with bits 50-51 set is stored as itself; the hardware's NaNs (0x7ff8..., 0xfff8...) have bit 50
 * clear, and Tarn can never create a payload NaN, so QNAN is free for tags: nil/false/true/undef
 * are QNAN|1..4 and an object is SIGN_BIT|QNAN|pointer (user-space pointers fit in 48 bits, which
 * reallocate() checks on every allocation). */
typedef uint64_t Value;

#define SIGN_BIT ((uint64_t)0x8000000000000000)
#define QNAN ((uint64_t)0x7ffc000000000000)
#define TAG_NIL 1
#define TAG_FALSE 2
#define TAG_TRUE 3
#define TAG_UNDEF 4

#define NIL_VAL ((Value)(QNAN | TAG_NIL))
#define UNDEF_VAL ((Value)(QNAN | TAG_UNDEF))
#define FALSE_VAL ((Value)(QNAN | TAG_FALSE))
#define TRUE_VAL ((Value)(QNAN | TAG_TRUE))
#define BOOL_VAL(b) ((b) ? TRUE_VAL : FALSE_VAL)
#define NUM_VAL(n) num_to_value(n)
#define OBJ_VAL(o) ((Value)(SIGN_BIT | QNAN | (uint64_t)(uintptr_t)(o)))

#define IS_NIL(v) ((v) == NIL_VAL)
#define IS_BOOL(v) (((v) | 1) == TRUE_VAL)
#define IS_NUM(v) (((v) & QNAN) != QNAN)
#define IS_OBJ(v) (((v) & (QNAN | SIGN_BIT)) == (QNAN | SIGN_BIT))
#define IS_UNDEF(v) ((v) == UNDEF_VAL)
#define AS_BOOL(v) ((v) == TRUE_VAL)
#define AS_NUM(v) value_to_num(v)
#define AS_OBJ(v) ((Obj*)(uintptr_t)((v) & ~(SIGN_BIT | QNAN)))

static inline Value num_to_value(double d) {
  Value v;
  memcpy(&v, &d, sizeof v);
  return v;
}
static inline double value_to_num(Value v) {
  double d;
  memcpy(&d, &v, sizeof d);
  return d;
}
static inline ValueType value_type(Value v) {
  if (IS_NUM(v)) return VAL_NUM;
  if (IS_OBJ(v)) return VAL_OBJ;
  if (IS_NIL(v)) return VAL_NIL;
  if (IS_BOOL(v)) return VAL_BOOL;
  return VAL_UNDEF;
}
#else
/* Baseline (SPEC D13): a 16-byte tagged struct. */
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

static inline ValueType value_type(Value v) { return v.type; }
#endif

/* Only nil and false are falsy (SPEC 3.3). */
#define IS_FALSY(v) (IS_NIL(v) || (IS_BOOL(v) && !AS_BOOL(v)))

/* `%` of the language (SPEC 3.3): sign of the dividend, exact. Callers have checked that both operands are
 * finite and b != 0. When both are integers below 2^53 the exact result is the integer remainder, which is
 * about ten times cheaper than the generic fmod (the profile of `loops` has fmod at 23 % of all instructions).
 * C's `%` truncates towards zero like fmod, and a zero result keeps the dividend's sign (-4 % 2 is -0). */
static inline double tarn_fmod(double a, double b) {
  if (fabs(a) < 9007199254740992.0 && fabs(b) < 9007199254740992.0) {
    int64_t ia = (int64_t)a, ib = (int64_t)b;
    if ((double)ia == a && (double)ib == b) {
      int64_t r = ia % ib;
      return (r == 0 && a < 0) ? -0.0 : (double)r;
    }
  }
  return fmod(a, b);
}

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
