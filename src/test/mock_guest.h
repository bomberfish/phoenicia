#ifndef PHOENIX_MOCK_GUEST_H
#define PHOENIX_MOCK_GUEST_H

#include <stddef.h>
#include <stdint.h>

int mock_guest_run(void (*apply_ops)(const uint8_t *, size_t, void *), void *ctx);
int mock_guest_run_login(void (*apply_ops)(const uint8_t *, size_t, void *), void *ctx);
int mock_guest_run_chat(void (*apply_ops)(const uint8_t *, size_t, void *), void *ctx);

#endif
