#ifndef EXPERIMENT_PATCH_H
#define EXPERIMENT_PATCH_H

/*
 * Binary patch for libapp.so experiment evaluator.
 *
 * The Phoenix guest checks experiment enrollment via an evaluator function
 * at file offset 0x01FF58C4 in the armeabi-v7a libapp.so. The function
 * checks "2026-11-phoenix-app-access" and returns 0 (ineligible) or 1
 * (enrolled). We overwrite it with:
 *
 *   MOVS R0, #1   ; 01 20
 *   BX LR          ; 70 47
 *
 * This makes all experiment checks return true (enrolled).
 *
 * Combined with the Gateway READY payload rewrite (experiment_rewrite.c),
 * this ensures the guest runs the Phoenix UI path.
 */

#define EXP_PATCH_OFFSET  0x01FF58C4
#define EXP_PATCH_SIZE    4

static const unsigned char EXP_PATCH_BYTES[EXP_PATCH_SIZE] = {
    0x01, 0x20,  /* MOVS R0, #1 */
    0x70, 0x47   /* BX LR       */
};

static const unsigned char EXP_ORIG_BYTES[EXP_PATCH_SIZE] = {
    0x10, 0xB5,  /* PUSH {R4,LR} */
    0x09, 0x49   /* LDR R1, [PC,#0x24] */
};

#endif /* EXPERIMENT_PATCH_H */
