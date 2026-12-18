#include "legality_report.h"
#include "cgen_observer.h"
#include "legality.h"
#include "worklist.h"
#include <inttypes.h>
#include <stdlib.h>

typedef struct ReportSource {
    const char *path, *bytes;
    size_t length;
} ReportSource;
typedef struct ControlFrame {
    CgenControlKind kind;
    LegalityId outer, remaining, condition;
    bool branch;
} ControlFrame;
typedef struct ReportFrame {
    bool ready;
    LegalityId guard;
    ControlFrame *stack;
    size_t count, capacity;
} ReportFrame;
typedef struct BooleanResult {
    bool seen, bound, exact;
    size_t frame;
    SourceSpan source;
    LegalityId expression;
} BooleanResult;
typedef struct ReportCheck {
    LegalityId event, condition, guard, operands[3];
    const char *rule;
    bool exact, local_guard;
    bool unsigned_words[3];
} ReportCheck;
typedef struct Report {
    const ProgramContext *program;
    SemanticContext *semantic;
    LegalityDocument document;
    ReportSource *sources;
    size_t source_count, source_capacity;
    ReportFrame *frames;
    size_t frame_count, frame_capacity;
    BooleanResult *booleans;
    size_t boolean_count, boolean_capacity;
    ReportCheck *checks;
    size_t check_count, check_capacity;
} Report;

static bool fail(Report *report, SourceSpan source, const char *message)
{
    if (!report->document.failed)
        diagnostic_emit(&report->semantic->diagnostics, DIAGNOSTIC_ERROR, source, "%s", message);
    report->document.failed = true;
    return false;
}

static void *reserve(Report *report, void *items, size_t *capacity,
    size_t count, size_t extra, size_t size, SourceSpan source)
{
    if (report->document.failed) return NULL;
    void *grown = worklist_reserve(items, capacity, count, extra, size);
    if (!grown) fail(report, source, "out of memory while collecting legality report");
    return grown;
}

static bool source_unit(const char *path, const char *bytes, size_t length,
    const AstNode *unit, void *user)
{
    Report *report = user;
    ReportSource *grown = reserve(report, report->sources, &report->source_capacity,
        report->source_count, 1, sizeof(*grown), unit->span);
    if (!grown) return false;
    report->sources = grown;
    grown[report->source_count++] = (ReportSource){path, bytes, length};
    return true;
}

static const ReportSource *find_source(const Report *report, const char *path)
{
    if (path) for (size_t i = 0; i < report->source_count; i++)
        if (!strcmp(path, report->sources[i].path)) return &report->sources[i];
    return NULL;
}

/* Replace even a transient filename pointer with the loader-owned name. */
static SourceSpan location(Report *report, const AstNode *site,
    const Symbol *routine, bool *exact)
{
    SourceSpan span = site->span;
    const ReportSource *source = find_source(report, span.file_name);
    *exact = source && span.start.line && span.start.byte_offset <= source->length;
    if (!*exact) {
        span = routine ? routine->span : report->program->program->span;
        source = find_source(report, span.file_name);
        if (!source || !span.start.line) {
            span = report->program->program->span;
            source = find_source(report, span.file_name);
        }
    }
    if (source) span.file_name = source->path;
    return span;
}

static ReportFrame *frame(Report *report, size_t index, SourceSpan site)
{
    if (index >= report->frame_count) {
        if (index == SIZE_MAX) { fail(report, site, "legality report context is too large"); return NULL; }
        ReportFrame *grown = reserve(report, report->frames, &report->frame_capacity,
            report->frame_count, index + 1 - report->frame_count, sizeof(*grown), site);
        if (!grown) return NULL;
        memset(grown + report->frame_count, 0, (index + 1 - report->frame_count) * sizeof(*grown));
        report->frames = grown; report->frame_count = index + 1;
    }
    ReportFrame *result = &report->frames[index];
    if (!result->ready) {
        result->guard = legality_boolean(&report->document, true, site);
        result->ready = true;
    }
    return report->document.failed ? NULL : result;
}

static BooleanResult *boolean_slot(Report *report, size_t index, SourceSpan site)
{
    if (index >= report->boolean_count) {
        if (index == SIZE_MAX) { fail(report, site, "legality report value is too large"); return NULL; }
        BooleanResult *grown = reserve(report, report->booleans, &report->boolean_capacity,
            report->boolean_count, index + 1 - report->boolean_count, sizeof(*grown), site);
        if (!grown) return NULL;
        memset(grown + report->boolean_count, 0, (index + 1 - report->boolean_count) * sizeof(*grown));
        report->booleans = grown; report->boolean_count = index + 1;
    }
    return &report->booleans[index];
}

static LegalityId event(Report *report, SourceSpan source, LegalityId guard,
    const char *phase, LegalityProducerKind kind)
{
    LegalityDocument *doc = &report->document;
    LegalityId scope = legality_scope(doc, LEGALITY_NONE, "observation", true, source);
    LegalityId result = legality_event(doc, scope, LEGALITY_NONE, guard, phase, source);
    if (!legality_event_producer(doc, result, kind, LEGALITY_NONE, LEGALITY_NONE,
        LEGALITY_NONE, NULL, 0)) return LEGALITY_NONE;
    return result;
}

static bool scalar(void *user, const CgenScalarEvaluation *value)
{
    if (value->type.kind != TYPE_BOOLEAN) return true;
    Report *report = user;
    bool exact;
    SourceSpan source = location(report, value->site, value->routine, &exact);
    BooleanResult *slot = boolean_slot(report, value->result.temporary, source);
    if (!slot) return false;
    if (!slot->seen) *slot = (BooleanResult){.seen = true, .source = source,
        .frame = value->frame, .exact = exact};
    return true;
}

static LegalityId condition(Report *report, ReportFrame *context, const CgenControl *control)
{
    bool exact;
    SourceSpan source = location(report, control->site, control->routine, &exact);
    BooleanResult *value = boolean_slot(report, control->condition, source);
    if (!value) return LEGALITY_NONE;
    if (value->seen && value->frame != control->frame) {
        fail(report, source, "inconsistent Boolean context in legality report"); return LEGALITY_NONE;
    }
    if (!value->seen) *value = (BooleanResult){.seen = true, .source = source,
        .frame = control->frame, .exact = false};
    if (!value->bound) {
        LegalityId evaluation = event(report, value->source, context->guard,
            value->exact ? "condition_value" : "condition_value_approximate", LEGALITY_COMPUTE);
        LegalityId binding = legality_capture(&report->document, evaluation, LEGALITY_BOOLEAN);
        value->expression = legality_binding_value(&report->document, binding);
        value->bound = true;
    }
    return value->expression;
}

static LegalityId conjunction(Report *report, LegalityId a, LegalityId b, SourceSpan source)
{
    LegalityId inputs[] = {a, b};
    return legality_operation(&report->document, LEGALITY_AND, inputs, 2, source);
}

static bool control(void *user, const CgenControl *value)
{
    Report *report = user;
    /* Global/generated contexts have no reliable routine-local frame. */
    if (!value->frame) return true;
    bool exact;
    SourceSpan source = location(report, value->site, value->routine, &exact);
    ReportFrame *context = frame(report, value->frame, source);
    if (!context) return false;
    LegalityDocument *doc = &report->document;
    if (value->kind == CGEN_IF_BEGIN || value->kind == CGEN_LOGICAL_BEGIN) {
        ControlFrame *grown = reserve(report, context->stack, &context->capacity,
            context->count, 1, sizeof(*grown), source);
        if (!grown) return false;
        context->stack = grown;
        grown[context->count++] = (ControlFrame){.kind = value->kind,
            .outer = context->guard, .remaining = context->guard};
        if (value->kind == CGEN_LOGICAL_BEGIN) {
            LegalityId predicate = condition(report, context, value);
            if (!value->positive) predicate = legality_operation(doc, LEGALITY_NOT, &predicate, 1, source);
            context->guard = conjunction(report, context->guard, predicate, source);
        }
    } else {
        if (!context->count) return fail(report, source, "unmatched control boundary in legality report");
        ControlFrame *top = &context->stack[context->count - 1];
        if (value->kind == CGEN_BRANCH_BEGIN) {
            if (top->kind != CGEN_IF_BEGIN || top->branch)
                return fail(report, source, "invalid branch entry in legality report");
            top->condition = value->condition ? condition(report, context, value) : LEGALITY_NONE;
            context->guard = value->condition ? conjunction(report, top->remaining, top->condition, source) : top->remaining;
            top->branch = true;
        } else if (value->kind == CGEN_BRANCH_END) {
            if (top->kind != CGEN_IF_BEGIN || !top->branch)
                return fail(report, source, "invalid branch exit in legality report");
            if (top->condition == LEGALITY_NONE) top->remaining = legality_boolean(doc, false, source);
            else {
                LegalityId negative = legality_operation(doc, LEGALITY_NOT, &top->condition, 1, source);
                top->remaining = conjunction(report, top->remaining, negative, source);
            }
            top->branch = false; context->guard = top->remaining;
        } else {
            bool matching = (value->kind == CGEN_IF_END && top->kind == CGEN_IF_BEGIN && !top->branch) ||
                (value->kind == CGEN_LOGICAL_END && top->kind == CGEN_LOGICAL_BEGIN);
            if (!matching) return fail(report, source, "mismatched control boundary in legality report");
            context->guard = top->outer; context->count--;
        }
    }
    return !doc->failed;
}

static LegalityId operand(Report *report, LegalityId evaluation, CgenScalarOperand value, SourceSpan site)
{
    if (value.temporary) {
        LegalityId binding = legality_capture(&report->document, evaluation, LEGALITY_INTEGER);
        return legality_binding_value(&report->document, binding);
    }
    if (value.literal.kind != CONSTANT_INTEGER && value.literal.kind != CONSTANT_BOOLEAN &&
        value.literal.kind != CONSTANT_CHAR && value.literal.kind != CONSTANT_ENUM) {
        fail(report, site, "unknown scalar operand in legality report"); return LEGALITY_NONE;
    }
    uint64_t magnitude = value.literal.kind == CONSTANT_BOOLEAN ? value.literal.boolean : value.literal.magnitude;
    return legality_integer(&report->document, magnitude, value.literal.negative, site);
}

static bool range(void *user, const CgenScalarRange *value)
{
    Report *report = user;
    bool exact;
    SourceSpan source = location(report, value->site, value->routine, &exact);
    ReportFrame *context = frame(report, value->frame, source);
    if (!context) return false;
    ReportCheck check = {.exact = exact, .guard = context->guard, .local_guard = value->frame != 0};
    check.unsigned_words[0] = value->value.is_unsigned;
    check.unsigned_words[1] = value->lower.is_unsigned;
    check.unsigned_words[2] = value->upper.is_unsigned;
    check.rule = value->purpose == CGEN_RANGE_ASSIGNMENT ? "D03" :
        value->purpose == CGEN_RANGE_CASE_LABEL ? "D21" : NULL;
    check.event = event(report, source, context->guard, "before_scalar_range_check", LEGALITY_CHECK);
    check.operands[0] = operand(report, check.event, value->value, source);
    check.operands[1] = operand(report, check.event, value->lower, source);
    check.operands[2] = operand(report, check.event, value->upper, source);
    check.condition = legality_range_contains(&report->document,
        (LegalityRangeValues){check.operands[0], check.operands[1], check.operands[2]}, source);
    if (check.rule) (void)legality_require(&report->document, check.rule, false, check.event, check.condition);
    if (report->document.failed) return false;
    ReportCheck *grown = reserve(report, report->checks, &report->check_capacity,
        report->check_count, 1, sizeof(*grown), source);
    if (!grown) return false;
    report->checks = grown; grown[report->check_count++] = check;
    return true;
}

static const char *source_line(const Report *report, SourceSpan source, size_t *length)
{
    const ReportSource *unit = find_source(report, source.file_name);
    if (!unit || source.start.byte_offset > unit->length) { *length = 0; return NULL; }
    size_t start = source.start.byte_offset, end = start;
    while (start && unit->bytes[start - 1] != '\n') start--;
    while (end < unit->length && unit->bytes[end] != '\n') end++;
    if (end > start && unit->bytes[end - 1] == '\r') end--;
    *length = end - start;
    return unit->bytes + start;
}

static void expression_value(FILE *output, const LegalityDocument *doc, LegalityId id)
{
    LegalityExpression value = doc->expressions[id];
    if (value.operation == LEGALITY_LITERAL_INTEGER)
        fprintf(output, "%s%" PRIu64, value.negative ? "-" : "", value.magnitude);
    else if (value.operation == LEGALITY_BINDING) fprintf(output, "b%zu", value.binding);
    else fprintf(output, "e%zu", id);
}

static void quotation(FILE *output, const Report *report, SourceSpan source)
{
    size_t length;
    const char *line = source_line(report, source, &length);
    if (line) {
        fprintf(output, "  %zu | ", source.start.line);
        fwrite(line, 1, length, output); fputc('\n', output);
    }
}

static bool listing(Report *report, FILE *output)
{
    LegalityDocument *doc = &report->document;
    fputs("Euclid legality report (partial)\n"
        "Only observed scalar range checks; omitted checks and an empty report prove nothing.\n"
        "Guards cover local IF/short-circuit conditions, not full reachability or call flow.\n"
        "Values are symbolic captures, not execution results. Char/enum/Boolean use ordinals.\n\n", output);
    for (size_t i = 0; i < report->check_count; i++) {
        ReportCheck *check = &report->checks[i];
        SourceSpan source = doc->events[check->event].source;
        fprintf(output, "%s:%zu:%zu: %s scalar range%s\n", source.file_name,
            source.start.line, source.start.column, check->rule ? check->rule : "unclassified",
            check->exact ? "" : " (approximate generated location)");
        quotation(output, report, source);
        fputs("  condition: ", output);
        expression_value(output, doc, check->operands[1]); fputs(" <= ", output);
        expression_value(output, doc, check->operands[0]); fputs(" <= ", output);
        expression_value(output, doc, check->operands[2]); fputc('\n', output);
        if (check->local_guard) fprintf(output, "  local guard: e%zu\n", check->guard);
        else fputs("  local guard: unavailable for generated/global context\n", output);
        static const char *const roles[] = {"checked value", "evaluated lower bound", "evaluated upper bound"};
        for (size_t j = 0; j < 3; j++) {
            LegalityExpression value = doc->expressions[check->operands[j]];
            if (value.operation == LEGALITY_BINDING)
                fprintf(output, "  b%zu: %s already supplied to this check%s\n", value.binding, roles[j],
                    check->unsigned_words[j] ? " (unsigned word)" : "");
        }
        fputc('\n', output);
    }
    bool *needed = calloc(doc->expression_count ? doc->expression_count : 1, sizeof(*needed));
    if (!needed) return fail(report, report->program->program->span, "out of memory while formatting legality guards");
    for (size_t i = 0; i < report->check_count; i++) if (report->checks[i].local_guard) needed[report->checks[i].guard] = true;
    for (size_t i = doc->expression_count; i-- > 0;) if (needed[i]) {
        LegalityExpression value = doc->expressions[i];
        for (size_t j = 0; j < value.argument_count; j++) needed[doc->arguments[value.first_argument + j]] = true;
    }
    fputs("Local guard definitions (not complete path conditions):\n", output);
    for (size_t i = 0; i < doc->expression_count; i++) if (needed[i]) {
        LegalityExpression value = doc->expressions[i];
        fprintf(output, "  e%zu = ", i);
        if (value.operation == LEGALITY_LITERAL_BOOLEAN) fputs(value.boolean ? "true" : "false", output);
        else if (value.operation == LEGALITY_BINDING) {
            LegalityEvent origin = doc->events[doc->bindings[value.binding].event];
            SourceSpan source = origin.source;
            fprintf(output, "b%zu (Boolean value%s at %s:%zu:%zu)", value.binding,
                !strcmp(origin.phase, "condition_value_approximate") ? "; approximate location" : "",
                source.file_name, source.start.line, source.start.column);
        } else if (value.operation == LEGALITY_NOT) fprintf(output, "not e%zu", doc->arguments[value.first_argument]);
        else fprintf(output, "e%zu and e%zu", doc->arguments[value.first_argument], doc->arguments[value.first_argument + 1]);
        fputc('\n', output);
        if (value.operation == LEGALITY_BINDING)
            quotation(output, report, doc->events[doc->bindings[value.binding].event].source);
    }
    free(needed);
    fprintf(output, "\n%zu observed scalar range checks; coverage is incomplete.\n", report->check_count);
    return !ferror(output);
}

static bool json(Report *report, FILE *output, const char *entry)
{
    fputs("{\"format\":\"euclid-legality-report\",\"version\":1,\"complete\":false,\"entry\":", output);
    const char *name = entry ? entry : "Main";
    legality_json_string(output, name, strlen(name));
    fputs(",\"coverage\":{\"checks\":\"observed_scalar_ranges\","
        "\"guards\":\"local_if_and_short_circuit_only\",\"runtime_policy\":\"global_checks_enabled_source_clauses_apply\","
        "\"excludes\":[\"other_check_families\",\"policy_suppressed_checks\",\"full_reachability\","
        "\"loop_and_case_arm_conditions\",\"routine_activation_and_call_flow\",\"complete_stored_type_contexts\"]},\"sources\":[", output);
    for (size_t i = 0; i < report->source_count; i++) {
        if (i) fputc(',', output);
        ReportSource source = report->sources[i];
        fputs("{\"path_bytes\":", output); legality_json_bytes(output, source.path, strlen(source.path));
        fputs(",\"content_bytes\":", output); legality_json_bytes(output, source.bytes, source.length); fputc('}', output);
    }
    fputs("],\"checks\":[", output);
    for (size_t i = 0; i < report->check_count; i++) {
        if (i) fputc(',', output);
        ReportCheck check = report->checks[i];
        fprintf(output, "{\"id\":\"c%zu\",\"event\":\"p%zu\",\"condition\":\"e%zu\",\"rule\":", i, check.event, check.condition);
        if (check.rule) legality_json_string(output, check.rule, strlen(check.rule)); else fputs("null", output);
        fputs(",\"local_guard\":", output);
        if (check.local_guard) fprintf(output, "\"e%zu\"", check.guard); else fputs("null", output);
        fprintf(output, ",\"source_exact\":%s,\"line_bytes\":", check.exact ? "true" : "false");
        size_t length;
        const char *line = source_line(report, report->document.events[check.event].source, &length);
        if (line) legality_json_bytes(output, line, length); else fputs("null", output);
        fprintf(output, ",\"operands\":{\"checked_value\":\"e%zu\",\"lower_bound\":\"e%zu\",\"upper_bound\":\"e%zu\"},",
            check.operands[0], check.operands[1], check.operands[2]);
        fprintf(output, "\"unsigned_words\":{\"checked_value\":%s,\"lower_bound\":%s,\"upper_bound\":%s}}",
            check.unsigned_words[0] ? "true" : "false", check.unsigned_words[1] ? "true" : "false",
            check.unsigned_words[2] ? "true" : "false");
    }
    fputs("],", output);
    if (!legality_write_members(&report->document, output)) return false;
    fputs("}\n", output);
    return !ferror(output);
}

bool legality_report_write(const ProgramContext *program, SemanticContext *semantic,
    FILE *output, const char *entry, bool text)
{
    Report report = {.program = program, .semantic = semantic};
    legality_document_init(&report.document, &semantic->diagnostics);
    FILE *discard = tmpfile(), *stage = tmpfile();
    bool ok = discard && stage;
    if (!ok) fail(&report, program->program->span, "cannot create temporary legality report stream");
    if (ok) ok = program_visit_sources(program, source_unit, &report);
    CgenObserver observer = {.user = &report, .scalar_evaluation = scalar, .scalar_range = range, .control = control};
    if (ok) ok = cgen_program_observed(semantic, discard, entry, true, &observer);
    for (size_t i = 0; i < report.frame_count && ok; i++)
        if (report.frames[i].count) ok = fail(&report, program->program->span, "unfinished control context in legality report");
    if (ok) ok = text ? listing(&report, stage) : json(&report, stage, entry);
    if (ok && (fflush(stage) || fseek(stage, 0, SEEK_SET))) ok = false;
    if (ok) {
        char bytes[8192]; size_t count;
        while ((count = fread(bytes, 1, sizeof bytes, stage)) != 0)
            if (fwrite(bytes, 1, count, output) != count) { ok = false; break; }
        if (ferror(stage) || ferror(output) || fflush(output)) ok = false;
    }
    if (!ok && !report.document.failed && !semantic->diagnostics.errors)
        fail(&report, program->program->span, "cannot write legality report");
    if (stage && fclose(stage) != 0 && ok) ok = fail(&report, program->program->span, "cannot close legality report stream");
    if (discard && fclose(discard) != 0 && ok) ok = fail(&report, program->program->span, "cannot close discarded C stream");
    for (size_t i = 0; i < report.frame_count; i++) free(report.frames[i].stack);
    free(report.frames); free(report.booleans); free(report.checks); free(report.sources);
    legality_document_destroy(&report.document);
    return ok;
}
