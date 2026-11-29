/* A keyboard's key tick on the internal buzzer (docs/internals.md#key-tone): q2ui's "tick HZ MS"
 * (q2ui_gate.c ctl), a tick of that pitch and length where the MCU's click would be one fixed
 * sound. nav/input.c ringnav_keytick gates it as a click and runs this on the buzzer's worker,
 * never the UI thread, as it sleeps the tick's length.
 *
 * The buzzer has no volume (findmy_tune.h): a 50% square wave is its loudest, so the tick is made
 * soft by a narrow pulse, TICK_DUTY, which has less of the fundamental. It is played through the
 * stock PWM driver as Find My Vamp's jingle is (jz_pwm.h): the channel taken (released, then
 * requested), CONFIG at hz, the level at TICK_DUTY for ms, then the pin low and the channel given
 * back for the MCU's next click. A step refused ends it there, silent. */
#include "jz_pwm.h"
#include "navigation.h"

#define TICK_DUTY 15 /* percent */

static void level(int fd, int ch, unsigned duty) {
    unsigned a[2] = { (unsigned)ch, duty };
    ioctl(fd, PWM_LEVEL, a);
}

void keytick_play(unsigned hz, unsigned ms) {
    int fd = open("/dev/jz_pwm", 2 /* O_RDWR */);
    if (fd < 0) return;
    char pin[12] = PWM_BUZZER_PIN;
    ioctl(fd, PWM_RELEASE, PWM_BUZZER_CH);
    int ch = ioctl(fd, PWM_REQUEST, pin);
    if (ch >= 0) {
        unsigned c[6] = { 1, 0, 0, hz, 100, (unsigned)ch };
        if (ioctl(fd, PWM_CONFIG, c) >= 0) {
            level(fd, ch, TICK_DUTY);
            usleep(ms * 1000);
            level(fd, ch, 0);
        }
        ioctl(fd, PWM_RELEASE, ch);
    }
    close(fd);
}
