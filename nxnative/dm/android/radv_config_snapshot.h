#pragma once
#include <stdio.h>
#include <string.h>

// Raw startup inputs, not a query of the selected driver's effective state.
// Keep a bounded, owned copy so later property changes cannot rewrite history.
typedef struct {
    const char *source;
    char text[256];
    int truncated;
} radv_config_value;

static inline void radv_config_read(radv_config_value *out,const char *env,const char *property) {
    const char *value="";
    out->source="unset";
    if(env&&*env){out->source="env";value=env;}
    else if(property&&*property){out->source="property";value=property;}
    size_t i=0;
    for(;i+1<sizeof out->text&&value[i];++i){
        unsigned char c=(unsigned char)value[i];
        out->text[i]=(c<32||c==127)?'?':(char)c;
    }
    out->text[i]=0;
    out->truncated=value[i]!=0;
}

static inline void radv_config_write(FILE *file,const char *name,const char *reference_default,const radv_config_value *value) {
    fprintf(file,"radv_startup.%s.source=%s\nradv_startup.%s.value=%s\n"
                 "radv_startup.%s.truncated=%d\nradv_reference_v1_9_0.%s.default=%s\n",
            name,value->source,name,value->text,name,value->truncated,name,reference_default);
}
