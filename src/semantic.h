#ifndef EUCLID_SEMANTIC_H
#define EUCLID_SEMANTIC_H

#include "diagnostics.h"
#include "token.h"
#include "lexer.h"
#include "ast.h"

typedef enum ScopeKind {
    SCOPE_GLOBAL, SCOPE_MODULE, SCOPE_ROUTINE, SCOPE_BLOCK,
    SCOPE_RECORD, SCOPE_VARIANT, SCOPE_PROTOTYPE, SCOPE_UNIT
} ScopeKind;

typedef enum SymbolKind {
    SYMBOL_TYPE, SYMBOL_CONSTANT, SYMBOL_VARIABLE, SYMBOL_PROCEDURE,
    SYMBOL_FUNCTION, SYMBOL_FIELD, SYMBOL_MODULE, SYMBOL_ENUM_VALUE,
    SYMBOL_PARAMETER, SYMBOL_RESULT, SYMBOL_CONVERTER
} SymbolKind;

typedef enum StandardKind {
    STANDARD_NONE, STANDARD_STRING, STANDARD_STRING_INDEX,
    STANDARD_STRING_MAX, STANDARD_STRING_LENGTH, STANDARD_COMPONENT,
    STANDARD_TYPE_SIZE, STANDARD_TYPE_ALIGNMENT, STANDARD_STORAGE_ADDRESS,
    STANDARD_INTEGER_RANGE, STANDARD_IO, STANDARD_WRITE, STANDARD_WRITE_LN,
    STANDARD_READ, STANDARD_READ_LN, STANDARD_EOF, STANDARD_EOLN, STANDARD_IO_FLUSH,
    STANDARD_IO_READ_LINE, STANDARD_IO_WRITE_FIELD, STANDARD_IO_WRITE_TEXT,
    STANDARD_IO_STATUS_TYPE, STANDARD_TEXT_FILE_TYPE, STANDARD_BINARY_FILE_TYPE,
    STANDARD_FILE_OPEN_READ, STANDARD_FILE_OPEN_WRITE, STANDARD_FILE_OPEN_APPEND,
    STANDARD_FILE_CLOSE, STANDARD_FILE_FLUSH, STANDARD_FILE_IS_OPEN,
    STANDARD_FILE_EOF, STANDARD_FILE_EOLN,
    STANDARD_FILE_READ, STANDARD_FILE_WRITE, STANDARD_FILE_READ_LN, STANDARD_FILE_WRITE_LN,
    STANDARD_FILE_READ_LINE, STANDARD_FILE_WRITE_FIELD, STANDARD_FILE_WRITE_TEXT, STANDARD_FILE_READ_BYTES, STANDARD_FILE_WRITE_BYTES,
    STANDARD_FILE_READ_BYTE, STANDARD_FILE_WRITE_BYTE, STANDARD_FILE_FINALIZE,
    STANDARD_SYSTEM_ZONE, STANDARD_COLLECTION_NIL, STANDARD_COLLECTION_INDEX,
    STANDARD_COLLECTION_NEW, STANDARD_COLLECTION_FREE, STANDARD_COLLECTION_ZONE, STANDARD_COLLECTION_REF_COUNT, STANDARD_COLLECTION_INPUT,
    STANDARD_SCALAR_ABS, STANDARD_SCALAR_ODD, STANDARD_SCALAR_CHR,
    STANDARD_SCALAR_SUCC, STANDARD_SCALAR_PRED, STANDARD_SCALAR_ORD,
    STANDARD_SCALAR_VAL, STANDARD_SCALAR_MIN, STANDARD_SCALAR_MAX,
    STANDARD_REAL_MATH, STANDARD_REAL_FUNCTION, STANDARD_REAL_CONSTANT
} StandardKind;

static inline bool standard_io_procedure(StandardKind kind)
{
    return kind >= STANDARD_WRITE && kind <= STANDARD_READ_LN;
}

static inline bool standard_io_query(StandardKind kind)
{
    return kind == STANDARD_EOF || kind == STANDARD_EOLN;
}

static inline bool standard_file_operation(StandardKind kind)
{
    return kind >= STANDARD_FILE_OPEN_READ && kind <= STANDARD_FILE_WRITE_BYTE;
}
static inline bool standard_file_type(StandardKind kind)
{
    return kind == STANDARD_TEXT_FILE_TYPE || kind == STANDARD_BINARY_FILE_TYPE;
}

/* Intrinsic overloads have fixed arity and ordinary variable-access rules. */
typedef struct FileDataOperation {
    StandardKind kind;
    const char *name;
    size_t arguments;
    unsigned writable_arguments;
} FileDataOperation;
const FileDataOperation *semantic_file_data_operation(StandardKind kind);

typedef struct Scope Scope;
typedef struct ScopeImport ScopeImport;
typedef struct NameDependency {
    struct Symbol *symbol;
    SourceSpan span;
    bool expose;
    struct NameDependency *next, *next_allocated;
} NameDependency;
typedef struct MemberPolicy {
    AstNode *exports;              /* Null denotes an opaque type with no members. */
    struct MemberPolicy *next;
    struct MemberPolicy *next_allocated;
} MemberPolicy;

typedef struct Symbol {
    char *name;
    size_t length;
    SymbolKind kind;
    StandardKind standard;
    AstNode *standard_receiver; /* Borrowed receiver of a standard component. */
    SourceSpan span;
    Scope *scope;
    struct Symbol *next;
    struct Symbol *type_formal; /* Origin of a substituted prototype constant. */
    struct Symbol *projection_origin; /* Declaration before executable scope copying. */
    struct Symbol *constant_origin; /* Original runtime snapshot behind a copied constant. */
    AstNode *declaration;          /* Borrowed AST declaration or enum node. */
    AstNode *definition;           /* Completion, or declaration if not forward. */
    NameDependency *dependencies;
} Symbol;

struct ScopeImport {
    Symbol *symbol;                /* Imported identity, owned by its source scope. */
    SourceSpan span;
    unsigned flags;
    bool implicit;
    ScopeImport *next;
};

struct Scope {
    ScopeKind kind;
    SourceSpan span;
    Scope *parent;
    Symbol *symbols;
    Scope *next_allocated;
    AstNode *owner;                /* Borrowed construct introducing this scope. */
    ScopeImport *imports;
    NameDependency *dependencies;
};

typedef struct TypeExpansion {
    AstNode *source, *arguments, *instance;
    struct TypeExpansion *next;
    Scope *application_scope; /* Null only for closed global module applications. */
} TypeExpansion;

typedef enum BindingDeferral {
    BINDING_DEFER_VARIABLE_ACCESS, BINDING_DEFER_BINDING_MODE,
    BINDING_DEFER_CALL_EFFECT, BINDING_DEFER_ARGUMENT_OVERLAP,
    BINDING_DEFER_IMPORT_RECEIVER, BINDING_DEFER_IMPORT_OVERLAP,
    BINDING_DEFER_IMPORT_PAIRS, BINDING_DEFER_EXPORT_PAIRS,
    BINDING_DEFER_CALL_TARGET, BINDING_DEFER_ASSIGNMENT_ACCESS,
    BINDING_DEFER_COUNT
} BindingDeferral;

typedef struct SemanticContext {
    bool enable_real;
    Scope *current;
    Scope *scopes;
    Diagnostics diagnostics;
    AstContext ast;                /* Owned tree for the token-based entry. */
    AstNode *program;
    AstNode *builtin_program; /* Ordinary declarations backing built-in modules. */
    Scope *predefined;
    size_t deferred_members, deferred_includes, deferred_bindings;
    size_t binding_deferrals[BINDING_DEFER_COUNT];
    bool names_started;
    bool has_fixed_addresses;      /* Source contains absolute storage declarations. */
    bool has_type_preconditions;
    MemberPolicy *member_policies;
    TypeExpansion *record_expansions, *module_expansions;
    NameDependency *dependencies;
    size_t bound_members;          /* Monotone progress counter for name resolution. */
    size_t deferred_bounds;        /* Includes variant and case-end requirements. */
    size_t deferred_types;         /* Checks owned by instantiation, lowering or runtime. */
} SemanticContext;

/* Context owns all scopes, symbols and copied names until destruction.
 * Source file names in spans remain borrowed. No AST is required.
 */
bool semantic_init(SemanticContext *context, FILE *diagnostics);
/* Resource exhaustion is distinct from an unresolved or incompatible type. */
bool semantic_resource_error(SemanticContext *context, AstNode *site, size_t limit, const char *operation);
void semantic_destroy(SemanticContext *context);
Scope *semantic_push_scope(SemanticContext *context, ScopeKind kind,
                           SourceSpan span);
bool semantic_pop_scope(SemanticContext *context);
Symbol *semantic_declare(SemanticContext *context, const Token *name,
                         SymbolKind kind);
const Symbol *scope_find_local(const Scope *scope, const char *name,
                               size_t length);
/* Lexical ancestry only: this does not enforce Euclid import/export rules. */
const Symbol *scope_find_enclosing(const Scope *scope, const char *name,
                                   size_t length);
/* Requires a freshly initialized context. Syntax and declarations only;
 * this is not a type checker. A failed check may leave partial symbols.
 */
bool semantic_check_declarations(SemanticContext *context,
                                  const TokenBuffer *tokens);
/* Requires a fresh context and a successful, unannotated program AST.
 * The caller's AST must outlive the semantic context. Links in that AST
 * remain valid until semantic_destroy; name uses are not resolved yet.
 */
bool semantic_check_ast(SemanticContext *context, AstNode *program);
bool semantic_declare_builtins(SemanticContext *context, AstNode *program);
/* Resolve names and statically known user components after declarations.
 * Missing inference, standard components, export ranges and include loading
 * are reported as deferred counts; this is not a complete semantic checker.
 */
bool semantic_resolve_names(SemanticContext *context);
/* Export contracts precede their local definitions in source order. */
Symbol *semantic_export_name(SemanticContext *context, Scope *scope,
    const char *name, size_t length);
/* Internal second part of name resolution, after unqualified binding. */
bool semantic_resolve_members(SemanticContext *context);
/* Normalize newly resolved module generators during name-resolution progress. */
bool semantic_expand_module_generators(SemanticContext *context, size_t *changes);
AstNode *semantic_fixed_address(AstNode *declaration);
bool semantic_type_has_fixed_address(SemanticContext *context, AstNode *syntax);
void semantic_fixed_address_rules(SemanticContext *context, AstNode *node);
bool semantic_bind_type_members(SemanticContext *context, AstNode *root);
bool semantic_bind_members(SemanticContext *context, bool final);
/* Public interface and implementation shape are separate semantic results. */
typedef struct SemanticTypeView {
    AstNode *shape;
    Symbol *identity;
    MemberPolicy *policy;
    Scope *interface_scope, *expanded_scope;
    bool denotes_type, pending, cycle;
} SemanticTypeView;
SemanticTypeView semantic_type_view(SemanticContext *context, AstNode *expression);
bool semantic_member_exported(MemberPolicy *policy, const char *name, size_t length);
AstNode *semantic_component_shape(SemanticContext *context, AstNode *expression);
bool semantic_check_bindings(SemanticContext *context);
const char *semantic_binding_deferral_name(BindingDeferral reason);
bool semantic_check_definition_rules(SemanticContext *context, bool components);
bool semantic_symbol_is_variable(const Symbol *symbol);
/* Report call rules apply to user routines, not built-in extensions. */
DiagnosticReportSection semantic_call_report_section(const Symbol *symbol);
DiagnosticReportSection semantic_prototype_report_section(const Symbol *symbol);
DiagnosticReportSection semantic_converter_report_section(SemanticContext *context, AstNode *converter);
/* Use the caller's evaluated/cached value; selecting a reference must not
 * start constant evaluation or turn Real/context failures into language rules. */
DiagnosticReportSection semantic_constant_report_section(SemanticContext *context,
    AstNode *expression, ConstantValue value, DiagnosticReportSection section);
bool semantic_check_type_rules(SemanticContext *context);
bool semantic_check_constants(SemanticContext *context);
/* Query only after successful name resolution, with stable AST bindings.
 * Scalar expression information for subsequent lowering. Does not evaluate
 * expressions or complete general prototype/structured-type compatibility.
 */
ExpressionType semantic_expression_type(SemanticContext *context, AstNode *node);
/* Scalar binding equality, including manifest subrange endpoint values.
 * UNKNOWN requires later legality checks; it never establishes equality.
 */
ScalarTypeEquality semantic_scalar_type_equality(SemanticContext *context,
                                                ExpressionType a, ExpressionType b);
bool semantic_check_expressions(SemanticContext *context);
/* Written scalar domains retain opaque identities and prototype arguments. */
bool semantic_require_value_domain(SemanticContext *context, AstNode *required,
    AstNode *provided, AstNode *site);
bool semantic_check_scalar_assignment(SemanticContext *context, AstNode *required,
    AstNode *value, AstNode *site);
bool semantic_check_bounds(SemanticContext *context);
void semantic_check_bound(SemanticContext *context, AstNode *value,
                          AstNode *site, const char *which, const char *component);
void semantic_check_applied_bounds(SemanticContext *context, AstNode *type,
                                   const char *component);
bool semantic_check_end_marker(SemanticContext *context, AstNode *arm);
AstNode *semantic_known_variant_arm(SemanticContext *context, AstNode *variant,
                                     ConstantValue *tag);
bool semantic_check_case_end(SemanticContext *context, AstNode *arm);
Symbol *semantic_type_measure(SemanticContext *context, AstNode *selection);
Symbol *semantic_storage_address(SemanticContext *context, AstNode *selection);
Symbol *semantic_module_measure(SemanticContext *context, Scope *scope,
                                const char *name, SourceSpan span);
AstNode *semantic_literal_string_type(SemanticContext *context, AstNode *literal);
bool semantic_define_standard_types(SemanticContext *context);
bool semantic_define_file_types(SemanticContext *context);
bool semantic_define_real_math(SemanticContext *context);
bool semantic_define_io_control(SemanticContext *context);
bool semantic_static_io_type(AstNode *syntax);
AstNode *semantic_dynamic_variable(SemanticContext *context, AstNode *value);
Symbol *semantic_collection_ref_count(SemanticContext *context, AstNode *selection);
Symbol *semantic_collection_member(SemanticContext *context, AstNode *selection, AstNode *shape);
AstNode *semantic_pointer_collection(ExpressionType type);
AstNode *semantic_pointer_collection_site(ExpressionType type, AstNode *value, AstNode *selection);
AstNode *semantic_pointer_collection_projection(SemanticContext *context, ExpressionType type, AstNode *use);
ScalarTypeEquality semantic_pointer_type_equality(SemanticContext *context, ExpressionType a, ExpressionType b);
ScalarTypeEquality semantic_collection_type_equality(SemanticContext *context, ExpressionType a, ExpressionType b);
/* Collection value identity, independently of compatible object types. */
ScalarTypeEquality semantic_variable_identity_equality(AstNode *a, AstNode *b);
ScalarTypeEquality semantic_collection_part_relation(SemanticContext *context, AstNode *collection, AstNode *variable);
/* Structural storage property; follows variable components and variants,
 * stopping at pointers. Export rights and saved definition contexts differ. */
bool semantic_type_has_collection_state(SemanticContext *context, AstNode *syntax);
bool semantic_type_has_final_action(SemanticContext *context, AstNode *syntax);
void semantic_collection_rules(SemanticContext *context, AstNode *node);
Symbol *semantic_string_member(SemanticContext *context, AstNode *shape,
                                const char *name);
AstNode *semantic_string_length(AstNode *receiver, bool *literal, AstNode **application);
bool semantic_check_string_argument(Diagnostics *diagnostics, AstNode *actual,
                                     ConstantValue value);
Symbol *semantic_value_type(SemanticContext *context, AstNode *selection, AstNode *shape);
Symbol *semantic_array_index(SemanticContext *context, AstNode *selection, AstNode *shape);
Symbol *semantic_scalar_member(SemanticContext *context, AstNode *shape, const char *name);
bool semantic_instantiate_types(SemanticContext *context);
AstNode *semantic_instantiate_application(SemanticContext *context, AstNode *node);
AstNode *semantic_refine_parameter_variant(SemanticContext *context, AstNode *source, AstNode *arm);
bool semantic_parameter_tag(SemanticContext *context, AstNode *value);
AstNode *semantic_discriminant_type(SemanticContext *context, AstNode *binding);
AstNode *semantic_refine_record_variant(SemanticContext *context, AstNode *source,
                                         ConstantValue tag);
Symbol *semantic_project_array_component(SemanticContext *context, AstNode *selection);
Symbol *semantic_project_array_index(SemanticContext *context, AstNode *selection);
Symbol *semantic_project_type_parameter(SemanticContext *context, AstNode *selection);
Symbol *semantic_project_scalar_member(SemanticContext *context, AstNode *selection);

bool semantic_checking_enabled(Scope *scope);

#endif
