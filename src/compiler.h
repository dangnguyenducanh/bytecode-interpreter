/* compiler.h: the single-pass compiler's interface. */
#ifndef TARN_COMPILER_H
#define TARN_COMPILER_H

#include "object.h"

/* Compile a whole program. Returns the script function, or NULL after printing
 * the first syntax error to vm.errout. */
ObjFunction* compile(const char* source, size_t length);

/* GC support: mark the functions under construction. */
void compiler_mark_roots(void);
/* Free compile-time scratch memory (called by vm_free, safe after a failed compile). */
void compiler_release(void);

#endif
