#include "kmeans.h"

#include <math.h>

/* IEC 61966-2-1 sRGB transfer functions (gamma decoding / encoding). */
static float srgb_to_linear(uint8_t v) {
    float x = (float)v / 255.0f;
    if (x <= 0.04045f) {
        return x / 12.92f;
    }
    return powf((x + 0.055f) / 1.055f, 2.4f);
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
