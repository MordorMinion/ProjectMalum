/* glorder: an OpenGL window whose every picture shows its number in the colours of three columns: each has 6 bits of it, the
 * lowest on the left, as 4 steps of red, green and blue. It is drawn slowly, in 40 bands over a red ground. On the screen, or in
 * a recording of it, no column may have two colours, and no picture an older number than the one before: the window server
 * would have shown a surface that the GPU was not done with. glorder [work per pixel] [seconds] [pause]: with
 * pause, as in mtlorder, only every 21st picture is that heavy, and has to be on the screen for the second after it.
 *
 * SPDX-License-Identifier: MIT */
#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl3.h>
#include <time.h>
enum { SIDE = 480, BANDS = 40 };
static double seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}
static void attach(GLuint program, GLenum kind, const char *text) {
    const GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glAttachShader(program, s);
}
int main(int argc, char **argv) {
    @autoreleasepool {
        const int work = argc > 1 ? atoi(argv[1]) : 400;
        const double most = argc > 2 ? atof(argv[2]) : 8;
        const BOOL pause = argc > 3 && !strcmp(argv[3], "pause");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, SIDE, SIDE)
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        w.level = NSFloatingWindowLevel;
        NSOpenGLPixelFormatAttribute a[] = {NSOpenGLPFAOpenGLProfile,
                                            NSOpenGLProfileVersion3_2Core,
                                            NSOpenGLPFADoubleBuffer,
                                            NSOpenGLPFAAccelerated,
                                            NSOpenGLPFAColorSize,
                                            24,
                                            0};
        NSOpenGLContext *c =
            [[NSOpenGLContext alloc] initWithFormat:[[NSOpenGLPixelFormat alloc] initWithAttributes:a]
                                       shareContext:nil];
        w.contentView.wantsLayer = YES;
        [w orderFrontRegardless];
        c.view = w.contentView;
        [c makeCurrentContext];
        const GLint none = 0;
        [c setValues:&none forParameter:NSOpenGLContextParameterSwapInterval];
        const GLuint p = glCreateProgram();
        attach(p, GL_VERTEX_SHADER,
               "#version 150\nuniform vec2 band;void main(){vec2 q=vec2(gl_VertexID&1,gl_VertexID>>1);"
               "gl_Position=vec4(q.x*2-1,mix(band.x,band.y,q.y),0,1);}");
        attach(p, GL_FRAGMENT_SHADER,
               "#version 150\nuniform int number,work;out vec4 o;void main(){float x=gl_FragCoord.x;"
               "int d=number>>6*int(x/160);for(int i=0;i<work;i++)x=fract(x*1.37+.1);"
               "o=vec4(vec3(d>>4&3,d>>2&3,d&3)/3+(x>2?1:0),1);}");
        glLinkProgram(p);
        glUseProgram(p);
        GLuint array;
        glGenVertexArrays(1, &array);
        glBindVertexArray(array);
        const GLint heavy = glGetUniformLocation(p, "work");
        const GLint number = glGetUniformLocation(p, "number"), band = glGetUniformLocation(p, "band");
        const double start = seconds();
        int n = 0;
        while (seconds() - start < most) {
            @autoreleasepool {
                glViewport(0, 0, SIDE, SIDE);
                glClearColor(1, 0, 0, 1);
                glClear(GL_COLOR_BUFFER_BIT);
                glUniform1i(number, n);
                glUniform1i(heavy, pause && n % 21 != 20 ? 5 : work);
                for (int i = 0; i < BANDS; i++) {
                    glUniform2f(band, (float)i * 2 / BANDS - 1, (float)(i + 1) * 2 / BANDS - 1);
                    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                }
                [c flushBuffer];
                n++;
                if (pause && n % 21 == 0) usleep(1000000);
                for (NSEvent *e; (e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                         untilDate:nil
                                                            inMode:NSDefaultRunLoopMode
                                                           dequeue:YES]);)
                    [NSApp sendEvent:e];
            }
        }
        printf("%d pictures, %.0f a second, GL error %u\n", n, n / (seconds() - start), glGetError());
        return 0;
    }
}
