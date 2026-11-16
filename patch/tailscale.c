/* Tailscale (docs/tailscale.md): System Settings > Tailscale turns on tailscaled, which a card app
 * reaches its owner's tailnet through. The kernel has no TUN driver, so tailscaled runs in
 * userspace-networking mode: nothing changes the Q2's own routes or DNS, and a card app sends a
 * tailnet connection through tailscaled's SOCKS5 proxy, 127.0.0.1:TS_SOCKS, which it learns from
 * TS_STATE. The binary, about 18 MB, is on the card (TS_BIN, run in place, never copied into RAM);
 * its state, the node key among it, is in /mnt/data (TS_DIR), so a lent card carries no key.
 *
 * Every UI pass (ringnav_sleep), paced to TS_POLL_MS, while the switch is on, it:
 * - starts tailscaled (at boot, when the switch goes on, after USB storage gave the card back, and
 *   again TS_RESTART_MS after it died) and stops it when the switch goes off;
 * - asks its LocalAPI (the Unix socket TS_SOCK, HTTP/1.0, one request at a time and never waited
 *   for: each pass reads what has come) for its status, every TS_STATUS_MS, every TS_SEEN_MS while
 *   this page or its sign-in code is up;
 * - writes TS_STATE for card apps when what it says changes;
 * - signs in: Start with the Q2's prefs, then an interactive login, whose URL it shows as a QR code
 *   on the card apps' QR page (addon.c addon_qr_show); "Connected to Tailscale" once it runs.
 * Smart Wi-Fi (smart_wifi.c net_page_open) keeps the radio on while this page or the QR page is
 * up; tailscaled running does not, so with nothing else using the network the radio goes off and
 * tailscaled waits for the next link. */
#include "navigation.h"
#include "qrcodegen/qrcodegen.h"

#define TS_POLL_MS 250       /* a request's reply read this often */
#define TS_STATUS_MS 10000   /* the status asked this often while nothing shows it */
#define TS_SEEN_MS 1000      /* ... and this often while this page or the sign-in code is up */
#define TS_RESTART_MS 30000  /* a tailscaled that died is started again at most this often */
#define TS_WAIT_MS 5000      /* a LocalAPI request's deadline */
#define TS_AWAY_MS 2000      /* USB storage waits at most this long for tailscaled to let the card go */
#define TS_REPLY_MAX 16384   /* a status without peers is about 2 KB */
#define TS_QR_VERSION 7      /* 45 modules: addon.c's QR_PX plate at 4 px a module, its QR_HEX rows */
#define TS_BIN "/mnt/mmc/.tailscale/tailscaled"
#define TS_DIR "/mnt/data/tailscale"
#define TS_SOCK "/tmp/tailscaled.sock"
#define TS_PID "/tmp/tailscaled.pid"
#define TS_STATE "/tmp/q2-tailscale.state"
#define TS_QR "/tmp/q2-tailscale.qr" /* the sign-in code, the QR page's file (addon.c qr_refresh) */
#define TS_SOCKS "1055"
#define TS_HTTP "1056"
#define TS_HOST "shanling-q2" /* the name the Q2 asks for; the tailnet may add a number */

/* What tailscaled says, as the page and TS_STATE name it */
enum { S_OFF, S_MISSING, S_STARTING, S_LOGIN, S_APPROVE, S_STOPPED, S_RUNNING };
static const char *const ts_states[] = { "off",   "missing", "starting", "needs-login",
                                         "needs-approval", "stopped", "running" };
/* A queued LocalAPI request */
enum { R_NONE, R_STATUS, R_START, R_LOGIN, R_LOGOUT };

static struct {
    int checked, on;
    int state;
    char name[64];  /* the Q2's tailnet name (Self.DNSName's first label) */
    char url[160];  /* the sign-in URL while one is pending */
    unsigned at, started_at, asked_at, written;
    int away;       /* USB storage has the card: not started until it is back */
    /* the request in flight: its socket, kind, deadline and reply so far */
    int fd, kind;
    unsigned deadline, n;
    char *reply;
    int queue[3];   /* requests to send after it, in order */
    int pairing;    /* Sign In pressed: the code shown when it comes, a toast when it runs */
    int confirm;    /* the page asks "Sign out of Tailscale?" */
    void *page, *qr;
    unsigned show_timer, shown; /* shown: the page's last drawing, hashed */
} ts __attribute__((section(".scratch")));

int tailscale_enabled(void) {
    if (!ts.checked) ts.checked = 1, ts.on = config_value("Q2POD", "TAILSCALE", 2, 0);
    return ts.on;
}

/* ---- the daemon ---- */

static int ts_pid(void) {
    char raw[24], proc[24];
    if (!state_read(TS_PID, raw, sizeof raw)) return 0;
    int pid = atoi(raw + 1);
    snprintf(proc, sizeof proc, "/proc/%d", pid);
    return pid > 1 && !access(proc, 0) ? pid : 0;
}

/* The state dir in /mnt/data; the sockets and the pid file in /tmp. GOMEMLIMIT keeps Go's heap
 * from growing far past what it uses on a 128 MB device without swap. Its output is dropped: it
 * logs the sign-in URL. */
static void ts_start(void) {
    ts.started_at = time_now_ms() | 1;
    if (ts_pid() || access(TS_BIN, 0)) return;
    system("( GOMEMLIMIT=40MiB " TS_BIN " --tun=userspace-networking --statedir=" TS_DIR
           " --socket=" TS_SOCK " --socks5-server=127.0.0.1:" TS_SOCKS
           " --outbound-http-proxy-listen=127.0.0.1:" TS_HTTP
           " --port=0 --no-logs-no-support >/dev/null 2>&1 & echo $! >" TS_PID " )");
}

static void ts_drop(void) {
    if (ts.fd > 0) close(ts.fd);
    free(ts.reply);
    ts.fd = ts.kind = 0, ts.reply = 0, ts.n = 0;
}

static void ts_stop(void) {
    int pid = ts_pid();
    char cmd[32];
    if (pid) snprintf(cmd, sizeof cmd, "kill %d", pid), system(cmd);
    ts_drop();
    memset(ts.queue, 0, sizeof ts.queue);
    unlink(TS_PID);
    unlink(TS_QR);
    ts.started_at = ts.pairing = 0;
    ts.url[0] = 0;
}

/* ringnav_usbmode, before stock unmounts the card: tailscaled runs from it, so it ends first (up to
 * TS_AWAY_MS); the poll starts it again once USB storage has given the card back. */
void tailscale_card_away(void) {
    int pid = ts_pid();
    if (!pid) return;
    ts_stop();
    ts.away = 1;
    char proc[24];
    snprintf(proc, sizeof proc, "/proc/%d", pid);
    for (unsigned start = time_now_ms(); !access(proc, 0) && time_now_ms() - start < TS_AWAY_MS;)
        sleep_ms(50);
}

/* ---- LocalAPI ---- */

/* The JSON string after "key": in raw, unescaped as far as a name or URL needs, else "" */
static void json_str(const char *raw, const char *key, char *out, unsigned n) {
    char want[40];
    snprintf(want, sizeof want, "\"%s\":", key);
    const char *s = raw ? strstr(raw, want) : 0;
    unsigned k = 0;
    if (s) {
        for (s += strlen(want); *s == ' ' || *s == '\t' || *s == '\n' || *s == '\r';) ++s;
        if (*s++ == '"')
            for (; *s && *s != '"' && k + 1 < n; ++s) out[k++] = *s == '\\' && s[1] ? *++s : *s;
    }
    out[k] = 0;
}

static void ts_request(int kind) {
    static const char *const heads[] = {
        0, "GET /localapi/v0/status?peers=false", "POST /localapi/v0/start",
        "POST /localapi/v0/login-interactive", "POST /localapi/v0/logout"
    };
    /* `tailscale up --accept-dns=false --hostname=...`: no OS DNS for a netstack node */
    static const char start[] = "{\"UpdatePrefs\":{\"ControlURL\":\"https://controlplane.tailscale.com\","
                                "\"WantRunning\":true,\"CorpDNS\":false,\"Hostname\":\"" TS_HOST "\"}}";
    struct unix_addr to = { 1, TS_SOCK };
    char req[384];
    const char *body = kind == R_START ? start : "";
    int len = snprintf(req, sizeof req,
                       "%s HTTP/1.0\r\nHost: local-tailscaled.sock\r\nContent-Type: application/json\r\n"
                       "Content-Length: %u\r\n\r\n%s",
                       heads[kind], (unsigned)strlen(body), body);
    int fd = socket(1, 2, 0); /* AF_UNIX, SOCK_STREAM (MIPS numbering) */
    if (fd < 0) return;
    /* F_SETFL, O_NONBLOCK (MIPS); the request is far under the socket's buffer, so one send */
    if (fcntl(fd, 4, 0x80) || connect(fd, &to, sizeof to) || send(fd, req, (unsigned)len, 0x4000) != len ||
        !(ts.reply = calloc(TS_REPLY_MAX + 1, 1))) {
        close(fd);
        return;
    }
    ts.fd = fd, ts.kind = kind, ts.n = 0;
    ts.deadline = time_now_ms() + TS_WAIT_MS;
}

/* The page's drawing changes: rebuilt from a timer, as a row's click may not rebuild its own list */
static int ts_page_show(const void *unused);
static void ts_changed(void) {
    if (ts.page && !ts.show_timer) ts.show_timer = timer_add(ts_page_show, 0, 0);
}

static void ts_write_state(void) {
    char b[256];
    unsigned n = (unsigned)snprintf(b, sizeof b, "state=%s\nname=%s\n", ts_states[ts.state], ts.name);
    if (ts.state == S_RUNNING) /* a proxy only while it reaches the tailnet */
        n += (unsigned)snprintf(b + n, sizeof b - n,
                                "proxy=socks5://127.0.0.1:" TS_SOCKS "\nhttpproxy=http://127.0.0.1:" TS_HTTP "\n");
    unsigned h = hash_bytes(FNV_SEED, (const unsigned char *)b, n);
    if (h == ts.written && !access(TS_STATE, 0)) return;
    if (blob_io(TS_STATE, TS_STATE ".tmp", b, n, 1)) ts.written = h;
}

/* The sign-in URL as the QR page's file: the code's rows in hex, the leftmost module the high bit */
static void ts_qr_write(void) {
    uint8_t code[qrcodegen_BUFFER_LEN_FOR_VERSION(TS_QR_VERSION)];
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(TS_QR_VERSION)];
    unsigned len = (unsigned)strlen(ts.url);
    if (len > sizeof tmp) return;
    memcpy(tmp, ts.url, len);
    if (!qrcodegen_encodeBinary(tmp, len, code, qrcodegen_Ecc_LOW, 1, TS_QR_VERSION, qrcodegen_Mask_AUTO, 1))
        return;
    int size = qrcodegen_getSize(code), digits = (size + 3) / 4;
    char *b = calloc(1, 400 + (unsigned)(size * digits));
    if (!b) return;
    const char *shown = strstr(ts.url, "://") ? strstr(ts.url, "://") + 3 : ts.url;
    unsigned n = (unsigned)snprintf(b, 400, "addr=%s\nnote=Then approve the Q2\nqrsize=%d\nqr=", shown, size);
    for (int y = 0; y < size; ++y)
        for (int d = 0; d < digits; ++d) {
            int v = 0;
            for (int k = 0; k < 4; ++k) v = v << 1 | (d * 4 + k < size && qrcodegen_getModule(code, d * 4 + k, y));
            b[n++] = "0123456789abcdef"[v];
        }
    b[n++] = '\n';
    blob_io(TS_QR, TS_QR ".tmp", b, n, 1);
    free(b);
}

static int ts_toast(const void *unused) {
    toast("Connected to Tailscale");
    return 0;
}

/* A status reply: the state, the name, the sign-in URL */
static void ts_status(const char *body) {
    char backend[24], dns[96], url[sizeof ts.url];
    json_str(body, "BackendState", backend, sizeof backend);
    json_str(body, "AuthURL", url, sizeof url);
    json_str(body, "DNSName", dns, sizeof dns); /* Self's comes before any other */
    int was = ts.state;
    ts.state = !strcmp(backend, "Running")             ? S_RUNNING
               : !strcmp(backend, "NeedsLogin")        ? S_LOGIN
               : !strcmp(backend, "NeedsMachineAuth")  ? S_APPROVE
               : !strcmp(backend, "Stopped")           ? S_STOPPED
                                                       : S_STARTING;
    char *dot = strstr(dns, ".");
    if (dot) *dot = 0;
    tk_snprintf(ts.name, sizeof ts.name, "%s", ts.state == S_RUNNING ? dns : "");
    if (strcmp(url, ts.url)) {
        tk_snprintf(ts.url, sizeof ts.url, "%s", url);
        if (url[0]) ts_qr_write();
    }
    if (ts.pairing && url[0] && !ts.qr && ts.page) ts.qr = addon_qr_show(TS_QR, "Tailscale");
    if (ts.state == S_RUNNING && ts.pairing) {
        ts.pairing = 0;
        if (ts.qr && addon_qr_page() == ts.qr) window_close(ts.qr);
        ts.qr = 0;
        timer_add(ts_toast, 0, 0);
    }
    if (!url[0]) unlink(TS_QR);
    if (ts.state != was) ts_changed();
}

/* The request in flight: its reply read as far as it has come; at its end, acted on */
static void ts_read(unsigned now) {
    int k;
    while ((k = recv(ts.fd, ts.reply + ts.n, TS_REPLY_MAX - ts.n, 0)) > 0 && (ts.n += (unsigned)k) < TS_REPLY_MAX)
        ;
    int eof = !k || ts.n >= TS_REPLY_MAX;
    if (!eof && k < 0 && *__errno_location() != 11 && *__errno_location() != 4) eof = 1; /* not EAGAIN, EINTR */
    if (!eof && now - ts.deadline > 0x80000000u) return; /* not yet, nor past its deadline */
    int ok = ts.n > 12 && !strncmp(ts.reply, "HTTP/1.", 7) && ts.reply[9] == '2';
    const char *body = ok ? strstr(ts.reply, "\r\n\r\n") : 0;
    if (ts.kind == R_STATUS && body) ts_status(body);
    if (!ok && ts.kind != R_STATUS) /* the rest of a sign-in or out is moot */
        memset(ts.queue, 0, sizeof ts.queue), ts.pairing = 0, toast("Tailscale didn't answer");
    ts_drop();
}

/* Every UI pass (ringnav_sleep). */
void tailscale_poll(void) {
    unsigned now = time_now_ms();
    if (ts.at && now - ts.at < TS_POLL_MS) return;
    ts.at = now | !now;
    if (ts.qr && addon_qr_page() != ts.qr) ts.qr = 0; /* closed with Return */
    if (!tailscale_enabled()) return;
    if (navigator_window_is_exist("usbmode_page")) return; /* the card is the computer's */
    if (ts.away) ts.away = 0, ts.started_at = 0;
    int was = ts.state;
    if (access(TS_BIN, 0)) {
        ts.state = S_MISSING;
    } else if (!ts_pid()) {
        if (!ts.started_at || now - ts.started_at >= TS_RESTART_MS) ts_start();
        if (ts.state != S_STARTING) ts.state = S_STARTING, ts.name[0] = 0;
    } else if (ts.fd) {
        ts_read(now);
    } else if (ts.queue[0]) {
        int kind = ts.queue[0];
        memmove(ts.queue, ts.queue + 1, sizeof ts.queue - sizeof *ts.queue);
        ts.queue[2] = 0;
        ts_request(kind);
    } else if (!ts.asked_at || now - ts.asked_at >= (ts.page || ts.qr ? TS_SEEN_MS : TS_STATUS_MS)) {
        ts.asked_at = now | 1;
        ts_request(R_STATUS);
    }
    if (ts.state != was) ts_changed();
    ts_write_state();
}

/* ---- System Settings > Tailscale ---- */

static void ts_ask(int a, int b) {
    ts.queue[0] = a, ts.queue[1] = b, ts.queue[2] = 0;
    ts.asked_at = 0; /* the status again right after */
}

static int ts_click(void *ctx, void *event) {
    int i = (int)(long)ctx;
    if (ts.confirm) { /* the Dialog: 0 Cancel, 1 Sign Out */
        if (i == 1) ts_ask(R_LOGOUT, 0), ts.pairing = 0;
        ts.confirm = 0;
    } else if (i == 0) {
        ts.on = !tailscale_enabled();
        write_int_config(ts.on, "Q2POD", "TAILSCALE");
        if (ts.on)
            ts.state = S_STARTING, ts_start();
        else
            ts_stop(), ts.state = S_OFF, ts.name[0] = 0, ts_write_state();
    } else if (i == 3 && ts.state == S_LOGIN) {
        ts.pairing = 1;
        if (ts.url[0]) /* a code from before is still good */
            ts.qr = addon_qr_show(TS_QR, "Tailscale");
        else
            ts_ask(R_START, R_LOGIN);
    } else if (i == 3 && ts.state == S_STOPPED) {
        ts_ask(R_START, 0);
    } else if (i == 3) {
        ts.confirm = 1;
    }
    ts.shown = 0;
    ts_changed();
    return 0;
}

static const char *ts_says(char *b, unsigned n) {
    switch (ts.state) {
    case S_OFF: return "Off";
    case S_MISSING: return "Not on the card";
    case S_LOGIN: return ts.pairing ? "Waiting for sign-in" : "Needs sign-in";
    case S_APPROVE: return "Waiting for approval";
    case S_STOPPED: return "Disconnected";
    case S_RUNNING: return snprintf(b, n, "Connected as %s", ts.name[0] ? ts.name : TS_HOST), b;
    default: return "Connecting";
    }
}

/* The switch, its caption, the status, then Sign In, Connect or Sign Out as the status allows */
static int ts_page_show(const void *unused) {
    ts.show_timer = 0;
    if (!ts.page) return 0;
    if (ts.confirm) {
        void *view = page_list(ts.page, ts.page, 0, "Sign out of Tailscale?", 2, 48);
        page_row_detail(view, 0, "Cancel", 0, ts_click);
        page_row_detail(view, 1, "Sign Out", 0, ts_click);
        ringnav_select(view, 0, 2);
        return 0;
    }
    char says[96];
    const char *status = ts_says(says, sizeof says),
               *act = !tailscale_enabled() ? 0
                      : ts.state == S_LOGIN ? "Sign In"
                      : ts.state == S_STOPPED ? "Connect"
                      : ts.state == S_RUNNING || ts.state == S_APPROVE ? "Sign Out"
                                                                       : 0;
    int n = 3 + (act != 0);
    void *view = page_list(ts.page, ts.page, 0, "Tailscale", n, 48);
    list_toggle(widget_get_child(page_row_detail(view, 0, "", 0, ts_click), 0), "Tailscale", tailscale_enabled());
    int rh = page_h(48);
    void *hint = list_item_create(view, 0, rh, 375, rh);
    widget_use_style(hint, "s_listitem_black");
    widget_set_enable(hint, 0);
    void *l = label(hint, theme()->page_x, 0, 375 - 2 * theme()->page_x, rh, "s_scrlabel_white20l", 18,
                    0xff000000u | scheme()->muted);
    widget_set_text_utf8(l, "Reach your tailnet's servers from card apps");
    widget_set_enable(page_row_detail(view, 2, status, 0, 0), 0);
    if (act) page_row_detail(view, 3, act, 0, ts_click);
    ringnav_select(view, act ? 3 : 0, n);
    return 0;
}

static int ts_page_closed(void *ctx, void *event) {
    stop_timer(&ts.show_timer);
    ts.page = 0;
    ts.confirm = 0;
    return 0;
}

/* Return on the Sign Out Dialog is its Cancel */
static int ts_page_keyup(void *ctx, void *event) {
    if (!ts.confirm || I(event, EVENT_KEY) != KEY_RETURN) return page_keyup(ctx, event);
    ts.confirm = 0;
    ts_changed();
    return STOP;
}

/* System Settings' Tailscale row (navigation.c ringnav_systemset) */
int tailscale_open(void *ctx, void *event) {
    if (ts.page || !(ts.page = page_open("tailscale_page", ts_page_closed, ts_page_keyup))) return 0;
    ts.asked_at = 0; /* the status at the next pass */
    ts_page_show(0);
    return 0;
}
