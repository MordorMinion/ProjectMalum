/* glsame: OpenGL 4.1 on the GPU against Apple's software renderer, which draws the same scenes (glcompare.h). `glsame A,B`
 * draws only those.
 *
 * SPDX-License-Identifier: MIT */
#define GL_SILENCE_DEPRECATION
#import <Foundation/Foundation.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl3.h>
#import "glcompare.h"

static GLuint shader(GLenum type, const char *source) {
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    char log[600] = "";
    glShaderSource(s, 2, (const char *[]){"#version 410 core\n", source}, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    if (!ok) SAY("shader: %s; ", log);
    return s;
}
/* The sources in the order vertex, fragment, geometry, control, evaluation; NULL for none */
static GLuint program(const char *const source[5], const char *varying) {
    static const GLenum type[] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER, GL_GEOMETRY_SHADER,
                                  GL_TESS_CONTROL_SHADER, GL_TESS_EVALUATION_SHADER};
    GLuint p = glCreateProgram();
    GLint ok = 0;
    char log[600] = "";
    for (int i = 0; i < 5; i++)
        if (source[i]) glAttachShader(p, shader(type[i], source[i]));
    if (varying) glTransformFeedbackVaryings(p, 1, &varying, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glGetProgramInfoLog(p, sizeof log, NULL, log);
    if (!ok) SAY("program: %s; ", log);
    glUseProgram(p);
    return p;
}
#define PROGRAM(...) program((const char *const[5]){__VA_ARGS__}, NULL)
#define U(p, name) glGetUniformLocation(p, name)

static GLuint target(GLenum format, GLenum depth, GLuint *texture) {
    GLuint f, r, va;
    glGenVertexArrays(1, &va);
    glBindVertexArray(va);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexImage2D(GL_TEXTURE_2D, 0, format, SIZE, SIZE, 0, GL_RGBA, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
    if (depth) {
        glGenRenderbuffers(1, &r);
        glBindRenderbuffer(GL_RENDERBUFFER, r);
        glRenderbufferStorage(GL_RENDERBUFFER, depth, SIZE, SIZE);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) SAY("framebuffer incomplete; ");
    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0.1f, 0.2f, 0.3f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    return f;
}
static GLuint buffer(GLenum where, const void *data, size_t size) {
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(where, b);
    glBufferData(where, size, data, GL_STATIC_DRAW);
    return b;
}
static void attribute(GLuint at, int count, int stride, int offset) {
    glEnableVertexAttribArray(at);
    glVertexAttribPointer(at, count, GL_FLOAT, GL_FALSE, stride, (void *)(intptr_t)offset);
}
static const char *const FULL =
    "out vec2 uv; void main(){ vec2 p=vec2(gl_VertexID==1?3.:-1.,gl_VertexID==2?3.:-1.); uv=p*.5+.5; "
    "gl_Position=vec4(p,0,1); }";
/* 16 x 16 texels that are different in every direction, for each level a colour of its own on top */
static void pattern(GLenum where, int layers, int levels) {
    for (int l = 0; l < levels; l++) {
        const int n = 16 >> l;
        static uint8_t px[8][16][16][4];
        for (int z = 0; z < layers; z++)
            for (int i = 0; i < n * n; i++) {
                uint8_t *c = (uint8_t *)px + 4 * (z * n * n + i);
                c[0] = 15 * (i % n) + 10, c[1] = 15 * (i / n) + 10, c[2] = 60 * l + 25 * z,
                c[3] = 255 - 9 * (i % n);
            }
        if (where == GL_TEXTURE_2D)
            glTexImage2D(where, l, GL_RGBA8, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        else if (where == GL_TEXTURE_CUBE_MAP)
            for (int z = 0; z < 6; z++)
                glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + z, l, GL_RGBA8, n, n, 0, GL_RGBA,
                             GL_UNSIGNED_BYTE, (uint8_t *)px + 4 * z * n * n);
        else
            glTexImage3D(where, l, GL_RGBA8, n, n, layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
}
static GLuint texture(GLenum where, int layers, int levels, GLenum min, GLenum mag, GLenum wrap) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(where, t);
    pattern(where, layers, levels);
    glTexParameteri(where, GL_TEXTURE_MAX_LEVEL, levels - 1);
    glTexParameteri(where, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(where, GL_TEXTURE_MAG_FILTER, mag);
    glTexParameteri(where, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(where, GL_TEXTURE_WRAP_T, wrap);
    glTexParameteri(where, GL_TEXTURE_WRAP_R, wrap);
    return t;
}
static void full(void) {
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void uniforms(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    GLuint p = PROGRAM(FULL, "in vec2 uv; out vec4 c; uniform vec4 a; uniform float b[3]; uniform mat3 m; "
                             "uniform ivec2 k; uniform bool "
                             "s; void main(){ vec3 v=m*vec3(uv,1); "
                             "c=vec4(v.x+b[1],v.y*b[2],a.z*float(k.y)/8.,1); if(s) c.r=1.-c.r; }");
    glUniform4f(U(p, "a"), 0, 0, 0.5f, 0);
    glUniform1fv(U(p, "b"), 3, (float[]){9, 0.125f, 0.75f});
    glUniformMatrix3fv(U(p, "m"), 1, GL_FALSE, (float[]){0.5f, 0.1f, 0, 0.2f, 0.6f, 0, 0.1f, 0.2f, 1});
    glUniform2i(U(p, "k"), 3, 6);
    glUniform1i(U(p, "s"), 1);
    full();
}
static void attributes(void) {
    GLuint t;
    target(GL_RGBA8, GL_DEPTH24_STENCIL8, &t);
    PROGRAM("layout(location=0) in vec3 p; layout(location=2) in vec3 c; layout(location=1) in vec2 o; out "
            "vec3 v; void main(){ v=c; "
            "gl_Position=vec4(p.xy*.45+o,p.z,1); }",
            "in vec3 v; out vec4 c; void main(){ c=vec4(v,1); }");
    const float data[] = {-1, -1, 0, 1, 0, 0, 1, -1, 0, 0, 1, 0, 1, 1, 0.5f, 0, 0, 1, -1, 1, 0.5f, 1, 1, 0};
    const float at[] = {-.5f, -.5f, .5f, -.5f, -.5f, .5f, .5f, .5f};
    const uint16_t index[] = {0, 1, 2, 0xffff, 2, 3, 0};
    buffer(GL_ARRAY_BUFFER, data, sizeof data);
    attribute(0, 3, 24, 0);
    attribute(2, 3, 24, 12);
    buffer(GL_ARRAY_BUFFER, at, sizeof at);
    attribute(1, 2, 8, 0);
    glVertexAttribDivisor(1, 1);
    buffer(GL_ELEMENT_ARRAY_BUFFER, index, sizeof index);
    glEnable(GL_PRIMITIVE_RESTART);
    glPrimitiveRestartIndex(0xffff);
    glEnable(GL_DEPTH_TEST);
    glDrawElementsInstanced(GL_TRIANGLES, 7, GL_UNSIGNED_SHORT, 0, 4);
    glDisable(GL_PRIMITIVE_RESTART);
}
static void packed(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    PROGRAM("layout(location=0) in vec2 p; layout(location=1) in vec4 a; layout(location=2) in vec4 b; "
            "layout(location=3) in ivec2 i; "
            "layout(location=4) in vec4 n; out vec4 v; void main(){ "
            "v=vec4(a.xy+b.zw*.25,float(i.y)/200.+n.x*.2,1); "
            "gl_Position=vec4(p,0,1); }",
            "in vec4 v; out vec4 c; void main(){ c=v; }");
    struct {
        int8_t p[4];
        uint8_t a[4];
        uint32_t b;
        int16_t i[2], n[4];
    } data[4];
    for (int k = 0; k < 4; k++) {
        const int x = k & 1, y = k >> 1;
        data[k] = (typeof(data[0])){{x ? 1 : -1, y ? 1 : -1},
                                    {200 * x, 180 * y, 7, 9},
                                    (uint32_t)(511 * x) << 20 | 1u << 30,
                                    {5, 90 * y},
                                    {32767 * x, 0, 0, 0}};
    }
    buffer(GL_ARRAY_BUFFER, data, sizeof data);
    for (int k = 0; k < 5; k++)
        glEnableVertexAttribArray(k);
    glVertexAttribPointer(0, 2, GL_BYTE, GL_FALSE, sizeof *data, (void *)0);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof *data, (void *)4);
    glVertexAttribPointer(2, 4, GL_INT_2_10_10_10_REV, GL_TRUE, sizeof *data, (void *)8);
    glVertexAttribIPointer(3, 2, GL_SHORT, sizeof *data, (void *)12);
    glVertexAttribPointer(4, 4, GL_SHORT, GL_TRUE, sizeof *data, (void *)16);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void textures(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    GLuint p = PROGRAM(
        FULL, "in vec2 uv; out vec4 c; uniform sampler2D a,b,d; uniform sampler2DArray e; void main(){ "
              "if(uv.x<.5) c=uv.y<.5?texture(a,uv*4.):texture(b,uv*3.-.7); else "
              "c=uv.y<.5?textureLod(d,uv,uv.x*4.-2.):"
              "texture(e,vec3(uv,3.*uv.y))+texelFetch(a,ivec2(uv*8.),0)*.2; }");
    const char *name[] = {"a", "b", "d", "e"};
    glActiveTexture(GL_TEXTURE0);
    texture(GL_TEXTURE_2D, 1, 1, GL_NEAREST, GL_NEAREST, GL_REPEAT);
    glActiveTexture(GL_TEXTURE1);
    texture(GL_TEXTURE_2D, 1, 1, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
    glActiveTexture(GL_TEXTURE2);
    texture(GL_TEXTURE_2D, 1, 5, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_MIRRORED_REPEAT);
    glActiveTexture(GL_TEXTURE3);
    texture(GL_TEXTURE_2D_ARRAY, 4, 1, GL_NEAREST, GL_NEAREST, GL_REPEAT);
    for (int i = 0; i < 4; i++)
        glUniform1i(U(p, name[i]), i);
    full();
}
static void texels(void) {
    GLuint t, b, tb;
    target(GL_RGBA8, 0, &t);
    static float data[2048][4];
    static uint32_t whole[1024];
    for (int i = 0; i < 2048; i++)
        for (int k = 0; k < 4; k++)
            data[i][k] = (float)(i * (k + 3) % 97) / 97;
    for (int i = 0; i < 1024; i++)
        whole[i] = (uint32_t)(i * 7919);
    GLuint p = PROGRAM(
        FULL,
        "in vec2 uv; out vec4 c; uniform samplerBuffer a; uniform usamplerBuffer b; void main(){ ivec2 "
        "g=ivec2(gl_FragCoord.xy); if(uv.y<.5) c=texelFetch(a,g.x+g.y*64); else { uint "
        "v=texelFetch(b,(g.x+g.y*64)%textureSize(b)).x; c=vec4(v&255u,v>>8&255u,v>>16&255u,255u)/255.; } }");
    b = buffer(GL_TEXTURE_BUFFER, data, sizeof data);
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &tb);
    glBindTexture(GL_TEXTURE_BUFFER, tb);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, b);
    b = buffer(GL_TEXTURE_BUFFER, whole, sizeof whole);
    glActiveTexture(GL_TEXTURE1);
    glGenTextures(1, &tb);
    glBindTexture(GL_TEXTURE_BUFFER, tb);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32UI, b);
    glUniform1i(U(p, "a"), 0);
    glUniform1i(U(p, "b"), 1);
    full();
}
/* Blocks: BC1 and BC3 as the program has them, each block with another colour, and a level of it */
static void squeezed(void) {
    GLuint t, s;
    target(GL_RGBA8, 0, &t);
    GLuint p = PROGRAM(FULL, "in vec2 uv; out vec4 c; uniform sampler2D a,b; void main(){ "
                             "c=uv.x<.5?textureLod(a,uv,uv.y<.5?0.:1.):texture(b,uv); }");
    for (int k = 0; k < 2; k++) {
        glActiveTexture(GL_TEXTURE0 + k);
        glGenTextures(1, &s);
        glBindTexture(GL_TEXTURE_2D, s);
        for (int l = 0; l < 2; l++) {
            const int n = 16 >> l, size = k ? 16 : 8;
            uint8_t blocks[256];
            for (int i = 0; i < n * n / 16 * size; i++)
                blocks[i] = (uint8_t)(i * 37 + 11 * l + 5);
            glCompressedTexImage2D(GL_TEXTURE_2D, l, k ? 0x83f3 : 0x83f0, n, n, 0, n * n / 16 * size, blocks);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glUniform1i(U(p, "a"), 0);
    glUniform1i(U(p, "b"), 1);
    full();
}
static void shapes(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    GLuint p =
        PROGRAM(FULL, "in vec2 uv; out vec4 c; uniform samplerCube a; uniform sampler3D b; void main(){ "
                      "c=uv.x<.5?texture(a,vec3(uv.x*4.-1.,uv.y*2.-1.,.4)):texture(b,vec3(uv,uv.y)); }");
    glActiveTexture(GL_TEXTURE0);
    texture(GL_TEXTURE_CUBE_MAP, 6, 1, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE);
    glActiveTexture(GL_TEXTURE1);
    texture(GL_TEXTURE_3D, 8, 1, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
    glUniform1i(U(p, "a"), 0);
    glUniform1i(U(p, "b"), 1);
    full();
}
static void blocks(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    GLuint p = PROGRAM(FULL, "in vec2 uv; out vec4 c; layout(std140) uniform A { vec4 a[4]; }; "
                             "layout(std140) uniform B { float x; vec3 b; }; "
                             "void main(){ c=a[int(uv.x*4.)]*uv.y+vec4(b*x,1); }");
    float a[64 + 16] = {0};
    for (int i = 0; i < 16; i++)
        a[64 + i] = (i * 7 % 11) / 12.0f;
    buffer(GL_UNIFORM_BUFFER, (float[]){0.25f, 0, 0, 0, 0.5f, 0.1f, 0.9f, 0}, 32);
    GLuint b;
    glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, (GLint *)&b);
    glBindBufferBase(GL_UNIFORM_BUFFER, 3, b);
    glBindBufferRange(GL_UNIFORM_BUFFER, 1, buffer(GL_UNIFORM_BUFFER, a, sizeof a), 256, 64);
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "A"), 1);
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "B"), 3);
    full();
}
static void blending(void) {
    GLuint t;
    target(GL_RGBA8, GL_DEPTH24_STENCIL8, &t);
    GLuint p = PROGRAM("uniform vec4 r; uniform float z; void main(){ "
                       "gl_Position=vec4(mix(r.xy,r.zw,vec2(gl_VertexID&1,gl_VertexID>>1)),z,1); }",
                       "out vec4 c; uniform vec4 colour; void main(){ c=colour; }");
    struct {
        float r[4], z, c[4];
    } q[] = {{{-.9f, -.9f, .3f, .3f}, .2f, {1, .3f, .2f, .5f}},
             {{-.4f, -.5f, .8f, .6f}, -.2f, {.1f, .9f, .4f, .4f}},
             {{-.7f, .1f, .6f, .9f}, .1f, {.2f, .3f, 1, .75f}}};
    glEnable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glScissor(4, 6, 52, 50);
    for (int i = 0; i < 3; i++) {
        glBlendFuncSeparate(i == 1 ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
        glBlendEquation(i == 2 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
        glStencilFunc(i == 2 ? GL_EQUAL : GL_ALWAYS, 1, 255);
        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        glUniform4fv(U(p, "r"), 1, q[i].r);
        glUniform1f(U(p, "z"), q[i].z);
        glUniform4fv(U(p, "colour"), 1, q[i].c);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
}
static void targets(void) {
    GLuint t[3];
    GLuint f = target(GL_RGBA16F, 0, &t[0]);
    for (int i = 1; i < 3; i++) {
        glGenTextures(1, &t[i]);
        glBindTexture(GL_TEXTURE_2D, t[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, i == 1 ? GL_RG8 : GL_RGB10_A2, SIZE, SIZE, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, t[i], 0);
    }
    glDrawBuffers(3, (GLenum[]){GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2});
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        SAY("three targets incomplete; ");
    PROGRAM(FULL, "in vec2 uv; layout(location=0) out vec4 a; layout(location=1) out vec4 b; "
                  "layout(location=2) out vec4 c; void main(){ "
                  "a=vec4(uv*3.,0,1); b=vec4(uv.yx,0,1); c=vec4(uv.x*uv.y,gl_FragCoord.xy/64.,1); }");
    full();
    (void)f;
    GLuint last;
    target(GL_RGBA8, 0, &last);
    GLuint p = PROGRAM(
        FULL,
        "in vec2 uv; out vec4 c; uniform sampler2D a,b,d; void main(){ c=uv.x<.33?texture(a,uv)/3.:uv.x<.66?"
        "texture(b,uv):texture(d,uv); }");
    const char *name[] = {"a", "b", "d"};
    for (int i = 0; i < 3; i++) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, t[i]);
        glUniform1i(U(p, name[i]), i);
    }
    full();
}
static void compared(void) {
    GLuint t, d, f;
    glGenTextures(1, &d);
    glBindTexture(GL_TEXTURE_2D, d);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, SIZE, SIZE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, d, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glViewport(0, 0, SIZE, SIZE);
    glEnable(GL_DEPTH_TEST);
    glClear(GL_DEPTH_BUFFER_BIT);
    PROGRAM("void main(){ vec2 p=vec2(gl_VertexID==1?1.:-1.,gl_VertexID==2?1.:-1.); "
            "gl_Position=vec4(p,p.x*.4,1); }",
            "void main(){}");
    full();
    glDisable(GL_DEPTH_TEST);
    target(GL_RGBA8, 0, &t);
    glBindTexture(GL_TEXTURE_2D, d);
    PROGRAM(FULL, "in vec2 uv; out vec4 c; uniform sampler2DShadow s; void main(){ "
                  "c=vec4(texture(s,vec3(uv,.45)),uv,1); }");
    full();
}
static void samples(void) {
    GLuint t, f, r;
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glGenRenderbuffers(1, &r);
    glBindRenderbuffer(GL_RENDERBUFFER, r);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, SIZE, SIZE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r);
    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0, 0, 0.5f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    PROGRAM("void main(){ "
            "gl_Position=vec4(vec2[3](vec2(-.8,-.7),vec2(.9,-.3),vec2(-.1,.85))[gl_VertexID],0,1); }",
            "out vec4 c; void main(){ c=vec4(1,.8,0,1); }");
    full();
    GLuint to = target(GL_RGBA8, 0, &t);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, f);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
    glBlitFramebuffer(0, 0, SIZE, SIZE, 0, 0, SIZE, SIZE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, to);
}
static void lines(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    PROGRAM("void main(){ float a=float(gl_VertexID)*.7; gl_Position=vec4(cos(a)*.8,sin(a)*.8,0,1); "
            "gl_PointSize=9.; }",
            "out vec4 c; void main(){ c=vec4(gl_PointCoord,1,1); }");
    glEnable(GL_PROGRAM_POINT_SIZE);
    glDrawArrays(GL_POINTS, 0, 5);
    glPointParameteri(GL_POINT_SPRITE_COORD_ORIGIN, GL_LOWER_LEFT);
    glDrawArrays(GL_POINTS, 5, 4);
    glDisable(GL_PROGRAM_POINT_SIZE);
    PROGRAM("void main(){ "
            "gl_Position=vec4(float(gl_VertexID&1)*1.5-.75,float(gl_VertexID/2)*.25-.5+1./64.,0,1); }",
            "out vec4 c; void main(){ c=vec4(1,.5,0,1); }");
    glDrawArrays(GL_LINES, 0, 8);
}
static void geometry(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    PROGRAM("void main(){ gl_Position=vec4(float(gl_VertexID%3)*.6-.6,float(gl_VertexID/3)*.6-.6,0,1); }",
            "in vec3 v; out vec4 c; void main(){ c=vec4(v,1); }",
            "layout(points) in; layout(triangle_strip,max_vertices=4) out; out vec3 v; void main(){ for(int "
            "i=0;i<4;i++){ vec2 "
            "o=vec2(i&1,i>>1); v=vec3(o,float(gl_PrimitiveIDIn)/9.); "
            "gl_Position=gl_in[0].gl_Position+vec4(o*.4-.2,0,0); EmitVertex(); } "
            "EndPrimitive(); }");
    glDrawArrays(GL_POINTS, 0, 9);
}
static void tessellation(void) {
    GLuint t;
    target(GL_RGBA8, 0, &t);
    PROGRAM(
        "void main(){ gl_Position=vec4(vec2[3](vec2(-.8,-.8),vec2(.8,-.8),vec2(0,.8))[gl_VertexID],0,1); }",
        "in vec3 v; out vec4 c; void main(){ c=vec4(v,1); }", NULL,
        "layout(vertices=3) out; void main(){ "
        "gl_out[gl_InvocationID].gl_Position=gl_in[gl_InvocationID].gl_Position; "
        "gl_TessLevelInner[0]=3.; gl_TessLevelOuter[0]=4.; gl_TessLevelOuter[1]=4.; gl_TessLevelOuter[2]=4.; "
        "}",
        "layout(triangles,equal_spacing,ccw) in; out vec3 v; void main(){ v=gl_TessCoord; vec4 "
        "p=v.x*gl_in[0].gl_Position+v.y*gl_in[1].gl_Position+v.z*gl_in[2].gl_Position; "
        "gl_Position=vec4(p.xy*(1.+.3*v.x*v.y),0,1); }");
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    glDrawArrays(GL_PATCHES, 0, 3);
}
static void feedback(void) {
    GLuint t, b, query, count = 0;
    target(GL_RGBA8, 0, &t);
    program(
        (const char *const[5]){"out vec4 v; void main(){ v=vec4(gl_VertexID,gl_VertexID*gl_VertexID,.5,1); "
                               "gl_Position=vec4(0,0,0,1); }",
                               "out vec4 c; void main(){ c=vec4(1); }"},
        "v");
    b = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, NULL, 256);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginTransformFeedback(GL_POINTS);
    glDrawArrays(GL_POINTS, 0, 6);
    glEndTransformFeedback();
    glDisable(GL_RASTERIZER_DISCARD);
    float v[24] = {0};
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof v, v);
    for (int i = 0; i < 6; i++)
        SAY("%g,%g,%g,%g ", v[4 * i], v[4 * i + 1], v[4 * i + 2], v[4 * i + 3]);
    /* and how many samples a triangle of a quarter of the picture has */
    PROGRAM("void main(){ gl_Position=vec4(vec2[3](vec2(-1,-1),vec2(1,-1),vec2(-1,0))[gl_VertexID],0,1); }",
            "out vec4 c; void main(){ c=vec4(0,1,0,1); }");
    glGenQueries(1, &query);
    glBeginQuery(GL_SAMPLES_PASSED, query);
    full();
    glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &count);
    SAY("%u samples ", count);
}
static void copies(void) {
    GLuint t, other, b;
    target(GL_RGBA8, 0, &t);
    PROGRAM(FULL, "in vec2 uv; out vec4 c; void main(){ c=vec4(uv,step(.5,uv.x),1); }");
    full();
    glGenTextures(1, &other);
    glBindTexture(GL_TEXTURE_2D, other);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 5, 7, 10, 12, 40, 30);
    /* a rectangle through a pixel buffer, and all the levels from it */
    b = buffer(GL_PIXEL_UNPACK_BUFFER, NULL, 20 * 10 * 4);
    uint8_t *px = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
    for (int i = 0; px && i < 800; i++)
        px[i] = (uint8_t)(i * 5 | 128);
    glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 40, 40, 20, 10, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    (void)b;
    /* the rest of it is not defined */
    static uint8_t black[SIZE * SIZE * 4];
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIZE, 7, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 7, 5, SIZE - 7, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 45, 7, 19, 33, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 5, 37, 35, 27, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 40, 37, 5, 3, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 40, 50, 24, 14, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 60, 40, 4, 10, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glGenerateMipmap(GL_TEXTURE_2D);
    PROGRAM(FULL, "in vec2 uv; out vec4 c; uniform sampler2D s; void main(){ "
                  "c=uv.x+uv.y<1.?texelFetch(s,ivec2(gl_FragCoord.xy),0):"
                  "texelFetch(s,ivec2(gl_FragCoord.xy)/4,2); }");
    full();
}
static const struct scene scenes[] = {
    {"uniforms", uniforms, 0},  {"attributes", attributes, 40}, {"packed", packed, 0},
    {"textures", textures, 60}, {"texels", texels, 0},          {"compressed", squeezed, 0},
    {"shapes", shapes, 80},     {"blocks", blocks, 0},          {"blending", blending, 0},
    {"targets", targets, 20},   {"shadow", compared, 40},       {"samples", samples, 60},
    {"lines", lines, 60},       {"geometry", geometry, 40},     {"tessellation", tessellation, 90},
    {"feedback", feedback, 0},  {"copies", copies, 0}};

int main(int argc, char **argv) {
    return compare(argc, argv, scenes, sizeof scenes / sizeof *scenes, kCGLOGLPVersion_GL4_Core);
}
