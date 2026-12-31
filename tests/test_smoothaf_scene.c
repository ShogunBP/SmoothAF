#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/smoothaf_scene.h"

static void test_hold(void)
{
    struct saf_guard g={0};
    /* Actual recovered readings from SMTH035, episodes 8, 15, 54, 55, 58, 69.
     * Deliberately leave the old monitor's possible-blur latch asserted. */
    const int samples[][2]={{27787,27709},{33442,33582},{27795,27708},
                            {27614,27708},{27473,27583},{28023,27947}};
    for (int i=0;i<6;i++) {
        for (int t=0;t<=600;t+=50)
            assert(!saf_resume(&g,t,0,samples[i][0],samples[i][1],24,1,1,0));
    }
    for (int profile=0;profile<3;profile++) {
        g=(struct saf_guard){0};
        for (int t=0;t<=400;t+=50)
            assert(saf_resume(&g,t,profile,6000,10000,30,1,1,0)==(t>=400-200*profile));
        assert(!saf_resume(&g,450,profile,8000,10000,30,1,1,0));
    }
    g=(struct saf_guard){.protecting=1,.protect_until=200};
    assert(!saf_resume(&g,UINT32_MAX-9,0,900,20000,30,1,1,0));
    assert(!saf_resume(&g,200,0,900,20000,30,1,1,0));
    assert(saf_resume(&g,600,0,900,20000,30,1,1,0)==0);
    assert(saf_resume(&g,650,0,900,20000,30,1,1,0));
    assert(!saf_resume(&g,700,0,900,20000,30,0,1,0));
}

static void test_scene(void)
{
    static uint8_t data[144*112*2];
    struct smoothaf_measurement_frame f={data,144,112,288};
    struct saf_scene s={.target=-1,.count=2};
    memset(data,80,sizeof(data));
    assert(saf_capture(&f,&s.bank[0]));
    for (int i=0;i<63;i++) s.bank[1].cell[i].y=155;
    s.frame=s.bank[0];
    s.frame.cell[31].y=140;
    saf_accumulate(&s.bank[0],&s.frame,1);
    assert(s.bank[0].cell[31].variation==60);
    saf_match(&s,1);
    assert(s.matched==0 && s.missing && s.foreground[31]==2);
    s.frame=s.bank[1];
    for (int i=0;i<63;i++) s.frame.cell[i].y+=10;
    saf_match(&s,1);
    assert(s.matched==1 && s.missing);
    s.frame.cell[31].y=s.frame.cell[32].y=70;
    saf_match(&s,1);
    assert(s.missing);
    saf_match(&s,1);
    assert(!s.missing && s.target==31);
    s.frame=s.bank[1];
    s.frame.cell[30].y=s.frame.cell[29].y=40;
    saf_match(&s,0);
    assert(s.target==31);
    saf_match(&s,1);
    saf_match(&s,1);
    assert(s.target==30 && !s.missing);
    for (int i=27;i<=35;i++) s.frame.cell[i].y=35;
    saf_match(&s,1);
    saf_match(&s,1);
    assert(s.target==31 && s.product && s.prior_target==30);
    s.frame=s.bank[1];
    s.frame.cell[30].y=s.frame.cell[29].y=40;
    saf_match(&s,1);
    saf_match(&s,1);
    assert(s.target==30 && !s.product);
    s.frame=s.bank[1];
    saf_match(&s,1);
    saf_match(&s,1);
    saf_match(&s,1);
    assert(s.missing);
    /* Coherent light variation must not invent a foreground subject. */
    s.count=1;
    s.bank[0]=s.bank[1];
    s.frame=s.bank[0];
    for(int i=0;i<63;i++) s.frame.cell[i].y+=45;
    for(int i=0;i<5;i++) saf_match(&s,1);
    assert(s.similarity==100 && s.missing && !s.exposure_uncertain);
    for (int i=0;i<63;i++) {
        struct saf_view v={.x=saf_left(i%9,9,f.width),.y=saf_left(i/9,7,f.height)};
        saf_edges(&f,&v,SMOOTHAF_METRIC_LAPLACIAN);
        saf_edges(&f,&v,SMOOTHAF_METRIC_SAD);
        for (int j=0;j<64;j++) assert(!v.edges[j]);
    }
    /* Bottom row occlusion (shirt/chair) + mild global drift must not trigger
     * exposure_uncertain, and central face must reclaim focus from a lateral chair wing. */
    s=(struct saf_scene){.target=-1,.count=1};
    for (int i=0;i<63;i++) s.bank[0].cell[i].y=155;
    s.frame=s.bank[0];
    for (int i=0;i<54;i++) s.frame.cell[i].y+=20;
    for (int i=54;i<63;i++) s.frame.cell[i].y=15;
    s.frame.cell[31].y=105;
    s.frame.cell[32].y=105;
    s.frame.cell[28].y=25;
    s.frame.cell[37].y=25;
    saf_match(&s,1);
    assert(!s.exposure_uncertain && !s.uncertain_streak);
    for (int k=0;k<4;k++) saf_match(&s,1);
    assert(!s.missing && s.target==31);
    /* If target was stuck on lateral cell 29 (dx=2), center foreground reclaims it. */
    s.target=29;
    s.frame.cell[29].y=25;
    s.frame.cell[30].y=105;
    for (int k=0;k<5;k++) saf_match(&s,1);
    assert(s.target==31);
    f.pitch--;
    assert(!saf_capture(&f,&s.frame));
}

int main(void)
{
    test_hold();
    test_scene();
    printf("Scene, focus map and HOLD checks passed. Scene storage %zu bytes\n",sizeof(struct saf_scene));
}
