/* debug.c: disassembler driven by the operand layout strings of OPCODES.
 *
 * Output: `offset line OPNAME operands`, a `|` instead of the line when it is
 * the same as the previous instruction's. Jump operands are shown as the
 * absolute target offset. CLOSURE and REC have variable length and are decoded
 * here (the layout letters C and R).
 */
#include "debug.h"

#include "memory.h"
#include "vm.h"

static const char* const op_names[] = {
#define X(name, layout) #name,
    OPCODES(X)
#undef X
};
static const char* const op_layouts[] = {
#define X(name, layout) layout,
    OPCODES(X)
#undef X
};

const char* opcode_name(int op) { return op >= 0 && op < OP_COUNT ? op_names[op] : "?"; }

static void print_const(Chunk* c, int k, FILE* out) {
  Buf b = {0};
  display_value(&b, c->constants.values[k], 0);
  fprintf(out, "%5d '%.*s'", k, (int)b.len, b.p ? b.p : "");
  buf_free(&b);
}

int disassemble_instruction(Chunk* c, int offset, FILE* out) {
  fprintf(out, "%04d ", offset);
  int line = line_at(c, offset);
  if (offset > 0 && line == line_at(c, offset - 1)) fprintf(out, "   | ");
  else fprintf(out, "%4d ", line);
  uint8_t op = c->code[offset];
  if (op >= OP_COUNT) {
    fprintf(out, "unknown opcode %d\n", op);
    return offset + 1;
  }
  fprintf(out, "%-12s", op_names[op]);
  int at = offset + 1;
  for (const char* l = op_layouts[op]; *l; l++) {
    switch (*l) {
      case 'b': fprintf(out, " %d", c->code[at]); at += 1; break;
      case 'w': fprintf(out, " %d", c->code[at] | (c->code[at + 1] << 8)); at += 2; break;
      case 'c':
        fputc(' ', out);
        print_const(c, c->code[at] | (c->code[at + 1] << 8), out);
        at += 2;
        break;
      case 'g': {
        int slot = c->code[at] | (c->code[at + 1] << 8);
        fprintf(out, " %d '%s'", slot, slot < vm.global_count ? vm.global_names[slot]->chars : "?");
        at += 2;
        break;
      }
      case 'j': fprintf(out, " -> %04d", at + 2 + (c->code[at] | (c->code[at + 1] << 8))); at += 2; break;
      case 'l': fprintf(out, " -> %04d", at + 2 - (c->code[at] | (c->code[at + 1] << 8))); at += 2; break;
      case 'C': {
        int k = c->code[at] | (c->code[at + 1] << 8);
        at += 2;
        fputc(' ', out);
        print_const(c, k, out);
        ObjFunction* f = (ObjFunction*)AS_OBJ(c->constants.values[k]);
        for (int i = 0; i < f->upvalue_count; i++) {
          fprintf(out, "\n%04d      |   %s %d", at, c->code[at] ? "local" : "upvalue", c->code[at + 1]);
          at += 2;
        }
        break;
      }
      case 'R': {
        int k = c->code[at] | (c->code[at + 1] << 8);
        int n = c->code[at + 2] | (c->code[at + 3] << 8);
        at += 4;
        fputc(' ', out);
        print_const(c, k, out);
        fprintf(out, " fields:");
        for (int i = 0; i < n; i++) {
          fputc(' ', out);
          print_const(c, c->code[at] | (c->code[at + 1] << 8), out);
          at += 2;
        }
        break;
      }
      default: break;
    }
  }
  fputc('\n', out);
  return at;
}

void disassemble_function(ObjFunction* f, FILE* out) {
  fprintf(out, "== %s (arity %d, upvalues %d, max stack %d) ==\n", f->name ? f->name->chars : "<script>", f->arity,
          f->upvalue_count, f->max_stack);
  for (int off = 0; off < f->chunk.count;) off = disassemble_instruction(&f->chunk, off, out);
  for (int i = 0; i < f->chunk.constants.count; i++) {
    Value v = f->chunk.constants.values[i];
    if (IS_OBJ(v) && OBJ_TYPE(v) == OBJ_FUNCTION) {
      fputc('\n', out);
      disassemble_function((ObjFunction*)AS_OBJ(v), out);
    }
  }
}
