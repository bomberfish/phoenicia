/*
 * borg_symbols.h — Master symbol table for borg, the Bionic shim.
 * Register all shimmed symbols with the ELF loader so that
 * the Discord .so can resolve them.
 */
#ifndef BORG_SYMBOLS_H
#define BORG_SYMBOLS_H

#include "borg_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Register all of borg's symbols with the ELF loader */
void borg_register_all_symbols(void);

/* Register ABI-correct overrides (soft-float wrappers, loud abort/log
 * paths, small missing libc imports). Defined in borg_softfp.c; these
 * take precedence over the static tables. */
void borg_register_abi_overrides(void);

/* Android's AAudio over the phone's audio, for the guest's voice engine
 * (borg_aaudio.c). */
void borg_aaudio_register(void);
void borg_aaudio_set_speaker(int on);   /* output to the loudspeaker (1) or the earpiece (0) */

/* Android's NDK media codec (H.264 decode on the phone's video hardware),
 * AMediaFormat, AImageReader and ANativeWindow (borg_mediacodec.c). */
void borg_mediacodec_register(void);
void borg_egl_register(void);

/* Initialize the entire shim stack (call once at startup) */
void borg_shim_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_SYMBOLS_H */
