// ct07_gltest: isolate colour byte order on the open GPU stack (EGL/GLES2).
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void px(const char *what, const unsigned char *p, const char *want) {
    printf("%-34s %3u %3u %3u %3u   (want %s)\n", what, p[0], p[1], p[2], p[3], want);
}

static GLuint prog(const char *vs, const char *fs) {
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL); glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL); glCompileShader(f);
    GLuint p = glCreateProgram(); glAttachShader(p, v); glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos"); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[512]; glGetProgramInfoLog(p, sizeof log, NULL, log); printf("link: %s\n", log); }
    return p;
}

static const char *VS = "attribute vec2 pos; varying vec2 uv; void main(){ uv = pos*0.5+0.5; gl_Position = vec4(pos,0.0,1.0); }";
static const char *FS_CONST = "precision mediump float; void main(){ gl_FragColor = vec4(0.1,0.2,0.3,0.4); }";
static const char *FS_TEX = "precision mediump float; varying vec2 uv; uniform sampler2D t; void main(){ gl_FragColor = texture2D(t, uv); }";
static const char *FS_EXT = "#extension GL_OES_EGL_image_external : require\nprecision mediump float; varying vec2 uv; uniform samplerExternalOES t; void main(){ gl_FragColor = texture2D(t, uv); }";

static void quad(GLuint p) {
    static const float v[] = { -1,-1, 1,-1, -1,1, 1,1 };
    glUseProgram(p); glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}


static void tmap(int w, int h) {
    static unsigned char all[240 * 320 * 4];
    if (w <= 16 || !getenv("MAP")) return;
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, all);
    for (int ty = (h - 1) / 16; ty >= 0; ty--) {
        char line[32]; int n = 0;
        for (int tx = 0; tx < (w + 15) / 16 && n < 30; tx++) {
            const unsigned char *q = all + 4 * ((ty * 16 + 8) * w + tx * 16 + 8);
            line[n++] = q[0] == 26 ? '#' : (q[0] == 255 ? 'r' : (q[1] == 255 ? 'g' : (q[2] == 255 ? 'b' : '?')));
        }
        line[n] = 0; printf("   map %2d %s\n", ty, line);
    }
}
static void vq(GLuint pc, int w, int h) {
    if (getenv("VPEACH")) glViewport(0, 0, w, h);
    if (getenv("TWICE")) quad(pc);
    if (getenv("SMALLFIRST")) { glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 1, 1); quad(pc); glDisable(GL_SCISSOR_TEST); }
    quad(pc);
}

/* clear+draw in one batch vs separate batches, on the current framebuffer */
static void cleardraw(const char *tag, GLuint pc, int w, int h) {
    unsigned char p[4]; char what[64];
    glViewport(0, 0, w, h);
    glClearColor(1.0f, 0.0f, 0.0f, 0.5f); glClear(GL_COLOR_BUFFER_BIT);
    vq(pc, w, h);
    glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    snprintf(what, sizeof what, "%s clear+draw", tag); px(what, p, "26 51 77 102"); tmap(w, h);
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    vq(pc, w, h);
    glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    snprintf(what, sizeof what, "%s clear|draw", tag); px(what, p, "26 51 77 102"); tmap(w, h);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    glEnable(GL_SCISSOR_TEST); glScissor(0, 0, w / 2 + 1, h / 2 + 1);
    vq(pc, w, h); glDisable(GL_SCISSOR_TEST);
    glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    snprintf(what, sizeof what, "%s draw only", tag); px(what, p, "26 51 77 102"); tmap(w, h);
}

int main(int argc, char **argv) {
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(d, NULL, NULL)) { printf("eglInitialize failed\n"); return 1; }
    const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig c; EGLint n = 0;
    if (!eglChooseConfig(d, ca, &c, 1, &n) || n < 1) { printf("no pbuffer config\n"); return 1; }
    const EGLint sa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, sa);
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
    if (s == EGL_NO_SURFACE || x == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, x)) { printf("pbuffer/context failed 0x%x\n", eglGetError()); return 1; }
    printf("%s / %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER));
    unsigned char p[4];

    if (argc > 1 && !strcmp(argv[1], "uni")) {
        /* uniform test: every draw sets a new colour through a uniform */
        GLuint pu = prog(VS, "precision mediump float; uniform vec4 col; void main(){ gl_FragColor = col; }");
        GLint loc = glGetUniformLocation(pu, "col");
        GLuint tt, fb;
        glGenTextures(1, &tt); glBindTexture(GL_TEXTURE_2D, tt);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tt, 0);
        glViewport(0, 0, 64, 64);
        for (int i = 1; i <= 6; i++) {
            unsigned char px4[4];
            glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(pu); glUniform4f(loc, i * 40 / 255.0f, 0, 0, 1);
            quad(pu);
            glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px4);
            printf("U draw %d red %3d (want %3d)\n", i, px4[0], i * 40);
        }
        /* same through a vertex shader uniform */
        GLuint pv = prog("attribute vec2 pos; uniform vec4 vcol; varying vec4 c; void main(){ c = vcol; gl_Position = vec4(pos,0.0,1.0); }",
                         "precision mediump float; varying vec4 c; void main(){ gl_FragColor = c; }");
        GLint vloc = glGetUniformLocation(pv, "vcol");
        for (int i = 1; i <= 6; i++) {
            unsigned char px4[4];
            glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(pv); glUniform4f(vloc, i * 40 / 255.0f, 0, 0, 1);
            quad(pv);
            glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px4);
            printf("V draw %d red %3d (want %3d)\n", i, px4[0], i * 40);
        }
        /* two draws per batch, different VS uniforms, side by side */
        for (int i = 1; i <= 3; i++) {
            unsigned char a[4], b[4];
            glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(pv);
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, 32, 64); glUniform4f(vloc, (i * 40) / 255.0f, 0, 0, 1); quad(pv);
            glScissor(32, 0, 32, 64); glUniform4f(vloc, (i * 40 + 20) / 255.0f, 0, 0, 1); quad(pv);
            glDisable(GL_SCISSOR_TEST);
            glReadPixels(16, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
            glReadPixels(48, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
            printf("W batch %d left %3d (want %3d) right %3d (want %3d)\n", i, a[0], i * 40, b[0], i * 40 + 20);
        }
        return 0;
    }
    if (argc > 1) {
        /* order test: the given FBO sizes first, in a fresh context */
        GLuint pc = prog(VS, FS_CONST);
        for (int a = 1; a < argc; a++) {
            int w = 0, h = 0;
            if (sscanf(argv[a], "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0 || w > 240 || h > 320) continue;
            GLuint tt, fb; char tag[32];
            glGenTextures(1, &tt); glBindTexture(GL_TEXTURE_2D, tt);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tt, 0);
            int rep = getenv("REPEAT") ? atoi(getenv("REPEAT")) : 1;
            for (int r = 0; r < rep; r++) {
                snprintf(tag, sizeof tag, "O texfbo %dx%d #%d", w, h, r);
                cleardraw(tag, pc, w, h);
            }
        }
        return 0;
    }

    glClearColor(1.0f, 0.0f, 0.0f, 0.5f); glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); px("1 pbuffer clear (1,0,0,.5)", p, "255 0 0 128");

    quad(prog(VS, FS_CONST));
    printf("   glError after draw 0x%x\n", glGetError());
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); px("2 pbuffer shader const", p, "26 51 77 102");

    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    unsigned char tex[4 * 4 * 4];
    for (int i = 0; i < 16; i++) { tex[4*i] = 10; tex[4*i+1] = 60; tex[4*i+2] = 120; tex[4*i+3] = 200; }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    quad(prog(VS, FS_TEX));
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); px("3 pbuffer sample RGBA texture", p, "10 60 120 200");

    // gralloc buffers, as SurfaceFlinger uses them
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC getbuf = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC mkimg = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bindimg = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    for (int fmt = 1; fmt <= 2; fmt++) {
        AHardwareBuffer_Desc ad; memset(&ad, 0, sizeof ad);
        ad.width = 16; ad.height = 16; ad.layers = 1;
        ad.format = fmt == 1 ? AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM : AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
        ad.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                   AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
        AHardwareBuffer *hb = NULL;
        if (AHardwareBuffer_allocate(&ad, &hb) != 0) { printf("AHB alloc %d failed\n", fmt); continue; }
        const char *fname = fmt == 1 ? "RGBA_8888" : "RGBX_8888";
        // 4: GPU renders into the gralloc buffer, CPU reads it
        EGLint ia[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        EGLImageKHR img = mkimg(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, getbuf(hb), ia);
        if (img == EGL_NO_IMAGE_KHR) { printf("%s: eglCreateImage failed 0x%x\n", fname, eglGetError()); continue; }
        GLuint rt; glGenTextures(1, &rt); glBindTexture(GL_TEXTURE_2D, rt); bindimg(GL_TEXTURE_2D, img);
        GLuint fb; glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
        printf("%s fbo status 0x%x\n", fname, glCheckFramebufferStatus(GL_FRAMEBUFFER));
        glViewport(0, 0, 16, 16);
        glClearColor(0.1f, 0.2f, 0.3f, 0.4f); glClear(GL_COLOR_BUFFER_BIT);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        char what[64]; snprintf(what, sizeof what, "4 %s clear, glReadPixels", fname); px(what, p, "26 51 77 102");
        glFinish();
        void *m = NULL; AHardwareBuffer_Desc od; AHardwareBuffer_describe(hb, &od);
        if (AHardwareBuffer_lock(hb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &m) == 0) {
            snprintf(what, sizeof what, "5 %s clear, CPU lock", fname); px(what, (unsigned char *)m + 4 * (4 * od.stride + 4), "26 51 77 102 (or 255 alpha)");
            AHardwareBuffer_unlock(hb, NULL);
        }
        // 5b: draws into the gralloc buffer
        glBindFramebuffer(GL_FRAMEBUFFER, fb); glViewport(0, 0, 16, 16);
        quad(prog(VS, FS_CONST)); glFinish();
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        snprintf(what, sizeof what, "5b %s shader const, read", fname); px(what, p, "26 51 77 102");
        glBindTexture(GL_TEXTURE_2D, t); { GLuint pt = prog(VS, FS_TEX); glUseProgram(pt); glUniform1i(glGetUniformLocation(pt, "t"), 0); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, t); quad(pt); }
        glFinish();
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        snprintf(what, sizeof what, "5c %s sampled texture, read", fname); px(what, p, "10 60 120 200");
        if (AHardwareBuffer_lock(hb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &m) == 0) {
            snprintf(what, sizeof what, "5d %s after draws, CPU lock", fname); px(what, (unsigned char *)m + 4 * (4 * od.stride + 4), "10 60 120 200/255");
            AHardwareBuffer_unlock(hb, NULL);
        }
        printf("   glError 0x%x\n", glGetError());
        // 6: CPU fills the gralloc buffer, GPU samples it (SurfaceFlinger's path)
        if (AHardwareBuffer_lock(hb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, NULL, &m) == 0) {
            for (unsigned y = 0; y < 16; y++) for (unsigned xx = 0; xx < 16; xx++) {
                unsigned char *q = (unsigned char *)m + 4 * (y * od.stride + xx); q[0] = 10; q[1] = 60; q[2] = 120; q[3] = 200; }
            AHardwareBuffer_unlock(hb, NULL);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0); glViewport(0, 0, 16, 16);
        EGLImageKHR img2 = mkimg(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, getbuf(hb), ia);
        GLuint et; glGenTextures(1, &et); glBindTexture(GL_TEXTURE_EXTERNAL_OES, et); bindimg(GL_TEXTURE_EXTERNAL_OES, img2);
        GLuint pe = prog(VS, FS_EXT); glUseProgram(pe); glUniform1i(glGetUniformLocation(pe, "t"), 0);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_EXTERNAL_OES, et);
        quad(pe);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        snprintf(what, sizeof what, "6 %s CPU-filled, GPU sampled", fname); px(what, p, fmt == 1 ? "10 60 120 200" : "10 60 120 255");
    }
    {
        GLuint pc = prog(VS, FS_CONST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        cleardraw("7 pbuffer16", pc, 16, 16);
        const int sz[3][2] = { { 16, 16 }, { 64, 64 }, { 240, 320 } };
        for (int i = 0; i < 3; i++) {
            GLuint tt, fb; char tag[32];
            glGenTextures(1, &tt); glBindTexture(GL_TEXTURE_2D, tt);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sz[i][0], sz[i][1], 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tt, 0);
            snprintf(tag, sizeof tag, "8 texfbo %dx%d", sz[i][0], sz[i][1]);
            cleardraw(tag, pc, sz[i][0], sz[i][1]);
        }
        for (int i = 0; i < 3; i++) {
            AHardwareBuffer_Desc ad; memset(&ad, 0, sizeof ad);
            ad.width = sz[i][0]; ad.height = sz[i][1]; ad.layers = 1;
            ad.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
            ad.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
            AHardwareBuffer *hb = NULL;
            if (AHardwareBuffer_allocate(&ad, &hb) != 0) { printf("AHB %d alloc failed\n", i); continue; }
            EGLint ia[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
            EGLImageKHR img = mkimg(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, getbuf(hb), ia);
            GLuint tt, fb; char tag[32];
            glGenTextures(1, &tt); glBindTexture(GL_TEXTURE_2D, tt); bindimg(GL_TEXTURE_2D, img);
            glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tt, 0);
            snprintf(tag, sizeof tag, "9 ahbfbo %dx%d", sz[i][0], sz[i][1]);
            cleardraw(tag, pc, sz[i][0], sz[i][1]);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    printf("glError 0x%x\n", glGetError());
    return 0;
}
