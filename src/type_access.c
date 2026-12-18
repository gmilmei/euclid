#include "type_access.h"
#include "scalar_standard.h"
#include "node_chain.h"
#include <string.h>

bool semantic_enum_equal(const AstNode *left, const AstNode *right)
{
    if (left == right) return true;
    if (!left || !right || left->kind != AST_ENUMERATION || right->kind != AST_ENUMERATION) return false;
    const AstNode *a = left->as.enumeration.values, *b = right->as.enumeration.values;
    for (; a && b; a = a->next, b = b->next)
        if (a->as.text.length != b->as.text.length ||
            memcmp(a->as.text.data, b->as.text.data, a->as.text.length)) return false;
    return !a && !b;
}

AstNode *semantic_actual_marker(AstNode *node)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, node)) {
        if (node->kind == AST_ACTUAL) return node;
        if (node->kind == AST_SELECT && node->standard_argument) node = node->standard_argument;
        else if ((node->kind == AST_NAME || node->kind == AST_SELECT) && node->symbol &&
            node->symbol->declaration && node->symbol->declaration->kind == AST_CONST_DECL)
            node = node->symbol->declaration->as.declaration.value;
        else break;
    }
    return NULL;
}

AstNode *semantic_enum_value_type_syntax(SemanticContext *context, AstNode *value)
{
    if (!value || value->kind != AST_SELECT || !value->symbol || value->symbol->kind != SYMBOL_ENUM_VALUE)
        return NULL;
    AstNode *qualifier = value->as.select.base;
    ExpressionType type = context ? semantic_expression_type(context, qualifier) : qualifier->expression_type;
    if (type.kind == TYPE_ENUM) return qualifier;
    /* A bound enum value need not have evaluated its qualifier's type yet. */
    if (!context && type.kind == TYPE_UNKNOWN) {
        NodeChain chain = {0};
        AstNode *shape = qualifier;
        while (node_chain_visit(&chain, shape)) {
            if (shape->kind == AST_ENUMERATION) return qualifier;
            if (shape->kind == AST_APPLY) shape = shape->type_instance ? shape->type_instance : shape->as.apply.callee;
            else shape = shape->symbol ? semantic_declaration_type_syntax(shape->symbol->declaration) : NULL;
        }
    }
    return NULL;
}

AstNode *semantic_declaration_type_syntax(AstNode *declaration)
{
    if (!declaration) return NULL;
    switch (declaration->kind) {
    case AST_FUNCTION_DECL:
        return declaration->as.declaration.result ? declaration->as.declaration.result->as.declaration.type : NULL;
    case AST_BINDING: return declaration->as.binding.value;
    case AST_TYPE_DECL: case AST_VAR_DECL: case AST_CONST_DECL: case AST_PARAMETER: case AST_RESULT:
        return declaration->as.declaration.type ? declaration->as.declaration.type : declaration->as.declaration.value;
    default: return NULL;
    }
}

AstNode *semantic_type_alias_target(AstNode *syntax)
{
    if (!syntax || (syntax->kind != AST_NAME && syntax->kind != AST_SELECT) ||
        !syntax->symbol || syntax->symbol->kind != SYMBOL_TYPE) return NULL;
    AstNode *declaration = syntax->symbol->definition ? syntax->symbol->definition : syntax->symbol->declaration;
    return declaration && declaration->kind == AST_TYPE_DECL ? declaration->as.declaration.type : NULL;
}

AstNode *semantic_type_component_receiver(AstNode *type, const char *component)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, type)) {
        if (type->kind == AST_SELECT && !strcmp(type->as.select.field, component)) return type->as.select.base;
        type = semantic_type_alias_target(type);
    }
    return NULL;
}

static AstNode *metadata_source(SemanticContext *context, AstNode *type, size_t *components, AstNode **owner)
{
    *components = 0;
    *owner = NULL;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, type)) {
        if (type->kind == AST_SELECT && !strcmp(type->as.select.field, "ComponentType")) {
            (*components)++;
            type = type->as.select.base;
            continue;
        }
        if (type->kind == AST_SELECT && !strcmp(type->as.select.field, "ItsType")) {
            type = type->as.select.base;
            continue;
        }
        ExpressionType value = semantic_expression_type(context, type);
        if (!value.denotes_type && (value.kind == TYPE_ARRAY || value.kind == TYPE_RECORD)) return type;
        if ((type->kind == AST_NAME || type->kind == AST_SELECT) &&
                 type->symbol && type->symbol->kind == SYMBOL_TYPE) {
            if (!*owner && type->kind == AST_SELECT &&
                !semantic_expression_type(context, type->as.select.base).denotes_type)
                *owner = type;
            type = semantic_type_alias_target(type);
        } else break;
    }
    return NULL;
}

AstNode *semantic_type_component_array(SemanticContext *context, AstNode *type)
{
    size_t components;
    AstNode *owner;
    AstNode *receiver = metadata_source(context, type, &components, &owner);
    return components && receiver && semantic_expression_type(context, receiver).kind == TYPE_ARRAY ? receiver : NULL;
}

static AstNode *component_qualifier(SemanticContext *context, AstNode *type)
{
    AstNodes pending = {0}, visited = {0};
    AstNode *result = NULL, *site = type;
    if (!ast_nodes_push(&pending, type)) goto exhausted;
    while (pending.count) {
        type = pending.items[--pending.count];
        site = type;
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i] == type) { seen = true; break; }
        if (seen) continue;
        if (!ast_nodes_push(&visited, type)) goto exhausted;
        if (semantic_type_component_array(context, type)) { result = type; break; }
        if (type->kind == AST_APPLY && semantic_expression_type(context, type).denotes_type) {
            /* Search the instantiated definition before the generic callee. */
            AstNode *definition = type->type_instance ? type->type_instance->type_definition : NULL;
            if (!ast_nodes_push(&pending, type->as.apply.callee) ||
                !ast_nodes_push(&pending, definition)) goto exhausted;
        } else if (type->kind == AST_SELECT &&
                   semantic_expression_type(context, type->as.select.base).denotes_type) {
            if (!ast_nodes_push(&pending, type->as.select.base)) goto exhausted;
        } else if (type->kind == AST_NAME && type->symbol && type->symbol->kind == SYMBOL_TYPE) {
            if (!ast_nodes_push(&pending, semantic_type_alias_target(type))) goto exhausted;
        }
    }
    ast_nodes_dispose(&pending);
    ast_nodes_dispose(&visited);
    return result;

exhausted:
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->span,
        "out of memory while resolving a component qualifier");
    ast_nodes_dispose(&pending);
    ast_nodes_dispose(&visited);
    return NULL;
}

bool semantic_receiver_requires_snapshot(SemanticContext *context, AstNode *receiver)
{
    while (receiver) {
        AstNode *callee = receiver->kind == AST_APPLY ? receiver->as.apply.callee : receiver;
        if (callee->symbol && callee->symbol->kind == SYMBOL_FUNCTION) return true;
        if (receiver->kind == AST_APPLY &&
            semantic_expression_type(context, callee).kind == TYPE_ARRAY) return true;
        if (receiver->kind == AST_SELECT) receiver = receiver->as.select.base;
        else if (receiver->kind == AST_APPLY) receiver = receiver->as.apply.callee;
        else break;
    }
    return false;
}

AstNode *semantic_type_exporting_path(SemanticContext *context, AstNode *application)
{
    AstNode *callee = application->as.apply.callee;
    if (callee->kind == AST_SELECT) return callee;
    AstNode *source = semantic_type_alias_target(callee);
    AstNode *name = source && source->kind == AST_APPLY ? source->as.apply.callee : source;
    /* A named alias can select an existing value before the first projected
     * factory path. Preserve that exporter just like a direct selection. */
    AstNode *instance = application->type_instance;
    AstNode *projected = instance ? instance->type_definition : NULL;
    AstNode *tail = projected && projected->kind == AST_APPLY ? projected->as.apply.callee : projected;
    bool namespace_tail = tail && tail->kind == AST_SELECT &&
        semantic_expression_type(context, tail->as.select.base).denotes_type;
    if (name && name->kind == AST_SELECT &&
        !semantic_expression_type(context, name->as.select.base).denotes_type &&
        (!semantic_receiver_requires_snapshot(context, name->as.select.base) || namespace_tail)) return callee;
    return projected ? projected : callee;
}

static AstNode *selected_definition(SemanticContext *context, AstNode *syntax)
{
    /* Cyclic type aliases have already been rejected by semantic analysis. */
    while (syntax) {
        if (syntax->kind == AST_APPLY) {
            syntax = semantic_type_exporting_path(context, syntax);
            continue;
        }
        if (syntax->kind != AST_NAME && syntax->kind != AST_SELECT) return NULL;
        if (semantic_static_io_type(syntax)) { syntax = semantic_type_alias_target(syntax); continue; }
        if (syntax->kind == AST_SELECT) {
            AstNode *base = syntax->as.select.base;
            AstNode *shape = semantic_component_shape(context, base);
            if (!semantic_expression_type(context, base).denotes_type && shape && shape->kind == AST_MODULE_TYPE)
                return syntax;
            AstNode *selection = selected_definition(context, base);
            if (selection) return selection;
        }
        syntax = semantic_type_alias_target(syntax);
    }
    return NULL;
}

AstNode *semantic_value_type_syntax(AstNode *value)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, value)) {
        Symbol *standard = value->symbol;
        if (value->kind == AST_APPLY) standard = value->as.apply.callee->symbol;
        bool scalar_bound = value->kind == AST_SELECT && standard && standard->standard == STANDARD_COMPONENT &&
            (!strcmp(value->as.select.field, "first") || !strcmp(value->as.select.field, "last"));
        if (standard && (scalar_bound || scalar_standard_returns_domain(standard->standard))) {
            AstNode *receiver = scalar_bound ? value->as.select.base : standard->standard_receiver;
            if (!receiver || receiver->expression_type.denotes_type ||
                (receiver->symbol && receiver->symbol->kind == SYMBOL_TYPE) ||
                receiver->kind == AST_RANGE || receiver->kind == AST_ENUMERATION || receiver->kind == AST_SYMBOL)
                return receiver;
            value = receiver; continue;
        }
        AstNode *enumeration = semantic_enum_value_type_syntax(NULL, value);
        if (enumeration) return enumeration;
        AstNode *collection = value->kind == AST_DEREFERENCE ?
            semantic_pointer_collection(value->as.dereference.operand->expression_type) :
            value->kind == AST_APPLY && value->as.apply.callee->expression_type.kind == TYPE_COLLECTION ?
                value->as.apply.callee : NULL;
        AstNode *shape = collection ? collection->expression_type.identity : NULL;
        if (shape && shape->kind == AST_COLLECTION_TYPE) return shape->as.type_form.element;
        if (value->kind == AST_APPLY) {
            AstNode *base = value->as.apply.callee;
            if (base->expression_type_state == 2 && base->expression_type.kind == TYPE_ARRAY &&
                !(base->symbol && (base->symbol->kind == SYMBOL_FUNCTION || base->symbol->kind == SYMBOL_CONVERTER)))
                return base->expression_type.identity->as.type_form.element;
            value = base; continue;
        }
        Symbol *symbol = value->symbol;
        AstNode *d = symbol ? (symbol->definition ? symbol->definition : symbol->declaration) : NULL;
        if (!d) return NULL;
        if (d->kind == AST_MODULE_TYPE) return d;
        if (d->kind == AST_CONVERTER_DECL) return d->as.converter.target_type;
        /* The public signature supplies a function result even when a
         * separate body is the symbol's current definition. */
        if (d->kind == AST_FUNCTION_DECL) return semantic_declaration_type_syntax(symbol->declaration);
        AstNode *syntax = semantic_declaration_type_syntax(d);
        if (d->kind == AST_BINDING || (d->kind == AST_CONST_DECL && !d->as.declaration.type)) value = syntax;
        else return syntax;
    }
    return NULL;
}

Symbol *semantic_module_body_identifier(AstNode *type)
{
    AstNode *origin = type->type_template ? type->type_template : type;
    Scope *scope = origin->scope ? origin->scope->parent : NULL;
    if (scope && scope->kind == SCOPE_PROTOTYPE && scope->owner && scope->owner->kind == AST_TYPE_DECL)
        return scope->owner->as.declaration.names->symbol;
    for (Symbol *symbol = scope ? scope->symbols : NULL; symbol; symbol = symbol->next) {
        AstNode *d = symbol->definition ? symbol->definition : symbol->declaration;
        if (symbol->kind == SYMBOL_TYPE && d && d->kind == AST_TYPE_DECL && d->as.declaration.type == origin)
            return symbol;
    }
    return NULL;
}

Symbol *semantic_type_identity(AstNode *syntax, Scope *use_scope)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        if (semantic_static_io_type(syntax)) { syntax = semantic_type_alias_target(syntax); continue; }
        if (syntax->kind == AST_APPLY) { syntax = syntax->as.apply.callee; continue; }
        if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType")) {
            syntax = semantic_value_type_syntax(syntax->as.select.base);
            continue;
        }
        if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ComponentType") &&
            syntax->symbol && syntax->symbol->standard == STANDARD_COMPONENT) {
            AstNode *definition = syntax->symbol->declaration;
            AstNode *type = definition ? definition->as.declaration.type : NULL;
            if (type) {
                syntax = type->kind == AST_MODULE_TYPE && type->type_template ? type->type_template : type;
                continue; /* The component introduces no opaque identity. */
            }
        }
        Symbol *symbol = syntax->symbol;
        if (syntax->kind == AST_MODULE_TYPE && (!symbol || symbol->kind != SYMBOL_TYPE))
            return semantic_module_body_identifier(syntax);
        if (!symbol || symbol->kind != SYMBOL_TYPE) return NULL;
        AstNode *d = symbol->definition ? symbol->definition : symbol->declaration;
        if (!d || d->kind != AST_TYPE_DECL) return NULL;
        AstNode *type = d->as.declaration.type;
        if (type && type->kind == AST_MODULE_TYPE) return symbol;
        Scope *scope = symbol->scope;
        bool local = false;
        for (Scope *use = use_scope; use; use = use->parent)
            if (use == scope) { local = true; break; }
        if (!local && scope && scope->kind == SCOPE_MODULE) {
            AstNode *exports = scope->owner->as.type_form.exports;
            for (AstNode *e = exports ? exports->as.list.items : NULL; e; e = e->next)
                if (e->as.export.target->symbol == symbol) return symbol;
        }
        syntax = type;
    }
    return NULL;
}

AstNode *semantic_type_argument(AstNode *syntax, Symbol *formal)
{
    if (formal && formal->projection_origin) formal = formal->projection_origin;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        for (AstNode *a = syntax->type_arguments; a; a = a->next) {
            Symbol *name = a->as.declaration.names->symbol;
            if (name && name->projection_origin) name = name->projection_origin;
            if (name == formal) return a;
        }
        if (syntax->kind == AST_APPLY) syntax = syntax->as.apply.callee;
        else if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType"))
            syntax = semantic_value_type_syntax(syntax->as.select.base);
        else if (syntax->symbol) syntax = semantic_declaration_type_syntax(
            syntax->symbol->definition ? syntax->symbol->definition : syntax->symbol->declaration);
        else break;
    }
    return NULL;
}

AstNode *semantic_scalar_exporting_module(SemanticContext *context, AstNode *syntax)
{
    if (syntax && !semantic_expression_type(context, syntax).denotes_type)
        syntax = semantic_value_type_syntax(syntax);
    Symbol *identity = semantic_type_identity(syntax, NULL);
    if (!identity) return NULL;
    if (identity->projection_origin) identity = identity->projection_origin;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        if (syntax->kind == AST_APPLY) { syntax = syntax->as.apply.callee; continue; }
        if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType")) {
            syntax = semantic_value_type_syntax(syntax->as.select.base); continue;
        }
        Symbol *symbol = syntax->symbol;
        Symbol *original = symbol && symbol->projection_origin ? symbol->projection_origin : symbol;
        if (original == identity) {
            if (syntax->kind == AST_SELECT) {
                AstNode *owner = semantic_component_shape(context, syntax->as.select.base);
                if (owner && owner->kind == AST_MODULE_TYPE) return owner;
            }
            for (Scope *scope = symbol->scope; scope; scope = scope->parent)
                if (scope->kind == SCOPE_MODULE) return scope->owner;
        }
        syntax = semantic_type_alias_target(syntax);
    }
    return NULL;
}

AstNode *semantic_enclosing_module(AstNode *module)
{
    for (Scope *scope = module && module->scope ? module->scope->parent : NULL; scope; scope = scope->parent)
        if (scope->kind == SCOPE_MODULE) return scope->owner;
    return NULL;
}

static bool scalar_context_arguments(SemanticContext *context, AstNode *syntax,
    Symbol *prototype, AstNodes *arguments)
{
    AstNode *parameters = prototype && prototype->declaration ? prototype->declaration->as.declaration.parameters : NULL;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            AstNode *actual = semantic_type_argument(syntax, name->symbol);
            if (!actual) continue;
            bool found = false;
            for (size_t i = 0; i < arguments->count; i++) if (arguments->items[i] == actual) found = true;
            if (!found && !ast_nodes_push(arguments, actual)) {
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, syntax->span,
                    "out of memory while retaining an opaque scalar context");
                return false;
            }
        }
    return true;
}

bool semantic_scalar_context_arguments(SemanticContext *context, AstNode *syntax, AstNodes *arguments)
{
    if (!syntax) return true;
    ExpressionType type = semantic_expression_type(context, syntax);
    if ((type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM) && type.kind != TYPE_REAL && type.kind != TYPE_STORAGE_UNIT &&
        type.kind != TYPE_SET && type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) return true;
    if (!type.denotes_type) syntax = semantic_value_type_syntax(syntax);
    if (!syntax) return true;
    Symbol *identity = semantic_type_identity(syntax, NULL);
    if (!identity) return true;
    if (!scalar_context_arguments(context, syntax, identity, arguments)) return false;
    for (AstNode *owner = semantic_scalar_exporting_module(context, syntax); owner; owner = semantic_enclosing_module(owner))
        if (!scalar_context_arguments(context, owner, semantic_module_body_identifier(owner), arguments)) return false;
    return true;
}

bool semantic_operation_exported(AstNode *list, const char *operation)
{
    for (AstNode *e = list ? list->as.list.items : NULL; e; e = e->next) {
        AstNode *target = e->as.export.target;
        if ((target->kind == AST_SYMBOL || target->kind == AST_NAME) && !strcmp(target->as.text.data, operation)) return true;
    }
    return false;
}

bool semantic_type_operation_visible(AstNode *syntax, Scope *use_scope, const char *operation)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        for (MemberPolicy *policy = syntax->member_policy; policy; policy = policy->next)
            if (!semantic_operation_exported(policy->exports, operation)) return false;
        if (syntax->kind == AST_APPLY) { syntax = syntax->as.apply.callee; continue; }
        if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType")) {
            AstNode *type = semantic_value_type_syntax(syntax->as.select.base);
            if (!type && syntax->symbol)
                type = semantic_declaration_type_syntax(syntax->symbol->declaration);
            syntax = type; continue;
        }
        if (syntax->kind == AST_ARRAY_TYPE || syntax->kind == AST_RECORD_TYPE ||
            syntax->kind == AST_SET_TYPE || syntax->kind == AST_POINTER_TYPE ||
            syntax->kind == AST_RANGE || syntax->kind == AST_ENUMERATION ||
            syntax->kind == AST_SYMBOL) return true;
        if (syntax->kind == AST_MODULE_TYPE)
            return semantic_operation_exported(syntax->as.type_form.exports, operation);
        Symbol *symbol = syntax->symbol;
        if (!symbol || symbol->kind != SYMBOL_TYPE) return false;
        AstNode *d = symbol->definition ? symbol->definition : symbol->declaration;
        if (!d) return symbol->scope && symbol->scope->kind == SCOPE_GLOBAL;
        if (d->kind != AST_TYPE_DECL) return false;
        bool local = false;
        for (Scope *scope = use_scope; scope; scope = scope->parent)
            if (scope == symbol->scope) { local = true; break; }
        if (!local && symbol->scope->kind == SCOPE_MODULE) {
            AstNode *exports = symbol->scope->owner->as.type_form.exports;
            AstNode *item = exports ? exports->as.list.items : NULL;
            while (item && item->as.export.target->symbol != symbol) item = item->next;
            if (!item || !semantic_operation_exported(item->as.export.with, operation)) return false;
        }
        /* An accepted alias is expanded in its own defining scope. Private
         * implementation aliases need not be separately reexported. */
        use_scope = symbol->scope;
        syntax = d->as.declaration.type;
        if (syntax && syntax->kind == AST_MODULE_TYPE) return semantic_operation_exported(syntax->as.type_form.exports, operation);
    }
    return false;
}

TypeAccess semantic_type_access(SemanticContext *context, AstNode *syntax, Scope *use_scope, unsigned parts)
{
    if (!syntax) return (TypeAccess){0};
    TypeAccess access = {.syntax = syntax};
    if (parts & TYPE_ACCESS_VIEW) access.view = semantic_type_view(context, syntax);
    if (parts & TYPE_ACCESS_IDENTITY) access.identity = semantic_type_identity(syntax, use_scope);
    if (parts & TYPE_ACCESS_METADATA)
        access.metadata = metadata_source(context, syntax, &access.components, &access.exporter);
    if (parts & TYPE_ACCESS_SELECTION) access.selection = selected_definition(context, syntax);
    if (parts & TYPE_ACCESS_COMPONENT) {
        access.component = component_qualifier(context, syntax);
        access.component_array = access.component ? semantic_type_component_array(context, access.component) : NULL;
    }
    return access;
}
