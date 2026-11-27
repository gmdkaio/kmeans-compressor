#ifndef KMC_TUI_H
#define KMC_TUI_H

#include "kmeans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Downscale an RGBA image into dst (dst_w * dst_h * 4 bytes) using area/box averaging.
 * Exposed so unit tests can verify downscaling without a TTY.
 */
void kmc_tui_downscale_rgba(const uint8_t *src,
                            size_t src_w,
                            size_t src_h,
                            uint8_t *dst,
                            size_t dst_w,
                            size_t dst_h);

/*
 * Build a non-destructive output path (<stem>_k<K>[_dither].png), appending
 * _1, _2, ... if a file already exists at that path. Returns 1 on success, 0 on error.
 */
int kmc_tui_build_save_path(const char *in_path,
                            int k,
                            int dither,
                            char *out_buf,
                            size_t out_buf_size);

/*
 * Launch the interactive 24-bit ANSI half-block TUI on a decoded RGBA image.
 * Returns 0 on normal exit, non-zero on terminal or allocation error.
 */
int kmc_tui_run(const char *in_path,
                long in_file_bytes,
                const uint8_t *pixels,
                size_t width,
                size_t height,
                kmc_options opts);

#endif
