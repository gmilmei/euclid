#ifndef EUCLID_PARSE_EVENTS_H
#define EUCLID_PARSE_EVENTS_H

#include "source.h"
#include <stdbool.h>

typedef enum ParseConstruct {
    PARSE_PROGRAM, PARSE_INCLUDE, PARSE_DECLARATION, PARSE_TYPE,
    PARSE_MODULE, PARSE_RECORD, PARSE_VARIANT, PARSE_VARIANT_ARM, PARSE_ROUTINE,
    PARSE_PARAMETERS, PARSE_PARAMETER, PARSE_BINDING, PARSE_BLOCK,
    PARSE_SCOPE, PARSE_STATEMENT, PARSE_EXPRESSION, PARSE_FACTOR,
    PARSE_DESIGNATOR, PARSE_ARGUMENT, PARSE_EXPORTS,
    PARSE_STRUCTURED_CONSTANT, PARSE_IMPORT, PARSE_EXPORT_ITEM,
    PARSE_PRECONDITION, PARSE_POSTCONDITION, PARSE_INVARIANT,
    PARSE_INITIAL_ACTION, PARSE_FINAL_ACTION, PARSE_RESULT,
    PARSE_ADDRESS, PARSE_BITS, PARSE_INITIALIZATION, PARSE_CODE,
    PARSE_BRANCH, PARSE_CASE_OBJECT, PARSE_CASE_ARM, PARSE_LABELS,
    PARSE_LABEL, PARSE_END_LABEL, PARSE_GUARD
} ParseConstruct;

typedef struct ParseEvent {
    ParseConstruct kind;
    bool entering;
    bool success;             /* Meaningful only for exit events. */
    size_t first_token;       /* Inclusive token index. */
    size_t next_token;        /* Exclusive token index. */
    SourceSpan span;          /* Empty on entry or an empty construct. */
} ParseEvent;

typedef struct ParseOperation {
    size_t first_token;       /* Operator token range, e.g. "not in". */
    size_t next_token;
    unsigned operands;       /* One for unary, two for binary operators. */
    SourceSpan span;
} ParseOperation;

typedef struct ParseEvents {
    void *context;
    void (*construct)(void *context, const ParseEvent *event);
    /* Emitted after the operands, in evaluation-tree order. */
    void (*operation)(void *context, const ParseOperation *operation);
} ParseEvents;

const char *parse_construct_name(ParseConstruct kind);

#endif
