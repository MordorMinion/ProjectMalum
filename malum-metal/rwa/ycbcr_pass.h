/* The constants of ycbcr_frag.ll for a video picture.
 * SPDX-License-Identifier: MIT */
#ifndef MALUM_YCBCR_PASS_H
#define MALUM_YCBCR_PASS_H
#include "malum_gpu_proto.h"

/* For planes of m->w * m->h and of columns * rows samples. A chroma sample is level with the left one of its two pixels, and
 * between its two rows. */
static inline void ycbcr_constants(const struct mg_ycbcr *m, uint32_t columns, uint32_t rows, float k[5][4]) {
    const float unit = m->ten ? 65535.0f / 64 : 255; /* the shader reads a stored 1 as 1 / unit */
    const float *of[3] = {m->red, m->green, m->blue};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            k[i][j] = j < 3 ? of[i][j] * unit : of[i][j];
    k[3][0] = 1.0f / (float)m->w;
    k[3][1] = 1.0f / (float)m->h;
    k[3][2] = 1.0f / (float)(m->across * columns);
    k[3][3] = 1.0f / (float)(m->down * rows);
    k[4][0] = m->across == 2 ? 0.25f / (float)columns : 0;
    k[4][1] = k[4][2] = k[4][3] = 0;
}
#endif
