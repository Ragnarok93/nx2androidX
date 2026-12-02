"""Bounded noncritical diagnostic queue: slow sink, contention and loss accounting."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class AsyncDiagnostics(unittest.TestCase):
    def test_bounded_queue(self):
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include "gfx_vk_diag_async.h"
#include <assert.h>
static vk_diag_async q=VK_DIAG_ASYNC_INIT;
static pthread_mutex_t sink_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sink_cv=PTHREAD_COND_INITIALIZER;
static unsigned seen,notice,entered,release;
static void sink(const char *s){
    pthread_mutex_lock(&sink_mu);entered=1;pthread_cond_broadcast(&sink_cv);
    while(!release)pthread_cond_wait(&sink_cv,&sink_mu);
    if(!strncmp(s,"ASYNC_DIAG",10))notice++;
    else {char expected[32];snprintf(expected,sizeof expected,"line-%u",seen++);assert(!strcmp(s,expected));}
    pthread_mutex_unlock(&sink_mu);
}
int main(void){
    // No worker yet: deterministic capacity and lock-contention checks.
    atomic_store(&q.ready,1);
    pthread_mutex_lock(&q.mu);vk_diag_async_put(&q,"lost-lock");pthread_mutex_unlock(&q.mu);
    for(unsigned i=0;i<VK_DIAG_ASYNC_CAP;i++){char b[32];snprintf(b,sizeof b,"line-%u",i);vk_diag_async_put(&q,b);}
    vk_diag_async_put(&q,"lost-full");assert(q.count==VK_DIAG_ASYNC_CAP&&atomic_load(&q.dropped)==2);
    assert(vk_diag_async_start(&q,sink));
    pthread_mutex_lock(&sink_mu);while(!entered)pthread_cond_wait(&sink_cv,&sink_mu);pthread_mutex_unlock(&sink_mu);
    assert(!vk_diag_async_drain(&q));
    pthread_mutex_lock(&sink_mu);release=1;pthread_cond_broadcast(&sink_cv);pthread_mutex_unlock(&sink_mu);
    int drained=0;for(unsigned i=0;i<100&&!drained;i++){drained=vk_diag_async_drain(&q);if(!drained){struct timespec delay={0,1000000L};nanosleep(&delay,NULL);}}
    assert(drained&&seen==VK_DIAG_ASYNC_CAP&&notice==1);
    puts("bounded queue, contention, overflow, drain PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/'case.c';c.write_text(code);exe=c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-pthread','-I',str(ROOT/'nxnative/dm/android'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
