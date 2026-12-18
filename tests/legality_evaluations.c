#include "legality_evaluations.h"
#include <assert.h>
#include <stdlib.h>

static bool named(const AstNode *node, const char *name)
{
    return node && node->kind == AST_NAME && strcmp(node->as.text.data, name) == 0;
}

static LegalityId evaluated(LegalityDocument *document,
    LegalityId scope, LegalityId previous, LegalityId guard,
    const AstNode *syntax, const Symbol *subject, LegalityProducerKind kind,
    const LegalityId *inputs, size_t count)
{
    return legality_evaluate(document, scope, previous, guard,
        (LegalityEvaluationSite){syntax, subject, kind, "after_evaluation"}, inputs, count);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    ProgramContext program; program_context_init(&program, stderr);
    SemanticContext semantic = {0};
    LegalityProgram provenance; legality_program_init(&provenance, &program.diagnostics);
    LegalityDocument document; legality_document_init(&document, &program.diagnostics);
    bool ok = program_load(&program, argv[1]) != NULL;
    if (ok) ok = semantic_init(&semantic, stderr);
    if (ok) ok = semantic_check_ast(&semantic, program.program);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (ok) ok = semantic_check_expressions(&semantic);
    if (!ok) goto cleanup;

    const AstNode *call = NULL, *array = NULL, *guard_node = NULL;
    for (const AstNode *node = program.ast.nodes; node; node = node->next_allocated) {
        if (node->kind == AST_APPLY && named(node->as.apply.callee, "NextIndex")) call = node;
        if (node->kind == AST_APPLY && named(node->as.apply.callee, "values")) array = node;
        if (node->kind == AST_BRANCH && named(node->as.branch.condition, "take"))
            guard_node = node->as.branch.condition;
    }
    assert(call && array && guard_node);
    const AstNode *argument = call->as.apply.arguments;
    assert(named(argument, "input"));
    Scope *routine = guard_node->scope;
    while (routine && routine->kind != SCOPE_ROUTINE) routine = routine->parent;
    assert(routine);
    LegalityId scope = legality_execution_scope(&document, LEGALITY_NONE,
        LEGALITY_ROUTINE_INVOCATION, routine, guard_node->span);
    LegalityId yes = legality_boolean(&document, true, guard_node->span);
    LegalityId event = evaluated(&document, scope, LEGALITY_NONE, yes,
        guard_node, guard_node->symbol, LEGALITY_READ, NULL, 0);
    LegalityId take = legality_binding_value(&document, legality_capture(&document, event, LEGALITY_BOOLEAN));
    event = evaluated(&document, scope, event, take,
        argument, argument->symbol, LEGALITY_READ, NULL, 0);
    LegalityId input = legality_binding_value(&document, legality_capture(&document, event, LEGALITY_INTEGER));
    event = evaluated(&document, scope, event, take,
        call, call->as.apply.callee->symbol, LEGALITY_CALL, &input, 1);
    LegalityId index = legality_binding_value(&document, legality_capture(&document, event, LEGALITY_INTEGER));
    event = evaluated(&document, scope, event, take,
        call, NULL, LEGALITY_SNAPSHOT, &index, 1);
    LegalityId saved = legality_binding_value(&document, legality_stored_capture(&document, event));
    LegalityId lower = legality_integer(&document, 1, false, array->span);
    LegalityId upper = legality_integer(&document, 2, false, array->span);
    LegalityId bounds = legality_range_contains(&document, (LegalityRangeValues){saved, lower, upper}, array->span);
    LegalityId bounds_inputs[] = {saved, lower, upper};
    event = legality_evaluate(&document, scope, event, take,
        (LegalityEvaluationSite){array, array->as.apply.callee->symbol, LEGALITY_CHECK,
            "before_index_use"}, bounds_inputs, 3);
    assert(legality_require(&document, "D05", false, event, bounds));
    LegalityId guarded[] = {take, bounds};
    LegalityId in_bounds = legality_operation(&document, LEGALITY_AND, guarded, 2, array->span);
    event = evaluated(&document, scope, event, in_bounds,
        array, array->as.apply.callee->symbol, LEGALITY_LOCATION_OF, &saved, 1);
    LegalityId location = legality_binding_value(&document, legality_capture(&document, event, LEGALITY_LOCATION));
    LegalityId initialized = legality_operation(&document, LEGALITY_INITIALIZED, &location, 1, array->span);
    assert(legality_require(&document, "D01", false, event, initialized));
    event = evaluated(&document, scope, event, in_bounds,
        array, array->as.apply.callee->symbol, LEGALITY_TYPE_CONTEXT, &location, 1);
    LegalityId type = legality_binding_value(&document, legality_capture(&document, event, LEGALITY_TYPE));
    event = evaluated(&document, scope, event, in_bounds,
        array, NULL, LEGALITY_SNAPSHOT, &type, 1);
    assert(legality_stored_capture(&document, event) != LEGALITY_NONE);

    FILE *pending = tmpfile(); assert(pending);
    assert(!legality_write_members(&document, pending) && ftell(pending) == 0);
    fclose(pending);
    ok = legality_program_collect(&provenance, &program, &semantic);
    if (ok) ok = legality_evaluations_bind(&document, &provenance);
    if (!ok) goto cleanup;

    /* A copied map has the same numeric IDs but is not this document's map. */
    FILE *messages = tmpfile(), *output = tmpfile(); assert(messages && output);
    Diagnostics diagnostics; diagnostics_init(&diagnostics, messages);
    LegalityProgram other = provenance;
    LegalityDocument invalid; legality_document_init(&invalid, &diagnostics);
    assert(legality_execution_scope(&invalid, LEGALITY_NONE,
        LEGALITY_ROUTINE_INVOCATION, routine, call->span) != LEGALITY_NONE);
    assert(legality_evaluations_bind(&invalid, &provenance));
    assert(!legality_evaluations_bind(&invalid, &other));
    assert(invalid.failed && diagnostics.errors == 1);
    rewind(messages);
    char line[4096]; assert(fgets(line, sizeof line, messages));
    assert(strstr(line, "inconsistent program identity map"));
    assert(!legality_write_members(&invalid, output) && ftell(output) == 0);
    legality_document_destroy(&invalid);
    diagnostics_init(&diagnostics, messages);
    legality_document_init(&invalid, &diagnostics);
    AstNode unregistered = *call;
    LegalityId valid_guard = legality_boolean(&invalid, true, call->span);
    LegalityId valid_scope = legality_execution_scope(&invalid, LEGALITY_NONE,
        LEGALITY_ROUTINE_INVOCATION, routine, call->span);
    assert(evaluated(&invalid, valid_scope, LEGALITY_NONE,
        valid_guard, &unregistered, NULL, LEGALITY_CALL, NULL, 0) != LEGALITY_NONE);
    assert(!legality_evaluations_bind(&invalid, &provenance));
    assert(invalid.failed && diagnostics.errors == 1);
    assert(!legality_write_members(&invalid, output) && ftell(output) == 0);
    legality_document_destroy(&invalid);
    fclose(messages); fclose(output);

    assert(!document.failed);
    /* This harness describes selected transitions, not a complete export. */
    fputs("{\"example_only\":true,\"complete\":false,", stdout);
    ok = legality_program_write_members(&provenance, stdout);
    if (ok) {
        fputc(',', stdout);
        ok = legality_write_members(&document, stdout);
    }
    fputs("}\n", stdout);
cleanup:
    legality_document_destroy(&document);
    legality_program_destroy(&provenance);
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    return ok ? 0 : 1;
}
