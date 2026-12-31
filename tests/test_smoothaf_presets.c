#include <assert.h>
#include <stdio.h>
#include "../src/smoothaf_presets.h"

int main(void)
{
    /* Golden values from the approved HTML, in Vlog/Subject/Movement/Static,
       Stable/Balanced/Fast/Cinematic order, Normal then Low Light. */
    static const int hold[4][4][2] = {
        {{30,33},{22,25},{14,17},{25,28}}, {{22,25},{15,18},{12,15},{25,28}},
        {{20,23},{13,16},{10,13},{25,28}}, {{26,29},{19,22},{16,19},{25,28}}
    };
    int count = 0;
    for (int s=0; s<4; s++) for (int r=0; r<4; r++) for (int l=0; l<2; l++) {
        struct smoothaf_preset p = smoothaf_preset_values(s,r,l);
        assert(p.peak == (r==0 ? 7 : r==2 ? 4 : 5));
        assert(p.loss == hold[s][r][l]);
        assert(p.travel == (s==2 ? 5 : 4));
        assert(p.budget == (s==2 ? 10 : 8));
        assert(p.low_light == l);
        assert(p.max_step==((!s||r==3)?2:3));
        assert(p.far_mode==((!s||r==3)?2:1));
        assert(p.far_budget==(p.far_mode==2?16:8));
        assert(p.far_flat==(r==0?3:r==2?1:2));
        count++;
    }
    struct smoothaf_preset p = smoothaf_preset_values(-1,99,0);
    assert(p.peak == 7 && p.loss == 30);
    printf("SmoothAF preset matrix: %d/32 PASS\n",count);
    return 0;
}
