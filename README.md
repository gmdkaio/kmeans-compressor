# kmeans-compressor (`kmc`)

A pure C99 image color quantizer with a scriptable CLI and an interactive 24-bit ANSI terminal UI. `kmc` compresses 24-bit and 32-bit images into indexed PNG-8 files using K-Means++ clustering in the perceptual Oklab color space and optional serpentine Floyd-Steinberg dithering.

Zero external frameworks: only POSIX `<termios.h>` / `<poll.h>`, standard C99 (`-lm`), and vendored `stb_image.h` + `lodepng`.

![kmc interactive 24-bit ANSI TUI preview on kodim23](assets/tui_demo.png)

## How K-Means++ converges (live algorithm trace)

`kmc --trace-dir <dir>` exports `1280x720` PNG frames directly in pure C99 showing **Stage 1 (K-Means++ seeding)** and **Stage 2 (Lloyd refinement)**: quantized image, Oklab $\Delta E$ error heatmap, mean error curve, 2D Oklab `(a, b)` color cloud with centroid motion trails, and sorted palette bar.

**Autumn Mountain Lake (`K=16`, warm gold vs cobalt blue chroma spread):**

![K-Means++ trace on Autumn Mountain Lake](assets/trace_lake.gif)

**Moraine Lake (`K=16`, pine green, turquoise water, and snow peaks):**

![K-Means++ trace on Moraine Lake](assets/trace_moraine.gif)

## Benchmarks (Kodak Lossless True Color Suite)

Measured on the public-domain [Kodak Lossless True Color Image Suite](https://r0k.us/graphics/kodak/) (`768x512`, 24-bit lossless PNG, compiled with `-O3`):

| Image | Mode | Output size | vs PNG-24 | PSNR | Mean Oklab dE | Total time |
| --- | --- | --- | --- | --- | --- | --- |
| `kodim23` (Macaws) | Original PNG-24 | 544.5 KB | baseline | inf dB | 0.0000 |  |
| `kodim23` | `-k 16` (4-bit) | 37.5 KB | **-93.1% (14.5x)** | 25.36 dB | 0.0359 | 26.5 ms |
| `kodim23` | `-k 64` (8-bit) | 82.5 KB | **-84.9% (6.6x)** | 30.69 dB | 0.0176 | 39.1 ms |
| `kodim23` | `-k 256` (8-bit) | 160.0 KB | **-70.6% (3.4x)** | 34.21 dB | 0.0103 | 56.0 ms |
| `kodim23` | `-k 256 --dither` | 208.3 KB | **-61.8% (2.6x)** | 29.39 dB | 0.0167 | 105.6 ms |
| `kodim03` (Hats) | Original PNG-24 | 491.1 KB | baseline | inf dB | 0.0000 |  |
| `kodim03` | `-k 64` (8-bit) | 88.2 KB | **-82.0% (5.6x)** | 32.59 dB | 0.0123 | 42.1 ms |
| `kodim03` | `-k 256` (8-bit) | 161.8 KB | **-67.0% (3.0x)** | 37.36 dB | 0.0066 | 49.0 ms |
| `kodim03` | `-k 256 --dither` | 196.1 KB | **-60.1% (2.5x)** | 33.35 dB | 0.0100 | 94.2 ms |

> Note: Indexed PNG-8 shines on lossless 24-bit/32-bit PNGs, screenshots, diagrams, and illustrations (60% to 93% reduction, or exact `inf dB` lossless storage when an image has `<= K` unique colors). Already-compressed JPEGs often grow when re-encoded as PNG-8 because DEFLATE does not beat DCT on photographic noise.

### Visual comparison

**`kodim23` (Macaws): `544.5 KB` PNG-24 -> `160.0 KB` PNG-8 (-70.6%) / `208.3 KB` dithered (-61.8%)**

| Original PNG-24 (`544.5 KB`) | `kmc -k 256` (`160.0 KB`, `-70.6%`) | `kmc -k 256 -d` (`208.3 KB`, `-61.8%`) |
| --- | --- | --- |
| ![kodim23 original](assets/kodim23_orig.png) | ![kodim23 k256](assets/kodim23_k256.png) | ![kodim23 k256 dithered](assets/kodim23_k256_dither.png) |

**`kodim03` (Hats): `491.1 KB` PNG-24 -> `161.8 KB` PNG-8 (-67.0%, `37.36 dB`, mean Oklab dE `0.0066`)**

| Original PNG-24 (`491.1 KB`) | `kmc -k 256` (`161.8 KB`, `-67.0%`) |
| --- | --- |
| ![kodim03 original](assets/kodim03_orig.png) | ![kodim03 k256](assets/kodim03_k256.png) |

## Build and usage

```sh
make          # optimized C99 build (-O3) -> ./kmc
make test     # unit + PNG-8 round-trip tests under ASan/UBSan
make debug    # sanitized binary -> ./build/debug/kmc
```

### CLI mode

```sh
./kmc input.png -k 256 -o output.png
./kmc input.png -k 64 --dither --seed 42 -o output.png
./kmc input.png -k 16 --trace-dir frames/
```

Options:

- `-k <2..256>`: target palette size (default `64`)
- `-o <path>`: output indexed PNG-8 path (refuses to overwrite input, including symlinks and relative aliases)
- `--trace-dir <dir>`: export `1280x720` PNG frames of every K-Means++ seeding and Lloyd iteration step
- `-d`, `--dither`: enable serpentine Floyd-Steinberg error diffusion in Oklab
- `--seed <uint64>`: deterministic SplitMix64 seed
- `--samples <n>`: max opaque subsample pixels for K-Means++ (default `8192`)
- `--iters <n>`: max Lloyd refinement iterations (default `20`)

### Interactive TUI mode

Omit `-o` and `--trace-dir` to launch the live 24-bit ANSI half-block (`▀`) preview:

```sh
./kmc assets/kodim23_orig.png
```

| Key | Action |
| --- | --- |
| `←` / `→` or `h` / `l` | Step `K` through presets (`2..256`) with live preview and palette bar |
| `[` / `]` or `-` / `+` | Adjust `K` by `-1` / `+1` |
| `d` | Toggle serpentine Floyd-Steinberg dithering |
| `o` | Flip between original and quantized preview |
| `m` | Toggle live Oklab $\Delta E$ perceptual error heatmap |
| `e` | Encode full-res PNG-8 in memory and show exact file size, PSNR, and Oklab dE |
| `s` | Save non-destructively to `<stem>_k<K>[_dither].png` (steps to `_1.png` on collision) |
| `q` / `Esc` / `Ctrl-C` | Restore terminal cleanly and quit |

## How it works

1. **Perceptual Oklab clustering:** Pixels decode from sRGB gamma into linear light and then Björn Ottosson's Oklab `(L, a, b)` space, so squared distance matches human sensitivity rather than raw RGB coordinates.
2. **Deterministic K-Means++ with opaque-aware sampling:** Up to `8192` opaque pixels are sampled evenly across the image (ignoring transparent padding) and clustered using caller-seeded SplitMix64 K-Means++ plus Lloyd refinement. Empty clusters re-seed from the highest-error sample; images with fewer than `K` unique colors stop early with zero loss.
3. **Exact fast remapping + optional dithering:** Palette entries are sorted by lightness `L`. Nearest-neighbor lookup combines a 16,384-slot exact 24-bit RGB cache with lightness-sorted branch-and-bound pruning (zero approximation error). With `--dither`, error diffuses across two rolling row buffers (`O(width)` RAM) in serpentine order.
4. **Indexed PNG-8 packing:** `lodepng` packs scanlines into the smallest legal bit depth (`1`, `2`, `4`, or `8` bits per pixel) with a `PLTE` chunk. When transparency is present, index `0` is reserved so the `tRNS` chunk stays 1 byte long.
