/*
 * wp_haptics.h — the phone's vibration motor, for the guest's haptics.
 */
#ifndef WP_HAPTICS_H
#define WP_HAPTICS_H

#ifdef __cplusplus
extern "C" {
#endif

/* One of Leyline's named effects ("impactLight", "selection", "longPress",
 * "notificationError", ...).  An unknown name gives a light tap.  Any
 * thread. */
void wp_haptic(const char *name);

/* A pattern: n pulses, pulse i beginning at_ms[i] after the call and
 * lasting for_ms[i], at strength[i] (0..1: a motor that is only on or off
 * leaves out the faint ones).  Any thread. */
void wp_haptic_pattern(const int *at_ms, const int *for_ms, const double *strength, int n);

/* The user's switch (settings.cpp).  Off, as it is until told otherwise:
 * nothing above does anything, and the motor is stopped. */
void wp_haptics_enable(int on);

/* Stop the motor now (the app is going to the background). */
void wp_haptics_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* WP_HAPTICS_H */
