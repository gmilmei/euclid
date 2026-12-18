#include "cgen_internal.h"

static size_t frame_key(const Generator *g)
{
    if (!g->current) return 0;
    return g->current_variant ? g->current_variant->id : g->current->id;
}

static void rejected(Generator *g, AstNode *site, size_t errors, const char *message)
{
    if (g->context->diagnostics.errors != errors) { g->failed = true; return; }
    AstNode reported = {.span = site->span};
    if (!reported.span.file_name || reported.span.file_name[0] == '<' ||
        !reported.span.start.line || reported.span.file_name == cgen_native_callback_location) {
        if (g->native_callback_source.file_name && g->native_callback_source.start.line)
            reported.span = g->native_callback_source;
        else if (g->context->program) reported.span = g->context->program->span;
    }
    cgen_error(g, &reported, message);
}

void cgen_observe_scalar(Generator *g, AstNode *site, ExpressionType type,
    size_t value, bool is_unsigned, bool discarded)
{
    if (g->failed || !g->observer || !g->observer->scalar_evaluation ||
        g->metadata_replay || !value) return;
    if (type.kind != TYPE_BOOLEAN && type.kind != TYPE_INTEGER &&
        type.kind != TYPE_ENUM && type.kind != TYPE_CHAR) return;
    CgenScalarEvaluation evaluation = {.site = site,
        .routine = g->current ? g->current->symbol : NULL,
        .variant = g->current_variant ? g->current_variant->id : 0,
        .frame = frame_key(g),
        .type = type, .result = {.temporary = value, .is_unsigned = is_unsigned},
        .discarded = discarded};
    size_t errors = g->context->diagnostics.errors;
    if (!g->observer->scalar_evaluation(g->observer->user, &evaluation))
        rejected(g, site, errors, "cannot record generated scalar evaluation");
}

void cgen_observe_range(Generator *g, AstNode *site, AstNode *domain,
    CgenScalarOperand value, CgenScalarOperand lower, CgenScalarOperand upper,
    CgenRangePurpose purpose)
{
    if (g->failed || !g->observer || !g->observer->scalar_range || g->metadata_replay) return;
    CgenScalarRange range = {.site = site, .domain = domain,
        .routine = g->current ? g->current->symbol : NULL,
        .variant = g->current_variant ? g->current_variant->id : 0,
        .frame = frame_key(g),
        .value = value, .lower = lower, .upper = upper, .purpose = purpose};
    size_t errors = g->context->diagnostics.errors;
    if (!g->observer->scalar_range(g->observer->user, &range))
        rejected(g, site, errors, "cannot record generated scalar range check");
}

void cgen_observe_control(Generator *g, AstNode *site, CgenControlKind kind,
    size_t condition, bool positive)
{
    if (g->failed || !g->observer || !g->observer->control || g->metadata_replay) return;
    CgenControl control = {.site = site, .routine = g->current ? g->current->symbol : NULL,
        .variant = g->current_variant ? g->current_variant->id : 0,
        .frame = frame_key(g),
        .condition = condition, .kind = kind, .positive = positive};
    size_t errors = g->context->diagnostics.errors;
    if (!g->observer->control(g->observer->user, &control))
        rejected(g, site, errors, "cannot record generated control flow");
}
