#ifndef EUCLID_AST_H
#define EUCLID_AST_H

#include "diagnostics.h"
#include "lexer.h"
#include "constants.h"
#include "types.h"

typedef enum AstKind {
    AST_NAME, AST_LITERAL, AST_UNARY, AST_BINARY, AST_APPLY, AST_SELECT,
    AST_DEREFERENCE, AST_RANGE, AST_ENUMERATION, AST_ALL, AST_ACTUAL,
    AST_PROGRAM, AST_INCLUDE, AST_TYPE_DECL, AST_CONST_DECL, AST_VAR_DECL,
    AST_PROCEDURE_DECL, AST_FUNCTION_DECL, AST_CONVERTER_DECL, AST_BIND_DECL,
    AST_PARAMETERS, AST_PARAMETER, AST_RESULT, AST_ROUTINE_BODY, AST_BLOCK,
    AST_SCOPE, AST_ASSERT, AST_PRECONDITION, AST_POSTCONDITION, AST_INVARIANT,
    AST_INITIAL_ACTION, AST_FINAL_ACTION, AST_FORWARD, AST_CODE,
    AST_STRUCTURED_CONSTANT, AST_ARRAY_TYPE, AST_SET_TYPE, AST_POINTER_TYPE,
    AST_COLLECTION_TYPE, AST_RECORD_TYPE, AST_MODULE_TYPE, AST_VARIANT,
    AST_VARIANT_ARM, AST_IMPORT, AST_EXPORTS, AST_EXPORT_ITEM, AST_BINDING,
    AST_ADDRESS, AST_BITS, AST_INITIALIZER, AST_ASSIGN, AST_CALL_STATEMENT,
    AST_IF, AST_BRANCH, AST_LOOP, AST_FOR, AST_CASE, AST_CASE_ARM, AST_LABELS,
    AST_RETURN, AST_EXIT, AST_GUARD, AST_DISCRIMINANT, AST_SYMBOL, AST_UNIT
} AstKind;

enum { AST_MAX_CHILDREN = 16 };

enum AstFlags {
    AST_FLAG_PERVASIVE = 1u << 0, AST_FLAG_INLINE = 1u << 1,
    AST_FLAG_CONST = 1u << 2, AST_FLAG_READONLY = 1u << 3,
    AST_FLAG_VAR = 1u << 4, AST_FLAG_PACKED = 1u << 5,
    AST_FLAG_MACHINE = 1u << 6, AST_FLAG_COUNTED = 1u << 7,
    AST_FLAG_CHECKABLE = 1u << 8, AST_FLAG_CHECKED = 1u << 9,
    AST_FLAG_UNCHECKED = 1u << 10, AST_FLAG_DECREASING = 1u << 11,
    AST_FLAG_OTHERWISE = 1u << 12, AST_FLAG_BOUND = 1u << 13,
    AST_FLAG_DECLARATION = 1u << 14, AST_FLAG_FORWARD = 1u << 15,
    AST_FLAG_THUS = 1u << 16, AST_FLAG_ANNOTATION = 1u << 17
};

typedef enum AstOperator {
    AST_NEGATE, AST_NOT, AST_ADD, AST_SUBTRACT, AST_MULTIPLY, AST_DIVIDE,
    AST_MODULO, AST_XOR, AST_EQUAL, AST_NOT_EQUAL, AST_LESS, AST_LESS_EQUAL,
    AST_GREATER, AST_GREATER_EQUAL, AST_IN, AST_NOT_IN, AST_AND, AST_OR,
    AST_IMPLIES, AST_REAL_DIVIDE
} AstOperator;

typedef struct AstNode AstNode;
struct Scope;
struct Symbol;
struct MemberPolicy;

struct AstNode {
    AstKind kind;
    SourceSpan span;
    SourceSpan end_span;          /* Closing identifier or type keyword. */
    size_t first_token, next_token;
    unsigned flags;
    unsigned parentheses;        /* Grouping retained for scalar/aggregate ambiguity. */
    AstNode *end_name;
    AstNode *next;                /* Argument or enumerated-value list. */
    AstNode *next_allocated;      /* Context ownership; not a tree edge. */
    struct Scope *scope;          /* Containing or introduced semantic scope. */
    struct Symbol *symbol;        /* Declaration or resolved identifier. */
    struct MemberPolicy *member_policy;
    struct Scope *interface_scope;
    AstNode *binding_restriction;  /* Export entry limiting this component. */
    AstNode *allocation_type;     /* Concrete object type selected by collection New. */
    AstNode *type_instance;       /* Owned semantic expansion of a type application. */
    AstNode *type_definition;     /* Projected alias expression in its application scope. */
    AstNode *type_template;       /* Borrowed source of an expanded type definition. */
    AstNode *type_arguments;      /* Substituted formal/actual pairs for validation. */
    struct Scope *argument_scope; /* Original scope of a substituted actual or precondition. */
    AstNode *type_preconditions;  /* Ordered declaration/application preconditions. */
    AstNode *precondition_declaration; /* Source declaration owning a type assertion. */
    bool allocation_argument;    /* Explicit New actual replacing an unknown. */
    bool type_instance_checked, type_arguments_checked;
    bool type_instance_lazy;
    bool projected_receiver;    /* Keep snapshots in receiver-derived applications. */
    bool member_checked, member_collected;
    SourceSpan operator_span;
    ConstantValue constant;
    ConstantSet *set_constants;   /* Owned immutable constant payloads. */
    unsigned constant_state;     /* Unevaluated, active, or cached. */
    ConstantClass constant_class;
    unsigned constant_class_state;
    AstNode *standard_argument;   /* Contextual dependency; not a tree edge. */
    struct Scope *component_scope; /* Compiler-owned standard component cache. */
    ExpressionType expression_type;
    unsigned expression_type_state; /* Unevaluated, active, or cached. */
    union {
        struct { char *data; size_t length; } text;
        struct {
            TokenKind kind; char *text; size_t length; SourceSpan spelling_span;
        } literal;
        struct { AstOperator op; AstNode *operand; } unary;
        struct { AstOperator op; AstNode *left, *right; } binary;
        struct { AstNode *callee, *arguments; } apply;
        struct {
            AstNode *base; char *field; size_t length; SourceSpan field_span;
        } select;
        struct { AstNode *operand; } dereference;
        struct { AstNode *lower, *upper; } range;
        struct { AstNode *values; } enumeration;
        struct { AstNode *includes, *declarations; } program;
        struct { AstNode *names, *path, *unit; } include;
        struct {
            AstNode *names, *type, *value, *parameters, *result, *pre, *body;
            AstNode *address;
        } declaration;
        struct { AstNode *name, *source_type, *target_type; } converter;
        struct { AstNode *items; } list;
        struct { AstNode *value; } single;
        struct { AstNode *imports, *pre, *post, *body; } routine;
        struct { AstNode *declarations, *statements; } scope;
        struct { AstNode *condition, *abstraction; } assertion;
        struct {
            AstNode *index, *element, *count, *zone, *members, *name;
            AstNode *imports, *exports, *initial, *invariant, *final, *alignment;
        } type_form;
        struct { AstNode *tag, *default_value, *arms, *selected; } variant;
        struct { AstNode *labels, *body, *end_label, *discriminant; } arm;
        struct { AstNode *items, *thus; } import;
        struct { AstNode *target, *with; } export;
        struct { AstNode *name, *value, *arm, *group; } binding;
        struct { AstNode *value, *bits; } address;
        struct { AstNode *target, *value; } assignment;
        struct { AstNode *condition, *body; } branch;
        struct { AstNode *name, *generator, *body; } for_stmt;
        struct { AstNode *selector, *arms; } case_stmt;
        struct { AstNode *value, *guard; } transfer;
    } as;
};

typedef struct AstContext {
    AstNode *nodes;
    Diagnostics diagnostics;
} AstContext;

/* Names and literal spellings are copied; source file names remain borrowed.
 * Token indices describe the original input and do not own the token buffer.
 */
void ast_context_init(AstContext *context, FILE *diagnostics);
void ast_context_destroy(AstContext *context);
AstNode *ast_parse_expression(AstContext *context, const TokenBuffer *tokens);
AstNode *ast_parse_program(AstContext *context, const TokenBuffer *tokens);
const char *ast_operator_name(AstOperator op);
const char *ast_kind_name(AstKind kind);
bool ast_dump(FILE *stream, const AstNode *root);
/* Direct child-list heads in source order; follow next for each list.
 * Closing names are metadata and are excluded. Capacity must be at least AST_MAX_CHILDREN.
 */
size_t ast_children(AstNode *node, AstNode **children);
/* Compilation omits abstraction functions, which the manual treats as comments.
 * Source-oriented tools and owned copies retain the complete child list. */
size_t ast_compilation_children(AstNode *node, AstNode **children);
/* Mutable slots for the same child-list heads, for owned AST copies. */
size_t ast_child_slots(AstNode *node, AstNode ***children);

void ast_release_constant_data(AstNode *node);

#endif
