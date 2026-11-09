#ifndef SMOOTHAF_CONTROLLER_H
#define SMOOTHAF_CONTROLLER_H

#include "smoothaf_algorithm.h"

enum smoothaf_controller_presentation
{
    SMOOTHAF_CONTROLLER_ADAPTIVE = 0,
    SMOOTHAF_CONTROLLER_CLASSIC_VLOG = 1,
    SMOOTHAF_CONTROLLER_LEGACY_HC = 2,
    SMOOTHAF_CONTROLLER_ADAPTIVE_HC = 3,
    SMOOTHAF_CONTROLLER_NORMAL_AF = 4,
};

struct smoothaf_controller_boundary
{
    int active_algorithm;
    int active_adaptive;
    int pending_algorithm;
    int pending_adaptive;
    int algorithm_pending;
    int adaptive_pending;
};

static inline int smoothaf_controller_algorithm_for_state(int state)
{
    switch (state)
    {
        case SMOOTHAF_CONTROLLER_CLASSIC_VLOG:
            return SMOOTHAF_ALGORITHM_CURRENT_VLOG;
        case SMOOTHAF_CONTROLLER_LEGACY_HC:
            return SMOOTHAF_ALGORITHM_LEGACY_HC;
        case SMOOTHAF_CONTROLLER_ADAPTIVE_HC:
            return SMOOTHAF_ALGORITHM_ADAPTIVE_HC;
        case SMOOTHAF_CONTROLLER_NORMAL_AF:
            return SMOOTHAF_ALGORITHM_NORMAL_AF;
        default:
            return SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    }
}

static inline int smoothaf_controller_adaptive_for_state(int state)
{
    return state == SMOOTHAF_CONTROLLER_ADAPTIVE;
}

static inline int smoothaf_controller_state_from_config(int algorithm, int adaptive)
{
    algorithm = smoothaf_algorithm_normalize(algorithm);
    if (algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG)
        return adaptive ? SMOOTHAF_CONTROLLER_ADAPTIVE
                        : SMOOTHAF_CONTROLLER_CLASSIC_VLOG;
    if (algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC)
        return SMOOTHAF_CONTROLLER_LEGACY_HC;
    if (algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
        return SMOOTHAF_CONTROLLER_ADAPTIVE_HC;
    return SMOOTHAF_CONTROLLER_NORMAL_AF;
}

static inline void smoothaf_controller_boundary_select(
    struct smoothaf_controller_boundary *boundary,
    int algorithm, int adaptive, int episode_busy)
{
    algorithm = smoothaf_algorithm_normalize(algorithm);
    adaptive = adaptive && algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG;
    boundary->pending_algorithm = algorithm;
    boundary->pending_adaptive = adaptive;
    if (episode_busy)
    {
        boundary->algorithm_pending =
            boundary->active_algorithm != algorithm;
        boundary->adaptive_pending =
            boundary->active_adaptive != adaptive;
        return;
    }
    boundary->active_algorithm = algorithm;
    boundary->active_adaptive = adaptive;
    boundary->pending_algorithm = algorithm;
    boundary->pending_adaptive = adaptive;
    boundary->algorithm_pending = 0;
    boundary->adaptive_pending = 0;
}

static inline int smoothaf_controller_boundary_pending(
    const struct smoothaf_controller_boundary *boundary)
{
    return boundary->algorithm_pending || boundary->adaptive_pending;
}

#endif
