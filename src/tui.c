#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "tui.h"
#include "png_io.h"
#include "viz.h"
#include "lodepng.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Curated K stops for fast left/right scrubbing; [ and ] step by +/-1. */
static const int K_PRESETS[] = { 2, 4, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256 };
static const int K_PRESET_COUNT = (int)(sizeof(K_PRESETS) / sizeof(K_PRESETS[0]));

/* Terminal and signal restoration state (kept minimal and async-signal safe). */
static struct termios g_orig_termios;
static int g_raw_active = 0;
static int g_atexit_registered = 0;
static int g_signals_installed = 0;
static struct sigaction g_old_int;
static struct sigaction g_old_term;
static struct sigaction g_old_hup;
static struct sigaction g_old_quit;
static struct sigaction g_old_winch;
static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_resized = 0;

static void write_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        sent += (size_t)n;
    }
}

static void restore_terminal(void) {
    if (!g_raw_active) {
        return;
    }
    const char *reset_seq = "\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l";
    write_all(STDOUT_FILENO, reset_seq, strlen(reset_seq));
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_termios);
    if (g_signals_installed) {
        sigaction(SIGINT, &g_old_int, NULL);
        sigaction(SIGTERM, &g_old_term, NULL);
        sigaction(SIGHUP, &g_old_hup, NULL);
        sigaction(SIGQUIT, &g_old_quit, NULL);
        sigaction(SIGWINCH, &g_old_winch, NULL);
        g_signals_installed = 0;
    }
    g_raw_active = 0;
}

static void on_quit_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static void on_winch_signal(int sig) {
    (void)sig;
    g_resized = 1;
}

static int enable_raw_mode(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return 0;
    }
    if (tcgetattr(STDIN_FILENO, &g_orig_termios) != 0) {
        return 0;
    }

    g_quit = 0;
    g_resized = 0;

    struct termios raw = g_orig_termios;
    raw.c_iflag &= (tcflag_t)~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    /* Disable ISIG so Ctrl-C/Ctrl-\/Ctrl-Z never abort or suspend mid-raw-mode. */
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
        return 0;
    }
    g_raw_active = 1;
    if (!g_atexit_registered) {
        atexit(restore_terminal);
        g_atexit_registered = 1;
    }

    struct sigaction sa_quit;
    memset(&sa_quit, 0, sizeof(sa_quit));
    sa_quit.sa_handler = on_quit_signal;
    sigaction(SIGINT, &sa_quit, &g_old_int);
    sigaction(SIGTERM, &sa_quit, &g_old_term);
    sigaction(SIGHUP, &sa_quit, &g_old_hup);
    sigaction(SIGQUIT, &sa_quit, &g_old_quit);

    struct sigaction sa_winch;
    memset(&sa_winch, 0, sizeof(sa_winch));
    sa_winch.sa_handler = on_winch_signal;
    sa_winch.sa_flags = SA_RESTART;
    sigaction(SIGWINCH, &sa_winch, &g_old_winch);
    g_signals_installed = 1;

    const char *enter_seq = "\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[2J\x1b[H";
    write_all(STDOUT_FILENO, enter_seq, strlen(enter_seq));
    return 1;
}

static void get_term_size(int *cols, int *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = (int)ws.ws_col;
        *rows = (int)ws.ws_row;
    } else {
        *cols = 80;
        *rows = 24;
    }
}

void kmc_tui_downscale_rgba(const uint8_t *src,
                            size_t src_w,
                            size_t src_h,
                            uint8_t *dst,
                            size_t dst_w,
                            size_t dst_h) {
    if (!src || !dst || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
        return;
    }

    for (size_t dy = 0; dy < dst_h; dy++) {
        size_t y0 = (dy * src_h) / dst_h;
        size_t y1 = ((dy + 1) * src_h) / dst_h;
        if (y1 <= y0) y1 = y0 + 1;

        for (size_t dx = 0; dx < dst_w; dx++) {
            size_t x0 = (dx * src_w) / dst_w;
            size_t x1 = ((dx + 1) * src_w) / dst_w;
            if (x1 <= x0) x1 = x0 + 1;

            /* Weight RGB by alpha so hidden RGB bytes under a==0 pixels do not halo edges. */
            uint64_t sr = 0, sg = 0, sb = 0, sa = 0;
            uint64_t area = 0;
            for (size_t sy = y0; sy < y1; sy++) {
                const uint8_t *row = src + sy * src_w * 4;
                for (size_t sx = x0; sx < x1; sx++) {
                    const uint8_t *p = row + sx * 4;
                    uint64_t a = p[3];
                    sr += (uint64_t)p[0] * a;
                    sg += (uint64_t)p[1] * a;
                    sb += (uint64_t)p[2] * a;
                    sa += a;
                    area++;
                }
            }

            uint8_t *out = dst + (dy * dst_w + dx) * 4;
            if (sa > 0) {
                out[0] = (uint8_t)((sr + sa / 2) / sa);
                out[1] = (uint8_t)((sg + sa / 2) / sa);
                out[2] = (uint8_t)((sb + sa / 2) / sa);
            } else {
                out[0] = 0;
                out[1] = 0;
                out[2] = 0;
            }
            out[3] = (uint8_t)(sa / area);
        }
    }
}

int kmc_tui_build_save_path(const char *in_path,
                            int k,
                            int dither,
                            char *out_buf,
                            size_t out_buf_size) {
    if (!in_path || !out_buf || out_buf_size < 16) {
        return 0;
    }

    const char *slash = strrchr(in_path, '/');
    const char *name = slash ? (slash + 1) : in_path;
    const char *dot = strrchr(name, '.');
    size_t stem_len = strlen(in_path);
    /* Leading dot (e.g. ".hidden") is part of the filename, not an extension. */
    if (dot && dot > name) {
        stem_len = (size_t)(dot - in_path);
    }

    const char *suffix = dither ? "_dither" : "";
    int n = snprintf(out_buf, out_buf_size, "%.*s_k%d%s.png",
                     (int)stem_len, in_path, k, suffix);
    if (n < 0 || (size_t)n >= out_buf_size) {
        return 0;
    }
    if (strcmp(out_buf, in_path) != 0 && access(out_buf, F_OK) != 0) {
        return 1;
    }

    for (int seq = 1; seq < 10000; seq++) {
        n = snprintf(out_buf, out_buf_size, "%.*s_k%d%s_%d.png",
                     (int)stem_len, in_path, k, suffix, seq);
        if (n < 0 || (size_t)n >= out_buf_size) {
            return 0;
        }
        if (strcmp(out_buf, in_path) != 0 && access(out_buf, F_OK) != 0) {
            return 1;
        }
    }
    return 0;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} strbuf;

static void sb_reserve(strbuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) {
        return;
    }
    size_t new_cap = (sb->cap == 0) ? 4096 : sb->cap * 2;
    while (new_cap < sb->len + extra + 1) {
        new_cap *= 2;
    }
    char *p = (char *)realloc(sb->data, new_cap);
    if (!p) {
        return;
    }
    sb->data = p;
    sb->cap = new_cap;
}

static void sb_append_n(strbuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    if (sb->len + n + 1 <= sb->cap) {
        memcpy(sb->data + sb->len, s, n);
        sb->len += n;
        sb->data[sb->len] = '\0';
    }
}

static void sb_append(strbuf *sb, const char *s) {
    sb_append_n(sb, s, strlen(s));
}

static void sb_printf(strbuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    size_t need = (size_t)n;
    sb_reserve(sb, need);
    if (sb->len + need + 1 <= sb->cap) {
        if (need < sizeof(tmp)) {
            memcpy(sb->data + sb->len, tmp, need);
        } else {
            va_start(ap, fmt);
            vsnprintf(sb->data + sb->len, need + 1, fmt, ap);
            va_end(ap);
        }
        sb->len += need;
        sb->data[sb->len] = '\0';
    }
}

/* Append a plain ASCII line clipped to at most max_cols visible characters. */
static void sb_append_clipped(strbuf *sb, const char *s, int max_cols) {
    if (max_cols <= 0) {
        return;
    }
    size_t n = strlen(s);
    if (n > (size_t)max_cols) {
        n = (size_t)max_cols;
    }
    sb_append_n(sb, s, n);
}

static double ms_between(clock_t t0, clock_t t1) {
    return 1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC;
}

static int step_k_preset(int current_k, int dir) {
    if (dir > 0) {
        for (int i = 0; i < K_PRESET_COUNT; i++) {
            if (K_PRESETS[i] > current_k) return K_PRESETS[i];
        }
        return KMC_MAX_COLORS;
    }
    for (int i = K_PRESET_COUNT - 1; i >= 0; i--) {
        if (K_PRESETS[i] < current_k) return K_PRESETS[i];
    }
    return KMC_MIN_COLORS;
}

typedef enum {
    KEY_NONE = 0,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_DEC1,
    KEY_INC1,
    KEY_DITHER,
    KEY_ORIG,
    KEY_HEATMAP,
    KEY_EXACT,
    KEY_SAVE,
    KEY_QUIT
} tui_key;

typedef enum {
    VIEW_QUANT = 0,
    VIEW_ORIG = 1,
    VIEW_HEATMAP = 2
} tui_view;

/*
 * Wait up to timeout_ms for one byte from stdin.
 * Returns: 1 = byte read, 0 = timeout or EINTR (caller checks g_quit/g_resized), -1 = EOF/hangup.
 */
static int read_byte_timeout(unsigned char *out, int timeout_ms, int retry_eintr) {
    for (;;) {
        struct pollfd pfd;
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int r = poll(&pfd, 1, timeout_ms);
        if (r < 0) {
            if (errno == EINTR) {
                if (retry_eintr && !g_quit) {
                    continue;
                }
                return 0;
            }
            return -1;
        }
        if (r == 0) {
            return 0;
        }
        if (pfd.revents & POLLIN) {
            ssize_t n = read(STDIN_FILENO, out, 1);
            if (n == 1) {
                return 1;
            }
            if (n == 0) {
                return -1;
            }
            if (errno == EINTR) {
                if (retry_eintr && !g_quit) {
                    continue;
                }
                return 0;
            }
            return -1;
        }
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            return -1;
        }
        return 0;
    }
}

static tui_key read_key(void) {
    unsigned char c = 0;
    int st = read_byte_timeout(&c, 100, 0);
    if (st < 0) return KEY_QUIT;
    if (st == 0) return KEY_NONE;

    if (c == 'q' || c == 'Q' || c == 3 || c == 28) return KEY_QUIT;
    if (c == 'h' || c == 'H') return KEY_LEFT;
    if (c == 'l' || c == 'L') return KEY_RIGHT;
    if (c == '[' || c == '-') return KEY_DEC1;
    if (c == ']' || c == '+' || c == '=') return KEY_INC1;
    if (c == 'd' || c == 'D') return KEY_DITHER;
    if (c == 'o' || c == 'O') return KEY_ORIG;
    if (c == 'm' || c == 'M') return KEY_HEATMAP;
    if (c == 'e' || c == 'E') return KEY_EXACT;
    if (c == 's' || c == 'S') return KEY_SAVE;

    if (c == '\x1b') {
        unsigned char seq[2] = { 0, 0 };
        /* Retry EINTR here so a SIGWINCH mid-escape never mimics bare Esc. */
        int s0 = read_byte_timeout(&seq[0], 25, 1);
        if (s0 <= 0) return KEY_QUIT;
        int s1 = read_byte_timeout(&seq[1], 25, 1);
        if (s1 < 0) return KEY_QUIT;
        if (s1 == 0) return KEY_NONE;
        if (seq[0] == '[') {
            if (seq[1] == 'D') return KEY_LEFT;
            if (seq[1] == 'C') return KEY_RIGHT;
        }
    }
    return KEY_NONE;
}

static kmc_rgba preview_pixel(const uint8_t *preview_rgba,
                              const uint8_t *preview_idx,
                              const kmc_palette *pal,
                              const kmc_oklab *pal_lab,
                              size_t pw,
                              size_t x,
                              size_t y,
                              tui_view view) {
    size_t i = y * pw + x;
    kmc_rgba c;
    if (view == VIEW_ORIG) {
        c.r = preview_rgba[i * 4 + 0];
        c.g = preview_rgba[i * 4 + 1];
        c.b = preview_rgba[i * 4 + 2];
        c.a = preview_rgba[i * 4 + 3];
    } else if (view == VIEW_HEATMAP) {
        uint8_t pidx = preview_idx[i];
        kmc_rgba q = pal->colors[pidx];
        if (q.a < 128) {
            c.r = 0; c.g = 0; c.b = 0; c.a = 0;
        } else {
            kmc_oklab orig = kmc_rgb_to_oklab(preview_rgba[i * 4 + 0],
                                              preview_rgba[i * 4 + 1],
                                              preview_rgba[i * 4 + 2]);
            float de = sqrtf(kmc_oklab_dist2(orig, pal_lab[pidx]));
            c = kmc_viz_heatmap_color(de);
        }
    } else {
        c = pal->colors[preview_idx[i]];
    }
    if (c.a < 128) {
        uint8_t chk = (((x / 2) + (y / 2)) & 1) ? 85 : 58;
        c.r = chk;
        c.g = chk;
        c.b = chk;
        c.a = 255;
    }
    return c;
}

static void render_frame(strbuf *sb,
                         int cols,
                         int rows,
                         const char *in_path,
                         long in_bytes,
                         size_t img_w,
                         size_t img_h,
                         const kmc_options *opts,
                         const kmc_palette *pal,
                         const uint8_t *preview_rgba,
                         const uint8_t *preview_idx,
                         size_t pw,
                         size_t ph,
                         tui_view view,
                         double fit_ms,
                         double prev_ms,
                         int exact_valid,
                         size_t exact_png_bytes,
                         const kmc_metrics *exact_metrics,
                         const char *status_msg) {
    sb->len = 0;
    sb_append(sb, "\x1b[H");

    /* Header bar (clipped to terminal width so 80x24 never wraps or scrolls) */
    char line[512];
    const char *base = strrchr(in_path, '/');
    const char *label = base ? (base + 1) : in_path;
    const char *view_label = (view == VIEW_ORIG) ? "ORIGINAL"
                           : (view == VIEW_HEATMAP) ? "HEATMAP"
                           : "quant";
    snprintf(line, sizeof(line),
             " kmc | %s (%zux%zu) | K=%d (%d,%u-bit%s) | %s | %s",
             label, img_w, img_h, opts->k, pal->count,
             kmc_png_bitdepth(pal->count),
             pal->has_transparency ? "+tRNS" : "",
             opts->dither ? "dither" : "flat",
             view_label);
    sb_append(sb, "\x1b[1;37m");
    sb_append_clipped(sb, line, cols);
    sb_append(sb, "\x1b[0m\x1b[K\r\n");

    /* Half-block truecolor preview: 2 vertical pixels per terminal row */
    kmc_oklab pal_lab[KMC_MAX_COLORS];
    if (view == VIEW_HEATMAP) {
        for (int i = 0; i < pal->count; i++) {
            kmc_rgba c = pal->colors[i];
            pal_lab[i] = kmc_rgb_to_oklab(c.r, c.g, c.b);
        }
    }

    size_t cell_rows = (ph + 1) / 2;
    size_t pad_left = ((size_t)cols > pw) ? (((size_t)cols - pw) / 2) : 0;

    for (size_t cy = 0; cy < cell_rows; cy++) {
        for (size_t p = 0; p < pad_left; p++) {
            sb_append(sb, " ");
        }
        size_t y_top = cy * 2;
        size_t y_bot = (y_top + 1 < ph) ? (y_top + 1) : y_top;

        for (size_t x = 0; x < pw; x++) {
            kmc_rgba top = preview_pixel(preview_rgba, preview_idx, pal, pal_lab, pw, x, y_top, view);
            kmc_rgba bot = preview_pixel(preview_rgba, preview_idx, pal, pal_lab, pw, x, y_bot, view);
            sb_printf(sb, "\x1b[38;2;%u;%u;%um\x1b[48;2;%u;%u;%um\xe2\x96\x80",
                      top.r, top.g, top.b, bot.r, bot.g, bot.b);
        }
        sb_append(sb, "\x1b[0m\x1b[K\r\n");
    }

    /* Blank separator lines down to footer */
    int used_rows = 1 + (int)cell_rows + 3;
    while (used_rows < rows) {
        sb_append(sb, "\x1b[K\r\n");
        used_rows++;
    }

    /* Extracted palette swatch bar */
    sb_append(sb, " palette: ");
    int avail_swatch_cols = cols - 10;
    int max_swatches = (avail_swatch_cols >= 2) ? (avail_swatch_cols / 2) : 0;
    if (pal->has_transparency && max_swatches > 0) {
        sb_append(sb, "\x1b[48;2;70;70;70m..\x1b[0m");
        max_swatches--;
    }
    int start = pal->has_transparency ? 1 : 0;
    int opaque_n = pal->count - start;
    int shown = (opaque_n < max_swatches) ? opaque_n : max_swatches;
    for (int s = 0; s < shown; s++) {
        int idx = start + (int)(((int64_t)s * (int64_t)opaque_n) / (int64_t)shown);
        kmc_rgba c = pal->colors[idx];
        sb_printf(sb, "\x1b[48;2;%u;%u;%um  ", c.r, c.g, c.b);
    }
    sb_append(sb, "\x1b[0m\x1b[K\r\n");

    /* Timing + size / quality line (clipped to cols) */
    if (exact_valid) {
        char pct_buf[48] = "";
        if (in_bytes > 0) {
            double pct = 100.0 * ((double)exact_png_bytes - (double)in_bytes) / (double)in_bytes;
            snprintf(pct_buf, sizeof(pct_buf), " (%+.1f%%)", pct);
        }
        if (isinf(exact_metrics->psnr_db)) {
            snprintf(line, sizeof(line),
                     " %.1f+%.1fms | PNG-8 %.1fKB%s | PSNR inf | dE 0.0000",
                     fit_ms, prev_ms, (double)exact_png_bytes / 1024.0, pct_buf);
        } else {
            snprintf(line, sizeof(line),
                     " %.1f+%.1fms | PNG-8 %.1fKB%s | PSNR %.2fdB | dE %.4f",
                     fit_ms, prev_ms, (double)exact_png_bytes / 1024.0, pct_buf,
                     exact_metrics->psnr_db, exact_metrics->mean_oklab_de);
        }
    } else if (in_bytes > 0) {
        snprintf(line, sizeof(line),
                 " fit %.1fms + prev %.1fms | in %.1fKB ('e' for PNG-8 size & PSNR)",
                 fit_ms, prev_ms, (double)in_bytes / 1024.0);
    } else {
        snprintf(line, sizeof(line),
                 " fit %.1fms + prev %.1fms | press 'e' for PNG-8 size & PSNR",
                 fit_ms, prev_ms);
    }
    sb_append_clipped(sb, line, cols);
    sb_append(sb, "\x1b[K\r\n");

    /* Controls / status bar (clipped to cols, no trailing newline on final row) */
    if (status_msg && status_msg[0] != '\0') {
        sb_append(sb, "\x1b[1;32m");
        if (cols > 0) {
            sb_append_n(sb, " ", 1);
            sb_append_clipped(sb, status_msg, cols - 1);
        }
        sb_append(sb, "\x1b[0m\x1b[K");
    } else {
        const char *help = " [<-/->] K [+/-] +-1 [d] dither [o] orig [m] map [e] size [s] save [q] quit";
        sb_append(sb, "\x1b[2m");
        sb_append_clipped(sb, help, cols);
        sb_append(sb, "\x1b[0m\x1b[K");
    }

    write_all(STDOUT_FILENO, sb->data, sb->len);
}

int kmc_tui_run(const char *in_path,
                long in_file_bytes,
                const uint8_t *pixels,
                size_t width,
                size_t height,
                kmc_options opts) {
    if (!in_path || !pixels || width == 0 || height == 0) {
        return 1;
    }
    if (!enable_raw_mode()) {
        fprintf(stderr, "error: TUI requires an interactive terminal; pass -o <output.png> for CLI mode\n");
        return 1;
    }

    int cols = 80, rows = 24;
    get_term_size(&cols, &rows);

    uint8_t *preview_rgba = NULL;
    uint8_t *preview_idx = NULL;
    size_t pw = 0, ph = 0;

    unsigned char *cached_png = NULL;
    size_t cached_png_size = 0;
    kmc_metrics cached_metrics;
    memset(&cached_metrics, 0, sizeof(cached_metrics));
    int exact_valid = 0;

    kmc_palette pal;
    memset(&pal, 0, sizeof(pal));

    strbuf sb = { NULL, 0, 0 };
    char status_msg[640] = "";

    int rc = 0;
    int need_resize = 1;
    int need_fit = 1;
    int need_remap = 1;
    int need_draw = 1;
    tui_view view = VIEW_QUANT;
    double fit_ms = 0.0;
    double prev_ms = 0.0;

    while (!g_quit) {
        if (g_resized) {
            g_resized = 0;
            get_term_size(&cols, &rows);
            need_resize = 1;
            const char *clear_seq = "\x1b[2J\x1b[H";
            write_all(STDOUT_FILENO, clear_seq, strlen(clear_seq));
        }

        if (need_resize) {
            int avail_w = (cols > 2) ? cols : 2;
            int avail_rows = (rows > 5) ? (rows - 4) : 2;
            int avail_h = avail_rows * 2;

            double scale_x = (double)avail_w / (double)width;
            double scale_y = (double)avail_h / (double)height;
            double scale = (scale_x < scale_y) ? scale_x : scale_y;
            if (scale > 1.0) scale = 1.0;

            size_t new_pw = (size_t)((double)width * scale);
            size_t new_ph = (size_t)((double)height * scale);
            if (new_pw < 1) new_pw = 1;
            if (new_ph < 2) new_ph = 2;

            if (new_pw != pw || new_ph != ph) {
                free(preview_rgba);
                free(preview_idx);
                pw = new_pw;
                ph = new_ph;
                preview_rgba = (uint8_t *)malloc(pw * ph * 4);
                preview_idx = (uint8_t *)malloc(pw * ph);
                if (!preview_rgba || !preview_idx) {
                    rc = 1;
                    break;
                }
                kmc_tui_downscale_rgba(pixels, width, height, preview_rgba, pw, ph);
                need_remap = 1;
            }
            need_resize = 0;
            need_draw = 1;
        }

        if (need_fit) {
            clock_t t0 = clock();
            if (kmc_fit(pixels, width, height, 4, &opts, &pal) != KMC_OK) {
                rc = 1;
                break;
            }
            clock_t t1 = clock();
            fit_ms = ms_between(t0, t1);
            need_fit = 0;
            need_remap = 1;
            exact_valid = 0;
            free(cached_png);
            cached_png = NULL;
            cached_png_size = 0;
        }

        if (need_remap) {
            clock_t t0 = clock();
            if (kmc_remap(preview_rgba, pw, ph, 4, &pal, opts.alpha_threshold, opts.dither, preview_idx) != KMC_OK) {
                rc = 1;
                break;
            }
            clock_t t1 = clock();
            prev_ms = ms_between(t0, t1);
            need_remap = 0;
            need_draw = 1;
        }

        if (need_draw) {
            render_frame(&sb, cols, rows, in_path, in_file_bytes, width, height,
                         &opts, &pal, preview_rgba, preview_idx, pw, ph, view,
                         fit_ms, prev_ms, exact_valid, cached_png_size, &cached_metrics,
                         status_msg);
            need_draw = 0;
        }

        tui_key key = read_key();
        if (key == KEY_NONE) {
            continue;
        }
        status_msg[0] = '\0';

        if (key == KEY_QUIT) {
            break;
        } else if (key == KEY_LEFT) {
            int next_k = step_k_preset(opts.k, -1);
            if (next_k != opts.k) {
                opts.k = next_k;
                need_fit = 1;
            }
        } else if (key == KEY_RIGHT) {
            int next_k = step_k_preset(opts.k, +1);
            if (next_k != opts.k) {
                opts.k = next_k;
                need_fit = 1;
            }
        } else if (key == KEY_DEC1 && opts.k > KMC_MIN_COLORS) {
            opts.k--;
            need_fit = 1;
        } else if (key == KEY_INC1 && opts.k < KMC_MAX_COLORS) {
            opts.k++;
            need_fit = 1;
        } else if (key == KEY_DITHER) {
            opts.dither = !opts.dither;
            need_remap = 1;
            exact_valid = 0;
            free(cached_png);
            cached_png = NULL;
            cached_png_size = 0;
        } else if (key == KEY_ORIG) {
            view = (view == VIEW_ORIG) ? VIEW_QUANT : VIEW_ORIG;
            need_draw = 1;
        } else if (key == KEY_HEATMAP) {
            view = (view == VIEW_HEATMAP) ? VIEW_QUANT : VIEW_HEATMAP;
            need_draw = 1;
        } else if (key == KEY_EXACT || key == KEY_SAVE) {
            if (!exact_valid) {
                uint8_t *full_idx = (uint8_t *)malloc(width * height);
                if (!full_idx) {
                    snprintf(status_msg, sizeof(status_msg), "out of memory encoding full image");
                    need_draw = 1;
                    continue;
                }
                kmc_status st = kmc_remap(pixels, width, height, 4, &pal,
                                          opts.alpha_threshold, opts.dither, full_idx);
                if (st != KMC_OK) {
                    snprintf(status_msg, sizeof(status_msg), "full-res remap failed (status %d)", (int)st);
                } else {
                    unsigned err = kmc_encode_png8(full_idx, width, height, &pal,
                                                   &cached_png, &cached_png_size);
                    if (err == 0) {
                        kmc_evaluate(pixels, width, height, 4, &pal,
                                     opts.alpha_threshold, full_idx, &cached_metrics);
                        exact_valid = 1;
                    } else {
                        snprintf(status_msg, sizeof(status_msg), "png encode error: %s",
                                 lodepng_error_text(err));
                    }
                }
                free(full_idx);
            }

            if (key == KEY_SAVE && exact_valid) {
                char out_path[512];
                if (!kmc_tui_build_save_path(in_path, opts.k, opts.dither, out_path, sizeof(out_path))) {
                    snprintf(status_msg, sizeof(status_msg), "could not build non-destructive save path");
                } else {
                    unsigned err = kmc_write_png_file(out_path, cached_png, cached_png_size);
                    if (err == 0) {
                        snprintf(status_msg, sizeof(status_msg), "saved %.200s (%.1f KB)",
                                 out_path, (double)cached_png_size / 1024.0);
                    } else {
                        snprintf(status_msg, sizeof(status_msg), "save failed: %s",
                                 lodepng_error_text(err));
                    }
                }
            }
            need_draw = 1;
        }
    }

    restore_terminal();
    free(cached_png);
    free(preview_rgba);
    free(preview_idx);
    free(sb.data);
    return rc;
}
