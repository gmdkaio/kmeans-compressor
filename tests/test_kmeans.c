#include "kmeans.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

int main(void) {
    test_oklab_anchors();
    test_oklab_roundtrip();
    test_oklab_clamping();
    test_rng_determinism_and_range();
    test_fit_invalid_args();
    test_fit_exact_four_colors();
    test_fit_transparency();
    test_fit_determinism();

    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("all batch 2 + 3 tests passed\n");
    return 0;
}
