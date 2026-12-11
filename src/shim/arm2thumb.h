/*
 * arm2thumb.h -- single-instruction ARM (A32) -> Thumb-2 (T32) translator.
 *
 * Windows Phone 8.1 only supports Thumb-2 user code.  ARM-state code does
 * execute, but the first interrupt or page fault taken in ARM state is
 * turned into STATUS_ILLEGAL_INSTRUCTION, and ARM state cannot be resumed
 * from the exception (the kernel forces the T bit).  The exception context
 * is precise, though, so the loader's vectored exception handler recovers
 * like this: translate the one interrupted ARM instruction into Thumb-2,
 * run that copy, and jump straight back to native ARM code at the next
 * instruction.
 *
 * This file is the pure translation step: no OS dependencies, no global
 * state, so it can be differential-tested on a desktop host.
 */
#ifndef ARM2THUMB_H
#define ARM2THUMB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A2T_END          1   /* instruction always transfers control          */
#define A2T_UNSUPPORTED  2   /* not translated: output just re-enters ARM
                                state at the same instruction                 */

#define A2T_MAX_BYTES    128  /* upper bound on the output of one instruction  */

/*
 * Translate ARM instruction `w` located at address `addr`.
 * The generated Thumb-2 code will execute at `out_addr` (must be a multiple
 * of 4) and is written to `out` (at least A2T_MAX_BYTES).  It performs the
 * instruction and then continues in ARM state at addr+4 (or at the branch
 * target).  Returns the number of bytes written (a multiple of 4).
 *
 * The generated code may use the word at [sp, #-128] as scratch.
 */
int a2t_translate_insn(uint32_t addr, uint32_t w, uint32_t out_addr,
                       uint8_t *out, int *flags);

#ifdef __cplusplus
}
#endif
#endif
