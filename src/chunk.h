/* chunk.h: bytecode, constants and the line table of one function.
 *
 * Encoding: 1-byte opcode, operands u8 or u16 little-endian. All bytes of one
 * instruction carry the same source line (the line of the token that
 * introduces the operation, SPEC D19), so a runtime error finds its line from
 * any byte of the instruction. The line table is run-length encoded
 * (line, count) pairs; line_at() is linear and only used when reporting.
 * OPCODES is the single list of opcodes: name, operand layout (read by the
 * disassembler) and the enum all come from it.
 *
 * Operand layout letters: b = u8, w = u16, c = constant index (u16), g = global slot (u16),
 * j = forward jump offset (u16), l = backward jump offset (u16), C = CLOSURE, R = REC.
 * JMPF_UNWIND is `k:u8 offset:u16` so the offset is always the last operand.
 */
#ifndef TARN_CHUNK_H
#define TARN_CHUNK_H

#include "value.h"

#define OPCODES(X)                                                                           \
  X(CONST, "c") X(NIL, "") X(TRUE, "") X(FALSE, "")                                          \
  X(POP, "") X(POPN, "b")                                                                    \
  X(GETL, "b") X(SETL, "b") X(GETG, "g") X(SETG, "g") X(DEFG, "g")                           \
  X(GETU, "b") X(SETU, "b") X(CLOSE_UPVAL, "")                                               \
  X(ADD, "") X(SUB, "") X(MUL, "") X(DIV, "") X(MOD, "") X(NEG, "") X(NOT, "")               \
  X(EQ, "") X(NE, "") X(LT, "") X(LE, "") X(GT, "") X(GE, "")                                \
  X(JMP, "j") X(LOOP, "l") X(JMPF, "j") X(JMPT, "j") X(JMPF_POP, "j") X(JMPF_UNWIND, "bj")   \
  X(CALL, "b") X(INVOKE, "cbw") X(RET, "") X(CLOSURE, "C")                                   \
  X(REC, "R") X(METHOD, "c") X(GETF, "cw") X(SETF, "cw")                                     \
  X(LIST, "w") X(INDEX, "") X(INDEX_SET, "") X(LEN, "")                                      \
  X(RANGE_CHECK, "") X(LIST_CHECK, "")                                                       \
  X(LEN_EQ, "b") X(LEN_GE, "b") X(INDEXC, "b") X(FIELDC, "b") X(SLICE, "b")                  \
  X(REC_TEST, "bc") X(MATCH_FAIL, "")

typedef enum {
#define X(name, layout) OP_##name,
  OPCODES(X)
#undef X
      OP_COUNT
} OpCode;

typedef struct {
  int count;
  int capacity;
  uint8_t* code;
  int line_count; /* number of runs */
  int line_capacity;
  int* lines; /* pairs: line, number of bytes */
  ValueArray constants;
} Chunk;

void chunk_init(Chunk* c);
void chunk_free(Chunk* c);
void chunk_write(Chunk* c, uint8_t byte, int line);
int chunk_add_constant(Chunk* c, Value v); /* caller keeps v reachable; returns index */
int line_at(const Chunk* c, int offset);

#endif
