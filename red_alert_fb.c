/*
 * red_alert_fb.c — Red Alert framebuffer display
 *
 * Renders directly to /dev/fb0. No X11, no Wayland, no browser.
 * Connects to the Node server via WebSocket (ws://localhost:3000).
 *
 * Build:
 *   gcc -O2 -o red_alert_fb red_alert_fb.c \
 *       $(pkg-config --cflags --libs freetype2) \
 *       -lm -lpthread
 *
 * Requires: libfreetype6-dev
 *   sudo apt-get install -y libfreetype6-dev
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <linux/fb.h>

#include <ft2build.h>
#include FT_FREETYPE_H

/* ─── Config ──────────────────────────────────────────────────────────────── */
#define FB_DEVICE        "/dev/fb0"
#define WS_HOST          "127.0.0.1"
#define WS_PORT          3000
#define WS_PATH          "/"
#define RECONNECT_SEC    3
#define CLOCK_INTERVAL_MS 500

/* Font paths — Raspberry Pi OS ships DejaVu by default */
#define FONT_REGULAR  "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define FONT_BOLD     "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"

/* ─── Colours (ARGB packed as 32-bit, written as BGRA to framebuffer) ──────── */
#define COL_BG          0x0A0A0A
#define COL_RED         0xE8000E
#define COL_ORANGE      0xFF6A00
#define COL_YELLOW      0xFFE033
#define COL_TEXT        0xF0F0F0
#define COL_DIM         0x666666
#define COL_GREEN       0x2A7A2A
#define COL_DARK_RED    0x7A2A2A
#define COL_TOPBAR_BG   0xE8000E
#define COL_INSTR_BG    0x0D0D0D
#define COL_BORDER      0x2A2A2A

/* ─── Framebuffer state ────────────────────────────────────────────────────── */
typedef struct {
    int               fd;
    uint8_t          *mem;
    size_t            mem_size;
    uint32_t          w, h, stride; /* stride in pixels */
    uint32_t          bpp;          /* bits per pixel */
} Framebuffer;

static Framebuffer g_fb;

/* ─── FreeType state ───────────────────────────────────────────────────────── */
static FT_Library  g_ft;
static FT_Face     g_face_regular;
static FT_Face     g_face_bold;

/* ─── Alert state (shared between WS thread and render thread) ─────────────── */
#define MAX_CITIES   16
#define MAX_CITY_LEN 64

typedef struct {
    char  type[64];
    char  cities[MAX_CITIES][MAX_CITY_LEN];
    int   city_count;
    char  instructions[256];
} AlertState;

static AlertState   g_alert;
static int          g_alert_active  = 0;
static int          g_ws_connected  = 0;
static pthread_mutex_t g_mutex      = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_running       = 1;

/* ─── Alert metadata ───────────────────────────────────────────────────────── */
typedef struct { const char *type; const char *label_he; int shelter; } AlertMeta;
static const AlertMeta ALERT_META[] = {
    { "missiles",                     "\xd7\x99\xd7\xa8\xd7\x99 \xd7\x98\xd7\x99\xd7\x9c\xd7\x99\xd7\x9d \xd7\x95\xd7\xa8\xd7\xa7\xd7\x98\xd7\x95\xd7\xaa",   90  },
    { "radiologicalEvent",            "\xd7\x90\xd7\x99\xd7\xa8\xd7\x95\xd7\xa2 \xd7\xa8\xd7\x93\xd7\x99\xd7\x95\xd7\x9c\xd7\x95\xd7\x92\xd7\x99",             120 },
    { "earthQuake",                   "\xd7\xa8\xd7\xa2\xd7\x99\xd7\x93\xd7\xaa \xd7\x90\xd7\x93\xd7\x9e\xd7\x94",                                              60  },
    { "tsunami",                      "\xd7\xa6\xd7\x95\xd7\xa0\xd7\x90\xd7\x9e\xd7\x99",                                                                       180 },
    { "hostileAircraftIntrusion",     "\xd7\x97\xd7\x93\xd7\x99\xd7\xa8\xd7\xaa \xd7\x9b\xd7\x9c\xd7\x99 \xd7\x98\xd7\x99\xd7\xa1 \xd7\xa2\xd7\x95\xd7\x99\xd7\x9f", 60 },
    { "hazardousMaterials",           "\xd7\x97\xd7\x95\xd7\x9e\xd7\xa8\xd7\x99\xd7\x9d \xd7\x9e\xd7\xa1\xd7\x95\xd7\x9b\xd7\xa0\xd7\x99\xd7\x9d",            60  },
    { "terroristInfiltration",        "\xd7\x97\xd7\x93\xd7\x99\xd7\xa8\xd7\xaa \xd7\x9e\xd7\x97\xd7\x91\xd7\x9c\xd7\x99\xd7\x9d",                            60  },
    { "missilesDrill",                "\xd7\xaa\xd7\xa8\xd7\x92\xd7\x99\xd7\x9c \xd7\x98\xd7\x99\xd7\x9c\xd7\x99\xd7\x9d",                                     90  },
    { "newsFlash",                    "\xd7\xa2\xd7\x93\xd7\x9b\xd7\x95\xd7\x9f \xd7\x9e\xd7\x99\xd7\x95\xd7\x97\xd7\x93",                                     0   },
    { NULL, NULL, 0 }
};

static const AlertMeta *find_meta(const char *type) {
    for (int i = 0; ALERT_META[i].type; i++)
        if (strcmp(ALERT_META[i].type, type) == 0)
            return &ALERT_META[i];
    return &ALERT_META[0]; /* default: missiles */
}

/* ─── Framebuffer helpers ──────────────────────────────────────────────────── */
static int fb_open(void) {
    g_fb.fd = open(FB_DEVICE, O_RDWR);
    if (g_fb.fd < 0) { perror("open " FB_DEVICE); return -1; }

    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(g_fb.fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
        ioctl(g_fb.fd, FBIOGET_FSCREENINFO, &finfo) < 0) {
        perror("ioctl fbinfo"); close(g_fb.fd); return -1;
    }

    g_fb.w      = vinfo.xres;
    g_fb.h      = vinfo.yres;
    g_fb.bpp    = vinfo.bits_per_pixel;
    g_fb.stride = finfo.line_length / (g_fb.bpp / 8);
    g_fb.mem_size = finfo.smem_len;
    g_fb.mem    = mmap(NULL, g_fb.mem_size, PROT_READ|PROT_WRITE, MAP_SHARED, g_fb.fd, 0);
    if (g_fb.mem == MAP_FAILED) { perror("mmap fb"); close(g_fb.fd); return -1; }

    printf("[FB] %ux%u %ubpp stride=%u\n", g_fb.w, g_fb.h, g_fb.bpp, g_fb.stride);
    return 0;
}

static void fb_close(void) {
    if (g_fb.mem && g_fb.mem != MAP_FAILED) munmap(g_fb.mem, g_fb.mem_size);
    if (g_fb.fd >= 0) close(g_fb.fd);
}

/* Double-buffer: we render into this heap buffer then memcpy to fb in one shot */
static uint32_t *g_backbuf = NULL;

static inline void pixel(int x, int y, uint32_t col) {
    if ((unsigned)x >= g_fb.w || (unsigned)y >= g_fb.h) return;
    g_backbuf[y * g_fb.stride + x] = col;
}

static void fill_rect(int x, int y, int w, int h, uint32_t colour) {
    int x1 = x < 0 ? 0 : x,  x2 = x+w > (int)g_fb.w ? (int)g_fb.w : x+w;
    int y1 = y < 0 ? 0 : y,  y2 = y+h > (int)g_fb.h ? (int)g_fb.h : y+h;
    for (int row = y1; row < y2; row++) {
        uint32_t *p = g_backbuf + row * g_fb.stride + x1;
        for (int c = x1; c < x2; c++) *p++ = colour;
    }
}

static void draw_rect_outline(int x, int y, int w, int h, int thick, uint32_t col) {
    fill_rect(x, y, w, thick, col);
    fill_rect(x, y+h-thick, w, thick, col);
    fill_rect(x, y, thick, h, col);
    fill_rect(x+w-thick, y, thick, h, col);
}

static void flush_fb(void) {
    /* Single bulk copy — minimises time with torn frames */
    uint32_t *fb32 = (uint32_t *)g_fb.mem;
    size_t n = (size_t)g_fb.h * g_fb.stride;
    memcpy(fb32, g_backbuf, n * sizeof(uint32_t));
}

/* ─── FreeType text drawing ────────────────────────────────────────────────── */
/* Blend single FT bitmap pixel onto backbuf */
static inline void blend_pixel(int x, int y, uint32_t col, uint8_t alpha) {
    if ((unsigned)x >= g_fb.w || (unsigned)y >= g_fb.h || alpha == 0) return;
    uint32_t *dst = g_backbuf + y * g_fb.stride + x;
    if (alpha == 255) { *dst = col; return; }
    uint8_t r0 = (*dst >> 16) & 0xFF, g0 = (*dst >> 8) & 0xFF, b0 = *dst & 0xFF;
    uint8_t r1 = (col >> 16) & 0xFF,  g1 = (col >> 8) & 0xFF,  b1 = col & 0xFF;
    uint8_t a = alpha;
    *dst = (((r1*a + r0*(255-a))/255) << 16) |
           (((g1*a + g0*(255-a))/255) <<  8) |
           (((b1*a + b0*(255-a))/255));
}

/* Draws UTF-8 string, returns advance width in pixels.
   pen_x, pen_y = baseline start point.
   rtl = 1 for right-to-left (Hebrew): pen_x is the RIGHT edge. */
static int draw_text(FT_Face face, int pen_x, int pen_y, const char *utf8,
                     uint32_t colour, int rtl) {
    /* Decode UTF-8 → codepoints */
    unsigned codepoints[256];
    int n = 0;
    const uint8_t *s = (const uint8_t *)utf8;
    while (*s && n < 255) {
        uint32_t cp;
        if (*s < 0x80)        { cp = *s++; }
        else if (*s < 0xE0)   { cp = (*s++ & 0x1F) << 6;  cp |= (*s++ & 0x3F); }
        else if (*s < 0xF0)   { cp = (*s++ & 0x0F) << 12; cp |= (*s++ & 0x3F) << 6;  cp |= (*s++ & 0x3F); }
        else                  { cp = (*s++ & 0x07) << 18; cp |= (*s++ & 0x3F) << 12; cp |= (*s++ & 0x3F) << 6; cp |= (*s++ & 0x3F); }
        codepoints[n++] = cp;
    }

    /* For RTL: measure total advance first, then offset pen */
    int total_advance = 0;
    if (rtl) {
        for (int i = 0; i < n; i++) {
            if (FT_Load_Char(face, codepoints[i], FT_LOAD_DEFAULT) == 0)
                total_advance += face->glyph->advance.x >> 6;
        }
        pen_x -= total_advance;
    }

    int cx = pen_x;
    for (int i = 0; i < n; i++) {
        if (FT_Load_Char(face, codepoints[i], FT_LOAD_RENDER) != 0) continue;
        FT_GlyphSlot g = face->glyph;
        int bx = cx + g->bitmap_left;
        int by = pen_y - g->bitmap_top;
        FT_Bitmap *bm = &g->bitmap;
        for (int row = 0; row < (int)bm->rows; row++)
            for (int bmpx = 0; bmpx < (int)bm->width; bmpx++)
                blend_pixel(bx + bmpx, by + row, colour, bm->buffer[row * bm->pitch + bmpx]);
        cx += g->advance.x >> 6;
    }
    return cx - pen_x + (rtl ? total_advance : 0);
}

/* Measure text width without drawing */
static int measure_text(FT_Face face, const char *utf8) {
    int w = 0;
    const uint8_t *s = (const uint8_t *)utf8;
    while (*s) {
        uint32_t cp;
        if (*s < 0x80)        { cp = *s++; }
        else if (*s < 0xE0)   { cp = (*s++ & 0x1F) << 6;  cp |= (*s++ & 0x3F); }
        else if (*s < 0xF0)   { cp = (*s++ & 0x0F) << 12; cp |= (*s++ & 0x3F) << 6;  cp |= (*s++ & 0x3F); }
        else                  { cp = (*s++ & 0x07) << 18; cp |= (*s++ & 0x3F) << 12; cp |= (*s++ & 0x3F) << 6; cp |= (*s++ & 0x3F); }
        if (FT_Load_Char(face, cp, FT_LOAD_DEFAULT) == 0)
            w += face->glyph->advance.x >> 6;
    }
    return w;
}

static void set_size(FT_Face face, int px) {
    FT_Set_Pixel_Sizes(face, 0, px);
}

/* ─── SVG-style circle arc for countdown ring ─────────────────────────────── */
static void draw_circle_arc(int cx, int cy, int r, int thick,
                             uint32_t col, float frac /* 0..1 */) {
    float end_angle = (float)(2.0 * M_PI * frac);
    for (float a = 0; a < end_angle; a += 0.005f) {
        for (int t = 0; t < thick; t++) {
            int x = (int)(cx + (r - t) * cosf(a - (float)(M_PI/2)));
            int y = (int)(cy + (r - t) * sinf(a - (float)(M_PI/2)));
            pixel(x, y, col);
        }
    }
}

/* ─── Simple JSON field extractor (avoids a JSON lib dependency) ───────────── */
static int json_str(const char *json, const char *key, char *out, int outsz) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p = strstr(json, needle);
    if (!p) return 0;
    p += strlen(needle);
    while (*p == ' ' || *p == ':') p++;
    if (*p != '"') return 0;
    p++;
    int i = 0;
    while (*p && *p != '"' && i < outsz-1) {
        if (*p == '\\') { p++; if (*p) out[i++] = *p++; }
        else out[i++] = *p++;
    }
    out[i] = 0;
    return 1;
}

static int json_cities(const char *json, AlertState *st) {
    st->city_count = 0;
    const char *p = strstr(json, "\"cities\"");
    if (!p) return 0;
    p = strchr(p, '[');
    if (!p) return 0;
    p++;
    while (*p && st->city_count < MAX_CITIES) {
        while (*p == ' ' || *p == ',' || *p == '\n') p++;
        if (*p == ']') break;
        if (*p == '"') {
            p++;
            int i = 0;
            while (*p && *p != '"' && i < MAX_CITY_LEN-1) {
                if (*p == '\\') { p++; if (*p) st->cities[st->city_count][i++] = *p++; }
                else st->cities[st->city_count][i++] = *p++;
            }
            st->cities[st->city_count][i] = 0;
            if (i > 0) st->city_count++;
            if (*p == '"') p++;
        } else p++;
    }
    return st->city_count;
}

/* ─── Render: IDLE screen ──────────────────────────────────────────────────── */
static void render_idle(int flash_on) {
    int W = g_fb.w, H = g_fb.h;
    fill_rect(0, 0, W, H, COL_BG);

    /* Shield SVG path approximated as a filled polygon via concentric circles */
    int sx = W/2, sy = H/2 - 40, sr = 55;
    for (int r = 0; r <= sr; r++) {
        float frac = 1.0f - (float)r / sr;
        uint8_t alpha = (uint8_t)(frac * 40); /* very dim */
        for (float a = 0; a < 2*M_PI; a += 0.01f) {
            int x = (int)(sx + r * cosf(a));
            int y = (int)(sy + r * sinf(a));
            blend_pixel(x, y, COL_RED, alpha);
        }
    }

    /* "READY FOR ALERT" label */
    set_size(g_face_regular, 18);
    const char *lbl = "READY FOR ALERT";
    int lw = measure_text(g_face_regular, lbl);
    draw_text(g_face_regular, W/2 - lw/2, H/2 + 30, lbl, COL_DIM, 0);

    /* Clock */
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char timebuf[8];
    strftime(timebuf, sizeof timebuf, "%H:%M", tm);
    set_size(g_face_bold, 96);
    int tw = measure_text(g_face_bold, timebuf);
    draw_text(g_face_bold, W/2 - tw/2, H/2 + 130, timebuf, 0x222222, 0);

    /* Status dot + label */
    int dot_x = W/2 - 70, dot_y = H/2 + 160;
    uint32_t dot_col = g_ws_connected ? COL_GREEN : COL_DARK_RED;
    if (!g_ws_connected || flash_on) {
        for (int dy = -5; dy <= 5; dy++)
            for (int dx = -5; dx <= 5; dx++)
                if (dx*dx + dy*dy <= 25)
                    pixel(dot_x + dx, dot_y + dy, dot_col);
    }
    set_size(g_face_regular, 16);
    draw_text(g_face_regular, dot_x + 12, dot_y + 6,
              g_ws_connected ? "CONNECTED" : "RECONNECTING...", COL_DIM, 0);
}

/* ─── Render: ALERT screen ─────────────────────────────────────────────────── */
static void render_alert(AlertState *st, int flash_on, int countdown) {
    int W = g_fb.w, H = g_fb.h;
    fill_rect(0, 0, W, H, COL_BG);

    const AlertMeta *meta = find_meta(st->type);

    /* ── Top bar ── */
    int topbar_h = (int)(H * 0.10f);
    fill_rect(0, 0, W, topbar_h, COL_RED);
    set_size(g_face_bold, 28);
    draw_text(g_face_bold, 20, topbar_h - 12, "ACTIVE ALERT", COL_TEXT, 0);
    /* Alert type label (Hebrew, right-aligned) */
    set_size(g_face_bold, 22);
    draw_text(g_face_bold, W - 20, topbar_h - 14, meta->label_he, COL_TEXT, 1);

    /* ── Body: left = cities, right = countdown ── */
    int body_top    = topbar_h + 1;
    int instr_h     = (int)(H * 0.12f);
    int body_h      = H - body_top - instr_h;
    int col_split   = W / 2;

    /* City panel background */
    fill_rect(0, body_top, col_split, body_h, COL_BG);
    /* Countdown panel background */
    fill_rect(col_split, body_top, W - col_split, body_h, COL_BG);

    /* Divider */
    fill_rect(col_split, body_top, 1, body_h, COL_BORDER);

    /* Cities */
    set_size(g_face_regular, 14);
    draw_text(g_face_regular, col_split - 20, body_top + 24,
              "\xd7\x99\xd7\x99\xd7\xa9\xd7\x95\xd7\x91\xd7\x99\xd7\x9d \xd7\x9e\xd7\x95\xd7\x96\xd7\x94\xd7\xa8\xd7\x99\xd7\x9d",
              COL_DIM, 1);

    int shown = st->city_count > 8 ? 8 : st->city_count;
    int city_font = H > 600 ? 28 : 22;
    set_size(g_face_bold, city_font);
    int line_h = city_font + 10;
    for (int i = 0; i < shown; i++) {
        int cy = body_top + 50 + i * line_h;
        draw_text(g_face_bold, col_split - 20, cy, st->cities[i], COL_YELLOW, 1);
    }
    if (st->city_count > 8) {
        char more[32];
        snprintf(more, sizeof more, "+%d more", st->city_count - 8);
        set_size(g_face_regular, 16);
        draw_text(g_face_regular, col_split - 20, body_top + 50 + 8*line_h, more, COL_DIM, 1);
    }

    /* Countdown ring */
    int ring_cx = col_split + (W - col_split) / 2;
    int ring_cy = body_top + body_h / 2;
    int ring_r  = (int)(fminf(body_h, W - col_split) * 0.35f);
    int ring_t  = 8;

    /* Background ring */
    draw_circle_arc(ring_cx, ring_cy, ring_r, ring_t, 0x222222, 1.0f);

    /* Progress ring */
    float frac = meta->shelter > 0 ? (float)countdown / meta->shelter : 0.0f;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    draw_circle_arc(ring_cx, ring_cy, ring_r, ring_t, COL_ORANGE, frac);

    /* Countdown number */
    char cntbuf[16];
    if (meta->shelter > 0)
        snprintf(cntbuf, sizeof cntbuf, "%d", countdown > 0 ? countdown : 0);
    else
        strcpy(cntbuf, "-");
    set_size(g_face_bold, 56);
    int nw = measure_text(g_face_bold, cntbuf);
    draw_text(g_face_bold, ring_cx - nw/2, ring_cy + 20, cntbuf, COL_ORANGE, 0);
    set_size(g_face_regular, 14);
    int sw = measure_text(g_face_regular, "SEC");
    draw_text(g_face_regular, ring_cx - sw/2, ring_cy + 38, "SEC", COL_DIM, 0);

    /* ── Instructions bar ── */
    fill_rect(0, H - instr_h, W, instr_h, COL_INSTR_BG);
    fill_rect(0, H - instr_h, W, 1, COL_BORDER);
    set_size(g_face_regular, 18);
    const char *instr = st->instructions[0]
        ? st->instructions
        : "\xd7\x94\xd7\x99\xd7\x9b\xd7\xa0\xd7\xa1\xd7\x95 \xd7\x9c\xd7\x9e\xd7\xa8\xd7\x97\xd7\x91 \xd7\x94\xd7\x9e\xd7\x95\xd7\x92\xd7\x9f \xd7\x91\xd7\x94\xd7\xa7\xd7\x93\xd7\x9d \xd7\x94\xd7\x90\xd7\xa4\xd7\xa9\xd7\xa8\xd7\x99.";
    draw_text(g_face_regular, W - 20, H - instr_h/2 + 9, instr, 0xBBBBBB, 1);

    /* ── Flashing border ── */
    if (flash_on)
        draw_rect_outline(0, 0, W, H, 5, COL_RED);
}

/* ─── WebSocket handshake + read (minimal, RFC 6455 subset) ─────────────────── */
/* Base64 for WS key */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void b64_encode(const uint8_t *in, int len, char *out) {
    for (int i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16 |
                     (i+1 < len ? (unsigned)in[i+1] << 8 : 0) |
                     (i+2 < len ? (unsigned)in[i+2]      : 0);
        *out++ = B64[(v>>18)&63]; *out++ = B64[(v>>12)&63];
        *out++ = i+1<len ? B64[(v>>6)&63]  : '=';
        *out++ = i+2<len ? B64[(v>>0)&63]  : '=';
    }
    *out = 0;
}

static int ws_connect(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(WS_PORT);
    inet_pton(AF_INET, WS_HOST, &addr.sin_addr);

    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd); return -1;
    }

    /* Random 16-byte key */
    uint8_t key_raw[16];
    int ufd = open("/dev/urandom", O_RDONLY);
    if (ufd >= 0) { ssize_t _n = read(ufd, key_raw, 16); (void)_n; close(ufd); }
    char key_b64[25]; b64_encode(key_raw, 16, key_b64);

    char req[512];
    snprintf(req, sizeof req,
        "GET " WS_PATH " HTTP/1.1\r\n"
        "Host: " WS_HOST ":%d\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n", WS_PORT, key_b64);

    if (send(fd, req, strlen(req), 0) <= 0) { close(fd); return -1; }

    /* Read HTTP response header */
    char resp[1024]; int n = recv(fd, resp, sizeof resp - 1, 0);
    if (n <= 0 || !strstr(resp, "101")) { close(fd); return -1; }

    return fd;
}

/* Read one WS frame, return payload length (0 on close/error) */
static int ws_read_frame(int fd, char *buf, int bufsz) {
    uint8_t hdr[2];
    if (recv(fd, hdr, 2, MSG_WAITALL) != 2) return -1;

    int masked   = (hdr[1] >> 7) & 1;
    uint64_t len = hdr[1] & 0x7F;

    if (len == 126) {
        uint8_t ext[2]; if (recv(fd, ext, 2, MSG_WAITALL) != 2) return -1;
        len = ((uint64_t)ext[0] << 8) | ext[1];
    } else if (len == 127) {
        uint8_t ext[8]; if (recv(fd, ext, 8, MSG_WAITALL) != 8) return -1;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | ext[i];
    }

    uint8_t mask[4] = {0};
    if (masked) if (recv(fd, mask, 4, MSG_WAITALL) != 4) return -1;

    if ((int)len >= bufsz) len = bufsz - 1;
    int got = recv(fd, buf, (int)len, MSG_WAITALL);
    if (got <= 0) return -1;

    if (masked) for (int i = 0; i < got; i++) buf[i] ^= mask[i & 3];
    buf[got] = 0;
    return got;
}

/* ─── WebSocket thread ─────────────────────────────────────────────────────── */
static void *ws_thread(void *arg) {
    (void)arg;
    int delay = RECONNECT_SEC;

    while (g_running) {
        int fd = ws_connect();
        if (fd < 0) {
            pthread_mutex_lock(&g_mutex);
            g_ws_connected = 0;
            pthread_mutex_unlock(&g_mutex);
            sleep(delay);
            delay = delay < 30 ? delay * 2 : 30;
            continue;
        }
        delay = RECONNECT_SEC;
        pthread_mutex_lock(&g_mutex);
        g_ws_connected = 1;
        pthread_mutex_unlock(&g_mutex);

        char frame[8192];
        while (g_running) {
            int n = ws_read_frame(fd, frame, sizeof frame);
            if (n <= 0) break;

            /* Parse type field */
            char type[64] = {0};
            json_str(frame, "type", type, sizeof type);

            pthread_mutex_lock(&g_mutex);
            if (strcmp(type, "none") == 0) {
                g_alert_active = 0;
            } else {
                g_alert_active = 1;
                snprintf(g_alert.type, sizeof g_alert.type, "%s", type);
                json_cities(frame, &g_alert);
                json_str(frame, "instructions", g_alert.instructions, sizeof g_alert.instructions);
            }
            pthread_mutex_unlock(&g_mutex);
        }

        close(fd);
        pthread_mutex_lock(&g_mutex);
        g_ws_connected = 0;
        pthread_mutex_unlock(&g_mutex);
        sleep(RECONNECT_SEC);
    }
    return NULL;
}

/* ─── Signal handler ───────────────────────────────────────────────────────── */
static void on_signal(int sig) { (void)sig; g_running = 0; }

/* ─── Main render loop ─────────────────────────────────────────────────────── */
int main(void) {
    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);

    /* Framebuffer */
    if (fb_open() < 0) return 1;
    g_backbuf = calloc(g_fb.h * g_fb.stride, sizeof(uint32_t));
    if (!g_backbuf) { fprintf(stderr, "OOM\n"); return 1; }

    /* FreeType */
    if (FT_Init_FreeType(&g_ft)) { fprintf(stderr, "FT init failed\n"); return 1; }
    if (FT_New_Face(g_ft, FONT_REGULAR, 0, &g_face_regular)) {
        fprintf(stderr, "Cannot load font: " FONT_REGULAR "\n"); return 1;
    }
    if (FT_New_Face(g_ft, FONT_BOLD, 0, &g_face_bold)) {
        fprintf(stderr, "Cannot load font: " FONT_BOLD "\n"); return 1;
    }

    /* WebSocket thread */
    pthread_t wst;
    pthread_create(&wst, NULL, ws_thread, NULL);

    printf("[Main] Rendering at %ux%u. Press Ctrl+C to quit.\n", g_fb.w, g_fb.h);

    int    flash_on    = 1;
    int    countdown   = 0;
    int    alert_start_sec = 0;
    int    last_alert  = 0;
    struct timespec ts;

    while (g_running) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long now_ms = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;

        /* Flash at ~1.4 Hz (0.7s period matching CSS step-end) */
        flash_on = (now_ms / 700) & 1;

        pthread_mutex_lock(&g_mutex);
        int active    = g_alert_active;
        AlertState st = g_alert;
        pthread_mutex_unlock(&g_mutex);

        if (active) {
            /* Reset countdown when alert first appears */
            if (!last_alert) {
                const AlertMeta *m = find_meta(st.type);
                countdown   = m->shelter;
                alert_start_sec = (int)ts.tv_sec;
            } else {
                const AlertMeta *m = find_meta(st.type);
                int elapsed = (int)ts.tv_sec - alert_start_sec;
                countdown = m->shelter - elapsed;
                if (countdown < 0) countdown = 0;
            }
            render_alert(&st, flash_on, countdown);
        } else {
            render_idle(flash_on);
        }
        last_alert = active;

        flush_fb();

        /* Target ~20 fps (50 ms/frame) — plenty for this UI, easy on the CPU */
        usleep(50000);
    }

    /* Cleanup */
    pthread_join(wst, NULL);
    fill_rect(0, 0, g_fb.w, g_fb.h, 0x000000);
    flush_fb();
    free(g_backbuf);
    FT_Done_Face(g_face_regular);
    FT_Done_Face(g_face_bold);
    FT_Done_FreeType(g_ft);
    fb_close();
    return 0;
}
