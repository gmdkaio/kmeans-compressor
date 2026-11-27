#define _POSIX_C_SOURCE 200809L

#include "viz.h"
#include "font_jbmono.h"
#include "lodepng.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define VIZ_W 1280
#define VIZ_H 720

typedef struct {
    uint8_t *rgb;
    int w;
    int h;
} canvas;

static void set_px(canvas *c, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    size_t i = ((size_t)y * (size_t)c->w + (size_t)x) * 3;
    c->rgb[i + 0] = r;
    c->rgb[i + 1] = g;
    c->rgb[i + 2] = b;
}

static void blend_px(canvas *c, int x, int y, uint8_t r, uint8_t g, uint8_t b, float alpha) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    size_t i = ((size_t)y * (size_t)c->w + (size_t)x) * 3;
    float inv = 1.0f - alpha;
    c->rgb[i + 0] = (uint8_t)(c->rgb[i + 0] * inv + r * alpha);
    c->rgb[i + 1] = (uint8_t)(c->rgb[i + 1] * inv + g * alpha);
    c->rgb[i + 2] = (uint8_t)(c->rgb[i + 2] * inv + b * alpha);
}

static void fill_rect(canvas *c, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    for (int py = y; py < y + h; py++) {
        for (int px = x; px < x + w; px++) {
            set_px(c, px, py, r, g, b);
        }
    }
}

static void stroke_rect(canvas *c, int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    for (int px = x; px < x + w; px++) {
        set_px(c, px, y, r, g, b);
        set_px(c, px, y + h - 1, r, g, b);
    }
    for (int py = y; py < y + h; py++) {
        set_px(c, x, py, r, g, b);
        set_px(c, x + w - 1, py, r, g, b);
    }
}

/* Bresenham integer line drawing with alpha blending. */
static void draw_line(canvas *c, int x0, int y0, int x1, int y1,
                      uint8_t r, uint8_t g, uint8_t b, float alpha) {
    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        blend_px(c, x0, y0, r, g, b, alpha);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_disc(canvas *c, int cx, int cy, int rad, uint8_t r, uint8_t g, uint8_t b) {
    int r2 = rad * rad;
    for (int dy = -rad; dy <= rad; dy++) {
        for (int dx = -rad; dx <= rad; dx++) {
            if (dx * dx + dy * dy <= r2) {
                set_px(c, cx + dx, cy + dy, r, g, b);
            }
        }
    }
}

static void draw_ring(canvas *c, int cx, int cy, int r_in, int r_out, uint8_t r, uint8_t g, uint8_t b) {
    int in2 = r_in * r_in;
    int out2 = r_out * r_out;
    for (int dy = -r_out; dy <= r_out; dy++) {
        for (int dx = -r_out; dx <= r_out; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 >= in2 && d2 <= out2) {
                set_px(c, cx + dx, cy + dy, r, g, b);
            }
        }
    }
}

/* Anti-aliased JetBrains Mono text renderer using baked alpha coverage masks. */
static void draw_text_atlas(canvas *c, int x, int y,
                            uint8_t r, uint8_t g, uint8_t b,
                            const char *s, int cw, int ch, const uint8_t *atlas) {
    int cx = x;
    for (; *s; s++) {
        unsigned char uc = (unsigned char)*s;
        if (uc >= 32 && uc <= 126) {
            const uint8_t *glyph = atlas + (size_t)(uc - 32) * (size_t)(cw * ch);
            for (int gy = 0; gy < ch; gy++) {
                for (int gx = 0; gx < cw; gx++) {
                    uint8_t cov = glyph[gy * cw + gx];
                    if (cov > 0) {
                        blend_px(c, cx + gx, y + gy, r, g, b, (float)cov / 255.0f);
                    }
                }
            }
        }
        cx += cw;
    }
}

static void draw_text_sm(canvas *c, int x, int y, uint8_t r, uint8_t g, uint8_t b, const char *s) {
    draw_text_atlas(c, x, y, r, g, b, s, KMC_FONT_SM_W, KMC_FONT_SM_H, &KMC_FONT_SM_DATA[0][0]);
}

static void draw_text_lg(canvas *c, int x, int y, uint8_t r, uint8_t g, uint8_t b, const char *s) {
    draw_text_atlas(c, x, y, r, g, b, s, KMC_FONT_LG_W, KMC_FONT_LG_H, &KMC_FONT_LG_DATA[0][0]);
}

/* Inferno-like perceptual color ramp mapping Oklab dE in [0.0, 0.14] to RGB. */
kmc_rgba kmc_viz_heatmap_color(float oklab_de) {
    static const uint8_t stops[5][3] = {
        {  14,  16,  28 }, /* 0.000: near-zero error (dark navy) */
        {  88,  24, 118 }, /* 0.035: mild error (violet) */
        { 196,  58,  78 }, /* 0.070: noticeable error (crimson) */
        { 248, 149,  64 }, /* 0.105: strong error (amber) */
        { 252, 255, 164 }  /* 0.140+: high error (bright yellow) */
    };
    float t = oklab_de / 0.14f;
    if (t <= 0.0f) {
        return (kmc_rgba){ stops[0][0], stops[0][1], stops[0][2], 255 };
    }
    if (t >= 1.0f) {
        return (kmc_rgba){ stops[4][0], stops[4][1], stops[4][2], 255 };
    }
    float scaled = t * 4.0f;
    int idx = (int)scaled;
    if (idx >= 4) idx = 3;
    float frac = scaled - (float)idx;

    kmc_rgba out;
    out.r = (uint8_t)(stops[idx][0] + (stops[idx + 1][0] - stops[idx][0]) * frac + 0.5f);
    out.g = (uint8_t)(stops[idx][1] + (stops[idx + 1][1] - stops[idx][1]) * frac + 0.5f);
    out.b = (uint8_t)(stops[idx][2] + (stops[idx + 1][2] - stops[idx][2]) * frac + 0.5f);
    out.a = 255;
    return out;
}

/* Premultiplied-alpha box downscale into a 4-channel RGBA buffer. */
static void downscale_to_rgba(const uint8_t *src, size_t sw, size_t sh, int ch,
                              uint8_t *dst, size_t dw, size_t dh) {
    for (size_t dy = 0; dy < dh; dy++) {
        size_t y0 = (dy * sh) / dh;
        size_t y1 = ((dy + 1) * sh) / dh;
        if (y1 <= y0) y1 = y0 + 1;
        for (size_t dx = 0; dx < dw; dx++) {
            size_t x0 = (dx * sw) / dw;
            size_t x1 = ((dx + 1) * sw) / dw;
            if (x1 <= x0) x1 = x0 + 1;

            uint64_t sr = 0, sg = 0, sb = 0, sa = 0, area = 0;
            for (size_t sy = y0; sy < y1; sy++) {
                const uint8_t *row = src + sy * sw * (size_t)ch;
                for (size_t sx = x0; sx < x1; sx++) {
                    const uint8_t *p = row + sx * (size_t)ch;
                    uint64_t a = (ch == 4) ? p[3] : 255;
                    sr += (uint64_t)p[0] * a;
                    sg += (uint64_t)p[1] * a;
                    sb += (uint64_t)p[2] * a;
                    sa += a;
                    area++;
                }
            }
            uint8_t *out = dst + (dy * dw + dx) * 4;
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

static void fit_box(size_t src_w, size_t src_h, int max_w, int max_h, int *out_w, int *out_h) {
    double sx = (double)max_w / (double)src_w;
    double sy = (double)max_h / (double)src_h;
    double sc = (sx < sy) ? sx : sy;
    int w = (int)((double)src_w * sc);
    int h = (int)((double)src_h * sc);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *out_w = w;
    *out_h = h;
}

typedef struct {
    const char *out_dir;
    char *path_buf;
    size_t path_cap;
    int target_k;
    int has_transparency;
    uint8_t alpha_threshold;
    int dither;
    int frame_idx;
    int failed;

    /* Downscaled RGBA previews for fast frame rendering */
    uint8_t *main_rgba;
    uint8_t *main_idx;
    int main_w, main_h;

    uint8_t *heat_rgba;
    kmc_oklab *heat_lab;
    uint8_t *heat_idx;
    int heat_w, heat_h;

    /* Oklab (a, b) plot bounds computed once from the subsample */
    int bounds_ready;
    float a_min, a_max, b_min, b_max;

    /* Last seed state so early stop (unique_colors < K) never skips final pin frame */
    int last_seed_step;
    int last_seed_rendered;

    /* Centroid motion trails across Lloyd steps (heap-allocated to max_iters + 2) */
    kmc_oklab (*trails)[KMC_MAX_COLORS];
    int trail_len;
    int trail_cap;

    /* Error curve history across frames */
    float *de_hist;
    int de_hist_len;
    int de_hist_cap;

    canvas cv;
} viz_ctx;

static int map_a(const viz_ctx *ctx, float a, int px, int pw) {
    float t = (a - ctx->a_min) / (ctx->a_max - ctx->a_min);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return px + (int)(t * (float)(pw - 1) + 0.5f);
}

static int map_b(const viz_ctx *ctx, float b, int py, int ph) {
    /* +b (yellow) goes upward on screen; -b (blue) goes downward. */
    float t = (b - ctx->b_min) / (ctx->b_max - ctx->b_min);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return py + (ph - 1) - (int)(t * (float)(ph - 1) + 0.5f);
}

static void build_temp_palette(const kmc_oklab *centroids, int k,
                               int has_transparency, kmc_palette *pal) {
    memset(pal, 0, sizeof(*pal));
    int start = 0;
    if (has_transparency) {
        pal->colors[0] = (kmc_rgba){ 0, 0, 0, 0 };
        pal->has_transparency = 1;
        start = 1;
    }
    for (int i = 0; i < k && (start + i) < KMC_MAX_COLORS; i++) {
        pal->colors[start + i] = kmc_oklab_to_rgb(centroids[i]);
    }
    pal->count = start + k;
    if (pal->count > KMC_MAX_COLORS) {
        pal->count = KMC_MAX_COLORS;
    }
}

static void sort_palette_copy(const kmc_oklab *centroids, int k, kmc_rgba out[KMC_MAX_COLORS]) {
    kmc_oklab tmp[KMC_MAX_COLORS];
    memcpy(tmp, centroids, (size_t)k * sizeof(kmc_oklab));
    for (int i = 1; i < k; i++) {
        kmc_oklab key = tmp[i];
        int j = i - 1;
        while (j >= 0 && tmp[j].L > key.L) {
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }
    for (int i = 0; i < k; i++) {
        out[i] = kmc_oklab_to_rgb(tmp[i]);
    }
}

static int should_emit_seed_frame(int step, int target_k) {
    if (target_k <= 24) return 1;
    if (step <= 4 || step == target_k) return 1;
    int stride = (target_k + 15) / 16;
    return (step % stride) == 0;
}

static void save_frame_png(viz_ctx *ctx) {
    int n = snprintf(ctx->path_buf, ctx->path_cap, "%s/frame_%03d.png",
                     ctx->out_dir, ctx->frame_idx);
    if (n < 0 || (size_t)n >= ctx->path_cap) {
        ctx->failed = 1;
        return;
    }
    if (lodepng_encode24_file(ctx->path_buf, ctx->cv.rgb, VIZ_W, VIZ_H) != 0) {
        ctx->failed = 1;
        return;
    }
    ctx->frame_idx++;
}

static void render_viz_frame(viz_ctx *ctx, const kmc_trace_event *ev) {
    canvas *c = &ctx->cv;
    fill_rect(c, 0, 0, VIZ_W, VIZ_H, 19, 22, 29);

    kmc_palette step_pal;
    build_temp_palette(ev->centroids, ev->k, ctx->has_transparency, &step_pal);

    int use_dither = (ev->stage == KMC_STAGE_LLOYD) ? ctx->dither : 0;
    kmc_remap(ctx->main_rgba, (size_t)ctx->main_w, (size_t)ctx->main_h, 4,
              &step_pal, ctx->alpha_threshold, use_dither, ctx->main_idx);
    kmc_metrics m;
    kmc_evaluate(ctx->main_rgba, (size_t)ctx->main_w, (size_t)ctx->main_h, 4,
                 &step_pal, ctx->alpha_threshold, ctx->main_idx, &m);

    if (ctx->de_hist_len < ctx->de_hist_cap) {
        ctx->de_hist[ctx->de_hist_len++] = (float)m.mean_oklab_de;
    }

    /* Header bar */
    fill_rect(c, 0, 0, VIZ_W, 48, 26, 30, 40);
    fill_rect(c, 0, 48, VIZ_W, 1, 46, 53, 68);

    char hdr_left[128];
    if (ev->stage == KMC_STAGE_SEED) {
        snprintf(hdr_left, sizeof(hdr_left),
                 "Stage 1/2: K-Means++ Seeding  (pin %02d/%02d)", ev->step, ctx->target_k);
        draw_text_lg(c, 24, 14, 248, 196, 92, hdr_left);
    } else {
        snprintf(hdr_left, sizeof(hdr_left),
                 "Stage 2/2: Lloyd Refinement  (iter %02d)", ev->step);
        draw_text_lg(c, 24, 14, 97, 218, 251, hdr_left);
    }

    char hdr_right[128];
    if (isinf(m.psnr_db)) {
        snprintf(hdr_right, sizeof(hdr_right),
                 "K=%d | shift %.4f | dE 0.0000 | PSNR inf dB",
                 step_pal.count, ev->max_shift);
    } else {
        snprintf(hdr_right, sizeof(hdr_right),
                 "K=%d | shift %.4f | dE %.4f | PSNR %.1f dB",
                 step_pal.count, ev->max_shift, m.mean_oklab_de, m.psnr_db);
    }
    int right_w = (int)strlen(hdr_right) * KMC_FONT_LG_W;
    draw_text_lg(c, VIZ_W - 24 - right_w, 14, 220, 228, 240, hdr_right);

    /* Panel 1 (Top-Left): Quantized Image (720 x 405 box at x=24, y=60) */
    const int p1_x = 24, p1_y = 60, p1_w = 720, p1_h = 405;
    fill_rect(c, p1_x, p1_y, p1_w, p1_h, 13, 15, 21);
    int img_ox = p1_x + (p1_w - ctx->main_w) / 2;
    int img_oy = p1_y + (p1_h - ctx->main_h) / 2;
    for (int y = 0; y < ctx->main_h; y++) {
        for (int x = 0; x < ctx->main_w; x++) {
            uint8_t idx = ctx->main_idx[(size_t)y * (size_t)ctx->main_w + (size_t)x];
            kmc_rgba col = step_pal.colors[idx];
            if (col.a == 0) {
                uint8_t chk = (((x / 8) + (y / 8)) & 1) ? 48 : 34;
                set_px(c, img_ox + x, img_oy + y, chk, chk, chk);
            } else {
                set_px(c, img_ox + x, img_oy + y, col.r, col.g, col.b);
            }
        }
    }
    stroke_rect(c, p1_x, p1_y, p1_w, p1_h, 46, 53, 68);

    /* Panel 2 (Bottom-Left): Oklab dE Error Heatmap (348 x 162 at x=24, y=478) */
    const int p2_x = 24, p2_y = 478, p2_w = 348, p2_h = 162;
    fill_rect(c, p2_x, p2_y, p2_w, p2_h, 13, 15, 21);
    draw_text_sm(c, p2_x + 10, p2_y + 6, 165, 178, 198, "Oklab error heatmap (bright = higher dE)");
    kmc_remap(ctx->heat_rgba, (size_t)ctx->heat_w, (size_t)ctx->heat_h, 4,
              &step_pal, ctx->alpha_threshold, 0, ctx->heat_idx);
    kmc_oklab pal_lab[KMC_MAX_COLORS];
    for (int i = 0; i < step_pal.count; i++) {
        kmc_rgba col = step_pal.colors[i];
        pal_lab[i] = kmc_rgb_to_oklab(col.r, col.g, col.b);
    }
    int hx0 = p2_x + (p2_w - ctx->heat_w) / 2;
    int hy0 = p2_y + 24 + (p2_h - 28 - ctx->heat_h) / 2;
    for (int y = 0; y < ctx->heat_h; y++) {
        for (int x = 0; x < ctx->heat_w; x++) {
            size_t idx = (size_t)y * (size_t)ctx->heat_w + (size_t)x;
            uint8_t pidx = ctx->heat_idx[idx];
            if (step_pal.has_transparency && pidx == 0) {
                set_px(c, hx0 + x, hy0 + y, 14, 16, 28);
            } else {
                float de = sqrtf(kmc_oklab_dist2(ctx->heat_lab[idx], pal_lab[pidx]));
                kmc_rgba hc = kmc_viz_heatmap_color(de);
                set_px(c, hx0 + x, hy0 + y, hc.r, hc.g, hc.b);
            }
        }
    }
    stroke_rect(c, p2_x, p2_y, p2_w, p2_h, 46, 53, 68);

    /* Panel 3 (Bottom-Mid): Mean Oklab dE Convergence Graph (356 x 162 at x=388, y=478) */
    const int p3_x = 388, p3_y = 478, p3_w = 356, p3_h = 162;
    fill_rect(c, p3_x, p3_y, p3_w, p3_h, 13, 15, 21);
    draw_text_sm(c, p3_x + 10, p3_y + 6, 165, 178, 198, "Mean Oklab dE convergence");
    int gx = p3_x + 14, gy = p3_y + 28, gw = p3_w - 28, gh = p3_h - 40;
    for (int g = 0; g <= 3; g++) {
        int ly = gy + (gh * g) / 3;
        draw_line(c, gx, ly, gx + gw, ly, 40, 46, 58, 1.0f);
    }
    float y_max = (ctx->de_hist_len > 0) ? (ctx->de_hist[0] * 1.1f) : 0.05f;
    if (y_max < 0.05f) y_max = 0.05f;
    int max_pts = (ctx->de_hist_len > 1) ? ctx->de_hist_len : 2;
    for (int i = 1; i < ctx->de_hist_len; i++) {
        int x0 = gx + ((i - 1) * (gw - 1)) / (max_pts - 1);
        int x1 = gx + (i * (gw - 1)) / (max_pts - 1);
        float t0 = ctx->de_hist[i - 1] / y_max;
        float t1 = ctx->de_hist[i] / y_max;
        if (t0 > 1.0f) t0 = 1.0f;
        if (t1 > 1.0f) t1 = 1.0f;
        int y0 = gy + gh - 1 - (int)(t0 * (float)(gh - 1));
        int y1 = gy + gh - 1 - (int)(t1 * (float)(gh - 1));
        draw_line(c, x0, y0, x1, y1, 97, 218, 251, 1.0f);
        draw_line(c, x0, y0 + 1, x1, y1 + 1, 97, 218, 251, 0.7f);
    }
    if (ctx->de_hist_len > 0) {
        int last = ctx->de_hist_len - 1;
        int lx = (max_pts > 1) ? (gx + (last * (gw - 1)) / (max_pts - 1)) : gx;
        float lt = ctx->de_hist[last] / y_max;
        if (lt > 1.0f) lt = 1.0f;
        int ly = gy + gh - 1 - (int)(lt * (float)(gh - 1));
        draw_disc(c, lx, ly, 3, 255, 255, 255);
    }
    stroke_rect(c, p3_x, p3_y, p3_w, p3_h, 46, 53, 68);

    /* Panel 4 (Right): 2D Oklab (a, b) Cluster Scatter + Centroid Trails (496 x 580 at x=760, y=60) */
    const int p4_x = 760, p4_y = 60, p4_w = 496, p4_h = 580;
    fill_rect(c, p4_x, p4_y, p4_w, p4_h, 13, 15, 21);
    draw_text_sm(c, p4_x + 12, p4_y + 8, 165, 178, 198, "Oklab (a, b) color cloud + centroid trails");

    int sx = p4_x + 22, sy = p4_y + 34, sw = p4_w - 44, sh = p4_h - 60;
    int ax0 = map_a(ctx, 0.0f, sx, sw);
    int by0 = map_b(ctx, 0.0f, sy, sh);
    draw_line(c, sx, by0, sx + sw, by0, 44, 52, 66, 1.0f);
    draw_line(c, ax0, sy, ax0, sy + sh, 44, 52, 66, 1.0f);
    draw_text_sm(c, sx + 4, by0 - 17, 110, 185, 135, "-a green");
    draw_text_sm(c, sx + sw - 46, by0 - 17, 220, 115, 115, "+a red");
    draw_text_sm(c, ax0 + 8, sy + 2, 230, 205, 110, "+b yellow");
    draw_text_sm(c, ax0 + 8, sy + sh - 16, 110, 160, 235, "-b blue");

    int opaque_start = step_pal.has_transparency ? 1 : 0;
    for (size_t i = 0; i < ev->sample_count; i++) {
        kmc_oklab pt = ev->samples[i];
        int px = map_a(ctx, pt.a, sx, sw);
        int py = map_b(ctx, pt.b, sy, sh);
        kmc_rgba col;
        float alpha;
        if (ev->assignments) {
            col = step_pal.colors[opaque_start + ev->assignments[i]];
            alpha = 0.65f;
        } else {
            col = kmc_oklab_to_rgb(pt);
            alpha = 0.45f;
        }
        blend_px(c, px, py, col.r, col.g, col.b, alpha);
        blend_px(c, px + 1, py, col.r, col.g, col.b, alpha * 0.7f);
        blend_px(c, px, py + 1, col.r, col.g, col.b, alpha * 0.7f);
    }

    if (ctx->trail_len >= 2) {
        for (int ci = 0; ci < ev->k; ci++) {
            for (int t = 1; t < ctx->trail_len; t++) {
                int x0 = map_a(ctx, ctx->trails[t - 1][ci].a, sx, sw);
                int y0 = map_b(ctx, ctx->trails[t - 1][ci].b, sy, sh);
                int x1 = map_a(ctx, ctx->trails[t][ci].a, sx, sw);
                int y1 = map_b(ctx, ctx->trails[t][ci].b, sy, sh);
                draw_line(c, x0, y0, x1, y1, 255, 255, 255, 0.75f);
            }
        }
    }

    for (int ci = 0; ci < ev->k; ci++) {
        int px = map_a(ctx, ev->centroids[ci].a, sx, sw);
        int py = map_b(ctx, ev->centroids[ci].b, sy, sh);
        kmc_rgba col = step_pal.colors[opaque_start + ci];
        int is_newest = (ev->stage == KMC_STAGE_SEED && ci == ev->k - 1);
        int rad = is_newest ? 8 : 5;
        draw_disc(c, px, py, rad, col.r, col.g, col.b);
        if (is_newest) {
            draw_ring(c, px, py, rad, rad + 2, 248, 196, 92);
        } else {
            draw_ring(c, px, py, rad, rad + 1, 240, 245, 255);
        }
    }
    stroke_rect(c, p4_x, p4_y, p4_w, p4_h, 46, 53, 68);

    /* Bottom Sorted Palette Bar (1232 x 44 at x=24, y=656) */
    const int pb_x = 24, pb_y = 656, pb_w = 1232, pb_h = 44;
    kmc_rgba sorted_cols[KMC_MAX_COLORS];
    sort_palette_copy(ev->centroids, ev->k, sorted_cols);
    for (int i = 0; i < ev->k; i++) {
        int x0 = pb_x + (i * pb_w) / ev->k;
        int x1 = pb_x + ((i + 1) * pb_w) / ev->k;
        fill_rect(c, x0, pb_y, x1 - x0, pb_h,
                  sorted_cols[i].r, sorted_cols[i].g, sorted_cols[i].b);
    }
    stroke_rect(c, pb_x, pb_y, pb_w, pb_h, 46, 53, 68);

    save_frame_png(ctx);
}

static void render_all_transparent_frame(viz_ctx *ctx) {
    canvas *c = &ctx->cv;
    fill_rect(c, 0, 0, VIZ_W, VIZ_H, 19, 22, 29);
    fill_rect(c, 0, 0, VIZ_W, 48, 26, 30, 40);
    fill_rect(c, 0, 48, VIZ_W, 1, 46, 53, 68);
    draw_text_lg(c, 24, 14, 97, 218, 251, "Fully transparent image (1 tRNS slot, 0 opaque pixels)");

    const int p1_x = 24, p1_y = 60, p1_w = 1232, p1_h = 620;
    fill_rect(c, p1_x, p1_y, p1_w, p1_h, 13, 15, 21);
    int img_ox = p1_x + (p1_w - ctx->main_w) / 2;
    int img_oy = p1_y + (p1_h - ctx->main_h) / 2;
    for (int y = 0; y < ctx->main_h; y++) {
        for (int x = 0; x < ctx->main_w; x++) {
            uint8_t chk = (((x / 8) + (y / 8)) & 1) ? 48 : 34;
            set_px(c, img_ox + x, img_oy + y, chk, chk, chk);
        }
    }
    stroke_rect(c, p1_x, p1_y, p1_w, p1_h, 46, 53, 68);
    save_frame_png(ctx);
}

static void on_viz_trace(const kmc_trace_event *ev, void *user) {
    viz_ctx *ctx = (viz_ctx *)user;
    if (ctx->failed) return;

    if (!ctx->bounds_ready) {
        float amin = ev->samples[0].a, amax = amin;
        float bmin = ev->samples[0].b, bmax = bmin;
        for (size_t i = 1; i < ev->sample_count; i++) {
            if (ev->samples[i].a < amin) amin = ev->samples[i].a;
            if (ev->samples[i].a > amax) amax = ev->samples[i].a;
            if (ev->samples[i].b < bmin) bmin = ev->samples[i].b;
            if (ev->samples[i].b > bmax) bmax = ev->samples[i].b;
        }
        if (amin > -0.04f) amin = -0.04f;
        if (amax <  0.04f) amax =  0.04f;
        if (bmin > -0.04f) bmin = -0.04f;
        if (bmax <  0.04f) bmax =  0.04f;
        float span_a = amax - amin;
        float span_b = bmax - bmin;
        float span = (span_a > span_b ? span_a : span_b) * 1.18f;
        float ca = 0.5f * (amin + amax);
        float cb = 0.5f * (bmin + bmax);
        ctx->a_min = ca - 0.5f * span;
        ctx->a_max = ca + 0.5f * span;
        ctx->b_min = cb - 0.5f * span;
        ctx->b_max = cb + 0.5f * span;
        ctx->bounds_ready = 1;
    }

    if (ev->stage == KMC_STAGE_SEED) {
        /* Always keep trails[0] updated with the latest seed positions so early stop works. */
        memcpy(ctx->trails[0], ev->centroids, (size_t)ev->k * sizeof(kmc_oklab));
        ctx->trail_len = 1;
        ctx->last_seed_step = ev->step;
        if (!should_emit_seed_frame(ev->step, ctx->target_k)) {
            return;
        }
        ctx->last_seed_rendered = ev->step;
    } else if (ev->stage == KMC_STAGE_LLOYD) {
        /* If early seeding stopped before hitting a stride boundary, emit that final pin first. */
        if (ev->step == 1 && ctx->last_seed_step > 0 && ctx->last_seed_rendered < ctx->last_seed_step) {
            ctx->target_k = ctx->last_seed_step;
            kmc_trace_event final_seed = {
                KMC_STAGE_SEED, ctx->last_seed_step, ctx->last_seed_step,
                ctx->trails[0], ev->samples, NULL, ev->sample_count, 0.0f
            };
            render_viz_frame(ctx, &final_seed);
            ctx->last_seed_rendered = ctx->last_seed_step;
            if (ctx->failed) return;
        }
        if (ctx->trail_len < ctx->trail_cap) {
            memcpy(ctx->trails[ctx->trail_len], ev->centroids, (size_t)ev->k * sizeof(kmc_oklab));
            ctx->trail_len++;
        }
    }

    render_viz_frame(ctx, ev);
}

kmc_status kmc_viz_export_trace(const uint8_t *pixels,
                                size_t width,
                                size_t height,
                                int channels,
                                const kmc_options *opts,
                                const char *out_dir,
                                kmc_palette *out_palette,
                                int *out_frame_count) {
    if (!pixels || !opts || !out_dir || !out_dir[0] || !out_palette) {
        return KMC_ERR_INVALID_ARG;
    }
    if (channels != 3 && channels != 4) {
        return KMC_ERR_INVALID_ARG;
    }
    if (width == 0 || height == 0 || width > SIZE_MAX / height / (size_t)channels) {
        return KMC_ERR_INVALID_ARG;
    }
    if (opts->k < KMC_MIN_COLORS || opts->k > KMC_MAX_COLORS) {
        return KMC_ERR_INVALID_ARG;
    }
    if (opts->max_iters < 0 || opts->max_samples < 0) {
        return KMC_ERR_INVALID_ARG;
    }
    if (mkdir(out_dir, 0755) != 0 && errno != EEXIST) {
        return KMC_ERR_INVALID_ARG;
    }

    int has_transparency = 0;
    if (channels == 4 && opts->alpha_threshold > 0) {
        size_t total = width * height;
        for (size_t i = 0; i < total; i++) {
            if (pixels[i * 4 + 3] < opts->alpha_threshold) {
                has_transparency = 1;
                break;
            }
        }
    }

    int max_iters = (opts->max_iters > 0) ? opts->max_iters : 20;
    viz_ctx *ctx = (viz_ctx *)calloc(1, sizeof(*ctx));
    if (!ctx) return KMC_ERR_ALLOC;

    ctx->out_dir = out_dir;
    ctx->path_cap = strlen(out_dir) + 32;
    ctx->path_buf = (char *)malloc(ctx->path_cap);
    ctx->has_transparency = has_transparency;
    ctx->alpha_threshold = opts->alpha_threshold;
    ctx->target_k = has_transparency ? (opts->k - 1) : opts->k;
    ctx->dither = opts->dither;
    ctx->trail_cap = max_iters + 2;
    ctx->de_hist_cap = ctx->target_k + max_iters + 4;
    ctx->trails = (kmc_oklab (*)[KMC_MAX_COLORS])malloc((size_t)ctx->trail_cap * sizeof(*ctx->trails));
    ctx->de_hist = (float *)malloc((size_t)ctx->de_hist_cap * sizeof(*ctx->de_hist));

    ctx->cv.w = VIZ_W;
    ctx->cv.h = VIZ_H;
    ctx->cv.rgb = (uint8_t *)malloc((size_t)VIZ_W * (size_t)VIZ_H * 3);

    fit_box(width, height, 716, 401, &ctx->main_w, &ctx->main_h);
    fit_box(width, height, 336, 132, &ctx->heat_w, &ctx->heat_h);

    ctx->main_rgba = (uint8_t *)malloc((size_t)ctx->main_w * (size_t)ctx->main_h * 4);
    ctx->main_idx = (uint8_t *)malloc((size_t)ctx->main_w * (size_t)ctx->main_h);
    ctx->heat_rgba = (uint8_t *)malloc((size_t)ctx->heat_w * (size_t)ctx->heat_h * 4);
    ctx->heat_lab = (kmc_oklab *)malloc((size_t)ctx->heat_w * (size_t)ctx->heat_h * sizeof(kmc_oklab));
    ctx->heat_idx = (uint8_t *)malloc((size_t)ctx->heat_w * (size_t)ctx->heat_h);

    if (!ctx->path_buf || !ctx->trails || !ctx->de_hist || !ctx->cv.rgb ||
        !ctx->main_rgba || !ctx->main_idx || !ctx->heat_rgba ||
        !ctx->heat_lab || !ctx->heat_idx) {
        free(ctx->path_buf);
        free(ctx->trails);
        free(ctx->de_hist);
        free(ctx->cv.rgb);
        free(ctx->main_rgba);
        free(ctx->main_idx);
        free(ctx->heat_rgba);
        free(ctx->heat_lab);
        free(ctx->heat_idx);
        free(ctx);
        return KMC_ERR_ALLOC;
    }

    downscale_to_rgba(pixels, width, height, channels,
                      ctx->main_rgba, (size_t)ctx->main_w, (size_t)ctx->main_h);
    downscale_to_rgba(pixels, width, height, channels,
                      ctx->heat_rgba, (size_t)ctx->heat_w, (size_t)ctx->heat_h);
    for (size_t i = 0; i < (size_t)ctx->heat_w * (size_t)ctx->heat_h; i++) {
        ctx->heat_lab[i] = kmc_rgb_to_oklab(ctx->heat_rgba[i * 4 + 0],
                                            ctx->heat_rgba[i * 4 + 1],
                                            ctx->heat_rgba[i * 4 + 2]);
    }

    kmc_status st = kmc_fit_trace(pixels, width, height, channels, opts, out_palette,
                                  on_viz_trace, ctx);
    if (st == KMC_OK && ctx->frame_idx == 0 && !ctx->failed) {
        render_all_transparent_frame(ctx);
    }
    if (out_frame_count) {
        *out_frame_count = ctx->frame_idx;
    }
    int failed = ctx->failed;

    free(ctx->path_buf);
    free(ctx->trails);
    free(ctx->de_hist);
    free(ctx->cv.rgb);
    free(ctx->main_rgba);
    free(ctx->main_idx);
    free(ctx->heat_rgba);
    free(ctx->heat_lab);
    free(ctx->heat_idx);
    free(ctx);

    if (st != KMC_OK) return st;
    return failed ? KMC_ERR_INVALID_ARG : KMC_OK;
}
