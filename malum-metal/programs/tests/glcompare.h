/* Scenes of OpenGL drawn by the GPU and by Apple's software renderer, and compared: for glsame.m and glold.m, which include
 * the OpenGL headers that they want first.
 *
 * SPDX-License-Identifier: MIT */
enum { SIZE = 64, SOFTWARE = 0x1020400 };
static char g_said[4096];
#define SAY(...) snprintf(g_said + strlen(g_said), sizeof g_said - strlen(g_said), __VA_ARGS__)

struct scene {
    const char *name;
    void (*draw)(void); /* leaves its picture in the framebuffer that is bound */
    int off;            /* pixels of 4096 that may differ, at edges and corners */
};

static BOOL draw(const struct scene *scene, int profile, BOOL software, uint8_t px[SIZE][SIZE][4],
                 char *renderer) {
    CGLPixelFormatAttribute a[] = {kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)profile,
                                   software ? kCGLPFARendererID : kCGLPFAAccelerated,
                                   (CGLPixelFormatAttribute)(software ? SOFTWARE : 0), 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj c = NULL;
    GLint count = 0;
    if (CGLChoosePixelFormat(a, &format, &count) || !format || CGLCreateContext(format, NULL, &c)) return NO;
    CGLSetCurrentContext(c);
    if (getenv("THREAD")) CGLEnable(c, kCGLCEMPEngine); /* as gldrawable.m does for a window */
    snprintf(renderer, 100, "%s", glGetString(GL_RENDERER));
    g_said[0] = 0;
    scene->draw();
    memset(px, 0xaa, SIZE * SIZE * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (GLenum e; (e = glGetError());)
        SAY("error %x; ", e);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(c);
    CGLDestroyPixelFormat(format);
    return YES;
}
/* whether the list, with commas, has the name */
static BOOL named(const char *list, const char *name) {
    const size_t n = strlen(name);
    for (const char *at = list; at; at = strchr(at, ',') ? strchr(at, ',') + 1 : NULL)
        if (!strncmp(at, name, n) && (!at[n] || at[n] == ',')) return YES;
    return NO;
}
/* What main() answers */
static int compare(int argc, char **argv, const struct scene *scenes, int count, int profile) {
    @autoreleasepool {
        static uint8_t px[2][SIZE][SIZE][4];
        char said[2][sizeof g_said], renderer[2][100];
        int bad = 0, drawn = 0;
        for (int s = 0; s < count; s++) {
            if (argc > 1 && !named(argv[1], scenes[s].name)) continue;
            drawn++;
            for (int k = 0; k < 2; k++) {
                if (!draw(&scenes[s], profile, k, px[k], renderer[k]))
                    return printf("FAIL no context for %s\n", k ? "software" : "the GPU"), 1;
                strcpy(said[k], g_said);
            }
            if (!strcmp(renderer[0], renderer[1])) return printf("FAIL both are %s\n", renderer[0]), 1;
            if (drawn == 1) printf("%s against %s\n", renderer[0], renderer[1]);
            int off = 0, most = 0, at = -1;
            for (int i = 0; i < SIZE * SIZE; i++) {
                int d = 0;
                for (int k = 0; k < 4; k++)
                    d = MAX(d, abs(px[0][i / SIZE][i % SIZE][k] - px[1][i / SIZE][i % SIZE][k]));
                if (d > 3 && at < 0) at = i;
                off += d > 3, most = MAX(most, d);
            }
            const BOOL ok = off <= scenes[s].off && !strcmp(said[0], said[1]);
            bad += !ok;
            printf("%s %-12s %4d pixels off, at most by %d\n", ok ? "ok  " : "FAIL", scenes[s].name, off,
                   most);
            if (!ok && at >= 0) {
                const uint8_t *g = px[0][at / SIZE][at % SIZE], *r = px[1][at / SIZE][at % SIZE];
                printf("       first at %d,%d: %d %d %d %d, not %d %d %d %d\n", at % SIZE, at / SIZE, g[0],
                       g[1], g[2], g[3], r[0], r[1], r[2], r[3]);
            }
            if (strcmp(said[0], said[1])) printf("       it says \"%s\", not \"%s\"\n", said[0], said[1]);
            if (argc > 2)
                for (int k = 0; k < 2; k++) {
                    char path[600];
                    snprintf(path, sizeof path, "%s/%s-%s.ppm", argv[2], scenes[s].name,
                             k ? "software" : "gpu");
                    FILE *f = fopen(path, "w");
                    if (!f) continue;
                    fprintf(f, "P6 %d %d 255\n", SIZE, SIZE);
                    for (int i = 0; i < SIZE * SIZE; i++)
                        fwrite(px[k][SIZE - 1 - i / SIZE][i % SIZE], 1, 3, f);
                    fclose(f);
                }
        }
        puts(!drawn ? "FAIL no such scene" : bad ? "BAD" : "all good");
        return bad != 0;
    }
}
