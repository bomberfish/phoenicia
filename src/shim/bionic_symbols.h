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

/* Initialize the entire shim stack (call once at startup) */
void bionic_shim_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_SYMBOLS_H */
