#include "euclid_runtime.h"
#include <assert.h>

#define HERE "invariant-runtime.euc", 17, 9

static const char *expected_phase = "after assignment";

static void count_check(void *instance, const char *file, size_t line, size_t column, const char *phase)
{
    assert(!strcmp(file, "invariant-runtime.euc") && line == 17 && column == 9);
    assert(!strcmp(phase, expected_phase));
    (*(unsigned *)instance)++;
}

static void shared_paths(void)
{
    unsigned a = 0, b = 0, c = 0;
    EucInvariant ca = {count_check, &a}, cb = {count_check, &b}, cc = {count_check, &c};
    EucInvariantBinding first = {.source = ca, .owner = cb};
    EucInvariantBinding second = {.source = ca, .owner = cc};
    EucInvariantBinding paths = {
        .source = {euc_invariant_binding_check, &first},
        .owner = {euc_invariant_binding_check, &second}};
    euc_invariant_check((EucInvariant){euc_invariant_binding_check, &paths}, HERE);
    assert(a == EUC_CHECKS && b == EUC_CHECKS && c == EUC_CHECKS);
}

static void active_owner_exception(void)
{
    unsigned a = 0, b = 0;
    EucInvariant ca = {count_check, &a}, cb = {count_check, &b};
    EucInvariantBinding first = {.source = ca, .owner = cb};
    EucInvariantBinding repeated = {.source = {euc_invariant_binding_check, &first}, .owner = ca};
    euc_invariant_check_except((EucInvariant){euc_invariant_binding_check, &repeated}, ca, HERE);
    assert(a == 0 && b == EUC_CHECKS);
}

static void empty_and_repeated_checks(void)
{
    unsigned a = 0;
    EucInvariant ca = {count_check, &a};
    EucInvariantBinding repeated = {.source = ca, .owner = ca};
    euc_invariant_check((EucInvariant){0}, HERE);
    euc_invariant_check_except((EucInvariant){0}, ca, HERE);
    expected_phase = "test phase";
    euc_invariant_binding_check(&repeated, HERE, expected_phase);
    assert(a == EUC_CHECKS);
    expected_phase = "after assignment";
}

int main(void)
{
    shared_paths();
    active_owner_exception();
    empty_and_repeated_checks();
    puts("3 invariant runtime tests, 0 failures");
    return 0;
}
