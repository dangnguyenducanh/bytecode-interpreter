/* vm.h: the virtual machine state and its public entry points.
 *
 * One global VM (like a process-wide interpreter): the value stack is a fixed
 * array, call frames a fixed array of FRAMES_MAX + 1 (slot 0 is the script).
 * Frame layout (SPEC 4.2): `slots` points at the first parameter and the
 * callee is not part of the frame; `ret_sp` is where the result goes (the
 * callee slot for CALL, the receiver slot for INVOKE), so RET leaves
 * sp = ret_sp + 1 whatever the arguments were.
 * Globals are resolved to array slots at compile time (D12); a slot holds
 * VAL_UNDEF until `let` defines it.
 * Fields below `// options` are set by main.c / the fuzz harnesses before run.
 */
#ifndef TARN_VM_H
#define TARN_VM_H

#include <setjmp.h>
#include <stdio.h>

#include "config.h"
#include "object.h"
#include "value.h"

typedef struct {
  ObjClosure* closure;
  uint8_t* ip;
  Value* slots;
  Value* ret_sp;
} CallFrame;

typedef enum { INTERPRET_OK, INTERPRET_COMPILE_ERROR, INTERPRET_RUNTIME_ERROR } InterpretResult;

typedef struct {
  Value stack[STACK_MAX];
  Value* sp;
  CallFrame frames[FRAMES_MAX + 1];
  int frame_count;

  Value globals[GLOBALS_MAX];
  ObjString* global_names[GLOBALS_MAX];
  int global_count;
  Table global_index; /* name -> slot number */

  Table strings; /* the intern table (weak) */
  ObjUpvalue* open_upvalues;

  /* memory */
  Obj* objects;
  size_t bytes_allocated;
  size_t next_gc;
  size_t max_bytes;
  Obj** gray_stack;
  int gray_count;
  int gray_capacity;
  bool collecting;
  uint32_t next_shape_id;
  uint64_t gc_runs;
  uint64_t gc_freed;
  uint64_t gc_ns;

  /* options */
  bool gc_stress;
  bool gc_log;
  bool trace;
  size_t heap_limit; /* bytes, 0 = none */
  uint64_t max_steps; /* with TARN_STEP_LIMIT */
  uint64_t steps;
  FILE* out;
  FILE* errout;
  jmp_buf* oom_jmp; /* if set, an out-of-memory condition longjmps here */
  void (*trace_hook)(FILE* out); /* tarn-tw: prints the call trace instead of frames[] (NULL for the VM) */

#if TARN_STATS
  uint64_t op_count[OP_COUNT];
  uint64_t pair_count[OP_COUNT][OP_COUNT]; /* [previous][current] opcode (TARN_STATS builds only) */
  int prev_op;
#endif

  Buf dbuf; /* scratch buffer for the display form */
  size_t display_limit; /* the display form of one value may not exceed this many bytes (C-only limit) */
  bool display_overflow;
} VM;

extern VM vm;

void vm_init(void);
void vm_free(void);
void vm_push(Value v);
Value vm_pop(void);

/* Slot of a global name, allocating one if it is new; -1 if there are too many. */
int vm_global_slot(ObjString* name);

/* Compile and run `source` (length bytes, no NUL needed). */
InterpretResult vm_interpret(const char* source, size_t length);

/* Raise a runtime error (message and trace go to vm.errout); natives return false afterwards. */
void vm_runtime_error(const char* fmt, ...);
void vm_runtime_error_raw(const char* msg, size_t len);

void vm_print_stats(FILE* f);

/* Upvalue helpers, shared with the tree-walker (src/tw): capture the stack slot `local`, or close every
 * open upvalue that points at `last` or above. */
ObjUpvalue* vm_capture_upvalue(Value* local);
void vm_close_upvalues(Value* last);

#endif
