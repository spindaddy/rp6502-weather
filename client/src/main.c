/*
 * RP6502 Weather — graphical ZIP weather dashboard.
 *
 * VGA Mode 1 (40x30) + RIA-W modem HTTP (no TLS):
 *   api.zippopotam.us   ZIP -> city / lat / lon
 *   api.open-meteo.com  current + 5-day forecast
 *   wttr.in             alerts when present
 */

#include <rp6502.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MODEM_DEV "AT:"
#define BODY_MAX 1800
#define CHUNK 128

#define COLS 40
#define ROWS 30
#define CFG 0xFF00
#define VRAM 0x0000
#define KEYB 0xFE00

/* ANSI palette — sky board, not purple/cream defaults */
#define COL_BG 4      /* blue sky */
#define COL_PANEL 0   /* black panels */
#define COL_INK 15    /* bright white */
#define COL_DIM 7     /* white */
#define COL_MUTE 8    /* gray */
#define COL_TITLE 14  /* cyan */
#define COL_TEMP 11   /* yellow */
#define COL_OK 10     /* green */
#define COL_ALERT 9   /* red */
#define COL_ACCENT 3  /* yellow/gold */

#define HID_1 0x1E
#define HID_0 0x27
#define HID_ENTER 0x28
#define HID_ESC 0x29
#define HID_BKSP 0x2A
#define HID_Q 0x14

/* 3 minutes at ~60 Hz VSYNC */
#define REFRESH_FRAMES 10800u

#define BOX_TL ((char)0xDA)
#define BOX_TR ((char)0xBF)
#define BOX_BL ((char)0xC0)
#define BOX_BR ((char)0xD9)
#define BOX_H ((char)0xC4)
#define BOX_V ((char)0xB3)

static int modem_fd = -1;
static int tty_fd = -1;
static char g_zip[12];
static char g_city[32];
static char g_state[4];
static char g_lat[16];
static char g_lon[16];
static char g_path[320];
static char g_dial[80];
static char g_req[320];
static char g_body[BODY_MAX];
static char g_atbuf[160];
static char g_chunk[CHUNK];
static char g_status[40];
static char g_alert[3][40];
static unsigned char g_nalert;
static unsigned char g_quiet_fetch;

static int g_temp, g_feels, g_hum, g_wind, g_code;
static char g_days[5][12];
static int g_wcode[5], g_tmax[5], g_tmin[5], g_pop[5];
static int g_ndays;

/* ---- timing / modem ---- */

static void yield_frames(unsigned n)
{
    while (n) {
        unsigned char v = RIA.vsync;
        while (RIA.vsync == v)
            ;
        --n;
    }
}

static void modem_write_str(const char *s)
{
    write(modem_fd, s, strlen(s));
}

static int modem_wait_for(const char *needle, unsigned frames)
{
    unsigned len = 0;
    g_atbuf[0] = '\0';
    while (frames) {
        int n = read(modem_fd, g_atbuf + len, (int)(sizeof(g_atbuf) - 1 - len));
        if (n > 0) {
            len += (unsigned)n;
            if (len >= sizeof(g_atbuf) - 1)
                len = sizeof(g_atbuf) - 1;
            g_atbuf[len] = '\0';
            if (strstr(g_atbuf, needle) != NULL)
                return 1;
            if (strstr(g_atbuf, "NO CARRIER") || strstr(g_atbuf, "ERROR") ||
                strstr(g_atbuf, "BUSY") || strstr(g_atbuf, "NO ANSWER"))
                return 0;
        }
        yield_frames(1);
        --frames;
    }
    return 0;
}

static int modem_cmd(const char *cmd, const char *expect, unsigned frames)
{
    modem_write_str(cmd);
    modem_write_str("\r");
    return modem_wait_for(expect, frames);
}

static void hangup(void)
{
    modem_write_str("+++");
    yield_frames(60);
    modem_cmd("ATH", "OK", 120);
}

static int dial_host(const char *host)
{
    strcpy(g_dial, "ATD");
    strcat(g_dial, host);
    strcat(g_dial, ":80");
    if (!modem_cmd(g_dial, "CONNECT", 600))
        return 0;
    return 1;
}

static int http_get(const char *host, const char *path, char *out, unsigned out_max)
{
    unsigned out_len = 0;
    unsigned idle = 0;
    int in_body = 0;
    unsigned hdr_match = 0;

    strncpy(g_req, path, sizeof(g_req) - 1);
    g_req[sizeof(g_req) - 1] = '\0';

    if (!dial_host(host))
        return -1;

    modem_write_str("GET ");
    modem_write_str(g_req);
    modem_write_str(" HTTP/1.0\r\nHost: ");
    modem_write_str(host);
    modem_write_str("\r\nUser-Agent: RP6502-Weather/1.0\r\nConnection: close\r\n\r\n");

    out[0] = '\0';
    while (idle < 180) {
        int n = read(modem_fd, g_chunk, sizeof(g_chunk));
        int i;
        if (n <= 0) {
            yield_frames(1);
            ++idle;
            continue;
        }
        idle = 0;
        for (i = 0; i < n; ++i) {
            char c = g_chunk[i];
            if (!in_body) {
                if (c == '\r')
                    continue;
                if (c == '\n') {
                    ++hdr_match;
                    if (hdr_match >= 2)
                        in_body = 1;
                } else {
                    hdr_match = 0;
                }
            } else if (out_len + 1 < out_max) {
                out[out_len++] = c;
                out[out_len] = '\0';
            }
        }
    }
    hangup();
    return (int)out_len;
}

/* ---- tiny JSON ---- */

static const char *find_key(const char *json, const char *key)
{
    const char *p = json;
    unsigned klen = strlen(key);
    while (p && *p) {
        p = strstr(p, key);
        if (!p)
            return NULL;
        if (p == json || p[-1] == '{' || p[-1] == ',' || p[-1] == '[' ||
            p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\r') {
            const char *v = p + klen;
            while (*v == ' ' || *v == '\t')
                ++v;
            if (*v == ':')
                return v + 1;
        }
        p += klen;
    }
    return NULL;
}

static void skip_ws(const char **pp)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        ++p;
    *pp = p;
}

static int json_get_string(const char *json, const char *key, char *out, unsigned out_sz)
{
    const char *p = find_key(json, key);
    unsigned i = 0;
    if (!p || !out_sz)
        return 0;
    skip_ws(&p);
    if (*p != '"')
        return 0;
    ++p;
    while (*p && *p != '"' && i + 1 < out_sz) {
        if (*p == '\\' && p[1])
            ++p;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return i > 0;
}

static int json_get_int(const char *json, const char *key, int *out)
{
    const char *p = find_key(json, key);
    int sign = 1;
    int val = 0;
    int any = 0;
    if (!p)
        return 0;
    skip_ws(&p);
    if (*p == '-') {
        sign = -1;
        ++p;
    }
    while (*p >= '0' && *p <= '9') {
        val = val * 10 + (*p - '0');
        any = 1;
        ++p;
    }
    if (!any)
        return 0;
    *out = sign * val;
    return 1;
}

static int json_get_string_array(const char *json, const char *key, char out[][12], int maxn)
{
    const char *p = find_key(json, key);
    int n = 0;
    if (!p)
        return 0;
    skip_ws(&p);
    if (*p != '[')
        return 0;
    ++p;
    while (*p && n < maxn) {
        skip_ws(&p);
        if (*p == ']')
            break;
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == '"') {
            unsigned i = 0;
            ++p;
            while (*p && *p != '"' && i + 1 < 12)
                out[n][i++] = *p++;
            out[n][i] = '\0';
            if (*p == '"')
                ++p;
            ++n;
        } else {
            break;
        }
    }
    return n;
}

static int json_get_int_array(const char *json, const char *key, int *out, int maxn)
{
    const char *p = find_key(json, key);
    int n = 0;
    if (!p)
        return 0;
    skip_ws(&p);
    if (*p != '[')
        return 0;
    ++p;
    while (*p && n < maxn) {
        int sign = 1;
        int val = 0;
        int any = 0;
        skip_ws(&p);
        if (*p == ']')
            break;
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == '-') {
            sign = -1;
            ++p;
        }
        while (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            any = 1;
            ++p;
        }
        if (*p == '.') {
            ++p;
            while (*p >= '0' && *p <= '9')
                ++p;
        }
        if (!any)
            break;
        out[n++] = sign * val;
        skip_ws(&p);
    }
    return n;
}

static const char *wmo_text(int code)
{
    if (code == 0)
        return "Clear";
    if (code == 1)
        return "Mainly clear";
    if (code == 2)
        return "Partly cloudy";
    if (code == 3)
        return "Overcast";
    if (code == 45 || code == 48)
        return "Fog";
    if (code >= 51 && code <= 57)
        return "Drizzle";
    if (code >= 61 && code <= 67)
        return "Rain";
    if (code >= 71 && code <= 77)
        return "Snow";
    if (code >= 80 && code <= 82)
        return "Showers";
    if (code >= 85 && code <= 86)
        return "Snow showers";
    if (code == 95)
        return "Thunderstorm";
    if (code >= 96 && code <= 99)
        return "Storm + hail";
    return "Mixed";
}

static int valid_zip(const char *z)
{
    unsigned i;
    if (strlen(z) != 5)
        return 0;
    for (i = 0; i < 5; ++i)
        if (z[i] < '0' || z[i] > '9')
            return 0;
    return 1;
}

/* ---- VGA ---- */

static void vram_cell(unsigned x, unsigned y, char ch, unsigned char fg, unsigned char bg)
{
    unsigned addr = VRAM + (unsigned)(y * COLS + x) * 3u;
    RIA.addr0 = addr;
    RIA.step0 = 1;
    RIA.rw0 = (unsigned char)ch;
    RIA.rw0 = fg;
    RIA.rw0 = bg;
}

static void vram_fill(char ch, unsigned char fg, unsigned char bg)
{
    unsigned i;
    RIA.addr0 = VRAM;
    RIA.step0 = 1;
    for (i = 0; i < (unsigned)COLS * ROWS; ++i) {
        RIA.rw0 = (unsigned char)ch;
        RIA.rw0 = fg;
        RIA.rw0 = bg;
    }
}

static void vram_puts(unsigned x, unsigned y, const char *s, unsigned char fg, unsigned char bg)
{
    while (*s && x < COLS) {
        vram_cell(x++, y, *s++, fg, bg);
    }
}

static void vram_clear_row(unsigned y, unsigned char fg, unsigned char bg)
{
    unsigned x;
    for (x = 0; x < COLS; ++x)
        vram_cell(x, y, ' ', fg, bg);
}

static void draw_box(unsigned x, unsigned y, unsigned w, unsigned h,
                     unsigned char fg, unsigned char bg)
{
    unsigned i, j;
    if (w < 2 || h < 2)
        return;
    vram_cell(x, y, BOX_TL, fg, bg);
    vram_cell(x + w - 1, y, BOX_TR, fg, bg);
    vram_cell(x, y + h - 1, BOX_BL, fg, bg);
    vram_cell(x + w - 1, y + h - 1, BOX_BR, fg, bg);
    for (i = 1; i + 1 < w; ++i) {
        vram_cell(x + i, y, BOX_H, fg, bg);
        vram_cell(x + i, y + h - 1, BOX_H, fg, bg);
    }
    for (j = 1; j + 1 < h; ++j) {
        vram_cell(x, y + j, BOX_V, fg, bg);
        vram_cell(x + w - 1, y + j, BOX_V, fg, bg);
        for (i = 1; i + 1 < w; ++i)
            vram_cell(x + i, y + j, ' ', fg, bg);
    }
}

static void gfx_init(void)
{
    xreg_vga_canvas(1);
    xram0_struct_set(CFG, vga_mode1_config_t, x_wrap, 0);
    xram0_struct_set(CFG, vga_mode1_config_t, y_wrap, 0);
    xram0_struct_set(CFG, vga_mode1_config_t, x_pos_px, 0);
    xram0_struct_set(CFG, vga_mode1_config_t, y_pos_px, 0);
    xram0_struct_set(CFG, vga_mode1_config_t, width_chars, COLS);
    xram0_struct_set(CFG, vga_mode1_config_t, height_chars, ROWS);
    xram0_struct_set(CFG, vga_mode1_config_t, xram_data_ptr, VRAM);
    xram0_struct_set(CFG, vga_mode1_config_t, xram_palette_ptr, 0xFFFF);
    xram0_struct_set(CFG, vga_mode1_config_t, xram_font_ptr, 0xFFFF);
    xreg_vga_mode(1, 3, CFG);
    xreg_ria_keyboard(KEYB);
    vram_fill(' ', COL_INK, COL_BG);
}

static void gfx_console(void)
{
    xreg_ria_keyboard(0xFFFF);
    xreg_vga_canvas(0);
}

static int hid_down(unsigned char code)
{
    unsigned char bit = (unsigned char)(1u << (code & 7));
    RIA.addr0 = KEYB + (code >> 3);
    RIA.step0 = 0;
    return (RIA.rw0 & bit) != 0;
}

static void tty_open(void)
{
    if (tty_fd < 0)
        tty_fd = open("TTY:", 0);
}

static int tty_get(void)
{
    char ch;
    int n;
    tty_open();
    if (tty_fd < 0)
        return -1;
    n = read(tty_fd, &ch, 1);
    if (n == 1)
        return (unsigned char)ch;
    return -1;
}

static void tty_drain(void)
{
    char ch;
    unsigned n = 0;
    tty_open();
    if (tty_fd < 0)
        return;
    while (n < 64 && read(tty_fd, &ch, 1) > 0)
        ++n;
}

static void input_cooldown(void)
{
    yield_frames(8);
    tty_drain();
}

static void set_status(const char *s)
{
    unsigned i;
    strncpy(g_status, s, sizeof(g_status) - 1);
    g_status[sizeof(g_status) - 1] = '\0';
    vram_clear_row(29, COL_MUTE, COL_PANEL);
    vram_puts(1, 29, g_status, COL_MUTE, COL_PANEL);
    for (i = (unsigned)strlen(g_status) + 1; i < COLS - 1; ++i)
        vram_cell(i, 29, ' ', COL_MUTE, COL_PANEL);
}

static void set_status_refresh(unsigned frames_left)
{
    unsigned sec = frames_left / 60u;
    unsigned mm = sec / 60u;
    unsigned ss = sec % 60u;
    char buf[40];
    char *p = buf;

    /* "Auto N:SS  Enter=ZIP Esc=quit" */
    strcpy(p, "Auto ");
    p += 5;
    *p++ = (char)('0' + (mm % 10));
    *p++ = ':';
    *p++ = (char)('0' + (ss / 10));
    *p++ = (char)('0' + (ss % 10));
    strcpy(p, "  Enter=ZIP Esc=quit");
    set_status(buf);
}

static void draw_chrome(void)
{
    unsigned x;
    vram_fill(' ', COL_INK, COL_BG);
    for (x = 0; x < COLS; ++x)
        vram_cell(x, 0, ' ', COL_TITLE, COL_PANEL);
    vram_puts(1, 0, "WEATHER", COL_TITLE, COL_PANEL);
    vram_puts(28, 0, "RP6502", COL_MUTE, COL_PANEL);
    set_status("Ready");
}

static void put_int(unsigned x, unsigned y, int v, unsigned char fg, unsigned char bg)
{
    char buf[8];
    unsigned i = 0;
    int neg = 0;
    if (v < 0) {
        neg = 1;
        v = -v;
    }
    if (v == 0) {
        buf[i++] = '0';
    } else {
        char rev[8];
        unsigned n = 0;
        while (v > 0 && n < 7) {
            rev[n++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (n)
            buf[i++] = rev[--n];
    }
    buf[i] = '\0';
    if (neg) {
        vram_cell(x, y, '-', fg, bg);
        vram_puts(x + 1, y, buf, fg, bg);
    } else {
        vram_puts(x, y, buf, fg, bg);
    }
}

/* ---- screens ---- */

static void draw_zip_prompt(void)
{
    draw_chrome();
    draw_box(4, 6, 32, 9, COL_TITLE, COL_PANEL);
    vram_puts(8, 8, "Enter US ZIP code", COL_INK, COL_PANEL);
    vram_puts(12, 10, "[     ]", COL_TEMP, COL_PANEL);
    vram_puts(7, 12, "digits  Enter=go  Esc=quit", COL_MUTE, COL_PANEL);
    set_status("Type ZIP on keyboard");
}

static void draw_zip_digits(void)
{
    unsigned i;
    for (i = 0; i < 5; ++i) {
        char ch = (i < strlen(g_zip)) ? g_zip[i] : '_';
        vram_cell(13 + i, 10, ch, COL_TEMP, COL_PANEL);
    }
}

static int read_zip_ui(void)
{
    unsigned char prev[12];
    unsigned i;
    unsigned char codes[12];

    g_zip[0] = '\0';
    draw_zip_prompt();
    draw_zip_digits();

    for (i = 0; i < 10; ++i)
        codes[i] = (unsigned char)(HID_1 + i);
    /* HID: 1..9,0  — remap last to 0 key */
    codes[9] = HID_0;
    codes[10] = HID_BKSP;
    codes[11] = HID_ENTER;

    for (i = 0; i < 12; ++i)
        prev[i] = (unsigned char)hid_down(codes[i]);

    for (;;) {
        int ch = tty_get();
        unsigned char esc = (unsigned char)hid_down(HID_ESC);
        unsigned char q = (unsigned char)hid_down(HID_Q);

        if (ch == 27 || esc || q)
            return 0;

        if (ch >= '0' && ch <= '9' && strlen(g_zip) < 5) {
            unsigned n = strlen(g_zip);
            g_zip[n] = (char)ch;
            g_zip[n + 1] = '\0';
            draw_zip_digits();
            input_cooldown();
        } else if ((ch == 8 || ch == 127) && g_zip[0]) {
            g_zip[strlen(g_zip) - 1] = '\0';
            draw_zip_digits();
            input_cooldown();
        } else if ((ch == '\r' || ch == '\n') && valid_zip(g_zip)) {
            input_cooldown();
            return 1;
        }

        for (i = 0; i < 10; ++i) {
            unsigned char now = (unsigned char)hid_down(codes[i]);
            if (now && !prev[i] && strlen(g_zip) < 5) {
                unsigned n = strlen(g_zip);
                char digit = (i < 9) ? (char)('1' + i) : '0';
                g_zip[n] = digit;
                g_zip[n + 1] = '\0';
                draw_zip_digits();
                input_cooldown();
            }
            prev[i] = now;
        }
        {
            unsigned char bk = (unsigned char)hid_down(HID_BKSP);
            unsigned char en = (unsigned char)hid_down(HID_ENTER);
            if (bk && !prev[10] && g_zip[0]) {
                g_zip[strlen(g_zip) - 1] = '\0';
                draw_zip_digits();
                input_cooldown();
            }
            if (en && !prev[11] && valid_zip(g_zip)) {
                input_cooldown();
                return 1;
            }
            prev[10] = bk;
            prev[11] = en;
        }
        yield_frames(1);
    }
}

static void draw_loading(const char *msg)
{
    if (g_quiet_fetch) {
        set_status(msg);
        return;
    }
    draw_box(4, 8, 32, 5, COL_ACCENT, COL_PANEL);
    vram_puts(8, 10, msg, COL_INK, COL_PANEL);
    set_status(msg);
}

static void draw_error(const char *msg)
{
    draw_box(3, 10, 34, 5, COL_ALERT, COL_PANEL);
    vram_puts(5, 12, msg, COL_ALERT, COL_PANEL);
    set_status("Enter=again  Esc=quit");
}

static void draw_dashboard(void)
{
    unsigned i;
    char loc[40];

    draw_chrome();
    strcpy(loc, g_city);
    strcat(loc, ", ");
    strcat(loc, g_state);
    strcat(loc, "  ");
    strcat(loc, g_zip);
    vram_puts(1, 1, loc, COL_INK, COL_BG);

    /* current */
    draw_box(1, 3, 38, 8, COL_TITLE, COL_PANEL);
    vram_puts(3, 4, "NOW", COL_TITLE, COL_PANEL);
    vram_puts(3, 6, wmo_text(g_code), COL_INK, COL_PANEL);
    put_int(22, 5, g_temp, COL_TEMP, COL_PANEL);
    vram_puts(22 + (g_temp < 0 ? 3u : 2u), 5, "F", COL_TEMP, COL_PANEL);
    vram_puts(3, 8, "Feel like", COL_MUTE, COL_PANEL);
    put_int(13, 8, g_feels, COL_DIM, COL_PANEL);
    vram_puts(13 + (g_feels < 0 ? 3u : (g_feels >= 100 ? 3u : 2u)), 8, "F", COL_DIM,
              COL_PANEL);
    vram_puts(20, 8, "Hum%", COL_MUTE, COL_PANEL);
    put_int(25, 8, g_hum, COL_DIM, COL_PANEL);
    vram_puts(29, 8, "Wind", COL_MUTE, COL_PANEL);
    put_int(34, 8, g_wind, COL_DIM, COL_PANEL);

    /* forecast */
    vram_puts(1, 12, "5-DAY FORECAST", COL_TITLE, COL_BG);
    for (i = 0; i < (unsigned)g_ndays && i < 5; ++i) {
        unsigned y = 13 + i;
        vram_clear_row(y, COL_INK, COL_BG);
        vram_puts(1, y, g_days[i] + 5, COL_MUTE, COL_BG); /* MM-DD from YYYY-MM-DD */
        vram_puts(8, y, wmo_text(g_wcode[i]), COL_INK, COL_BG);
        put_int(24, y, g_tmax[i], COL_TEMP, COL_BG);
        vram_puts(27, y, "/", COL_MUTE, COL_BG);
        put_int(28, y, g_tmin[i], COL_DIM, COL_BG);
        put_int(33, y, g_pop[i], COL_TITLE, COL_BG);
        vram_puts(36, y, "%", COL_MUTE, COL_BG);
    }

    /* alerts */
    vram_puts(1, 19, "ALERTS", COL_ALERT, COL_BG);
    if (g_nalert == 0) {
        vram_puts(1, 20, "No active alerts", COL_OK, COL_BG);
    } else {
        for (i = 0; i < g_nalert && i < 3; ++i)
            vram_puts(1, 20 + i, g_alert[i], COL_ALERT, COL_BG);
    }
    set_status_refresh(REFRESH_FRAMES);
}

/*
 * Dashboard wait loop.
 * Returns: 0 = quit, 1 = new ZIP, 2 = auto-refresh due.
 */
static int wait_dashboard(void)
{
    unsigned frames = 0;
    unsigned char prev_e = (unsigned char)hid_down(HID_ENTER);
    unsigned char prev_q = (unsigned char)hid_down(HID_ESC);

    set_status_refresh(REFRESH_FRAMES);
    for (;;) {
        int ch = tty_get();
        unsigned char e = (unsigned char)hid_down(HID_ENTER);
        unsigned char q = (unsigned char)hid_down(HID_ESC);
        unsigned char qq = (unsigned char)hid_down(HID_Q);

        if (ch == 27 || ch == 'q' || ch == 'Q' || (q && !prev_q) || qq)
            return 0;
        if (ch == '\r' || ch == '\n' || (e && !prev_e)) {
            input_cooldown();
            return 1;
        }
        prev_e = e;
        prev_q = q;

        yield_frames(1);
        ++frames;
        if (frames >= REFRESH_FRAMES)
            return 2;
        if ((frames % 60u) == 0u)
            set_status_refresh(REFRESH_FRAMES - frames);
    }
}

static int wait_continue(void)
{
    unsigned char prev_e = (unsigned char)hid_down(HID_ENTER);
    unsigned char prev_q = (unsigned char)hid_down(HID_ESC);
    for (;;) {
        int ch = tty_get();
        unsigned char e = (unsigned char)hid_down(HID_ENTER);
        unsigned char q = (unsigned char)hid_down(HID_ESC);
        unsigned char qq = (unsigned char)hid_down(HID_Q);
        if (ch == 27 || ch == 'q' || ch == 'Q' || (q && !prev_q) || qq)
            return 0;
        if (ch == '\r' || ch == '\n' || (e && !prev_e)) {
            input_cooldown();
            return 1;
        }
        prev_e = e;
        prev_q = q;
        yield_frames(1);
    }
}

/* ---- weather fetch ---- */

static int open_modem(void)
{
    modem_fd = open(MODEM_DEV, O_RDWR);
    if (modem_fd < 0)
        return 0;
    if (!modem_cmd("AT\\N0", "OK", 120))
        return 0;
    return 1;
}

static int lookup_zip(void)
{
    int n;
    strcpy(g_path, "/us/");
    strcat(g_path, g_zip);
    draw_loading("Looking up ZIP...");
    n = http_get("api.zippopotam.us", g_path, g_body, sizeof(g_body));
    if (n <= 0)
        return 0;
    if (!json_get_string(g_body, "\"place name\"", g_city, sizeof(g_city)) ||
        !json_get_string(g_body, "\"state abbreviation\"", g_state, sizeof(g_state)) ||
        !json_get_string(g_body, "\"latitude\"", g_lat, sizeof(g_lat)) ||
        !json_get_string(g_body, "\"longitude\"", g_lon, sizeof(g_lon)))
        return 0;
    return 1;
}

static int fetch_forecast(void)
{
    int n;
    const char *cur;
    const char *daily;

    strcpy(g_path, "/v1/forecast?latitude=");
    strcat(g_path, g_lat);
    strcat(g_path, "&longitude=");
    strcat(g_path, g_lon);
    strcat(g_path,
           "&current=temperature_2m,relative_humidity_2m,weather_code,"
           "wind_speed_10m,apparent_temperature"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
           "precipitation_probability_max"
           "&temperature_unit=fahrenheit&wind_speed_unit=mph"
           "&timezone=auto&forecast_days=5");

    draw_loading("Fetching forecast...");
    n = http_get("api.open-meteo.com", g_path, g_body, sizeof(g_body));
    if (n <= 0)
        return 0;

    cur = strstr(g_body, "\"current\":");
    if (!cur)
        return 0;
    g_temp = g_feels = g_hum = g_wind = g_code = 0;
    json_get_int(cur, "\"temperature_2m\"", &g_temp);
    json_get_int(cur, "\"apparent_temperature\"", &g_feels);
    json_get_int(cur, "\"relative_humidity_2m\"", &g_hum);
    json_get_int(cur, "\"wind_speed_10m\"", &g_wind);
    json_get_int(cur, "\"weather_code\"", &g_code);

    daily = strstr(g_body, "\"daily\":");
    if (!daily)
        return 0;
    g_ndays = json_get_string_array(daily, "\"time\"", g_days, 5);
    json_get_int_array(daily, "\"weather_code\"", g_wcode, 5);
    json_get_int_array(daily, "\"temperature_2m_max\"", g_tmax, 5);
    json_get_int_array(daily, "\"temperature_2m_min\"", g_tmin, 5);
    json_get_int_array(daily, "\"precipitation_probability_max\"", g_pop, 5);
    return 1;
}

static void fetch_alerts(void)
{
    static char win[96];
    unsigned idle = 0;
    unsigned win_len = 0;
    int in_body = 0;
    unsigned hdr_match = 0;
    int in_alerts = 0;

    g_nalert = 0;
    strcpy(g_path, "/");
    strcat(g_path, g_zip);
    strcat(g_path, "?format=j1");

    draw_loading("Checking alerts...");
    if (!dial_host("wttr.in"))
        return;

    modem_write_str("GET ");
    modem_write_str(g_path);
    modem_write_str(" HTTP/1.0\r\nHost: wttr.in\r\nUser-Agent: RP6502-Weather/1.0\r\n"
                    "Connection: close\r\n\r\n");

    win[0] = '\0';
    while (idle < 180) {
        int n = read(modem_fd, g_chunk, sizeof(g_chunk));
        int i;
        if (n <= 0) {
            yield_frames(1);
            ++idle;
            continue;
        }
        idle = 0;
        for (i = 0; i < n; ++i) {
            char c = g_chunk[i];
            if (!in_body) {
                if (c == '\r')
                    continue;
                if (c == '\n') {
                    ++hdr_match;
                    if (hdr_match >= 2)
                        in_body = 1;
                } else {
                    hdr_match = 0;
                }
                continue;
            }
            if (win_len + 1 >= sizeof(win)) {
                memmove(win, win + 1, sizeof(win) - 2);
                win_len = sizeof(win) - 2;
                win[win_len] = '\0';
            }
            win[win_len++] = c;
            win[win_len] = '\0';

            if (!in_alerts && strstr(win, "\"alerts\"") != NULL)
                in_alerts = 1;
            if (in_alerts && g_nalert < 3) {
                char *ev = strstr(win, "\"event\":");
                char *hl = strstr(win, "\"headline\":");
                char *key = ev ? ev : hl;
                if (ev && hl && hl < ev)
                    key = hl;
                if (key) {
                    char *q1 = strchr(key, ':');
                    char *q2;
                    if (q1) {
                        ++q1;
                        while (*q1 == ' ')
                            ++q1;
                        if (*q1 == '"') {
                            unsigned len;
                            ++q1;
                            q2 = strchr(q1, '"');
                            if (q2 && q2 > q1) {
                                len = (unsigned)(q2 - q1);
                                if (len > 38)
                                    len = 38;
                                memcpy(g_alert[g_nalert], q1, len);
                                g_alert[g_nalert][len] = '\0';
                                ++g_nalert;
                                memmove(key, q2 + 1, strlen(q2 + 1) + 1);
                                win_len = strlen(win);
                            }
                        }
                    }
                }
            }
        }
    }
    hangup();
}

void main(void)
{
    gfx_init();
    tty_open();
    tty_drain();

    if (!open_modem()) {
        draw_chrome();
        draw_error("No modem / Wi-Fi");
        wait_continue();
        gfx_console();
        return;
    }

    for (;;) {
        if (!read_zip_ui())
            break;

        if (!lookup_zip()) {
            draw_chrome();
            draw_error("ZIP lookup failed");
            if (!wait_continue())
                break;
            continue;
        }

        /* Initial fetch for this ZIP (full UI). */
        g_quiet_fetch = 0;
        if (!fetch_forecast()) {
            draw_chrome();
            draw_error("Forecast failed");
            if (!wait_continue())
                break;
            continue;
        }
        fetch_alerts();
        draw_dashboard();

        /* Stay on dashboard: wait, or quiet auto-refresh every 5 min. */
        for (;;) {
            int w = wait_dashboard();
            if (w == 0)
                goto done;
            if (w == 1)
                break; /* new ZIP */

            g_quiet_fetch = 1;
            set_status("Refreshing...");
            if (!fetch_forecast()) {
                g_quiet_fetch = 0;
                set_status("Refresh failed — retry in 5m");
                yield_frames(120);
                continue;
            }
            fetch_alerts();
            g_quiet_fetch = 0;
            draw_dashboard();
        }
    }

done:
    if (modem_fd >= 0)
        close(modem_fd);
    gfx_console();
}
