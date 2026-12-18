#include "cgen_modules.h"
#include "cgen_module_frames.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct TestContext {
    ModuleNamespace module;
    AstNode type, declaration, name;
} TestContext;

static TestContext *contexts(size_t count, Symbol *symbols)
{
    TestContext *nodes = calloc(count, sizeof(*nodes));
    assert(nodes);
    for (size_t i = 0; i < count; i++) {
        nodes[i].type.kind = AST_MODULE_TYPE;
        nodes[i].name.symbol = symbols ? &symbols[i] : NULL;
        nodes[i].declaration = (AstNode){.kind = AST_TYPE_DECL,
            .as.declaration = {.names = &nodes[i].name, .type = &nodes[i].type}};
        nodes[i].module.type = &nodes[i].type;
        nodes[i].module.declaration = &nodes[i].declaration;
        if (i + 1 < count)
            nodes[i].module.definition_owner_namespace = &nodes[i + 1].module;
    }
    return nodes;
}

static void long_contract_chains(Generator *g)
{
    const size_t lengths[] = {127, 128, 129, 513, 1025};
    Symbol formal = {.kind = SYMBOL_PARAMETER};
    AstNode name = {.kind = AST_NAME, .symbol = &formal};
    AstNode argument = {.kind = AST_CONST_DECL, .as.declaration = {.names = &name}};
    Symbol identity_formal = {.kind = SYMBOL_TYPE};
    Symbol alias = {.kind = SYMBOL_TYPE, .projection_origin = &identity_formal};
    DefinitionKey identity = {.prototype = &alias};
    for (size_t k = 0; k < sizeof lengths / sizeof *lengths; k++) {
        size_t count = lengths[k];
        TestContext *nodes = contexts(count, NULL);
        nodes[count - 1].type.type_arguments = &argument;
        assert(cgen_module_contract_context(g, &nodes[0].module, &formal) == &nodes[count - 1].module);
        nodes[count - 1].type.type_arguments = NULL;
        nodes[count - 1].module.definition_key = &identity;
        assert(cgen_module_contract_context(g, &nodes[0].module, &identity_formal) == &nodes[count - 1].module);
        for (size_t i = 0; i < count; i++) {
            nodes[i].module.qualifier_namespace = nodes[i].module.definition_owner_namespace;
            nodes[i].module.definition_owner_namespace = NULL;
        }
        assert(cgen_module_contract_context(g, &nodes[0].module, &identity_formal) == &nodes[count - 1].module);
        nodes[count - 1].module.definition_key = NULL;
        assert(!cgen_module_contract_context(g, &nodes[0].module, &identity_formal));
        free(nodes);
    }
}

static void qualifier_precedence(Generator *g)
{
    enum { LENGTH = 513 };
    TestContext *nodes = contexts(LENGTH, NULL);
    TestContext *other = contexts(1, NULL);
    Symbol formal = {.kind = SYMBOL_TYPE};
    DefinitionKey identity = {.prototype = &formal};
    nodes[0].module.qualifier_namespace = nodes[0].module.definition_owner_namespace;
    nodes[0].module.definition_owner_namespace = &other[0].module;
    nodes[LENGTH - 1].module.definition_key = &identity;
    other[0].module.definition_key = &identity;
    /* The full qualifier ancestry wins over the nearer declaring owner. */
    assert(cgen_module_contract_context(g, &nodes[0].module, &formal) == &nodes[LENGTH - 1].module);
    nodes[0].module.definition_key = &identity;
    assert(cgen_module_contract_context(g, &nodes[0].module, &formal) == &nodes[0].module);
    free(other); free(nodes);
}

static void shared_and_cyclic_contexts(Generator *g)
{
    enum { LENGTH = 513 };
    TestContext *nodes = contexts(LENGTH, NULL);
    TestContext *target = contexts(1, NULL);
    Symbol formal = {.kind = SYMBOL_TYPE};
    DefinitionKey identity = {.prototype = &formal};
    /* A shared DAG must not expand into exponentially many paths. */
    for (size_t i = 0; i + 2 < LENGTH; i++)
        nodes[i].module.qualifier_namespace = &nodes[i + 2].module;
    assert(!cgen_module_contract_context(g, &nodes[0].module, &formal));
    target[0].module.definition_key = &identity;
    nodes[LENGTH - 1].module.definition_owner_namespace = &target[0].module;
    assert(cgen_module_contract_context(g, &nodes[0].module, &formal) == &target[0].module);
    /* A qualifier cycle must neither hide its declaring input nor hang. */
    nodes[LENGTH - 1].module.qualifier_namespace = &nodes[0].module;
    assert(cgen_module_contract_context(g, &nodes[0].module, &formal) == &target[0].module);
    target[0].module.definition_key = NULL;
    assert(!cgen_module_contract_context(g, &nodes[0].module, &formal));
    assert(!cgen_module_contract_context(g, NULL, &formal));
    free(target); free(nodes);
}

static void declaring_type_identity(void)
{
    enum { LENGTH = 1025 };
    Symbol *symbols = calloc(LENGTH, sizeof(*symbols));
    assert(symbols);
    TestContext *left = contexts(LENGTH, symbols), *right = contexts(LENGTH, symbols);
    assert(cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    Symbol different = {0}, alias = {.projection_origin = &symbols[700]};
    right[700].name.symbol = &different;
    assert(!cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    right[700].name.symbol = &alias;
    assert(cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    left[700].name.symbol = right[700].name.symbol = NULL;
    assert(!cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    left[700].name.symbol = &symbols[700]; right[700].name.symbol = &alias;
    right[LENGTH - 2].module.definition_owner_namespace = NULL;
    assert(!cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    right[LENGTH - 2].module.definition_owner_namespace = &right[LENGTH - 1].module;
    left[LENGTH - 1].module.definition_owner_namespace = &left[1].module;
    right[LENGTH - 1].module.definition_owner_namespace = &right[1].module;
    assert(!cgen_module_declaring_types_equal(&left[0].module, &right[0].module));
    free(left); free(right); free(symbols);
}

int main(void)
{
    SemanticContext context = {0};
    diagnostics_init(&context.diagnostics, stderr);
    Generator generator = {.context = &context};
    long_contract_chains(&generator);
    qualifier_precedence(&generator);
    shared_and_cyclic_contexts(&generator);
    declaring_type_identity();
    assert(!generator.failed && !context.diagnostics.errors);
    puts("4 module context tests, 0 failures");
    return 0;
}
