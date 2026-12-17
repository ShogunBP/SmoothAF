#ifndef SMOOTHAF_AUTHORIZATION_H
#define SMOOTHAF_AUTHORIZATION_H

#include <stdint.h>

/* DryOS Legacy has no C11 atomics and does not provide libgcc __sync helpers.
 * Aligned word accesses are single-copy atomic on the ARM9 target; this
 * barrier supplies the compiler/CPU ordering that volatile alone cannot.
 * Host tests use GCC's full barrier. */
#if defined(__arm__) || defined(__ARM_ARCH)
#define SMOOTHAF_AUTH_BARRIER() \
    do { unsigned long smoothaf_auth_zero = 0; \
         __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" \
                          : : "r"(smoothaf_auth_zero) : "memory"); } while (0)
#elif defined(__GNUC__)
#define SMOOTHAF_AUTH_BARRIER() __sync_synchronize()
#else
#define SMOOTHAF_AUTH_BARRIER() do { } while (0)
#endif

/* Enable/STOP authorization is generation based.  Invalidating a generation
 * is monotonic: a later Enable=ON cannot make an episode captured from an
 * older generation executable again. */
struct smoothaf_authorization
{
    volatile uint32_t generation;
    volatile uint32_t episode_generation;
    volatile int episode_active;
    volatile int revoked;
    volatile int explicit_prepared;
    /* This is a short authorization lock, never held across lens_focus().
     * STOP/OFF may take it briefly, but never waits for the physical call. */
    volatile uint32_t authorization_lock;
    volatile uint32_t command_generation;
    volatile int command_in_flight;
};

struct smoothaf_command_reservation
{
    uint32_t generation;
    int accepted;
};

static inline void smoothaf_authorization_lock(
    struct smoothaf_authorization *auth)
{
#if defined(__arm__) || defined(__ARM_ARCH)
    uint32_t previous;
    uint32_t one = 1u;
    do {
        __asm__ volatile("swp %0, %2, [%1]"
                         : "=&r"(previous)
                         : "r"(&auth->authorization_lock), "r"(one)
                         : "memory");
    } while (previous != 0u);
#elif defined(__GNUC__)
    while (__sync_lock_test_and_set(&auth->authorization_lock, 1u) != 0u) { }
#else
    while (auth->authorization_lock != 0u) { }
    auth->authorization_lock = 1u;
#endif
    SMOOTHAF_AUTH_BARRIER();
}

static inline void smoothaf_authorization_unlock(
    struct smoothaf_authorization *auth)
{
    SMOOTHAF_AUTH_BARRIER();
#if defined(__arm__) || defined(__ARM_ARCH)
    auth->authorization_lock = 0u;
#elif defined(__GNUC__)
    __sync_lock_release(&auth->authorization_lock);
#else
    auth->authorization_lock = 0u;
#endif
}

static inline int smoothaf_authorization_expired_unlocked(
    const struct smoothaf_authorization *auth)
{
    return auth->episode_active &&
           (auth->revoked || auth->episode_generation != auth->generation);
}

static inline void smoothaf_authorization_init(
    struct smoothaf_authorization *auth)
{
    auth->generation = 1u;
    auth->episode_generation = 0u;
    auth->episode_active = 0;
    auth->revoked = 0;
    auth->explicit_prepared = 0;
    auth->authorization_lock = 0u;
    auth->command_generation = 0u;
    auth->command_in_flight = 0;
    SMOOTHAF_AUTH_BARRIER();
}

static inline void smoothaf_authorization_invalidate(
    struct smoothaf_authorization *auth)
{
    uint32_t next;
    if (!auth) return;
    smoothaf_authorization_lock(auth);
    next = auth->generation + 1u;
    if (next == 0u) next = 1u;
    auth->revoked = 1;
    auth->explicit_prepared = 0;
    auth->generation = next;
    smoothaf_authorization_unlock(auth);
}

static inline void smoothaf_authorization_prepare_explicit_episode(
    struct smoothaf_authorization *auth)
{
    if (!auth) return;
    smoothaf_authorization_lock(auth);
    /* A new user arm is a legitimate new authorization boundary.  Do not
     * clear revocation while an old episode is active: STOP/OFF may have
     * invalidated that worker and the explicit marker must only authorize a
     * later terminal boundary. */
    if (!auth->episode_active) auth->revoked = 0;
    auth->episode_generation = auth->generation;
    auth->explicit_prepared = 1;
    smoothaf_authorization_unlock(auth);
}

static inline int smoothaf_authorization_begin_episode(
    struct smoothaf_authorization *auth)
{
    int admitted = 0;
    if (!auth) return 0;
    smoothaf_authorization_lock(auth);
    /* Revocation is sticky until an explicit Enable=ON recovery.  In
     * particular, STOP/OFF between the caller's gate check and this boundary
     * must not be cleared by a late episode admission. */
    if (!auth->episode_active &&
        (!auth->revoked || auth->explicit_prepared))
    {
        auth->revoked = 0;
        auth->explicit_prepared = 0;
        auth->episode_generation = auth->generation;
        auth->episode_active = 1;
        admitted = 1;
    }
    smoothaf_authorization_unlock(auth);
    return admitted;
}

static inline void smoothaf_authorization_end_episode(
    struct smoothaf_authorization *auth)
{
    if (!auth) return;
    smoothaf_authorization_lock(auth);
    auth->episode_active = 0;
    smoothaf_authorization_unlock(auth);
}

static inline int smoothaf_authorization_expired(
    const struct smoothaf_authorization *auth)
{
    int expired;
    struct smoothaf_authorization *mutable_auth =
        (struct smoothaf_authorization *)(uintptr_t)auth;
    if (!mutable_auth) return 1;
    smoothaf_authorization_lock(mutable_auth);
    expired = smoothaf_authorization_expired_unlocked(auth);
    smoothaf_authorization_unlock(mutable_auth);
    return expired;
}

/* The authorization lock protects the reservation and generation fields. The
 * caller's smoothaf_sem still serializes the surrounding production operation
 * and remains held through lens_focus(); STOP/OFF never takes smoothaf_sem.
 * The reservation is the linearization point: revocation before it prevents
 * dispatch; revocation after it classifies the accepted call as in-flight.
 * The authorization lock is never held across lens_focus(). */
static inline int smoothaf_authorization_reserve_command(
    struct smoothaf_authorization *auth,
    struct smoothaf_command_reservation *reservation)
{
    if (!auth || !reservation) return 0;
    smoothaf_authorization_lock(auth);
    if (auth->command_in_flight ||
        smoothaf_authorization_expired_unlocked(auth))
    {
        smoothaf_authorization_unlock(auth);
        return 0;
    }
    reservation->generation = auth->generation;
    reservation->accepted = 1;
    auth->command_generation = reservation->generation;
    auth->command_in_flight = 1;
    smoothaf_authorization_unlock(auth);
    return 1;
}

static inline int smoothaf_authorization_reservation_revoked(
    const struct smoothaf_authorization *auth,
    const struct smoothaf_command_reservation *reservation)
{
    int revoked;
    struct smoothaf_authorization *mutable_auth =
        (struct smoothaf_authorization *)(uintptr_t)auth;
    if (!mutable_auth || !reservation || !reservation->accepted) return 1;
    smoothaf_authorization_lock(mutable_auth);
    revoked = auth->revoked || auth->generation != reservation->generation;
    smoothaf_authorization_unlock(mutable_auth);
    return revoked;
}

static inline void smoothaf_authorization_release_command(
    struct smoothaf_authorization *auth,
    struct smoothaf_command_reservation *reservation)
{
    if (!auth || !reservation || !reservation->accepted) return;
    smoothaf_authorization_lock(auth);
    auth->command_in_flight = 0;
    auth->command_generation = 0u;
    smoothaf_authorization_unlock(auth);
    reservation->accepted = 0;
}

#endif
