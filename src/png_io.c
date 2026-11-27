#include "png_io.h"
#include "lodepng.h"

#include <limits.h>
#include <stdlib.h>

/* Matches lodepng's error code 48 ("empty input or invalid parameter"). */
#define KMC_PNG_ERR_INVALID_ARG 48u

unsigned kmc_png_bitdepth(int palette_count) {
    if (palette_count <= 2) return 1;
    if (palette_count <= 4) return 2;
    if (palette_count <= 16) return 4;
    return 8;
}

unsigned kmc_encode_png8(const uint8_t *indices,
                         size_t width,
                         size_t height,
                         const kmc_palette *palette,
                         unsigned char **out_png,
                         size_t *out_size) {
    if (!indices || !palette || !out_png || !out_size) {
        return KMC_PNG_ERR_INVALID_ARG;
    }
    if (width == 0 || height == 0 || width > UINT_MAX || height > UINT_MAX) {
        return KMC_PNG_ERR_INVALID_ARG;
    }
    if (palette->count < 1 || palette->count > KMC_MAX_COLORS) {
        return KMC_PNG_ERR_INVALID_ARG;
    }

    *out_png = NULL;
    *out_size = 0;

    LodePNGState state;
    lodepng_state_init(&state);

    /* Keep explicit indexed palette output rather than letting lodepng revert to RGB. */
    state.encoder.auto_convert = 0;

    unsigned bitdepth = kmc_png_bitdepth(palette->count);
    state.info_raw.colortype = LCT_PALETTE;
    state.info_raw.bitdepth = 8;
    state.info_png.color.colortype = LCT_PALETTE;
    state.info_png.color.bitdepth = bitdepth;

    unsigned err = 0;
    for (int i = 0; i < palette->count; i++) {
        kmc_rgba c = palette->colors[i];
        err = lodepng_palette_add(&state.info_raw, c.r, c.g, c.b, c.a);
        if (err) {
            lodepng_state_cleanup(&state);
            return err;
        }
        err = lodepng_palette_add(&state.info_png.color, c.r, c.g, c.b, c.a);
        if (err) {
            lodepng_state_cleanup(&state);
            return err;
        }
    }

    err = lodepng_encode(out_png, out_size, indices, (unsigned)width, (unsigned)height, &state);
    lodepng_state_cleanup(&state);
    return err;
}

unsigned kmc_write_png_file(const char *path,
                            const unsigned char *png_buf,
                            size_t png_size) {
    if (!path || !png_buf || png_size == 0) {
        return KMC_PNG_ERR_INVALID_ARG;
    }
    return lodepng_save_file(png_buf, png_size, path);
}
