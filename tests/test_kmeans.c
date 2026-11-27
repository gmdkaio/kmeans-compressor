#define _POSIX_C_SOURCE 200809L

#include "kmeans.h"
#include "png_io.h"
#include "tui.h"
#include "viz.h"
#include "lodepng.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        failures++; \
    } \
} while (0)

static void test_oklab_anchors(void) {
    kmc_oklab black = kmc_rgb_to_oklab(0, 0, 0);
    CHECK(fabsf(black.L) < 1e-5f && fabsf(black.a) < 1e-5f && fabsf(black.b) < 1e-5f,
          "black maps to (0, 0, 0)");

    kmc_oklab white = kmc_rgb_to_oklab(255, 255, 255);
    CHECK(fabsf(white.L - 1.0f) < 1e-4f && fabsf(white.a) < 1e-4f && fabsf(white.b) < 1e-4f,
          "white maps to (1, 0, 0)");

    float prev_L = -1.0f;
    for (int v = 0; v <= 255; v++) {
        kmc_oklab g = kmc_rgb_to_oklab((uint8_t)v, (uint8_t)v, (uint8_t)v);
        CHECK(fabsf(g.a) < 1e-4f && fabsf(g.b) < 1e-4f, "grays are achromatic");
        CHECK(g.L > prev_L, "gray lightness strictly increases");
        prev_L = g.L;
    }

    kmc_oklab red = kmc_rgb_to_oklab(255, 0, 0);
    kmc_oklab green = kmc_rgb_to_oklab(0, 255, 0);
    kmc_oklab blue = kmc_rgb_to_oklab(0, 0, 255);
    kmc_oklab yellow = kmc_rgb_to_oklab(255, 255, 0);

    CHECK(red.a > 0.1f, "pure red has positive +a");
    CHECK(green.a < -0.1f, "pure green has negative -a");
    CHECK(blue.b < -0.1f, "pure blue has negative -b");
    CHECK(yellow.b > 0.1f, "pure yellow has positive +b");
    CHECK(green.L > red.L && red.L > blue.L, "perceptual lightness order: green > red > blue");
}

static void test_oklab_roundtrip(void) {
    int mismatches = 0;
    for (int r = 0; r <= 255; r += 5) {
        for (int g = 0; g <= 255; g += 5) {
            for (int b = 0; b <= 255; b += 5) {
                kmc_oklab lab = kmc_rgb_to_oklab((uint8_t)r, (uint8_t)g, (uint8_t)b);
                kmc_rgba out = kmc_oklab_to_rgb(lab);
                if (out.r != r || out.g != g || out.b != b || out.a != 255) {
                    mismatches++;
                }
            }
        }
    }
    CHECK(mismatches == 0, "all 52^3 grid colors round-trip RGB -> Oklab -> RGB with zero error");
}

static void test_oklab_clamping(void) {
    kmc_oklab too_bright = { 2.5f, 0.0f, 0.0f };
    kmc_rgba hi = kmc_oklab_to_rgb(too_bright);
    CHECK(hi.r == 255 && hi.g == 255 && hi.b == 255 && hi.a == 255, "over-bright neutral clamps to white");

    kmc_oklab too_dark = { -1.0f, 0.0f, 0.0f };
    kmc_rgba lo = kmc_oklab_to_rgb(too_dark);
    CHECK(lo.r == 0 && lo.g == 0 && lo.b == 0 && lo.a == 255, "under-dark neutral clamps to black");

    kmc_oklab wild_chroma = { 0.7f, 0.5f, 0.5f };
    kmc_rgba cl = kmc_oklab_to_rgb(wild_chroma);
    CHECK(cl.r == 255 && cl.b == 0 && cl.a == 255, "out-of-gamut chroma clamps channels safely");

    kmc_oklab a = kmc_rgb_to_oklab(10, 20, 30);
    kmc_oklab b = kmc_rgb_to_oklab(200, 100, 50);
    CHECK(kmc_oklab_dist2(a, a) == 0.0f, "zero distance to self");
    CHECK(fabsf(kmc_oklab_dist2(a, b) - kmc_oklab_dist2(b, a)) < 1e-6f, "distance is symmetric");
}

static void test_rng_determinism_and_range(void) {
    uint64_t s1 = 42;
    uint64_t s2 = 42;
    uint64_t s3 = 43;

    int same = 1;
    int diff = 0;
    for (int i = 0; i < 1000; i++) {
        uint64_t a = kmc_rng_next(&s1);
        uint64_t b = kmc_rng_next(&s2);
        uint64_t c = kmc_rng_next(&s3);
        if (a != b) {
            same = 0;
        }
        if (a != c) {
            diff = 1;
        }
    }
    CHECK(same == 1, "identical seeds produce identical sequence");
    CHECK(diff == 1, "different seeds diverge");

    uint64_t su = 12345;
    double sum = 0.0;
    int out_of_range = 0;
    const int N = 100000;
    for (int i = 0; i < N; i++) {
        double u = kmc_rng_unit(&su);
        if (u < 0.0 || u >= 1.0) {
            out_of_range++;
        }
        sum += u;
    }
    double mean = sum / (double)N;
    CHECK(out_of_range == 0, "all unit draws lie in [0.0, 1.0)");
    CHECK(mean > 0.49 && mean < 0.51, "unit draws mean is near 0.5");
}

static int palette_has_rgb(const kmc_palette *p, uint8_t r, uint8_t g, uint8_t b) {
    int start = p->has_transparency ? 1 : 0;
    for (int i = start; i < p->count; i++) {
        if (p->colors[i].r == r && p->colors[i].g == g && p->colors[i].b == b) {
            return 1;
        }
    }
    return 0;
}

static void test_fit_invalid_args(void) {
    uint8_t px[12] = { 0 };
    kmc_palette pal;
    kmc_options opts = kmc_default_options(4);

    CHECK(kmc_fit(NULL, 2, 2, 3, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects NULL pixels");
    CHECK(kmc_fit(px, 2, 2, 3, NULL, &pal) == KMC_ERR_INVALID_ARG, "rejects NULL opts");
    CHECK(kmc_fit(px, 2, 2, 3, &opts, NULL) == KMC_ERR_INVALID_ARG, "rejects NULL palette");
    CHECK(kmc_fit(px, 0, 2, 3, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects zero width");
    CHECK(kmc_fit(px, 2, 2, 2, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects channels=2");

    opts.k = 1;
    CHECK(kmc_fit(px, 2, 2, 3, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects k=1");
    opts.k = 257;
    CHECK(kmc_fit(px, 2, 2, 3, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects k=257");
}

static void test_fit_exact_four_colors(void) {
    const size_t w = 64, h = 64;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    CHECK(img != NULL, "alloc synthetic 4-color image");

    const uint8_t palette_src[4][3] = {
        { 220,  30,  30 },
        {  20, 180,  40 },
        {  30,  60, 230 },
        { 240, 220,  40 }
    };

    for (size_t i = 0; i < w * h; i++) {
        const uint8_t *c = palette_src[i % 4];
        img[i * 3 + 0] = c[0];
        img[i * 3 + 1] = c[1];
        img[i * 3 + 2] = c[2];
    }

    kmc_palette pal;
    kmc_options opts = kmc_default_options(4);
    CHECK(kmc_fit(img, w, h, 3, &opts, &pal) == KMC_OK, "fit k=4 succeeds");
    CHECK(pal.count == 4 && pal.has_transparency == 0, "recovers 4 opaque colors");
    for (int i = 0; i < 4; i++) {
        CHECK(palette_has_rgb(&pal, palette_src[i][0], palette_src[i][1], palette_src[i][2]),
              "exact source color present for k=4");
    }

    /* Requesting more colors than exist should shrink cleanly without duplicates. */
    opts = kmc_default_options(16);
    CHECK(kmc_fit(img, w, h, 3, &opts, &pal) == KMC_OK, "fit k=16 on 4-color image succeeds");
    CHECK(pal.count == 4, "unique_colors < k shrinks palette count to 4");
    for (int i = 0; i < 4; i++) {
        CHECK(palette_has_rgb(&pal, palette_src[i][0], palette_src[i][1], palette_src[i][2]),
              "exact source color present for k=16");
    }

    free(img);
}

static void test_fit_transparency(void) {
    const size_t w = 64, h = 64;
    uint8_t *img = (uint8_t *)malloc(w * h * 4);
    CHECK(img != NULL, "alloc RGBA image");

    const uint8_t src[3][3] = {
        { 250, 250, 250 },
        {  25,  25,  25 },
        { 200,  40, 120 }
    };

    for (size_t i = 0; i < w * h; i++) {
        if (i % 2 == 0) {
            img[i * 4 + 0] = 99;
            img[i * 4 + 1] = 88;
            img[i * 4 + 2] = 77;
            img[i * 4 + 3] = 0;
        } else {
            const uint8_t *c = src[(i / 2) % 3];
            img[i * 4 + 0] = c[0];
            img[i * 4 + 1] = c[1];
            img[i * 4 + 2] = c[2];
            img[i * 4 + 3] = 255;
        }
    }

    kmc_palette pal;
    kmc_options opts = kmc_default_options(4);
    CHECK(kmc_fit(img, w, h, 4, &opts, &pal) == KMC_OK, "fit RGBA image succeeds");
    CHECK(pal.has_transparency == 1, "detects transparency");
    CHECK(pal.count == 4, "1 transparent slot + 3 opaque colors");
    CHECK(pal.colors[0].a == 0, "index 0 is transparent");
    for (int i = 0; i < 3; i++) {
        CHECK(palette_has_rgb(&pal, src[i][0], src[i][1], src[i][2]),
              "opaque color recovered with transparent background");
    }

    /* Fully transparent image must not divide by zero. */
    memset(img, 0, w * h * 4);
    opts = kmc_default_options(8);
    CHECK(kmc_fit(img, w, h, 4, &opts, &pal) == KMC_OK, "fully transparent image succeeds");
    CHECK(pal.has_transparency == 1 && pal.count == 1 && pal.colors[0].a == 0,
          "fully transparent image produces single transparent entry");

    free(img);
}

static void test_fit_determinism(void) {
    const size_t w = 128, h = 128;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    CHECK(img != NULL, "alloc gradient image");

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t idx = (y * w + x) * 3;
            img[idx + 0] = (uint8_t)(x * 2);
            img[idx + 1] = (uint8_t)(y * 2);
            img[idx + 2] = (uint8_t)((x + y));
        }
    }

    kmc_options opts = kmc_default_options(16);
    opts.seed = 9999;

    kmc_palette p1, p2;
    CHECK(kmc_fit(img, w, h, 3, &opts, &p1) == KMC_OK, "first gradient fit succeeds");
    CHECK(kmc_fit(img, w, h, 3, &opts, &p2) == KMC_OK, "second gradient fit succeeds");
    CHECK(p1.count == 16, "gradient produces 16 distinct colors");
    CHECK(memcmp(&p1, &p2, sizeof(p1)) == 0, "same seed yields byte-identical palette");

    free(img);
}

static void test_remap_exact_vs_bruteforce(void) {
    const size_t w = 64, h = 64;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    uint8_t *indices = (uint8_t *)malloc(w * h);
    CHECK(img != NULL && indices != NULL, "alloc remap exactness buffers");

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t i = (y * w + x) * 3;
            img[i + 0] = (uint8_t)(x * 4);
            img[i + 1] = (uint8_t)(y * 4);
            img[i + 2] = (uint8_t)(((x * 3 + y * 5) ^ (x << 1)) & 255);
        }
    }

    kmc_options opts = kmc_default_options(64);
    kmc_palette pal;
    CHECK(kmc_fit(img, w, h, 3, &opts, &pal) == KMC_OK, "fit k=64 succeeds");
    CHECK(kmc_remap(img, w, h, 3, &pal, 128, 0, indices) == KMC_OK, "remap nearest succeeds");

    kmc_oklab pal_lab[KMC_MAX_COLORS];
    for (int c = 0; c < pal.count; c++) {
        pal_lab[c] = kmc_rgb_to_oklab(pal.colors[c].r, pal.colors[c].g, pal.colors[c].b);
    }

    int mismatches = 0;
    for (size_t i = 0; i < w * h; i++) {
        kmc_oklab px = kmc_rgb_to_oklab(img[i * 3 + 0], img[i * 3 + 1], img[i * 3 + 2]);
        float chosen_d = kmc_oklab_dist2(px, pal_lab[indices[i]]);
        float min_d = chosen_d;
        for (int c = 0; c < pal.count; c++) {
            float d = kmc_oklab_dist2(px, pal_lab[c]);
            if (d < min_d) {
                min_d = d;
            }
        }
        if (chosen_d > min_d + 1e-6f) {
            mismatches++;
        }
    }
    CHECK(mismatches == 0, "sorted-L pruning + cache matches exact brute-force nearest neighbor");

    free(img);
    free(indices);
}

static void test_remap_transparency_and_lossless(void) {
    const size_t w = 32, h = 32;
    uint8_t *img = (uint8_t *)malloc(w * h * 4);
    uint8_t *idx0 = (uint8_t *)malloc(w * h);
    uint8_t *idx1 = (uint8_t *)malloc(w * h);
    CHECK(img != NULL && idx0 != NULL && idx1 != NULL, "alloc alpha remap buffers");

    const uint8_t src[3][3] = {
        { 240,  40,  40 },
        {  40, 220,  60 },
        {  40,  80, 240 }
    };
    for (size_t i = 0; i < w * h; i++) {
        if (i % 3 == 0) {
            img[i * 4 + 0] = 123;
            img[i * 4 + 1] = 45;
            img[i * 4 + 2] = 67;
            img[i * 4 + 3] = 0;
        } else {
            const uint8_t *c = src[i % 3];
            img[i * 4 + 0] = c[0];
            img[i * 4 + 1] = c[1];
            img[i * 4 + 2] = c[2];
            img[i * 4 + 3] = 255;
        }
    }

    kmc_options opts = kmc_default_options(4);
    kmc_palette pal;
    CHECK(kmc_fit(img, w, h, 4, &opts, &pal) == KMC_OK, "fit alpha 4-color succeeds");
    CHECK(kmc_remap(img, w, h, 4, &pal, 128, 0, idx0) == KMC_OK, "remap alpha nearest succeeds");
    CHECK(kmc_remap(img, w, h, 4, &pal, 128, 1, idx1) == KMC_OK, "remap alpha dither succeeds");

    int alpha_errors = 0;
    for (size_t i = 0; i < w * h; i++) {
        int is_trans = (i % 3 == 0);
        if (is_trans && (idx0[i] != 0 || idx1[i] != 0)) {
            alpha_errors++;
        }
        if (!is_trans && (idx0[i] == 0 || idx1[i] == 0)) {
            alpha_errors++;
        }
    }
    CHECK(alpha_errors == 0, "transparent and opaque pixels stay strictly separated");

    kmc_metrics m;
    CHECK(kmc_evaluate(img, w, h, 4, &pal, 128, idx0, &m) == KMC_OK, "evaluate exact alpha image succeeds");
    CHECK(m.mean_oklab_de == 0.0 && m.max_oklab_de == 0.0 && isinf(m.psnr_db),
          "exact palette match yields 0 Oklab error and infinite PSNR");

    free(img);
    free(idx0);
    free(idx1);
}

static void test_dither_preserves_midtone_lightness(void) {
    /* Quantizing flat mid-gray (128,128,128) to a 2-color [black, white] palette:
     * nearest snaps every pixel to one extreme, while dithering averages back to mid-gray. */
    const size_t w = 64, h = 64;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    uint8_t *idx_nodither = (uint8_t *)malloc(w * h);
    uint8_t *idx_dither = (uint8_t *)malloc(w * h);
    CHECK(img != NULL && idx_nodither != NULL && idx_dither != NULL, "alloc dither test buffers");

    memset(img, 128, w * h * 3);

    kmc_palette bw;
    memset(&bw, 0, sizeof(bw));
    bw.count = 2;
    bw.colors[0] = (kmc_rgba){ 0, 0, 0, 255 };
    bw.colors[1] = (kmc_rgba){ 255, 255, 255, 255 };

    CHECK(kmc_remap(img, w, h, 3, &bw, 128, 0, idx_nodither) == KMC_OK, "remap bw nearest");
    CHECK(kmc_remap(img, w, h, 3, &bw, 128, 1, idx_dither) == KMC_OK, "remap bw dither");

    kmc_oklab target = kmc_rgb_to_oklab(128, 128, 128);
    double sum_nodither = 0.0;
    double sum_dither = 0.0;
    for (size_t i = 0; i < w * h; i++) {
        sum_nodither += (idx_nodither[i] == 1) ? 1.0 : 0.0;
        sum_dither += (idx_dither[i] == 1) ? 1.0 : 0.0;
    }
    double avg_nodither = sum_nodither / (double)(w * h);
    double avg_dither = sum_dither / (double)(w * h);

    CHECK(fabs(avg_nodither - (double)target.L) > 0.30, "nearest snaps flat gray to extreme");
    CHECK(fabs(avg_dither - (double)target.L) < 0.02, "Floyd-Steinberg dithering preserves average Oklab lightness");

    free(img);
    free(idx_nodither);
    free(idx_dither);
}

static void test_quality_improves_with_k(void) {
    const size_t w = 128, h = 128;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    uint8_t *idx = (uint8_t *)malloc(w * h);
    CHECK(img != NULL && idx != NULL, "alloc quality scaling buffers");

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t i = (y * w + x) * 3;
            img[i + 0] = (uint8_t)(x * 2);
            img[i + 1] = (uint8_t)(y * 2);
            img[i + 2] = (uint8_t)((x + y) & 255);
        }
    }

    int ks[3] = { 16, 64, 256 };
    kmc_metrics m[3];
    for (int t = 0; t < 3; t++) {
        kmc_options opts = kmc_default_options(ks[t]);
        kmc_palette pal;
        CHECK(kmc_fit(img, w, h, 3, &opts, &pal) == KMC_OK, "fit quality gradient");
        CHECK(kmc_remap(img, w, h, 3, &pal, 128, 0, idx) == KMC_OK, "remap quality gradient");
        CHECK(kmc_evaluate(img, w, h, 3, &pal, 128, idx, &m[t]) == KMC_OK, "evaluate quality gradient");
    }

    CHECK(m[1].mean_oklab_de < m[0].mean_oklab_de && m[2].mean_oklab_de < m[1].mean_oklab_de,
          "mean Oklab dE decreases as K increases (16 -> 64 -> 256)");
    CHECK(m[1].psnr_db > m[0].psnr_db && m[2].psnr_db > m[1].psnr_db,
          "PSNR increases as K increases (16 -> 64 -> 256)");

    free(img);
    free(idx);
}

static void test_png8_roundtrip_bitdepths_and_trns(void) {
    const size_t w = 32, h = 24;
    uint8_t *rgba = (uint8_t *)malloc(w * h * 4);
    uint8_t *indices = (uint8_t *)malloc(w * h);
    CHECK(rgba != NULL && indices != NULL, "alloc png roundtrip buffers");

    const int test_ks[4] = { 2, 4, 16, 64 };
    const unsigned expected_bd[4] = { 1, 2, 4, 8 };

    for (int t = 0; t < 4; t++) {
        for (size_t y = 0; y < h; y++) {
            for (size_t x = 0; x < w; x++) {
                size_t i = y * w + x;
                int transparent = (t == 1 && (x + y) % 5 == 0);
                rgba[i * 4 + 0] = (uint8_t)((x * 8) & 255);
                rgba[i * 4 + 1] = (uint8_t)((y * 10) & 255);
                rgba[i * 4 + 2] = (uint8_t)(((x * 7 + y * 13)) & 255);
                rgba[i * 4 + 3] = transparent ? 0 : 255;
            }
        }

        kmc_options opts = kmc_default_options(test_ks[t]);
        kmc_palette pal;
        CHECK(kmc_fit(rgba, w, h, 4, &opts, &pal) == KMC_OK, "fit for png8 roundtrip");
        CHECK(kmc_remap(rgba, w, h, 4, &pal, 128, 0, indices) == KMC_OK, "remap for png8 roundtrip");

        unsigned char *png = NULL;
        size_t png_size = 0;
        CHECK(kmc_encode_png8(indices, w, h, &pal, &png, &png_size) == 0, "encode png8 succeeds");
        CHECK(png != NULL && png_size > 0, "encoded png8 non-empty");

        /* Inspect encoded PNG metadata. */
        LodePNGState inspect_state;
        lodepng_state_init(&inspect_state);
        unsigned iw = 0, ih = 0;
        CHECK(lodepng_inspect(&iw, &ih, &inspect_state, png, png_size) == 0, "lodepng_inspect succeeds");
        CHECK(iw == (unsigned)w && ih == (unsigned)h, "png dimensions match");
        CHECK(inspect_state.info_png.color.colortype == LCT_PALETTE, "png color type is indexed PLTE");
        CHECK(inspect_state.info_png.color.bitdepth == expected_bd[t], "png uses smallest legal bitdepth");
        lodepng_state_cleanup(&inspect_state);

        /* Decode back to RGBA and verify exact pixel-for-pixel match with palette[indices[i]]. */
        unsigned char *decoded = NULL;
        unsigned dw = 0, dh = 0;
        CHECK(lodepng_decode32(&decoded, &dw, &dh, png, png_size) == 0, "lodepng_decode32 succeeds");
        int px_mismatches = 0;
        for (size_t i = 0; i < w * h; i++) {
            kmc_rgba expected = pal.colors[indices[i]];
            if (decoded[i * 4 + 0] != expected.r ||
                decoded[i * 4 + 1] != expected.g ||
                decoded[i * 4 + 2] != expected.b ||
                decoded[i * 4 + 3] != expected.a) {
                px_mismatches++;
            }
        }
        CHECK(px_mismatches == 0, "decoded PNG-8 RGBA pixels match quantized palette exactly");

        free(decoded);
        free(png);
    }

    free(rgba);
    free(indices);
}

static void test_zero_sentinels_honored(void) {
    /* alpha_threshold == 0 treats all alphas as opaque (no tRNS slot). */
    uint8_t px[16] = {
        255, 0, 0, 64,
        0, 255, 0, 64,
        0, 0, 255, 255,
        255, 255, 0, 255
    };
    kmc_options opts = kmc_default_options(4);
    opts.alpha_threshold = 0;
    kmc_palette pal;
    CHECK(kmc_fit(px, 2, 2, 4, &opts, &pal) == KMC_OK, "fit with alpha_threshold=0 succeeds");
    CHECK(pal.has_transparency == 0 && pal.count == 4, "alpha_threshold=0 keeps all pixels opaque");

    /* Negative max_iters / max_samples rejected loudly. */
    opts = kmc_default_options(4);
    opts.max_iters = -1;
    CHECK(kmc_fit(px, 2, 2, 4, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects negative max_iters");
    opts = kmc_default_options(4);
    opts.max_samples = -5;
    CHECK(kmc_fit(px, 2, 2, 4, &opts, &pal) == KMC_ERR_INVALID_ARG, "rejects negative max_samples");

    /* seed == 0 is distinct from KMC_DEFAULT_SEED. */
    uint8_t img[64 * 64 * 3];
    for (size_t i = 0; i < sizeof(img); i++) {
        img[i] = (uint8_t)((i * 37) ^ (i >> 3));
    }
    kmc_options o0 = kmc_default_options(16);
    o0.seed = 0;
    kmc_options odef = kmc_default_options(16);
    kmc_palette p0, pdef;
    CHECK(kmc_fit(img, 64, 64, 3, &o0, &p0) == KMC_OK, "fit with seed=0 succeeds");
    CHECK(kmc_fit(img, 64, 64, 3, &odef, &pdef) == KMC_OK, "fit with default seed succeeds");
    CHECK(memcmp(&p0, &pdef, sizeof(p0)) != 0, "seed=0 is not silently aliased to default seed");
}

static void test_tui_helpers(void) {
    /* 4x4 checkerboard of black (0) and white (200) downscaled to 2x2 should average to 100. */
    uint8_t src[4 * 4 * 4];
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            uint8_t v = ((x + y) & 1) ? 200 : 0;
            int idx = (y * 4 + x) * 4;
            src[idx + 0] = v;
            src[idx + 1] = v;
            src[idx + 2] = v;
            src[idx + 3] = 255;
        }
    }
    uint8_t dst[2 * 2 * 4];
    kmc_tui_downscale_rgba(src, 4, 4, dst, 2, 2);
    int avg_ok = 1;
    for (int i = 0; i < 4; i++) {
        if (dst[i * 4 + 0] != 100 || dst[i * 4 + 1] != 100 ||
            dst[i * 4 + 2] != 100 || dst[i * 4 + 3] != 255) {
            avg_ok = 0;
        }
    }
    CHECK(avg_ok == 1, "box-filter downscale averages 2x2 blocks accurately");

    /* Premultiplied alpha: transparent black (0,0,0,0) next to opaque red (200,0,0,255)
     * must preserve red RGB (200,0,0) instead of halving to dark red (100,0,0). */
    uint8_t edge[2 * 4] = { 0, 0, 0, 0, 200, 0, 0, 255 };
    uint8_t edge_out[4] = { 0 };
    kmc_tui_downscale_rgba(edge, 2, 1, edge_out, 1, 1);
    CHECK(edge_out[0] == 200 && edge_out[1] == 0 && edge_out[2] == 0 && edge_out[3] == 127,
          "downscale premultiplies alpha to avoid dark halos on transparent edges");

    char out[256];
    CHECK(kmc_tui_build_save_path("/tmp/kmc_nonexistent_img.png", 64, 0, out, sizeof(out)) == 1,
          "builds non-destructive save path");
    CHECK(strcmp(out, "/tmp/kmc_nonexistent_img_k64.png") == 0,
          "save path strips extension and appends _k64.png");
    CHECK(kmc_tui_build_save_path("/tmp/kmc_nonexistent_img.jpg", 32, 1, out, sizeof(out)) == 1,
          "builds dither save path");
    CHECK(strcmp(out, "/tmp/kmc_nonexistent_img_k32_dither.png") == 0,
          "dither save path appends _k32_dither.png");

    /* Dotfile preservation: leading dot is not stripped as an extension. */
    CHECK(kmc_tui_build_save_path("/tmp/.kmc_hidden", 64, 0, out, sizeof(out)) == 1,
          "builds save path for unix dotfile");
    CHECK(strcmp(out, "/tmp/.kmc_hidden_k64.png") == 0,
          "dotfile keeps leading dot and basename");
    CHECK(kmc_tui_build_save_path(".kmc_dotpng", 16, 0, out, sizeof(out)) == 1,
          "builds save path for bare dotfile");
    CHECK(strcmp(out, ".kmc_dotpng_k16.png") == 0,
          "bare dotfile keeps full basename");

    /* Collision check using PID-scoped path so concurrent test runs never clash. */
    char base[128], first[160], expected[160];
    long pid = (long)getpid();
    snprintf(base, sizeof(base), "/tmp/kmc_col_%ld.png", pid);
    snprintf(first, sizeof(first), "/tmp/kmc_col_%ld_k16.png", pid);
    snprintf(expected, sizeof(expected), "/tmp/kmc_col_%ld_k16_1.png", pid);

    FILE *f = fopen(first, "wb");
    CHECK(f != NULL, "create temporary collision marker");
    if (f) fclose(f);
    CHECK(kmc_tui_build_save_path(base, 16, 0, out, sizeof(out)) == 1,
          "handles save-path collision");
    CHECK(strcmp(out, expected) == 0,
          "collision advances to _1.png without overwriting");
    remove(first);
}

typedef struct {
    int seed_count;
    int lloyd_count;
    int bad_events;
} trace_spy;

static void on_trace_event(const kmc_trace_event *ev, void *user) {
    trace_spy *spy = (trace_spy *)user;
    if (!ev || !ev->centroids || !ev->samples || ev->sample_count == 0) {
        spy->bad_events++;
        return;
    }
    if (ev->stage == KMC_STAGE_SEED) {
        spy->seed_count++;
        if (ev->step != spy->seed_count || ev->k != spy->seed_count || ev->assignments != NULL) {
            spy->bad_events++;
        }
    } else if (ev->stage == KMC_STAGE_LLOYD) {
        spy->lloyd_count++;
        if (ev->step != spy->lloyd_count || ev->assignments == NULL || ev->max_shift < 0.0f) {
            spy->bad_events++;
        } else {
            for (size_t i = 0; i < ev->sample_count; i++) {
                if (ev->assignments[i] < 0 || ev->assignments[i] >= ev->k) {
                    spy->bad_events++;
                    break;
                }
            }
        }
    } else {
        spy->bad_events++;
    }
}

static void test_fit_trace_callback(void) {
    const size_t w = 96, h = 96;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    CHECK(img != NULL, "alloc trace gradient image");

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t i = (y * w + x) * 3;
            img[i + 0] = (uint8_t)((x * 255) / w);
            img[i + 1] = (uint8_t)((y * 255) / h);
            img[i + 2] = (uint8_t)(((x + y) * 127) / w);
        }
    }

    kmc_options opts = kmc_default_options(16);
    kmc_palette pal_plain, pal_traced;
    trace_spy spy = { 0, 0, 0 };

    CHECK(kmc_fit(img, w, h, 3, &opts, &pal_plain) == KMC_OK, "plain kmc_fit succeeds");
    CHECK(kmc_fit_trace(img, w, h, 3, &opts, &pal_traced, on_trace_event, &spy) == KMC_OK,
          "kmc_fit_trace succeeds");
    CHECK(spy.bad_events == 0, "all trace events have valid stage, step, and assignments");
    CHECK(spy.seed_count == 16, "fires 16 KMC_STAGE_SEED events for K=16");
    CHECK(spy.lloyd_count >= 1 && spy.lloyd_count <= opts.max_iters,
          "fires at least one KMC_STAGE_LLOYD event");
    CHECK(memcmp(&pal_plain, &pal_traced, sizeof(pal_plain)) == 0,
          "traced fit produces byte-identical palette to plain fit");

    free(img);
}

static void test_viz_export_and_heatmap(void) {
    kmc_rgba c0 = kmc_viz_heatmap_color(0.0f);
    kmc_rgba c1 = kmc_viz_heatmap_color(0.07f);
    kmc_rgba c2 = kmc_viz_heatmap_color(0.14f);
    kmc_oklab l0 = kmc_rgb_to_oklab(c0.r, c0.g, c0.b);
    kmc_oklab l1 = kmc_rgb_to_oklab(c1.r, c1.g, c1.b);
    kmc_oklab l2 = kmc_rgb_to_oklab(c2.r, c2.g, c2.b);
    CHECK(l0.L < l1.L && l1.L < l2.L, "heatmap lightness increases monotonically with dE");

    const size_t w = 64, h = 48;
    uint8_t *img = (uint8_t *)malloc(w * h * 3);
    CHECK(img != NULL, "alloc viz synthetic image");
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t i = (y * w + x) * 3;
            img[i + 0] = (uint8_t)((x * 255) / w);
            img[i + 1] = (uint8_t)((y * 255) / h);
            img[i + 2] = (uint8_t)(255 - (x * 255) / w);
        }
    }

    char dir[128];
    snprintf(dir, sizeof(dir), "/tmp/kmc_viz_test_%ld", (long)getpid());
    kmc_options opts = kmc_default_options(8);
    opts.max_iters = 5;
    kmc_palette pal;
    int frames = 0;

    CHECK(kmc_viz_export_trace(img, w, h, 3, &opts, dir, &pal, &frames) == KMC_OK,
          "kmc_viz_export_trace succeeds");
    CHECK(frames >= 9, "exports seed + lloyd frames");

    /* Verify first and last frames decode as valid 1280x720 RGB PNGs. */
    char fpath[192];
    for (int f = 0; f < frames; f++) {
        snprintf(fpath, sizeof(fpath), "%s/frame_%03d.png", dir, f);
        if (f == 0 || f == frames - 1) {
            unsigned char *dec = NULL;
            unsigned dw = 0, dh = 0;
            CHECK(lodepng_decode24_file(&dec, &dw, &dh, fpath) == 0, "viz frame is valid PNG");
            CHECK(dw == 1280 && dh == 720, "viz frame is 1280x720");
            free(dec);
        }
        remove(fpath);
    }
    /* Invalid args must fail cleanly before mkdir or reading pixels. */
    uint8_t tiny[4] = { 0 };
    CHECK(kmc_viz_export_trace(tiny, 2, 2, 1, &opts, dir, &pal, &frames) == KMC_ERR_INVALID_ARG,
          "viz rejects invalid channels=1 before reading buffer");
    CHECK(kmc_viz_export_trace(tiny, 0, 2, 3, &opts, dir, &pal, &frames) == KMC_ERR_INVALID_ARG,
          "viz rejects zero width");

    /* All-transparent RGBA image must emit 1 valid summary frame instead of 0. */
    uint8_t *trans = (uint8_t *)calloc(32 * 32 * 4, 1);
    CHECK(trans != NULL, "alloc all-transparent viz test");
    frames = 0;
    CHECK(kmc_viz_export_trace(trans, 32, 32, 4, &opts, dir, &pal, &frames) == KMC_OK,
          "viz handles all-transparent image");
    CHECK(frames == 1, "all-transparent image writes 1 summary frame");
    snprintf(fpath, sizeof(fpath), "%s/frame_000.png", dir);
    remove(fpath);
    rmdir(dir);
    free(trans);
    free(img);
}

int main(void) {
    test_oklab_anchors();
    test_oklab_roundtrip();
    test_oklab_clamping();
    test_rng_determinism_and_range();
    test_fit_invalid_args();
    test_fit_exact_four_colors();
    test_fit_transparency();
    test_fit_determinism();
    test_remap_exact_vs_bruteforce();
    test_remap_transparency_and_lossless();
    test_dither_preserves_midtone_lightness();
    test_quality_improves_with_k();
    test_png8_roundtrip_bitdepths_and_trns();
    test_zero_sentinels_honored();
    test_tui_helpers();
    test_fit_trace_callback();
    test_viz_export_and_heatmap();

    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("all unit tests passed\n");
    return 0;
}
