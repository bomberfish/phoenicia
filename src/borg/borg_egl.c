/*
 * borg_egl.c - libEGL.so for the guest, over ANGLE.  UNTESTED.
 *
 * The engine draws a stream it gets no decoder window for (a screen share)
 * with EGL and GLES 2: images from an AImageReader are imported as
 * EGLImages (eglGetNativeClientBufferANDROID, eglCreateImageKHR with
 * EGL_NATIVE_BUFFER_ANDROID), bound to an external texture
 * (glEGLImageTargetTexture2DOES) and drawn with a samplerExternalOES shader
 * onto a window surface made over the tile's ANativeWindow.
 * (libapp.so strings: media-mobile-host render.rs.)
 *
 * ANGLE for Windows Phone 8.1 (the Microsoft Open Technologies WinRT
 * build: libEGL.dll and libGLESv2.dll, put in the package by hand) has
 * GLES 2 on D3D11 feature level 9_3, and none of the Android parts.  So:
 *
 *  - an Android hardware buffer (borg_mediacodec.c: a decoded frame) is
 *    converted on the decoder's device into a BGRA texture shared with
 *    ANGLE's by its share handle, made a pbuffer
 *    (EGL_ANGLE_d3d_share_handle_client_buffer), and bound to the texture
 *    with eglBindTexImage where the engine binds the image;
 *  - GL_TEXTURE_EXTERNAL_OES is GL_TEXTURE_2D, and shader sources lose the
 *    OES_EGL_image_external extension and say sampler2D;
 *  - a window surface is a pbuffer over a shared texture, copied into the
 *    tile's swap chain at eglSwapBuffers (the tile keeps its swap chain:
 *    the decoder draws into it directly when it can);
 *  - fences are finished at once (glFinish), there are no native fences.
 *
 * The guest is soft-float: a float argument comes in an integer register,
 * so every GL entry point that takes one is wrapped here; entry points
 * with integer and pointer arguments only are ANGLE's own.  Off unless the
 * setting is on (Settings, "Video through OpenGL"), and then only if
 * ANGLE loads; otherwise dlopen("libEGL.so") fails as it always has and
 * the engine leaves such streams to the host (borg_mediacodec.c frames
 * targets).
 */

#include "msvc_compat.h"
#include "borg_loader.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/wp_video.h"

extern void host_log(const char *msg);
extern int phx_setting_egl(void);
extern int borg_ahb_frame(void *ahb, WpVideoFrame *f, int *w, int *h);
extern int borg_video_window_hold(void *win, WpVideoView **view, int *w, int *h);
extern void borg_video_window_release(void *win);

static void say(const char *fmt, ...)
{
    char lb[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* ---- EGL and GL names ---- */

typedef int32_t  EGLint;
typedef unsigned EGLBoolean;
typedef unsigned EGLenum;
typedef void    *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLClientBuffer, *EGLImage, *EGLSync;
typedef unsigned GLenum, GLuint, GLbitfield;
typedef int      GLint, GLsizei;
typedef char     GLchar;
typedef unsigned char GLboolean, GLubyte;
typedef float    GLfloat, GLclampf;

#define EGL_FALSE 0
#define EGL_TRUE  1
#define EGL_SUCCESS                 0x3000
#define EGL_BAD_ACCESS              0x3002
#define EGL_BAD_PARAMETER           0x300C
#define EGL_ALPHA_SIZE              0x3021
#define EGL_BLUE_SIZE               0x3022
#define EGL_GREEN_SIZE              0x3023
#define EGL_RED_SIZE                0x3024
#define EGL_NATIVE_VISUAL_ID        0x302E
#define EGL_SURFACE_TYPE            0x3033
#define EGL_NONE                    0x3038
#define EGL_BIND_TO_TEXTURE_RGBA    0x303A
#define EGL_RENDERABLE_TYPE         0x3040
#define EGL_VENDOR                  0x3053
#define EGL_VERSION                 0x3054
#define EGL_EXTENSIONS              0x3055
#define EGL_HEIGHT                  0x3056
#define EGL_WIDTH                   0x3057
#define EGL_TEXTURE_RGBA            0x305E
#define EGL_TEXTURE_2D              0x305F
#define EGL_TEXTURE_FORMAT          0x3080
#define EGL_TEXTURE_TARGET          0x3081
#define EGL_BACK_BUFFER             0x3084
#define EGL_CLIENT_APIS             0x308D
#define EGL_CONTEXT_CLIENT_VERSION  0x3098
#define EGL_CONTEXT_MINOR_VERSION   0x30FB
#define EGL_SYNC_STATUS             0x30F1
#define EGL_SIGNALED                0x30F2
#define EGL_CONDITION_SATISFIED     0x30F6
#define EGL_SYNC_TYPE               0x30F7
#define EGL_SYNC_FENCE              0x30F9
#define EGL_NATIVE_BUFFER_ANDROID   0x3140
#define EGL_RECORDABLE_ANDROID      0x3142
#define EGL_FRAMEBUFFER_TARGET_ANDROID 0x3147
#define EGL_PBUFFER_BIT             0x0001
#define EGL_WINDOW_BIT              0x0004
#define EGL_OPENGL_ES2_BIT          0x0004
#define EGL_OPENGL_ES3_BIT          0x0040
#define EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE   0x3200
#define EGL_PLATFORM_ANGLE_ANGLE                0x3202
#define EGL_PLATFORM_ANGLE_TYPE_ANGLE           0x3203
#define EGL_PLATFORM_ANGLE_MAX_VERSION_MAJOR_ANGLE 0x3204
#define EGL_PLATFORM_ANGLE_MAX_VERSION_MINOR_ANGLE 0x3205
#define EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE     0x3208

#define GL_TEXTURE_2D               0x0DE1
#define GL_EXTENSIONS               0x1F03
#define GL_TEXTURE_BINDING_2D       0x8069
#define GL_TEXTURE_EXTERNAL_OES     0x8D65
#define GL_TEXTURE_BINDING_EXTERNAL_OES 0x8D67

#define APIENTRY_ /* ARM: one calling convention */

/* ---- ANGLE ---- */

typedef void *(*fn_proc)(const char *);
static struct {
    HMODULE egl, gles;
    int tried, ok;
    fn_proc GetProcAddress;
    EGLDisplay (*GetDisplay)(void *);
    EGLDisplay (*GetPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
    EGLBoolean (*Initialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*Terminate)(EGLDisplay);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLBoolean (*GetConfigs)(EGLDisplay, EGLConfig *, EGLint, EGLint *);
    EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint *);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    EGLSurface (*CreatePbufferFromClientBuffer)(EGLDisplay, EGLenum, EGLClientBuffer, EGLConfig, const EGLint *);
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*QuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);
    EGLBoolean (*QueryContext)(EGLDisplay, EGLContext, EGLint, EGLint *);
    EGLBoolean (*SurfaceAttrib)(EGLDisplay, EGLSurface, EGLint, EGLint);
    EGLBoolean (*SwapInterval)(EGLDisplay, EGLint);
    EGLBoolean (*BindTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*ReleaseTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*BindAPI)(EGLenum);
    EGLenum    (*QueryAPI)(void);
    EGLBoolean (*WaitClient)(void);
    EGLBoolean (*WaitGL)(void);
    EGLBoolean (*WaitNative)(EGLint);
    EGLBoolean (*ReleaseThread)(void);
    EGLint     (*GetError)(void);
    const char *(*QueryString)(EGLDisplay, EGLint);
    EGLContext (*GetCurrentContext)(void);
    EGLDisplay (*GetCurrentDisplay)(void);
    EGLSurface (*GetCurrentSurface)(EGLint);
    /* GLES */
    void (*Finish)(void);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*TexParameteriv)(GLenum, GLenum, const GLint *);
    void (*TexParameterf)(GLenum, GLenum, GLfloat);
    void (*TexParameterfv)(GLenum, GLenum, const GLfloat *);
    void (*GetTexParameteriv)(GLenum, GLenum, GLint *);
    void (*GetTexParameterfv)(GLenum, GLenum, GLfloat *);
    void (*GetIntegerv)(GLenum, GLint *);
    void (*ShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
    const GLubyte *(*GetString)(GLenum);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*BlendColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*ClearDepthf)(GLfloat);
    void (*DepthRangef)(GLfloat, GLfloat);
    void (*LineWidth)(GLfloat);
    void (*PolygonOffset)(GLfloat, GLfloat);
    void (*SampleCoverage)(GLfloat, GLboolean);
    void (*Uniform1f)(GLint, GLfloat);
    void (*Uniform2f)(GLint, GLfloat, GLfloat);
    void (*Uniform3f)(GLint, GLfloat, GLfloat, GLfloat);
    void (*Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void (*VertexAttrib1f)(GLuint, GLfloat);
    void (*VertexAttrib2f)(GLuint, GLfloat, GLfloat);
    void (*VertexAttrib3f)(GLuint, GLfloat, GLfloat, GLfloat);
    void (*VertexAttrib4f)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
} A;

/* The display everything is on: ANGLE's D3D11 at feature level 9_3. */
static EGLDisplay s_dpy;
static EGLConfig  s_tex_config;     /* a config pbuffers can be bound to textures from */

#define EGL_SYM(field, name) do { *(void **)&A.field = (void *)GetProcAddress(A.egl, name); \
    if (!A.field && A.GetProcAddress) *(void **)&A.field = A.GetProcAddress(name); } while (0)
#define GL_SYM(field, name) do { *(void **)&A.field = (void *)GetProcAddress(A.gles, name); } while (0)

static int angle_load(void)
{
    if (A.tried) return A.ok;
    A.tried = 1;
    A.gles = LoadPackagedLibrary(L"libGLESv2.dll", 0);
    A.egl = LoadPackagedLibrary(L"libEGL.dll", 0);
    if (!A.egl || !A.gles) {
        say("[egl] ANGLE is not in the package (libEGL.dll %s, libGLESv2.dll %s): no EGL",
            A.egl ? "found" : "missing", A.gles ? "found" : "missing");
        return 0;
    }
    *(void **)&A.GetProcAddress = (void *)GetProcAddress(A.egl, "eglGetProcAddress");
    EGL_SYM(GetDisplay, "eglGetDisplay");
    EGL_SYM(GetPlatformDisplayEXT, "eglGetPlatformDisplayEXT");
    EGL_SYM(Initialize, "eglInitialize");
    EGL_SYM(Terminate, "eglTerminate");
    EGL_SYM(ChooseConfig, "eglChooseConfig");
    EGL_SYM(GetConfigs, "eglGetConfigs");
    EGL_SYM(GetConfigAttrib, "eglGetConfigAttrib");
    EGL_SYM(CreateContext, "eglCreateContext");
    EGL_SYM(DestroyContext, "eglDestroyContext");
    EGL_SYM(MakeCurrent, "eglMakeCurrent");
    EGL_SYM(CreatePbufferSurface, "eglCreatePbufferSurface");
    EGL_SYM(CreatePbufferFromClientBuffer, "eglCreatePbufferFromClientBuffer");
    EGL_SYM(DestroySurface, "eglDestroySurface");
    EGL_SYM(QuerySurface, "eglQuerySurface");
    EGL_SYM(QueryContext, "eglQueryContext");
    EGL_SYM(SurfaceAttrib, "eglSurfaceAttrib");
    EGL_SYM(SwapInterval, "eglSwapInterval");
    EGL_SYM(BindTexImage, "eglBindTexImage");
    EGL_SYM(ReleaseTexImage, "eglReleaseTexImage");
    EGL_SYM(BindAPI, "eglBindAPI");
    EGL_SYM(QueryAPI, "eglQueryAPI");
    EGL_SYM(WaitClient, "eglWaitClient");
    EGL_SYM(WaitGL, "eglWaitGL");
    EGL_SYM(WaitNative, "eglWaitNative");
    EGL_SYM(ReleaseThread, "eglReleaseThread");
    EGL_SYM(GetError, "eglGetError");
    EGL_SYM(QueryString, "eglQueryString");
    EGL_SYM(GetCurrentContext, "eglGetCurrentContext");
    EGL_SYM(GetCurrentDisplay, "eglGetCurrentDisplay");
    EGL_SYM(GetCurrentSurface, "eglGetCurrentSurface");
    GL_SYM(Finish, "glFinish");
    GL_SYM(BindTexture, "glBindTexture");
    GL_SYM(TexParameteri, "glTexParameteri");
    GL_SYM(TexParameteriv, "glTexParameteriv");
    GL_SYM(TexParameterf, "glTexParameterf");
    GL_SYM(TexParameterfv, "glTexParameterfv");
    GL_SYM(GetTexParameteriv, "glGetTexParameteriv");
    GL_SYM(GetTexParameterfv, "glGetTexParameterfv");
    GL_SYM(GetIntegerv, "glGetIntegerv");
    GL_SYM(ShaderSource, "glShaderSource");
    GL_SYM(GetString, "glGetString");
    GL_SYM(ClearColor, "glClearColor");
    GL_SYM(BlendColor, "glBlendColor");
    GL_SYM(ClearDepthf, "glClearDepthf");
    GL_SYM(DepthRangef, "glDepthRangef");
    GL_SYM(LineWidth, "glLineWidth");
    GL_SYM(PolygonOffset, "glPolygonOffset");
    GL_SYM(SampleCoverage, "glSampleCoverage");
    GL_SYM(Uniform1f, "glUniform1f");
    GL_SYM(Uniform2f, "glUniform2f");
    GL_SYM(Uniform3f, "glUniform3f");
    GL_SYM(Uniform4f, "glUniform4f");
    GL_SYM(VertexAttrib1f, "glVertexAttrib1f");
    GL_SYM(VertexAttrib2f, "glVertexAttrib2f");
    GL_SYM(VertexAttrib3f, "glVertexAttrib3f");
    GL_SYM(VertexAttrib4f, "glVertexAttrib4f");
    if (!A.Initialize || !A.ChooseConfig || !A.CreateContext || !A.MakeCurrent ||
        !A.CreatePbufferFromClientBuffer || !A.BindTexImage || !A.ReleaseTexImage ||
        !A.Finish || !A.BindTexture || !A.ShaderSource || !(A.GetDisplay || A.GetPlatformDisplayEXT)) {
        say("[egl] ANGLE lacks what this needs (share-handle pbuffers, eglBindTexImage): no EGL");
        return 0;
    }
    A.ok = 1;
    say("[egl] ANGLE loaded (untested path)");
    return 1;
}

int borg_egl_wanted(void) { return phx_setting_egl() != 0; }

/* EGL is offered to the guest (the setting is on and ANGLE loaded). */
int borg_egl_active(void)
{
    static int s_active = -1;
    if (s_active < 0) s_active = borg_egl_wanted() && angle_load();
    return s_active;
}

/* ---- floats from the guest: soft-float, so they come as their bits ---- */

static float F(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static void w_ClearColor(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { A.ClearColor(F(r), F(g), F(b), F(a)); }
static void w_BlendColor(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { if (A.BlendColor) A.BlendColor(F(r), F(g), F(b), F(a)); }
static void w_ClearDepthf(uint32_t d) { if (A.ClearDepthf) A.ClearDepthf(F(d)); }
static void w_DepthRangef(uint32_t n, uint32_t f) { if (A.DepthRangef) A.DepthRangef(F(n), F(f)); }
static void w_LineWidth(uint32_t w) { if (A.LineWidth) A.LineWidth(F(w)); }
static void w_PolygonOffset(uint32_t f, uint32_t u) { if (A.PolygonOffset) A.PolygonOffset(F(f), F(u)); }
static void w_SampleCoverage(uint32_t v, GLboolean inv) { if (A.SampleCoverage) A.SampleCoverage(F(v), inv); }
static void w_Uniform1f(GLint l, uint32_t a) { A.Uniform1f(l, F(a)); }
static void w_Uniform2f(GLint l, uint32_t a, uint32_t b) { A.Uniform2f(l, F(a), F(b)); }
static void w_Uniform3f(GLint l, uint32_t a, uint32_t b, uint32_t c) { A.Uniform3f(l, F(a), F(b), F(c)); }
static void w_Uniform4f(GLint l, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { A.Uniform4f(l, F(a), F(b), F(c), F(d)); }
static void w_VertexAttrib1f(GLuint i, uint32_t a) { A.VertexAttrib1f(i, F(a)); }
static void w_VertexAttrib2f(GLuint i, uint32_t a, uint32_t b) { A.VertexAttrib2f(i, F(a), F(b)); }
static void w_VertexAttrib3f(GLuint i, uint32_t a, uint32_t b, uint32_t c) { A.VertexAttrib3f(i, F(a), F(b), F(c)); }
static void w_VertexAttrib4f(GLuint i, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { A.VertexAttrib4f(i, F(a), F(b), F(c), F(d)); }

/* ---- external textures are 2D ones ---- */

static GLenum tex_target(GLenum t) { return t == GL_TEXTURE_EXTERNAL_OES ? GL_TEXTURE_2D : t; }

static void w_BindTexture(GLenum t, GLuint tex) { A.BindTexture(tex_target(t), tex); }
static void w_TexParameteri(GLenum t, GLenum p, GLint v) { A.TexParameteri(tex_target(t), p, v); }
static void w_TexParameteriv(GLenum t, GLenum p, const GLint *v) { A.TexParameteriv(tex_target(t), p, v); }
static void w_TexParameterf(GLenum t, GLenum p, uint32_t v) { A.TexParameterf(tex_target(t), p, F(v)); }
static void w_TexParameterfv(GLenum t, GLenum p, const GLfloat *v) { A.TexParameterfv(tex_target(t), p, v); }
static void w_GetTexParameteriv(GLenum t, GLenum p, GLint *v) { A.GetTexParameteriv(tex_target(t), p, v); }
static void w_GetTexParameterfv(GLenum t, GLenum p, GLfloat *v) { A.GetTexParameterfv(tex_target(t), p, v); }
static void w_GetIntegerv(GLenum p, GLint *v)
{
    A.GetIntegerv(p == GL_TEXTURE_BINDING_EXTERNAL_OES ? GL_TEXTURE_BINDING_2D : p, v);
}

/* the engine asks for OES_EGL_image_external: it is here, as above */
static const GLubyte *w_GetString(GLenum name)
{
    static char *s_ext;
    const GLubyte *s = A.GetString(name);
    if (name != GL_EXTENSIONS || !s) return s;
    if (!s_ext) {
        size_t n = strlen((const char *)s);
        char *e = (char *)malloc(n + 64);
        if (!e) return s;
        memcpy(e, s, n);
        strcpy(e + n, " GL_OES_EGL_image GL_OES_EGL_image_external");
        s_ext = e;
    }
    return (const GLubyte *)s_ext;
}

/* Shader sources say sampler2D, without the extension. */
static void w_ShaderSource(GLuint sh, GLsizei count, const GLchar *const *src, const GLint *len)
{
    char **out;
    GLsizei i;
    if (count <= 0 || !src) { A.ShaderSource(sh, count, src, len); return; }
    out = (char **)calloc((size_t)count, sizeof(char *));
    if (!out) { A.ShaderSource(sh, count, src, len); return; }
    for (i = 0; i < count; i++) {
        size_t n = (len && len[i] >= 0) ? (size_t)len[i] : (src[i] ? strlen(src[i]) : 0);
        char *t = (char *)malloc(n + 1), *p;
        if (!t) continue;
        memcpy(t, src[i] ? src[i] : "", n);
        t[n] = 0;
        /* "#extension GL_OES_EGL_image_external(_essl3) : require" lines go */
        while ((p = strstr(t, "#extension GL_OES_EGL_image_external")) != NULL) {
            char *eol = strchr(p, '\n');
            if (eol) memmove(p, eol, strlen(eol) + 1);
            else *p = 0;
        }
        /* "samplerExternalOES" (18) becomes "sampler2D" (9) */
        while ((p = strstr(t, "samplerExternalOES")) != NULL) {
            memcpy(p, "sampler2D", 9);
            memmove(p + 9, p + 18, strlen(p + 18) + 1);
        }
        out[i] = t;
    }
    A.ShaderSource(sh, count, (const GLchar *const *)out, NULL);
    for (i = 0; i < count; i++) free(out[i]);
    free(out);
}

/* ---- EGL ---- */

static EGLDisplay e_GetDisplay(void *native)
{
    (void)native;
    if (!s_dpy) {
        if (A.GetPlatformDisplayEXT) {
            const EGLint attrs[] = {
                EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
                EGL_PLATFORM_ANGLE_MAX_VERSION_MAJOR_ANGLE, 9,
                EGL_PLATFORM_ANGLE_MAX_VERSION_MINOR_ANGLE, 3,
                EGL_NONE };
            s_dpy = A.GetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE, NULL, attrs);
        }
        if (!s_dpy && A.GetDisplay) s_dpy = A.GetDisplay(NULL);
        say("[egl] display %p", s_dpy);
    }
    return s_dpy;
}

static EGLDisplay e_GetPlatformDisplay(EGLenum platform, void *native, const intptr_t *attrs)
{
    (void)platform; (void)attrs;
    return e_GetDisplay(native);
}

static EGLBoolean e_Initialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    EGLBoolean ok = A.Initialize(d, major, minor);
    if (ok && !s_tex_config) {
        const EGLint want[] = {
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_BIND_TO_TEXTURE_RGBA, EGL_TRUE,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
        EGLint n = 0;
        if (!A.ChooseConfig(d, want, &s_tex_config, 1, &n) || n < 1) {
            s_tex_config = NULL;
            say("[egl] no config to bind pbuffers to textures with: images will not show");
        }
    }
    /* EGL 1.4 is what the engine needs; ANGLE says so too */
    return ok;
}

/* The engine's attributes, with what ANGLE does not know taken out: no
   GLES 3 (feature level 9_3), nothing Android, and pbuffers (windows are
   pbuffers here). */
static void config_attrs(const EGLint *in, EGLint *out, int cap)
{
    int n = 0, i, have_surface = 0;
    for (i = 0; in && in[i] != EGL_NONE && n + 4 < cap; i += 2) {
        EGLint k = in[i], v = in[i + 1];
        if (k == EGL_RECORDABLE_ANDROID || k == EGL_FRAMEBUFFER_TARGET_ANDROID) continue;
        if (k == EGL_RENDERABLE_TYPE) v = EGL_OPENGL_ES2_BIT;
        if (k == EGL_SURFACE_TYPE) { v = (v & ~EGL_WINDOW_BIT) | EGL_PBUFFER_BIT; have_surface = 1; }
        out[n++] = k;
        out[n++] = v;
    }
    if (!have_surface) { out[n++] = EGL_SURFACE_TYPE; out[n++] = EGL_PBUFFER_BIT; }
    out[n] = EGL_NONE;
}

static EGLBoolean e_ChooseConfig(EGLDisplay d, const EGLint *attrs, EGLConfig *configs, EGLint size, EGLint *n)
{
    EGLint a[64];
    config_attrs(attrs, a, 64);
    return A.ChooseConfig(d, a, configs, size, n);
}

static EGLBoolean e_GetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v)
{
    if (attr == EGL_NATIVE_VISUAL_ID) { if (v) *v = 1; return EGL_TRUE; }   /* RGBA_8888 */
    if (attr == EGL_RECORDABLE_ANDROID || attr == EGL_FRAMEBUFFER_TARGET_ANDROID) { if (v) *v = 0; return EGL_TRUE; }
    if (attr == EGL_SURFACE_TYPE) {
        EGLBoolean ok = A.GetConfigAttrib(d, c, attr, v);
        if (ok && v && (*v & EGL_PBUFFER_BIT)) *v |= EGL_WINDOW_BIT;   /* windows are pbuffers */
        return ok;
    }
    return A.GetConfigAttrib(d, c, attr, v);
}

static EGLContext e_CreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attrs)
{
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    (void)attrs;      /* GLES 2 whatever is asked: feature level 9_3 has no 3 */
    return A.CreateContext(d, c, share, es2);
}

/* ---- window surfaces: pbuffers over a texture the tile is shown from ---- */

#define MAX_WINS 8
typedef struct {
    EGLSurface surface;       /* ANGLE's pbuffer; NULL: free */
    void *window;             /* the tile's window, held */
    WpVideoView *view;
    WpShared *tex;
    long swaps;
} EglWin;
static EglWin s_wins[MAX_WINS];
static SRWLOCK s_wins_lock = SRWLOCK_INIT;

static EGLSurface e_CreateWindowSurface(EGLDisplay d, EGLConfig c, void *window, const EGLint *attrs)
{
    WpVideoView *view = NULL;
    int w = 0, h = 0, i;
    void *share = NULL;
    WpShared *tex;
    EGLSurface s;
    (void)attrs;
    if (borg_video_window_hold(window, &view, &w, &h) != 0) {
        say("[egl] a window surface on a window that is not a tile's: refused");
        return NULL;
    }
    tex = wp_video_shared_new(w, h, &share);
    if (!tex) { borg_video_window_release(window); return NULL; }
    {
        const EGLint pa[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
        s = A.CreatePbufferFromClientBuffer(d, EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE, share, c, pa);
    }
    if (!s) {
        say("[egl] ANGLE would not draw into a %dx%d shared texture (error %#x)", w, h,
            A.GetError ? A.GetError() : 0);
        wp_video_shared_free(tex);
        borg_video_window_release(window);
        return NULL;
    }
    AcquireSRWLockExclusive(&s_wins_lock);
    for (i = 0; i < MAX_WINS; i++) {
        if (s_wins[i].surface) continue;
        s_wins[i].surface = s;
        s_wins[i].window = window;
        s_wins[i].view = view;
        s_wins[i].tex = tex;
        s_wins[i].swaps = 0;
        break;
    }
    ReleaseSRWLockExclusive(&s_wins_lock);
    if (i == MAX_WINS) {
        A.DestroySurface(d, s);
        wp_video_shared_free(tex);
        borg_video_window_release(window);
        return NULL;
    }
    say("[egl] window surface %dx%d over a tile", w, h);
    return s;
}

static EGLSurface e_CreatePlatformWindowSurface(EGLDisplay d, EGLConfig c, void *window, const intptr_t *attrs)
{
    (void)attrs;
    return e_CreateWindowSurface(d, c, window, NULL);
}

static EGLBoolean e_DestroySurface(EGLDisplay d, EGLSurface s)
{
    EglWin gone;
    int i, found = 0;
    AcquireSRWLockExclusive(&s_wins_lock);
    for (i = 0; i < MAX_WINS; i++) {
        if (s_wins[i].surface != s) continue;
        gone = s_wins[i];
        memset(&s_wins[i], 0, sizeof(s_wins[i]));
        found = 1;
        break;
    }
    ReleaseSRWLockExclusive(&s_wins_lock);
    {
        EGLBoolean ok = A.DestroySurface(d, s);
        if (found) {
            wp_video_shared_free(gone.tex);
            borg_video_window_release(gone.window);
        }
        return ok;
    }
}

static EGLBoolean e_SwapBuffers(EGLDisplay d, EGLSurface s)
{
    WpVideoView *view = NULL;
    WpShared *tex = NULL;
    int i;
    (void)d;
    AcquireSRWLockShared(&s_wins_lock);
    for (i = 0; i < MAX_WINS; i++)
        if (s_wins[i].surface == s) { view = s_wins[i].view; tex = s_wins[i].tex; s_wins[i].swaps++; break; }
    ReleaseSRWLockShared(&s_wins_lock);
    if (!tex) return EGL_TRUE;      /* a pbuffer of the engine's own: nothing to show */
    A.Finish();                     /* drawn, before the decoder's device reads it */
    wp_video_view_present_shared(view, tex);
    return EGL_TRUE;
}

/* ---- images: Android hardware buffers, as share-handle pbuffers ---- */

#define IMG_MAGIC 0x45496d67u
typedef struct {
    uint32_t magic;
    EGLSurface pbuffer;
    WpShared *tex;
    int bound;
} EglImage;

static EGLClientBuffer e_GetNativeClientBufferANDROID(const void *ahb) { return (EGLClientBuffer)ahb; }

static EGLImage e_CreateImageKHR(EGLDisplay d, EGLContext ctx, EGLenum target, EGLClientBuffer buffer, const EGLint *attrs)
{
    WpVideoFrame f;
    int w = 0, h = 0;
    void *share = NULL;
    EglImage *img;
    (void)ctx; (void)attrs;
    if (target != EGL_NATIVE_BUFFER_ANDROID || borg_ahb_frame(buffer, &f, &w, &h) != 0 || !s_tex_config) {
        static int told;
        if (!told++) say("[egl] eglCreateImageKHR(target %#x): not an image this can make", target);
        return NULL;
    }
    img = (EglImage *)calloc(1, sizeof(EglImage));
    if (!img) return NULL;
    img->tex = wp_video_shared_new(w, h, &share);
    if (!img->tex || wp_video_frame_to_shared(&f, img->tex) != 0) {
        wp_video_shared_free(img->tex);
        free(img);
        return NULL;
    }
    {
        const EGLint pa[] = { EGL_WIDTH, w, EGL_HEIGHT, h,
                              EGL_TEXTURE_FORMAT, EGL_TEXTURE_RGBA, EGL_TEXTURE_TARGET, EGL_TEXTURE_2D, EGL_NONE };
        img->pbuffer = A.CreatePbufferFromClientBuffer(d, EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE, share, s_tex_config, pa);
    }
    if (!img->pbuffer) {
        static int told;
        if (!told++) say("[egl] ANGLE would not take a frame's shared texture (error %#x)", A.GetError ? A.GetError() : 0);
        wp_video_shared_free(img->tex);
        free(img);
        return NULL;
    }
    img->magic = IMG_MAGIC;
    return img;
}

static EGLImage e_CreateImage(EGLDisplay d, EGLContext ctx, EGLenum target, EGLClientBuffer buffer, const intptr_t *attrs)
{
    (void)attrs;
    return e_CreateImageKHR(d, ctx, target, buffer, NULL);
}

static EGLBoolean e_DestroyImageKHR(EGLDisplay d, EGLImage p)
{
    EglImage *img = (EglImage *)p;
    if (!img || img->magic != IMG_MAGIC) return EGL_FALSE;
    img->magic = 0;
    if (img->bound) A.ReleaseTexImage(d, img->pbuffer, EGL_BACK_BUFFER);
    A.DestroySurface(d, img->pbuffer);
    wp_video_shared_free(img->tex);
    free(img);
    return EGL_TRUE;
}

/* The image becomes what the bound texture (2D, for external) shows. */
static void w_EGLImageTargetTexture2DOES(GLenum target, void *p)
{
    EglImage *img = (EglImage *)p;
    (void)target;
    if (!img || img->magic != IMG_MAGIC || !s_dpy) return;
    if (img->bound) A.ReleaseTexImage(s_dpy, img->pbuffer, EGL_BACK_BUFFER);
    img->bound = A.BindTexImage(s_dpy, img->pbuffer, EGL_BACK_BUFFER) != 0;
}

/* ---- fences: everything is finished at once ---- */

static int s_fence;
static EGLSync e_CreateSync(EGLDisplay d, EGLenum type, const void *attrs)
{
    (void)d; (void)type; (void)attrs;
    if (A.Finish) A.Finish();
    return &s_fence;
}
static EGLBoolean e_DestroySync(EGLDisplay d, EGLSync s) { (void)d; (void)s; return EGL_TRUE; }
static EGLint e_ClientWaitSync(EGLDisplay d, EGLSync s, EGLint flags, uint64_t timeout)
{
    (void)d; (void)s; (void)flags; (void)timeout;
    return EGL_CONDITION_SATISFIED;
}
static EGLBoolean e_WaitSync(EGLDisplay d, EGLSync s, EGLint flags) { (void)d; (void)s; (void)flags; return EGL_TRUE; }
static EGLBoolean e_GetSyncAttrib(EGLDisplay d, EGLSync s, EGLint attr, EGLint *v)
{
    (void)d; (void)s;
    if (!v) return EGL_FALSE;
    *v = attr == EGL_SYNC_STATUS ? EGL_SIGNALED : attr == EGL_SYNC_TYPE ? EGL_SYNC_FENCE : 0;
    return EGL_TRUE;
}
static EGLint e_DupNativeFenceFDANDROID(EGLDisplay d, EGLSync s) { (void)d; (void)s; return -1; }
static EGLBoolean e_PresentationTimeANDROID(EGLDisplay d, EGLSurface s, int64_t t) { (void)d; (void)s; (void)t; return EGL_TRUE; }

static const char *e_QueryString(EGLDisplay d, EGLint name)
{
    static char *s_ext;
    const char *s = A.QueryString(d, name);
    if (name != EGL_EXTENSIONS || !s) return s;
    if (!s_ext) {
        size_t n = strlen(s);
        char *e = (char *)malloc(n + 200);
        if (!e) return s;
        memcpy(e, s, n);
        strcpy(e + n, " EGL_KHR_image_base EGL_KHR_image EGL_ANDROID_image_native_buffer"
                      " EGL_ANDROID_get_native_client_buffer EGL_KHR_fence_sync EGL_ANDROID_presentation_time");
        s_ext = e;
    }
    return s_ext;
}

static EGLBoolean e_CopyBuffers(EGLDisplay d, EGLSurface s, void *pixmap) { (void)d; (void)s; (void)pixmap; return EGL_FALSE; }
static EGLSurface e_CreatePixmapSurface(EGLDisplay d, EGLConfig c, void *pixmap, const void *attrs)
{
    (void)d; (void)c; (void)pixmap; (void)attrs;
    return NULL;
}

/* ---- GLES 2 entry points with no float arguments: ANGLE's own ---- */

static const char *const k_plain_gl[] = {
    "glActiveTexture", "glAttachShader", "glBindAttribLocation", "glBindBuffer", "glBindFramebuffer",
    "glBindRenderbuffer", "glBlendEquation", "glBlendEquationSeparate", "glBlendFunc",
    "glBlendFuncSeparate", "glBufferData", "glBufferSubData", "glCheckFramebufferStatus", "glClear",
    "glClearStencil", "glColorMask", "glCompileShader", "glCompressedTexImage2D",
    "glCompressedTexSubImage2D", "glCopyTexImage2D", "glCopyTexSubImage2D", "glCreateProgram",
    "glCreateShader", "glCullFace", "glDeleteBuffers", "glDeleteFramebuffers", "glDeleteProgram",
    "glDeleteRenderbuffers", "glDeleteShader", "glDeleteTextures", "glDepthFunc", "glDepthMask",
    "glDetachShader", "glDisable", "glDisableVertexAttribArray", "glDrawArrays", "glDrawElements",
    "glEnable", "glEnableVertexAttribArray", "glFinish", "glFlush", "glFramebufferRenderbuffer",
    "glFramebufferTexture2D", "glFrontFace", "glGenBuffers", "glGenerateMipmap", "glGenFramebuffers",
    "glGenRenderbuffers", "glGenTextures", "glGetActiveAttrib", "glGetActiveUniform",
    "glGetAttachedShaders", "glGetAttribLocation", "glGetBooleanv", "glGetBufferParameteriv",
    "glGetError", "glGetFloatv", "glGetFramebufferAttachmentParameteriv", "glGetProgramiv",
    "glGetProgramInfoLog", "glGetRenderbufferParameteriv", "glGetShaderiv", "glGetShaderInfoLog",
    "glGetShaderPrecisionFormat", "glGetShaderSource", "glGetUniformfv", "glGetUniformiv",
    "glGetUniformLocation", "glGetVertexAttribfv", "glGetVertexAttribiv", "glGetVertexAttribPointerv",
    "glHint", "glIsBuffer", "glIsEnabled", "glIsFramebuffer", "glIsProgram", "glIsRenderbuffer",
    "glIsShader", "glIsTexture", "glLinkProgram", "glPixelStorei", "glReadPixels",
    "glReleaseShaderCompiler", "glRenderbufferStorage", "glScissor", "glShaderBinary", "glStencilFunc",
    "glStencilFuncSeparate", "glStencilMask", "glStencilMaskSeparate", "glStencilOp",
    "glStencilOpSeparate", "glTexImage2D", "glTexSubImage2D", "glUniform1fv", "glUniform1i",
    "glUniform1iv", "glUniform2fv", "glUniform2i", "glUniform2iv", "glUniform3fv", "glUniform3i",
    "glUniform3iv", "glUniform4fv", "glUniform4i", "glUniform4iv", "glUniformMatrix2fv",
    "glUniformMatrix3fv", "glUniformMatrix4fv", "glUseProgram", "glValidateProgram",
    "glVertexAttrib1fv", "glVertexAttrib2fv", "glVertexAttrib3fv", "glVertexAttrib4fv",
    "glVertexAttribPointer", "glViewport",
    "glBindVertexArrayOES", "glDeleteVertexArraysOES", "glGenVertexArraysOES", "glIsVertexArrayOES",
    NULL
};

typedef struct { const char *name; void *fn; } Entry;

static const Entry k_wrapped[] = {
    /* EGL, for eglGetProcAddress as well as dlsym */
    { "eglGetDisplay", (void *)e_GetDisplay },
    { "eglGetPlatformDisplay", (void *)e_GetPlatformDisplay },
    { "eglGetPlatformDisplayEXT", (void *)e_GetPlatformDisplay },
    { "eglInitialize", (void *)e_Initialize },
    { "eglChooseConfig", (void *)e_ChooseConfig },
    { "eglGetConfigAttrib", (void *)e_GetConfigAttrib },
    { "eglCreateContext", (void *)e_CreateContext },
    { "eglCreateWindowSurface", (void *)e_CreateWindowSurface },
    { "eglCreatePlatformWindowSurface", (void *)e_CreatePlatformWindowSurface },
    { "eglCreatePlatformWindowSurfaceEXT", (void *)e_CreatePlatformWindowSurface },
    { "eglCreatePixmapSurface", (void *)e_CreatePixmapSurface },
    { "eglCreatePlatformPixmapSurface", (void *)e_CreatePixmapSurface },
    { "eglCopyBuffers", (void *)e_CopyBuffers },
    { "eglDestroySurface", (void *)e_DestroySurface },
    { "eglSwapBuffers", (void *)e_SwapBuffers },
    { "eglQueryString", (void *)e_QueryString },
    { "eglGetNativeClientBufferANDROID", (void *)e_GetNativeClientBufferANDROID },
    { "eglCreateImageKHR", (void *)e_CreateImageKHR },
    { "eglCreateImage", (void *)e_CreateImage },
    { "eglDestroyImageKHR", (void *)e_DestroyImageKHR },
    { "eglDestroyImage", (void *)e_DestroyImageKHR },
    { "eglCreateSyncKHR", (void *)e_CreateSync },
    { "eglCreateSync", (void *)e_CreateSync },
    { "eglDestroySyncKHR", (void *)e_DestroySync },
    { "eglDestroySync", (void *)e_DestroySync },
    { "eglClientWaitSyncKHR", (void *)e_ClientWaitSync },
    { "eglClientWaitSync", (void *)e_ClientWaitSync },
    { "eglWaitSyncKHR", (void *)e_WaitSync },
    { "eglWaitSync", (void *)e_WaitSync },
    { "eglGetSyncAttribKHR", (void *)e_GetSyncAttrib },
    { "eglGetSyncAttrib", (void *)e_GetSyncAttrib },
    { "eglDupNativeFenceFDANDROID", (void *)e_DupNativeFenceFDANDROID },
    { "eglPresentationTimeANDROID", (void *)e_PresentationTimeANDROID },
    /* GL */
    { "glEGLImageTargetTexture2DOES", (void *)w_EGLImageTargetTexture2DOES },
    { "glBindTexture", (void *)w_BindTexture },
    { "glTexParameteri", (void *)w_TexParameteri },
    { "glTexParameteriv", (void *)w_TexParameteriv },
    { "glTexParameterf", (void *)w_TexParameterf },
    { "glTexParameterfv", (void *)w_TexParameterfv },
    { "glGetTexParameteriv", (void *)w_GetTexParameteriv },
    { "glGetTexParameterfv", (void *)w_GetTexParameterfv },
    { "glGetIntegerv", (void *)w_GetIntegerv },
    { "glGetString", (void *)w_GetString },
    { "glShaderSource", (void *)w_ShaderSource },
    { "glClearColor", (void *)w_ClearColor },
    { "glBlendColor", (void *)w_BlendColor },
    { "glClearDepthf", (void *)w_ClearDepthf },
    { "glDepthRangef", (void *)w_DepthRangef },
    { "glLineWidth", (void *)w_LineWidth },
    { "glPolygonOffset", (void *)w_PolygonOffset },
    { "glSampleCoverage", (void *)w_SampleCoverage },
    { "glUniform1f", (void *)w_Uniform1f },
    { "glUniform2f", (void *)w_Uniform2f },
    { "glUniform3f", (void *)w_Uniform3f },
    { "glUniform4f", (void *)w_Uniform4f },
    { "glVertexAttrib1f", (void *)w_VertexAttrib1f },
    { "glVertexAttrib2f", (void *)w_VertexAttrib2f },
    { "glVertexAttrib3f", (void *)w_VertexAttrib3f },
    { "glVertexAttrib4f", (void *)w_VertexAttrib4f },
    { NULL, NULL }
};

/* EGL entry points with no float arguments and nothing to change */
static const char *const k_plain_egl[] = {
    "eglTerminate", "eglGetConfigs", "eglDestroyContext", "eglMakeCurrent", "eglCreatePbufferSurface",
    "eglCreatePbufferFromClientBuffer", "eglQuerySurface", "eglQueryContext", "eglSurfaceAttrib",
    "eglSwapInterval", "eglBindTexImage", "eglReleaseTexImage", "eglBindAPI", "eglQueryAPI",
    "eglWaitClient", "eglWaitGL", "eglWaitNative", "eglReleaseThread", "eglGetError",
    "eglGetCurrentContext", "eglGetCurrentDisplay", "eglGetCurrentSurface",
    NULL
};

static void *e_GetProcAddress(const char *name)
{
    int i;
    if (!name) return NULL;
    for (i = 0; k_wrapped[i].name; i++)
        if (!strcmp(k_wrapped[i].name, name)) return k_wrapped[i].fn;
    for (i = 0; k_plain_gl[i]; i++)
        if (!strcmp(k_plain_gl[i], name)) {
            void *p = (void *)GetProcAddress(A.gles, name);
            if (!p && A.GetProcAddress) p = A.GetProcAddress(name);
            return p;
        }
    for (i = 0; k_plain_egl[i]; i++)
        if (!strcmp(k_plain_egl[i], name)) return (void *)GetProcAddress(A.egl, name);
    /* anything else may take a float: not offered */
    return NULL;
}

/* With the setting on and ANGLE in the package, libEGL.so is borg's. */
void borg_egl_register(void)
{
    int i;
    if (!borg_egl_active()) return;
#define REG(name, fn) elf_register_symbol(name, (void *)(fn))
    REG("eglGetProcAddress", e_GetProcAddress);
    for (i = 0; k_wrapped[i].name; i++)
        if (!strncmp(k_wrapped[i].name, "egl", 3)) REG(k_wrapped[i].name, k_wrapped[i].fn);
    for (i = 0; k_plain_egl[i]; i++) {
        void *p = (void *)GetProcAddress(A.egl, k_plain_egl[i]);
        if (p) REG(k_plain_egl[i], p);
    }
#undef REG
    say("[egl] libEGL.so is ANGLE's, through borg (untested)");
}
