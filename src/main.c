#define _POSIX_C_SOURCE 200809L

#include "kmeans.h"
#include "png_io.h"
#include "tui.h"
#include "viz.h"
#include "lodepng.h"
#include "stb_image.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static void print_usage(FILE *out, const char *prog) {
    fprintf(out,
            "usage: %s <input> [-o <output.png>] [options]\n"
            "\n"
            "  omit -o and --trace-dir to open the interactive 24-bit ANSI TUI\n"
            "\n"
            "options:\n"
            "  -k <2..256>        target palette colors (default: 64)\n"
            "  -o <path>          CLI mode: write indexed PNG-8 file (never overwrites input)\n"
            "  --trace-dir <dir>  export 1280x720 PNG frames of K-Means++ seeding & Lloyd steps\n"
            "  -d, --dither       enable serpentine Floyd-Steinberg dithering in Oklab\n"
            "  --seed <n>         deterministic PRNG seed (uint64)\n"
            "  --samples <n>      max subsample pixels for K-Means++ (default: 8192)\n"
            "  --iters <n>        max Lloyd iterations (default: 20)\n"
            "  -h, --help         show this help\n",
            prog);
}

static int parse_int(const char *s, int *out) {
    if (!s || !*s) return 0;
    errno = 0;
    char *end = NULL;
    long val = strtol(s, &end, 10);
    if (errno != 0 || *end != '\0' || val < -2147483647L || val > 2147483647L) {
        return 0;
    }
    *out = (int)val;
    return 1;
}

static int parse_u64(const char *s, uint64_t *out) {
    if (!s || !*s || s[0] == '-') return 0;
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 10);
    if (errno != 0 || *end != '\0') {
        return 0;
    }
    *out = (uint64_t)val;
    return 1;
}

static long file_size_bytes(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    fclose(f);
    return sz;
}

static int same_file_path(const char *a, const char *b) {
    if (strcmp(a, b) == 0) {
        return 1;
    }
    struct stat sa, sb;
    if (stat(a, &sa) == 0 && stat(b, &sb) == 0) {
        return (sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino);
    }
    return 0;
}

static double ms_between(clock_t t0, clock_t t1) {
    return 1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC;
}

int main(int argc, char **argv) {
    const char *in_path = NULL;
    const char *out_path = NULL;
    const char *trace_dir = NULL;
    kmc_options opts = kmc_default_options(64);

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(stdout, argv[0]);
            return 0;
        } else if (strcmp(arg, "-k") == 0) {
            if (i + 1 >= argc || !parse_int(argv[++i], &opts.k) ||
                opts.k < KMC_MIN_COLORS || opts.k > KMC_MAX_COLORS) {
                fprintf(stderr, "error: -k expects an integer between %d and %d\n",
                        KMC_MIN_COLORS, KMC_MAX_COLORS);
                return 1;
            }
        } else if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: -o expects an output path\n");
                return 1;
            }
            out_path = argv[++i];
        } else if (strcmp(arg, "--trace-dir") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --trace-dir expects a directory path\n");
                return 1;
            }
            trace_dir = argv[++i];
        } else if (strcmp(arg, "-d") == 0 || strcmp(arg, "--dither") == 0) {
            opts.dither = 1;
        } else if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc || !parse_u64(argv[++i], &opts.seed)) {
                fprintf(stderr, "error: --seed expects a non-negative 64-bit integer\n");
                return 1;
            }
        } else if (strcmp(arg, "--samples") == 0) {
            if (i + 1 >= argc || !parse_int(argv[++i], &opts.max_samples) || opts.max_samples < 1) {
                fprintf(stderr, "error: --samples expects a positive integer\n");
                return 1;
            }
        } else if (strcmp(arg, "--iters") == 0) {
            if (i + 1 >= argc || !parse_int(argv[++i], &opts.max_iters) || opts.max_iters < 1) {
                fprintf(stderr, "error: --iters expects a positive integer\n");
                return 1;
            }
        } else if (arg[0] == '-') {
            fprintf(stderr, "error: unknown option '%s'\n", arg);
            print_usage(stderr, argv[0]);
            return 1;
        } else if (!in_path) {
            in_path = arg;
        } else {
            fprintf(stderr, "error: unexpected argument '%s'\n", arg);
            return 1;
        }
    }

    if (!in_path) {
        print_usage(stderr, argv[0]);
        return 1;
    }

    if (out_path && same_file_path(in_path, out_path)) {
        fprintf(stderr, "error: output path must not overwrite the input file\n");
        return 1;
    }

    long in_bytes = file_size_bytes(in_path);
    int w = 0, h = 0, src_channels = 0;
    /* Decode to 4-channel RGBA so grayscale, RGB, and RGBA inputs share one clean path. */
    uint8_t *pixels = stbi_load(in_path, &w, &h, &src_channels, 4);
    if (!pixels) {
        fprintf(stderr, "error: failed to decode '%s': %s\n", in_path, stbi_failure_reason());
        return 1;
    }

    size_t width = (size_t)w;
    size_t height = (size_t)h;

    if (!out_path && !trace_dir) {
        int rc = kmc_tui_run(in_path, in_bytes, pixels, width, height, opts);
        stbi_image_free(pixels);
        return rc;
    }

    kmc_palette pal;
    clock_t t0 = clock();
    kmc_status st;
    if (trace_dir) {
        int frames = 0;
        st = kmc_viz_export_trace(pixels, width, height, 4, &opts, trace_dir, &pal, &frames);
        if (st != KMC_OK) {
            fprintf(stderr, "error: --trace-dir export failed (status %d)\n", (int)st);
            stbi_image_free(pixels);
            return 1;
        }
        printf("trace:   wrote %d frames (1280x720) to %s/frame_000.png\n", frames, trace_dir);
        printf("video:   ffmpeg -y -framerate 6 -i %s/frame_%%03d.png -c:v libx264 -pix_fmt yuv420p trace.mp4\n",
               trace_dir);
        if (!out_path) {
            stbi_image_free(pixels);
            return 0;
        }
    } else {
        st = kmc_fit(pixels, width, height, 4, &opts, &pal);
        if (st != KMC_OK) {
            fprintf(stderr, "error: kmc_fit failed (status %d)\n", (int)st);
            stbi_image_free(pixels);
            return 1;
        }
    }
    clock_t t1 = clock();

    uint8_t *indices = (uint8_t *)malloc(width * height);
    if (!indices) {
        fprintf(stderr, "error: out of memory allocating index buffer\n");
        stbi_image_free(pixels);
        return 1;
    }

    st = kmc_remap(pixels, width, height, 4, &pal, opts.alpha_threshold, opts.dither, indices);
    clock_t t2 = clock();
    if (st != KMC_OK) {
        fprintf(stderr, "error: kmc_remap failed (status %d)\n", (int)st);
        free(indices);
        stbi_image_free(pixels);
        return 1;
    }

    unsigned char *png_buf = NULL;
    size_t png_size = 0;
    unsigned png_err = kmc_encode_png8(indices, width, height, &pal, &png_buf, &png_size);
    clock_t t3 = clock();
    if (png_err != 0) {
        fprintf(stderr, "error: png encode failed: %s\n", lodepng_error_text(png_err));
        free(indices);
        stbi_image_free(pixels);
        return 1;
    }

    png_err = kmc_write_png_file(out_path, png_buf, png_size);
    if (png_err != 0) {
        fprintf(stderr, "error: failed to write '%s': %s\n", out_path, lodepng_error_text(png_err));
        free(png_buf);
        free(indices);
        stbi_image_free(pixels);
        return 1;
    }

    kmc_metrics m;
    kmc_evaluate(pixels, width, height, 4, &pal, opts.alpha_threshold, indices, &m);

    printf("input:   %s (%dx%d, %d ch", in_path, w, h, src_channels);
    if (in_bytes > 0) {
        printf(", %.1f KB", (double)in_bytes / 1024.0);
    }
    printf(")\n");

    printf("output:  %s (%d colors, %u-bit indexed PNG%s%s, %.1f KB",
           out_path,
           pal.count,
           kmc_png_bitdepth(pal.count),
           pal.has_transparency ? "+tRNS" : "",
           opts.dither ? ", dither" : "",
           (double)png_size / 1024.0);
    if (in_bytes > 0) {
        double pct = 100.0 * ((double)png_size - (double)in_bytes) / (double)in_bytes;
        printf(", %+.1f%% vs input", pct);
    }
    printf(")\n");

    printf("quality: PSNR ");
    if (isinf(m.psnr_db)) {
        printf("inf dB (exact)");
    } else {
        printf("%.2f dB", m.psnr_db);
    }
    printf(" | mean Oklab dE %.4f | max dE %.4f\n", m.mean_oklab_de, m.max_oklab_de);

    printf("timing:  fit %.1f ms | remap %.1f ms | encode %.1f ms | total %.1f ms\n",
           ms_between(t0, t1),
           ms_between(t1, t2),
           ms_between(t2, t3),
           ms_between(t0, t3));

    free(png_buf);
    free(indices);
    stbi_image_free(pixels);
    return 0;
}
