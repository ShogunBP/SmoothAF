#ifndef SMOOTHAF_PRESETS_H
#define SMOOTHAF_PRESETS_H
struct smoothaf_preset { int peak, loss, travel, budget, low_light, max_step, far_mode, far_budget, far_flat; };
/* Keep the three choices independent. Values follow the approved HTML prototype. */
static inline struct smoothaf_preset smoothaf_preset_values(int scenario, int profile, int lighting)
{
    static const int peaks[] = {7, 5, 4, 5};
    static const int losses[] = {22, 15, 12, 25};
    static const int offsets[] = {2, 0, -2, 4};
    static const int flats[] = {3, 2, 1, 2};
    struct smoothaf_preset p;
    if (scenario < 0 || scenario > 3) scenario = 0;
    if (profile < 0 || profile > 3) profile = 0;
    p.low_light = !!lighting;
    p.peak = peaks[profile];
    p.loss = losses[profile] + offsets[scenario] + 3*p.low_light;
    if (!scenario && profile<2) p.loss=(profile ? 22 : 30)+3*p.low_light;
    if (profile==3) p.loss=25+3*p.low_light;
    p.max_step=(!scenario || profile==3) ? 2 : 3;
    p.far_mode=(!scenario || profile==3) ? 2 : 1;
    p.far_budget=p.far_mode==2 ? 16 : 8;
    p.far_flat=flats[profile];
    p.travel = scenario == 2 ? 5 : 4;
    p.budget = scenario == 2 ? 10 : 8;
    return p;
}
#endif
