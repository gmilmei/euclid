#include "legality_evaluations.h"

static LegalityId invalid(LegalityDocument *document, SourceSpan site, const char *message)
{
    if (!site.file_name && document->provenance) site = document->provenance->site;
    if (!document->failed && document->diagnostics)
        diagnostic_emit(document->diagnostics, DIAGNOSTIC_ERROR, site, "%s", message);
    document->failed = true;
    return LEGALITY_NONE;
}

LegalityId legality_execution_scope(LegalityDocument *document,
    LegalityId parent, LegalityExecutionKind kind, Scope *lexical_scope, SourceSpan site)
{
    static const char *const kinds[] = {"program", "module_instance",
        "routine_invocation", "loop_iteration", "block_entry"};
    if (document->failed) return LEGALITY_NONE;
    if (!lexical_scope || document->provenance || (unsigned)kind >= sizeof kinds / sizeof *kinds)
        return invalid(document, site, "invalid or already bound legality execution scope");
    LegalityId result = legality_scope(document, parent, kinds[kind],
        semantic_checking_enabled(lexical_scope), site);
    if (result != LEGALITY_NONE) document->scopes[result].lexical_origin = lexical_scope;
    return result;
}

LegalityId legality_evaluate(LegalityDocument *document,
    LegalityId scope, LegalityId predecessor, LegalityId guard,
    LegalityEvaluationSite site, const LegalityId *inputs, size_t count)
{
    if (document->failed) return LEGALITY_NONE;
    SourceSpan source = site.syntax ? site.syntax->span : (SourceSpan){0};
    if (!site.syntax || !site.syntax->scope || document->provenance)
        return invalid(document, source, "invalid or already bound legality evaluation site");
    LegalityId result = legality_event(document, scope, predecessor, guard, site.phase, source);
    if (result == LEGALITY_NONE || !legality_event_producer(document, result, site.kind,
        LEGALITY_NONE, LEGALITY_NONE, LEGALITY_NONE, inputs, count)) return LEGALITY_NONE;
    document->events[result].syntax_origin = site.syntax;
    document->events[result].lexical_origin = site.syntax->scope;
    document->events[result].symbol_origin = site.subject;
    return result;
}

bool legality_evaluations_bind(LegalityDocument *document, const LegalityProgram *program)
{
    if (document->failed) return false;
    if (!program || !program->collected || program->failed ||
        (document->provenance && document->provenance != program)) {
        invalid(document, program ? program->site : (SourceSpan){0},
            "inconsistent program identity map in legality evaluation");
        return false;
    }
    document->provenance = program;
    for (size_t i = 0; i < document->scope_count; i++) {
        LegalityScope *scope = &document->scopes[i];
        if (!scope->lexical_origin) continue;
        scope->lexical_scope = legality_program_scope(program, scope->lexical_origin);
        if (scope->lexical_scope == LEGALITY_NONE) {
            invalid(document, scope->source, "unknown lexical scope in legality evaluation");
            return false;
        }
    }
    for (size_t i = 0; i < document->event_count; i++) {
        LegalityEvent *event = &document->events[i];
        if (!event->syntax_origin) continue;
        event->syntax = legality_program_syntax(program, event->syntax_origin);
        event->lexical_scope = legality_program_scope(program, event->lexical_origin);
        event->symbol = legality_program_symbol(program, event->symbol_origin);
        if (event->syntax == LEGALITY_NONE || event->lexical_scope == LEGALITY_NONE ||
            (event->symbol_origin && event->symbol == LEGALITY_NONE)) {
            invalid(document, event->source, "unknown syntax or resolved identity in legality evaluation");
            return false;
        }
    }
    return true;
}
