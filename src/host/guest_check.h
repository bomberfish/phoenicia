/*
 * guest_check.h — compare the loaded guest's wire tables with the host's.
 *
 * The host's module, method, event and field numbers, and its render prop
 * keys, are fixed in its source; libapp.so carries the names behind both
 * (see tools/guest_tables.py).  Once libapp.so is loaded, the guest's
 * tables are read out of its image and compared by name: a build that
 * renumbers something is reported in the log before the guest starts, not
 * found later as a screen that silently goes wrong.  The ids the guest
 * declares are kept, so that the host sends it no event it doesn't know.
 */
#ifndef GUEST_CHECK_H
#define GUEST_CHECK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read and compare the tables of the libapp.so image at [base, base+size),
   whose pointers count from va (where it is loaded, on the phone).  Logs
   a summary, and the first mismatches.  Returns the number of names whose
   number differs from the host's (0: the host's numbers all hold). */
int guest_check_tables(const uint8_t *base, size_t size, uint32_t va);

/* 1 if the loaded guest declares this id (a module, method, event or
   field), or if its tables could not be read; 0 if it does not. */
int guest_knows_id(uint16_t id);

#ifdef __cplusplus
}
#endif

#endif
