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
    assert(r.position==0 && r.commands<=12 && r.result==SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED);
    puts("Far Focus gate, 164 bounded focus curves and flat-scene return: PASS");
}
