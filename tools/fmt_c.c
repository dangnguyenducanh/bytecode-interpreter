/* fmt_c: C side of the number display-form check (tools/fmt_check.py).
 *
 * Reads lines `<16 hex digits of an IEEE double> <python display form>` from
 * stdin (the output of `fmt_check.py --emit N`) and writes the same lines with
 * the display form computed by the C runtime's fmt_num. If the two
 * implementations agree, the output is byte-identical to the input.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "value.h"

int main(void) {
  char line[256];
  while (fgets(line, sizeof line, stdin)) {
    uint64_t bits = strtoull(line, NULL, 16);
    double x;
    memcpy(&x, &bits, sizeof x);
    char buf[32];
    fmt_num(x, buf);
    printf("%016llx %s\n", (unsigned long long)bits, buf);
  }
  return 0;
}
