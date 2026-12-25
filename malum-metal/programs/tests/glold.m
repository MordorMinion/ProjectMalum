/* glold: the OpenGL of older programs, 2.1 with the fixed pipeline, on the GPU against Apple's software renderer
 * (glcompare.h). `glold A,B` draws only those.
 *
 * SPDX-License-Identifier: MIT */
#define GL_SILENCE_DEPRECATION
#import <Foundation/Foundation.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#import "glcompare.h"

static void target(void) {
    GLuint f, t, r;
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenRenderbuffers(1, &r);
    glBindRenderbuffer(GL_RENDERBUFFER, r);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, SIZE, SIZE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) SAY("framebuffer incomplete; ");
    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0.1f, 0.2f, 0.3f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}
/* 8 x 8 texels, each another one, with and without alpha */
static void texture(GLenum min) {
    uint8_t px[8][8][4];
    GLuint t;
    for (int i = 0; i < 64; i++) {
        uint8_t *c = px[i / 8][i % 8];
        c[0] = 32 * (i % 8), c[1] = 32 * (i / 8), c[2] = (i ^ i >> 3) & 1 ? 255 : 40, c[3] = 4 * i;
    }
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    if (min != GL_NEAREST && min != GL_LINEAR) glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
}
static void quad(float x0, float y0, float x1, float y1, float z) {
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex3f(x0, y0, z);
    glTexCoord2f(1, 0), glVertex3f(x1, y0, z);
    glTexCoord2f(1, 1), glVertex3f(x1, y1, z);
    glTexCoord2f(0, 1), glVertex3f(x0, y1, z);
    glEnd();
}
static void begin_end(void) {
    target();
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0), glVertex2f(-.9f, -.9f);
    glColor3f(0, 1, 0), glVertex2f(.1f, -.9f);
    glColor3f(0, 0, 1), glVertex2f(-.9f, .1f);
    glEnd();
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLE_FAN);
    glColor3f(1, 1, 0), glVertex2f(.5f, .5f);
    for (int i = 0; i < 7; i++)
        glColor3f(i / 6.0f, 1 - i / 6.0f, .5f), glVertex2f(.5f + .4f * cosf(i), .5f + .4f * sinf(i));
    glEnd();
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i < 6; i++)
        glColor3f(.2f * i, .3f, 1 - .2f * i), glVertex2f(-.9f + .3f * (i / 2), i & 1 ? .9f : .4f);
    glEnd();
}
static void matrices(void) {
    target();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1, 1, -1, 1, 1.5, 20);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, 0, -5);
    glRotatef(35, 1, .3f, 0);
    glEnable(GL_DEPTH_TEST);
    for (int i = 0; i < 6; i++) {
        glPushMatrix();
        glRotatef(60 * i, 0, 1, 0);
        glColor3f(i & 1, i / 6.0f, 1 - i / 6.0f);
        quad(-1, -1, 1, 1, 1.7f);
        glPopMatrix();
    }
}
static void lighting(void) {
    target();
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_NORMALIZE);
    glLightfv(GL_LIGHT0, GL_POSITION, (float[]){.3f, .5f, 1, 0});
    glLightfv(GL_LIGHT0, GL_DIFFUSE, (float[]){.8f, .7f, .6f, 1});
    glLightfv(GL_LIGHT1, GL_POSITION, (float[]){-1, -.5f, .8f, 1});
    glLightfv(GL_LIGHT1, GL_DIFFUSE, (float[]){.1f, .2f, .7f, 1});
    glLightfv(GL_LIGHT1, GL_SPECULAR, (float[]){1, 1, 1, 1});
    glLightf(GL_LIGHT1, GL_LINEAR_ATTENUATION, .4f);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, (float[]){.9f, .9f, .9f, 1});
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 12);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_TRUE);
    glMaterialfv(GL_BACK, GL_DIFFUSE, (float[]){1, 0, 0, 1});
    glEnable(GL_DEPTH_TEST);
    enum { N = 12 };
    for (int i = 0; i < N; i++) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int j = 0; j <= 2 * N; j++)
            for (int k = 0; k < 2; k++) {
                const float a = (float)M_PI * (i + k) / N * .8f, b = (float)M_PI * j / N;
                const float n[3] = {sinf(a) * cosf(b), sinf(a) * sinf(b), cosf(a)};
                glNormal3fv(n);
                glVertex3f(n[0] * .9f, n[1] * .9f, -n[2] * .9f);
            }
        glEnd();
    }
}
static void environment(void) {
    static const GLint mode[] = {GL_MODULATE, GL_DECAL, GL_BLEND, GL_REPLACE, GL_ADD};
    target();
    texture(GL_NEAREST);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (float[]){.9f, .1f, .5f, .5f});
    for (int i = 0; i < 5; i++) {
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, mode[i]);
        glColor4f(.8f, .6f, .3f, .7f);
        quad(-1 + .4f * i, -1, -.6f + .4f * i, .2f, 0);
    }
    /* two units: the second one combines */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTexture(GL_TEXTURE1);
    texture(GL_LINEAR);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB, GL_PRIMARY_COLOR);
    glBegin(GL_QUADS);
    for (int i = 0; i < 4; i++) {
        const float x = i == 1 || i == 2, y = i > 1;
        glMultiTexCoord2f(GL_TEXTURE0, x * 2, y), glMultiTexCoord2f(GL_TEXTURE1, y, x),
            glVertex2f(2 * x - 1, .3f + .7f * y);
    }
    glEnd();
}
static void tests(void) {
    target();
    texture(GL_NEAREST);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, .5f);
    quad(-1, -1, 0, 0, 0);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_TEXTURE_2D);
    /* fog with the depth, a clip plane, a line of a stencil */
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 1);
    glFogfv(GL_FOG_COLOR, (float[]){1, 1, 1, 1});
    glColor3f(.7f, 0, .2f);
    glBegin(GL_QUADS);
    glVertex3f(0, -1, 0), glVertex3f(1, -1, -.9f), glVertex3f(1, 0, -.9f), glVertex3f(0, 0, 0);
    glEnd();
    glDisable(GL_FOG);
    glClipPlane(GL_CLIP_PLANE0, (double[]){1, -1, 0, .9});
    glEnable(GL_CLIP_PLANE0);
    glColor3f(0, .8f, .3f);
    quad(-1, 0, 0, 1, 0);
    glDisable(GL_CLIP_PLANE0);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 1);
    glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
    glColorMask(0, 0, 0, 0);
    quad(.2f, .2f, .6f, .8f, 0);
    glColorMask(1, 1, 1, 1);
    glStencilFunc(GL_NOTEQUAL, 1, 1);
    glColor3f(1, 1, 0);
    quad(.1f, .1f, .9f, .9f, 0);
}
static void arrays(void) {
    /* from the program's own memory, from a buffer, and out of a list */
    static const struct {
        float at[2];
        uint8_t colour[4];
    } v[] = {{{-.9f, -.9f}, {0, 0, 90, 255}},
             {{0, -.9f}, {255, 0, 90, 255}},
             {{0, 0}, {255, 255, 90, 255}},
             {{-.9f, 0}, {0, 255, 90, 255}}}; /* the same however a square is cut in two */
    static const uint8_t index[] = {0, 1, 2, 2, 3, 0};
    target();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof *v, v[0].at);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *v, v[0].colour);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, index);
    GLuint b, list = glGenLists(1);
    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STATIC_DRAW);
    glVertexPointer(2, GL_FLOAT, sizeof *v, (void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *v, (void *)8);
    glTranslatef(.95f, .9f, 0);
    glDrawArrays(GL_QUADS, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glNewList(list, GL_COMPILE);
    glBegin(GL_POLYGON);
    for (int i = 0; i < 5; i++)
        glColor3f(i / 4.0f, .5f, 0), glVertex2f(.35f * cosf(1.2566f * i), .35f * sinf(1.2566f * i));
    glEnd();
    glEndList();
    glLoadIdentity();
    glTranslatef(.5f, -.5f, 0);
    glCallList(list);
    glTranslatef(-1, 1, 0);
    glCallList(list);
}
static void shaders(void) {
    target();
    texture(GL_NEAREST_MIPMAP_NEAREST);
    const char *vs = "#version 120\nattribute vec2 a; varying vec4 c; uniform float k; void main(){ "
                     "gl_TexCoord[0]=gl_MultiTexCoord0*k; "
                     "c=gl_Color+vec4(a,0,0); gl_Position=gl_ModelViewProjectionMatrix*gl_Vertex; }",
               *fs = "#version 120\nvarying vec4 c; uniform sampler2D s; void main(){ "
                     "gl_FragColor=mix(texture2D(s,gl_TexCoord[0].st),c,.4)"
                     "*(gl_FrontFacing?1.:.5); }";
    GLuint p = glCreateProgram(), s;
    for (int i = 0; i < 2; i++) {
        GLint ok = 0;
        s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, i ? &fs : &vs, NULL);
        glCompileShader(s);
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) SAY("shader %d; ", i);
        glAttachShader(p, s);
    }
    glLinkProgram(p);
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "k"), 2);
    glVertexAttrib2f(glGetAttribLocation(p, "a"), .2f, .4f);
    glRotatef(20, 0, 0, 1);
    glColor3f(.1f, .2f, .9f);
    quad(-.8f, -.8f, .6f, .1f, 0);
    glFrontFace(GL_CW);
    quad(-.4f, .2f, .6f, .7f, 0);
}
static void strokes(void) {
    target();
    glColor3f(1, .5f, 0);
    glLineWidth(5);
    glBegin(GL_LINES);
    glVertex2f(-.8f, -.7f + 1 / 64.0f), glVertex2f(.8f, -.7f + 1 / 64.0f);
    glEnd();
    glLineWidth(1);
    glPointSize(7);
    glBegin(GL_POINTS);
    glVertex2f(-.5f + 1 / 64.0f, 1 / 64.0f), glVertex2f(.25f + 1 / 64.0f, 1 / 64.0f);
    glEnd();
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glColor3f(0, 1, 1);
    quad(-.5f + 1 / 64.0f, .3f + 1 / 64.0f, .5f + 1 / 64.0f, .8f + 1 / 64.0f, 0);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}
static void logic(void) {
    target();
    glClearColor(.8f, .4f, .6f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_COLOR_LOGIC_OP);
    glColor4f(.35f, .9f, .2f, .5f);
    for (int i = 0; i < 16; i++) {
        glLogicOp(GL_CLEAR + i);
        quad(-1 + .5f * (i & 3), -1 + .5f * (i >> 2), -.6f + .5f * (i & 3), -.6f + .5f * (i >> 2), 0);
    }
}
static void pixels(void) {
    uint8_t px[12][16][3];
    static const uint8_t bits[8] = {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81};
    for (int i = 0; i < 16 * 12; i++)
        px[i / 16][i % 16][0] = 16 * (i % 16), px[i / 16][i % 16][1] = 20 * (i / 16),
                       px[i / 16][i % 16][2] = 128;
    target();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2f(-.9f, -.9f);
    glDrawPixels(16, 12, GL_RGB, GL_UNSIGNED_BYTE, px);
    glPixelZoom(2, 2);
    glRasterPos2f(0, -.5f);
    glDrawPixels(16, 12, GL_RGB, GL_UNSIGNED_BYTE, px);
    glPixelZoom(1, 1);
    glColor3f(1, 1, 0);
    glRasterPos2f(-.7f, .5f);
    glBitmap(8, 8, 0, 0, 10, 0, bits);
    glBitmap(8, 8, 0, 0, 10, 0, bits);
    glRasterPos2f(.3f, .6f);
    glCopyPixels(3, 3, 16, 12, GL_COLOR);
}
static const struct scene scenes[] = {{"begin_end", begin_end, 60}, {"matrices", matrices, 60},
                                      {"lighting", lighting, 200},  {"environment", environment, 40},
                                      {"tests", tests, 60},         {"arrays", arrays, 60},
                                      {"shaders", shaders, 80},     {"strokes", strokes, 40},
                                      {"logic", logic, 0},          {"pixels", pixels, 0}};

int main(int argc, char **argv) {
    return compare(argc, argv, scenes, sizeof scenes / sizeof *scenes, kCGLOGLPVersion_Legacy);
}
