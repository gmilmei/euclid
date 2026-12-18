#ifndef EUCLID_RECORD_MODEL_H
#define EUCLID_RECORD_MODEL_H

#include "semantic.h"

/* Borrowed semantic definitions contain no native offsets or C names. */
typedef struct RecordComponent {
    AstNode *declaration, *name;
    ExpressionType type;
    bool is_constant;
    struct RecordComponent *next;
} RecordComponent;

typedef struct RecordAlternative {
    AstNode *arm, *shape, *label;
    ConstantValue lower, upper;
    bool otherwise;
    struct RecordAlternative *next;
} RecordAlternative;

typedef struct RecordTemplate {
    AstNode *syntax;
    RecordComponent *components;
    AstNode *variant, *active_variant;
    ConstantValue tag;
    bool any, parameter;
    RecordAlternative *alternatives;
    size_t count;
    struct RecordTemplate *next;
} RecordTemplate;

/* A fallback can be present while interval bounds are still unresolved.
 * Type matching must then consider possible arms rather than fixing that arm. */
typedef struct RecordVariantSelection {
    RecordAlternative *alternative;
    bool unresolved;
} RecordVariantSelection;

RecordVariantSelection record_model_select_variant(const RecordTemplate *type,
                                                    ConstantValue tag);

RecordTemplate *record_model_get(SemanticContext *context,
                                RecordTemplate **templates, AstNode *syntax);
bool record_model_alternatives(SemanticContext *context, RecordTemplate *type);
void record_model_destroy(RecordTemplate *templates);

typedef enum RecordSyntaxEquality {
    RECORD_SYNTAX_DIFFERENT, RECORD_SYNTAX_EQUAL, RECORD_SYNTAX_NO_MEMORY
} RecordSyntaxEquality;

RecordSyntaxEquality record_model_initializer_equal(AstNode *left, AstNode *right);

/* These comparisons inspect semantic definitions only, never storage layouts. */
AstNode *record_model_actual(Symbol *symbol);
RecordSyntaxEquality record_model_basic_initializer_equal(SemanticContext *context,
                                                         AstNode *left, AstNode *right);
RecordSyntaxEquality record_model_basic_equal(SemanticContext *context,
                                             AstNode *left, AstNode *right);

#endif
