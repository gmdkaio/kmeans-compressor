#ifndef KMC_KMEANS_H
#define KMC_KMEANS_H

#include <stddef.h>
#include <stdint.h>

#define KMC_MAX_COLORS 256
#define KMC_MIN_COLORS 2

typedef enum {
    KMC_OK = 0,
    KMC_ERR_INVALID_ARG = 1,
    KMC_ERR_ALLOC = 2
} kmc_status;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} kmc_rgba;

typedef struct {
    float L;
    float a;
    float b;
} kmc_oklab;

typedef struct {
    kmc_rgba colors[KMC_MAX_COLORS];
    int count;
    /* When 1, index 0 is transparent (0,0,0,0) for a 1-byte PNG tRNS chunk. */
    int has_transparency;
} kmc_palette;

/*
 * Quantizer configuration. Initialize with kmc_default_options(k).
 * max_iters == 0 or max_samples == 0 uses built-in defaults; negative values fail.
 * alpha_threshold == 0 treats all pixels as opaque (disables tRNS transparency).
 * seed is passed directly to SplitMix64 (including 0).
 */
typedef struct {
    int k;
    int max_iters;
    int max_samples;
    uint64_t seed;
    int dither;
    uint8_t alpha_threshold;
} kmc_options;

typedef struct {
    double psnr_db;
    double mean_oklab_de;
    double max_oklab_de;
} kmc_metrics;

typedef enum {
    KMC_STAGE_SEED = 0,
    KMC_STAGE_LLOYD = 1
} kmc_trace_stage;

typedef struct {
    kmc_trace_stage stage;
    int step;
    int k;
    const kmc_oklab *centroids;
    const kmc_oklab *samples;
    /* Sample-to-centroid index during KMC_STAGE_LLOYD; NULL during KMC_STAGE_SEED. */
    const int *assignments;
    size_t sample_count;
    float max_shift;
} kmc_trace_event;

typedef void (*kmc_trace_cb)(const kmc_trace_event *ev, void *user);

/* Color space conversions between 8-bit sRGB and perceptual Oklab. */
kmc_oklab kmc_rgb_to_oklab(uint8_t r, uint8_t g, uint8_t b);
kmc_rgba kmc_oklab_to_rgb(kmc_oklab c);
float kmc_oklab_dist2(kmc_oklab x, kmc_oklab y);

/* Deterministic SplitMix64 PRNG with caller-owned state (reentrant). */
uint64_t kmc_rng_next(uint64_t *state);
double kmc_rng_unit(uint64_t *state);

/* Default options for a target palette size k (2..256). */
kmc_options kmc_default_options(int k);

/* Fit up to opts->k palette colors from interleaved RGB (3) or RGBA (4) pixels. */
kmc_status kmc_fit(const uint8_t *pixels,
                   size_t width,
                   size_t height,
                   int channels,
                   const kmc_options *opts,
                   kmc_palette *out_palette);

/* Same as kmc_fit, invoking cb (if non-NULL) after each K-Means++ seed and Lloyd step. */
kmc_status kmc_fit_trace(const uint8_t *pixels,
                         size_t width,
                         size_t height,
                         int channels,
                         const kmc_options *opts,
                         kmc_palette *out_palette,
                         kmc_trace_cb cb,
                         void *user);

/*
 * Map every pixel to its nearest palette index (0..palette->count-1).
 * out_indices must hold width * height bytes (caller-allocated).
 * Set dither != 0 for serpentine Floyd-Steinberg error diffusion in Oklab.
 */
kmc_status kmc_remap(const uint8_t *pixels,
                     size_t width,
                     size_t height,
                     int channels,
                     const kmc_palette *palette,
                     uint8_t alpha_threshold,
                     int dither,
                     uint8_t *out_indices);

/* Measure RGB PSNR (dB) and Oklab perceptual error between original and quantized indices. */
kmc_status kmc_evaluate(const uint8_t *pixels,
                        size_t width,
                        size_t height,
                        int channels,
                        const kmc_palette *palette,
                        uint8_t alpha_threshold,
                        const uint8_t *indices,
                        kmc_metrics *out_metrics);

#endif
