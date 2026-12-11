/*
 * host_main.h — Phoenix host entry point
 */
#ifndef HOST_MAIN_H
#define HOST_MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Start the Phoenix host. Loads the guest .so, initializes all subsystems,
 * and enters the tick loop. Returns 0 on clean shutdown, -1 on error.
 * Blocks until phoenix_host_request_shutdown() is called. */
int phoenix_host_main(const char *so_path);

/* Start phoenix_host_main() on a dedicated thread with a large stack. */
int phoenix_host_start(const char *so_path);

/* Signal the tick loop to stop. Safe to call from any thread. */
void phoenix_host_request_shutdown(void);

/* Set the writable data directory (e.g. LocalFolder on WP8.1).
 * Must be called before phoenix_host_main(). The string is copied. */
void phoenix_host_set_data_path(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* HOST_MAIN_H */
