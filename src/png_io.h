#ifndef KMC_PNG_IO_H
#define KMC_PNG_IO_H

#include "kmeans.h"

#include <stddef.h>
#include <stdint.h>

/* Return the smallest legal PNG palette bit depth (1, 2, 4, or 8) for count colors. */
unsigned kmc_png_bitdepth(int palette_count);

/*
 * Encode an indexed image (indices: width * height bytes) into an indexed PNG-8
 * buffer in memory using PLTE (+ minimal 1-byte tRNS when transparent).
 * Caller must free(*out_png) on success. Returns 0 on success, or lodepng error code.
 */
unsigned kmc_encode_png8(const uint8_t *indices,
                         size_t width,
                         size_t height,
                         const kmc_palette *palette,
                         unsigned char **out_png,
                         size_t *out_size);

/* Write an in-memory PNG buffer to disk. Returns 0 on success, or lodepng error code. */
unsigned kmc_write_png_file(const char *path,
                            const unsigned char *png_buf,
                            size_t png_size);

#endif
