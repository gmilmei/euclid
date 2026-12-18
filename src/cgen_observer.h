#ifndef EUCLID_CGEN_OBSERVER_H
#define EUCLID_CGEN_OBSERVER_H

#include "semantic.h"

/* Backend observations, not verifier identities or a complete export.
 * Callbacks run synchronously while their borrowed sites/contexts are valid.
 * Sites can be synthetic stack nodes: copy data or resolve an owned origin
 * during the callback. Native IDs remain private to the backend consumer.
 * Observers must not mutate the semantic context or generated C streams.
 */
typedef struct CgenScalarOperand {
    size_t temporary;             /* Zero denotes the literal below. */
    ConstantValue literal;
    bool is_unsigned;
} CgenScalarOperand;

typedef struct CgenScalarEvaluation {
    const AstNode *site;
    const Symbol *routine;
    size_t variant;
    size_t frame;                 /* Private compiled routine/variant key. */
    ExpressionType type;
    CgenScalarOperand result;
    bool discarded;
} CgenScalarEvaluation;

typedef enum CgenRangePurpose {
    /* Explicit caller classification; never inferred from a source span. */
    CGEN_RANGE_UNCLASSIFIED, CGEN_RANGE_ASSIGNMENT, CGEN_RANGE_CASE_LABEL
} CgenRangePurpose;

typedef struct CgenScalarRange {
    const AstNode *site, *domain;
    const Symbol *routine;
    size_t variant;
    size_t frame;
    CgenScalarOperand value, lower, upper;
    CgenRangePurpose purpose;
} CgenScalarRange;

typedef enum CgenControlKind {
    CGEN_IF_BEGIN, CGEN_BRANCH_BEGIN, CGEN_BRANCH_END, CGEN_IF_END,
    CGEN_LOGICAL_BEGIN, CGEN_LOGICAL_END
} CgenControlKind;
/* IF_BEGIN/END bracket a chain; each branch has BEGIN/END (zero condition
 * denotes else). Logical BEGIN/END bracket the right operand. positive is
 * false for OR. Conditions refer to existing observed Boolean results.
 * These callbacks do not cover loops, case-arm guards or routine activation.
 */
typedef struct CgenControl {
    const AstNode *site;
    const Symbol *routine;
    size_t variant, frame, condition;
    CgenControlKind kind;
    bool positive;
} CgenControl;

typedef struct CgenObserver {
    void *user;
    bool (*scalar_evaluation)(void *user, const CgenScalarEvaluation *evaluation);
    bool (*scalar_range)(void *user, const CgenScalarRange *range);
    bool (*control)(void *user, const CgenControl *control);
} CgenObserver;

/* Record selected existing lowering paths. Metadata replay and deferred
 * placeholders are excluded. Optional runtime checks that were suppressed
 * by policy do not reach the range callback. This is not --list-legality.
 * A false callback aborts staged generation without committing partial C.
 */
bool cgen_program_observed(SemanticContext *context, FILE *output,
    const char *entry, bool checks, const CgenObserver *observer);

#endif
