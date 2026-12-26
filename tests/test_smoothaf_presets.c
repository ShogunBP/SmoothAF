#include <assert.h>
#include <stdio.h>
#include "../src/smoothaf_presets.h"

int main(void)
{
    /* Golden values from the approved HTML, in Vlog/Subject/Movement/Static,
       Stable/Balanced/Fast order, Normal then Low Light. */
    static const int hold[4][3][2] = {
        {{24,27},{17,20},{14,17}}, {{22,25},{15,18},{12,15}},
        {{20,23},{13,16},{10,13}}, {{26,29},{19,22},{16,19}}
    };
    int count = 0;
    for (int s=0; s<4; s++) for (int r=0; r<3; r++) for (int l=0; l<2; l++) {
        struct smoothaf_preset p = smoothaf_preset_values(s,r,l);
        assert(p.peak == (r==0 ? 7 : r==1 ? 5 : 4));
        assert(p.loss == hold[s][r][l]);
        assert(p.travel == (s==2 ? 5 : 4));
        assert(p.budget == (s==2 ? 10 : 8));
        assert(p.low_light == l);
        count++;
    }
    struct smoothaf_preset p = smoothaf_preset_values(-1,99,0);
    assert(p.peak == 7 && p.loss == 24);
    printf("SmoothAF preset matrix: %d/24 PASS\n",count);
    return 0;
}
