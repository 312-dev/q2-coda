/* General > Date & Time on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4): the four settings
 * VampOS's docs/gate.md (The pipe) has words for, in its order, with today's Automatic Time Zone
 * above the zone it would set, as today's autotime_page has it over the zone list
 * (patch/navigation.c ringnav_timezone_row):
 *
 * - Set Time Automatically, stock's [SYSSET] AUTOSYNCTIME (1 on, anything else off, a file without
 * it 1, as q2netd reads it: VampOS's docs/netd.md, Network time), "set autotime 0|1".
 * - 24-Hour Time, [SYSSET] TIME24H, "set clock24 0|1": on unless 0, the rule the status row's clock
 * follows on Vamp OS (ui/api.c api_told's clock24), so the row and the clock always agree.
 * - Automatic Time Zone, today's [Q2POD] AUTOZONE (on unless 0, patch/nav/rows_settings.c
 * pod_settings). Its value is shown; its Centre toasts "Not on VampOS yet" and sends nothing:
 * gate.md saves `set autozone` but nothing on VampOS looks the zone up, so it has no caption either
 * (today's names the network's location, which nothing reads there).
 * - Time Zone, [SYSSET] TIMEZONE, the zone page's index into today's table (tools/build.py
 * TIMEZONES, which VampOS's /usr/share/vamp/timezones is written from: docs/sysd.md, The clock),
 * "set timezone N". A file without the key is 43, UTC; an index past the table, or under 0, is 22,
 * Shanghai, as q2sysd takes it. A zone picked by hand turns Automatic Time Zone off: q2gate writes
 * AUTOZONE 0 first, as today's autozone_off, and the row shows it at once.
 *
 * The zone page is today's (ringnav_timezone_row): the saved zone first, ticked, then the rest west
 * to east by the offset each has now, ties by city (TIMEZONE_ORDER), each its city and that offset
 * ("New York", "UTC-4"). The offsets are read once as the page opens, each zone's TZ set in turn
 * and the one before put back. ponytail: TZ is the process's, as today's; q2ui's loop is one thread
 * and nothing else reads the time meanwhile.
 *
 * A setting's value is config.ini's (ui/config.c); a choice goes down q2ui's pipe to q2gate, which
 * writes the file, and the row shows it at once until the file says so too, as page_display.c does.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "q2ui.h"

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */

/* today's table (tools/build.py TIMEZONES), its zones as VampOS names them (tools/vampos.py
 * zone_names: a POSIX rule standing in for a zone the stock tzdata has wrong takes its name), and
 * each zone's city; test/ui.py datetime checks both against the trees they come from */
static const char *const zones[] = {
    "Etc/GMT+12",
    "Pacific/Midway",
    "Pacific/Honolulu",
    "America/Anchorage",
    "America/Los_Angeles",
    "America/Denver",
    "America/Mexico_City",
    "America/New_York",
    "America/Halifax",
    "America/St_Johns",
    "America/Argentina/Buenos_Aires",
    "Atlantic/Azores",
    "Europe/London",
    "Europe/Amsterdam",
    "Europe/Bucharest",
    "Asia/Kuwait",
    "Asia/Tehran",
    "Asia/Muscat",
    "Asia/Kabul",
    "Asia/Karachi",
    "Asia/Dhaka",
    "Asia/Bangkok",
    "Asia/Shanghai",
    "Asia/Tokyo",
    "Australia/Adelaide",
    "Australia/Sydney",
    "Pacific/Fiji",
    "Pacific/Marquesas",
    "Atlantic/South_Georgia",
    "Asia/Colombo",
    "Asia/Kathmandu",
    "Asia/Yangon",
    "Australia/Eucla",
    "Australia/Lord_Howe",
    "Pacific/Noumea",
    "Pacific/Chatham",
    "Pacific/Tongatapu",
    "Pacific/Kiritimati",
    "America/Chicago",
    "America/Phoenix",
    "Asia/Kolkata",
    "Australia/Brisbane",
    "Pacific/Auckland",
    "UTC",
};
static const char *const cities[] = {
    "Baker Island", "Midway",     "Honolulu",  "Anchorage",  "Los Angeles",   "Denver",
    "Mexico City",  "New York",   "Halifax",   "St. John's", "Buenos Aires",  "Azores",
    "London",       "Amsterdam",  "Bucharest", "Kuwait",     "Tehran",        "Muscat",
    "Kabul",        "Karachi",    "Dhaka",     "Bangkok",    "Shanghai",      "Tokyo",
    "Adelaide",     "Sydney",     "Fiji",      "Marquesas",  "South Georgia", "Colombo",
    "Kathmandu",    "Yangon",     "Eucla",     "Lord Howe",  "Noumea",        "Chatham",
    "Tongatapu",    "Kiritimati", "Chicago",   "Phoenix",    "Kolkata",       "Brisbane",
    "Auckland",     "UTC",
};
#define ZONES ((int)(sizeof zones / sizeof *zones))
#define ZONE_NONE 43 /* a file without the key: UTC (tools/build.py DEFAULT_TIMEZONE) */
#define ZONE_BAD 22  /* an index past the table: Shanghai, as stock's config_init (sysd.md) */
_Static_assert(sizeof zones / sizeof *zones == sizeof cities / sizeof *cities,
               "a city for every zone");

enum { T_AUTOTIME, T_CLOCK24, T_AUTOZONE, T_ZONE, T_ROWS };
static int want[T_ROWS] = { -1, -1, -1,
                            -1 }; /* a choice made here, until the file has it; -1 none */
static int now_of(int i) {
    switch (i) {
    case T_AUTOTIME:
        return config_int("SYSSET", "AUTOSYNCTIME", 1) == 1;
    case T_CLOCK24:
        return config_int("SYSSET", "TIME24H", 1) != 0;
    case T_AUTOZONE:
        return config_int("Q2POD", "AUTOZONE", 1) != 0;
    default: {
        int z = config_int("SYSSET", "TIMEZONE", ZONE_NONE);
        return z < 0 || z >= ZONES ? ZONE_BAD : z;
    }
    }
}
static int value(int i) {
    int now = now_of(i);
    if (want[i] >= 0 && want[i] == now) want[i] = -1;
    return want[i] >= 0 ? want[i] : now;
}
static int count(void *ctx) {
    (void)ctx;
    return T_ROWS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[] = { "Set Time Automatically", "24-Hour Time",
                                          "Automatic Time Zone", "Time Zone" };
    out->title = titles[i];
    if (i == T_ZONE)
        out->value = cities[value(T_ZONE)], out->flags = ROW_CHEVRON;
    else
        out->flags = ROW_SWITCH | (value(i) ? ROW_ON : 0);
}

/* ---- the zone page ---- */
static long offset[ZONES]; /* each zone's offset from UTC as the page opened, in seconds */
static unsigned char
    order[ZONES]; /* the page's rows: the saved zone, then west to east, ties by city */
static char shown[16];
static void offsets_read(void) {
    char was[128];
    const char *tz = getenv("TZ");
    int had = tz != 0;
    if (had) snprintf(was, sizeof was, "%s", tz);
    time_t now = time(0);
    for (int i = 0; i < ZONES; ++i) {
        struct tm tm;
        setenv("TZ", zones[i], 1);
        tzset();
        offset[i] = localtime_r(&now, &tm) ? tm.tm_gmtoff : 0;
    }
    if (had)
        setenv("TZ", was, 1);
    else
        unsetenv("TZ");
    tzset();
}
static void order_rows(int saved) {
    int n = 0;
    order[n++] = (unsigned char)saved;
    for (int i = 0; i < ZONES;
         ++i) { /* by offset, then city: an insertion into the rows after the saved one */
        if (i == saved) continue;
        int j = n++;
        for (; j > 1 &&
               (offset[order[j - 1]] > offset[i] ||
                (offset[order[j - 1]] == offset[i] && strcmp(cities[order[j - 1]], cities[i]) > 0));
             --j)
            order[j] = order[j - 1];
        order[j] = (unsigned char)i;
    }
}
static int z_count(void *ctx) {
    (void)ctx;
    return ZONES;
}
static void z_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    int z = order[i < 0 ? 0 : i >= ZONES ? ZONES - 1 : i];
    long off = offset[z];
    int m = (int)((off < 0 ? -off : off) / 60);
    if (m % 60)
        snprintf(shown, sizeof shown, "UTC%s%d:%02d", off < 0 ? "-" : "+", m / 60, m % 60);
    else
        snprintf(shown, sizeof shown, "UTC%s%d", off < 0 ? "-" : "+", m / 60);
    out->title = cities[z], out->value = shown, out->flags = z == value(T_ZONE) ? ROW_CHECK : 0;
}
static void z_chosen(void *ctx, int i) {
    (void)ctx;
    int z = order[i < 0 ? 0 : i >= ZONES ? ZONES - 1 : i];
    if (z == value(T_ZONE) || player_set("timezone", z)) return;
    want[T_ZONE] = z, want[T_AUTOZONE] = 0; /* q2gate writes AUTOZONE 0 first (gate.md) */
    list_rows_changed();
    ui_mark_all();
}
static int z_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n +
           snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", value(T_ZONE));
}
static ui_page z_page;
void timezone_push(void) {
    if (!z_page.step) z_page = list_page, z_page.trace = z_trace;
    offsets_read();
    order_rows(value(T_ZONE));
    ui_source src = { .count = z_count, .row = z_row, .chosen = z_chosen, .name = "timezone" };
    ui_push(&z_page, &src);
}

static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == T_ZONE) {
        timezone_push();
        return;
    }
    if (i ==
        T_AUTOZONE) { /* saved by gate.md's word, honoured by nothing on VampOS: nothing sent */
        notice_toast(NOT_YET);
        return;
    }
    int next = !value(i);
    if (player_set(i == T_AUTOTIME ? "autotime" : "clock24", next)) return;
    want[i] = next;
    list_rows_changed();
    ui_mark_all();
}
void datetime_push(void) {
    for (int i = 0; i < T_ROWS; ++i) want[i] = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "datetime" };
    ui_push(&list_page, &src);
}
