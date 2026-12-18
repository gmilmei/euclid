#include "cgen_routines.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t checks;

static void expect_stream(FILE *stream, const char *expected, const char *name,
    InterfaceOutput mode)
{
    char text[4096];
    assert(!fflush(stream) && !fseek(stream, 0, SEEK_SET));
    size_t count = fread(text, 1, sizeof text - 1, stream);
    assert(!ferror(stream) && feof(stream));
    text[count] = '\0';
    if (strcmp(text, expected)) {
        fprintf(stderr, "%s (mode %d):\nexpected: %s\nactual:   %s\n", name, mode, expected, text);
        assert(!"result ABI differs");
    }
}

/* The ABI expectations are literal C parameter lists, independent of the
 * emitter's branches. Declaration/local output must not need actual storage. */
static void expect(Generator *g, const char *name, Routine *routine,
    AggregateStorage *array, ModuleInstance *module, Variable *scalar,
    const char *declaration, const char *argument, const char *local)
{
    const char *expected[] = {declaration, argument, local};
    const InterfaceOutput modes[] = {INTERFACE_DECLARATION, INTERFACE_ARGUMENT, INTERFACE_LOCAL};
    for (size_t i = 0; i < 3; i++) {
        g->functions = tmpfile(); g->out = tmpfile();
        assert(g->functions && g->out);
        bool actual = modes[i] == INTERFACE_ARGUMENT;
        cgen_emit_result_interface(g, routine, actual ? array : NULL,
            actual ? module : NULL, actual ? scalar : NULL, modes[i]);
        assert(!g->failed);
        expect_stream(g->functions, i == 0 ? expected[i] : "", name, modes[i]);
        expect_stream(g->out, i == 0 ? "" : expected[i], name, modes[i]);
        fclose(g->functions); fclose(g->out);
        checks++;
    }
}

int main(void)
{
    SemanticContext context = {0};
    Generator g = {.context = &context};
    AggregateStorage formal = {.id = 11, .layout.element = {.kind = TYPE_INTEGER}};
    AggregateStorage actual = {.id = 22, .memory_scope = 33, .layout.element = {.kind = TYPE_INTEGER}};
    Routine routine = {0};
    Variable result = {.id = 11, .type.kind = TYPE_INTEGER};
    expect(&g, "no result", &routine, NULL, NULL, NULL, "", "", "");
    routine.result = &result; routine.result_type.kind = TYPE_INTEGER;
    routine.result_passing = RESULT_SCALAR;
    expect(&g, "plain scalar", &routine, NULL, NULL, NULL, "", "", "");
    routine = (Routine){.array_result = &formal, .result_passing = RESULT_NATIVE_AGGREGATE};
    expect(&g, "native array", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11", "euc_a_22", "euc_a_11");
    formal.record_type = 11;
    expect(&g, "native record descriptor", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11, EucMemoryScope *euc_type_owner_11, const EucRecordType **euc_type_out_11",
        "euc_a_22, &euc_memory_33, &euc_type_22",
        "euc_a_11, euc_type_owner_11, euc_type_out_11");
    formal.record_type = 0;
    routine.result_passing = RESULT_DESCRIBED_AGGREGATE;
    expect(&g, "described aggregate", &routine, &actual, NULL, NULL,
        "EucRecordValue *euc_result_out_11, EucMemoryScope *euc_type_owner_11",
        "&euc_result_22, &euc_memory_33", "&euc_storage_11, euc_type_owner_11");
    routine.result_passing = RESULT_DYNAMIC_AGGREGATE;
    ArrayLayout formal_child = {.dynamic = true, .runtime_id = 45};
    ArrayLayout actual_child = {.dynamic = true, .runtime_id = 55};
    formal.layout.dynamic = actual.layout.dynamic = true;
    formal.layout.runtime_id = 44; actual.layout.runtime_id = 54;
    formal.layout.child = &formal_child; actual.layout.child = &actual_child;
    expect(&g, "two dynamic dimensions", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11, bool *euc_ai_11, EucArrayDimension euc_shape_44, EucArrayDimension euc_shape_45",
        "euc_a_22, euc_ai_22, euc_shape_54, euc_shape_55",
        "euc_a_11, euc_ai_11, euc_shape_44, euc_shape_45");
    formal.record_type = 11;
    expect(&g, "dynamic flags precede descriptor and dimensions", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11, bool *euc_ai_11, EucMemoryScope *euc_type_owner_11, const EucRecordType **euc_type_out_11, "
        "EucArrayDimension euc_shape_44, EucArrayDimension euc_shape_45",
        "euc_a_22, euc_ai_22, &euc_memory_33, &euc_type_22, euc_shape_54, euc_shape_55",
        "euc_a_11, euc_ai_11, euc_type_owner_11, euc_type_out_11, euc_shape_44, euc_shape_45");
    formal.record_type = 0;
    formal.layout.child = actual.layout.child = NULL;
    formal.layout.dynamic = actual.layout.dynamic = false;
    AstNode module_type = {.kind = AST_MODULE_TYPE};
    ModuleNamespace namespace = {.id = 8, .type = &module_type, .native_name = "EucModule_8"};
    g.modules = &namespace;
    formal.layout.element = (ExpressionType){.kind = TYPE_OTHER, .identity = &module_type};
    routine.result_passing = RESULT_NATIVE_AGGREGATE;
    expect(&g, "module element owner", &routine, &actual, NULL, NULL,
        "EucModule_8 *euc_a_11, EucMemoryScope *euc_type_owner_11",
        "euc_a_22, &euc_memory_33", "euc_a_11, euc_type_owner_11");
    formal.layout.element = (ExpressionType){.kind = TYPE_INTEGER};
    TypeValue formal_binding = {.id = 62, .type.kind = TYPE_ARRAY};
    TypeValue formal_value = {.id = 61, .type.kind = TYPE_INTEGER, .next = &formal_binding};
    TypeValue actual_binding = {.id = 72, .shared_binding = 82, .type.kind = TYPE_ARRAY};
    TypeValue actual_value = {.id = 71, .type.kind = TYPE_INTEGER, .next = &actual_binding};
    formal.types = &formal_value; actual.types = &actual_value;
    expect(&g, "frozen profile inputs", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11, int64_t euc_t_61, EucRecordValue euc_t_62, EucSharedBinding *euc_binding_62",
        "euc_a_22, euc_t_71, euc_t_72, euc_binding_82",
        "euc_a_11, euc_t_61, euc_t_62, euc_binding_62");
    assert(formal_binding.shared_binding == 62);
    routine.result_passing = RESULT_DESCRIBED_AGGREGATE;
    expect(&g, "described storage precedes frozen profile", &routine, &actual, NULL, NULL,
        "EucRecordValue *euc_result_out_11, EucMemoryScope *euc_type_owner_11, "
        "int64_t euc_t_61, EucRecordValue euc_t_62, EucSharedBinding *euc_binding_62",
        "&euc_result_22, &euc_memory_33, euc_t_71, euc_t_72, euc_binding_82",
        "&euc_storage_11, euc_type_owner_11, euc_t_61, euc_t_62, euc_binding_62");
    routine.result_passing = RESULT_NATIVE_AGGREGATE;
    formal.types = NULL;
    expect(&g, "inherited inputs omit extra ABI slots", &routine, &actual, NULL, NULL,
        "int64_t *euc_a_11", "euc_a_22", "euc_a_11");
    ModuleInstance formal_module = {.id = 11, .module = &namespace, .result = true};
    ModuleInstance actual_module = {.id = 22, .module = &namespace, .reference = true};
    routine = (Routine){.module_result = &formal_module, .result_passing = RESULT_MODULE};
    expect(&g, "module result", &routine, NULL, &actual_module, NULL,
        "EucModule_8 *euc_m_11", "euc_m_22", "euc_m_11");
    Variable formal_bound = {.id = 61, .type.kind = TYPE_INTEGER};
    Variable actual_bound = {.id = 71, .type.kind = TYPE_INTEGER};
    Variable formal_input = {.id = 62}, actual_input = {.id = 72};
    TypeValue formal_hold = {.implicit = &formal_input, .profile_binding = true};
    TypeValue actual_hold = {.implicit = &actual_input, .profile_binding = true};
    ScalarBindingBounds formal_profile = {.values = {&formal_bound, NULL}, .types = &formal_hold};
    ScalarBindingBounds actual_profile = {.values = {&actual_bound, NULL}, .types = &actual_hold, .memory_scope = 33};
    result.binding_bounds = &formal_profile;
    Variable scalar = {.id = 22, .binding_bounds = &actual_profile};
    routine = (Routine){.result = &result, .result_type.kind = TYPE_INTEGER, .result_passing = RESULT_SCALAR};
    formal_profile.types = actual_profile.types = NULL;
    expect(&g, "scalar bounds without owner", &routine, NULL, NULL, &scalar,
        "int64_t *euc_scalar_out_61", "&euc_v_71", "euc_scalar_out_61");
    formal_profile.types = &formal_hold; actual_profile.types = &actual_hold;
    expect(&g, "scalar profile with owned input", &routine, NULL, NULL, &scalar,
        "EucMemoryScope *euc_profile_owner_11, int64_t *euc_scalar_out_61, EucSharedBindingHold **euc_scalar_hold_out_62",
        "&euc_memory_33, &euc_v_71, &euc_context_72",
        "euc_profile_owner_11, euc_scalar_out_61, euc_scalar_hold_out_62");
    AstNode computed_collection = {.kind = AST_APPLY};
    routine.result_type = (ExpressionType){.kind = TYPE_POINTER, .collection = &computed_collection};
    result.binding_bounds = NULL;
    expect(&g, "pointer context", &routine, NULL, NULL, &scalar,
        "const EucCollection **euc_pointer_out_11, EucSharedBinding **euc_pointer_context_out_11",
        "&euc_pointer_collection_22, &euc_binding_22",
        "euc_pointer_out_11, euc_pointer_context_out_11");
    result.binding_bounds = &formal_profile;
    expect(&g, "pointer context precedes scalar profile", &routine, NULL, NULL, &scalar,
        "const EucCollection **euc_pointer_out_11, EucSharedBinding **euc_pointer_context_out_11, "
        "EucMemoryScope *euc_profile_owner_11, int64_t *euc_scalar_out_61, EucSharedBindingHold **euc_scalar_hold_out_62",
        "&euc_pointer_collection_22, &euc_binding_22, &euc_memory_33, &euc_v_71, &euc_context_72",
        "euc_pointer_out_11, euc_pointer_context_out_11, euc_profile_owner_11, euc_scalar_out_61, euc_scalar_hold_out_62");
    printf("%zu result interface ABI checks passed\n", checks);
    return 0;
}
