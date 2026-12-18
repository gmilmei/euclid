#include "legality.h"
#include "worklist.h"
#include <inttypes.h>
#include <string.h>

typedef struct Operation {
    const char *name;
    LegalityType result, first, second;
    size_t arguments;
} Operation;

static const Operation operations[LEGALITY_OPERATION_COUNT] = {
    [LEGALITY_LITERAL_BOOLEAN] = {"boolean", LEGALITY_BOOLEAN, 0, 0, 0},
    [LEGALITY_LITERAL_INTEGER] = {"integer", LEGALITY_INTEGER, 0, 0, 0},
    [LEGALITY_BINDING] = {"binding", LEGALITY_VALUE, 0, 0, 0},
    [LEGALITY_EQUAL] = {"eq", LEGALITY_BOOLEAN, LEGALITY_VALUE, LEGALITY_VALUE, 2},
    [LEGALITY_LESS] = {"lt", LEGALITY_BOOLEAN, LEGALITY_INTEGER, LEGALITY_INTEGER, 2},
    [LEGALITY_GREATER] = {"gt", LEGALITY_BOOLEAN, LEGALITY_INTEGER, LEGALITY_INTEGER, 2},
    [LEGALITY_LESS_EQUAL] = {"le", LEGALITY_BOOLEAN, LEGALITY_INTEGER, LEGALITY_INTEGER, 2},
    [LEGALITY_NOT] = {"not", LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, 0, 1},
    [LEGALITY_AND] = {"and", LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, 2},
    [LEGALITY_OR] = {"or", LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, 2},
    [LEGALITY_IMPLIES] = {"implies", LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, LEGALITY_BOOLEAN, 2},
    [LEGALITY_INITIALIZED] = {"initialized", LEGALITY_BOOLEAN, LEGALITY_LOCATION, 0, 1},
    [LEGALITY_DISJOINT] = {"disjoint", LEGALITY_BOOLEAN, LEGALITY_LOCATION, LEGALITY_LOCATION, 2},
    [LEGALITY_SAME_TYPE] = {"same_type", LEGALITY_BOOLEAN, LEGALITY_TYPE, LEGALITY_TYPE, 2},
    [LEGALITY_IN_DOMAIN] = {"in_domain", LEGALITY_BOOLEAN, LEGALITY_VALUE, LEGALITY_TYPE, 2},
    [LEGALITY_IN_COLLECTION] = {"in_collection", LEGALITY_BOOLEAN, LEGALITY_VALUE, LEGALITY_VALUE, 2},
    [LEGALITY_REFERENCE_COUNT] = {"reference_count", LEGALITY_INTEGER, LEGALITY_LOCATION, 0, 1},
    [LEGALITY_FIRST] = {"first", LEGALITY_INTEGER, LEGALITY_TYPE, 0, 1},
    [LEGALITY_LAST] = {"last", LEGALITY_INTEGER, LEGALITY_TYPE, 0, 1},
    [LEGALITY_ARRAY_ELEMENT] = {"array_element", LEGALITY_LOCATION, LEGALITY_LOCATION, LEGALITY_VALUE, 2},
};

static bool error(LegalityDocument *document, SourceSpan site, const char *message)
{
    if (!document->failed && document->diagnostics)
        diagnostic_emit(document->diagnostics, DIAGNOSTIC_ERROR, site, "%s", message);
    document->failed = true;
    return false;
}

static void *reserve(LegalityDocument *document, void *items, size_t *capacity,
    size_t count, size_t additional, size_t size, SourceSpan site)
{
    if (document->failed) return NULL;
    void *grown = worklist_reserve(items, capacity, count, additional, size);
    if (!grown) error(document, site, "out of memory while recording legality conditions");
    return grown;
}

void legality_document_init(LegalityDocument *document, Diagnostics *diagnostics)
{
    *document = (LegalityDocument){.diagnostics = diagnostics};
}

void legality_document_destroy(LegalityDocument *document)
{
    free(document->expressions); free(document->scopes); free(document->events);
    free(document->bindings); free(document->obligations); free(document->arguments);
    free(document->inputs);
    *document = (LegalityDocument){0};
}

const char *legality_type_name(LegalityType type)
{
    static const char *const names[] = {"Boolean", "Integer", "Value", "Location", "Type"};
    return (unsigned)type < sizeof names / sizeof *names ? names[type] : NULL;
}

static LegalityId expression(LegalityDocument *document, LegalityExpression value, SourceSpan site)
{
    value.latest_event = LEGALITY_NONE;
    if (value.operation == LEGALITY_BINDING)
        value.latest_event = document->bindings[value.binding].event;
    else for (size_t i = 0; i < value.argument_count; i++) {
        LegalityId dependency = document->expressions[document->arguments[value.first_argument + i]].latest_event;
        if (dependency != LEGALITY_NONE && (value.latest_event == LEGALITY_NONE || dependency > value.latest_event))
            value.latest_event = dependency;
    }
    LegalityExpression *items = reserve(document, document->expressions, &document->expression_capacity,
        document->expression_count, 1, sizeof(*items), site);
    if (!items) return LEGALITY_NONE;
    document->expressions = items;
    items[document->expression_count] = value;
    return document->expression_count++;
}

LegalityId legality_boolean(LegalityDocument *document, bool value, SourceSpan site)
{
    return expression(document, (LegalityExpression){.operation = LEGALITY_LITERAL_BOOLEAN,
        .type = LEGALITY_BOOLEAN, .boolean = value}, site);
}

LegalityId legality_integer(LegalityDocument *document, uint64_t magnitude, bool negative, SourceSpan site)
{
    return expression(document, (LegalityExpression){.operation = LEGALITY_LITERAL_INTEGER,
        .type = LEGALITY_INTEGER, .magnitude = magnitude, .negative = negative && magnitude != 0}, site);
}

static bool operand_type(LegalityType expected, LegalityType actual)
{
    return expected == actual || (expected == LEGALITY_VALUE &&
        (actual == LEGALITY_BOOLEAN || actual == LEGALITY_INTEGER));
}

LegalityId legality_operation(LegalityDocument *document, LegalityOperation operation,
    const LegalityId *arguments, size_t count, SourceSpan site)
{
    if (document->failed) return LEGALITY_NONE;
    if ((unsigned)operation >= LEGALITY_OPERATION_COUNT || operation <= LEGALITY_BINDING ||
        count != operations[operation].arguments || (count && !arguments)) {
        error(document, site, "invalid legality operation or operand count"); return LEGALITY_NONE;
    }
    const Operation *description = &operations[operation];
    for (size_t i = 0; i < count; i++) {
        if (arguments[i] >= document->expression_count ||
            !operand_type(i ? description->second : description->first, document->expressions[arguments[i]].type)) {
            error(document, site, "invalid operand type in a legality condition"); return LEGALITY_NONE;
        }
    }
    if (operation == LEGALITY_EQUAL && document->expressions[arguments[0]].type !=
        document->expressions[arguments[1]].type) {
        error(document, site, "legality equality requires operands of the same kind"); return LEGALITY_NONE;
    }
    /* Callers may reuse an existing argument slice. Reserve can move it. */
    LegalityId saved[2] = {arguments[0], count > 1 ? arguments[1] : LEGALITY_NONE};
    LegalityId *items = reserve(document, document->arguments, &document->argument_capacity,
        document->argument_count, count, sizeof(*items), site);
    if (!items) return LEGALITY_NONE;
    document->arguments = items;
    size_t first = document->argument_count;
    memcpy(items + first, saved, count * sizeof(*items));
    document->argument_count += count;
    return expression(document, (LegalityExpression){.operation = operation,
        .type = description->result, .first_argument = first, .argument_count = count}, site);
}

LegalityId legality_scope(LegalityDocument *document, LegalityId parent,
    const char *kind, bool checked, SourceSpan site)
{
    if (document->failed) return LEGALITY_NONE;
    if ((parent != LEGALITY_NONE && parent >= document->scope_count) || !kind) {
        error(document, site, "invalid scope in a legality document"); return LEGALITY_NONE;
    }
    LegalityScope *items = reserve(document, document->scopes, &document->scope_capacity,
        document->scope_count, 1, sizeof(*items), site);
    if (!items) return LEGALITY_NONE;
    document->scopes = items;
    items[document->scope_count] = (LegalityScope){.parent = parent, .kind = kind,
        .source = site, .checked = checked, .lexical_scope = LEGALITY_NONE};
    return document->scope_count++;
}

LegalityId legality_event(LegalityDocument *document, LegalityId scope,
    LegalityId predecessor, LegalityId guard, const char *phase, SourceSpan site)
{
    if (document->failed) return LEGALITY_NONE;
    if (scope >= document->scope_count || !phase ||
        (predecessor != LEGALITY_NONE && predecessor >= document->event_count) ||
        guard >= document->expression_count || document->expressions[guard].type != LEGALITY_BOOLEAN) {
        error(document, site, "invalid evaluation event in a legality document"); return LEGALITY_NONE;
    }
    LegalityEvent *items = reserve(document, document->events, &document->event_capacity,
        document->event_count, 1, sizeof(*items), site);
    if (!items) return LEGALITY_NONE;
    document->events = items;
    items[document->event_count] = (LegalityEvent){.scope = scope, .predecessor = predecessor,
        .guard = guard, .phase = phase, .source = site, .syntax = LEGALITY_NONE,
        .lexical_scope = LEGALITY_NONE, .symbol = LEGALITY_NONE};
    return document->event_count++;
}

LegalityId legality_capture(LegalityDocument *document, LegalityId event, LegalityType type)
{
    if (document->failed) return LEGALITY_NONE;
    SourceSpan site = event < document->event_count ? document->events[event].source : (SourceSpan){0};
    if (event >= document->event_count || !legality_type_name(type)) {
        error(document, site, "invalid value capture in a legality document"); return LEGALITY_NONE;
    }
    LegalityBinding *items = reserve(document, document->bindings, &document->binding_capacity,
        document->binding_count, 1, sizeof(*items), site);
    if (!items) return LEGALITY_NONE;
    document->bindings = items;
    items[document->binding_count] = (LegalityBinding){event, type, LEGALITY_NONE};
    return document->binding_count++;
}

bool legality_event_producer(LegalityDocument *document, LegalityId event,
    LegalityProducerKind kind, LegalityId syntax, LegalityId lexical_scope,
    LegalityId symbol, const LegalityId *inputs, size_t count)
{
    if (document->failed) return false;
    SourceSpan site = event < document->event_count ? document->events[event].source : (SourceSpan){0};
    if (event >= document->event_count || kind <= LEGALITY_NO_PRODUCER || kind >= LEGALITY_PRODUCER_COUNT ||
        document->events[event].producer != LEGALITY_NO_PRODUCER || (count && !inputs) ||
        (kind == LEGALITY_SNAPSHOT && count != 1))
        return error(document, site, "invalid producer of a legality evaluation");
    if (document->input_count > SIZE_MAX / sizeof(*inputs) ||
        count > SIZE_MAX / sizeof(*inputs) - document->input_count)
        return error(document, site, "legality evaluation input table is too large");
    for (size_t i = 0; i < count; i++) {
        if (inputs[i] >= document->expression_count)
            return error(document, site, "unknown input of a legality evaluation");
        LegalityId dependency = document->expressions[inputs[i]].latest_event;
        if (dependency != LEGALITY_NONE && dependency >= event)
            return error(document, site, "legality evaluation input is not available before its event");
    }
    size_t first = document->input_count;
    if (first + count > document->input_capacity) {
        /* Copy before freeing: inputs may borrow an existing input slice. */
        size_t capacity = 0;
        LegalityId *grown = reserve(document, NULL, &capacity, first, count, sizeof(*grown), site);
        if (!grown) return false;
        if (first) memcpy(grown, document->inputs, first * sizeof(*grown));
        if (count) memcpy(grown + first, inputs, count * sizeof(*grown));
        free(document->inputs);
        document->inputs = grown; document->input_capacity = capacity;
    } else if (count) memmove(document->inputs + first, inputs, count * sizeof(*inputs));
    document->input_count += count;
    LegalityEvent *value = &document->events[event];
    value->producer = kind; value->syntax = syntax; value->lexical_scope = lexical_scope;
    value->symbol = symbol; value->first_input = first; value->input_count = count;
    return true;
}

LegalityId legality_stored_capture(LegalityDocument *document, LegalityId event)
{
    if (document->failed) return LEGALITY_NONE;
    SourceSpan site = event < document->event_count ? document->events[event].source : (SourceSpan){0};
    if (event >= document->event_count || document->events[event].producer != LEGALITY_SNAPSHOT) {
        error(document, site, "stored legality value requires a snapshot event"); return LEGALITY_NONE;
    }
    const LegalityEvent *evaluation = &document->events[event];
    const LegalityExpression *input = &document->expressions[document->inputs[evaluation->first_input]];
    if (input->operation != LEGALITY_BINDING) {
        error(document, site, "stored legality value requires a captured input"); return LEGALITY_NONE;
    }
    LegalityId origin = input->binding;
    LegalityType type = document->bindings[origin].type;
    LegalityId result = legality_capture(document, event, type);
    if (result != LEGALITY_NONE) document->bindings[result].stored_from = origin;
    return result;
}

LegalityId legality_binding_value(LegalityDocument *document, LegalityId binding)
{
    if (document->failed) return LEGALITY_NONE;
    if (binding >= document->binding_count) {
        error(document, (SourceSpan){0}, "unknown captured value in a legality condition"); return LEGALITY_NONE;
    }
    LegalityBinding *value = &document->bindings[binding];
    return expression(document, (LegalityExpression){.operation = LEGALITY_BINDING,
        .type = value->type, .binding = binding}, document->events[value->event].source);
}

bool legality_require(LegalityDocument *document, const char *rule,
    bool assertion, LegalityId event, LegalityId condition)
{
    if (document->failed) return false;
    SourceSpan site = event < document->event_count ? document->events[event].source : (SourceSpan){0};
    bool known_rule = rule && strlen(rule) == 3 && rule[0] == (assertion ? 'A' : 'D') &&
        rule[1] >= '0' && rule[1] <= '9' && rule[2] >= '0' && rule[2] <= '9';
    unsigned number = known_rule ? (unsigned)(rule[1] - '0') * 10 + (unsigned)(rule[2] - '0') : 0;
    known_rule = known_rule && number >= 1 && number <= (assertion ? 5u : 27u);
    if (!known_rule || event >= document->event_count || condition >= document->expression_count ||
        document->expressions[condition].type != LEGALITY_BOOLEAN)
        return error(document, site, "invalid Boolean obligation in a legality document");
    LegalityId dependency = document->expressions[condition].latest_event;
    if (dependency != LEGALITY_NONE && dependency > event)
        return error(document, site, "legality condition uses a later evaluation result");
    LegalityObligation *items = reserve(document, document->obligations, &document->obligation_capacity,
        document->obligation_count, 1, sizeof(*items), site);
    if (!items) return false;
    document->obligations = items;
    items[document->obligation_count++] = (LegalityObligation){rule, event, condition, assertion};
    return true;
}

/* Keep the logical definition and the native failure predicate in one table.
 * Both consume existing values; neither evaluates an Euclid expression. */
typedef struct RangeComparison {
    size_t bound;
    LegalityOperation operation;
    const char *native_relation;
} RangeComparison;

static const RangeComparison range_comparisons[] = {
    {1, LEGALITY_LESS, " < 0"}, {2, LEGALITY_GREATER, " > 0"}
};

LegalityId legality_range_contains(LegalityDocument *document, LegalityRangeValues values, SourceSpan site)
{
    LegalityId input[] = {values.value, values.lower, values.upper}, conditions[2];
    for (size_t i = 0; i < 2; i++) {
        const RangeComparison *comparison = &range_comparisons[i];
        LegalityId arguments[] = {input[0], input[comparison->bound]};
        conditions[i] = legality_operation(document, comparison->operation, arguments, 2, site);
    }
    LegalityId outside = legality_operation(document, LEGALITY_OR, conditions, 2, site);
    return legality_operation(document, LEGALITY_NOT, &outside, 1, site);
}

bool legality_native_range_outside(FILE *stream, LegalityRangeValues values,
    const char *lower_comparison, const char *upper_comparison)
{
    if (!stream || !lower_comparison || !upper_comparison) return false;
    LegalityId input[] = {values.value, values.lower, values.upper};
    const char *kinds[] = {lower_comparison, upper_comparison};
    for (size_t i = 0; i < 2; i++) {
        const RangeComparison *comparison = &range_comparisons[i];
        if (i) fputs(" || ", stream);
        fprintf(stream, "euc_compare_%s(euc_t_%zu, euc_t_%zu)%s", kinds[i], input[0],
            input[comparison->bound], comparison->native_relation);
    }
    return !ferror(stream);
}

bool legality_json_string(FILE *stream, const char *text, size_t length)
{
    static const char hex[] = "0123456789abcdef";
    if (!stream || (!text && length)) return false;
    fputc('"', stream);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '"' || c == '\\') { fputc('\\', stream); fputc(c, stream); }
        else if (c < 32) {
            fputs("\\u00", stream); fputc(hex[c >> 4], stream); fputc(hex[c & 15], stream);
        } else fputc(c, stream);
    }
    fputc('"', stream);
    return !ferror(stream);
}

bool legality_json_bytes(FILE *stream, const char *bytes, size_t length)
{
    static const char hex[] = "0123456789abcdef";
    if (!stream || (!bytes && length)) return false;
    fputs("{\"encoding\":\"hex\",\"data\":\"", stream);
    for (size_t i = 0; i < length; i++) {
        unsigned char value = (unsigned char)bytes[i];
        fputc(hex[value >> 4], stream); fputc(hex[value & 15], stream);
    }
    fputs("\"}", stream);
    return !ferror(stream);
}

static void string(FILE *stream, const char *value)
{
    if (value) legality_json_string(stream, value, strlen(value));
    else fputs("null", stream);
}

static void id(FILE *stream, char prefix, LegalityId value)
{
    if (value == LEGALITY_NONE) fputs("null", stream);
    else fprintf(stream, "\"%c%zu\"", prefix, value);
}

static void source(FILE *stream, SourceSpan span)
{
    fputs("{\"file_bytes\":", stream);
    if (span.file_name) legality_json_bytes(stream, span.file_name, strlen(span.file_name));
    else fputs("null", stream);
    fprintf(stream, ",\"start\":{\"byte_offset\":%zu,\"line\":%zu,\"column\":%zu},"
        "\"end\":{\"byte_offset\":%zu,\"line\":%zu,\"column\":%zu}}",
        span.start.byte_offset, span.start.line, span.start.column,
        span.end.byte_offset, span.end.line, span.end.column);
}

bool legality_write_members(const LegalityDocument *document, FILE *stream)
{
    if (document->failed || !stream) return false;
    /* Deferred origins must be resolved against the final elaborated map.
     * Never serialize a partial model with silently missing provenance. */
    if (!document->provenance) {
        for (size_t i = 0; i < document->scope_count; i++)
            if (document->scopes[i].lexical_origin) return false;
        for (size_t i = 0; i < document->event_count; i++)
            if (document->events[i].syntax_origin) return false;
    }
    fputs("\"scopes\":[", stream);
    for (size_t i = 0; i < document->scope_count; i++) {
        LegalityScope value = document->scopes[i];
        if (i) fputc(',', stream);
        fputs("{\"id\":", stream); id(stream, 's', i);
        fputs(",\"parent\":", stream); id(stream, 's', value.parent);
        fputs(",\"kind\":", stream); string(stream, value.kind);
        fputs(",\"lexical_scope\":", stream); id(stream, 'q', value.lexical_scope);
        fprintf(stream, ",\"checking\":%s,\"source\":", value.checked ? "true" : "false");
        source(stream, value.source); fputc('}', stream);
    }
    fputs("],\n\"events\":[", stream);
    for (size_t i = 0; i < document->event_count; i++) {
        LegalityEvent value = document->events[i];
        if (i) fputc(',', stream);
        fputs("{\"id\":", stream); id(stream, 'p', i);
        fputs(",\"scope\":", stream); id(stream, 's', value.scope);
        fputs(",\"predecessor\":", stream); id(stream, 'p', value.predecessor);
        fputs(",\"guard\":", stream); id(stream, 'e', value.guard);
        fputs(",\"phase\":", stream); string(stream, value.phase);
        fputs(",\"source\":", stream); source(stream, value.source);
        fputs(",\"evaluation\":", stream);
        if (value.producer == LEGALITY_NO_PRODUCER) fputs("null", stream);
        else {
            static const char *const names[] = {NULL, "read", "location_of", "call",
                "compute", "snapshot", "type_context", "entry", "store", "check"};
            fputs("{\"kind\":", stream); string(stream, names[value.producer]);
            fputs(",\"syntax\":", stream); id(stream, 'n', value.syntax);
            fputs(",\"lexical_scope\":", stream); id(stream, 'q', value.lexical_scope);
            fputs(",\"symbol\":", stream); id(stream, 'y', value.symbol);
            fputs(",\"inputs\":[", stream);
            for (size_t j = 0; j < value.input_count; j++) {
                if (j) fputc(',', stream);
                id(stream, 'e', document->inputs[value.first_input + j]);
            }
            fputs("]}", stream);
        }
        fputc('}', stream);
    }
    fputs("],\n\"bindings\":[", stream);
    for (size_t i = 0; i < document->binding_count; i++) {
        LegalityBinding value = document->bindings[i];
        if (i) fputc(',', stream);
        fputs("{\"id\":", stream); id(stream, 'b', i);
        fputs(",\"event\":", stream); id(stream, 'p', value.event);
        fputs(",\"stored_from\":", stream); id(stream, 'b', value.stored_from);
        fputs(",\"type\":", stream); string(stream, legality_type_name(value.type)); fputc('}', stream);
    }
    fputs("],\n\"expressions\":[", stream);
    for (size_t i = 0; i < document->expression_count; i++) {
        LegalityExpression value = document->expressions[i];
        if (i) fputc(',', stream);
        fputs("{\"id\":", stream); id(stream, 'e', i);
        fputs(",\"type\":", stream); string(stream, legality_type_name(value.type));
        fputs(",\"op\":", stream); string(stream, operations[value.operation].name);
        if (value.operation == LEGALITY_LITERAL_INTEGER)
            fprintf(stream, ",\"decimal\":\"%s%" PRIu64 "\"", value.negative ? "-" : "", value.magnitude);
        else if (value.operation == LEGALITY_LITERAL_BOOLEAN)
            fprintf(stream, ",\"value\":%s", value.boolean ? "true" : "false");
        else if (value.operation == LEGALITY_BINDING) {
            fputs(",\"binding\":", stream); id(stream, 'b', value.binding);
        } else {
            fputs(",\"arguments\":[", stream);
            for (size_t j = 0; j < value.argument_count; j++) {
                if (j) fputc(',', stream);
                id(stream, 'e', document->arguments[value.first_argument + j]);
            }
            fputc(']', stream);
        }
        fputc('}', stream);
    }
    fputs("],\n\"obligations\":[", stream);
    for (size_t i = 0; i < document->obligation_count; i++) {
        LegalityObligation value = document->obligations[i];
        if (i) fputc(',', stream);
        fputs("{\"id\":", stream); id(stream, 'o', i);
        fputs(",\"rule\":", stream); string(stream, value.rule);
        fputs(",\"category\":", stream); string(stream, value.assertion ? "assertion" : "legality");
        fputs(",\"event\":", stream); id(stream, 'p', value.event);
        fputs(",\"condition\":", stream); id(stream, 'e', value.condition); fputc('}', stream);
    }
    fputc(']', stream);
    return !ferror(stream);
}
