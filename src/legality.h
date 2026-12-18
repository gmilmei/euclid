#ifndef EUCLID_LEGALITY_H
#define EUCLID_LEGALITY_H

#include "diagnostics.h"
#include <stdint.h>

typedef size_t LegalityId;
#define LEGALITY_NONE SIZE_MAX

typedef enum LegalityType {
    LEGALITY_BOOLEAN, LEGALITY_INTEGER, LEGALITY_VALUE,
    LEGALITY_LOCATION, LEGALITY_TYPE
} LegalityType;

typedef enum LegalityOperation {
    LEGALITY_LITERAL_BOOLEAN, LEGALITY_LITERAL_INTEGER, LEGALITY_BINDING,
    LEGALITY_EQUAL, LEGALITY_LESS, LEGALITY_GREATER, LEGALITY_LESS_EQUAL,
    LEGALITY_NOT, LEGALITY_AND, LEGALITY_OR, LEGALITY_IMPLIES,
    LEGALITY_INITIALIZED, LEGALITY_DISJOINT, LEGALITY_SAME_TYPE,
    LEGALITY_IN_DOMAIN, LEGALITY_IN_COLLECTION, LEGALITY_REFERENCE_COUNT,
    LEGALITY_FIRST, LEGALITY_LAST, LEGALITY_ARRAY_ELEMENT,
    LEGALITY_OPERATION_COUNT
} LegalityOperation;

typedef struct LegalityExpression {
    LegalityOperation operation;
    LegalityType type;
    size_t first_argument, argument_count;
    uint64_t magnitude;
    bool negative, boolean;
    LegalityId binding;
    LegalityId latest_event;
} LegalityExpression;

typedef struct LegalityScope {
    LegalityId parent;
    const char *kind;
    SourceSpan source;
    bool checked;
    LegalityId lexical_scope;
    const struct Scope *lexical_origin;
} LegalityScope;

typedef enum LegalityProducerKind {
    LEGALITY_NO_PRODUCER, LEGALITY_READ, LEGALITY_LOCATION_OF, LEGALITY_CALL,
    LEGALITY_COMPUTE, LEGALITY_SNAPSHOT, LEGALITY_TYPE_CONTEXT, LEGALITY_ENTRY,
    LEGALITY_STORE, LEGALITY_CHECK, LEGALITY_PRODUCER_COUNT
} LegalityProducerKind;

typedef struct LegalityEvent {
    LegalityId scope, predecessor, guard;
    const char *phase;
    SourceSpan source;
    LegalityProducerKind producer;
    LegalityId syntax, lexical_scope, symbol;
    size_t first_input, input_count;
    const struct AstNode *syntax_origin;
    const struct Scope *lexical_origin;
    const struct Symbol *symbol_origin;
} LegalityEvent;

typedef struct LegalityBinding {
    LegalityId event;
    LegalityType type;
    LegalityId stored_from;
} LegalityBinding;

typedef struct LegalityObligation {
    const char *rule;
    LegalityId event, condition;
    bool assertion;
} LegalityObligation;

/* Names and source spans remain borrowed until the document is destroyed.
 * IDs are document-local indices. Shared expressions are serialized once;
 * neither model traversal nor JSON writing recurses through expression depth.
 * A capture denotes the result of its event on each dynamic visit, rather
 * than another evaluation of an initializer or a compiler C temporary.
 */
typedef struct LegalityDocument {
    Diagnostics *diagnostics;
    bool failed;
    const struct LegalityProgram *provenance;
    LegalityExpression *expressions;
    LegalityScope *scopes;
    LegalityEvent *events;
    LegalityBinding *bindings;
    LegalityObligation *obligations;
    LegalityId *arguments;
    LegalityId *inputs;
    size_t expression_count, expression_capacity, scope_count, scope_capacity;
    size_t event_count, event_capacity, binding_count, binding_capacity;
    size_t obligation_count, obligation_capacity, argument_count, argument_capacity;
    size_t input_count, input_capacity;
} LegalityDocument;

/* The same range predicate is lowered to a logical expression or the native
 * scalar check. References belong to the selected output: logical IDs for
 * collection, existing euc_t temporaries for native C. Native references are
 * never serialized as verifier identities.
 */
typedef struct LegalityRangeValues {
    LegalityId value, lower, upper;
} LegalityRangeValues;

void legality_document_init(LegalityDocument *document, Diagnostics *diagnostics);
void legality_document_destroy(LegalityDocument *document);
LegalityId legality_boolean(LegalityDocument *document, bool value, SourceSpan site);
LegalityId legality_integer(LegalityDocument *document, uint64_t magnitude, bool negative, SourceSpan site);
LegalityId legality_operation(LegalityDocument *document, LegalityOperation operation,
    const LegalityId *arguments, size_t count, SourceSpan site);
LegalityId legality_scope(LegalityDocument *document, LegalityId parent,
    const char *kind, bool checked, SourceSpan site);
LegalityId legality_event(LegalityDocument *document, LegalityId scope,
    LegalityId predecessor, LegalityId guard, const char *phase, SourceSpan site);
LegalityId legality_capture(LegalityDocument *document, LegalityId event, LegalityType type);
/* Describe an existing evaluation using already evaluated logical operands.
 * Provenance IDs are supplied by the resolved-program adapter. This function
 * validates local graph references; it does not evaluate source expressions.
 */
bool legality_event_producer(LegalityDocument *document, LegalityId event,
    LegalityProducerKind kind, LegalityId syntax, LegalityId lexical_scope,
    LegalityId symbol, const LegalityId *inputs, size_t count);
/* Retain the binding supplied to a snapshot event, without replaying it. */
LegalityId legality_stored_capture(LegalityDocument *document, LegalityId event);
LegalityId legality_binding_value(LegalityDocument *document, LegalityId binding);
bool legality_require(LegalityDocument *document, const char *rule,
    bool assertion, LegalityId event, LegalityId condition);
LegalityId legality_range_contains(LegalityDocument *document, LegalityRangeValues values, SourceSpan site);
bool legality_native_range_outside(FILE *stream, LegalityRangeValues values,
    const char *lower_comparison, const char *upper_comparison);

/* Write members of an already-open JSON object, without leading/trailing
 * commas. The caller supplies format, source-unit and entry metadata only
 * after a complete collection. This function does not claim completeness.
 */
bool legality_write_members(const LegalityDocument *document, FILE *stream);
bool legality_json_string(FILE *stream, const char *text, size_t length);
/* Lossless byte sequence, independent of UTF-8 validity or process locale. */
bool legality_json_bytes(FILE *stream, const char *bytes, size_t length);
const char *legality_type_name(LegalityType type);

#endif
