/*
 * bionic_symbols.h — Master symbol table for the Bionic shim.
 * Register all shimmed symbols with the ELF loader so that
 * the Discord .so can resolve them.
 */
#ifndef BIONIC_SYMBOLS_H
#define BIONIC_SYMBOLS_H

#include "bionic_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Register all Bionic shim symbols with the ELF loader */
void bionic_register_all_symbols(void);

/* Register ABI-correct overrides (soft-float wrappers, loud abort/log
 * paths, small missing libc imports). Defined in bionic_softfp.c; these
 * take precedence over the static tables. */
void bionic_register_abi_overrides(void);

/* Initialize the entire shim stack (call once at startup) */
void bionic_shim_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_SYMBOLS_H */
