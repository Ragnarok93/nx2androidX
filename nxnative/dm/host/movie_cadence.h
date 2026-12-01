#ifndef DM_MOVIE_CADENCE_H
#define DM_MOVIE_CADENCE_H
#include <stdint.h>

// PTS from decoded VIDEO pictures in microseconds, not arrival intervals.
// The current guest clocks support the donor's 30/60 movie-cap policy.
#define DM_MOVIE_FRESH_NS UINT64_C(1000000000)
#define DM_MOVIE_TRACKS 8
#define DM_MOVIE_CONFIRM 3

typedef struct { const void *owner; int64_t pts; uint64_t seen; unsigned fast; } dm_movie_track;
typedef struct { dm_movie_track tracks[DM_MOVIE_TRACKS]; uint64_t ambiguous; } dm_movie_cadence;
static inline int dm_movie_fresh(uint64_t seen,uint64_t now) {
    return seen && now>=seen && now-seen<=DM_MOVIE_FRESH_NS;
}
static inline void dm_movie_cadence_stop(dm_movie_cadence *c,const void *owner) {
    for(unsigned i=0;i<DM_MOVIE_TRACKS;i++)if(c->tracks[i].owner==owner)c->tracks[i]=(dm_movie_track){0};
}
static inline void dm_movie_cadence_picture(dm_movie_cadence *c,const void *owner,int64_t pts,uint64_t now) {
    if(!owner || pts<0 || !now)return;
    dm_movie_track *t=0,*empty=0;
    for(unsigned i=0;i<DM_MOVIE_TRACKS;i++) {
        dm_movie_track *p=&c->tracks[i];
        if(p->owner==owner){t=p;break;}
        if(!empty && (!p->owner || !dm_movie_fresh(p->seen,now)))empty=p;
    }
    if(!t)t=empty;
    if(!t){c->ambiguous=now;return;}
    if(t->owner!=owner || !dm_movie_fresh(t->seen,now)){*t=(dm_movie_track){owner,pts,now,0};return;}
    if(pts!=t->pts) {
        if(pts>t->pts && pts-t->pts>=15000 && pts-t->pts<=20500) {
            if(t->fast<DM_MOVIE_CONFIRM)++t->fast;
        }else t->fast=0;
        t->pts=pts;
    }
    t->seen=now;
}
static inline int dm_movie_cadence_rate(const dm_movie_cadence *c,uint64_t now) {
    unsigned active=0;int cap=0;
    for(unsigned i=0;i<DM_MOVIE_TRACKS;i++)if(c->tracks[i].owner && dm_movie_fresh(c->tracks[i].seen,now)) {
        ++active;cap=c->tracks[i].fast>=DM_MOVIE_CONFIRM?60:30;
    }
    if(dm_movie_fresh(c->ambiguous,now) || active>1)return 30;
    return cap;
}
#endif
