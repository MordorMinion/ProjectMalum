/* All kinds of primitive that OpenGL has, drawn from arrays and through indices, flat and smooth, against the same shapes
 * taken apart into single triangles and lines here. OpenGL gives a flat primitive the colour of its last corner (or of the
 * first: EXT_provoking_vertex) and has quads, fans and loops, which Metal does not. */
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SIZE = 128, POINTS = 12 };

typedef struct {
    float x, y;
    unsigned char c[4];
} Vertex;

static Vertex ring[POINTS], grid[POINTS];
static Vertex apart[256];
static int napart, failures, checks;

static void setup(void) {
    /* a convex ring for fans, loops and polygons, and two rows for strips and quads */
    static const float cosine[POINTS] = {1, .866f, .5f, 0, -.5f, -.866f, -1, -.866f, -.5f, 0, .5f, .866f};
    for (int i = 0; i < POINTS; i++) {
        ring[i].x = .9f * cosine[i];
        ring[i].y = .9f * cosine[(i + 9) % POINTS];
        grid[i].x = -.9f + .33f * (i / 2);
        grid[i].y = i % 2 ? .8f : -.8f;
    }
}

static void color(Vertex *v, int i, int smooth) {
    if (smooth) { /* linear over the picture, so that it does not matter where a quad is cut */
        v->c[0] = (unsigned char)(128 + 120 * v->x);
        v->c[1] = (unsigned char)(128 + 120 * v->y);
        v->c[2] = 40;
    } else {
        v->c[0] = (unsigned char)(20 * i + 15);
        v->c[1] = (unsigned char)(255 - 20 * i);
        v->c[2] = (unsigned char)(i * 97);
    }
    v->c[3] = 255;
}

static void corner(Vertex v, const Vertex *flat) {
    if (flat) memcpy(v.c, flat->c, 4);
    apart[napart++] = v;
}

/* The rules of the OpenGL specification: which corners each piece has, and which of them gives the colour */
static GLenum take_apart(GLenum mode, const Vertex *v, int n, int flat, int first) {
    napart = 0;
#define FLAT(a, b) (flat ? &v[first ? (a) : (b)] : NULL)
#define TRIANGLE(a, b, c, f) (corner(v[a], f), corner(v[b], f), corner(v[c], f))
#define LINE(a, b, f) (corner(v[a], f), corner(v[b], f))
    switch (mode) {
    case GL_POINTS:
        for (int i = 0; i < n; i++)
            corner(v[i], NULL);
        return GL_POINTS;
    case GL_LINES:
        for (int i = 0; i + 1 < n; i += 2)
            LINE(i, i + 1, FLAT(i, i + 1));
        return GL_LINES;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (int i = 0; i + 1 < n; i++)
            LINE(i, i + 1, FLAT(i, i + 1));
        if (mode == GL_LINE_LOOP) LINE(n - 1, 0, FLAT(n - 1, 0));
        return GL_LINES;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < n; i += 3)
            TRIANGLE(i, i + 1, i + 2, FLAT(i, i + 2));
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < n; i++)
            TRIANGLE(i + i % 2, i + 1 - i % 2, i + 2, FLAT(i, i + 2));
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 1; i + 1 < n; i++)
            TRIANGLE(0, i, i + 1, FLAT(i, i + 1));
        break;
    case GL_POLYGON: /* its first corner, whatever the mode */
        for (int i = 1; i + 1 < n; i++)
            TRIANGLE(0, i, i + 1, FLAT(0, 0));
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < n; i += 4) {
            TRIANGLE(i, i + 1, i + 2, FLAT(i, i + 3));
            TRIANGLE(i, i + 2, i + 3, FLAT(i, i + 3));
        }
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < n; i += 2) {
            TRIANGLE(i, i + 1, i + 3, FLAT(i, i + 3));
            TRIANGLE(i, i + 3, i + 2, FLAT(i, i + 3));
        }
        break;
    }
    return GL_TRIANGLES;
}

static void draw(GLenum mode, const Vertex *v, int n, GLenum type, const void *index) {
    glClear(GL_COLOR_BUFFER_BIT);
    glVertexPointer(2, GL_FLOAT, sizeof *v, &v->x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *v, v->c);
    if (index)
        glDrawElements(mode, n, type, index);
    else
        glDrawArrays(mode, 0, n);
}

static void compare(const char *what, const char *how, int flat, int first, int cull) {
    static unsigned char want[SIZE * SIZE * 4], got[SIZE * SIZE * 4];
    int differ = 0, drawn = 0;
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, got);
    glClear(GL_COLOR_BUFFER_BIT);
    glShadeModel(GL_SMOOTH);
    glVertexPointer(2, GL_FLOAT, sizeof *apart, &apart->x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *apart, apart->c);
    glDrawArrays(strstr(what, "point")  ? GL_POINTS
                 : strstr(what, "line") ? GL_LINES
                                        : GL_TRIANGLES,
                 0, napart);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, want);
    for (int i = 0; i < SIZE * SIZE; i++) {
        int far = 0;
        for (int c = 0; c < 4; c++)
            far |= abs(want[4 * i + c] - got[4 * i + c]) > 2;
        differ += far;
        drawn += want[4 * i + 3] != 0;
    }
    /* seams between two smooth triangles may belong to either; a wrong colour or shape is much more */
    int bad = differ > 4 || drawn == 0;
    checks++;
    if (bad) {
        failures++;
        printf("FAIL %s, %s, %s, colour of the %s corner%s: %d of %d points differ\n", what, how,
               flat ? "flat" : "smooth", first ? "first" : "last", cull ? ", culled" : "", differ, drawn);
    }
}

/* Depth: OpenGL's z goes from -1 to 1, is cut off there, and glDepthRange says what becomes of it */
static void depths(void) {
    static const struct {
        double near, far;
        float z, want;
    } cases[] = {{0, 1, -1, 0},    {0, 1, -.5f, .25f}, {0, 1, 0, .5f},      {0, 1, .75f, .875f},
                 {0, 1, 1, 1},     {0, 1, -1.1f, -1},  {0, 1, 1.1f, -1},    {.2, .6, -1, .2f},
                 {.2, .6, 0, .4f}, {.2, .6, 1, .6f},   {.2, .6, -1.1f, -1}, {.9, .1, -.5f, .7f}};
    GLuint buffer;

    glGenRenderbuffersEXT(1, &buffer);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, buffer);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT32, SIZE, SIZE);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, buffer);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glClearDepth(.33);
    glDisableClientState(GL_COLOR_ARRAY);
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        const float z = cases[i].z, v[12] = {-1, -1, z, 1, -1, z, 1, 1, z, -1, 1, z};
        const float want = cases[i].want < 0 ? .33f : cases[i].want;
        float got = -9;
        glDepthRange(cases[i].near, cases[i].far);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glVertexPointer(3, GL_FLOAT, 0, v);
        glDrawArrays(GL_QUADS, 0, 4);
        glReadPixels(SIZE / 2, SIZE / 2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &got);
        checks++;
        if (got < want - .001f || got > want + .001f) {
            failures++;
            printf("FAIL depth: z %.2f in %.1f to %.1f gives %.4f and not %.4f\n", z, cases[i].near,
                   cases[i].far, got, want);
        }
    }
    glDepthRange(0, 1);
    glDisable(GL_DEPTH_TEST);
    glEnableClientState(GL_COLOR_ARRAY);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, 0);
}

static int covered(void) {
    static unsigned char got[SIZE * SIZE * 4];
    int n = 0;
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, got);
    for (int i = 0; i < SIZE * SIZE; i++)
        n += got[4 * i + 3] != 0;
    return n;
}

/* glPolygonMode: a square of half the picture's sides, its front and then its back, whole, as four edges or as corners */
static void polygon_modes(void) {
    static const float front[8] = {-.5f, -.5f, .5f, -.5f, .5f, .5f, -.5f, .5f},
                       back[8] = {-.5f, -.5f, -.5f, .5f, .5f, .5f, .5f, -.5f};
    static const GLenum mode[3] = {GL_FILL, GL_LINE, GL_POINT};
    static const char *const name[3] = {"filled", "lines", "points"};
    const int side = SIZE / 2, least[3] = {side * side, 4 * side - 8, 4},
              most[3] = {side * side, 6 * side, 6};

    glDisable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glDisableClientState(GL_COLOR_ARRAY);
    for (int f = 0; f < 3; f++) {
        for (int b = 0; b < 3; b++) {
            for (int turned = 0; turned < 2; turned++) {
                const int want = turned ? b : f;
                glPolygonMode(GL_FRONT, mode[f]);
                glPolygonMode(GL_BACK, mode[b]);
                glClear(GL_COLOR_BUFFER_BIT);
                glVertexPointer(2, GL_FLOAT, 0, turned ? back : front);
                glDrawArrays(GL_QUADS, 0, 4);
                const int n = covered();
                checks++;
                if (n < least[want] || n > most[want]) {
                    failures++;
                    printf("FAIL polygon modes %s and %s, the %s: %d points\n", name[f], name[b],
                           turned ? "back" : "front", n);
                }
            }
        }
    }
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glEnableClientState(GL_COLOR_ARRAY);
}

int main(void) {
    static const struct {
        GLenum mode;
        const char *name;
        int count, rows;
    } kinds[] = {{GL_POINTS, "points", 12, 0},         {GL_LINES, "lines", 12, 0},
                 {GL_LINE_STRIP, "line strip", 12, 0}, {GL_LINE_LOOP, "line loop", 12, 0},
                 {GL_TRIANGLES, "triangles", 12, 0},   {GL_TRIANGLE_STRIP, "triangle strip", 12, 1},
                 {GL_TRIANGLE_FAN, "fan", 12, 0},      {GL_POLYGON, "polygon", 12, 0},
                 {GL_QUADS, "quads", 12, 0},           {GL_QUAD_STRIP, "quad strip", 12, 1}};
    CGLPixelFormatAttribute wanted[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 32, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint number;
    GLuint texture, frame;

    CGLChoosePixelFormat(wanted, &format, &number);
    if (!format || CGLCreateContext(format, NULL, &context) || CGLSetCurrentContext(context)) {
        printf("FAIL no OpenGL\n");
        return 1;
    }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glViewport(0, 0, SIZE, SIZE);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    setup();

    for (int cull = 0; cull < 2; cull++) {
        for (int first = 0; first < 2; first++) {
            for (int flat = 0; flat < 2; flat++) {
                for (unsigned k = 0; k < sizeof kinds / sizeof *kinds; k++) {
                    const int n = kinds[k].count;
                    Vertex v[POINTS], mixed[POINTS + 5];
                    unsigned short index16[POINTS];
                    unsigned index32[POINTS];
                    memcpy(v, kinds[k].rows ? grid : ring, sizeof v);
                    memset(mixed, 0, sizeof mixed);
                    for (int i = 0; i < n; i++) {
                        color(&v[i], i, !flat);
                        /* somewhere else in the array, with others between */
                        const int at = (i * 5 + 3) % (POINTS + 5);
                        mixed[at] = v[i];
                        index16[i] = (unsigned short)at;
                        index32[i] = (unsigned)at;
                    }
                    /* the grid's strips turn clockwise */
                    if (cull) {
                        glEnable(GL_CULL_FACE);
                        glFrontFace(kinds[k].rows ? GL_CW : GL_CCW);
                    } else {
                        glDisable(GL_CULL_FACE);
                    }
                    glProvokingVertexEXT(first ? GL_FIRST_VERTEX_CONVENTION_EXT
                                               : GL_LAST_VERTEX_CONVENTION_EXT);
                    take_apart(kinds[k].mode, v, n, flat, first);

                    glShadeModel(flat ? GL_FLAT : GL_SMOOTH);
                    draw(kinds[k].mode, v, n, 0, NULL);
                    compare(kinds[k].name, "arrays", flat, first, cull);
                    glShadeModel(flat ? GL_FLAT : GL_SMOOTH);
                    draw(kinds[k].mode, mixed, n, GL_UNSIGNED_SHORT, index16);
                    compare(kinds[k].name, "16-bit indices", flat, first, cull);
                    glShadeModel(flat ? GL_FLAT : GL_SMOOTH);
                    draw(kinds[k].mode, mixed, n, GL_UNSIGNED_INT, index32);
                    compare(kinds[k].name, "32-bit indices", flat, first, cull);
                }
            }
        }
    }
    depths();
    polygon_modes();
    if (glGetError()) printf("FAIL an OpenGL error\n"), failures++;
    printf("%d of %d checks failed\n%s\n", failures, checks, failures ? "BAD" : "all good");
    return failures != 0;
}
