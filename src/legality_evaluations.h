#ifndef EUCLID_LEGALITY_EVALUATIONS_H
#define EUCLID_LEGALITY_EVALUATIONS_H

#include "legality_program.h"

typedef enum LegalityExecutionKind {
    LEGALITY_PROGRAM_EXECUTION, LEGALITY_MODULE_INSTANCE,
    LEGALITY_ROUTINE_INVOCATION, LEGALITY_LOOP_ITERATION, LEGALITY_BLOCK_ENTRY
} LegalityExecutionKind;

typedef struct LegalityEvaluationSite {
    const AstNode *syntax;
    const Symbol *subject;
    LegalityProducerKind kind;
    const char *phase;
} LegalityEvaluationSite;

/* A scope is an execution template, instantiated anew on every dynamic
 * entry. Its lexical identity does not merge recursive calls/loop visits.
 * Inputs are logical references to results already evaluated by lowering;
 * neither function walks expressions or infers their evaluation order.
 * Origins stay borrowed during lowering. Bind them against the final map
 * after semantic elaboration has stopped, before writing any output. Then
 * keep both the document and map unchanged until output is complete.
 */
LegalityId legality_execution_scope(LegalityDocument *document,
    LegalityId parent, LegalityExecutionKind kind,
    Scope *lexical_scope, SourceSpan site);
LegalityId legality_evaluate(LegalityDocument *document,
    LegalityId scope, LegalityId predecessor,
    LegalityId guard, LegalityEvaluationSite site,
    const LegalityId *inputs, size_t count);
bool legality_evaluations_bind(LegalityDocument *document, const LegalityProgram *program);

#endif
