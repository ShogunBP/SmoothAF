#include <assert.h>
#include <stdio.h>
#include "../src/smoothaf_recovery.h"

static void trace(int mode, int target, int initial_direction)
{
    struct smoothaf_recovery r;
    int step, direction, actual=0, commands=0;
    int initial=1000-smoothaf_abs(target)*35;
    smoothaf_recovery_begin_mode(&r,initial,initial_direction,mode);
    while (smoothaf_recovery_next(&r,&direction,&step)) {
        assert(step==2 || (mode==SMOOTHAF_FAR_FAST && step==3));
        assert(++commands<=r.budget);
        actual+=direction*step;
        smoothaf_recovery_commit_move(&r);
        assert(actual==r.position);
        smoothaf_recovery_on_score(&r,1000-smoothaf_abs(target-actual)*35);
    }
    assert(r.phase==SMOOTHAF_RECOVERY_COMPLETE && actual==r.best_position);
    assert(r.last_score==1000-smoothaf_abs(target-actual)*35);
    if (r.result==SMOOTHAF_RECOVERY_BEST_RECOVERED)
        assert(r.last_score>initial && r.last_score+smoothaf_deadband(r.best_score)>=r.best_score);
}
int main(void)
{
    assert(smoothaf_far_effective(SMOOTHAF_FAR_FAST,2,2)==0);
    assert(smoothaf_far_effective(SMOOTHAF_FAR_CINEMATIC,2,2)==2);
    assert(!smoothaf_far_effective(SMOOTHAF_FAR_CINEMATIC,3,3));
    assert(!smoothaf_far_reason(1,13910,14395,1,25,1,1,0));
    assert(!smoothaf_far_reason(1,1000,0,0,25,0,1,0));
    assert(!smoothaf_far_reason(2,100,0,0,25,0,1,1));
    assert(smoothaf_far_reason(2,125,0,0,25,0,0,0)==1);
    assert(smoothaf_far_reason(2,2500,10000,1,25,1,0,0)==2);
    assert(!smoothaf_far_reason(2,2500,10000,1,25,0,0,0));
    assert(smoothaf_far_reason_for(SMOOTHAF_FAR_CINEMATIC,6800,0,0,28,0,1,2,0)==0);
    assert(smoothaf_far_reason_for(SMOOTHAF_FAR_CINEMATIC,6800,0,0,28,0,2,2,0)==1);
    assert(smoothaf_far_reason_for(SMOOTHAF_FAR_CINEMATIC,6800,10825,1,28,1,1,2,0)==0);
    assert(smoothaf_far_reason_for(SMOOTHAF_FAR_CINEMATIC,6800,10825,1,28,1,2,2,0)==2);
    for(int mode=1;mode<=2;mode++)
        for(int target=-20;target<=20;target++)
            for(int direction=-1;direction<=1;direction+=2) trace(mode,target,direction);
    struct smoothaf_recovery r;
    smoothaf_recovery_begin_mode(&r,100,1,2);
    int step,dir;
    while(smoothaf_recovery_next(&r,&dir,&step)) {
        assert(step==2);
        smoothaf_recovery_commit_move(&r);
        smoothaf_recovery_on_score(&r,100);
    }
    assert(r.position==0 && r.commands<=16 && r.result==SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED);
    smoothaf_recovery_begin_custom(&r,1000-12*35,1,SMOOTHAF_FAR_CINEMATIC,20);
    assert(r.budget==20);
    while(smoothaf_recovery_next(&r,&dir,&step)) {
        assert(step==2);
        smoothaf_recovery_commit_move(&r);
        smoothaf_recovery_on_score(&r,1000-smoothaf_abs(-12-r.position)*35);
    }
    assert(r.position==-12 && r.result==SMOOTHAF_RECOVERY_BEST_RECOVERED);
    /* Soft crest within peak_pct finishes without reversing. */
    smoothaf_recovery_begin_custom(&r,2794,-1,SMOOTHAF_FAR_CINEMATIC,16);
    smoothaf_recovery_set_peak_pct(&r,5);
    int soft_scores[]={4840,6862,8370,10056,9807};
    int soft_i=0;
    while(smoothaf_recovery_next(&r,&dir,&step)) {
        assert(dir==-1 && step==2);
        smoothaf_recovery_commit_move(&r);
        smoothaf_recovery_on_score(&r,soft_scores[soft_i++]);
    }
    assert(soft_i==5 && r.commands==5 && r.result==SMOOTHAF_RECOVERY_BEST_RECOVERED);
    /* Post-BRACKET continuation when asymmetric return lands on the good ramp. */
    smoothaf_recovery_begin_custom(&r,4035,-1,SMOOTHAF_FAR_CINEMATIC,16);
    smoothaf_recovery_set_peak_pct(&r,5);
    int br_pos=0, br_last_dir=-1, br_cmds=0;
    while(smoothaf_recovery_next(&r,&dir,&step)) {
        br_cmds++;
        if (dir!=br_last_dir && br_cmds==2) br_pos+=3*dir*step;
        else br_pos+=dir*step;
        br_last_dir=dir;
        smoothaf_recovery_commit_move(&r);
        int sc = br_pos<0 ? 3200 : 10000 - smoothaf_abs(8 - br_pos)*700;
        smoothaf_recovery_on_score(&r,sc);
    }
    assert(br_cmds>2 && r.result==SMOOTHAF_RECOVERY_BEST_RECOVERED && br_pos>=6);
    /* Asymmetric reversal jump past peak (4x on 1st reversal, 2x on re-entry) triggers forward re-approach. */
    smoothaf_recovery_begin_custom(&r,2261,-1,SMOOTHAF_FAR_CINEMATIC,16);
    smoothaf_recovery_set_peak_pct(&r,5);
    int asym_pos=0, asym_last_dir=-1, asym_revs=0;
    while(smoothaf_recovery_next(&r,&dir,&step)) {
        if (dir!=asym_last_dir) { asym_revs++; asym_pos+=(asym_revs==1?4:2)*dir*step; }
        else asym_pos+=dir*step;
        asym_last_dir=dir;
        smoothaf_recovery_commit_move(&r);
        int sc = 8653 - smoothaf_abs(-6 - asym_pos)*1000;
        if (asym_pos==-8) sc=6648;
        smoothaf_recovery_on_score(&r,sc);
    }
    assert(r.reapproached==1 && r.result==SMOOTHAF_RECOVERY_BEST_RECOVERED && asym_pos==-6);
    puts("Far Focus gate, 164 bounded focus curves and flat-scene return: PASS");
}
