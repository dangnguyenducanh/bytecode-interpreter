/* compiler.h: the single-pass compiler's interface. */
#ifndef TARN_COMPILER_H
#define TARN_COMPILER_H

#include "lexer.h"
#include "object.h"

/* Compile a whole program. Returns the script function, or NULL after printing
 * the first syntax error to vm.errout. */
ObjFunction* compile(const char* source, size_t length);

/* Literal decoding shared with the tree-walker's parser (src/tw): the value of a NUMBER token, and the interned
 * string of a STRING token with its escapes decoded (the lexer has already validated them). */
double compiler_parse_number(const Token* t);
Value compiler_string_constant(const Token* t);

/* GC support: mark the functions under construction. */
void compiler_mark_roots(void);
/* Free compile-time scratch memory (called by vm_free, safe after a failed compile). */
void compiler_release(void);

#endif
