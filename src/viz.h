#ifndef KMC_VIZ_H
#define KMC_VIZ_H

#include "kmeans.h"

#include <stddef.h>
#include <stdint.h>

/* Map a pixel Oklab dE error (0.0..0.14+) to an inferno-style RGB heatmap color. */
kmc_rgba kmc_viz_heatmap_color(float oklab_de);

/*
 * Run kmc_fit_trace and write numbered 1280x720 PNG frames (frame_000.png, ...)
 * into out_dir visualizing K-Means++ seeding, Lloyd iterations, 2D Oklab (a, b)
 * centroid trails, Oklab dE error heatmap, convergence curve, and palette strip.
 * Returns KMC_OK on success.
 */
kmc_status kmc_viz_export_trace(const uint8_t *pixels,
                                size_t width,
                                size_t height,
                                int channels,
                                const kmc_options *opts,
                                const char *out_dir,
                                kmc_palette *out_palette,
                                int *out_frame_count);

#endif
