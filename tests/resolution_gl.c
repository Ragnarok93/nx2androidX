// Use real EGL and GLES on the host with the Android HLE wrapper ABI removed.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "gl_types.inc"
#define REAL(ret,name,...) extern ret name(__VA_ARGS__); ret (*r_##name)(__VA_ARGS__)=name
#define GLW(name,ret,...) static ret w_##name(__VA_ARGS__)
#define GLOG(...) do { printf(__VA_ARGS__); puts(""); } while (0)
extern EGLDisplay eglGetDisplay(void *);
extern EGLBoolean eglInitialize(EGLDisplay,EGLint *,EGLint *);
extern EGLBoolean eglChooseConfig(EGLDisplay,const EGLint *,EGLConfig *,EGLint,EGLint *);
extern EGLContext eglCreateContext(EGLDisplay,EGLConfig,EGLContext,const EGLint *);
extern EGLSurface eglCreatePbufferSurface(EGLDisplay,EGLConfig,const EGLint *);
extern EGLBoolean eglQuerySurface(EGLDisplay,EGLSurface,EGLint,EGLint *);
extern EGLBoolean eglMakeCurrent(EGLDisplay,EGLSurface,EGLSurface,EGLContext);
extern EGLBoolean eglDestroyContext(EGLDisplay,EGLContext);
extern EGLBoolean eglDestroySurface(EGLDisplay,EGLSurface);
extern EGLBoolean eglTerminate(EGLDisplay);
extern void glGetIntegerv(GLenum,GLint *);
extern void glGenFramebuffers(GLsizei,GLuint *);
extern void glClearColor(float,float,float,float);
extern void glClear(GLbitfield);
extern void glEnable(GLenum);
extern void glDisable(GLenum);
extern void glReadPixels(GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,void *);
extern GLenum glGetError(void);
static struct { EGLDisplay dpy; EGLConfig cfg; EGLSurface surf; int w,h; } G;
static int refuse;
static EGLSurface pbuffer(int w,int h) {
    EGLint a[]={0x3057,w,0x3056,h,EGL_NONE};
    return refuse?NULL:eglCreatePbufferSurface(G.dpy,G.cfg,a);
}
static int recover;
static int vk_quality_recovery_try(unsigned ms) { assert(ms==4000); return recover; }
#include "gl_resolution.inc"

static uint64_t frame;
static void tick(unsigned mode,unsigned fps,unsigned cpu,unsigned wait,unsigned finish) {
    unsigned config=nx_rs_live_pack((nx_rs_live_config){mode,75,100});
    window_rs.start_us=1000000;
    unsigned swap=1000000+cpu;
    window_scale(config,fps,++frame,swap,swap+wait,swap+wait+finish);
}
static void adaptive_window(void) {
    for (unsigned fps=30;fps<=60;fps=fps==30?40:fps+20) {
        unsigned budget=nx_rs_budget(fps);
        tick(NX_RS_ADAPTIVE,fps,0,0,0);
        assert(window_rs.percent==100);
        for (unsigned i=0;i<100;i++) {
            tick(NX_RS_ADAPTIVE,fps,budget+2000,0,500);  // CPU limited
            tick(NX_RS_ADAPTIVE,fps,4000,30000,1000);  // slot wait
            tick(NX_RS_ADAPTIVE,fps,4000,0,700000);    // long pause
        }
        assert(window_rs.percent==100);
        for (int i=0;i<72;i++) tick(NX_RS_ADAPTIVE,fps,4000,100,budget);
        assert(window_rs.percent==75);
        EGLint w,h;
        assert(eglQuerySurface(G.dpy,G.surf,0x3057,&w));
        assert(eglQuerySurface(G.dpy,G.surf,0x3056,&h));
        assert(w==240 && h==135 && w*h*16==G.w*G.h*9);
        recover=0;
        for (int i=0;i<60;i++) tick(NX_RS_ADAPTIVE,fps,2000,0,3000);
        assert(window_rs.percent==75);
        recover=1;
        for (int i=0;i<300;i++) tick(NX_RS_ADAPTIVE,fps,2000,0,3000);
        assert(window_rs.percent==100);
        tick(NX_RS_OFF,fps,0,0,0);
    }
    // The same 22 ms source overloads 60 FPS but can sustain 40 and 30.
    for (int i=0;i<16;i++) tick(NX_RS_ADAPTIVE,60,4000,0,18000);
    assert(window_rs.percent==95);
    for (int i=0;i<40;i++) tick(NX_RS_ADAPTIVE,40,4000,0,18000);
    assert(window_rs.percent==95);  // target changes preserve quality until new evidence
    for (int i=0;i<40;i++) tick(NX_RS_ADAPTIVE,30,4000,0,18000);
    assert(window_rs.percent==95);
    for (int i=0;i<21;i++) tick(NX_RS_ADAPTIVE,30,4000,0,18000);
    assert(window_rs.percent==100);
    tick(NX_RS_OFF,30,0,0,0);
}
int main(void) {
    G.dpy=eglGetDisplay(NULL);
    if (!G.dpy || !eglInitialize(G.dpy,NULL,NULL)) return 77;
    EGLint attrs[]={0x3033,1,0x3040,0x40,0x3024,8,0x3023,8,0x3022,8,0x3021,8,EGL_NONE};
    EGLint n=0;
    assert(eglChooseConfig(G.dpy,attrs,&G.cfg,1,&n) && n);
    EGLint ca[]={0x3098,3,EGL_NONE};
    EGLContext ctx=eglCreateContext(G.dpy,G.cfg,NULL,ca);
    G.w=320;G.h=180;G.surf=pbuffer(G.w,G.h);
    assert(ctx && G.surf && eglMakeCurrent(G.dpy,G.surf,G.surf,ctx));
    window_init();
    EGLSurface token=guest_surface(G.surf);
    assert(dm_gl_rs_percent()==100);
    for (unsigned pct=75;pct<=200;pct+=5) {
        window_resize(pct);
        assert(window_rs.percent==pct && guest_surface(G.surf)==token && device_surface(token)==G.surf);
        EGLint w,h;
        assert(eglQuerySurface(G.dpy,G.surf,0x3057,&w) && w==G.w*(int)pct/100);
        assert(eglQuerySurface(G.dpy,G.surf,0x3056,&h) && h==G.h*(int)pct/100);
        GLint box[4];
        glGetIntegerv(RS_VIEWPORT,box);assert(box[2]==w && box[3]==h);
        w_glGetIntegerv(RS_VIEWPORT,box);assert(box[2]==G.w && box[3]==G.h);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        w_glScissor(G.w/2,0,G.w/2,G.h);
        glClearColor(1,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
        unsigned char pixels[8];
        glReadPixels(w/2-1,h-1,2,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        assert(pixels[0]==0 && pixels[4]==255);
        // A game reads and copies in logical coordinates even when its
        // default framebuffer has a smaller/larger physical allocation.
        memset(pixels,0,sizeof pixels);
        w_glReadPixels(G.w/2-1,G.h-1,2,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        assert(pixels[0]==0 && pixels[4]==255);
        w_glCopyTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,0,0,16,16,0);
        w_glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,0,0,16,16);
        assert(!glGetError());
        GLuint fbo;
        glGenFramebuffers(1,&fbo);
        w_glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbo);
        GLint blit[]={0,0,G.w,G.h,0,0,G.w,G.h};
        window_blit(blit);
        assert(blit[2]==w && blit[3]==h && blit[6]==G.w && blit[7]==G.h);
        w_glViewport(0,0,80,40);
        glGetIntegerv(RS_VIEWPORT,box);assert(box[2]==80 && box[3]==40);
        w_glDeleteFramebuffers(1,&fbo);
        glGetIntegerv(RS_VIEWPORT,box);assert(box[2]==80*(int)pct/100);
        w_glViewport(0,0,G.w,G.h);
        assert(!glGetError());
    }
    refuse=1;
    EGLSurface old=G.surf;
    window_resize(80);
    assert(G.surf==old && window_rs.percent==200 && window_current(RS_DRAW));
    refuse=0;
    window_resize(100);
    assert(window_rs.percent==100 && !window_rs.owner);
    adaptive_window();
    assert(eglMakeCurrent(G.dpy,NULL,NULL,NULL));
    assert(eglDestroySurface(G.dpy,G.surf) && eglDestroyContext(G.dpy,ctx));
    assert(eglTerminate(G.dpy));
    puts(" GL window scaling PASS");
}
