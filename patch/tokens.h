/* tools/theme.py write_tokens wrote this from its TOKENS; edit those, then run it again. */
enum { TOK_CANVAS, TOK_PRIMARY, TOK_SECONDARY, TOK_TERTIARY, TOK_CHEVRON, TOK_TRACK, TOK_ON_ACCENT, TOK_CAPTION_ON_ACCENT, TOK_RAISED, TOK_RAISED_2, TOK_OFF, TOK_POSITIVE, TOK_WARNING, TOK_NEGATIVE, TOK_FAVORITE, TOK_ACCENT_TEXT, TOK_STATUS_BLUE, TOK_N };
#define RGB_CANVAS 0x000000
#define RGB_PRIMARY 0xffffff
#define RGB_SECONDARY 0xababab
#define RGB_TERTIARY 0x858585
#define RGB_CHEVRON 0x999999
#define RGB_TRACK 0x333333
#define RGB_ON_ACCENT 0xffffff
#define RGB_CAPTION_ON_ACCENT 0xf4d4d8
#define RGB_RAISED 0x1c1c1e
#define RGB_RAISED_2 0x2c2c2e
#define RGB_OFF 0x3a3a3c
#define RGB_POSITIVE 0x34c759
#define RGB_WARNING 0xff9f0a
#define RGB_NEGATIVE 0xff453a
#define RGB_FAVORITE 0xff375f
#define RGB_ACCENT_TEXT 0xc84c50
#define RGB_STATUS_BLUE 0x2160d8
#define RGB_CANVAS_L 0xffffff
#define RGB_PRIMARY_L 0x000000
#define RGB_SECONDARY_L 0x5c5c5c
#define RGB_TERTIARY_L 0x6e6e6e
#define RGB_CHEVRON_L 0x8a8a8a
#define RGB_TRACK_L 0xd9d9d9
#define RGB_ON_ACCENT_L 0xffffff
#define RGB_CAPTION_ON_ACCENT_L 0xf4d4d8
#define RGB_RAISED_L 0xe3e3e1
#define RGB_RAISED_2_L 0xd3d3d1
#define RGB_OFF_L 0xc5c5c3
#define RGB_POSITIVE_L 0x34c759
#define RGB_WARNING_L 0xff9f0a
#define RGB_NEGATIVE_L 0xd70015
#define RGB_FAVORITE_L 0xff375f
#define RGB_ACCENT_TEXT_L 0xb8141c
#define RGB_STATUS_BLUE_L 0x2160d8
#define UI_TOKENS {{RGB_CANVAS, RGB_CANVAS_L}, {RGB_PRIMARY, RGB_PRIMARY_L}, {RGB_SECONDARY, RGB_SECONDARY_L}, {RGB_TERTIARY, RGB_TERTIARY_L}, {RGB_CHEVRON, RGB_CHEVRON_L}, {RGB_TRACK, RGB_TRACK_L}, {RGB_ON_ACCENT, RGB_ON_ACCENT_L}, {RGB_CAPTION_ON_ACCENT, RGB_CAPTION_ON_ACCENT_L}, {RGB_RAISED, RGB_RAISED_L}, {RGB_RAISED_2, RGB_RAISED_2_L}, {RGB_OFF, RGB_OFF_L}, {RGB_POSITIVE, RGB_POSITIVE_L}, {RGB_WARNING, RGB_WARNING_L}, {RGB_NEGATIVE, RGB_NEGATIVE_L}, {RGB_FAVORITE, RGB_FAVORITE_L}, {RGB_ACCENT_TEXT, RGB_ACCENT_TEXT_L}, {RGB_STATUS_BLUE, RGB_STATUS_BLUE_L}}
#define UI_ACCENT_KEY "OLED_ACCENT"
#define UI_ACCENT_N 12
#define UI_ACCENT_DEFAULT 11
#define UI_ACCENTS {{0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}, {0}, {0x2160d8, 0x3c74dc, 0x3870dc, 0x2060d8, 0xdce8f8, 0x2160d8}, {0xb8141c, 0xc03038, 0xc84c50, 0xb8141c, 0xf4d4d8, 0xb8141c}}
#define UI_SHELF {.top = 13, .x1 = 128, .xs = 35, .z1 = 77, .zs = 0, .eye = 256, .bright1 = 192, .bright2 = 128, .reflect = 46, .reflect_top = 0, .radius = 12, .tilt = 90, .horizon = 64, .third = 1, .swing = 2, .lift = 0, .view_h = 220, .eye_turn = 0, .art_persp = 100, .thumb = 1, .name_px = 27, .artist_px = 22, .text_y = 173, .artist_y = 27, .ticks_turn = 36, .fast_at = 23, .fast_full = 90, .detent = 80, .hold_ms = 5000, .stop_ms = 60, .stop_left = 60, .rate_up = 120, .rate_down = 50, .back = 50, .dead = 1, .contact_ms = 40, .aim_snap = 30, .arch_at = 8, .arch_full = 16, .arch_span = 500, .arch_in = 100, .arch_out = 62, .arch_tau = 56}
