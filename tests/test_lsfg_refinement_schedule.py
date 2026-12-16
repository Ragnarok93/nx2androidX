"""Verify refinement recording preserves all dependencies with fewer barriers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class LSFGRefinementSchedule(unittest.TestCase):
    def test_independent_gamma_delta_stages_share_barriers(self):
        source=(ROOT/"nxnative/dm/android/lsfg/lsfg_chain.c").read_text()
        a=source.index("void lsfg_chain_generate_timed(")
        function=source[a:source.index("\n}",a)+2]
        # The production descriptor construction is the basis of the model:
        # gamma and delta use separate writable images, not a common scratch.
        self.assertIn("limg *prev = i == 0 ? NULL : c->gamma[i - 1].out;",source)
        self.assertIn("limg *pg = i == FIRST_DELTA_LEVEL ? NULL : c->gamma[i - 1].out;",source)
        self.assertIn("g->out=make(c,e,LSFG_MOTION_FORMAT);",source)
        self.assertIn("d->out1=make(c,e,LSFG_MOTION_FORMAT);d->out2=make(c,e,LSFG_MOTION_FORMAT);",source)
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
enum {HIST=3,MIPS=7,GAMMA_STAGES=5,DELTA_STAGES=10,DELTA_N=3,FIRST_DELTA_LEVEL=4,LSFG_GENERATION_SLOTS=6,LSFG_MAX_GENERATIONS=3,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT=1};
typedef unsigned VkCommandBuffer,VkQueryPool,VkDescriptorSet;
typedef struct {uint32_t width,height;} VkExtent2D;
typedef struct {VkExtent2D ext;} limg;
typedef struct {int stage,kind;} lpass;
typedef struct { VkDescriptorSet first[HIST],sixth[HIST],sets[8]; } slot_sets;
typedef struct {limg *t1[3];slot_sets g[LSFG_GENERATION_SLOTS];} refinement;
typedef struct {int serial_refinement; lpass consensus; VkDescriptorSet consensus_set; refinement gamma[MIPS],delta[DELTA_N]; lpass gamma_pass[GAMMA_STAGES],delta_pass[DELTA_STAGES],gen_pass; VkDescriptorSet gen_sets[LSFG_GENERATION_SLOTS][LSFG_MAX_GENERATIONS][2]; VkExtent2D out_ext;} lsfg_chain;
static unsigned groups(unsigned x,unsigned shift){return (x+(1u<<shift)-1)>>shift;}
static size_t gen_slot(size_t n,size_t g){return n*(n-1)/2+g;}
// Set identities encode level, stage, generation slot and history selector.
static unsigned ident(unsigned kind,unsigned level,unsigned stage,unsigned slot,unsigned hist){return 1+kind*1000000+level*10000+stage*100+slot*10+hist;}
static unsigned barrier_count,dispatches,stamps,last[2][MIPS][DELTA_STAGES],seen[2][MIPS][DELTA_STAGES];
static unsigned want_slot,want_history,want_gen,want_parity,want_query;
static limg sizes[MIPS];
static lsfg_chain chain;
static void cbar(VkCommandBuffer cb){assert(cb==1);barrier_count++;}
static void vkCmdWriteTimestamp(VkCommandBuffer cb,unsigned stage,VkQueryPool q,unsigned end){assert(cb==1&&stage==1&&q==2&&end==9&&want_query);assert(dispatches==65);stamps++;}
static void run(VkCommandBuffer cb,const lpass *p,VkDescriptorSet set,uint32_t gx,uint32_t gy){
    assert(cb==1&&barrier_count);dispatches++;
    unsigned kind=p->kind,k=p->stage;
    if(kind==3){
        assert(dispatches==67&&set==77&&want_slot==0);
        assert(gx==groups(chain.out_ext.width,4)&&gy==groups(chain.out_ext.height,3));
        return;
    }
    if(kind==2){
        assert(set==ident(2,want_gen,0,want_slot,want_parity));
        assert(gx==groups(chain.out_ext.width,4)&&gy==groups(chain.out_ext.height,4));
        assert(stamps==want_query);
        for(unsigned i=0;i<MIPS;i++)assert(seen[0][i][4]&&last[0][i][4]<barrier_count);
        for(unsigned i=FIRST_DELTA_LEVEL;i<MIPS;i++)assert(seen[1][i][9]&&last[1][i][9]<barrier_count);
        return;
    }
    unsigned level=((set-1)%1000000)/10000;
    assert(level<MIPS&&(kind==0||level>=FIRST_DELTA_LEVEL));
    unsigned hist=k==0||(kind==1&&k==5)?want_history:0;
    assert(set==ident(kind,level,k,want_slot,hist));
    assert(gx==groups(sizes[level].ext.width,3)&&gy==groups(sizes[level].ext.height,3));
    assert(!seen[kind][level][k]);
    if(k)assert(seen[kind][level][k-1]&&last[kind][level][k-1]<barrier_count);
    if(k==0&&level>0)assert(seen[0][level-1][4]&&last[0][level-1][4]<barrier_count);
    if(kind==1&&level>FIRST_DELTA_LEVEL)assert(seen[1][level-1][9]&&last[1][level-1][9]<barrier_count);
    seen[kind][level][k]=1;last[kind][level][k]=barrier_count;
}
''' + function + r'''
int main(void){
    chain.out_ext=(VkExtent2D){1920,1080};
    chain.consensus=(lpass){0,3};chain.consensus_set=77;
    chain.gen_pass=(lpass){0,2};
    for(unsigned k=0;k<GAMMA_STAGES;k++)chain.gamma_pass[k]=(lpass){(int)k,0};
    for(unsigned k=0;k<DELTA_STAGES;k++)chain.delta_pass[k]=(lpass){(int)k,1};
    for(unsigned l=0;l<MIPS;l++){
        sizes[l].ext=(VkExtent2D){9u<<l,5u<<l};chain.gamma[l].t1[0]=&sizes[l];
        for(unsigned s=0;s<6;s++){
            for(unsigned h=0;h<3;h++)chain.gamma[l].g[s].first[h]=ident(0,l,0,s,h);
            for(unsigned k=1;k<5;k++)chain.gamma[l].g[s].sets[k-1]=ident(0,l,k,s,0);
            if(l<4)continue;
            slot_sets *d=&chain.delta[l-4].g[s];
            for(unsigned h=0;h<3;h++){d->first[h]=ident(1,l,0,s,h);d->sixth[h]=ident(1,l,5,s,h);}
            for(unsigned k=1;k<=4;k++)d->sets[k-1]=ident(1,l,k,s,0);
            for(unsigned k=6;k<10;k++)d->sets[k-2]=ident(1,l,k,s,0);
        }
    }
    for(unsigned s=0;s<6;s++)for(unsigned g=0;g<3;g++)for(unsigned h=0;h<2;h++)chain.gen_sets[s][g][h]=ident(2,g,0,s,h);
    for(unsigned n=1;n<=3;n++)for(unsigned g=0;g<n;g++)for(unsigned count=0;count<6;count++)for(unsigned q=0;q<=1;q++)for(unsigned serial=0;serial<=1;serial++){
        chain.serial_refinement=serial;
        barrier_count=dispatches=stamps=0;memset(seen,0,sizeof seen);memset(last,0,sizeof last);
        want_slot=gen_slot(n,g);want_history=count%3;want_parity=count%2;want_gen=g;want_query=q;
        lsfg_chain_generate_timed(&chain,1,count,n,g,q?2:0,9);
        assert(dispatches==66u+(n==1)&&stamps==q);
        for(unsigned l=0;l<MIPS;l++)for(unsigned k=0;k<5;k++)assert(seen[0][l][k]);
        for(unsigned l=4;l<MIPS;l++)for(unsigned k=0;k<10;k++)assert(seen[1][l][k]);
        if(barrier_count!=(serial?66u:51u)+(n==1)){printf("serial=%u dispatches=%u barriers=%u expected=%u\n",serial,dispatches,barrier_count,serial?66:51);return 6;}
    }
    printf("144 cases: 66 refinement/generation dispatches plus x2 edge validation, dependency and descriptor trace PASS\n");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/"case.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror",
                            str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
