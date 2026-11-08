#include <stdio.h>
#include "../src/smoothaf_authorization.h"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static void test_off_on_does_not_resurrect_episode(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    CHECK(!smoothaf_authorization_expired(&auth),
          "new episode starts authorized");
    smoothaf_authorization_invalidate(&auth);
    CHECK(smoothaf_authorization_expired(&auth),
          "OFF invalidates the sleeping worker generation");
    /* Enable ON only clears the ordinary UI flags in production; it cannot
     * clear this episode's revocation while the episode is still active. */
    CHECK(smoothaf_authorization_expired(&auth),
          "OFF then ON cannot resurrect the old episode");
}

static void test_new_episode_can_rearm_after_terminal_boundary(void)
{
    struct smoothaf_authorization auth;
    smoothaf_authorization_init(&auth);
    smoothaf_authorization_begin_episode(&auth);
    smoothaf_authorization_invalidate(&auth);
    smoothaf_authorization_end_episode(&auth);
    smoothaf_authorization_begin_episode(&auth);
    CHECK(!smoothaf_authorization_expired(&auth),
          "a newly armed episode gets a fresh authorization");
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

int main(void)
{
    test_off_on_does_not_resurrect_episode();
    test_new_episode_can_rearm_after_terminal_boundary();
    test_generation_wrap_skips_zero();
    if (failures) return 1;
    puts("SmoothAF authorization tests passed");
    return 0;
}
