/* value.c: value arrays, equality and the display form of numbers.
 *
 * fmt_num must agree byte for byte with ref/tarn_ref/values.py fmt_num
 * (checked on 10^6 doubles by tools/fmt_check.py): integral and |x| < 1e15
 * prints as an integer, otherwise the shortest %.{p}g, p = 1..17, that reads
 * back to the same double.
 */
#include "value.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "memory.h"

void value_array_init(ValueArray* a) {
  a->count = 0;
  a->capacity = 0;
  a->values = NULL;
}

void value_array_write(ValueArray* a, Value v) {
  if (a->capacity < a->count + 1) {
    int old = a->capacity;
    a->capacity = old < 8 ? 8 : old * 2;
    a->values = GROW_ARRAY(Value, a->values, old, a->capacity);
  }
  a->values[a->count++] = v;
}

void value_array_free(ValueArray* a) {
  FREE_ARRAY(Value, a->values, a->capacity);
  value_array_init(a);
}

bool values_equal(Value a, Value b) {
#if TARN_NANBOX
  /* numbers compare as doubles (nan != nan, 0 == -0); everything else is a bit-for-bit tag or pointer compare */
  if (IS_NUM(a) && IS_NUM(b)) return AS_NUM(a) == AS_NUM(b);
  return a == b;
#else
  if (a.type != b.type) return false;
  switch (a.type) {
    case VAL_NIL: return true;
    case VAL_BOOL: return AS_BOOL(a) == AS_BOOL(b);
    case VAL_NUM: return AS_NUM(a) == AS_NUM(b); /* IEEE: nan != nan */
    case VAL_OBJ: return AS_OBJ(a) == AS_OBJ(b);
    case VAL_UNDEF: return true;
  }
  return false;
#endif
}

int fmt_num(double x, char* buf) {
  if (x != x) return snprintf(buf, 32, "nan");
  if (x == INFINITY) return snprintf(buf, 32, "inf");
  if (x == -INFINITY) return snprintf(buf, 32, "-inf");
  if (x == floor(x) && fabs(x) < 1e15) {
    if (x == 0) return snprintf(buf, 32, "0"); /* also -0 */
    /* an integral double below 1e15 prints as its integer value; digits by hand, because snprintf's
     * floating-point path is 26 % of the instructions of `str(i % 100)` in the profile of `strbuild` */
    int64_t v = (int64_t)x;
    char tmp[24];
    int n = 0, len = 0;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    while (u) {
      tmp[n++] = (char)('0' + u % 10);
      u /= 10;
    }
    if (v < 0) buf[len++] = '-';
    while (n) buf[len++] = tmp[--n];
    buf[len] = '\0';
    return len;
  }
  for (int p = 1; p <= 17; p++) {
    int n = snprintf(buf, 32, "%.*g", p, x);
    if (strtod(buf, NULL) == x) return n;
  }
  return snprintf(buf, 32, "%.17g", x);
}
