#ifndef EUCLID_LEGALITY_PROGRAM_H
#define EUCLID_LEGALITY_PROGRAM_H

#include "program.h"
#include "semantic.h"
#include "legality.h"

typedef struct LegalityProgram {
    struct LegalityProgramRecord *records;
    size_t count, capacity;
    size_t *slots, slot_count;
    Diagnostics *diagnostics;
    SourceSpan site;
    bool failed, collected;
} LegalityProgram;

/* Retain original sources and resolved lexical identities for a subsequent
 * obligation collector. Contexts remain borrowed and must outlive this map;
 * do not elaborate/mutate the semantic context after collection. IDs refer
 * to this map (u for units, q for lexical scopes, y for symbols in JSON).
 * A lexical scope is distinct from a dynamic activation/evaluation scope.
 */
void legality_program_init(LegalityProgram *provenance, Diagnostics *diagnostics);
void legality_program_destroy(LegalityProgram *provenance);
bool legality_program_collect(LegalityProgram *provenance,
    const ProgramContext *program, const SemanticContext *semantic);
LegalityId legality_program_unit(const LegalityProgram *provenance, const AstNode *unit);
LegalityId legality_program_scope(const LegalityProgram *provenance, const Scope *scope);
LegalityId legality_program_symbol(const LegalityProgram *provenance, const Symbol *symbol);
LegalityId legality_program_syntax(const LegalityProgram *provenance, const AstNode *syntax);

/* Write members of an open JSON object only after successful collection.
 * This does not claim a complete verifier document or collect obligations.
 */
bool legality_program_write_members(const LegalityProgram *provenance, FILE *stream);

#endif
