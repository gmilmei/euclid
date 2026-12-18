#ifndef EUCLID_TYPE_ACCESS_H
#define EUCLID_TYPE_ACCESS_H

#include "semantic.h"
#include "ast_nodes.h"

/* Follow substituted constant aliases without treating a marker as a value. */
AstNode *semantic_actual_marker(AstNode *node);

/* Transparent enumerations are the same ordered sequence of value names. */
bool semantic_enum_equal(const AstNode *left, const AstNode *right);

/* The qualifier retains arguments independently of the nominal Enum node. */
AstNode *semantic_enum_value_type_syntax(SemanticContext *context, AstNode *value);

/* A symbolic type use. These borrowed views describe public identity,
 * executable shape and metadata provenance independently of native layouts.
 * No receiver, argument expression or array element is evaluated here. */
typedef enum TypeAccessPart {
    TYPE_ACCESS_VIEW = 1, TYPE_ACCESS_IDENTITY = 2, TYPE_ACCESS_METADATA = 4,
    TYPE_ACCESS_SELECTION = 8, TYPE_ACCESS_COMPONENT = 16,
    TYPE_ACCESS_ALL = 31
} TypeAccessPart;

typedef struct TypeAccess {
    AstNode *syntax;
    SemanticTypeView view;
    Symbol *identity;
    AstNode *selection;       /* First value-selected module definition. */
    AstNode *metadata;        /* Existing array/record supplying its type. */
    AstNode *exporter;        /* Selected alias retaining that metadata. */
    size_t components;       /* Array dimensions removed from metadata. */
    AstNode *component;       /* Retained component or inheriting namespace. */
    AstNode *component_array;
} TypeAccess;

TypeAccess semantic_type_access(SemanticContext *context, AstNode *syntax, Scope *use_scope, unsigned parts);
AstNode *semantic_type_component_array(SemanticContext *context, AstNode *type);
AstNode *semantic_type_component_receiver(AstNode *type, const char *component);
AstNode *semantic_type_exporting_path(SemanticContext *context, AstNode *application);
bool semantic_receiver_requires_snapshot(SemanticContext *context, AstNode *receiver);
AstNode *semantic_value_type_syntax(AstNode *value);
/* One written step, without resolving aliases or evaluating a receiver.
 * Untyped constants and bindings retain their original value expression. */
AstNode *semantic_declaration_type_syntax(AstNode *declaration);
AstNode *semantic_type_alias_target(AstNode *syntax);
bool semantic_closed_module_domain(SemanticContext *context, AstNode *syntax);
Symbol *semantic_module_body_identifier(AstNode *type);
Symbol *semantic_type_identity(AstNode *syntax, Scope *use_scope);
/* Instantiated exporting scopes retain the owner's prototype arguments. */
AstNode *semantic_scalar_exporting_module(SemanticContext *context, AstNode *syntax);
AstNode *semantic_enclosing_module(AstNode *module);
bool semantic_scalar_context_arguments(SemanticContext *context, AstNode *syntax, AstNodes *arguments);
/* Borrow a substituted actual by its original formal, retaining alias recipes. */
AstNode *semantic_type_argument(AstNode *syntax, Symbol *formal);
/* Check every public boundary, expanding accepted aliases in their own scope. */
bool semantic_operation_exported(AstNode *list, const char *operation);
bool semantic_type_operation_visible(AstNode *syntax, Scope *use_scope, const char *operation);

#endif
