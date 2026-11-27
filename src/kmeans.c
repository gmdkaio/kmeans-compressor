#include "kmeans.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define KMC_DEFAULT_MAX_ITERS 20
#define KMC_DEFAULT_MAX_SAMPLES 8192
#define KMC_DEFAULT_SEED UINT64_C(0x5eed1234abcd5678)
#define KMC_DEFAULT_ALPHA_THRESHOLD 128

/* IEC 61966-2-1 sRGB transfer functions (gamma decoding / encoding). */
static float srgb_to_linear(uint8_t v) {
    float x = (float)v / 255.0f;
    if (x <= 0.04045f) {
        return x / 12.92f;
    }
    return powf((x + 0.055f) / 1.055f, 2.4f);
}

static void build_srgb_lut(float lut[256]) {
    for (int i = 0; i < 256; i++) {
        lut[i] = srgb_to_linear((uint8_t)i);
    }
}

static kmc_oklab rgb_to_oklab_lut(uint8_t r8, uint8_t g8, uint8_t b8, const float lut[256]) {
    float r = lut[r8];
    float g = lut[g8];
    float b = lut[b8];

    float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

    float l_ = cbrtf(l);
    float m_ = cbrtf(m);
    float s_ = cbrtf(s);

    kmc_oklab out;
    out.L = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
    out.a = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
    out.b = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;
    return out;
}

static uint8_t linear_to_srgb(float x) {
    if (x <= 0.0f) {
        return 0;
    }
    if (x >= 1.0f) {
        return 255;
    }
    float s = (x <= 0.0031308f)
        ? (12.92f * x)
        : (1.055f * powf(x, 1.0f / 2.4f) - 0.055f);
    int v = (int)(s * 255.0f + 0.5f);
    if (v < 0) {
        return 0;
    }
    if (v > 255) {
        return 255;
    }
    return (uint8_t)v;
}

/* Björn Ottosson's Oklab transform (linear sRGB -> LMS -> cube root -> Lab). */
kmc_oklab kmc_rgb_to_oklab(uint8_t r8, uint8_t g8, uint8_t b8) {
    float r = srgb_to_linear(r8);
    float g = srgb_to_linear(g8);
    float b = srgb_to_linear(b8);

    float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

    float l_ = cbrtf(l);
    float m_ = cbrtf(m);
    float s_ = cbrtf(s);

    kmc_oklab out;
    out.L = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
    out.a = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
    out.b = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;
    return out;
}

kmc_rgba kmc_oklab_to_rgb(kmc_oklab c) {
    float l_ = c.L + 0.3963377774f * c.a + 0.2158037573f * c.b;
    float m_ = c.L - 0.1055613458f * c.a - 0.0638541728f * c.b;
    float s_ = c.L - 0.0894841775f * c.a - 1.2914855480f * c.b;

    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;

    float r = +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    float g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    float b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;

    kmc_rgba out;
    out.r = linear_to_srgb(r);
    out.g = linear_to_srgb(g);
    out.b = linear_to_srgb(b);
    out.a = 255;
    return out;
}

float kmc_oklab_dist2(kmc_oklab x, kmc_oklab y) {
    float dL = x.L - y.L;
    float da = x.a - y.a;
    float db = x.b - y.b;
    return dL * dL + da * da + db * db;
}

uint64_t kmc_rng_next(uint64_t *state) {
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

double kmc_rng_unit(uint64_t *state) {
    /* Use the top 53 bits for exact IEEE-754 double precision in [0.0, 1.0). */
    return (double)(kmc_rng_next(state) >> 11) * (1.0 / 9007199254740992.0);
}

kmc_options kmc_default_options(int k) {
    kmc_options opts;
    opts.k = k;
    opts.max_iters = KMC_DEFAULT_MAX_ITERS;
    opts.max_samples = KMC_DEFAULT_MAX_SAMPLES;
    opts.seed = KMC_DEFAULT_SEED;
    opts.dither = 0;
    opts.alpha_threshold = KMC_DEFAULT_ALPHA_THRESHOLD;
    return opts;
}

/*
 * Uniformly sample up to max_samples opaque pixels into Oklab space.
 * Using an exact integer ratio across opaque pixels keeps coverage even
 * regardless of image dimensions or large transparent margins.
 */
static kmc_status sample_opaque_pixels(const uint8_t *pixels,
                                       size_t total_pixels,
                                       int channels,
                                       uint8_t alpha_threshold,
                                       size_t max_samples,
                                       kmc_oklab **out_samples,
                                       size_t *out_sample_count,
                                       int *out_has_transparency) {
    size_t opaque_count = total_pixels;
    int has_transparency = 0;

    if (channels == 4) {
        opaque_count = 0;
        for (size_t i = 0; i < total_pixels; i++) {
            if (pixels[i * 4 + 3] >= alpha_threshold) {
                opaque_count++;
            }
        }
        has_transparency = (opaque_count < total_pixels);
    }

    *out_has_transparency = has_transparency;
    if (opaque_count == 0) {
        *out_samples = NULL;
        *out_sample_count = 0;
        return KMC_OK;
    }

    size_t sample_count = (opaque_count < max_samples) ? opaque_count : max_samples;
    kmc_oklab *samples = (kmc_oklab *)malloc(sample_count * sizeof(*samples));
    if (!samples) {
        return KMC_ERR_ALLOC;
    }

    float srgb_lut[256];
    build_srgb_lut(srgb_lut);

    size_t opaque_idx = 0;
    size_t taken = 0;
    size_t next_target = 0;

    for (size_t i = 0; i < total_pixels && taken < sample_count; i++) {
        const uint8_t *px = pixels + i * (size_t)channels;
        if (channels == 4 && px[3] < alpha_threshold) {
            continue;
        }
        if (opaque_idx == next_target) {
            samples[taken++] = rgb_to_oklab_lut(px[0], px[1], px[2], srgb_lut);
            next_target = (size_t)(((uint64_t)taken * (uint64_t)opaque_count) / (uint64_t)sample_count);
        }
        opaque_idx++;
    }

    *out_samples = samples;
    *out_sample_count = taken;
    return KMC_OK;
}

/*
 * K-Means++ initialization (Arthur & Vassilvitskii, 2007).
 * Each new centroid is chosen with probability proportional to D(x)^2,
 * its squared Oklab distance to the nearest existing centroid.
 * Stops early if all remaining samples already match an existing centroid.
 */
static int kmeans_pp_init(const kmc_oklab *samples,
                          size_t n,
                          int target_k,
                          uint64_t *rng,
                          kmc_oklab *centroids,
                          float *min_dist2) {
    size_t first = (size_t)(kmc_rng_next(rng) % (uint64_t)n);
    centroids[0] = samples[first];

    double total_dist2 = 0.0;
    for (size_t i = 0; i < n; i++) {
        float d = kmc_oklab_dist2(samples[i], centroids[0]);
        min_dist2[i] = d;
        total_dist2 += (double)d;
    }

    int count = 1;
    for (int c = 1; c < target_k; c++) {
        if (total_dist2 <= 1e-12) {
            break;
        }

        double threshold = kmc_rng_unit(rng) * total_dist2;
        double acc = 0.0;
        size_t chosen = 0;
        size_t last_nonzero = 0;

        for (size_t i = 0; i < n; i++) {
            float d = min_dist2[i];
            if (d > 0.0f) {
                last_nonzero = i;
                acc += (double)d;
                if (acc >= threshold) {
                    chosen = i;
                    break;
                }
            }
            chosen = last_nonzero;
        }

        centroids[count] = samples[chosen];
        total_dist2 = 0.0;
        for (size_t i = 0; i < n; i++) {
            float d = kmc_oklab_dist2(samples[i], centroids[count]);
            if (d < min_dist2[i]) {
                min_dist2[i] = d;
            }
            total_dist2 += (double)min_dist2[i];
        }
        count++;
    }

    return count;
}

/*
 * Lloyd's iterative refinement in Oklab space.
 * Empty clusters are re-seeded from the highest-error sample so no centroid
 * ever divides by zero or collapses to NaN.
 */
static kmc_status kmeans_lloyd(const kmc_oklab *samples,
                               size_t n,
                               kmc_oklab *centroids,
                               int k,
                               int max_iters,
                               uint64_t *rng) {
    int *assign = (int *)malloc(n * sizeof(*assign));
    if (!assign) {
        return KMC_ERR_ALLOC;
    }
    for (size_t i = 0; i < n; i++) {
        assign[i] = -1;
    }

    double sum_L[KMC_MAX_COLORS];
    double sum_a[KMC_MAX_COLORS];
    double sum_b[KMC_MAX_COLORS];
    size_t counts[KMC_MAX_COLORS];

    for (int iter = 0; iter < max_iters; iter++) {
        for (int c = 0; c < k; c++) {
            sum_L[c] = 0.0;
            sum_a[c] = 0.0;
            sum_b[c] = 0.0;
            counts[c] = 0;
        }

        int changed = 0;
        float max_err = -1.0f;
        size_t farthest_idx = 0;

        for (size_t i = 0; i < n; i++) {
            kmc_oklab p = samples[i];
            int best_c = 0;
            float best_d = FLT_MAX;

            for (int c = 0; c < k; c++) {
                float d = kmc_oklab_dist2(p, centroids[c]);
                if (d < best_d) {
                    best_d = d;
                    best_c = c;
                }
            }

            if (assign[i] != best_c) {
                assign[i] = best_c;
                changed = 1;
            }
            if (best_d > max_err) {
                max_err = best_d;
                farthest_idx = i;
            }

            sum_L[best_c] += (double)p.L;
            sum_a[best_c] += (double)p.a;
            sum_b[best_c] += (double)p.b;
            counts[best_c]++;
        }

        int reseeded_farthest = 0;
        float max_shift2 = 0.0f;
        for (int c = 0; c < k; c++) {
            kmc_oklab prev = centroids[c];
            if (counts[c] > 0) {
                double inv = 1.0 / (double)counts[c];
                centroids[c].L = (float)(sum_L[c] * inv);
                centroids[c].a = (float)(sum_a[c] * inv);
                centroids[c].b = (float)(sum_b[c] * inv);
            } else if (!reseeded_farthest && max_err > 0.0f) {
                centroids[c] = samples[farthest_idx];
                reseeded_farthest = 1;
                changed = 1;
            } else {
                centroids[c] = samples[(size_t)(kmc_rng_next(rng) % (uint64_t)n)];
                changed = 1;
            }
            float shift2 = kmc_oklab_dist2(prev, centroids[c]);
            if (shift2 > max_shift2) {
                max_shift2 = shift2;
            }
        }

        /* Stop once assignments settle or every centroid moves < 0.001 in Oklab. */
        if (!changed || max_shift2 < 1e-6f) {
            break;
        }
    }

    free(assign);
    return KMC_OK;
}

static int oklab_less(kmc_oklab x, kmc_oklab y) {
    if (x.L != y.L) return x.L < y.L;
    if (x.a != y.a) return x.a < y.a;
    return x.b < y.b;
}

static void sort_centroids(kmc_oklab *centroids, int k) {
    for (int i = 1; i < k; i++) {
        kmc_oklab key = centroids[i];
        int j = i - 1;
        while (j >= 0 && oklab_less(key, centroids[j])) {
            centroids[j + 1] = centroids[j];
            j--;
        }
        centroids[j + 1] = key;
    }
}

static void finalize_palette(const kmc_oklab *centroids,
                             int k,
                             int has_transparency,
                             kmc_palette *out_palette) {
    int start = 0;
    int count = 0;

    if (has_transparency) {
        out_palette->colors[0].r = 0;
        out_palette->colors[0].g = 0;
        out_palette->colors[0].b = 0;
        out_palette->colors[0].a = 0;
        start = 1;
        count = 1;
    }

    for (int c = 0; c < k; c++) {
        kmc_rgba rgb = kmc_oklab_to_rgb(centroids[c]);
        int duplicate = 0;
        for (int j = start; j < count; j++) {
            if (out_palette->colors[j].r == rgb.r &&
                out_palette->colors[j].g == rgb.g &&
                out_palette->colors[j].b == rgb.b) {
                duplicate = 1;
                break;
            }
        }
        if (!duplicate) {
            out_palette->colors[count++] = rgb;
        }
    }

    out_palette->count = count;
    out_palette->has_transparency = has_transparency;
}

kmc_status kmc_fit(const uint8_t *pixels,
                   size_t width,
                   size_t height,
                   int channels,
                   const kmc_options *opts,
                   kmc_palette *out_palette) {
    if (!pixels || !opts || !out_palette) {
        return KMC_ERR_INVALID_ARG;
    }
    if (width == 0 || height == 0 || width > SIZE_MAX / height) {
        return KMC_ERR_INVALID_ARG;
    }
    if (channels != 3 && channels != 4) {
        return KMC_ERR_INVALID_ARG;
    }
    if (opts->k < KMC_MIN_COLORS || opts->k > KMC_MAX_COLORS) {
        return KMC_ERR_INVALID_ARG;
    }

    memset(out_palette, 0, sizeof(*out_palette));

    int max_iters = (opts->max_iters > 0) ? opts->max_iters : KMC_DEFAULT_MAX_ITERS;
    size_t max_samples = (opts->max_samples > 0) ? (size_t)opts->max_samples : KMC_DEFAULT_MAX_SAMPLES;
    uint8_t alpha_threshold = (opts->alpha_threshold > 0) ? opts->alpha_threshold : KMC_DEFAULT_ALPHA_THRESHOLD;
    uint64_t rng = (opts->seed != 0) ? opts->seed : KMC_DEFAULT_SEED;

    kmc_oklab *samples = NULL;
    size_t sample_count = 0;
    int has_transparency = 0;

    kmc_status st = sample_opaque_pixels(pixels,
                                         width * height,
                                         channels,
                                         alpha_threshold,
                                         max_samples,
                                         &samples,
                                         &sample_count,
                                         &has_transparency);
    if (st != KMC_OK) {
        return st;
    }

    if (sample_count == 0) {
        out_palette->colors[0].a = 0;
        out_palette->count = 1;
        out_palette->has_transparency = 1;
        return KMC_OK;
    }

    int target_k = has_transparency ? (opts->k - 1) : opts->k;
    if (target_k < 1) {
        target_k = 1;
    }
    if ((size_t)target_k > sample_count) {
        target_k = (int)sample_count;
    }

    float *min_dist2 = (float *)malloc(sample_count * sizeof(*min_dist2));
    if (!min_dist2) {
        free(samples);
        return KMC_ERR_ALLOC;
    }

    kmc_oklab centroids[KMC_MAX_COLORS];
    int k = kmeans_pp_init(samples, sample_count, target_k, &rng, centroids, min_dist2);
    free(min_dist2);

    st = kmeans_lloyd(samples, sample_count, centroids, k, max_iters, &rng);
    free(samples);
    if (st != KMC_OK) {
        return st;
    }

    sort_centroids(centroids, k);
    finalize_palette(centroids, k, has_transparency, out_palette);
    return KMC_OK;
}
