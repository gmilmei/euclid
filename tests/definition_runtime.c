#include "euclid_runtime.h"
#include <assert.h>

#define HERE "local \"é.euc", 7, 11

static uint64_t activate(void)
{
    return euc_definition_identity(HERE);
}

static void repeated_declarations(void)
{
    uint64_t keys[128];
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
        keys[i] = i % 2 ? activate() : euc_definition_identity(HERE);
        assert(keys[i]);
        for (size_t j = 0; j < i; j++) assert(keys[i] != keys[j]);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "mismatch")) {
        euc_definition_mismatch(HERE, "Box", "definition.euc", 2, 6);
        return 0;
    }
    repeated_declarations();
    puts("1 definition identity runtime test, 0 failures");
    return 0;
}
