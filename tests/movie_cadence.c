#include <assert.h>
#include "movie_cadence.h"
int main(void) {
    dm_movie_cadence c={0}; int a=0,b=0;
    uint64_t now=1000000000;
    assert(dm_movie_cadence_rate(&c,now)==0);
    for(int i=0;i<4;i++) {dm_movie_cadence_picture(&c,&a,i*16667,now+i*1000);}
    assert(dm_movie_cadence_rate(&c,now+4000)==60);
    dm_movie_cadence_picture(&c,&b,0,now+5000);
    assert(dm_movie_cadence_rate(&c,now+5000)==30);
    dm_movie_cadence_stop(&c,&b);
    assert(dm_movie_cadence_rate(&c,now+5000)==60);
    dm_movie_cadence_picture(&c,&a,50001,now+6000); // duplicate: no new evidence
    assert(dm_movie_cadence_rate(&c,now+6000)==60);
    dm_movie_cadence_picture(&c,&a,1,now+7000); // seek backwards
    assert(dm_movie_cadence_rate(&c,now+7000)==30);
    for(int i=1;i<=3;i++)dm_movie_cadence_picture(&c,&a,1+i*33333,now+7000+i*1000);
    assert(dm_movie_cadence_rate(&c,now+10000)==30);
    assert(dm_movie_cadence_rate(&c,now+2000000000ull)==0);
    dm_movie_cadence_stop(&c,&a);
    assert(dm_movie_cadence_rate(&c,now+10000)==0);
    for(int i=0;i<4;i++)dm_movie_cadence_picture(&c,&a,i*16667,now+20000+i*1000);
    assert(dm_movie_cadence_rate(&c,now+24000)==60);
    c=(dm_movie_cadence){0}; // reset/hold
    assert(dm_movie_cadence_rate(&c,now+24000)==0);
    return 0;
}
