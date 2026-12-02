"""Startup driver inputs retain their provenance even if live settings change."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class RadvConfigSnapshot(unittest.TestCase):
    def test_startup_input_provenance(self):
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "radv_config_snapshot.h"
int main(void) {
    radv_config_value value;
    radv_config_read(&value,"0","1");
    assert(!strcmp(value.source,"env") && !strcmp(value.text,"0"));
    radv_config_read(&value,"","1");
    assert(!strcmp(value.source,"property") && !strcmp(value.text,"1"));
    radv_config_read(&value,NULL,NULL);
    assert(!strcmp(value.source,"unset") && !strcmp(value.text,""));
    char raw[300]; memset(raw,'x',sizeof(raw));raw[sizeof(raw)-1]=0;
    raw[0]='\n'; raw[1]='\t';
    radv_config_read(&value,raw,"0");
    assert(value.truncated && value.text[0]=='?' && value.text[1]=='?');
    memset(raw,'y',sizeof(raw)-1);
    assert(value.text[2]=='x');
    radv_config_read(&value,"0",NULL);
    FILE *f=tmpfile();assert(f);
    radv_config_write(f,"RADV_XCLIPSE_TFQ","1",&value);
    rewind(f);char buf[1024]={0};assert(fread(buf,1,sizeof(buf)-1,f)>0);
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_TFQ.source=env\n"));
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_TFQ.value=0\n"));
    assert(strstr(buf,"radv_reference_v1_9_0.RADV_XCLIPSE_TFQ.default=1\n"));
    fclose(f);return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/'case.c';c.write_text(code);exe=c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_frontend_keeps_startup_values(self):
        front = (ROOT/'nxnative/dm/android/front_android.c').read_text()
        block = front[front.index('// Reference knob defaults for the official v1.9.0 source'):front.index('static void radv_test_report(FILE *file)')]
        self.assertIn('radv_startup_inputs_report(file);', front)
        startup = front[front.index('static void host_start_common('):]
        self.assertLess(startup.index('radv_test_apply_mask(requested)'), startup.index('radv_startup_inputs_take();'))
        self.assertLess(startup.index('radv_startup_inputs_take();'), startup.index('pthread_create(&t, &at, host_thread'))
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include "radv_test_flags.h"
#include "radv_config_snapshot.h"
#define PROP_VALUE_MAX 92
static int __system_property_get(const char *name,char *out) {
    if(!strcmp(name,"debug.radv_xclipse_tfq")){strcpy(out,"1");return 1;}
    return 0;
}
''' + block + r'''
int main(void){
    setenv("DM_VK_DRIVER","vulkan.radeon.so",1);setenv("RADV_XCLIPSE_DCC","0",1);
    unsetenv("RADV_XCLIPSE_TFQ");unsetenv("RADV_XCLIPSE_BC7_ALIAS");
    radv_startup_inputs_take();
    setenv("RADV_XCLIPSE_TFQ","0",1);setenv("RADV_XCLIPSE_DCC","1",1);
    FILE *f=tmpfile();assert(f);radv_startup_inputs_report(f);rewind(f);char buf[16384]={0};assert(fread(buf,1,sizeof buf-1,f)>0);fclose(f);
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_TFQ.source=property\n"));
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_TFQ.value=1\n"));
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_DCC.value=0\n"));
    assert(strstr(buf,"radv_reference_v1_9_0.RADV_XCLIPSE_DCC.default=1\n"));
    assert(strstr(buf,"radv_startup.RADV_XCLIPSE_BC7_ALIAS.source=unset\n"));
    assert(strstr(buf,"radv_startup_radv_filename_match=1\n"));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/'case.c';c.write_text(code);exe=c.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-pthread',
                            '-I',str(ROOT/'nxnative/dm/android'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
