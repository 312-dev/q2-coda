/* The internal buzzer's PWM channel through the stock driver, /dev/jz_pwm (soc_pwm.ko): Find My
 * Vamp's jingle (findmy_tune.h) and a keyboard's key tick (keytick.c) both play on it.
 *
 * The ioctls: RELEASE and REQUEST take a channel by value and a pin name ("PC01", 12 bytes) and
 * answer the channel; CONFIG takes u32[6] {1, 0, 0, frequency in Hz, 100, channel}; LEVEL takes
 * u32[2] {channel, duty %}. CONFIG is refused while the channel runs, so the level goes to 0 first.
 * The MCU's click leaves the channel marked as working ("Cannot configure at working" on the next
 * CONFIG), so a player releases it before it requests it. */
#ifndef JZ_PWM_H
#define JZ_PWM_H

#define PWM_RELEASE 0x80045016u
#define PWM_REQUEST 0x8001500bu
#define PWM_CONFIG 0x80185021u
#define PWM_LEVEL 0xc004502cu
#define PWM_BUZZER_CH 1       /* the buzzer's PWM channel */
#define PWM_BUZZER_PIN "PC01" /* its pin, as REQUEST names it */

#endif
