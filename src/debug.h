/* debug.h: disassembler (--dis) and instruction trace (--trace). */
#ifndef TARN_DEBUG_H
#define TARN_DEBUG_H

#include <stdio.h>

#include "object.h"

/* Print one function and, recursively, every function in its constants. */
void disassemble_function(ObjFunction* f, FILE* out);
/* Print the instruction at `offset`; returns the offset of the next one. */
int disassemble_instruction(Chunk* c, int offset, FILE* out);

/* Mnemonic of an opcode ("?" if out of range). */
const char* opcode_name(int op);

#endif
