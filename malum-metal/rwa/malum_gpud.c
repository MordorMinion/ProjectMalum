/*
 * Project Malum -- malum_gpud: the GPU process behind WindowServer's Metal plug-in.
 *
 * Receives the Metal command stream of malum_gpu_proto.h and runs it on the Pi 5's V3D 7.1 through the HakiOS/DarwinTV
 * Metal-over-Gallium library (air_metal.c, MIT, Copyright (c) 2026 HakiOS contributors) and Mesa's v3d driver.
 *
 *   malum_gpud LIB.metallib MANIFEST [SKYLIGHT.metallib]
 *       (LIB: QuartzCore's default.metallib; MANIFEST: rwa/mk_manifest.py's output; SKYLIGHT: SkyLightShaders.air64.metallib)
 *
 * The plug-in is arm64e and freestanding and cannot link Mesa, which is why this is a process of its own.
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>
#include <mach/arm/thread_status.h>
#include <pwd.h>

#include "air_metal.h"
#include "nir_air.h"
#include "util/ralloc.h"
#include "malum_gpu_proto.h"
#include "pipeline_text.h"
#include "xr10.h"
#include "ycbcr_pass.h"
#ifdef GALLIUM_PANFROST
#include "xf86drm.h" /* ../drm-mali */
#endif

/* ---- manifest -------------------------------------------------------------------------------------------------- */
enum { SPEC_MAX_CONSTANTS = 96 };
struct spec {
    char name[96], base[64];
    struct rwa_constant c[SPEC_MAX_CONSTANTS];
    unsigned nc;
    void *bc;
    size_t bcsize;
};
static struct spec specs[1024];
static unsigned nspecs;

struct pipe_ent {
    char label[160];
    struct spec *v, *fs;
    struct rwa_render_shape shape;
};
static struct pipe_ent pipes[1024];
static unsigned npipes;

enum pipeline_state { PIPE_QUEUED, PIPE_BUILDING, PIPE_READY };

struct rcache {
    const struct pipe_ent *pipeline;
    unsigned fmt;
    enum pipeline_state state;
    int requested, warm;
    struct rwa_render *r;
    struct rwa_render_info info;
    struct rwa_texture_decl td[16]; /* the fragment stage's textures, as the module declares them */
    unsigned ntd;
    char why[600];
};
static struct rcache rcaches[2048];
static unsigned nrcache, nwarm, warmed, warm_refused; /* the last two: under pipeline_lock */
static pthread_mutex_t pipeline_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pipeline_work = PTHREAD_COND_INITIALIZER, pipeline_done = PTHREAD_COND_INITIALIZER;

/* RWA takes this lock during the Gallium phase of creation. AIR translation can run beside drawing. */
static pthread_mutex_t pipe_lock = PTHREAD_MUTEX_INITIALIZER;
static void pipe_enter(void) {
    pthread_mutex_lock(&pipe_lock);
}
static void pipe_leave(void) {
    pthread_mutex_unlock(&pipe_lock);
}

static unsigned hexval(const char *h, uint8_t *out) {
    unsigned n = (unsigned)strlen(h) / 2;
    if (n > 32) n = 32;
    for (unsigned i = 0; i < n; i++) {
        unsigned v = 0;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

static struct spec *find_spec(const char *name) {
    for (unsigned i = 0; i < nspecs; i++)
        if (!strcmp(specs[i].name, name)) return &specs[i];
    return NULL;
}

static struct air_metallib libraries[2]; /* QuartzCore's and, if there is one, SkyLight's */
static const char *manifest_path;

static const struct air_metallib_function *library_function(const char *name) {
    const size_t prefix = strlen(MG_SKYLIGHT);
    const int second = !strncmp(name, MG_SKYLIGHT, prefix);
    const struct air_metallib *library = &libraries[second];
    if (second) name += prefix;
    for (unsigned i = 0; i < library->num_functions; i++)
        if (library->functions[i].name && !strcmp(library->functions[i].name, name))
            return &library->functions[i];
    return NULL;
}

/* One line with its end, which it takes apart. -1: too long */
static int manifest_line(char *line) {
    char *tok[3 + SPEC_MAX_CONSTANTS]; /* "S name base", then the constants */
    unsigned nt = 0;
    int whole = strchr(line, '\n') != NULL;
    char *p = strtok(line, " \r\n");
    for (; p && nt < sizeof tok / sizeof *tok; p = strtok(NULL, " \r\n"))
        tok[nt++] = p;
    /* A specialisation short of constants still compiles, to a shader that draws something else. */
    if (p || !whole) {
        printf("manifest: line for %s is too long\n", nt > 1 ? tok[1] : "?");
        return -1;
    }
    if (!nt) return 0;
    if (tok[0][0] == 'S' && nt >= 3 && nspecs < sizeof specs / sizeof *specs) {
        struct spec *s = &specs[nspecs++];
        snprintf(s->name, sizeof s->name, "%s", tok[1]);
        snprintf(s->base, sizeof s->base, "%s", tok[2]);
        for (unsigned i = 3; i < nt && s->nc < SPEC_MAX_CONSTANTS; i++) {
            char *eq = strchr(tok[i], '=');
            if (!eq) continue;
            *eq = 0;
            s->c[s->nc].index = (unsigned)atoi(tok[i]);
            s->c[s->nc].size = hexval(eq + 1, s->c[s->nc].bytes);
            s->nc++;
        }
        const struct air_metallib_function *fn = library_function(s->base);
        if (fn) {
            s->bcsize = fn->bitcode_size;
            s->bc = malloc(s->bcsize);
            memcpy(s->bc, fn->bitcode, s->bcsize);
            rwa_constants_register(s->bc, s->bcsize, s->c, s->nc);
        }
    } else if (tok[0][0] == 'P' && nt >= 5 && npipes < sizeof pipes / sizeof *pipes) {
        struct spec *v = find_spec(tok[2]), *fs = find_spec(tok[3]);
        if (!v || !fs || !v->bc || !fs->bc) return 0;
        struct pipe_ent *pe = &pipes[npipes++];
        memset(pe, 0, sizeof *pe);
        snprintf(pe->label, sizeof pe->label, "%s", tok[1]);
        pe->v = v;
        pe->fs = fs;
        struct rwa_render_shape *shape = &pe->shape;
        shape->color_format[0] = (unsigned)atoi(tok[4]);
        shape->color_count = 1;
        shape->sample_count = 1;
        if (nt >= 12 && atoi(tok[5])) {
            shape->color_blend_count = 1;
            shape->color_blend[0] =
                (struct rwa_color_blend){.blending_enabled = 1,
                                         .rgb_blend_operation = (unsigned)atoi(tok[6]),
                                         .alpha_blend_operation = (unsigned)atoi(tok[6]),
                                         .source_rgb_blend_factor = (unsigned)atoi(tok[7]),
                                         .destination_rgb_blend_factor = (unsigned)atoi(tok[8]),
                                         .source_alpha_blend_factor = (unsigned)atoi(tok[9]),
                                         .destination_alpha_blend_factor = (unsigned)atoi(tok[10]),
                                         .write_mask = (unsigned)atoi(tok[11])};
        }
        for (unsigned i = 12; i < nt; i++) {
            unsigned a, b, c, d;
            if (tok[i][0] == 'a' && sscanf(tok[i] + 1, "%u:%u:%u:%u", &a, &b, &c, &d) == 4 &&
                a < RWA_MAX_VERTEX_ATTRIBUTES && d < RWA_MAX_VERTEX_BUFFERS)
                shape->vertex_attribute[a] =
                    (struct rwa_vertex_attribute){.format = b, .offset = c, .buffer_index = d};
            else if (tok[i][0] == 'l' && sscanf(tok[i] + 1, "%u:%u:%u:%u", &a, &b, &c, &d) == 4 &&
                     a < RWA_MAX_VERTEX_BUFFERS)
                shape->vertex_layout[a] =
                    (struct rwa_vertex_layout){.stride = b, .step_function = c, .step_rate = d};
        }
    }
    return 0;
}

static int load_library(const char *libpath, struct air_metallib *library) {
    int fd = open(libpath, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) {
        perror(libpath);
        return -1;
    }
    void *data = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (data == MAP_FAILED) {
        perror("mmap");
        return -1;
    }
    void *ctx = ralloc_context(NULL);
    const char *err = NULL;
    if (!air_metallib_parse(ctx, data, (size_t)st.st_size, library, &err)) {
        printf("metallib: %s\n", err ? err : "?");
        return -1;
    }
    return 0;
}

static int load_manifest(const char *manifest) {
    FILE *f = fopen(manifest, "r");
    if (!f) {
        perror(manifest);
        return -1;
    }
    static char line[8192];
    while (fgets(line, sizeof line, f)) {
        if (!strchr(line, '\n') && feof(f) && strlen(line) + 1 < sizeof line) strcat(line, "\n");
        if (manifest_line(line)) {
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    manifest_path = manifest;
    printf("manifest: %u specs, %u pipelines\n", nspecs, npipes);
    return 0;
}

static struct mg_ring *ring;

/* ---- device state ----------------------------------------------------------------------------------------------- */
static struct rwa_device *dev;

struct tex {
    uint64_t id;
    struct rwa_texture *t, *plane[2]; /* plane: what a video picture is made from */
    unsigned w, h, fmt, bpp, levels;
    int rt, surface;              /* surface: it, or a video picture's planes, in an IOSurface's memory */
    uint32_t number;              /* of the IOSurface that it is itself */
    uint64_t last_use, converted; /* converted: when a video picture was last made from its planes */
    unsigned dx0, dy0, dx1, dy1;
    struct mg_ycbcr video; /* a video picture in a surface (w is not 0): how to make `t` again */
};
static void dirty_full(struct tex *t) {
    t->dx0 = 0;
    t->dy0 = 0;
    t->dx1 = t->w;
    t->dy1 = t->h;
}
static void dirty_add(struct tex *t, long x, long y, long w, long h) {
    long x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > (long)t->w) x1 = t->w;
    if (y1 > (long)t->h) y1 = t->h;
    if (x1 <= x || y1 <= y) return;
    if (t->dx1 <= t->dx0 || t->dy1 <= t->dy0) {
        t->dx0 = (unsigned)x;
        t->dy0 = (unsigned)y;
        t->dx1 = (unsigned)x1;
        t->dy1 = (unsigned)y1;
        return;
    }
    if ((unsigned)x < t->dx0) t->dx0 = (unsigned)x;
    if ((unsigned)y < t->dy0) t->dy0 = (unsigned)y;
    if ((unsigned)x1 > t->dx1) t->dx1 = (unsigned)x1;
    if ((unsigned)y1 > t->dy1) t->dy1 = (unsigned)y1;
}
enum { TEXTURES = 4096 }; /* a desktop with ten programs has 700 */
static struct tex texs[TEXTURES];
static unsigned ntex;
static uint64_t frame_no;
static uint32_t client_caps;
static uint64_t textures_released;
static int dirty_since_finish;

/* The picture of the screen that the GPU still draws. The display waits for it, in the kernel, and WindowServer does not. There
 * is one at a time, which bounds how far the GPU can be behind, and until it is done nothing that it reads is written to. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    struct rwa_fence *fence; /* set: the thread waits for it */
    uint32_t surface;
    uint64_t frame; /* the last whose draws it has */
    int under_way;
    uint32_t departs; /* the surface of the one that has not gone to the GPU yet (depart()) */
} flight = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};

static void depart(void);
static void land(void) {
    depart();
    if (!flight.under_way) return;
    pthread_mutex_lock(&flight.lock);
    while (flight.surface)
        pthread_cond_wait(&flight.changed, &flight.lock);
    pthread_mutex_unlock(&flight.lock);
    rwa_fence_destroy(flight.fence);
    flight.fence = NULL;
    flight.under_way = 0;
}

static struct tex *tex_find(uint64_t id) {
    static uint16_t seen[TEXTURES]; /* where an entry was last time */
    uint16_t *at = &seen[id % TEXTURES];
    if (*at < ntex && texs[*at].id == id) return &texs[*at];
    for (unsigned i = 0; i < ntex; i++)
        if (texs[i].id == id) {
            *at = (uint16_t)i;
            return &texs[i];
        }
    return NULL;
}

/* Bytes for a pixel of an MTLPixelFormat, the same as malum_bpp() in the plug-in */
static unsigned fmt_bpp(unsigned fmt) {
    if (fmt == 1 || (fmt >= 10 && fmt <= 14)) return 1;
    if ((fmt >= 20 && fmt <= 25) || (fmt >= 30 && fmt <= 34) || (fmt >= 40 && fmt <= 43)) return 2;
    if ((fmt >= 103 && fmt <= 105) || (fmt >= 110 && fmt <= 115) || fmt == 552 || fmt == 553) return 8;
    return fmt >= 123 && fmt <= 125 ? 16 : 4;
}

static void finish(void) {
    char why[300] = "";
    land();
    if (dirty_since_finish && rwa_finish(dev, why, sizeof why)) printf("finish: %s\n", why);
    dirty_since_finish = 0;
}
/* Until the GPU is done with a texture */
static void wait_for_texture(const struct tex *e) {
    if (e->last_use == frame_no)
        finish();
    else if (flight.under_way && e->last_use == flight.frame)
        land();
}

static void tex_empty(struct tex *e) {
    if (e->t) rwa_texture_destroy(e->t);
    for (int i = 0; i < 2; i++)
        if (e->plane[i]) rwa_texture_destroy(e->plane[i]);
    e->t = e->plane[0] = e->plane[1] = NULL;
}

static void tex_drop(struct tex *e) {
    wait_for_texture(e);
    tex_empty(e);
    *e = texs[--ntex];
}

/* Targets that WindowServer has given back, for the next one of the same shape. It takes new ones for each picture, and to make
 * and destroy them takes many calls to the kernel, and a wait for the GPU. */
static struct tex spares[64];
static unsigned nspares;
#define SPARE_FRAMES 120u /* kept for so long */

static void spare_destroy(unsigned i) {
    wait_for_texture(&spares[i]);
    tex_empty(&spares[i]);
    spares[i] = spares[--nspares];
}

/* tex_drop() for a texture that may be of use again */
static void tex_retire(struct tex *e) {
    if (!e->rt || e->surface || e->video.w || e->plane[0]) {
        tex_drop(e);
        return;
    }
    if (nspares == sizeof spares / sizeof *spares) {
        unsigned oldest = 0;
        for (unsigned i = 1; i < nspares; i++)
            if (spares[i].last_use < spares[oldest].last_use) oldest = i;
        spare_destroy(oldest);
    }
    spares[nspares++] = *e;
    *e = texs[--ntex];
}

/* Its contents are any. The GPU may still read it for draws before; those that come now are in line behind them. */
static struct rwa_texture *spare_take(unsigned w, unsigned h, unsigned fmt, unsigned levels) {
    for (unsigned i = nspares; i-- > 0;) {
        if (spares[i].w != w || spares[i].h != h || spares[i].fmt != fmt || spares[i].levels != levels)
            continue;
        struct rwa_texture *t = spares[i].t;
        spares[i] = spares[--nspares];
        return t;
    }
    return NULL;
}

static void spares_age(void) {
    for (unsigned i = nspares; i-- > 0;)
        if (spares[i].last_use + SPARE_FRAMES < frame_no) spare_destroy(i);
}

static struct rwa_texture *tex_ready(struct tex *e);

static struct tex *tex_add(uint64_t id, struct rwa_texture *t, unsigned w, unsigned h, unsigned fmt,
                           unsigned levels, int rt) {
    struct tex *e = &texs[ntex++];
    *e = (struct tex){.id = id,
                      .t = t,
                      .w = w,
                      .h = h,
                      .fmt = fmt,
                      .bpp = fmt_bpp(fmt),
                      .levels = levels,
                      .rt = rt,
                      .last_use = frame_no};
    return e;
}

static struct rwa_texture *texture_make(unsigned w, unsigned h, unsigned fmt, unsigned levels, char *why,
                                        size_t ws) {
    struct rwa_texture_shape sh = {
        .pixel_format = fmt == XR10_FORMAT ? XR10_KEPT_AS : fmt,
        .type = 2,
        .width = w,
        .height = h,
        .depth = 1,
        .array_length = 1,
        .mip_levels = levels,
        .sample_count = 1,
        .usage = 1 | 4}; /* read + render target: a texture CoreAnimation sent may be drawn into later */
    return rwa_texture_create(dev, &sh, why, ws);
}

static struct tex *tex_make(uint64_t id, unsigned w, unsigned h, unsigned fmt, unsigned levels, int rt,
                            char *why, size_t ws) {
    if (ntex >= TEXTURES) {
        snprintf(why, ws, "texture table full");
        return NULL;
    }
    struct rwa_texture *t = texture_make(w, h, fmt, levels, why, ws);
    return t ? tex_add(id, t, w, h, fmt, levels, rt) : NULL;
}

static uint64_t tex_bytes(void) {
    uint64_t n = 0;
    for (unsigned i = 0; i < ntex; i++)
        if (texs[i].t) n += (uint64_t)texs[i].w * texs[i].h * texs[i].bpp;
    return n;
}

static void evict(void) {
    const uint64_t limit = 700ull << 20, target = 500ull << 20;
    /* Legacy clients never send releases. A negotiated client retains texture
     * IDs across presents, including render targets reused by later passes. */
    if ((client_caps & MG_CAP_TEX_RELEASE) || tex_bytes() < limit) return;
    while (tex_bytes() > target) {
        struct tex *old = NULL;
        for (unsigned i = 0; i < ntex; i++)
            if (texs[i].last_use + 2 < frame_no && (!old || texs[i].last_use < old->last_use)) old = &texs[i];
        if (!old) break;
        tex_drop(old);
    }
}

/* ---- upload pool: big buffers, so that a draw does not make a buffer object per argument. Two sets of them by turns, as the
 * GPU may still read those of the picture before -------------------------------------------------------------------- */
struct pool_buf {
    struct rwa_buffer *b;
    size_t cap, used;
};
static struct pool_set {
    struct pool_buf pool[64];
    unsigned npool;
    struct rwa_buffer *oversize[64];
    unsigned noversize;
} pools[2], *now = &pools[0];
#define POOL_BUF (4u << 20)

static int pool_alloc(const void *bytes, size_t len, struct rwa_buffer **out, size_t *off) {
    char why[300] = "";
    if (!len) return -1;
    size_t need = (len + 255) & ~(size_t)255;
    if (need > POOL_BUF) {
        if (now->noversize >= 64) return -1;
        struct rwa_buffer *b = rwa_buffer_create(dev, need, why, sizeof why);
        if (!b) return -1;
        memcpy(rwa_buffer_map(b), bytes, len);
        now->oversize[now->noversize++] = b;
        *out = b;
        *off = 0;
        return 0;
    }
    for (unsigned i = 0; i <= now->npool; i++) {
        if (i == now->npool) {
            if (now->npool >= 64) return -1;
            now->pool[now->npool].b = rwa_buffer_create(dev, POOL_BUF, why, sizeof why);
            if (!now->pool[now->npool].b) return -1;
            now->pool[now->npool].cap = POOL_BUF;
            now->pool[now->npool].used = 0;
            now->npool++;
        }
        if (now->pool[i].used + need <= now->pool[i].cap) {
            memcpy((uint8_t *)rwa_buffer_map(now->pool[i].b) + now->pool[i].used, bytes, len);
            *out = now->pool[i].b;
            *off = now->pool[i].used;
            now->pool[i].used += need;
            return 0;
        }
    }
    return -1;
}

/* The GPU is done with this set. */
static void pool_reset(void) {
    for (unsigned i = 0; i < now->npool; i++)
        now->pool[i].used = 0;
    for (unsigned i = 0; i < now->noversize; i++)
        rwa_buffer_destroy(now->oversize[i]);
    now->noversize = 0;
}

/* ---- draw accounting --------------------------------------------------------------------------------------------- */
static unsigned n_draws, n_ok, n_refused;
static int logged_drawn;
static char sentences[32][220];
static unsigned sentence_n[32], nsent;

static void note(const char *label, const char *why) {
    char key[220];
    snprintf(key, sizeof key, "%.60s: %.150s", label, why);
    for (unsigned i = 0; i < nsent; i++)
        if (!strcmp(sentences[i], key)) {
            sentence_n[i]++;
            return;
        }
    if (nsent < 32) {
        snprintf(sentences[nsent], sizeof sentences[0], "%s", key);
        sentence_n[nsent++] = 1;
        printf("refusal: %s\n", key);
    }
}

/* ---- texture swizzle baked into the texels (the library has none) --------------------------------------------------- */
static int swizzle_bakes(unsigned fmt) {
    return fmt == 1 || fmt == 10 || fmt == 30 || fmt == 70 || fmt == 80;
}
static unsigned char *bake_swizzle(const unsigned char *src, unsigned fmt, unsigned w, unsigned h,
                                   unsigned pitch, unsigned sw) {
    unsigned bpp = fmt == 1 || fmt == 10 ? 1 : fmt == 30 ? 2 : (fmt == 70 || fmt == 80) ? 4 : 0;
    if (!bpp) return NULL;
    unsigned char *out = malloc((size_t)w * h * 4);
    if (!out) return NULL;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            const unsigned char *p = src + (size_t)y * pitch + (size_t)x * bpp;
            unsigned char c[6] = {0, 255, 0, 0, 0, 255};
            if (fmt == 1)
                c[5] = p[0];
            else if (fmt == 10)
                c[2] = p[0];
            else if (fmt == 30) {
                c[2] = p[0];
                c[3] = p[1];
            } else if (fmt == 70) {
                c[2] = p[0];
                c[3] = p[1];
                c[4] = p[2];
                c[5] = p[3];
            } else {
                c[2] = p[2];
                c[3] = p[1];
                c[4] = p[0];
                c[5] = p[3];
            }
            unsigned char *o = out + ((size_t)y * w + x) * 4;
            for (int k = 0; k < 4; k++) {
                unsigned code = (sw >> (8 * k)) & 0xff;
                o[k] = c[code > 5 ? 2 + k : code];
            }
        }
    return out;
}

/* Whether targets can be in the memory of IOSurfaces: only with a driver for a GPU of this machine */
static int surfaces_work(void) {
#ifdef GALLIUM_PANFROST
    return !getenv("RWA_SOFTWARE");
#else
    return 0;
#endif
}

/* ---- messages ----------------------------------------------------------------------------------------------------- */
static void on_pass(const struct mg_pass *m, const uint8_t *init) {
    char why[600] = "";
    struct tex *e = tex_find(m->id);
    int fresh = 0;
    const unsigned levels = m->levels ? m->levels : 1, level = m->level;
    if (level >= levels) {
        printf("pass target with level %u of %u\n", level, levels);
        return;
    }
    if (e && (e->w != m->w || e->h != m->h || e->fmt != m->fmt || e->levels < levels || e->video.w ||
              (e->surface && !e->rt))) { /* a program's picture is not drawn into */
        tex_drop(e);
        e = NULL;
    }
    const int loads = m->load == 1 || level; /* `init` may be written by the CPU, which waits for no draws */
    if (!e) {
        struct rwa_texture *t = loads || ntex >= TEXTURES ? NULL : spare_take(m->w, m->h, m->fmt, levels);
        e = t ? tex_add(m->id, t, m->w, m->h, m->fmt, levels, 1)
              : tex_make(m->id, m->w, m->h, m->fmt, levels, 1, why, sizeof why);
        fresh = 1;
        if (!e) {
            printf("pass target %ux%u fmt %u, %u levels: %s\n", m->w, m->h, m->fmt, levels, why);
            return;
        }
    }
    e->rt = 1;
    e->last_use = frame_no;
    if (fresh || (m->load != 1 && !level)) dirty_full(e);
    const int has_init = init && !e->surface && m->init_len >= (size_t)m->pitch * m->h;
    for (unsigned l = 0; l < e->levels; l++) {
        const int clear = l == level && m->load == 2;
        if (!clear && (!fresh || (l == 0 && has_init))) continue;
        struct rwa_texture *const col[1] = {e->t};
        float c4[1][4] = {{0}};
        if (clear) memcpy(c4[0], m->clear, sizeof c4[0]);
        if (m->fmt == XR10_FORMAT) c4[0][3] = 1.0f;
        if (rwa_clear_pass_levels(col, &l, NULL, 1, 1, c4, NULL, NULL, NULL, why, sizeof why))
            printf("pass clear: %s\n", why);
        dirty_since_finish = 1;
    }
    if (has_init && !(level == 0 && m->load == 2)) {
        unsigned o3[3] = {0, 0, 0}, s3[3] = {m->w, m->h, 1};
        uint8_t *kept = m->fmt == XR10_FORMAT ? xr10_rows(init, m->w, m->h, m->pitch) : NULL;
        if (rwa_texture_write(e->t, 0, 0, o3, s3, kept ? kept : init, kept ? m->w * 4 : m->pitch, why,
                              sizeof why))
            printf("pass init: %s\n", why);
        free(kept);
    }
}

/* A target of WindowServer's, or a picture of a program's that it only reads; 0 when it is there. */
static int on_surface(const struct mg_surface *m, int target) {
#ifdef GALLIUM_PANFROST
    char why[600] = "";
    struct tex *e = tex_find(m->id);
    if (e) tex_drop(e);
    if (ntex >= TEXTURES || m->fmt == XR10_FORMAT) return -1; /* others would read Apple's bits there */
    const struct rwa_texture_shape sh = {
        .pixel_format = m->fmt, .type = 2, .width = m->w, .height = m->h, .usage = target ? 1 | 4 : 1};
    malum_drm_surface_owner(m->pid);
    struct rwa_texture *t = rwa_texture_from_surface(dev, &sh, (int)m->surface, 0, m->pitch, why, sizeof why);
    if (t) {
        e = tex_add(m->id, t, m->w, m->h, m->fmt, 1, target);
        e->surface = 1;
        e->number = m->surface;
        return 0;
    }
    note("surface", why);
#else
    (void)m, (void)target;
#endif
    return -1;
}

/* The texture `id` in this shape, ready for new contents */
static struct tex *tex_for_contents(uint64_t id, unsigned w, unsigned h, unsigned fmt, unsigned levels) {
    char why[600] = "";
    struct tex *e = tex_find(id);
    if (e && (e->w != w || e->h != h || e->fmt != fmt || e->levels != levels || e->rt || e->surface)) {
        tex_drop(e);
        e = NULL;
    }
    if (e) wait_for_texture(e); /* its draws must not see the new contents */
    if (!e) {
        evict();
        e = tex_make(id, w, h, fmt, levels, 0, why, sizeof why);
    }
    if (e)
        e->last_use = frame_no;
    else
        note("texture create", why);
    return e;
}

/* `bytes` holds all m->levels levels. */
static void on_tex(const struct mg_tex *m, const uint8_t *bytes) {
    char why[600] = "";
    const int bake = m->sw && m->sw != 0x05040302u && swizzle_bakes(m->fmt);
    const unsigned fmt = bake ? 70 : m->fmt, levels = m->levels ? m->levels : 1;
    struct tex *e = tex_for_contents(m->id, m->w, m->h, fmt, levels);
    if (!e) return;
    for (unsigned l = 0; l < levels; l++) {
        const unsigned w = m->w >> l ? m->w >> l : 1, h = m->h >> l ? m->h >> l : 1;
        const unsigned pitch = l ? w * fmt_bpp(m->fmt) : m->pitch, o3[3] = {0, 0, 0}, s3[3] = {w, h, 1};
        unsigned char *baked = bake                    ? bake_swizzle(bytes, m->fmt, w, h, pitch, m->sw)
                               : m->fmt == XR10_FORMAT ? xr10_rows(bytes, w, h, pitch)
                                                       : NULL;
        if (!baked && (bake || m->fmt == XR10_FORMAT)) return;
        if (rwa_texture_write(e->t, l, 0, o3, s3, baked ? baked : bytes, baked ? w * 4 : pitch, why,
                              sizeof why))
            note("texture write", why);
        free(baked);
        bytes += l ? mg_level_bytes(m->w, m->h, fmt_bpp(m->fmt), l) : m->len;
    }
}

static struct rwa_sampler *dflt_sampler(void) {
    static struct rwa_sampler *s;
    if (!s) {
        char why[300] = "";
        struct rwa_sampler_state ss = {.address = {0, 0, 0},
                                       .min_filter = 1,
                                       .mag_filter = 1,
                                       .mip_filter = 2,
                                       .compare_function = 0,
                                       .max_anisotropy = 1,
                                       .normalized_coordinates = 1,
                                       .lod_min = 0,
                                       .lod_max = 1000};
        s = rwa_sampler_create(dev, &ss, why, sizeof why);
    }
    return s;
}

static struct mg_samplers samplers; /* of the next draw */

static struct rwa_sampler *sampler_for(const struct mg_sampler *m) {
    static struct {
        struct mg_sampler key;
        struct rwa_sampler *s;
    } cache[64];
    static unsigned n;
    if (!m->set) return dflt_sampler();
    for (unsigned i = 0; i < n; i++)
        if (!memcmp(&cache[i].key, m, sizeof *m)) return cache[i].s;
    if (n == 64) {
        note("sampler", "more than 64 kinds");
        return dflt_sampler();
    }
    char why[300] = "";
    const struct rwa_sampler_state state = {
        .address = {m->address[0], m->address[1], m->address[2]},
        .min_filter = m->min_filter,
        .mag_filter = m->mag_filter,
        .mip_filter = m->mip_filter,
        .max_anisotropy = 1,
        .normalized_coordinates = m->normalized,
        .lod_min = m->lod_min,
        .lod_max = m->lod_max,
    };
    struct rwa_sampler *s = rwa_sampler_create(dev, &state, why, sizeof why);
    if (!s) note("sampler", why);
    cache[n].key = *m;
    cache[n].s = s ? s : dflt_sampler();
    return cache[n++].s;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static const struct pipe_ent *find_pipeline(const char *label) {
    static uint16_t seen[1024]; /* where a label was last time */
    unsigned hash = 5381;
    for (const char *c = label; *c; c++)
        hash = hash * 33 + (unsigned char)*c;
    uint16_t *at = &seen[hash % (sizeof seen / sizeof *seen)];
    if (*at < npipes && !strcmp(pipes[*at].label, label)) return &pipes[*at];
    for (unsigned i = 0; i < npipes; i++)
        if (!strcmp(pipes[i].label, label)) {
            *at = (uint16_t)i;
            return &pipes[i];
        }
    return NULL;
}

/* The entries never move, and the worker that builds one writes its results before publishing PIPE_READY. */
static struct rcache *pipeline_slot(const struct pipe_ent *pipeline, unsigned fmt) {
    for (unsigned i = 0; i < nrcache; i++)
        if (rcaches[i].pipeline == pipeline && rcaches[i].fmt == fmt) return &rcaches[i];
    if (nrcache == sizeof rcaches / sizeof *rcaches) return NULL;
    struct rcache *rc = &rcaches[nrcache++];
    rc->pipeline = pipeline;
    rc->fmt = fmt;
    rc->state = PIPE_QUEUED;
    return rc;
}

static struct rcache *render_for(const struct pipe_ent *pipeline, unsigned fmt, const char **why) {
    pthread_mutex_lock(&pipeline_lock);
    struct rcache *rc = pipeline_slot(pipeline, fmt);
    if (!rc) {
        *why = "pipeline table full";
    } else if (rc->state != PIPE_READY) {
        /* CoreAnimation does not repeat a draw, so a picture that comes late is better than one with a hole. */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 10; /* the plug-in waits 20 s for an answer */
        rc->requested = 1;
        pthread_cond_signal(&pipeline_work);
        while (rc->state != PIPE_READY && !pthread_cond_timedwait(&pipeline_done, &pipeline_lock, &until))
            ;
    }
    if (rc && rc->state != PIPE_READY) {
        *why = "pipeline build pending";
        rc = NULL;
    } else if (rc && !rc->r) {
        *why = rc->why;
        rc = NULL;
    }
    pthread_mutex_unlock(&pipeline_lock);
    return rc;
}

/* What a function is called in its library */
static const char *entry_name(const struct spec *s) {
    const size_t prefix = strlen(MG_SKYLIGHT);
    return strncmp(s->base, MG_SKYLIGHT, prefix) ? s->base : s->base + prefix;
}

static void build_pipeline(struct rcache *rc) {
    const struct pipe_ent *pe = rc->pipeline;
    const char *label = pe->label;
    struct rwa_render_shape shape = pe->shape;
    shape.color_format[0] = rc->fmt;
    if (rc->fmt == XR10_FORMAT) { /* the alpha of what it is kept as stays 1 */
        shape.color_format[0] = XR10_KEPT_AS;
        if (!shape.color_blend_count)
            shape.color_blend[0] = (struct rwa_color_blend){.write_mask = XR10_COLOURS};
        shape.color_blend_count = 1;
        shape.color_blend[0].write_mask &= XR10_COLOURS;
    }
    double t0 = now_ms();
    rc->r = rwa_render_create(dev, pe->v->bc, pe->v->bcsize, entry_name(pe->v), pe->fs->bc, pe->fs->bcsize,
                              entry_name(pe->fs), &shape, &rc->info, rc->why, sizeof rc->why);
    double dt = now_ms() - t0;
    if (dt > 500) printf("pipeline %s fmt %u: %.0f ms\n", label, rc->fmt, dt);
    if (rc->r) {
        char w2[400] = "";
        if (rwa_module_textures(dev, pe->fs->bc, pe->fs->bcsize, entry_name(pe->fs), rc->td, 16, &rc->ntd, w2,
                                sizeof w2)) {
            printf("textures of %s: %s\n", label, w2);
            rc->ntd = 0;
        }
    }
}

static struct rcache *queued_pipeline(void) {
    struct rcache *warm = NULL;
    for (unsigned i = 0; i < nrcache; i++) {
        struct rcache *rc = &rcaches[i];
        if (rc->state != PIPE_QUEUED) continue;
        if (rc->requested) return rc;
        if (!warm) warm = rc;
    }
    return warm;
}

static void *pipeline_worker(void *unused) {
    (void)unused;
    double start = now_ms();
    pthread_mutex_lock(&pipeline_lock);
    for (;;) {
        struct rcache *rc = queued_pipeline();
        if (!rc) {
            pthread_cond_wait(&pipeline_work, &pipeline_lock);
            continue;
        }
        rc->state = PIPE_BUILDING;
        pthread_mutex_unlock(&pipeline_lock);
        build_pipeline(rc);
        pthread_mutex_lock(&pipeline_lock);
        rc->state = PIPE_READY;
        pthread_cond_broadcast(&pipeline_done);
        if (rc->warm) {
            if (rc->r)
                warmed++;
            else {
                warm_refused++;
                printf("warm %s fmt %u: %s\n", rc->pipeline->label, rc->fmt, rc->why);
            }
            if (warmed + warm_refused == nwarm)
                printf("warmed %u pipelines (%u refused) in %.1f s\n", warmed, warm_refused,
                       (now_ms() - start) / 1e3);
        }
    }
    return NULL;
}

/* One worker for each core: AIR translation, nearly all of the work, takes no lock. */
static int start_pipeline_workers(void) {
    for (unsigned i = 0; i < npipes; i++) {
        const struct pipe_ent *pe = find_pipeline(pipes[i].label);
        unsigned fmt = pipes[i].shape.color_format[0] ? pipes[i].shape.color_format[0] : 80;
        pipeline_slot(pe, fmt)->warm = 1; /* at most npipes entries, fewer than the cache capacity */
    }
    nwarm = nrcache;
    if (nwarm == 0)
        printf("warmed 0 pipelines (0 refused) in 0.0 s\n"); /* start-desktop.sh waits for this line */
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    for (long i = 0; i < (cores < 1 ? 1 : cores > 8 ? 8 : cores); i++) {
        pthread_t worker;
        int error = pthread_create(&worker, NULL, pipeline_worker, NULL);
        if (error) {
            fprintf(stderr, "pipeline worker: %s\n", strerror(error));
            if (i == 0) return -1;
            break;
        }
    }
    return 0;
}

/* What a declared slot gets when CoreAnimation bound nothing the daemon has, or bound a 2D texture where the shader wants
 * another kind (the plug-in only sends 2D ones): a transparent 1x1 for 2D, and for 3D a 2x2x2 cube whose corners are
 * their own coordinates -- with linear filtering that is the identity, so a colour LUT the daemon lacks changes nothing. */
static struct rwa_texture *dummy_tex(unsigned type, unsigned element) {
    static struct rwa_texture *cache[2][3];
    unsigned ti = type == 7 ? 1 : 0, ei = element == RWA_ELEMENT_INT    ? 1
                                          : element == RWA_ELEMENT_UINT ? 2
                                                                        : 0;
    if (type != 2 && type != 7) return NULL;
    if (cache[ti][ei]) return cache[ti][ei];
    char why[400] = "";
    unsigned fmt = ei == 1 ? 74 : ei == 2 ? 73 : 70; /* RGBA8Sint, RGBA8Uint, RGBA8Unorm */
    unsigned n = ti ? 2 : 1;
    struct rwa_texture_shape sh = {.pixel_format = fmt,
                                   .type = type,
                                   .width = n,
                                   .height = n,
                                   .depth = ti ? 2 : 1,
                                   .array_length = 1,
                                   .mip_levels = 1,
                                   .sample_count = 1,
                                   .usage = 1};
    struct rwa_texture *t = rwa_texture_create(dev, &sh, why, sizeof why);
    if (!t) {
        printf("dummy texture type %u: %s\n", type, why);
        return NULL;
    }
    uint8_t px[2 * 2 * 2 * 4];
    memset(px, 0, sizeof px);
    if (ti)
        for (unsigned z = 0; z < 2; z++)
            for (unsigned y = 0; y < 2; y++)
                for (unsigned x = 0; x < 2; x++) {
                    uint8_t *q = px + ((z * 2 + y) * 2 + x) * 4;
                    q[0] = x ? 255 : 0;
                    q[1] = y ? 255 : 0;
                    q[2] = z ? 255 : 0;
                    q[3] = 255;
                }
    unsigned o3[3] = {0, 0, 0}, s3[3] = {n, n, ti ? 2 : 1};
    if (rwa_texture_write(t, 0, 0, o3, s3, px, n * 4, why, sizeof why))
        printf("dummy texture write: %s\n", why);
    return cache[ti][ei] = t;
}

#ifdef GALLIUM_PANFROST
/* The surfaces that the next piece of work for the GPU reads. A program may have handed one over while the GPU still draws
 * its picture (MALI_SURFACE_WRITING), so it is waited for before that work goes off: 50 ms at most, and then the picture
 * may be an old one. */
static uint32_t shown[32]; /* MALI_MAX_SURFACES */
static unsigned n_shown, n_too_late;

static void shows_surface(const struct tex *t) {
    if (!t->number || n_shown == sizeof shown / sizeof *shown) return;
    for (unsigned i = 0; i < n_shown; i++)
        if (shown[i] == t->number) return;
    shown[n_shown++] = t->number;
}
static void wait_for_surfaces(void) {
    if (n_shown && malum_drm_surfaces_wait(shown, n_shown, 50000) == -ETIMEDOUT && !(n_too_late++ % 100))
        printf("the picture of a surface was not done in 50 ms (%u times)\n", n_too_late);
    n_shown = 0;
}
#else
static void shows_surface(const struct tex *t) {
    (void)t;
}
#endif

static void draw_ready(const struct mg_draw *m, const uint8_t *data, struct tex *rt, struct rcache *rc) {
    char why[1024] = "";
    const struct pipe_ent *pe = rc->pipeline;

    int is_stream[16] = {0};
    unsigned nstreams = 0;
    for (unsigned k = 0; k < RWA_MAX_VERTEX_ATTRIBUTES; k++)
        if (pe->shape.vertex_attribute[k].format && pe->shape.vertex_attribute[k].buffer_index < 16) {
            unsigned bi = pe->shape.vertex_attribute[k].buffer_index;
            is_stream[bi] = 1;
            if (bi + 1 > nstreams) nstreams = bi + 1;
        }
    struct rwa_buffer *vbufs[16] = {0}, *fbufs[16] = {0};
    struct rwa_buffer_bind vtab[16], ftab[16];
    struct rwa_vertex_stream streams[16];
    memset(vtab, 0, sizeof vtab);
    memset(ftab, 0, sizeof ftab);
    memset(streams, 0, sizeof streams);
    unsigned nvb = 0, nfb = 0;
    const uint8_t *p = data;
    for (unsigned i = 0; i < 16; i++) {
        if (m->vb_len[i]) {
            struct rwa_buffer *b;
            size_t off;
            if (pool_alloc(p, m->vb_len[i], &b, &off)) {
                n_refused++;
                note(m->label, "upload pool exhausted");
                return;
            }
            if (is_stream[i]) {
                streams[i].buffer = b;
                streams[i].offset = off;
            } else {
                vbufs[i] = b;
                vtab[i].buffer = b;
                vtab[i].offset = off;
                nvb = i + 1;
            }
            p += m->vb_len[i];
        }
    }
    for (unsigned i = 0; i < 16; i++) {
        if (m->fb_len[i]) {
            struct rwa_buffer *b;
            size_t off;
            if (pool_alloc(p, m->fb_len[i], &b, &off)) {
                n_refused++;
                note(m->label, "upload pool exhausted");
                return;
            }
            fbufs[i] = b;
            ftab[i].buffer = b;
            ftab[i].offset = off;
            nfb = i + 1;
            p += m->fb_len[i];
        }
    }
    struct rwa_buffer *ib = NULL;
    size_t ibo = 0;
    if (m->indexed) {
        if (!m->ib_len || pool_alloc(p, m->ib_len, &ib, &ibo)) {
            n_refused++;
            note(m->label, "index data missing");
            return;
        }
        p += m->ib_len;
    }
    struct rwa_texture *ftex[32] = {0};
    unsigned nft = 0;
    for (unsigned i = 0; i < 32; i++) {
        if (!m->ft_kind[i]) continue;
        struct tex *t = tex_find(m->ft_id[i]);
        if (t) {
            t->last_use = frame_no;
            shows_surface(t);
            ftex[i] = tex_ready(t);
            nft = i + 1;
        }
    }
    for (unsigned k = 0; k < rc->ntd; k++) {
        unsigned ix = rc->td[k].index;
        if (ix >= 32) continue;
        unsigned ty = rc->td[k].type_known ? rc->td[k].type : 2;
        if (ftex[ix] && ty == 2) continue;
        struct rwa_texture *dt = dummy_tex(ty, rc->td[k].element);
        if (!dt) {
            n_refused++;
            note(m->label, "a texture slot of a kind the daemon cannot stand in for");
            return;
        }
        ftex[ix] = dt;
        if (ix + 1 > nft) nft = ix + 1;
    }
    struct rwa_sampler *fsmp[16] = {0};
    unsigned ns = rc->info.fragment_samplers > 16 ? 16 : rc->info.fragment_samplers;
    for (unsigned i = 0; i < ns; i++)
        fsmp[i] = sampler_for(&samplers.fragment[i]);

    struct rwa_texture *const col[1] = {rt->t};
    struct rwa_draw d;
    memset(&d, 0, sizeof d);
    d.color = col;
    d.color_level = &m->rt_level;
    d.color_count = 1;
    d.primitive = m->prim;
    d.vertex_start = m->indexed ? 0 : m->start;
    d.vertex_count = m->count;
    d.instance_count = m->inst ? m->inst : 1;
    d.vertex.buffers = vbufs;
    d.vertex.buffer_count = nvb;
    d.fragment.buffers = fbufs;
    d.fragment.buffer_count = nfb;
    d.fragment.textures = ftex;
    d.fragment.texture_count = nft;
    d.fragment.samplers = fsmp;
    d.fragment.sampler_count = ns;
    d.vertex_streams = streams;
    d.vertex_stream_count = nstreams;
    d.vertex_buffer_table = vtab;
    d.vertex_buffer_table_count = nvb;
    d.fragment_buffer_table = ftab;
    d.fragment_buffer_table_count = nfb;
    if (m->indexed) {
        d.index_buffer = ib;
        d.index_type = m->itype;
        d.index_buffer_offset = ibo;
        d.base_vertex = m->base_vertex;
    }
    if (m->has_vp) d.viewport = m->vp;
    if (m->has_sc) d.scissor = m->sc;
    double td = now_ms();
    if (rwa_render_draw(rc->r, &d, why, sizeof why)) {
        n_refused++;
        note(m->label, why);
        return;
    }
    td = now_ms() - td;
    if (td > 200) printf("slow draw %s fmt %u: %.0f ms\n", m->label, rt->fmt, td);
    dirty_since_finish = 1;
    n_ok++;
    if (m->rt_level) return; /* only level 0 is ever shown */
    if (m->has_sc)
        dirty_add(rt, m->sc[0], m->sc[1], m->sc[2], m->sc[3]);
    else if (m->has_vp)
        dirty_add(rt, (long)m->vp[0], (long)m->vp[1], (long)m->vp[2], (long)m->vp[3]);
    else
        dirty_full(rt);
}

/* ---- video pictures ------------------------------------------------------------------------------------------------ */
static const unsigned char ycbcr_air[] = {
#embed "ycbcr_frag.air"
};

/* The library's shaders know nothing of Y'CbCr, so a pass makes the picture RGB: with 8 and with 10 bits. Made at the start,
 * as rwa_render_create() takes the lock that dispatch() runs under. */
static struct rwa_render *ycbcr_pipeline[2];
static void ycbcr_start(void) {
    for (int ten = 0; ten < 2; ten++) {
        char why[600] = "";
        const struct rwa_render_shape shape = {
            .color_format = {ten ? 90 : 70}, .color_count = 1, .sample_count = 1};
        struct rwa_render_info info;
        ycbcr_pipeline[ten] = rwa_render_create(dev, NULL, 0, NULL, ycbcr_air, sizeof ycbcr_air, "ycbcr_frag",
                                                &shape, &info, why, sizeof why);
        if (!ycbcr_pipeline[ten]) note("video pipeline", why);
    }
}

/* One of the two planes as a texture: the surface's memory, or a texture of its own with `bytes` as contents */
static struct rwa_texture *ycbcr_plane(struct rwa_texture *t, const struct mg_ycbcr *m, int chroma,
                                       const uint8_t *bytes, char *why, size_t ws) {
    const unsigned pitch = chroma ? m->chroma_pitch : m->luma_pitch, o3[3] = {0, 0, 0};
    const struct rwa_texture_shape sh = {.pixel_format = chroma ? (m->ten ? 60 : 30) : (m->ten ? 20 : 10),
                                         .type = 2,
                                         .width = chroma ? (m->w + m->across - 1) / m->across : m->w,
                                         .height = chroma ? (m->h + m->down - 1) / m->down : m->h,
                                         .depth = 1,
                                         .array_length = 1,
                                         .mip_levels = 1,
                                         .sample_count = 1,
                                         .usage = 1};
    if (m->surface) {
        if (t) return t;
#ifdef GALLIUM_PANFROST
        malum_drm_surface_owner(m->pid);
#endif
        return rwa_texture_from_surface(dev, &sh, (int)m->surface, chroma ? m->chroma_offset : m->luma_offset,
                                        pitch, why, ws);
    }
    if (!t) t = rwa_texture_create(dev, &sh, why, ws);
    const unsigned s3[3] = {sh.width, sh.height, 1};
    if (t && rwa_texture_write(t, 0, 0, o3, s3, bytes, pitch, why, ws)) note("video plane", why);
    return t;
}

/* The kernel imports 64 surfaces at a time, and a video has about ten. The planes of the picture that has not changed for the
 * longest time can go: its RGB texture stays. 0: there are none */
static int ycbcr_forget_planes(void) {
    struct tex *old = NULL;
    for (unsigned i = 0; i < ntex; i++)
        if (texs[i].surface && texs[i].plane[1] && (!old || texs[i].converted < old->converted))
            old = &texs[i];
    if (!old) return 0;
    finish();
    for (int i = 0; i < 2; i++) {
        rwa_texture_destroy(old->plane[i]);
        old->plane[i] = NULL;
    }
    return 1;
}

/* WindowServer keeps a texture for every surface of a video, some 10 to 30, but shows each only for a moment, and has to
 * convert it again when it holds the next picture. With 12 videos the RGB textures took 1.4 GB. One that was not drawn
 * lately is given up; a draw that needs it after all makes it again. */
static void ycbcr_give_up(void) {
    for (unsigned i = 0; i < ntex; i++)
        if (texs[i].video.w && texs[i].t && texs[i].last_use + 3 < frame_no) {
            finish();
            tex_empty(&texs[i]);
        }
}

static int on_ycbcr(const struct mg_ycbcr *m, const uint8_t *planes, size_t len) {
    if (!m->w || !m->h || m->w > 16384 || m->h > 16384 || m->across - 1 > 1 || m->down - 1 > 1 ||
        m->ten > 1 || m->luma_pitch > 1u << 20 || m->chroma_pitch > 1u << 20)
        return -1;
    const unsigned columns = (m->w + m->across - 1) / m->across, rows = (m->h + m->down - 1) / m->down;
    const size_t luma = (size_t)m->luma_pitch * m->h, chroma = (size_t)m->chroma_pitch * rows;
    if (m->luma_pitch < m->w << m->ten || m->chroma_pitch < columns << (1 + m->ten) ||
        len != (m->surface ? 0 : luma + chroma) || (m->surface && !(client_caps & MG_CAP_SURFACE)))
        return -1;
    char why[600] = "";
    /* The pass comes after the draws that are queued, so these still get the old picture. */
    struct tex *e = tex_find(m->id);
    const unsigned fmt = m->ten ? 90 : 70;
    if (e && (e->w != m->w || e->h != m->h || e->fmt != fmt || e->rt || e->surface != !!m->surface)) {
        tex_drop(e);
        e = NULL;
    }
    if (!e) e = tex_for_contents(m->id, m->w, m->h, fmt, 1);
    struct rwa_render *r = e ? ycbcr_pipeline[m->ten] : NULL;
    if (!r) return 0;
    if (!e->t && !(e->t = texture_make(m->w, m->h, fmt, 1, why, sizeof why))) {
        note("video picture", why);
        return 0;
    }
    if (m->surface) e->video = *m;
    e->last_use = frame_no;
    e->surface = !!m->surface;
    e->converted = frame_no;
    for (int i = 0; i < 2; i++) {
        const uint8_t *bytes = planes ? planes + (i ? luma : 0) : NULL;
        while (!(e->plane[i] = ycbcr_plane(e->plane[i], m, i, bytes, why, sizeof why)))
            if (!m->surface || !ycbcr_forget_planes()) {
                note("video plane", why);
                tex_empty(e); /* rather nothing than an old picture */
                return 0;
            }
    }
    float k[5][4];
    ycbcr_constants(m, columns, rows, k);
    struct rwa_buffer *b[1];
    struct rwa_buffer_bind at[1] = {{0}};
    if (pool_alloc(k, sizeof k, &b[0], &at[0].offset)) return 0;
    at[0].buffer = b[0];
    struct rwa_texture *const target[1] = {e->t};
    struct rwa_sampler *const linear[1] = {dflt_sampler()};
    struct rwa_draw d = {.color = target,
                         .color_count = 1,
                         .clear_color = (const float[4]){0}, /* so that the old picture is not read */
                         .primitive = 4,
                         .vertex_count = 4,
                         .instance_count = 1};
    d.fragment.buffers = b;
    d.fragment.buffer_count = 1;
    d.fragment.textures = e->plane;
    d.fragment.texture_count = 2;
    d.fragment.samplers = linear;
    d.fragment.sampler_count = 1;
    d.fragment_buffer_table = at;
    d.fragment_buffer_table_count = 1;
    if (rwa_render_draw(r, &d, why, sizeof why))
        note("video picture", why);
    else
        dirty_since_finish = 1;
    return 0;
}

/* The texture for use by the GPU; a video picture that was given up is made again. */
static struct rwa_texture *tex_ready(struct tex *e) {
    if (!e->t && e->video.w) {
        const struct mg_ycbcr m = e->video;
        (void)on_ycbcr(&m, NULL, 0);
    }
    return e->t;
}

static void on_draw(const struct mg_draw *m, const uint8_t *data) {
    n_draws++;
    struct tex *rt = tex_find(m->rt_id);
    if (!rt) {
        n_refused++;
        note(m->label, "no render target");
        return;
    }
    const struct pipe_ent *pe = find_pipeline(m->label);
    if (!pe) {
        n_refused++;
        note(m->label, "no pipeline in the manifest");
        return;
    }
    const char *why;
    struct rcache *rc = render_for(pe, rt->fmt, &why);
    if (!rc) {
        n_refused++;
        note(m->label, why);
        return;
    }
    pipe_enter();
    draw_ready(m, data, rt, rc);
    pipe_leave();
}

/* What the manifest lacks is learned from the client and added to it: the next start compiles it before it is needed. */
static void on_pipeline(const char *strings, size_t length) {
    enum {
        LABEL,
        VERTEX,
        VERTEX_BASE,
        VERTEX_VALUES,
        FRAGMENT,
        FRAGMENT_BASE,
        FRAGMENT_VALUES,
        DESCRIBED,
        COUNT
    };
    static char lines[3][8192];
    const char *part[COUNT];
    size_t at = 0, used[3] = {0};
    for (unsigned i = 0; i < COUNT; i++) {
        const char *end = at < length ? memchr(strings + at, 0, length - at) : NULL;
        if (!end) return;
        part[i] = strings + at;
        at = (size_t)(end - strings) + 1;
    }
    if (find_pipeline(part[LABEL])) return;
    for (unsigned stage = 0; stage < 2; stage++) {
        const char *const *f = &part[stage ? FRAGMENT : VERTEX];
        const struct air_metallib_function *base = library_function(f[1]);
        if (find_spec(f[0])) continue;
        void *memory = ralloc_context(NULL);
        struct air_constant_value *declared = NULL;
        const unsigned n =
            base ? air_module_function_constants(memory, base->bitcode, base->bitcode_size, &declared) : 0;
        struct constant_name *names = calloc(n + 1, sizeof *names);
        for (unsigned i = 0; i < n && names; i++)
            names[i] = (struct constant_name){declared[i].name, declared[i].index};
        if (base && names)
            used[stage] = function_line(lines[stage], sizeof lines[stage], f[0], f[1], f[2], names, n);
        free(names);
        ralloc_free(memory);
        if (!used[stage]) {
            note(part[LABEL], "its functions cannot be made from the library");
            return;
        }
    }
    used[2] =
        pipeline_line(lines[2], sizeof lines[2], part[LABEL], part[VERTEX], part[FRAGMENT], part[DESCRIBED]);
    if (!used[2]) {
        note(part[LABEL], "its description is not complete");
        return;
    }
    FILE *f = fopen(manifest_path, "a");
    if (!f) perror(manifest_path);
    for (unsigned i = 0; i < 3; i++) {
        if (f && used[i]) fwrite(lines[i], 1, used[i], f);
        if (used[i]) manifest_line(lines[i]);
    }
    if (f) fclose(f);
    printf("learned %s\n", part[LABEL]);
}

/* A client cannot know how much of a constant buffer matters, and would have to send MG_MAX_CONSTANTS bytes of each. */
static int on_needs(const struct mg_needs *m) {
    const struct pipe_ent *pe = find_pipeline(m->label);
    const char *why;
    const struct rcache *rc = pe ? render_for(pe, m->fmt, &why) : NULL;
    unsigned reach[2][RWA_REACH_BUFFERS];
    memset(reach, 0xff, sizeof reach);
    if (rc && !rc->info.vertex_argbuf_mask && !rc->info.fragment_argbuf_mask)
        rwa_render_buffer_reach(rc->r, reach[0], reach[1]);
    for (unsigned stage = 0; stage < 2; stage++)
        for (unsigned i = 0; i < RWA_REACH_BUFFERS; i++) {
            const unsigned bytes = reach[stage][i];
            ring->needs[stage][i] = bytes > MG_MAX_CONSTANTS - 16 ? MG_MAX_CONSTANTS
                                    : bytes                       ? (uint16_t)((bytes + 15) & ~15u)
                                                                  : 16;
        }
    return pe ? 0 : 1;
}

static void on_copy(const struct mg_copy *m) {
    char why[300] = "";
    struct tex *src = tex_find(m->src), *dst = tex_find(m->dst);
    n_draws++;
    if (!src || !dst || src == dst || src->fmt != dst->fmt || m->sx > src->w || m->w > src->w - m->sx ||
        m->sy > src->h || m->h > src->h - m->sy || m->dx > dst->w || m->w > dst->w - m->dx ||
        m->dy > dst->h || m->h > dst->h - m->dy || !m->w || !m->h) {
        n_refused++;
        note("copy", "not between two textures of a kind, or outside of them");
        return;
    }
    const unsigned from[3] = {m->sx, m->sy, 0}, to[3] = {m->dx, m->dy, 0}, size[3] = {m->w, m->h, 1};
    struct rwa_texture *const source = tex_ready(src), *const target = tex_ready(dst);
    if (!source || !target || rwa_texture_copy(source, 0, 0, from, size, target, 0, 0, to, why, sizeof why)) {
        n_refused++;
        note("copy", why);
        return;
    }
    n_ok++;
    shows_surface(src);
    src->last_use = dst->last_use = frame_no;
    dirty_add(dst, m->dx, m->dy, m->w, m->h);
    dirty_since_finish = 1;
}

static void on_mipmaps(uint64_t id) {
    char why[300] = "";
    struct tex *e = tex_find(id);
    struct rwa_texture *t = e ? tex_ready(e) : NULL;
    if (!t) {
        note("mipmaps", "of a texture that is not there");
        return;
    }
    if (e->levels < 2) return;
    if (rwa_texture_generate_mipmaps(t, why, sizeof why)) note("mipmaps", why);
    e->last_use = frame_no;
    dirty_since_finish = 1;
}

static uint8_t *fb_map;

#ifdef GALLIUM_PANFROST
extern int __ulock_wake(uint32_t operation, void *address, uint64_t value);

static void set_reading(uint32_t reading) {
    if (!ring) return;
    __atomic_store_n(&ring->reading, reading, __ATOMIC_RELEASE);
    if (!reading) (void)__ulock_wake(MG_ULOCK_SHARED | MG_ULOCK_WAKE_ALL, &ring->reading, 0);
}

static void *flight_thread(void *unused) {
    (void)unused;
    pthread_mutex_lock(&flight.lock);
    for (;;) {
        while (!flight.surface)
            pthread_cond_wait(&flight.changed, &flight.lock);
        pthread_mutex_unlock(&flight.lock);
        char why[300] = "";
        if (rwa_fence_wait(flight.fence, why, sizeof why)) printf("a picture of the screen: %s\n", why);
        malum_drm_surface_writing(flight.surface, 0);
        set_reading(0);
        pthread_mutex_lock(&flight.lock);
        flight.surface = 0;
        pthread_cond_broadcast(&flight.changed);
    }
    return NULL;
}

/* What has been drawn is a picture that the display waits for; 0 if it does not show this texture. */
static int take_off(const struct tex *e) {
    static int started;
    pthread_t thread;
    if (!e || !e->surface || !e->number || !dirty_since_finish) return 0;
    if (!started) started = pthread_create(&thread, NULL, flight_thread, NULL) ? -1 : 1;
    if (started < 0) return 0;
    land();
    if (malum_drm_surface_writing(e->number, 2)) return 0;
    set_reading(1);
    flight.frame = frame_no;
    flight.under_way = 1;
    flight.departs = e->number;
    now = now == pools ? pools + 1 : pools; /* free since land() */
    return 1;
}

/* Send it off, once WindowServer has its answer. This waits until the pictures of other programs in it are drawn
 * (wait_for_surfaces()), and those programs may be waiting for an answer of WindowServer's. */
static void depart(void) {
    char why[300] = "";
    const uint32_t surface = flight.departs;
    if (!surface) return;
    flight.departs = 0;
    dirty_since_finish = 0;
    if (rwa_submit(dev, &flight.fence, why, sizeof why)) {
        printf("a picture of the screen did not go off: %s\n", why);
        flight.under_way = 0;
        malum_drm_surface_writing(surface, 0);
        set_reading(0);
        return;
    }
    pthread_mutex_lock(&flight.lock);
    flight.surface = surface;
    pthread_cond_broadcast(&flight.changed);
    pthread_mutex_unlock(&flight.lock);
}
#else
static int take_off(const struct tex *e) {
    (void)e;
    return 0;
}
static void depart(void) {}
#endif

static void on_present(const struct mg_present *m, struct mg_reply *rep) {
    char why[300] = "";
    memset(rep, 0, sizeof *rep);
    if (!take_off(tex_find(m->id))) finish();
    rep->draws = n_draws;
    rep->drawn = n_ok;
    rep->refused = n_refused;
    n_draws = n_ok = n_refused = 0;
    struct tex *e = tex_find(m->id);
    frame_no++;
    if (!e) {
        rep->status = 1;
        return;
    }
    e->last_use = frame_no;
    unsigned x = m->x, y = m->y, w = m->dw, h = m->dh;
    if (!w || !h) {
        if (e->dx1 <= e->dx0 || e->dy1 <= e->dy0) {
            pool_reset();
            evict();
            return;
        } /* nothing changed: status 0, no pixels */
        x = e->dx0;
        y = e->dy0;
        w = e->dx1 - e->dx0;
        h = e->dy1 - e->dy0;
    }
    e->dx0 = e->dy0 = e->dx1 = e->dy1 = 0;
    if (x >= e->w || y >= e->h) {
        rep->status = 3;
        return;
    }
    if (x + w > e->w) w = e->w - x;
    if (y + h > e->h) h = e->h - y;
    if ((size_t)(x + w) * e->bpp > MG_FB_STRIDE || y + h > MG_FB_ROWS) {
        rep->status = 4;
        return;
    }
    if (e->surface) w = h = 0;
    unsigned o3[3] = {x, y, 0}, s3[3] = {w, h, 1};
    /* raw texels in the target's own format, at the target's position: the plug-in writes them back into the drawable,
     * which the display (IOMFB) composes from */
    uint8_t *to = fb_map + (size_t)y * MG_FB_STRIDE + (size_t)x * e->bpp;
    if (!e->surface && rwa_texture_read(e->t, 0, 0, o3, s3, to, MG_FB_STRIDE, why, sizeof why)) {
        printf("present read: %s\n", why);
        rep->status = 6;
        return;
    }
    rep->x = x;
    rep->y = y;
    rep->w = w;
    rep->h = h;
    if ((rep->drawn && !logged_drawn) || (frame_no % 30) == 1)
        printf("present #%llu: %ux%u rect %u,%u %ux%u; draws %u ok %u refused %u; %u textures %lluMB, %llu "
               "released\n",
               (unsigned long long)frame_no, e->w, e->h, x, y, w, h, rep->draws, rep->drawn, rep->refused,
               ntex, (unsigned long long)(tex_bytes() >> 20), (unsigned long long)textures_released);
    if (rep->drawn) logged_drawn = 1;
    pool_reset();
    ycbcr_give_up();
    evict();
    spares_age();
}

static void reset_state(void) {
    finish();
    while (ntex)
        tex_empty(&texs[--ntex]);
    while (nspares)
        tex_empty(&spares[--nspares]);
    pool_reset();
    memset(&samplers, 0, sizeof samplers);
    textures_released = 0;
    n_draws = n_ok = n_refused = 0;
    logged_drawn = 0;
    printf("client connected: state reset\n");
}

/* ---- transport ---------------------------------------------------------------------------------------------------- */

static int read_full(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static const uint8_t *ring_data; /* mapped twice in a row, so that every message is in one piece */
static uint64_t ring_tail;

/* What passes through these files is what is on the screen. Only WindowServer needs them. */
static void keep_private(const char *path) {
    const struct passwd *user = geteuid() == 0 ? getpwnam("_windowserver") : NULL;
    if ((user && chown(path, user->pw_uid, user->pw_gid)) || chmod(path, 0600)) perror(path);
}

static void ring_open(void) {
    const int fd = open(MG_RING, O_RDWR | O_CREAT, 0600);
    void *header = MAP_FAILED;
    uint8_t *data = MAP_FAILED;
    if (fd >= 0 && !ftruncate(fd, MG_RING_DATA + (off_t)MG_RING_SIZE)) {
        keep_private(MG_RING);
        header = mmap(NULL, sizeof *ring, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        data = mmap(NULL, 2 * (size_t)MG_RING_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    }
    for (unsigned i = 0; i < 2 && data != MAP_FAILED; i++)
        if (mmap(data + i * (size_t)MG_RING_SIZE, MG_RING_SIZE, PROT_READ, MAP_SHARED | MAP_FIXED, fd,
                 MG_RING_DATA) == MAP_FAILED)
            data = MAP_FAILED;
    if (header == MAP_FAILED || data == MAP_FAILED) {
        perror(MG_RING);
    } else {
        ring = header;
        ring_data = data;
    }
    if (fd >= 0) close(fd);
}

static void ring_reset(void) {
    ring_tail = 0;
    __atomic_store_n(&ring->sleeping, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&ring->reading, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&ring->tail, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&ring->head, 0, __ATOMIC_RELEASE);
}

static void ring_advance(uint64_t bytes) {
    ring_tail += bytes;
    __atomic_store_n(&ring->tail, ring_tail, __ATOMIC_RELEASE);
}

/* Wait until `need` bytes are there. How many are, or 0 when the client is gone or has written nonsense. */
static uint64_t ring_wait(int rfd, uint64_t need) {
    for (;;) {
        uint64_t have = 0;
        /* A picture comes as hundreds of messages. Being woken takes some 10 us, so it is worth to look for as long. */
        const double until = now_ms() + 0.05;
        for (unsigned i = 0; i % 256 || now_ms() < until; i++) {
            have = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE) - ring_tail;
            if (have > MG_RING_SIZE) {
                printf("the ring's positions make no sense\n");
                return 0;
            }
            if (have >= need) return have;
            __asm__ volatile("yield");
        }
        __atomic_store_n(&ring->sleeping, 1, __ATOMIC_SEQ_CST);
        have = __atomic_load_n(&ring->head, __ATOMIC_SEQ_CST) - ring_tail;
        if (have >= need && __atomic_exchange_n(&ring->sleeping, 0, __ATOMIC_SEQ_CST)) continue;
        char byte;
        const ssize_t n = read(rfd, &byte, 1);
        if (n == 0 || (n < 0 && errno != EINTR)) return 0;
    }
}

/* The next message: its header in *h, and its payload, which stays valid until ring_advance(*used). */
static uint8_t *ring_message(int rfd, struct mg_hdr *h, uint8_t **buf, size_t *cap, uint64_t *used) {
    if (!ring_wait(rfd, sizeof *h)) return NULL;
    memcpy(h, ring_data + ring_tail % MG_RING_SIZE, sizeof *h);
    ring_advance(sizeof *h);
    if (h->magic != MG_MAGIC || h->len > MG_MAX_MESSAGE) return NULL;
    const uint64_t padded = ((uint64_t)h->len + 15) & ~15ull;
    *used = padded;
    if (padded <= MG_RING_SIZE / 2)
        return padded && !ring_wait(rfd, padded) ? NULL : (uint8_t *)ring_data + ring_tail % MG_RING_SIZE;
    /* too large to wait for in one piece */
    *used = 0;
    if (padded > *cap) {
        free(*buf);
        *buf = malloc(padded);
        *cap = *buf ? padded : 0;
        if (!*buf) return NULL;
    }
    for (uint64_t got = 0; got < padded;) {
        uint64_t n = ring_wait(rfd, 1);
        if (!n) return NULL;
        if (n > padded - got) n = padded - got;
        memcpy(*buf + got, ring_data + ring_tail % MG_RING_SIZE, n);
        got += n;
        ring_advance(n);
    }
    return *buf;
}

static int dispatch(const struct mg_hdr *h, uint8_t *buf, struct mg_reply *rep) {
    int reply = 0;
    switch (h->type) {
    case MG_HELLO: {
        if (h->len != 0 && h->len != sizeof client_caps) return -1;
        client_caps = 0;
        if (h->len) memcpy(&client_caps, buf, sizeof client_caps);
        client_caps &= MG_CAP_TEX_RELEASE | MG_CAP_COPY | MG_CAP_SAMPLERS | MG_CAP_PIPELINE | MG_CAP_YCBCR |
                       MG_CAP_MIPMAPS | (ring ? MG_CAP_RING | MG_CAP_ANSWERED | MG_CAP_NEEDS : 0u) |
                       (surfaces_work() ? MG_CAP_SURFACE | MG_CAP_SHOWN : 0u);
        printf("client hello (texture release %s, copies %s, samplers %s, surfaces %s, %s)\n",
               client_caps & MG_CAP_TEX_RELEASE ? "enabled" : "disabled",
               client_caps & MG_CAP_COPY ? "enabled" : "disabled",
               client_caps & MG_CAP_SAMPLERS ? "enabled" : "disabled",
               client_caps & MG_CAP_SURFACE ? "enabled" : "disabled",
               client_caps & MG_CAP_RING ? "ring" : "pipe");
        if (client_caps & MG_CAP_RING) ring_reset();
        memset(rep, 0, sizeof *rep);
        rep->draws = client_caps;
        reply = 1;
        break;
    }
    case MG_TEX_RELEASE: {
        uint64_t id;
        if (!(client_caps & MG_CAP_TEX_RELEASE) || h->len != sizeof id) return -1;
        memcpy(&id, buf, sizeof id);
        struct tex *e = tex_find(id);
        if (e) {
            tex_retire(e);
            textures_released++;
        }
        break;
    }
    case MG_PASS:
        if (h->len >= sizeof(struct mg_pass)) {
            struct mg_pass pass;
            memcpy(&pass, buf, sizeof pass);
            if (pass.init_len <= h->len - sizeof pass) on_pass(&pass, buf + sizeof pass);
        }
        break;
    case MG_TEX:
        if (h->len >= sizeof(struct mg_tex)) {
            struct mg_tex t;
            memcpy(&t, buf, sizeof t);
            size_t need = t.len;
            for (uint32_t l = 1; l < t.levels && l < 16; l++)
                need += mg_level_bytes(t.w, t.h, fmt_bpp(t.fmt), l);
            if (t.levels < 16 && need <= h->len - sizeof t && t.len / (t.h ? t.h : 1) >= t.pitch)
                on_tex(&t, buf + sizeof t);
        }
        break;
    case MG_YCBCR: {
        struct mg_ycbcr picture;
        if (!(client_caps & MG_CAP_YCBCR) || h->len < sizeof picture) return -1;
        memcpy(&picture, buf, sizeof picture);
        if (on_ycbcr(&picture, buf + sizeof picture, h->len - sizeof picture)) return -1;
        break;
    }
    case MG_DRAW:
        if (h->len >= sizeof(struct mg_draw)) {
            struct mg_draw draw;
            memcpy(&draw, buf, sizeof draw);
            size_t need = (size_t)draw.ib_len + sizeof draw;
            for (unsigned i = 0; i < 16; i++)
                need += (size_t)draw.vb_len[i] + draw.fb_len[i];
            if (need > h->len || !memchr(draw.label, 0, sizeof draw.label)) return -1;
            on_draw(&draw, buf + sizeof draw);
        }
        break;
    case MG_COPY: {
        struct mg_copy copy;
        if (!(client_caps & MG_CAP_COPY) || h->len != sizeof copy) return -1;
        memcpy(&copy, buf, sizeof copy);
        on_copy(&copy);
        break;
    }
    case MG_SURFACE: {
        struct mg_surface surface;
        if (!(client_caps & MG_CAP_SURFACE) || h->len != sizeof surface) return -1;
        memcpy(&surface, buf, sizeof surface);
        (void)on_surface(&surface, 1);
        break;
    }
    case MG_SHOWN: {
        struct mg_surface surface;
        if (!(client_caps & MG_CAP_SHOWN) || h->len != sizeof surface) return -1;
        memcpy(&surface, buf, sizeof surface);
        memset(rep, 0, sizeof *rep);
        rep->status = on_surface(&surface, 0) ? 1 : 0;
        reply = 1;
        break;
    }
    case MG_NEEDS: {
        struct mg_needs needs;
        if (!(client_caps & MG_CAP_NEEDS) || h->len != sizeof needs) return -1;
        memcpy(&needs, buf, sizeof needs);
        if (!memchr(needs.label, 0, sizeof needs.label)) return -1;
        memset(rep, 0, sizeof *rep);
        rep->status = (uint32_t)on_needs(&needs);
        reply = 1;
        break;
    }
    case MG_MIPMAPS: {
        uint64_t id;
        if (!(client_caps & MG_CAP_MIPMAPS) || h->len != sizeof id) return -1;
        memcpy(&id, buf, sizeof id);
        on_mipmaps(id);
        break;
    }
    case MG_PIPELINE:
        if (!(client_caps & MG_CAP_PIPELINE)) return -1;
        on_pipeline((const char *)buf, h->len);
        break;
    case MG_SAMPLERS:
        if (!(client_caps & MG_CAP_SAMPLERS) || h->len != sizeof samplers) return -1;
        memcpy(&samplers, buf, sizeof samplers);
        break;
    case MG_PRESENT:
        if (h->len >= sizeof(struct mg_present)) {
            struct mg_present present;
            memcpy(&present, buf, sizeof present);
            on_present(&present, rep);
            reply = 1;
        }
        break;
    default:
        break;
    }
    return reply;
}

/* With MALUM_GPUD_RECORD=FILE in the environment every message is appended to that file, to be played back later. */
static void record(const struct mg_hdr *h, const uint8_t *message) {
    static int fd = -2;
    if (fd == -2) {
        const char *path = getenv("MALUM_GPUD_RECORD");
        fd = path ? open(path, O_WRONLY | O_CREAT | O_APPEND, 0600) : -1;
        if (path && fd < 0) perror(path);
    }
    if (fd >= 0 && (write_full(fd, h, sizeof *h) || write_full(fd, message, h->len))) {
        perror("recording stopped");
        close(fd);
        fd = -1;
    }
}

/* Keep MG_REQ open for nonblocking client opens until the first request has bytes.
 * Then let client close (including a partial packet) produce EOF on the real reader. */
static int serve(int rfd, int fd, int keeper) {
    static uint8_t *buf;
    static size_t cap;
    struct pollfd request = {.fd = rfd, .events = POLLIN};
    int ready;
    do {
        ready = poll(&request, 1, -1);
    } while (ready < 0 && errno == EINTR);
    close(keeper);
    if (ready < 0 || !(request.revents & POLLIN)) return 0;
    int reset_pending = 0, in_ring = 0;
    for (;;) {
        struct mg_hdr h = {0};
        uint8_t *message;
        uint64_t used = 0;
        if (in_ring) {
            message = ring_message(rfd, &h, &buf, &cap, &used);
            if (!message && h.magic == MG_MAGIC && h.len <= MG_MAX_MESSAGE) return 0;
        } else {
            if (read_full(rfd, &h, sizeof h)) return 0;
            message = NULL;
            if (h.magic == MG_MAGIC && h.len <= MG_MAX_MESSAGE) {
                if (h.len > cap) {
                    free(buf);
                    buf = malloc(h.len);
                    cap = buf ? h.len : 0;
                    if (!buf) return 1;
                }
                if (h.len && read_full(rfd, buf, h.len)) return 0;
                message = buf;
            }
        }
        if (h.magic != MG_MAGIC || h.len > MG_MAX_MESSAGE || (in_ring && h.type == MG_HELLO)) {
            if (!h.magic) return 0; /* the client left between two messages */
            printf("bad request header (magic %08x type %u len %u)\n", h.magic, h.type, h.len);
            return 1;
        }
        record(&h, message);
        struct mg_reply rep;
        int reply;
        if (h.type == MG_HELLO) {
            /* Answer without waiting on compilation. Discard old GPU resources before the next command. */
            reply = dispatch(&h, message, &rep);
            reset_pending = 1;
            in_ring = reply > 0 && (client_caps & MG_CAP_RING);
        } else {
            if (reset_pending) {
                pipe_enter();
                reset_state();
                pipe_leave();
                reset_pending = 0;
            }
            const int waits = h.type == MG_DRAW || h.type == MG_NEEDS ||
                              h.type == MG_PIPELINE; /* for the compilers, which need the pipe */
            if (!waits) pipe_enter();
            reply = dispatch(&h, message, &rep);
            if (!waits) pipe_leave();
            if (used) ring_advance(used);
        }
        if (reply < 0) return 1;
        if (reply) {
            const struct {
                struct mg_hdr h;
                struct mg_reply rep;
            } answer = {{MG_MAGIC, MG_REPLY, sizeof rep, h.seq}, rep};
            const int gone = write_full(fd, &answer, sizeof answer);
            if (ring && !gone) __atomic_store_n(&ring->answered, h.seq, __ATOMIC_RELEASE);
            if (h.type == MG_PRESENT) {
                pipe_enter();
                depart();
                pipe_leave();
            }
            if (gone) return 0;
        }
    }
}

static void crash(int sig, siginfo_t *si, void *uc) {
    char b[240];
    const ucontext_t *u = uc;
    const _STRUCT_ARM_THREAD_STATE64 *r = &u->uc_mcontext->__ss;
    int n = snprintf(b, sizeof b, "\nCRASH sig=%d addr=%p pc=%p lr=%p\n", sig, si->si_addr,
                     (void *)arm_thread_state64_get_pc(*r), (void *)arm_thread_state64_get_lr(*r));
    write(1, b, (size_t)n);
    void *bt[40];
    int k = backtrace(bt, 40);
    backtrace_symbols_fd(bt, k, 1);
    _exit(128 + sig);
}

static int open_listener(void) {
    unlink(MG_REQ);
    unlink(MG_REP);
    if (mkfifo(MG_REQ, 0600) || mkfifo(MG_REP, 0600)) {
        perror("mkfifo");
        return -1;
    }
    keep_private(MG_REQ);
    keep_private(MG_REP);
    int keeper = open(MG_REQ, O_RDWR);
    if (keeper < 0) perror(MG_REQ);
    return keeper;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) {
        fprintf(stderr, "usage: malum_gpud LIB.metallib MANIFEST [SKYLIGHT.metallib]\n");
        return 2;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    unlink(MG_SOCK);
    ring_open();
    int keeper = open_listener();
    if (keeper < 0) return 1;

    char why[512] = "";
    dev = rwa_device_open(why, sizeof why);
    if (!dev) {
        printf("device_open: %s\n", why);
        return 1;
    }
    printf("device: %s\n", rwa_device_name(dev));
#ifdef GALLIUM_PANFROST
    malum_drm_before_submit(wait_for_surfaces);
#endif
    /* finish() waits for all draws at once, which lets a GPU driver put them into one pass. The CPU rasterizers have
     * only been tested with a wait for each draw. */
    if (!getenv("RWA_SOFTWARE")) rwa_draw_wait(0);
    if (load_library(argv[1], &libraries[0])) return 1;
    /* Without it a few draws of WindowServer's own are lost. */
    if (argc > 3) (void)load_library(argv[3], &libraries[1]);
    if (load_manifest(argv[2])) return 1;

    int ffd = open(MG_FB, O_RDWR | O_CREAT, 0600);
    if (ffd < 0 || ftruncate(ffd, MG_FB_SIZE)) {
        perror(MG_FB);
        return 1;
    }
    keep_private(MG_FB);
    fb_map = mmap(NULL, MG_FB_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, ffd, 0);
    if (fb_map == MAP_FAILED) {
        perror("mmap fb");
        return 1;
    }

    close(ffd);
    rwa_set_pipe_lock(pipe_enter, pipe_leave);
    ycbcr_start();
    if (start_pipeline_workers()) return 1;
    printf("listening on %s / %s\n", MG_REQ, MG_REP);
    for (;;) {
        int rq = open(MG_REQ, O_RDONLY);
        if (rq < 0) {
            perror(MG_REQ);
            return 1;
        }
        int rp;
        do {
            rp = open(MG_REP, O_WRONLY);
        } while (rp < 0 && errno == EINTR);
        if (rp < 0) {
            perror(MG_REP);
            return 1;
        }
        printf("client connected\n");
        int broken = serve(rq, rp, keeper);
        close(rp);
        close(rq);
        if (broken) {
            printf("request stream broken; reopening FIFOs\n");
            keeper = open_listener();
        } else {
            printf("client gone\n");
            keeper = open(MG_REQ, O_RDWR);
            if (keeper < 0) perror(MG_REQ);
        }
        if (keeper < 0) return 1;
    }
}
