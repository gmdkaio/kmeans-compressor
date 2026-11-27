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

/* Björn Ottosson's Oklab transform (linear sRGB -> LMS -> cube root -> Lab). */
static kmc_oklab linear_rgb_to_oklab(float r, float g, float b) {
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

static kmc_oklab rgb_to_oklab_lut(uint8_t r8, uint8_t g8, uint8_t b8, const float lut[256]) {
    return linear_rgb_to_oklab(lut[r8], lut[g8], lut[b8]);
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
    return (uint8_t)(s * 255.0f + 0.5f);
}

kmc_oklab kmc_rgb_to_oklab(uint8_t r8, uint8_t g8, uint8_t b8) {
    return linear_rgb_to_oklab(srgb_to_linear(r8), srgb_to_linear(g8), srgb_to_linear(b8));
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
                          float *min_dist2,
                          kmc_trace_cb cb,
                          void *user) {
    size_t first = (size_t)(kmc_rng_next(rng) % (uint64_t)n);
    centroids[0] = samples[first];

    double total_dist2 = 0.0;
    for (size_t i = 0; i < n; i++) {
        float d = kmc_oklab_dist2(samples[i], centroids[0]);
        min_dist2[i] = d;
        total_dist2 += (double)d;
    }

    int count = 1;
    if (cb) {
        kmc_trace_event ev = { KMC_STAGE_SEED, count, count, centroids, samples, NULL, n, 0.0f };
        cb(&ev, user);
    }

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
        if (cb) {
            kmc_trace_event ev = { KMC_STAGE_SEED, count, count, centroids, samples, NULL, n, 0.0f };
            cb(&ev, user);
        }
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
                               uint64_t *rng,
                               kmc_trace_cb cb,
                               void *user) {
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

        if (cb) {
            kmc_trace_event ev = {
                KMC_STAGE_LLOYD, iter + 1, k, centroids, samples, assign, n, sqrtf(max_shift2)
            };
            cb(&ev, user);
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

kmc_status kmc_fit_trace(const uint8_t *pixels,
                         size_t width,
                         size_t height,
                         int channels,
                         const kmc_options *opts,
                         kmc_palette *out_palette,
                         kmc_trace_cb cb,
                         void *user) {
    if (!pixels || !opts || !out_palette) {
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

    memset(out_palette, 0, sizeof(*out_palette));

    int max_iters = (opts->max_iters > 0) ? opts->max_iters : KMC_DEFAULT_MAX_ITERS;
    size_t max_samples = (opts->max_samples > 0) ? (size_t)opts->max_samples : KMC_DEFAULT_MAX_SAMPLES;
    uint8_t alpha_threshold = opts->alpha_threshold;
    uint64_t rng = opts->seed;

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
    if ((size_t)target_k > sample_count) {
        target_k = (int)sample_count;
    }

    float *min_dist2 = (float *)malloc(sample_count * sizeof(*min_dist2));
    if (!min_dist2) {
        free(samples);
        return KMC_ERR_ALLOC;
    }

    kmc_oklab centroids[KMC_MAX_COLORS];
    int k = kmeans_pp_init(samples, sample_count, target_k, &rng, centroids, min_dist2, cb, user);
    free(min_dist2);

    st = kmeans_lloyd(samples, sample_count, centroids, k, max_iters, &rng, cb, user);
    free(samples);
    if (st != KMC_OK) {
        return st;
    }

    sort_centroids(centroids, k);
    finalize_palette(centroids, k, has_transparency, out_palette);
    return KMC_OK;
}

kmc_status kmc_fit(const uint8_t *pixels,
                   size_t width,
                   size_t height,
                   int channels,
                   const kmc_options *opts,
                   kmc_palette *out_palette) {
    return kmc_fit_trace(pixels, width, height, channels, opts, out_palette, NULL, NULL);
}

/*
 * Fast exact nearest-palette search using lightness-sorted branch-and-bound.
 * Because (p.L - c.L)^2 <= dist2(p, c), once the lightness gap alone exceeds
 * best_d we can stop scanning outward in that direction with zero loss of accuracy.
 */
typedef struct {
    kmc_oklab lab;
    uint8_t pal_idx;
} sorted_pal_entry;

static int build_sorted_palette(const kmc_palette *palette,
                                const float srgb_lut[256],
                                sorted_pal_entry out[KMC_MAX_COLORS]) {
    int start = palette->has_transparency ? 1 : 0;
    int n = 0;

    for (int i = start; i < palette->count; i++) {
        kmc_rgba c = palette->colors[i];
        sorted_pal_entry entry;
        entry.lab = rgb_to_oklab_lut(c.r, c.g, c.b, srgb_lut);
        entry.pal_idx = (uint8_t)i;

        int j = n - 1;
        while (j >= 0 && entry.lab.L < out[j].lab.L) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = entry;
        n++;
    }
    return n;
}

static uint8_t find_nearest_sorted(kmc_oklab p,
                                   const sorted_pal_entry *sorted,
                                   int n) {
    /* Binary search for the entry whose lightness L is closest to p.L. */
    int lo = 0;
    int hi = n - 1;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (sorted[mid].lab.L < p.L) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    int best_pos = lo;
    float best_d = kmc_oklab_dist2(p, sorted[lo].lab);

    int left = lo - 1;
    int right = lo + 1;

    while (left >= 0) {
        float dL = p.L - sorted[left].lab.L;
        if (dL * dL >= best_d) {
            break;
        }
        float d = kmc_oklab_dist2(p, sorted[left].lab);
        if (d < best_d) {
            best_d = d;
            best_pos = left;
        }
        left--;
    }

    while (right < n) {
        float dL = sorted[right].lab.L - p.L;
        if (dL * dL >= best_d) {
            break;
        }
        float d = kmc_oklab_dist2(p, sorted[right].lab);
        if (d < best_d) {
            best_d = d;
            best_pos = right;
        }
        right++;
    }

    return sorted[best_pos].pal_idx;
}

static float clampf(float x, float lo, float hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

/* Direct-mapped 24-bit RGB exact cache (power-of-two size for bitmasking). */
#define KMC_CACHE_SIZE 16384
#define KMC_CACHE_MASK (KMC_CACHE_SIZE - 1)

static kmc_status remap_nearest(const uint8_t *pixels,
                                size_t total_pixels,
                                int channels,
                                int has_transparency,
                                uint8_t alpha_threshold,
                                const float srgb_lut[256],
                                const sorted_pal_entry *sorted,
                                int opaque_n,
                                uint8_t *out_indices) {
    uint32_t *cache_keys = (uint32_t *)calloc(KMC_CACHE_SIZE, sizeof(*cache_keys));
    uint8_t *cache_vals = (uint8_t *)malloc(KMC_CACHE_SIZE * sizeof(*cache_vals));
    if (!cache_keys || !cache_vals) {
        free(cache_keys);
        free(cache_vals);
        return KMC_ERR_ALLOC;
    }

    for (size_t i = 0; i < total_pixels; i++) {
        const uint8_t *px = pixels + i * (size_t)channels;
        if (has_transparency && channels == 4 && px[3] < alpha_threshold) {
            out_indices[i] = 0;
            continue;
        }

        uint32_t r = px[0];
        uint32_t g = px[1];
        uint32_t b = px[2];
        /* Non-zero sentinel bit distinguishes populated slots from zeroed empty ones. */
        uint32_t key = UINT32_C(0x01000000) | (r << 16) | (g << 8) | b;
        uint32_t slot = ((r * UINT32_C(2654435761)) ^
                         (g * UINT32_C(2246822519)) ^
                         (b * UINT32_C(3266489917))) & KMC_CACHE_MASK;

        if (cache_keys[slot] == key) {
            out_indices[i] = cache_vals[slot];
        } else {
            kmc_oklab lab = rgb_to_oklab_lut((uint8_t)r, (uint8_t)g, (uint8_t)b, srgb_lut);
            uint8_t idx = find_nearest_sorted(lab, sorted, opaque_n);
            cache_keys[slot] = key;
            cache_vals[slot] = idx;
            out_indices[i] = idx;
        }
    }

    free(cache_keys);
    free(cache_vals);
    return KMC_OK;
}

/*
 * Serpentine Floyd-Steinberg error diffusion in Oklab space.
 * Alternating row direction (left-to-right, then right-to-left) avoids
 * diagonal worm artifacts, and two rolling row buffers keep RAM O(width).
 */
static kmc_status remap_dithered(const uint8_t *pixels,
                                 size_t width,
                                 size_t height,
                                 int channels,
                                 const kmc_palette *palette,
                                 uint8_t alpha_threshold,
                                 const float srgb_lut[256],
                                 const sorted_pal_entry *sorted,
                                 int opaque_n,
                                 uint8_t *out_indices) {
    kmc_oklab pal_lab[KMC_MAX_COLORS];
    for (int i = 0; i < palette->count; i++) {
        kmc_rgba c = palette->colors[i];
        pal_lab[i] = rgb_to_oklab_lut(c.r, c.g, c.b, srgb_lut);
    }

    kmc_oklab *curr_err = (kmc_oklab *)calloc(width, sizeof(*curr_err));
    kmc_oklab *next_err = (kmc_oklab *)calloc(width, sizeof(*next_err));
    if (!curr_err || !next_err) {
        free(curr_err);
        free(next_err);
        return KMC_ERR_ALLOC;
    }

    for (size_t y = 0; y < height; y++) {
        int reverse = (int)(y & 1);

        for (size_t step = 0; step < width; step++) {
            size_t x = reverse ? (width - 1 - step) : step;
            size_t i = y * width + x;
            const uint8_t *px = pixels + i * (size_t)channels;

            if (palette->has_transparency && channels == 4 && px[3] < alpha_threshold) {
                out_indices[i] = 0;
                continue;
            }

            kmc_oklab orig = rgb_to_oklab_lut(px[0], px[1], px[2], srgb_lut);
            kmc_oklab target;
            target.L = clampf(orig.L + curr_err[x].L, 0.0f, 1.0f);
            target.a = orig.a + curr_err[x].a;
            target.b = orig.b + curr_err[x].b;

            uint8_t idx = find_nearest_sorted(target, sorted, opaque_n);
            out_indices[i] = idx;

            /* Cap runaway streaks on impossible colors while conserving normal error. */
            float eL = clampf(target.L - pal_lab[idx].L, -0.50f, 0.50f);
            float ea = clampf(target.a - pal_lab[idx].a, -0.35f, 0.35f);
            float eb = clampf(target.b - pal_lab[idx].b, -0.35f, 0.35f);

            int has_fwd = reverse ? (x > 0) : (x + 1 < width);
            int has_bwd = reverse ? (x + 1 < width) : (x > 0);
            size_t x_fwd = reverse ? (x - 1) : (x + 1);
            size_t x_bwd = reverse ? (x + 1) : (x - 1);

            if (has_fwd) {
                curr_err[x_fwd].L += eL * (7.0f / 16.0f);
                curr_err[x_fwd].a += ea * (7.0f / 16.0f);
                curr_err[x_fwd].b += eb * (7.0f / 16.0f);
            }
            if (y + 1 < height) {
                if (has_bwd) {
                    next_err[x_bwd].L += eL * (3.0f / 16.0f);
                    next_err[x_bwd].a += ea * (3.0f / 16.0f);
                    next_err[x_bwd].b += eb * (3.0f / 16.0f);
                }
                next_err[x].L += eL * (5.0f / 16.0f);
                next_err[x].a += ea * (5.0f / 16.0f);
                next_err[x].b += eb * (5.0f / 16.0f);
                if (has_fwd) {
                    next_err[x_fwd].L += eL * (1.0f / 16.0f);
                    next_err[x_fwd].a += ea * (1.0f / 16.0f);
                    next_err[x_fwd].b += eb * (1.0f / 16.0f);
                }
            }
        }

        kmc_oklab *tmp = curr_err;
        curr_err = next_err;
        next_err = tmp;
        memset(next_err, 0, width * sizeof(*next_err));
    }

    free(curr_err);
    free(next_err);
    return KMC_OK;
}

kmc_status kmc_remap(const uint8_t *pixels,
                     size_t width,
                     size_t height,
                     int channels,
                     const kmc_palette *palette,
                     uint8_t alpha_threshold,
                     int dither,
                     uint8_t *out_indices) {
    if (!pixels || !palette || !out_indices) {
        return KMC_ERR_INVALID_ARG;
    }
    if (channels != 3 && channels != 4) {
        return KMC_ERR_INVALID_ARG;
    }
    if (width == 0 || height == 0 || width > SIZE_MAX / height / (size_t)channels) {
        return KMC_ERR_INVALID_ARG;
    }
    if (palette->count < 1 || palette->count > KMC_MAX_COLORS) {
        return KMC_ERR_INVALID_ARG;
    }

    size_t total_pixels = width * height;
    float srgb_lut[256];
    build_srgb_lut(srgb_lut);

    sorted_pal_entry sorted[KMC_MAX_COLORS];
    int opaque_n = build_sorted_palette(palette, srgb_lut, sorted);

    if (opaque_n == 0) {
        memset(out_indices, 0, total_pixels);
        return KMC_OK;
    }

    if (dither) {
        return remap_dithered(pixels, width, height, channels, palette, alpha_threshold,
                              srgb_lut, sorted, opaque_n, out_indices);
    }
    return remap_nearest(pixels, total_pixels, channels, palette->has_transparency,
                         alpha_threshold, srgb_lut, sorted, opaque_n, out_indices);
}

kmc_status kmc_evaluate(const uint8_t *pixels,
                        size_t width,
                        size_t height,
                        int channels,
                        const kmc_palette *palette,
                        uint8_t alpha_threshold,
                        const uint8_t *indices,
                        kmc_metrics *out_metrics) {
    if (!pixels || !palette || !indices || !out_metrics) {
        return KMC_ERR_INVALID_ARG;
    }
    if (channels != 3 && channels != 4) {
        return KMC_ERR_INVALID_ARG;
    }
    if (width == 0 || height == 0 || width > SIZE_MAX / height / (size_t)channels) {
        return KMC_ERR_INVALID_ARG;
    }
    if (palette->count < 1 || palette->count > KMC_MAX_COLORS) {
        return KMC_ERR_INVALID_ARG;
    }

    float srgb_lut[256];
    build_srgb_lut(srgb_lut);

    kmc_oklab pal_lab[KMC_MAX_COLORS];
    for (int i = 0; i < palette->count; i++) {
        kmc_rgba c = palette->colors[i];
        pal_lab[i] = rgb_to_oklab_lut(c.r, c.g, c.b, srgb_lut);
    }

    size_t total = width * height;
    size_t opaque_count = 0;
    double sq_rgb_err = 0.0;
    double sum_de = 0.0;
    double max_de = 0.0;

    for (size_t i = 0; i < total; i++) {
        const uint8_t *px = pixels + i * (size_t)channels;
        if (palette->has_transparency && channels == 4 && px[3] < alpha_threshold) {
            continue;
        }
        uint8_t idx = indices[i];
        if ((int)idx >= palette->count) {
            return KMC_ERR_INVALID_ARG;
        }

        kmc_rgba q = palette->colors[idx];
        double dr = (double)px[0] - (double)q.r;
        double dg = (double)px[1] - (double)q.g;
        double db = (double)px[2] - (double)q.b;
        sq_rgb_err += dr * dr + dg * dg + db * db;

        kmc_oklab orig = rgb_to_oklab_lut(px[0], px[1], px[2], srgb_lut);
        double de = sqrt((double)kmc_oklab_dist2(orig, pal_lab[idx]));
        sum_de += de;
        if (de > max_de) {
            max_de = de;
        }
        opaque_count++;
    }

    if (opaque_count == 0) {
        out_metrics->psnr_db = HUGE_VAL;
        out_metrics->mean_oklab_de = 0.0;
        out_metrics->max_oklab_de = 0.0;
        return KMC_OK;
    }

    double mse = sq_rgb_err / (3.0 * (double)opaque_count);
    out_metrics->psnr_db = (mse == 0.0) ? HUGE_VAL : (10.0 * log10((255.0 * 255.0) / mse));
    out_metrics->mean_oklab_de = sum_de / (double)opaque_count;
    out_metrics->max_oklab_de = max_de;
    return KMC_OK;
}
