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
const char *phoenix_host_data_path(void);

/* host_voice.c: the Voice module and the guest's media engine.
 * host_voice_before_guest is called with libapp.so's handle once it is
 * loaded and before the guest is made; host_voice_app_state when the app
 * leaves the foreground (0) or returns to it (1), from any thread. */
void host_voice_register(void);
void host_voice_before_guest(void *app_lib);
void host_voice_app_state(int foreground);

/* host_push.c: the app was started, or brought up, with a launch string
 * (a tapped toast carries one).  Any thread; UTF-8. */
void host_push_launch(const char *arg);

#ifdef __cplusplus
}
#endif

#endif /* HOST_MAIN_H */
