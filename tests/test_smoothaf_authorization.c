#include <stdio.h>
#include "../src/smoothaf_authorization.h"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static void test_off_on_does_not_resurrect_episode(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    CHECK(!smoothaf_authorization_expired(&auth), "new episode starts authorized");
    CHECK(auth.episode_active, "admission publishes active ownership");
    smoothaf_authorization_invalidate(&auth);
    CHECK(smoothaf_authorization_expired(&auth), "OFF invalidates sleeping worker generation");
    CHECK(smoothaf_authorization_expired(&auth), "OFF then ON cannot resurrect old episode");
}

static void test_new_episode_can_rearm_after_terminal_boundary(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    smoothaf_authorization_end_episode(&auth);
    smoothaf_authorization_prepare_explicit_episode(&auth);
    CHECK(smoothaf_authorization_begin_episode(&auth),
          "explicit recovery admits a fresh episode");
    CHECK(!smoothaf_authorization_expired(&auth), "newly armed episode gets fresh authorization");
}

static void test_generation_wrap_skips_zero(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    auth.generation = UINT32_MAX;
    smoothaf_authorization_begin_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    CHECK(auth.generation == 1u && smoothaf_authorization_expired(&auth),
          "generation wrap remains invalid and never uses zero");
}

static void test_reservation_linearizes_dispatch(void)
{
    struct smoothaf_authorization auth;
    struct smoothaf_command_reservation reservation = {0};
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    CHECK(smoothaf_authorization_reserve_command(&auth, &reservation),
          "authorized command reserves before dispatch");
    smoothaf_authorization_invalidate(&auth);
    CHECK(smoothaf_authorization_reservation_revoked(&auth, &reservation),
          "STOP revokes a reserved in-flight command generation");
    CHECK(auth.command_in_flight, "reservation remains in-flight until physical return");
    smoothaf_authorization_release_command(&auth, &reservation);
    CHECK(!auth.command_in_flight && !reservation.accepted,
          "physical return releases the short reservation");
}

static void test_revocation_before_reservation_blocks_dispatch(void)
{
    struct smoothaf_authorization auth;
    struct smoothaf_command_reservation reservation = {0};
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    CHECK(!smoothaf_authorization_reserve_command(&auth, &reservation),
          "STOP before reservation prevents new lens dispatch");
}

static void test_admission_race_after_stop_cannot_reauthorize(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_prepare_explicit_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    CHECK(!smoothaf_authorization_begin_episode(&auth),
          "STOP between gate check and admission blocks the late episode");
    CHECK(!auth.episode_active && auth.revoked,
          "raced admission leaves ownership inactive and revocation sticky");
}

static void test_fast_off_on_cannot_rearm_before_worker_tick(void)
{
    struct smoothaf_authorization auth;
    struct smoothaf_command_reservation reservation = {0};
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    /* Model OFF->ON before the worker observes the boundary: the old active
     * episode remains revoked and cannot reserve a second physical command. */
    smoothaf_authorization_begin_episode(&auth);
    CHECK(smoothaf_authorization_expired(&auth),
          "fast OFF->ON does not clear active episode revocation");
    CHECK(!smoothaf_authorization_reserve_command(&auth, &reservation),
          "fast OFF->ON cannot dispatch before worker cleanup");
    smoothaf_authorization_end_episode(&auth);
    smoothaf_authorization_prepare_explicit_episode(&auth);
    CHECK(smoothaf_authorization_begin_episode(&auth),
          "explicit recovery admits a fresh command generation");
    CHECK(smoothaf_authorization_reserve_command(&auth, &reservation),
          "a terminal boundary permits a fresh authorization");
    smoothaf_authorization_release_command(&auth, &reservation);
}

int main(void)
{
    test_off_on_does_not_resurrect_episode();
    test_new_episode_can_rearm_after_terminal_boundary();
    test_generation_wrap_skips_zero();
    test_reservation_linearizes_dispatch();
    test_revocation_before_reservation_blocks_dispatch();
    test_admission_race_after_stop_cannot_reauthorize();
    test_fast_off_on_cannot_rearm_before_worker_tick();
    if (failures) return 1;
    puts("SmoothAF authorization tests passed");
    return 0;
}
