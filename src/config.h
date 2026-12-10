/* config.h: limits and build switches shared by every C file.
 *
 * The limits that exist only in C (not language semantics, SPEC section 2) are
 * checked by the compiler and reported as compile errors, or at call time as
 * `stack overflow`: 256 locals, 256 upvalues, 65536 constants and 65536
 * globals per program, 16-bit jump offsets, 65535 items in one list literal.
 * Build switches (set with -D on the command line, see the Makefile):
 *   TARN_STEP_LIMIT=1  count instructions and stop at vm.max_steps (fuzzing)
 *   TARN_TRACE=1       --trace prints every instruction with the stack
 *   TARN_STATS=1       count executed opcodes and opcode pairs (printed by --stats)
 * Optimizations (SPEC D13, PERF_LOG.md), each a compile-time toggle so that the
 * baseline stays reproducible and the 2^3 ablation can be built:
 *   TARN_COMPUTED_GOTO=1  threaded dispatch (`goto *table[op]`) instead of one switch
 *   TARN_NANBOX=1         Value is a NaN-boxed uint64_t instead of a 16-byte tagged struct
 *   TARN_INLINE_CACHE=1   per-site cache {shape_id, field slot or method} for GETF/SETF/INVOKE
 */
#ifndef TARN_CONFIG_H
#define TARN_CONFIG_H

#define FRAMES_MAX 1000      /* call depth besides the script frame (D11) */
#define STACK_MAX (1 << 20)  /* value stack slots; functions declare how many they need */
#define LOCALS_MAX 256
#define UPVALUES_MAX 256
#define CONSTANTS_MAX 65536
#define GLOBALS_MAX 65536
#define NEST_LIMIT 200       /* D10 / D23 */
#define ARGS_MAX 255
#define DISPLAY_DEPTH_MAX 16 /* D27 */
#define STACK_SLACK 8        /* values a function may push beyond what the compiler counted */

#define GC_HEAP_GROW 2
#define GC_FIRST_THRESHOLD (1024 * 1024)

/* Defaults of a plain `make`: the configuration that won the ablation (results/summary.md). */
#ifndef TARN_COMPUTED_GOTO
#define TARN_COMPUTED_GOTO 1
#endif
#ifndef TARN_NANBOX
#define TARN_NANBOX 1
#endif
#ifndef TARN_INLINE_CACHE
#define TARN_INLINE_CACHE 1
#endif
#ifndef TARN_STATS
#define TARN_STATS 0
#endif
#ifndef TARN_STEP_LIMIT
#define TARN_STEP_LIMIT 0
#endif
#ifndef TARN_TRACE
#define TARN_TRACE 0
#endif

#endif
