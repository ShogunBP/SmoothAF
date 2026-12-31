#ifndef SMOOTHAF_SCENE_H
#define SMOOTHAF_SCENE_H
#include "smoothaf_measurement.h"

/* Small Y-only descriptors. The scan index is relative, never an absolute
 * motor position. The bank is written only by the exclusive scan task. */
#define SAF_COLS 9
#define SAF_ROWS 7
#define SAF_CELLS 63
#define SAF_CENTER 31
#define SAF_PLANES 17
struct saf_cell { uint8_t y, contrast, sad, lap, variation; };
struct saf_plane { struct saf_cell cell[SAF_CELLS]; int focus_pos; };
struct saf_scene {
    struct saf_plane bank[SAF_PLANES], frame, previous;
    int width, height, count, matched, similarity, stable;
    int target, candidate, streak, missing, product, occupied, have_previous;
    int prior_target, prior_size, missing_streak, exposure_uncertain, uncertain_streak;
    uint8_t foreground[SAF_CELLS];
};
struct saf_view {
    int width, height, x, y, target, match, active;
    uint8_t edges[64], foreground[SAF_CELLS];
};

static inline int saf_center(int i, int n, int size)
{
    return (2*i+1)*size/(2*n);
}

static inline int saf_left(int i, int n, int size)
{
    int p = saf_center(i,n,size) - 32;
    return p < 0 ? 0 : p > size-64 ? size-64 : p;
}

static inline int saf_capture(const struct smoothaf_measurement_frame *f, struct saf_plane *p)
{
    if (!smoothaf_measurement_frame_valid(f) || f->width < 144 || f->height < 112)
        return 0;
    for (int i=0; i<SAF_CELLS; i++) {
        int cx=saf_center(i%9,9,f->width), cy=saf_center(i/9,7,f->height);
        int sum=0, lo=255, hi=0, sad=0, lap=0;
        for (int y=cy-6; y<=cy+6; y+=4) {
            const uint8_t *row=f->data+y*f->pitch;
            for (int x=cx-6; x<=cx+6; x+=4) {
                int v=smoothaf_y(row,x), r=smoothaf_y(row,x+1), d=smoothaf_y(row+f->pitch,x);
                sum+=v;
                if (v<lo) lo=v;
                if (v>hi) hi=v;
                sad+=smoothaf_abs(v-r)+smoothaf_abs(v-d);
                lap+=smoothaf_abs(4*v-r-d-smoothaf_y(row,x-1)-smoothaf_y(row-f->pitch,x));
            }
        }
        p->cell[i]=(struct saf_cell){sum/16,hi-lo,sad/32,lap/64,0};
    }
    return 1;
}

static inline void saf_accumulate(struct saf_plane *p, const struct saf_plane *next, int samples)
{
    for (int i=0; i<SAF_CELLS; i++) {
        struct saf_cell *a=&p->cell[i], b=next->cell[i];
        int delta=smoothaf_abs(a->y-b.y);
        if (delta>a->variation) a->variation=delta;
        a->y=(a->y*samples+b.y)/(samples+1);
        a->contrast=(a->contrast*samples+b.contrast)/(samples+1);
        a->sad=(a->sad*samples+b.sad)/(samples+1);
        a->lap=(a->lap*samples+b.lap)/(samples+1);
    }
}

static inline int saf_distance(struct saf_cell a, struct saf_cell b, int exposure)
{
    return smoothaf_abs(a.y-b.y-exposure)+smoothaf_abs(a.contrast-b.contrast)/3+
           smoothaf_abs(a.sad-b.sad)+smoothaf_abs(a.lap-b.lap);
}

/* Estimate common exposure drift from the perimeter. Ignore unstable LEDs.
 * Require support from nearby cells to promote a moving region. */
static inline void saf_match(struct saf_scene *s, int allow_switch)
{
    int best=100000, shift=0, uncertain=0;
    s->matched=-1;
    for (int k=0; k<s->count; k++) {
        const struct saf_plane *p=&s->bank[k];
        int total=0, n=0, offset=0, border=0, agreement=0;
        int offsets[28]; /* perimeter: 2*9 + 2*5 */
        for (int i=0; i<63; i++) {
            if (i>=54 || p->cell[i].variation>14 || (i>=9 && i%9 && i%9!=8)) continue;
            int d=s->frame.cell[i].y-p->cell[i].y;
            int j=border++;
            while (j>0 && offsets[j-1]>d) { offsets[j]=offsets[j-1]; j--; }
            offsets[j]=d;
        }
        if (border) offset=offsets[border/2];
        for (int j=0;j<border;j++) agreement+=smoothaf_abs(offsets[j]-offset)<=12;
        int ambiguous=border<6 || agreement*2<border || smoothaf_abs(offset)>80;
        /* Prefer coherent additive lighting changes, not a single bright
         * object or blinking LED. Large ambiguous changes suspend tracking. */
        if (ambiguous) offset=0;
        for (int i=0; i<63; i++) {
            if (p->cell[i].variation>14) continue;
            int d=saf_distance(s->frame.cell[i],p->cell[i],offset);
            total+=d>48 ? 48 : d;
            n++;
        }
        if (n<32) continue;
        int cost=total*100/n+2*smoothaf_abs(offset)+(ambiguous?100:0);
        if (cost<best || (cost==best &&
            (smoothaf_abs(offset)<smoothaf_abs(shift) ||
             (smoothaf_abs(offset)==smoothaf_abs(shift) && p->focus_pos==s->frame.focus_pos)))) {
            best=cost; shift=offset; s->matched=k; uncertain=ambiguous;
        }
    }
    s->exposure_uncertain=uncertain;
    if (uncertain) {
        if (s->uncertain_streak<3) s->uncertain_streak++;
    } else s->uncertain_streak=0;
    if (s->matched<0) {
        s->missing=1; s->similarity=0; s->streak=0;
        return;
    }
    const struct saf_plane *p=&s->bank[s->matched];
    int winner=-1, rank=0, changed=0, stable=0;
    for (int i=0; i<63; i++) {
        int d=saf_distance(s->frame.cell[i],p->cell[i],shift);
        s->foreground[i]=p->cell[i].variation>14 ? 2 : d>22;
        stable+=s->foreground[i]!=2;
        changed+=s->foreground[i]==1;
    }
    s->similarity=100-changed*100/stable;
    for (int i=0; i<63; i++) {
        if (s->foreground[i]!=1) continue;
        int dx=smoothaf_abs(i%9-4), dy=smoothaf_abs(i/9-3);
        if (dx>3 || dy>2) continue;
        int support=(s->foreground[i-1]==1)+(s->foreground[i+1]==1)+
                    (s->foreground[i-9]==1)+(s->foreground[i+9]==1);
        if (!support && i!=SAF_CENTER) continue;
        int moving=s->have_previous && smoothaf_abs(s->frame.cell[i].y-s->previous.cell[i].y)>10;
        int difference=saf_distance(s->frame.cell[i],p->cell[i],shift);
        int center_zone = dx <= 1 && dy <= 1;
        int score=(difference>80 ? 40 : difference/2)+
                  (s->target==i ? (dx<=1 ? 30 : 12) : 0)+
                  24-8*dx-4*dy+(center_zone ? 10 : 0)+10*moving+support*3;
        if (score>rank) { rank=score; winner=i; }
    }
    /* During a lens command, never move the ROI or learn subject motion. */
    if (!allow_switch) {
        /* While a search owns the ROI, do not retarget mid-move. A
         * nearly complete background match across three settled frames
         * can still indicate that the subject has left the scene. */
        if (s->target>=0 && s->foreground[s->target]!=1 && s->similarity>=95) {
            if (s->missing_streak<3) s->missing_streak++;
            if (s->missing_streak>=3) s->missing=1;
        } else s->missing_streak=0;
        return;
    }
    if (uncertain) { s->streak=0; return; }
    s->previous=s->frame;
    s->have_previous=1;
    /* Prefer a new central object on rapid expansion. On withdrawal
     * try the old region first, but only if it still contains foreground. */
    if (s->prior_size && changed<=s->prior_size+1) {
        if (s->prior_target>=0 && s->foreground[s->prior_target]==1) winner=s->prior_target;
        s->prior_size=s->product=0;
    } else if (!s->prior_size && s->occupied>0 && changed>=s->occupied+5 &&
               s->foreground[SAF_CENTER]==1) {
        s->prior_target=s->target;
        s->prior_size=s->occupied;
        s->product=20;
    }
    if (s->product && s->foreground[SAF_CENTER]==1) winner=SAF_CENTER;
    if (winner<0) {
        if (s->missing_streak<3) s->missing_streak++;
        if (s->missing_streak>=3 || s->target<0) {
            s->missing=1; s->product=0; s->occupied=0;
        }
        s->streak=0;
        return;
    }
    s->missing_streak=0;
    /* Keep the current foreground region unless a product expansion
     * explicitly requests center, the old target disappeared, or a lateral
     * target (e.g. chair wing) can yield to an active central subject. */
    if (!s->product && s->target>=0 && s->foreground[s->target]==1 &&
        (smoothaf_abs(s->target%9-4)<=1 || smoothaf_abs(winner%9-4)>1))
        winner=s->target;
    if (s->candidate!=winner) { s->candidate=winner; s->streak=0; }
    if (s->streak<5) s->streak++;
    int adjacent=s->target>=0 &&
        smoothaf_abs(winner%9-s->target%9)+smoothaf_abs(winner/9-s->target/9)<=1;
    int needed=s->target<0 || s->missing || s->product || adjacent ? 2 : 4;
    if (s->streak>=needed) {
        s->target=winner;
        s->missing=0;
    } else if (s->target<0 || s->foreground[s->target]!=1) s->missing=1;
    /* Rapid expansion near the center is a proximity hint only. */
    if (s->product) s->product--;
    s->occupied=changed;
}

static inline void saf_edges(const struct smoothaf_measurement_frame *f, struct saf_view *v, int metric)
{
    const uint8_t *base=f->data+v->y*f->pitch+2*v->x;
    for (int i=0;i<64;i++) v->edges[i]=0;
    int start=metric==SMOOTHAF_METRIC_LAPLACIAN;
    for (int y=start;y<62+start;y+=SMOOTHAF_SAMPLE_STEP) {
        const uint8_t *r=base+y*f->pitch;
        for (int x=start;x<62+start;x+=SMOOTHAF_SAMPLE_STEP) {
            int a=smoothaf_y(r,x);
            int d=start ? smoothaf_abs(4*a-smoothaf_y(r,x-1)-smoothaf_y(r,x+1)-
                    smoothaf_y(r-f->pitch,x)-smoothaf_y(r+f->pitch,x)) :
                    smoothaf_abs(a-smoothaf_y(r,x+2))+smoothaf_abs(a-smoothaf_y(r+2*f->pitch,x));
            int index=(y/8)*8+x/8;
            if (d>v->edges[index]) v->edges[index]=d>255?255:d;
        }
    }
}

struct saf_guard {
    uint32_t since, last, protect_until;
    int waiting, protecting, count, recent[4], index, filled, last_epoch;
};

/* Automatic resumption only. No sleeps and no changes to active moves. */
static inline int saf_resume(struct saf_guard *g, uint32_t now, int profile,
    int score, int ref, int loss, int confident, int blur, int product)
{
    if (!confident || !blur || ref<=0 || score*100>=ref*(100-loss)) {
        g->waiting=g->count=0;
        return 0;
    }
    if (g->protecting && (int32_t)(now-g->protect_until)>=0) g->protecting=0;
    if (g->protecting && !product) return 0;
    if (!g->waiting || now-g->last>1250) {
        g->waiting=1; g->since=now; g->count=0;
    }
    g->last=now;
    if (g->count<10) g->count++;
    uint32_t delay=profile==0 ? 400u : profile==1 ? 200u : profile==3 ? 250u : 0u;
    return !delay || (g->count>=3 && now-g->since>=delay);
}
#endif
