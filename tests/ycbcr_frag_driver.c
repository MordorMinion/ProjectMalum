/* Runs ycbcr_frag.ll, compiled for this computer, for every pixel of small pictures and compares it with the same
 * calculation done directly: every format, every matrix, odd sizes. */
#include "rwa/ycbcr_pass.h"
#include "ycbcr_target.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef float float4 __attribute__((vector_size(16)));
struct plane {
    const uint8_t *bytes;
    uint32_t w, h, pitch, channels, ten;
};
float4 ycbcr_frag(float4 position, const struct plane *luma, const struct plane *chroma, const void *sampler,
                  const float *k);

static float texel(const struct plane *p, int x, int y, uint32_t c) {
    x = x < 0 ? 0 : x >= (int)p->w ? (int)p->w - 1 : x;
    y = y < 0 ? 0 : y >= (int)p->h ? (int)p->h - 1 : y;
    const uint8_t *row = p->bytes + (size_t)y * p->pitch;
    const uint32_t i = (uint32_t)x * p->channels + c;
    return p->ten ? (float)((const uint16_t *)row)[i] / 65535 : (float)row[i] / 255;
}
/* A texture unit: linear, clamped to the edge */
float4 host_sample(const struct plane *p, float u, float v) {
    const float x = u * (float)p->w - 0.5f, y = v * (float)p->h - 0.5f, fx = x - floorf(x),
                fy = y - floorf(y);
    float4 out = {0, 0, 0, 1};
    for (uint32_t c = 0; c < p->channels; c++) {
        const int x0 = (int)floorf(x), y0 = (int)floorf(y);
        out[c] = (texel(p, x0, y0, c) * (1 - fx) + texel(p, x0 + 1, y0, c) * fx) * (1 - fy) +
                 (texel(p, x0, y0 + 1, c) * (1 - fx) + texel(p, x0 + 1, y0 + 1, c) * fx) * fy;
    }
    return out;
}

static double stored(const struct plane *p, uint32_t x, uint32_t y, uint32_t c) {
    return texel(p, (int)x, (int)y, c) * (p->ten ? 65535.0 / 64 : 255.0);
}

int main(void) {
    enum { W = 67, H = 35, PITCH = 320 };
    static uint16_t luma[PITCH / 2 * H], chroma[PITCH / 2 * H];
    const char *matrices[] = {NULL, "ITU_R_601_4", "ITU_R_709_2", "ITU_R_2020"};
    double worst = 0;
    for (unsigned f = 0; f < sizeof malum_ycbcr_formats / sizeof *malum_ycbcr_formats; f++)
        for (unsigned m = 0; m < 4; m++) {
            const struct malum_ycbcr_format *s = &malum_ycbcr_formats[f];
            srand(f * 8 + m);
            for (unsigned i = 0; i < sizeof luma / 2; i++) {
                luma[i] = (uint16_t)(s->ten ? rand() & 0xffc0 : rand());
                chroma[i] = (uint16_t)(s->ten ? rand() & 0xffc0 : rand());
            }
            const struct malum_ycbcr_planes c = malum_ycbcr_planes(s, matrices[m], W, H, 0, PITCH, PITCH);
            struct mg_ycbcr picture = {.w = W, .h = H, .across = s->across, .down = s->down, .ten = s->ten};
            memcpy(picture.red, c.red, sizeof c.red);
            memcpy(picture.green, c.green, sizeof c.green);
            memcpy(picture.blue, c.blue, sizeof c.blue);
            const uint32_t columns = (W + s->across - 1u) / s->across, rows = (H + s->down - 1u) / s->down;
            float k[5][4] __attribute__((aligned(16)));
            ycbcr_constants(&picture, columns, rows, k);
            const struct plane l = {(const uint8_t *)luma, W, H, PITCH, 1, s->ten},
                               d = {(const uint8_t *)chroma, columns, rows, PITCH, 2, s->ten};
            for (uint32_t y = 0; y < H; y++)
                for (uint32_t x = 0; x < W; x++) {
                    /* where the pixel is, counted in chroma samples */
                    const double cx = (double)x / s->across,
                                 cy = s->down == 1 ? y : fmax(0, fmin(rows - 1, (y + 0.5) / 2 - 0.5)),
                                 fx = cx - floor(cx), fy = cy - floor(cy);
                    const uint32_t x0 = (uint32_t)cx, y0 = (uint32_t)cy, x1 = x0 + 1 < columns ? x0 + 1 : x0,
                                   y1 = y0 + 1 < rows ? y0 + 1 : y0;
                    double in[3] = {stored(&l, x, y, 0)};
                    for (uint32_t j = 0; j < 2; j++)
                        in[1 + j] =
                            (stored(&d, x0, y0, j) * (1 - fx) + stored(&d, x1, y0, j) * fx) * (1 - fy) +
                            (stored(&d, x0, y1, j) * (1 - fx) + stored(&d, x1, y1, j) * fx) * fy;
                    const float4 got =
                        ycbcr_frag((float4){(float)x + 0.5f, (float)y + 0.5f, 0, 1}, &l, &d, NULL, k[0]);
                    const float *rgb[3] = {c.red, c.green, c.blue};
                    for (int j = 0; j < 3; j++)
                        worst = fmax(worst, fabs(rgb[j][0] * in[0] + rgb[j][1] * in[1] + rgb[j][2] * in[2] +
                                                 rgb[j][3] - got[j]));
                    if (got[3] != 1) worst = 9;
                }
        }
    if (worst > 1e-3) {
        printf("off by %g\n", worst);
        return 1;
    }
    puts("ok");
    return 0;
}
