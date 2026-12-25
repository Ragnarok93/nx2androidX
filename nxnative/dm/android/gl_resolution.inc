// One window, as in gl_android.c. Only its default framebuffer is virtualized.
// Game-owned textures, renderbuffers and other EGL surfaces retain their sizes.
#include "gfx_vk_resolution_live.h"
#include <limits.h>
enum { RS_DRAW=0x3059, RS_READ=0x305a, RS_VIEWPORT=0x0ba2, RS_SCISSOR=0x0c10 };
static struct {
    unsigned percent, failed;
    nx_rs_live_policy policy;
    uint64_t start_us;
    int w,h;
    EGLContext owner;
    GLint vp[4],sc[4];
} window_rs;
static unsigned gl_recorded;
unsigned dm_gl_rs_percent(void) { return __atomic_load_n(&gl_recorded,__ATOMIC_ACQUIRE); }
static void gl_window_record(unsigned percent) { __atomic_store_n(&gl_recorded,percent,__ATOMIC_RELEASE); }

// Use a stable guest handle while the physical pbuffer changes at swap.
static EGLSurface window_handle(void) { return (EGLSurface)&G.surf; }
static EGLSurface device_surface(EGLSurface s) { return s==window_handle()?G.surf:s; }
static EGLSurface guest_surface(EGLSurface s) { return s && s==G.surf?window_handle():s; }
static int window_current(EGLint which) {
    REAL(EGLSurface,eglGetCurrentSurface,EGLint);
    REAL(EGLContext,eglGetCurrentContext,void);
    return G.surf && r_eglGetCurrentSurface(which)==G.surf && r_eglGetCurrentContext()==window_rs.owner;
}
static int window_default(int read) {
    if (window_rs.percent==100 || !window_rs.owner || !window_current(read?RS_READ:RS_DRAW)) return 0;
    REAL(void,glGetIntegerv,GLenum,GLint *);
    GLint id=0;
    r_glGetIntegerv(read?GL_READ_FRAMEBUFFER_BINDING:GL_DRAW_FRAMEBUFFER_BINDING,&id);
    return !id;
}
static GLint window_edge(int64_t pos,int physical,int logical) {
    int64_t x=(pos*physical+(pos<0?-logical/2:logical/2))/logical;
    return x<INT_MIN?INT_MIN:x>INT_MAX?INT_MAX:(GLint)x;
}
static void window_box(int scissor,const GLint box[4],int scaled) {
    REAL(void,glViewport,GLint,GLint,GLsizei,GLsizei);
    REAL(void,glScissor,GLint,GLint,GLsizei,GLsizei);
    GLint x=box[0],y=box[1],w=box[2],h=box[3];
    if (scaled && w>=0 && h>=0) {
        GLint x1=window_edge((int64_t)x+w,window_rs.w,G.w);
        GLint y1=window_edge((int64_t)y+h,window_rs.h,G.h);
        x=window_edge(x,window_rs.w,G.w);
        y=window_edge(y,window_rs.h,G.h);
        w=(int64_t)x1-x>INT_MAX?INT_MAX:x1-x;
        h=(int64_t)y1-y>INT_MAX?INT_MAX:y1-y;
    }
    (scissor?r_glScissor:r_glViewport)(x,y,w,h);
}
static void window_boxes(int scaled) {
    window_box(0,window_rs.vp,scaled);
    window_box(1,window_rs.sc,scaled);
}
static void window_set_box(int scissor,GLint x,GLint y,GLsizei w,GLsizei h) {
    GLint box[]={x,y,w,h};
    if (window_rs.owner && window_current(RS_DRAW) && w>=0 && h>=0)
        memcpy(scissor?window_rs.sc:window_rs.vp,box,sizeof box);
    window_box(scissor,box,window_default(0));
}
GLW(glViewport,void,GLint x,GLint y,GLsizei w,GLsizei h) { window_set_box(0,x,y,w,h); }
GLW(glScissor,void,GLint x,GLint y,GLsizei w,GLsizei h) { window_set_box(1,x,y,w,h); }
GLW(glGetIntegerv,void,GLenum key,GLint *out) {
    REAL(void,glGetIntegerv,GLenum,GLint *);
    if ((key==RS_VIEWPORT || key==RS_SCISSOR) && window_default(0))
        memcpy(out,key==RS_VIEWPORT?window_rs.vp:window_rs.sc,sizeof window_rs.vp);
    else r_glGetIntegerv(key,out);
}
GLW(glBindFramebuffer,void,GLenum target,GLuint id) {
    REAL(void,glBindFramebuffer,GLenum,GLuint);
    int before=window_default(0);
    r_glBindFramebuffer(target,id);
    if (before!=window_default(0)) window_boxes(!before);
}
GLW(glDeleteFramebuffers,void,GLsizei count,const GLuint *ids) {
    REAL(void,glDeleteFramebuffers,GLsizei,const GLuint *);
    int before=window_default(0);
    r_glDeleteFramebuffers(count,ids);
    if (before!=window_default(0)) window_boxes(!before);
}
static void window_blit(GLint p[8]) {
    for (int i=0;i<8;i+=4) if (window_default(i==0)) {
        p[i]=window_edge(p[i],window_rs.w,G.w);
        p[i+1]=window_edge(p[i+1],window_rs.h,G.h);
        p[i+2]=window_edge(p[i+2],window_rs.w,G.w);
        p[i+3]=window_edge(p[i+3],window_rs.h,G.h);
    }
}
static void window_init(void) {
    memset(&window_rs,0,sizeof window_rs);
    window_rs.percent=100;
    window_rs.w=G.w; window_rs.h=G.h;
    gl_window_record(100);
}
// Called after glFinish and the snapshot into the native-size AHB. Never
// replace a current surface until the driver accepts the new allocation.
static void window_resize(unsigned percent) {
    if (!nx_rs_scale_step(percent)) return;
    if (percent==window_rs.percent) { window_rs.failed=0; return; }
    if (percent==window_rs.failed) return;
    REAL(EGLContext,eglGetCurrentContext,void);
    REAL(EGLBoolean,eglMakeCurrent,EGLDisplay,EGLSurface,EGLSurface,EGLContext);
    REAL(EGLBoolean,eglDestroySurface,EGLDisplay,EGLSurface);
    REAL(EGLint,eglGetError,void);
    REAL(void,glGetIntegerv,GLenum,GLint *);
    EGLContext ctx=r_eglGetCurrentContext();
    if (!ctx || (window_rs.owner && ctx!=window_rs.owner)) return;
    REAL(EGLSurface,eglGetCurrentSurface,EGLint);
    if (!G.surf || r_eglGetCurrentSurface(RS_DRAW)!=G.surf || r_eglGetCurrentSurface(RS_READ)!=G.surf) return;
    int64_t w=((int64_t)G.w*percent+50)/100,h=((int64_t)G.h*percent+50)/100;
    if (w<1 || h<1 || w>INT_MAX || h>INT_MAX) return;
    EGLSurface next=pbuffer((int)w,(int)h);
    if (!next || !r_eglMakeCurrent(G.dpy,next,next,ctx)) {
        EGLint error=r_eglGetError();
        if (next) r_eglDestroySurface(G.dpy,next);
        window_rs.failed=percent;
        GLOG("cannot resize GL window to %u%% (EGL %#x), retaining %u%%",percent,error,window_rs.percent);
        return;
    }
    if (!window_rs.owner) {
        r_glGetIntegerv(RS_VIEWPORT,window_rs.vp);
        r_glGetIntegerv(RS_SCISSOR,window_rs.sc);
    }
    r_eglDestroySurface(G.dpy,G.surf);
    G.surf=next;
    window_rs.w=(int)w; window_rs.h=(int)h;
    window_rs.percent=percent; window_rs.failed=0;
    window_rs.owner=percent==100?NULL:ctx;
    window_boxes(window_default(0));
    GLOG("GL window %dx%d -> %dx%d (%u%%)",G.w,G.h,window_rs.w,window_rs.h,percent);
}
// The existing glFinish is the only completion boundary on this path.
// Measure time from leaving the prior swap through completion, subtracting
// the wait for the Vulkan slot. This is an upper bound on GL work, not a
// timestamp query. Treat all guest time before swap as potential CPU work.
// No additional GL waits or timer queries that could conflict with the game.
static void window_scale(unsigned config,unsigned fps,uint64_t frame,
                         uint64_t swap_us,uint64_t ready_us,uint64_t done_us) {
    unsigned cpu=0,active=0,request=0;
    uint64_t start=window_rs.start_us;
    window_rs.start_us=0;
    if (start && start<swap_us && swap_us<=ready_us && ready_us<done_us &&
        done_us-start<=500000 && ready_us-swap_us<=1000) {
        cpu=(unsigned)(swap_us-start);
        active=cpu+(unsigned)(done_us-ready_us);
    }
    nx_rs_live_policy *policy=&window_rs.policy,next=*policy;
    int changed=nx_rs_live_update(&next,config,fps,frame,frame,active,cpu,&request);
    int adaptive=nx_rs_live_unpack(config).mode==NX_RS_ADAPTIVE;
    int automatic=adaptive && policy->initialized && policy->config==config && policy->fps==fps;
    if (changed && automatic && request>policy->adaptive.scale && !vk_quality_recovery_try(4000)) {
        next.adaptive.scale=policy->adaptive.scale;
        changed=0;
    }
    // Before the context is current a resize is deferred, so retry the
    // requested extent on later swaps. The driver rejection cache still
    // suppresses repeated allocation failures for the same size.
    if (!changed) {
        nx_rs_live_config cfg=nx_rs_live_unpack(config);
        request=adaptive ? next.adaptive.scale : cfg.mode==NX_RS_OFF ? 100 : cfg.max;
    }
    if (changed || request!=window_rs.percent) {
        window_resize(request);
        if (adaptive && window_rs.percent!=request &&
            window_rs.percent>=next.adaptive.min && window_rs.percent<=next.adaptive.max)
            next.adaptive.scale=window_rs.percent;
    }
    *policy=next;
}
// Default-framebuffer color reads use logical pixels, including pack-buffer
// transfers. Resolve only on demand. Leave the game's pack state untouched.
static GLuint window_read_begin(void) {
    if (!window_default(1)) return 0;
    REAL(void,glGetIntegerv,GLenum,GLint *);
    REAL(void,glGenFramebuffers,GLsizei,GLuint *);
    REAL(void,glBindFramebuffer,GLenum,GLuint);
    REAL(void,glDeleteFramebuffers,GLsizei,const GLuint *);
    REAL(void,glGenRenderbuffers,GLsizei,GLuint *);
    REAL(void,glBindRenderbuffer,GLenum,GLuint);
    REAL(void,glRenderbufferStorage,GLenum,GLenum,GLsizei,GLsizei);
    REAL(void,glFramebufferRenderbuffer,GLenum,GLenum,GLenum,GLuint);
    REAL(void,glDeleteRenderbuffers,GLsizei,const GLuint *);
    REAL(GLenum,glCheckFramebufferStatus,GLenum);
    REAL(GLboolean,glIsEnabled,GLenum);
    REAL(void,glDisable,GLenum);
    REAL(void,glEnable,GLenum);
    REAL(void,glBlitFramebuffer,GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLbitfield,GLenum);
    enum { RB=0x8d41, RB_BINDING=0x8ca7, COMPLETE=0x8cd5 };
    GLint draw=0,rb=0;
    GLuint tmp=0,storage=0;
    r_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
    r_glGetIntegerv(RB_BINDING,&rb);
    r_glGenFramebuffers(1,&tmp);
    r_glGenRenderbuffers(1,&storage);
    if (tmp && storage) {
        r_glBindFramebuffer(GL_DRAW_FRAMEBUFFER,tmp);
        r_glBindRenderbuffer(RB,storage);
        r_glRenderbufferStorage(RB,GL_RGBA8,G.w,G.h);
        r_glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,RB,storage);
        r_glBindRenderbuffer(RB,rb);
        if (r_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)==COMPLETE) {
            int sc=r_glIsEnabled(GL_SCISSOR_TEST);
            if (sc) r_glDisable(GL_SCISSOR_TEST);
            r_glBlitFramebuffer(0,0,window_rs.w,window_rs.h,0,0,G.w,G.h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
            if (sc) r_glEnable(GL_SCISSOR_TEST);
        } else { r_glDeleteFramebuffers(1,&tmp); tmp=0; }
        r_glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
    } else { r_glDeleteFramebuffers(1,&tmp); tmp=0; }
    // Delete only while unbound. The FBO retains storage until window_read_end.
    r_glDeleteRenderbuffers(1,&storage);
    if (tmp) r_glBindFramebuffer(GL_READ_FRAMEBUFFER,tmp);
    return tmp;
}
static void window_read_end(GLuint tmp) {
    if (!tmp) return;
    REAL(void,glBindFramebuffer,GLenum,GLuint);
    REAL(void,glDeleteFramebuffers,GLsizei,const GLuint *);
    r_glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    r_glDeleteFramebuffers(1,&tmp);
}
GLW(glReadPixels,void,GLint x,GLint y,GLsizei w,GLsizei h,GLenum format,GLenum type,void *data) {
    REAL(void,glReadPixels,GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,void *);
    GLuint tmp=(format==GL_RGBA || format==0x1907 || format==0x80e1)?window_read_begin():0;
    r_glReadPixels(x,y,w,h,format,type,data);
    window_read_end(tmp);
}
GLW(glCopyTexSubImage2D,void,GLenum target,GLint level,GLint dx,GLint dy,GLint x,GLint y,GLsizei w,GLsizei h) {
    REAL(void,glCopyTexSubImage2D,GLenum,GLint,GLint,GLint,GLint,GLint,GLsizei,GLsizei);
    GLuint tmp=window_read_begin();
    r_glCopyTexSubImage2D(target,level,dx,dy,x,y,w,h);
    window_read_end(tmp);
}
GLW(glCopyTexImage2D,void,GLenum target,GLint level,GLenum format,GLint x,GLint y,GLsizei w,GLsizei h,GLint border) {
    REAL(void,glCopyTexImage2D,GLenum,GLint,GLenum,GLint,GLint,GLsizei,GLsizei,GLint);
    GLuint tmp=window_read_begin();
    r_glCopyTexImage2D(target,level,format,x,y,w,h,border);
    window_read_end(tmp);
}
