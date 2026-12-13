/*
 * wp_haptics.cpp — the phone's vibration motor (see wp_haptics.h).
 *
 * Android's haptics are a vocabulary of short, shaped effects on a linear
 * actuator.  A Windows Phone has a plain motor that is on or off
 * (Windows.Phone.Devices.Notification.VibrationDevice), so an effect
 * becomes one to three pulses whose lengths stand for its weight.
 *
 * Off until the user switches it on (settings.cpp): the first version,
 * with pulses as short as Android's, left a Lumia 1020's motor running
 * (see PULSE_LEAST below).
 */
#include "pch.h"
#include "wp_haptics.h"

#include <string.h>

using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Phone::Devices::Notification;
using namespace Windows::System::Threading;

extern "C" void host_log(const char *msg);

static volatile LONG s_enabled = 0;
static volatile LONG s_told;            /* the first failure is logged, the rest are not */
static ULONGLONG s_last;                /* when the last effect began */
static ULONGLONG s_window;              /* start of the two seconds being counted */
static int s_in_window;                 /* effects played in them */
static ULONGLONG s_quiet_until;         /* a runaway source is not played until then */
static volatile LONG s_said;            /* effects logged so far */

/* May an effect play now?  Feedback is a tap now and then.  Something that
   asks for one on every frame is a fault somewhere (an engine input the
   host does not feed, say), and the motor must not answer it with a buzz
   that never ends: at most six effects in two seconds, and a source that
   keeps asking past that is left out for ten seconds. */
static bool may_play(const char *what)
{
    ULONGLONG now = GetTickCount64();
    if (now < s_quiet_until) return false;
    if (now - s_last < 60) return false;
    if (now - s_window > 2000) { s_window = now; s_in_window = 0; }
    if (++s_in_window > 6) {
        s_quiet_until = now + 10000;
        char lb[120];
        _snprintf(lb, sizeof(lb), "[haptics] too many effects (last: %.40s); quiet for 10 s", what);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        return false;
    }
    s_last = now;
    if (InterlockedIncrement(&s_said) <= 40) {
        char lb[100];
        _snprintf(lb, sizeof(lb), "[haptics] %.60s", what);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    return true;
}

/* The shortest pulse asked of the motor.  On a Lumia 1020 a single
   Vibrate of 10 or 12 ms did not give a tick: the motor started and never
   stopped, until the app was closed.  So nothing shorter than this is
   asked for, and no pulse is trusted to end by itself: each one is
   cancelled by a timer of our own a little after it should be over. */
#define PULSE_LEAST 30

static volatile LONG s_pulse;           /* counts pulses: a cancel is for the last one only */

static void motor_stop(void)
{
    try {
        auto device = VibrationDevice::GetDefault();
        if (device) device->Cancel();
    } catch (...) {
    }
}

static void pulse(int ms)
{
    if (!s_enabled || ms <= 0) return;
    if (ms < PULSE_LEAST) ms = PULSE_LEAST;
    if (ms > 400) ms = 400;
    try {
        auto device = VibrationDevice::GetDefault();
        if (!device) return;
        TimeSpan span;
        span.Duration = (long long)ms * 10000;
        LONG mine = InterlockedIncrement(&s_pulse);
        device->Vibrate(span);
        TimeSpan until;
        until.Duration = (long long)(ms + 25) * 10000;
        ThreadPoolTimer::CreateTimer(ref new TimerElapsedHandler([mine](ThreadPoolTimer^) {
            if (s_pulse == mine) motor_stop();
        }), until);
    } catch (...) {
        motor_stop();
        if (InterlockedExchange(&s_told, 1) == 0)
            host_log("[haptics] the phone would not vibrate");
    }
}

static void pulse_later(int after_ms, int ms)
{
    if (after_ms <= 0) { pulse(ms); return; }
    try {
        TimeSpan delay;
        delay.Duration = (long long)after_ms * 10000;
        ThreadPoolTimer::CreateTimer(ref new TimerElapsedHandler([ms](ThreadPoolTimer^) { pulse(ms); }), delay);
    } catch (...) {
    }
}

/* An effect as up to three pulses: on, off, on, off, on (ms).  The lengths
   are the ones Leyline itself falls back to on a phone whose motor has no
   amplitude control (modules/m0.java), after the same renaming it does:
   the light and medium impacts and a selection are all its "tick". */
static const struct { const char *name; int on1, off1, on2, off2, on3; } k_effects[] = {
    { "effectTick",                 15, 0, 0, 0, 0 },
    { "impactLight",                15, 0, 0, 0, 0 },
    { "impactMedium",               15, 0, 0, 0, 0 },
    { "selection",                  15, 0, 0, 0, 0 },
    { "dragAndDropMove",            15, 0, 0, 0, 0 },
    { "dragAndDropEnd",             15, 0, 0, 0, 0 },
    { "dragAndDropStart",           40, 0, 0, 0, 0 },
    { "effectClick",                20, 0, 0, 0, 0 },
    { "effectDoubleClick",          20, 40, 20, 0, 0 },
    { "effectHeavyClick",           50, 0, 0, 0, 0 },
    { "impactHeavy",                60, 0, 0, 0, 0 },
    { "soft",                       10, 0, 0, 0, 0 },
    { "rigid",                      30, 0, 0, 0, 0 },
    { "notificationSuccess",        40, 60, 20, 0, 0 },
    { "confirm",                    40, 60, 20, 0, 0 },
    { "notificationWarning",        20, 60, 40, 0, 0 },
    { "notificationError",          20, 40, 30, 40, 40 },
    { "reject",                     60, 40, 30, 0, 0 },
    { "toggleOn",                   15, 30, 25, 0, 0 },
    { "toggleOff",                  25, 30, 15, 0, 0 },
    { "gestureStart",               15, 0, 0, 0, 0 },
    { "dragStart",                  15, 0, 0, 0, 0 },
    { "gestureEnd",                 20, 0, 0, 0, 0 },
    { "gestureThresholdActivate",   20, 0, 0, 0, 0 },
    { "threshold",                  20, 0, 0, 0, 0 },
    { "gestureThresholdDeactivate", 10, 0, 0, 0, 0 },
    { "segmentTick",                10, 0, 0, 0, 0 },
    { "segmentFrequentTick",        8, 0, 0, 0, 0 },
    /* Android's own constants, with no lengths in Leyline: by feel */
    { "longPress",                  40, 0, 0, 0, 0 },
    { "keyboardPress",              20, 0, 0, 0, 0 },
    { "keyboardTap",                15, 0, 0, 0, 0 },
    { "keyboardRelease",            10, 0, 0, 0, 0 },
    { "virtualKey",                 15, 0, 0, 0, 0 },
    { "virtualKeyRelease",          10, 0, 0, 0, 0 },
    { "clockTick",                  15, 0, 0, 0, 0 },
    { "contextClick",               20, 0, 0, 0, 0 },
    { "textHandleMove",             10, 0, 0, 0, 0 },
};

extern "C" void wp_haptics_enable(int on)
{
    InterlockedExchange(&s_enabled, on ? 1 : 0);
    if (!on) wp_haptics_stop();
}

extern "C" void wp_haptics_stop(void)
{
    InterlockedIncrement(&s_pulse);
    motor_stop();
}

extern "C" void wp_haptic(const char *name)
{
    if (!s_enabled || !name) return;
    if (!*name) name = "impactLight";
    int on1 = 15, off1 = 0, on2 = 0, off2 = 0, on3 = 0;
    for (size_t i = 0; i < sizeof(k_effects) / sizeof(k_effects[0]); i++) {
        if (strcmp(name, k_effects[i].name) == 0) {
            on1 = k_effects[i].on1; off1 = k_effects[i].off1; on2 = k_effects[i].on2;
            off2 = k_effects[i].off2; on3 = k_effects[i].on3;
            break;
        }
    }
    if (!may_play(name)) return;
    pulse(on1);
    if (on2 > 0) pulse_later(on1 + off1, on2);
    if (on3 > 0) pulse_later(on1 + off1 + on2 + off2, on3);
}

extern "C" void wp_haptic_pattern(const int *at_ms, const int *for_ms, const double *strength, int n)
{
    if (!s_enabled || !at_ms || !for_ms) return;
    if (!may_play("(pattern)")) return;
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) {
        if (strength && strength[i] < 0.2) continue;        /* too faint for an on/off motor */
        int ms = for_ms[i] > 0 ? for_ms[i] : 50;
        if (strength && strength[i] < 0.6 && ms > 20) ms = 20;
        if (at_ms[i] > 10000) continue;
        pulse_later(at_ms[i] < 0 ? 0 : at_ms[i], ms);
    }
}
