#ifndef SMOOTHAF_AUTHORIZATION_H
#define SMOOTHAF_AUTHORIZATION_H

#include <stdint.h>

/*
 * Enable/STOP authorization is generation based.  Invalidating a generation
 * is monotonic: a later Enable=ON cannot make an episode captured from an
 * older generation executable again.
 */
struct smoothaf_authorization
{
    volatile uint32_t generation;
    volatile uint32_t episode_generation;
    volatile int episode_active;
    volatile int revoked;
};

static inline void smoothaf_authorization_init(
    struct smoothaf_authorization *auth)
{
    auth->generation = 1u;
    auth->episode_generation = 0u;
    auth->episode_active = 0;
    auth->revoked = 0;
}

static inline void smoothaf_authorization_invalidate(
    struct smoothaf_authorization *auth)
{
    uint32_t next = auth->generation + 1u;
    if (next == 0u) next = 1u;
    auth->generation = next;
    auth->revoked = 1;
}

static inline void smoothaf_authorization_prepare_explicit_episode(
    struct smoothaf_authorization *auth)
{
    /* A new user arm is a legitimate new authorization boundary. */
    auth->revoked = 0;
    auth->episode_generation = auth->generation;
}

static inline void smoothaf_authorization_begin_episode(
    struct smoothaf_authorization *auth)
{
    /* A new episode is allowed only after the previous one is terminal. */
    if (!auth->episode_active) auth->revoked = 0;
    auth->episode_generation = auth->generation;
    auth->episode_active = 1;
}

static inline void smoothaf_authorization_end_episode(
    struct smoothaf_authorization *auth)
{
    auth->episode_active = 0;
}

static inline int smoothaf_authorization_expired(
    const struct smoothaf_authorization *auth)
{
    return auth->episode_active &&
           (auth->revoked || auth->episode_generation != auth->generation);
}

#endif
