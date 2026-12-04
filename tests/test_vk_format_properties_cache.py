"""Immutable format feature queries retain exact device and format identity."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FormatPropertiesCache(unittest.TestCase):
    def test_warm_queries_and_device_change(self):
        source = (ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        helper = (ROOT/'nxnative/dm/android/gfx_vk_format_properties.h').read_text().removeprefix('#pragma once\n')
        for use in ('format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, f);',
                    'format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, formats[spv].fmt);',
                    'format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, f->vk);',
                    'format_properties_cached(vkGetPhysicalDeviceFormatProperties, V.pd, fmt);'):
            self.assertIn(use, source)
        for file in ('gfx_vk_spatial.h', 'gfx_vk_exec.c', 'gfx_vk_gsr2.c', 'dm_framegen.c'):
            self.assertIn('format_properties_cached(', (ROOT/'nxnative/dm/android'/file).read_text())
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
typedef uintptr_t VkPhysicalDevice;
typedef int VkFormat;
typedef struct {uint32_t linearTilingFeatures,optimalTilingFeatures,bufferFeatures;} VkFormatProperties;
typedef void (*PFN_vkGetPhysicalDeviceFormatProperties)(VkPhysicalDevice,VkFormat,VkFormatProperties *);
static atomic_uint calls;
static VkFormatProperties expected(VkPhysicalDevice pd,VkFormat f){return (VkFormatProperties){(uint32_t)pd,(uint32_t)f,(uint32_t)(pd^f)};}
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice pd,VkFormat f,VkFormatProperties *out){++calls;*out=expected(pd,f);}
''' + helper + r'''
static void check(VkPhysicalDevice pd,VkFormat f){VkFormatProperties actual=format_properties_cached(vkGetPhysicalDeviceFormatProperties,pd,f),want=expected(pd,f);assert(actual.linearTilingFeatures==want.linearTilingFeatures&&actual.optimalTilingFeatures==want.optimalTilingFeatures&&actual.bufferFeatures==want.bufferFeatures);}
static void *worker(void *unused){(void)unused;check(1,37);check(1,98);for(int i=0;i<1000;i++){check(1,37);check(1,98);}return NULL;}
int main(void){
    check(1,37);check(1,98);unsigned before=calls;
    for(int i=0;i<10000;i++){check(1,37);check(1,98);}
    printf("warm capability queries: %u\n",calls-before);fflush(stdout);assert(calls==before);
    check(2,37);assert(calls==before+1);check(1,37);assert(calls==before+2);
    check(0,0);before=calls;check(0,0);assert(calls==before);
    for(int i=0;i<4096;i++)check(3,1000000000+i);
    for(int i=4095;i>=0;i--)check(3,1000000000+i);
    pthread_t th[4];for(int i=0;i<4;i++)assert(!pthread_create(&th[i],NULL,worker,NULL));for(int i=0;i<4;i++)assert(!pthread_join(th[i],NULL));
    puts("format cache exact device/format identity, collisions and concurrent callers PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-pthread',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
