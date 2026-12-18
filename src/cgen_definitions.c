#include "cgen_definitions.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_machine.h"
#include "cgen_routines.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "cgen_collections.h"
#include "type_access.h"
#include "node_chain.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef enum ModuleApplicationPart {
    MODULE_APPLICATION_ALL, MODULE_APPLICATION_ALIASES, MODULE_APPLICATION_BODY,
    MODULE_APPLICATION_CALLER, MODULE_APPLICATION_EXPORTED
} ModuleApplicationPart;

static bool module_scope_contains(ModuleNamespace *module, Scope *scope);
static bool module_scope_matches(ModuleNamespace *module, Scope *scope);

AstNode *cgen_type_component_receiver(AstNode *type, const char *component)
{
    return semantic_type_component_receiver(type, component);
}

AstNode *cgen_array_index_receiver(AstNode *type)
{
    return cgen_type_component_receiver(type, "IndexType");
}

/* Follow aliases to saved structured metadata and its exporting instance.
 * Named static types continue through the ordinary layout path. */
AstNode *cgen_stored_type_receiver(Generator *g, AstNode *type, size_t *components, AstNode **owner)
{
    TypeAccess access = semantic_type_access(g->context, type, type ? type->scope : NULL, TYPE_ACCESS_METADATA);
    *components = access.components; *owner = access.exporter;
    return access.metadata;
}

AstNode *cgen_stored_record_receiver(Generator *g, AstNode *syntax, size_t *components, AstNode **owner)
{
    *components = 0; *owner = NULL;
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        AstNode *receiver = cgen_stored_type_receiver(g, syntax, components, owner);
        if (receiver) return receiver;
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (!shape || shape->kind != AST_ARRAY_TYPE) return NULL;
        syntax = shape->as.type_form.element;
    }
    return NULL;
}

void cgen_stored_layout_source(Generator *g, AstNode *site, ArrayLayout *layout)
{
    AstNode *declaration = site->symbol && site->symbol->declaration ? site->symbol->declaration : site;
    AstNode *syntax = NULL;
    switch (declaration->kind) {
    case AST_TYPE_DECL: case AST_VAR_DECL: case AST_CONST_DECL: case AST_PARAMETER: case AST_RESULT:
        syntax = declaration->as.declaration.type; break;
    default: break;
    }
    size_t components;
    AstNode *owner;
    AstNode *receiver = cgen_stored_type_receiver(g, syntax, &components, &owner);
    for (ArrayLayout *d = layout; receiver && d; d = d->child, components++) {
        d->type_receiver = receiver;
        d->type_owner = owner;
        d->type_components = components;
    }
}

/* A component of a pure array type owns a projected definition at this
 * application site. Value-derived components already own saved metadata. */
AstNode *cgen_projected_type_definition(Generator *g, AstNode *syntax)
{
    NodeChain syntax_chain = {0};
    while (syntax && syntax->kind == AST_APPLY && syntax->type_instance &&
        node_chain_visit(&syntax_chain, syntax)) syntax = syntax->type_instance;
    if (!syntax || syntax->kind != AST_SELECT || strcmp(syntax->as.select.field, "ComponentType") ||
        !syntax->symbol || syntax->symbol->standard != STANDARD_COMPONENT) return NULL;
    size_t components;
    AstNode *owner;
    if (cgen_stored_type_receiver(g, syntax, &components, &owner)) return NULL;
    AstNode *d = syntax->symbol->declaration;
    return d && d->kind == AST_TYPE_DECL ? d->as.declaration.type : NULL;
}

AstNode *cgen_module_component_array(Generator *g, AstNode *type)
{
    return semantic_type_component_array(g->context, type);
}

/* A type-only namespace path can inherit a retained element definition.
 * A value selection supplies its own receiver and ends this search. */

AstNode *cgen_module_component_qualifier(Generator *g, AstNode *type)
{
    return semantic_type_access(g->context, type, type ? type->scope : NULL, TYPE_ACCESS_COMPONENT).component;
}

/* Resolve the saved element definition without evaluating its producer. */
ModuleNamespace *cgen_module_component_definition(Generator *g, AstNode *type)
{
    AstNode *component = cgen_module_component_qualifier(g, type);
    if (!component) return NULL;
    ModuleNamespace *module = cgen_module_namespace(g, semantic_component_shape(g->context, component));
    if (module) return module;
    AstNode *array = semantic_component_shape(g->context, cgen_module_component_array(g, component));
    while (array && array->kind == AST_ARRAY_TYPE)
        array = semantic_component_shape(g->context, array->as.type_form.element);
    return cgen_module_namespace(g, array);
}

Variable *cgen_implicit_variable(Generator *g, AstNode *marker)
{
    if (!marker || marker->kind != AST_ACTUAL) return NULL;
    for (Variable *v = g->variables; v; v = v->next)
        if (v->implicit_marker && source_same_file(v->implicit_marker->span, marker->span) &&
            v->implicit_marker->span.start.byte_offset == marker->span.start.byte_offset)
            return v;
    return NULL;
}

bool cgen_definition_selected(Generator *g, AstNode *declaration)
{
    for (size_t i = 0; i < g->definitions.count; i++)
        if (g->definitions.items[i] == declaration) return true;
    return false;
}

static void select_definition(Generator *g, AstNode *declaration)
{
    if (declaration && declaration->kind == AST_TYPE_DECL && !cgen_definition_selected(g, declaration))
        cgen_push_node(g, &g->definitions, declaration);
}

void cgen_select_definitions(Generator *g, AstNode *main)
{
    for (AstNode *type = main->as.program.declarations; type; type = type->next)
        select_definition(g, type);
    for (AstNode *include = main->as.program.includes; include && !g->failed; include = include->next) {
        if (!include->as.include.unit) {
            cgen_error(g, include, "C generation requires resolved include definitions");
            break;
        }
        if (include->as.include.names) {
            for (AstNode *name = include->as.include.names; name; name = name->next)
                select_definition(g, name->symbol ? name->symbol->declaration : NULL);
        } else {
            for (AstNode *type = include->as.include.unit->as.program.declarations; type; type = type->next)
                select_definition(g, type);
        }
    }
    /* A selected definition retains its own type dependencies, including private
     * types from its unit. Unselected sibling modules are not instantiated or
     * evaluated merely because the loader parsed their file. */
    for (size_t i = 0; i < g->definitions.count && !g->failed; i++) {
        NodeStack nodes = {0};
        cgen_push_children(g, &nodes, g->definitions.items[i]);
        while (nodes.count && !g->failed) {
            AstNode *node = nodes.items[--nodes.count];
            cgen_push_node(g, &nodes, node->next);
            if (node->symbol && node->symbol->kind == SYMBOL_TYPE)
                select_definition(g, node->symbol->declaration);
            cgen_push_children(g, &nodes, node);
        }
        ast_nodes_dispose(&nodes);
    }
}

void cgen_collect_module(Generator *g, AstNode *declaration)
{
    /* Only applied prototypes own executable namespaces. Their substituted
     * input domains are visited when the resulting type is registered. */
    if (declaration->as.declaration.parameters) return;
    AstNode *type = semantic_component_shape(g->context, declaration->as.declaration.names);
    if (!type || type->kind != AST_MODULE_TYPE) {
        /* Named arrays own executable element applications just as arrays
         * written directly on a variable do. Retain their substituted path. */
        if (type && type->kind == AST_ARRAY_TYPE)
            cgen_collect_routines(g, declaration->as.declaration.type);
        return;
    }
    AstNode *definition = declaration, *syntax = declaration->as.declaration.type;
    /* An ItsType alias can be encountered before its source declaration.
     * Register the named body itself, or preserve an anonymous body's own
     * identity, rather than turning its alias into a defining application. */
    if ((syntax->kind == AST_NAME || syntax->kind == AST_SELECT) && !type->type_template) {
        if (cgen_type_component_receiver(syntax, "ItsType")) {
            Symbol *body = cgen_module_body_identifier(type);
            definition = body ? (body->definition ? body->definition : body->declaration) : NULL;
        } else if (!cgen_module_type_identifier(syntax, declaration->scope)) definition = NULL;
    }
    cgen_collect_module_type(g, type, definition);
    /* A named alias can contain anonymous owner applications. Their contexts
     * are needed even when no variable of the owner type is constructed. */
    if (declaration->as.declaration.type->kind != AST_MODULE_TYPE)
        cgen_collect_routines(g, declaration->as.declaration.type);
    if (declaration->as.declaration.type->kind == AST_APPLY ||
        declaration->as.declaration.type->kind == AST_SELECT ||
        cgen_module_component_qualifier(g, declaration->as.declaration.type))
        /* A later transparent alias keeps its receiver in its syntax. It
         * must not replace the shared body's defining application. */
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            if (m->type == type && m->declaration == declaration)
                m->application = declaration->as.declaration.type;
}

static void collect_module_type(Generator *g, AstNode *type, AstNode *declaration, bool domain)
{
    /* A member application inside a template is expanded again with the
     * enclosing actuals. Its unbound source is not an executable namespace. */
    for (Scope *scope = domain ? NULL : type->scope; scope; scope = scope->parent)
        if (scope->kind == SCOPE_PROTOTYPE &&
            (!scope->owner || scope->owner->kind != AST_TYPE_DECL || scope->owner->as.declaration.parameters)) return;
    for (ModuleNamespace *module = g->modules; module; module = module->next)
        if (module->type == type) return;
    ModuleNamespace *module = calloc(1, sizeof(*module));
    if (!module) { cgen_error(g, declaration ? declaration : type, "out of memory while preparing a module definition"); return; }
    *module = (ModuleNamespace){.type = type, .declaration = declaration, .id = ++g->serial, .next = g->modules};
    AstNode *origin = type->type_template ? type->type_template : type;
    for (ModuleNamespace *component = g->modules; component; component = component->next)
        if ((component->type->type_template ? component->type->type_template : component->type) == origin) {
            module->record_component |= component->record_component;
            module->measure_layout |= component->measure_layout;
        }
    g->modules = module;
    snprintf(module->native_name, sizeof module->native_name, "EucModule_%zu", module->id);
    if (!declaration) {
        /* Anonymous bodies have the same definition and identity machinery as
         * named types. Keep this private name out of the semantic symbol table. */
        Scope *scope = type->scope ? type->scope->parent : NULL;
        Symbol *prototype = type->type_template ? cgen_module_body_identifier(type) : NULL;
        char *display = prototype ? prototype->name : "anonymous module";
        size_t length = prototype ? prototype->length : sizeof("anonymous module") - 1;
        module->anonymous_declaration = (AstNode){.kind = AST_TYPE_DECL, .span = type->span, .scope = scope,
            .as.declaration = {.names = &module->anonymous_name, .type = type}};
        module->anonymous_name = (AstNode){.kind = AST_NAME, .span = type->span, .scope = scope,
            .symbol = &module->anonymous_symbol, .as.text = {.data = display, .length = length}};
        module->anonymous_symbol = (Symbol){.kind = SYMBOL_TYPE, .name = display, .length = length,
            .scope = scope, .span = type->span, .declaration = &module->anonymous_declaration,
            .definition = &module->anonymous_declaration};
        for (ModuleNamespace *other = module->next; other; other = other->next)
            if (other->declaration == &other->anonymous_declaration &&
                (other->type->type_template ? other->type->type_template : other->type) == origin) {
                module->anonymous_symbol.projection_origin = cgen_module_original_symbol(&other->anonymous_symbol);
                break;
            }
        module->original_type_symbol = type->symbol;
        type->symbol = &module->anonymous_symbol;
        module->declaration = &module->anonymous_declaration;
    }
    cgen_collect_routines(g, type);
    cgen_collect_routines(g, type->type_definition);
    cgen_collect_routines(g, type->as.type_form.members);
    cgen_collect_routines(g, type->as.type_form.initial);
    cgen_collect_routines(g, type->as.type_form.final);
    for (AstNode *member = type->as.type_form.members; member && !g->failed; member = member->next)
        if (member->kind == AST_TYPE_DECL) cgen_collect_module(g, member);
}

void cgen_collect_module_type(Generator *g, AstNode *type, AstNode *declaration)
{
    collect_module_type(g, type, declaration, false);
}

/* A value input needs a native view of its domain before its enclosing
 * prototype is applied. This does not construct that prototype's members. */
void cgen_collect_module_domain(Generator *g, AstNode *type, AstNode *declaration)
{
    collect_module_type(g, type, declaration, true);
}

/* A projected alias expression supplies substituted type applications, but
 * must not hide the value selection that provides the exporting instance. */
static AstNode *module_exporting_path(Generator *g, AstNode *application)
{
    return semantic_type_exporting_path(g->context, application);
}

/* Follow projected aliases to the value receiver supplying their definition. */
AstNode *cgen_module_type_selection(Generator *g, AstNode *syntax)
{
    return semantic_type_access(g->context, syntax, syntax ? syntax->scope : NULL, TYPE_ACCESS_SELECTION).selection;
}

AstNode *cgen_module_its_type_value(Generator *g, AstNode *syntax)
{
    AstNode *selection = cgen_module_type_selection(g, syntax);
    return selection && !strcmp(selection->as.select.field, "ItsType") ? selection->as.select.base : NULL;
}

bool cgen_module_retained_type(Generator *g, AstNode *syntax)
{
    /* A child selected through a saved type still has its own application. */
    return cgen_module_its_type_value(g, syntax) || cgen_module_component_array(g, syntax);
}

/* The outer selected receiver retains all dependencies of its exported type. */
ModuleInstance *cgen_module_type_environment(Generator *g, AstNode *syntax, ModuleInstance *environment)
{
    ModuleInstance *saved = g->definition.environment, *owner = g->definition.owner;
    if (environment) g->definition = (DefinitionContext){environment, environment};
    TypeAccess access = semantic_type_access(g->context, syntax, syntax ? syntax->scope : NULL, TYPE_ACCESS_ALL);
    AstNode *shape = access.view.shape;
    ModuleNamespace *module = shape ? cgen_module_namespace(g, shape) : NULL;
    AstNode *qualifier = access.component;
    ModuleInstance *component = qualifier && module && !module->definition_receiver && module->owner_receiver.instance ?
        module->owner_receiver.instance : cgen_module_component_source(g, qualifier);
    g->definition = (DefinitionContext){saved, owner};
    if (component) return component;
    AstNode *selection = access.selection;
    if (!selection) return NULL;
    if (environment) g->definition = (DefinitionContext){environment, environment};
    ModuleInstance *result = NULL;
    if (module && !cgen_module_its_type_value(g, syntax)) {
        result = module->environment_receiver.instance;
        if (!result && module->owner_receiver.instance && module->definition_receiver == module->owner_expression)
            result = cgen_module_type_owner(g, syntax);
    }
    if (!result) result = cgen_module_receiver(g, selection->as.select.base);
    g->definition = (DefinitionContext){saved, owner};
    return result;
}

static void expand_module_type_context(Generator *g, AstNode *syntax)
{
    while (syntax && !g->failed) {
        if (semantic_static_io_type(syntax)) { syntax = semantic_type_alias_target(syntax); continue; }
        ModuleInstance *component = cgen_module_component_source(g, syntax);
        if (component) {
            TypeContext *context = malloc(sizeof(*context));
            if (!context) { cgen_error(g, syntax, "out of memory while resolving a module type environment"); return; }
            *context = (TypeContext){.instance = component, .parent = g->type_context};
            g->type_context = context;
            return;
        }
        if (syntax->kind == AST_APPLY) {
            AstNode *definition = syntax->type_instance ? syntax->type_instance->type_definition : NULL;
            syntax = definition && cgen_module_component_qualifier(g, definition) ? definition : syntax->as.apply.callee;
            continue;
        }
        if (syntax->kind != AST_NAME && syntax->kind != AST_SELECT) break;
        if (syntax->kind == AST_SELECT) {
            AstNode *base = syntax->as.select.base;
            if (semantic_expression_type(g->context, base).denotes_type)
                expand_module_type_context(g, base);
            else {
                AstNode *shape = semantic_component_shape(g->context, base);
                if (shape && shape->kind == AST_MODULE_TYPE) {
                    ModuleInstance *owner = cgen_module_receiver(g, base);
                    if (!owner) {
                        if (!g->failed) cgen_error(g, base, "module type selection requires an addressable instance");
                        break;
                    }
                    TypeContext *context = malloc(sizeof(*context));
                    if (!context) { cgen_error(g, syntax, "out of memory while resolving a module type environment"); break; }
                    *context = (TypeContext){.instance = owner, .parent = g->type_context};
                    g->type_context = context;
                }
            }
        }
        syntax = semantic_type_alias_target(syntax);
    }
}

ModuleInstance *cgen_module_type_owner(Generator *g, AstNode *syntax)
{
    ModuleInstance *component = cgen_module_component_source(g, syntax);
    if (component)
        return cgen_module_place(g, component).module->owner_receiver.instance ?
            cgen_module_field_receiver(g, cgen_module_place(g, component).module->owner_receiver.instance, component, MODULE_TYPE_ENV, syntax) : component;
    AstNode *shape = semantic_component_shape(g->context, syntax);
    ModuleNamespace *module = shape ? cgen_module_namespace(g, shape) : NULL;
    if (module && module->owner_receiver.instance) {
        AstNode *source = cgen_module_its_type_value(g, syntax);
        if (source) {
            ModuleInstance *value = cgen_module_receiver(g, source);
            return value && cgen_module_place(g, value).module->owner_receiver.instance ?
                cgen_module_field_receiver(g, cgen_module_place(g, value).module->owner_receiver.instance, value, MODULE_TYPE_ENV, syntax) : NULL;
        }
        return module->owner_receiver.instance;
    }
    TypeContext *saved = g->type_context;
    AstNode *saved_site = g->type_site;
    g->type_site = syntax;
    expand_module_type_context(g, syntax);
    ModuleInstance *owner = g->type_context != saved ? g->type_context->instance : NULL;
    while (g->type_context != saved) {
        TypeContext *context = g->type_context;
        g->type_context = context->parent; free(context);
    }
    g->type_site = saved_site;
    return g->failed ? NULL : owner;
}

Capture *cgen_environment_capture(ModuleNamespace *module, Symbol *symbol)
{
    for (Capture *c = module->environment; c; c = c->next)
        if (c->symbol == symbol) return c;
    return NULL;
}

bool cgen_environment_has_module(Generator *g, ModuleInstance *environment, ModuleInstance *instance)
{
    for (ModuleCapture *c = environment ? cgen_module_place(g, environment).module->environment_modules : NULL; c; c = c->next)
        if (c->instance == instance) return true;
    return false;
}

ModuleInstance *cgen_call_environment(Generator *g, Routine *routine, AstNode *callee)
{
    if (callee->kind != AST_SELECT) {
        if (g->definition.environment) return g->definition.environment;
        ModuleReferenceContext *context = g->current_variant ? g->current_variant->receiver_context : NULL;
        if (!routine || !g->current || routine->module != g->current->module || !context) return NULL;
        return cgen_module_self_view(g, routine->module, context, callee);
    }
    if (routine && !routine->module) return NULL;
    AstNode *base = callee->as.select.base;
    if (!semantic_expression_type(g->context, base).denotes_type) return cgen_module_receiver(g, base);
    ModuleInstance *instance = cgen_module_type_environment(g, base, NULL);
    if (instance) return instance;
    return cgen_module_type_selection(g, base) ? cgen_module_type_owner(g, base) : NULL;
}

bool cgen_module_environment_supplies(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    if (cgen_environment_capture(module, symbol)) return true;
    Variable *actual = cgen_module_formal_variable(g, module, symbol);
    return actual && cgen_environment_capture(module, actual->symbol);
}

ModuleInstance *cgen_module_capture_source(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    for (ModuleCapture *c = module->type_captures; c; c = c->next)
        if (cgen_module_environment_supplies(g, cgen_module_place(g, c->instance).module, symbol)) return c->instance;
    return NULL;
}

Symbol *cgen_module_argument_symbol(AstNode *argument)
{
    for (Symbol *symbol = argument->scope->symbols; symbol; symbol = symbol->next)
        if (symbol->declaration == argument) return symbol;
    return NULL;
}

ModuleNamespace *cgen_definition_context(Generator *g, Routine *routine, AstNode *site)
{
    for (Scope *scope = site->scope; scope; scope = scope->parent)
        for (ModuleNamespace *m = g->modules; m; m = m->next) {
            if (scope == m->type->scope && routine->module == m) return NULL;
            if ((scope == m->type->scope || scope == m->type->scope->parent) &&
                (m->definition_namespace || cgen_module_component_qualifier(g, m->application))) return m;
        }
    return NULL;
}

bool cgen_definition_owns(ModuleNamespace *module, Symbol *symbol)
{
    if (module->qualifier_namespace && cgen_definition_owns(module->qualifier_namespace, symbol)) return true;
    /* A type-qualified body's namespace is elaborated with its definition. */
    if (!module->owner_expression && module->definition_owner_namespace &&
        module->definition_owner_namespace != module &&
        cgen_definition_owns(module->definition_owner_namespace, symbol)) return true;
    /* A projected constant still belongs to its original defining owner. */
    for (AstNode *d = module->type->as.type_form.members; d; d = d->next)
        if (d->kind == AST_CONST_DECL)
            for (AstNode *name = d->as.declaration.names; name; name = name->next)
                if (cgen_storage_symbol(name->symbol) == cgen_storage_symbol(symbol) ||
                    cgen_module_original_symbol(name->symbol) == cgen_module_original_symbol(symbol)) return true;
    for (AstNode *a = module->type->type_arguments; a; a = a->next)
        if (cgen_module_argument_symbol(a) == symbol) return true;
    for (Scope *scope = symbol->scope; scope; scope = scope->parent)
        if (scope == module->type->scope) return true;
    return false;
}

/* Formal snapshots are owned before capture propagation reaches its fixed
 * point. Recognize their original aliases without capturing a departed call. */
bool cgen_module_definition_supplies(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    if (!module || !symbol) return false;
    Variable *actual = cgen_module_formal_variable(g, module, symbol);
    return cgen_definition_owns(module, symbol) ||
        (actual && cgen_definition_owns(module, actual->symbol)) ||
        cgen_module_environment_supplies(g, module, symbol);
}

bool cgen_module_owner_supplies(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    if (!module) return false;
    if ((module->owner_expression && cgen_module_definition_supplies(g, module->definition_owner_namespace, symbol)) ||
        cgen_module_definition_supplies(g, module->definition_namespace, symbol)) return true;
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next)
        if (cgen_module_definition_supplies(g, step->module, symbol)) return true;
    return false;
}

/* An exported alias retains its enclosing namespace's identity independently
 * of the value receiver that supplies its underlying module definition. */
bool cgen_module_identity_supplies(Generator *g, ModuleNamespace *module, Symbol *symbol)
{
    Symbol *prototypes[] = {cgen_module_definition_symbol(module),
        cgen_module_namespace_identifier(module, module->declaration->scope),
        module->declaration->kind == AST_TYPE_DECL ? module->declaration->as.declaration.names->symbol : NULL};
    for (size_t i = 0; i < sizeof prototypes / sizeof *prototypes; i++) {
        Symbol *prototype = prototypes[i];
        NodeChain prototype_chain = {0};
        while (node_chain_visit(&prototype_chain, prototype)) {
            ModuleNamespace *owner = cgen_module_identity_owner(g, prototype);
            if (!owner) break;
            if (cgen_definition_owns(owner, symbol) ||
                (owner->definition_key && owner->definition_key->value &&
                 owner->definition_key->value->symbol == symbol)) return true;
            prototype = cgen_module_namespace_identifier(owner, module->declaration->scope);
        }
    }
    return false;
}

static ModuleNamespace *prototype_owner(Generator *g, AstNode *syntax, AstNode **receiver)
{
    while (syntax) {
        if (syntax->kind == AST_MODULE_TYPE) return cgen_enclosing_module(g, syntax->scope->parent);
        if (syntax->kind == AST_APPLY) {
            AstNode *instance = syntax->type_instance;
            syntax = instance && instance->type_definition ? instance->type_definition : syntax->as.apply.callee;
            continue;
        }
        if ((syntax->kind != AST_NAME && syntax->kind != AST_SELECT) || !syntax->symbol) return NULL;
        AstNode *d = syntax->symbol->definition ? syntax->symbol->definition : syntax->symbol->declaration;
        if (syntax->kind == AST_SELECT && d && d->kind == AST_TYPE_DECL &&
            d->as.declaration.type && d->as.declaration.type->kind == AST_MODULE_TYPE &&
            !semantic_expression_type(g->context, syntax->as.select.base).denotes_type) {
            AstNode *shape = semantic_component_shape(g->context, syntax->as.select.base);
            ModuleNamespace *selected = shape ? cgen_module_namespace(g, shape) : NULL;
            if (selected) {
                *receiver = syntax->as.select.base;
                return selected;
            }
        }
        syntax = d && d->kind == AST_TYPE_DECL ? d->as.declaration.type : NULL;
    }
    return NULL;
}

/* Calls and indexed owners need a saved receiver at the definition site. */
bool cgen_module_receiver_requires_snapshot(Generator *g, AstNode *receiver)
{
    return semantic_receiver_requires_snapshot(g->context, receiver);
}

Variable *cgen_prepare_argument_snapshot(Generator *g, Symbol *symbol, AstNode *argument,
                                           ExpressionType type, bool is_unsigned, Routine *owner, bool retain_manifest)
{
    Variable *value = cgen_variable(g, symbol);
    if (value || (!retain_manifest && constant_classify(argument, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST)) return value;
    value = calloc(1, sizeof(*value));
    if (!value) { cgen_error(g, argument, "out of memory while preparing a definition argument"); return NULL; }
    *value = (Variable){.symbol = symbol, .type = type, .id = ++g->serial,
        .is_unsigned = is_unsigned, .captured = true, .readonly = true,
        .argument_snapshot = true, .track_initialization = true, .shared = cgen_tracked_pointer(g, type),
        .owner = owner, .next = g->variables};
    g->variables = value;
    return value;
}

/* Expanded alias inputs remain selectable even when only an inner argument
 * uses them. Retain all nonmanifest inputs through the ordinary value frame. */
static void prepare_module_arguments(Generator *g, ModuleNamespace *module)
{
    NodeStack arguments = {0};
    for (AstNode *a = module->type->type_arguments; a; a = a->next) cgen_push_node(g, &arguments, a);
    while (arguments.count && !g->failed) {
        AstNode *a = arguments.items[--arguments.count];
        ExpressionType type = cgen_prototype_value_type(g, a->as.declaration.type);
        if (!cgen_structured_type_value(type) &&
            constant_classify(a->as.declaration.value, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        Symbol *symbol = cgen_module_argument_symbol(a);
        if (!symbol) { cgen_error(g, a, "C generation cannot locate a module prototype argument"); break; }
        if (cgen_structured_type_value(type)) {
            Capture capture = {.symbol = symbol};
            cgen_prepare_capture_storage(g, &capture);
            if (g->failed) break;
            if (cgen_module_body_argument(module, a->as.declaration.names->symbol)) {
                if (cgen_module_type_value(type)) (void)cgen_retain_module_capture(g, module, cgen_module_instance(g, symbol));
                else (void)cgen_retain_capture(g, module, symbol, false);
            }
            continue;
        }
        bool is_unsigned = type.kind == TYPE_INTEGER && (!type.range || cgen_runtime_scalar_range(g, type)) ?
            cgen_expression_unsigned(g, a->as.declaration.value) : cgen_storage_unsigned(g, type, a);
        (void)cgen_prepare_argument_snapshot(g, symbol, a->as.declaration.value, type,
            is_unsigned, cgen_storage_owner(g, symbol), false);
    }
    ast_nodes_dispose(&arguments);
}

/* Named record applications and module applications use ordinary immutable
 * scalar storage for their arguments. Captures retain that storage, not the
 * executable expression which originally supplied it. */

void cgen_prepare_definition_arguments(Generator *g)
{
    NodeStack nodes = {0};
    for (size_t i = 0; i < g->definitions.count; i++) cgen_push_node(g, &nodes, g->definitions.items[i]);
    for (ModuleNamespace *m = g->modules; m; m = m->next) cgen_push_node(g, &nodes, m->type->as.type_form.members);
    for (Routine *r = g->routines; r; r = r->next) cgen_push_node(g, &nodes, r->symbol->definition->as.declaration.body);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        if (node->kind == AST_MODULE_TYPE) continue;
        if (node->kind == AST_TYPE_DECL || (
            (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL ||
             node->kind == AST_PARAMETER || node->kind == AST_RESULT) && node->as.declaration.type &&
            node->as.declaration.type->kind == AST_APPLY &&
            cgen_ctype(semantic_expression_type(g->context, node->as.declaration.type)) &&
            (g->context->has_type_preconditions ||
             semantic_expression_type(g->context, node->as.declaration.type).kind == TYPE_POINTER))) {
            Symbol *name = node->as.declaration.names ? node->as.declaration.names->symbol : NULL;
            if (!name || name->standard == STANDARD_COMPONENT || node->as.declaration.parameters ||
                (name->declaration && name->declaration->as.declaration.parameters)) continue;
            ExpressionType type = semantic_expression_type(g->context, node->as.declaration.names);
            AstNode *syntax = node->as.declaration.type;
            if (!cgen_projected_type_definition(g, syntax) && !(syntax->kind == AST_APPLY &&
                (type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY || type.kind == TYPE_POINTER || syntax->type_preconditions))) continue;
            Routine *owner = cgen_storage_owner(g, node->as.declaration.names->symbol);
            TypeValue *arguments = cgen_array_type_values(g, syntax, owner, false);
            for (TypeValue *a = arguments; a && !g->failed; a = a->next) {
                if (!a->proxy) continue;
                if (cgen_structured_type_value(a->type)) {
                    Capture capture = {.symbol = a->proxy};
                    cgen_prepare_capture_storage(g, &capture);
                    if (node->scope->kind == SCOPE_MODULE) {
                        ModuleNamespace *module = cgen_enclosing_module(g, node->scope);
                        if (module) {
                            if (cgen_module_type_value(a->type)) (void)cgen_retain_module_capture(g, module, cgen_module_instance(g, a->proxy));
                            else (void)cgen_retain_capture(g, module, a->proxy, false);
                        }
                    }
                    continue;
                }
                Variable *value = cgen_prepare_argument_snapshot(g, a->proxy, a->argument,
                    a->type, a->is_unsigned, owner, false);
                if (value && node->scope->kind == SCOPE_MODULE) {
                    ModuleNamespace *module = cgen_enclosing_module(g, node->scope);
                    if (module) (void)cgen_retain_capture(g, module, a->proxy, false);
                }
            }
            continue;
        }
        cgen_push_children(g, &nodes, node);
    }
    ast_nodes_dispose(&nodes);
}

Symbol *cgen_module_definition_symbol(ModuleNamespace *module)
{
    if (module->declaration == &module->anonymous_declaration && module->type->type_template) {
        Symbol *prototype = cgen_module_body_identifier(module->type);
        if (prototype) return prototype;
    }
    if (!module->application && module->declaration->kind == AST_TYPE_DECL && module->declaration->as.declaration.type &&
        module->declaration->as.declaration.type->kind == AST_MODULE_TYPE)
        return module->declaration->as.declaration.names->symbol;
    AstNode *syntax = module->application ? module->application : module->declaration->as.declaration.type;
    Symbol *resolved = cgen_module_type_identifier(syntax, module->declaration->scope);
    NodeChain resolved_chain = {0};
    while (node_chain_visit(&resolved_chain, resolved)) {
        AstNode *definition = resolved->definition ? resolved->definition : resolved->declaration;
        if (!definition || definition->kind != AST_TYPE_DECL || !definition->as.declaration.type) break;
        if (definition->as.declaration.type->kind == AST_MODULE_TYPE)
            return cgen_module_context_identifier(module, resolved, module->declaration->scope);
        /* Frame metadata belongs to the body, including behind opaque aliases.
         * Resolve each alias in its own defining scope to retain projected symbols. */
        resolved = cgen_module_type_identifier(definition->as.declaration.type, resolved->scope);
    }
    return cgen_module_body_identifier(module->type);
}

/* A nested anonymous module is elaborated by its enclosing record type
 * declaration. Its local identity belongs to that declaration execution. */
static Scope *record_definition_scope(ModuleNamespace *module, AstNode **declaration)
{
    AstNode *origin = module->type->type_template ? module->type->type_template : module->type;
    Scope *scope = origin->scope ? origin->scope->parent : NULL;
    while (scope && (scope->kind == SCOPE_RECORD || scope->kind == SCOPE_VARIANT || scope->kind == SCOPE_PROTOTYPE)) {
        if (scope->kind == SCOPE_PROTOTYPE && scope->owner && scope->owner->kind == AST_TYPE_DECL)
            *declaration = scope->owner;
        for (Symbol *symbol = scope->parent ? scope->parent->symbols : NULL; symbol; symbol = symbol->next) {
            AstNode *d = symbol->definition ? symbol->definition : symbol->declaration;
            if (symbol->kind == SYMBOL_TYPE && d && d->kind == AST_TYPE_DECL && d->as.declaration.type == scope->owner) {
                *declaration = d; break;
            }
        }
        scope = scope->parent;
    }
    return scope;
}

void cgen_prepare_definition_keys(Generator *g)
{
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
        Symbol *prototype = cgen_module_definition_symbol(m);
        Scope *scope = prototype ? prototype->scope : NULL;
        AstNode *declaration = prototype ? (prototype->definition ? prototype->definition : prototype->declaration) : NULL;
        if (m->declaration == &m->anonymous_declaration && scope &&
            (scope->kind == SCOPE_RECORD || scope->kind == SCOPE_VARIANT)) {
            scope = record_definition_scope(m, &declaration);
            prototype = cgen_module_original_symbol(prototype);
        }
        if (!scope || (scope->kind != SCOPE_BLOCK && scope->kind != SCOPE_ROUTINE)) continue;
        DefinitionKey *key = g->definition_keys;
        while (key && key->prototype != prototype) key = key->next;
        if (!key) {
            key = calloc(1, sizeof(*key));
            if (!key) { cgen_error(g, m->declaration, "out of memory while preparing local module identity"); return; }
            *key = (DefinitionKey){.prototype = prototype, .declaration = declaration, .next = g->definition_keys};
            g->definition_keys = key;
            if (g->checks) {
                Variable *value = calloc(1, sizeof(*value));
                if (!value) { cgen_error(g, m->declaration, "out of memory while preparing local module identity storage"); return; }
                key->capture = (Symbol){.name = "local module identity", .length = sizeof("local module identity") - 1, .kind = SYMBOL_VARIABLE,
                    .scope = scope, .span = prototype->span, .declaration = prototype->declaration};
                *value = (Variable){.symbol = &key->capture, .type = {.kind = TYPE_INTEGER}, .id = ++g->serial,
                    .is_unsigned = true, .captured = true, .readonly = true, .track_initialization = true,
                    .definition_identity = true, .owner = cgen_storage_owner(g, declaration->as.declaration.names->symbol), .next = g->variables};
                key->name = (AstNode){.kind = AST_NAME, .symbol = &key->capture, .scope = scope, .span = prototype->span,
                    .expression_type = {.kind = TYPE_INTEGER}, .expression_type_state = 2};
                key->name.as.text.data = key->capture.name;
                key->name.as.text.length = key->capture.length;
                key->scalar_type = (AstNode){.kind = AST_NAME, .scope = scope, .span = prototype->span,
                    .expression_type = {.kind = TYPE_INTEGER, .denotes_type = true}, .expression_type_state = 2};
                key->scalar_argument = (AstNode){.kind = AST_CONST_DECL, .scope = scope, .span = prototype->span,
                    .as.declaration = {.names = &key->name, .type = &key->scalar_type, .value = &key->name}};
                g->variables = value; key->value = value;
            }
        }
        m->definition_key = key;
        if (key->value) (void)cgen_retain_capture(g, m, key->value->symbol, false);
    }
    bool changed;
    do {
        changed = false;
        for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
            if (m->definition_key) continue;
            Symbol *prototype = cgen_module_definition_symbol(m);
            Scope *scope = prototype ? prototype->scope : NULL;
            if (!scope || scope->kind != SCOPE_MODULE) continue;
            ModuleNamespace *owner = cgen_module_namespace(g, scope->owner);
            if (!owner || !owner->definition_key) continue;
            DefinitionKey *key = g->definition_keys;
            while (key && key->prototype != prototype) key = key->next;
            if (!key) {
                key = calloc(1, sizeof(*key));
                if (!key) { cgen_error(g, m->declaration, "out of memory while preparing nested module identity"); return; }
                *key = (DefinitionKey){.prototype = prototype, .value = owner->definition_key->value,
                    .next = g->definition_keys};
                g->definition_keys = key;
            }
            m->definition_key = key; changed = true;
            if (key->value) (void)cgen_retain_capture(g, m, key->value->symbol, false);
        }
    } while (changed && !g->failed);
}

/* Resolve module expressions from their fixed native interfaces, never by
 * emitting receiver loads or evaluating user code. */
static ModuleNamespace *module_symbol_namespace(Generator *g, Symbol *symbol)
{
    if (!symbol) return NULL;
    ModuleNamespace *self = cgen_module_self_namespace(g, symbol);
    if (self) return self;
    ModuleInstance *value = cgen_module_instance(g, symbol);
    if (value) return cgen_module_place(g, value).module;
    Routine *called = cgen_routine(g, symbol);
    if (called && called->module_result) return cgen_module_place(g, called->module_result).module;
    if (symbol->kind == SYMBOL_TYPE) {
        AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
        return cgen_module_namespace(g, semantic_component_shape(g->context, &name));
    }
    return NULL;
}

/* Select the inner definition from the actual exporting frame. */
ModuleNamespace *cgen_module_selected_type(Generator *g, AstNode *syntax, ModuleInstance *owner)
{
    AstNode *selection = cgen_module_type_selection(g, syntax);
    if (!selection) return NULL;
    if (!owner) owner = cgen_module_type_owner(g, syntax);
    if (!owner) return NULL;
    NodeStack path = {0};
    AstNode *step = syntax;
    NodeChain step_chain = {0};
    while (node_chain_visit(&step_chain, step)) {
        if (step->kind == AST_SELECT) {
            if (!step->symbol || step->symbol->kind != SYMBOL_TYPE ||
                step->symbol->declaration->as.declaration.parameters) break;
            cgen_push_node(g, &path, step);
            if (step == selection) break;
            step = step->as.select.base;
        } else if (step->kind == AST_APPLY)
            step = semantic_type_exporting_path(g->context, step);
        else step = semantic_type_alias_target(step);
    }
    ModuleNamespace *module = cgen_module_place(g, owner).module;
    if (step != selection || !path.count || path.items[path.count - 1] != selection) module = NULL;
    /* A type namespace adds qualification, not another runtime receiver. */
    while (module && path.count) {
        step = path.items[--path.count];
        Symbol *symbol = (Symbol *)scope_find_local(module->type->scope,
            step->as.select.field, step->as.select.length);
        module = module_symbol_namespace(g, symbol);
    }
    ast_nodes_dispose(&path);
    return module;
}

ModuleNamespace *cgen_module_receiver_namespace(Generator *g, AstNode *node)
{
    AstNode *syntax = node;
    NodeStack path = {0};
    while (node && (node->kind == AST_SELECT || node->kind == AST_APPLY)) {
        cgen_push_node(g, &path, node);
        node = node->kind == AST_SELECT ? node->as.select.base : node->as.apply.callee;
    }
    ModuleNamespace *module = node && node->kind == AST_NAME ? module_symbol_namespace(g, node->symbol) : NULL;
    while (path.count && !g->failed) {
        AstNode *step = path.items[--path.count];
        if (step->kind == AST_APPLY) {
            if (semantic_expression_type(g->context, step->as.apply.callee).kind == TYPE_ARRAY) {
                Symbol *symbol = step->as.apply.callee->symbol;
                ModuleNamespace *prepared = NULL;
                AggregateStorage *array_value = cgen_aggregate_storage(g, symbol);
                if (array_value) prepared = cgen_array_module_namespace(g, cgen_array_element_type(g, &array_value->layout));
                for (ModuleInstance *i = g->instances; !prepared && i; i = i->next)
                    if (i->array_symbol == symbol) prepared = cgen_module_place(g, i).module;
                AstNode *array = semantic_component_shape(g->context, step->as.apply.callee);
                AstNode *shape = array && array->kind == AST_ARRAY_TYPE ?
                    semantic_component_shape(g->context, array->as.type_form.element) : semantic_component_shape(g->context, step);
                if (prepared) module = prepared;
                else if (shape && shape->kind == AST_MODULE_TYPE) module = cgen_module_namespace(g, shape);
            }
            if (step->type_instance && step->type_instance->kind == AST_MODULE_TYPE)
                module = cgen_module_namespace(g, step->type_instance);
            continue; /* A routine's declared result fixes the application ABI. */
        }
        if (semantic_expression_type(g->context, step->as.select.base).kind == TYPE_RECORD) {
            AstNode *shape = semantic_component_shape(g->context, step->as.select.base);
            RecordLayout *record = shape && shape->kind == AST_RECORD_TYPE ?
                cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = shape}, step) : NULL;
            RecordField *field = record ? cgen_record_field_named(record, step->as.select.field) : NULL;
            module = field && !field->array ? field->native : NULL;
            continue;
        }
        if (!module) break;
        Symbol *symbol = (Symbol *)scope_find_local(module->type->scope,
            step->as.select.field, step->as.select.length);
        module = module_symbol_namespace(g, symbol);
    }
    ast_nodes_dispose(&path);
    if (!module && !g->failed) {
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (shape && shape->kind == AST_MODULE_TYPE) module = cgen_module_namespace(g, shape);
    }
    return g->failed ? NULL : module;
}

/* Type owners and exporting environments use the same stored reference ABI. */
static void prepare_saved_module_receiver(Generator *g, ModuleNamespace *module,
    SavedModuleReceiver *slot, ModuleNamespace *target, AstNode *receiver)
{
    if (!target) { cgen_error(g, receiver, "C generation cannot prepare this defining type receiver"); return; }
    ModuleInstance *saved = calloc(1, sizeof(*saved));
    ModuleCapture *capture = malloc(sizeof(*capture));
    if (!saved || !capture) {
        free(saved); free(capture);
        cgen_error(g, receiver, "out of memory while retaining a type receiver"); return;
    }
    slot->symbol = (Symbol){.name = "produced type receiver",
        .length = sizeof("produced type receiver") - 1, .kind = SYMBOL_CONSTANT,
        .scope = module->application->scope, .span = receiver->span,
        .declaration = &slot->declaration, .definition = &slot->declaration};
    slot->name = (AstNode){.kind = AST_NAME, .symbol = &slot->symbol,
        .scope = module->application->scope, .span = receiver->span};
    slot->declaration = (AstNode){.kind = AST_CONST_DECL, .scope = module->application->scope,
        .span = receiver->span, .as.declaration = {.names = &slot->name, .type = target->type}};
    *saved = (ModuleInstance){.symbol = &slot->symbol, .module = target,
        .declared_module = target, .reference = true, .owner = cgen_storage_owner(g, &slot->symbol),
        .id = ++g->serial, .next = g->instances};
    g->instances = saved;
    slot->instance = saved;
    if (semantic_expression_type(g->context, receiver).kind == TYPE_ARRAY) {
        Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(target));
        for (ModuleNamespace *variant = g->modules; variant; variant = variant->next)
            if (variant == target || (origin &&
                cgen_module_original_symbol(cgen_module_definition_symbol(variant)) == origin))
                variant->definition_context = true;
    }
    *capture = (ModuleCapture){.instance = saved, .next = module->type_captures};
    module->type_captures = capture;
    if (module->initial.routine) (void)cgen_add_module_capture(g, module->initial.routine, saved);
}

/* Inspect the written qualifier path, not the selected alias's expansion:
 * an alias can have a different value owner deeper in its definition. */
static AstNode *module_namespace_value_receiver(Generator *g, AstNode *node)
{
    while (node) {
        if (node->kind == AST_APPLY) node = node->as.apply.callee;
        else if (node->kind == AST_SELECT) {
            node = node->as.select.base;
            if (!semantic_expression_type(g->context, node).denotes_type) return node;
        } else break;
    }
    return NULL;
}

/* Keep the type qualifier even when the selected alias produces value owners. */
static ModuleNamespace *module_qualifier_namespace(Generator *g, ModuleNamespace *module)
{
    AstNode *paths[] = {module->application, module->type->type_definition};
    bool exported = false;
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        AstNode *name = paths[i];
        if (name && name->kind == AST_APPLY) name = name->as.apply.callee;
        if (!name || name->kind != AST_SELECT) continue;
        /* A value exporter supplies later qualifiers after its receiver has
         * been resolved. Search the substituted tail for those qualifiers. */
        if (!semantic_expression_type(g->context, name->as.select.base).denotes_type) {
            exported = true;
            continue;
        }
        if (exported && !module_namespace_value_receiver(g, name->as.select.base)) return NULL;
        ModuleNamespace *qualifier = cgen_module_namespace(g,
            semantic_component_shape(g->context, name->as.select.base));
        return qualifier == module ? NULL : qualifier;
    }
    return NULL;
}

/* A qualifier reached through an exported alias uses that exporter's saved
 * values. Prepare it after resolving the exporter, before its factory calls. */
static bool module_qualifier_uses(Generator *g, ModuleNamespace *qualifier, ModuleNamespace *owner)
{
    if (!qualifier || !owner) return false;
    NodeStack nodes = {0};
    bool selected = false;
    for (ModuleNamespace *parent = qualifier; parent; parent = parent->definition_owner_namespace)
        if (parent->definition_receiver) { selected = true; break; }
    /* Parameterless namespaces inherit the inputs of their declaring
     * namespace. An explicit receiver supplies the remaining owner chain. */
    NodeChain qualifier_chain = {0};
    while (node_chain_visit(&qualifier_chain, qualifier)) {
        if (!selected) {
            Symbol *prototype = cgen_module_definition_symbol(qualifier);
            for (Scope *scope = prototype ? prototype->scope : NULL; scope; scope = scope->parent)
                if (module_scope_matches(owner, scope)) {
                    ast_nodes_dispose(&nodes);
                    return true;
                }
        }
        cgen_push_node(g, &nodes, qualifier->application);
        if (qualifier->definition_receiver) break;
        qualifier = qualifier->definition_owner_namespace;
    }
    bool supplied = false;
    while (nodes.count && !g->failed && !supplied) {
        AstNode *node = nodes.items[--nodes.count];
        Symbol *symbol = node->symbol;
        supplied = symbol && symbol->kind != SYMBOL_TYPE && (cgen_definition_owns(owner, symbol) ||
            module_scope_contains(owner, symbol->scope) ||
            (symbol->type_formal && module_scope_contains(owner, symbol->type_formal->scope)));
        cgen_push_node(g, &nodes, node->next);
        cgen_push_children(g, &nodes, node);
    }
    ast_nodes_dispose(&nodes);
    return supplied;
}

/* The last dependency in the receiver chain determines when its qualifier's
 * arguments are available. Earlier stages have already frozen their inputs. */
static ModuleNamespace *module_qualifier_value_owner(Generator *g, ModuleNamespace *module)
{
    ModuleNamespace *qualifier = module->qualifier_namespace;
    ModuleNamespace *owner = module_qualifier_uses(g, qualifier, module->definition_namespace) ?
        module->definition_namespace : NULL;
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next)
        if (module_qualifier_uses(g, qualifier, step->module)) owner = step->module;
    return owner;
}

/* A transparent reexport can select another application of the same body.
 * Follow the member in the prepared namespace, not a copied argument recipe. */
static ModuleNamespace *module_reexport_source(Generator *g, ModuleNamespace *module)
{
    ModuleNamespace *qualifier = module->qualifier_namespace;
    if (!qualifier) return NULL;
    AstNode *paths[] = {module->application, module->type->type_definition};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        AstNode *name = paths[i];
        if (name && name->kind == AST_APPLY) name = name->as.apply.callee;
        if (!name || name->kind != AST_SELECT ||
            semantic_component_shape(g->context, name->as.select.base) != qualifier->type) continue;
        Symbol *member = (Symbol *)scope_find_local(qualifier->type->scope,
            name->as.select.field, name->as.select.length);
        if (!member || member->kind != SYMBOL_TYPE) continue;
        AstNode *shape = semantic_component_shape(g->context, member->declaration->as.declaration.names);
        ModuleNamespace *source = shape && shape->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, shape) : NULL;
        if (source && source != module && cgen_module_original_symbol(cgen_module_definition_symbol(source)) ==
            cgen_module_original_symbol(cgen_module_definition_symbol(module))) return source;
    }
    return NULL;
}

AstNode *cgen_module_definition_argument(Generator *g, ModuleNamespace *module, Symbol *formal)
{
    AstNode *argument = NULL;
    NodeChain module_chain = {0};
    while (node_chain_visit(&module_chain, module)) {
        AstNode *own = cgen_module_type_argument(module->type, formal);
        if (own) argument = own;
        module = module_reexport_source(g, module);
    }
    return argument;
}

void cgen_reset_module_definition(Generator *g, ModuleNamespace *module)
{
    NodeStack pending = {0};
    if (module) cgen_push_node(g, &pending, module->type);
    while (pending.count && !g->failed) {
        ModuleNamespace *next = cgen_module_namespace(g, pending.items[--pending.count]);
        if (!next || !next->prepared) continue;
        next->prepared = false;
        if (next->qualifier_namespace) cgen_push_node(g, &pending, next->qualifier_namespace->type);
        for (AstNode *d = next->type->as.type_form.members; d; d = d->next) {
            if (d->kind != AST_TYPE_DECL || d->as.declaration.parameters) continue;
            AstNode *shape = semantic_component_shape(g->context, d->as.declaration.names);
            if (shape && shape->kind == AST_MODULE_TYPE) cgen_push_node(g, &pending, shape);
        }
    }
    ast_nodes_dispose(&pending);
}

void cgen_module_definition_qualifier(Generator *g, ModuleNamespace *module)
{
    NodeChain module_chain = {0};
    while (node_chain_visit(&module_chain, module) && module->qualifier_namespace && !g->failed) {
        ModuleNamespace *qualifier = module->qualifier_namespace;
        AstNode *component = cgen_module_component_qualifier(g, module->application);
        ModuleInstance *retained = g->definition.environment;
        Symbol *origin = cgen_module_original_symbol(cgen_module_definition_symbol(qualifier));
        bool inherited = component && retained && origin ==
            cgen_module_original_symbol(cgen_module_definition_symbol(cgen_module_place(g, retained).module));
        if (component && !inherited) {
            retained = cgen_module_component_source(g, component);
            inherited = retained && origin ==
                cgen_module_original_symbol(cgen_module_definition_symbol(cgen_module_place(g, retained).module));
        }
        DefinitionContext saved = g->definition;
        if (inherited) g->definition = (DefinitionContext){retained, retained};
        else cgen_module_definition(g, qualifier->type, qualifier->declaration);
        TypeValue *inputs = cgen_type_argument_values(g, qualifier->type->type_arguments, g->current, false);
        for (TypeValue *value = inputs; value && !g->failed; value = value->next) {
            TypeValue *prepared = qualifier->prepared ? cgen_prepared_type_input(g, value->proxy) : NULL;
            if (!prepared) cgen_freeze_type_value(g, value, false, false);
            cgen_bind_type_input(g, prepared ? prepared : value);
        }
        /* A different routine supplies fresh inputs through these bindings;
         * it does not execute the original namespace's declaration storage. */
        if (!inherited && !qualifier->prepared)
            cgen_module_application(g, qualifier->type, g->definition.environment, g->definition.owner);
        g->definition = saved;
        module = module_reexport_source(g, module);
    }
}

static bool prototype_argument(Symbol *prototype, Symbol *symbol)
{
    AstNode *parameters = prototype ? prototype->declaration->as.declaration.parameters : NULL;
    Symbol *formal = cgen_module_original_symbol(symbol->type_formal ? symbol->type_formal : symbol);
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next)
            if (cgen_module_original_symbol(name->symbol) == formal) return true;
    return false;
}

bool cgen_module_body_argument(ModuleNamespace *module, Symbol *symbol)
{
    return prototype_argument(cgen_module_definition_symbol(module), symbol);
}

/* One alias expansion can retain projected copies of the same source path.
 * Do not construct it again as both an intermediate and the final owner.
 * Equal template spans alone do not identify the same bound native scope. */
static bool module_receiver_same_recipe(Generator *g, AstNode *a, AstNode *b)
{
    if (a == b) return true;
    return a && b && a->kind == b->kind && source_same_file(a->span, b->span) &&
        a->span.start.byte_offset == b->span.start.byte_offset &&
        a->span.end.byte_offset == b->span.end.byte_offset &&
        semantic_component_shape(g->context, a) == semantic_component_shape(g->context, b) &&
        cgen_initializer_syntax_equal(g, a, b);
}

static void prepare_intermediate_receivers(Generator *g, ModuleNamespace *module)
{
    NodeStack receivers = {0};
    AstNode *syntax = module->application;
    bool projected = false;
    while (syntax && !g->failed) {
        if (syntax->kind == AST_APPLY) {
            syntax = module_exporting_path(g, syntax);
            continue;
        }
        if ((syntax->kind != AST_NAME && syntax->kind != AST_SELECT) || !syntax->symbol) break;
        AstNode *decl = syntax->symbol->definition ? syntax->symbol->definition : syntax->symbol->declaration;
        if (!decl || decl->kind != AST_TYPE_DECL) break;
        if (syntax->kind == AST_SELECT) {
            AstNode *receiver = syntax->as.select.base;
            /* A type namespace can itself be selected through a value owner.
             * Keep that exporter before following the namespace's alias body. */
            if (semantic_expression_type(g->context, receiver).denotes_type) {
                AstNode *exporter = module_namespace_value_receiver(g, receiver);
                if (exporter) receiver = exporter;
            }
            if (receiver != module->definition_receiver &&
                !module_receiver_same_recipe(g, receiver, module->owner_expression) &&
                !semantic_expression_type(g->context, receiver).denotes_type) {
                AstNode *shape = semantic_component_shape(g->context, receiver);
                if (!shape || !cgen_module_namespace(g, shape)) {
                    /* Ordinary fields remain reachable from the exporting
                     * environment. Keep produced contexts before switching
                     * to the substituted tail; their calls must not be lost. */
                    if (!projected && module->type->type_definition) {
                        size_t retained = 0;
                        for (size_t i = 0; i < receivers.count; i++)
                            if (cgen_module_receiver_requires_snapshot(g, receivers.items[i]))
                                receivers.items[retained++] = receivers.items[i];
                        receivers.count = retained;
                        syntax = module->type->type_definition;
                        projected = true;
                        continue;
                    }
                    cgen_error(g, receiver, "C generation cannot prepare an intermediate type receiver");
                    break;
                }
                if (!projected || cgen_module_receiver_requires_snapshot(g, receiver))
                    cgen_push_node(g, &receivers, receiver);
            }
        }
        syntax = decl->as.declaration.type;
    }
    ModuleIntermediateReceiver **tail = &module->intermediate_receivers;
    for (size_t i = 0; i < receivers.count && !g->failed; i++) {
        AstNode *receiver = receivers.items[i];
        ModuleNamespace *owner = cgen_module_namespace(g, semantic_component_shape(g->context, receiver));
        ModuleIntermediateReceiver *step = calloc(1, sizeof(*step));
        if (!step) { cgen_error(g, receiver, "out of memory while preparing intermediate type receivers"); break; }
        *tail = step; tail = &step->next;
        step->receiver = receiver; step->module = owner;
        prepare_saved_module_receiver(g, module, &step->saved, owner, receiver);
    }
    ast_nodes_dispose(&receivers);
}

bool cgen_module_saved_receiver(ModuleNamespace *module, ModuleInstance *instance)
{
    if (instance == module->owner_receiver.instance || instance == module->environment_receiver.instance) return true;
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next)
        if (instance == step->saved.instance) return true;
    for (ModuleCapture *c = module->type_captures; c; c = c->next)
        if (c->instance == instance && instance->symbol && instance->symbol->declaration->kind == AST_CONST_DECL &&
            !instance->symbol->declaration->as.declaration.value) return true;
    return false;
}

void cgen_prepare_modules(Generator *g)
{
    /* Discover owned instances and borrowed bindings once. Each declaration
     * emits its frame or frozen pointer in the corresponding activation. */
    NodeStack nodes = {0}, deferred = {0}, records = {0};
    bool resolving_constants = false;
    for (Routine *r = g->routines; r; r = r->next) {
        cgen_push_node(g, &nodes, r->symbol->definition->as.declaration.body);
        if (r->array_result) cgen_push_node(g, &nodes, r->symbol->declaration->as.declaration.result);
    }
    cgen_push_node(g, &nodes, g->entry_module->as.type_form.initial);
    cgen_push_node(g, &nodes, g->entry_module->as.type_form.final);
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        for (AstNode *d = m->type->as.type_form.members; d; d = d->next)
            if (d->kind == AST_VAR_DECL || d->kind == AST_CONST_DECL || d->kind == AST_BIND_DECL)
                cgen_push_node(g, &nodes, d);
    while ((nodes.count || (!resolving_constants && deferred.count)) && !g->failed) {
        if (!nodes.count) {
            ast_nodes_dispose(&nodes);
            nodes = deferred; deferred = (NodeStack){0};
            resolving_constants = true;
        }
        AstNode *node = nodes.items[--nodes.count];
        /* Concrete record and module instances supply their owned members.
         * An unapplied prototype body is not an executable activation. */
        if (node->kind == AST_TYPE_DECL && node->as.declaration.parameters) continue;
        if (node->kind == AST_CASE_ARM) cgen_push_node(g, &nodes, node->as.arm.discriminant);
        if (node->kind == AST_DISCRIMINANT && node->as.binding.arm) {
            AstNode *shape = semantic_discriminant_type(g->context, node);
            if (shape) {
                (void)cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = shape}, node);
                cgen_push_node(g, &nodes, shape->as.type_form.members);
            }
        }
        if (node->kind == AST_MODULE_TYPE) continue;
        AstNode *measure = constant_measure_receiver(node);
        if (measure && constant_evaluate(node, &g->context->diagnostics).kind == CONSTANT_UNKNOWN) {
            cgen_prepare_record_measure(g, cgen_prototype_value_type(g, measure), measure);
            AstNode *shape = semantic_component_shape(g->context, measure);
            while (shape && shape->kind == AST_ARRAY_TYPE)
                shape = semantic_component_shape(g->context, shape->as.type_form.element);
            if (shape && shape->kind == AST_MODULE_TYPE) {
                if (!cgen_module_namespace(g, shape)) cgen_collect_module_type(g, shape, NULL);
                ModuleNamespace *module = cgen_module_namespace(g, shape);
                if (module) module->measure_context = true;
            }
        }
        bool binding = node->kind == AST_BINDING;
        if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL || node->kind == AST_RESULT || binding)
            for (AstNode *name = binding ? node->as.binding.name : node->as.declaration.names; name; name = name->next) {
                AstNode *type = semantic_component_shape(g->context, name);
                AstNode *element = NULL;
                while (type && type->kind == AST_ARRAY_TYPE) {
                    element = type->as.type_form.element;
                    type = semantic_component_shape(g->context, element);
                }
                if (type && type->kind == AST_RECORD_TYPE) {
                    bool seen = false;
                    for (size_t i = 0; i < records.count; i++) seen |= records.items[i] == type;
                    if (!seen) {
                        cgen_push_node(g, &records, type);
                        RecordLayout *layout = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = type}, name);
                        for (RecordAlternative *arm = layout ? layout->definition->alternatives : NULL; arm; arm = arm->next)
                            if (!arm->next || arm->next->shape != arm->shape)
                                cgen_push_node(g, &nodes, arm->shape->as.type_form.members);
                        cgen_push_node(g, &nodes, type->as.type_form.members);
                    }
                }
                if (element && type && type->kind == AST_MODULE_TYPE && !binding) {
                    bool present = false;
                    for (ModuleInstance *i = g->instances; i; i = i->next) present |= i->array_symbol == name->symbol;
                    if (!present) {
                        if (!cgen_module_namespace(g, type)) {
                            AstNode *name = element->kind == AST_APPLY ? element->as.apply.callee : element;
                            AstNode *definition = name->symbol ? name->symbol->declaration : NULL;
                            cgen_collect_module_type(g, type, definition && definition->kind == AST_TYPE_DECL ? definition : NULL);
                            cgen_push_node(g, &nodes, type->as.type_form.members);
                            cgen_push_node(g, &nodes, type->as.type_form.initial);
                            cgen_push_node(g, &nodes, type->as.type_form.final);
                        }
                        ModuleInstance *i = calloc(1, sizeof(*i));
                        if (!i) { cgen_error(g, name, "out of memory while preparing module array elements"); break; }
                        *i = (ModuleInstance){.module = cgen_module_namespace(g, type), .declared_module = cgen_module_namespace(g, type),
                            .array_symbol = name->symbol, .array_type = element, .reference = true,
                            .owner = cgen_storage_owner(g, name->symbol), .id = ++g->serial, .next = g->instances};
                        AstNode *selection = cgen_module_type_selection(g, element);
                        i->type_receiver = selection ? selection->as.select.base : NULL;
                        AstNode *qualifier = cgen_module_component_qualifier(g, element);
                        if (!i->type_receiver && qualifier) i->type_receiver = cgen_module_component_array(g, qualifier);
                        if (!cgen_module_place(g, i).module) { free(i); cgen_error(g, name, "C generation cannot prepare this module array element type"); break; }
                        g->instances = i;
                    }
                    continue;
                }
                if (!type || type->kind != AST_MODULE_TYPE || element || cgen_module_instance(g, name->symbol)) continue;
                ModuleNamespace *module = cgen_module_namespace(g, type);
                if (!module && !binding && name->symbol &&
                    (name->symbol->scope->kind == SCOPE_RECORD || name->symbol->scope->kind == SCOPE_VARIANT)) {
                    AstNode *syntax = node->as.declaration.type;
                    AstNode *callee = syntax && syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                    AstNode *definition = callee && callee->symbol ? callee->symbol->declaration : NULL;
                    cgen_collect_module_type(g, type, definition && definition->kind == AST_TYPE_DECL ? definition : NULL);
                    module = cgen_module_namespace(g, type);
                    cgen_push_node(g, &nodes, type->as.type_form.members);
                    cgen_push_node(g, &nodes, type->as.type_form.initial);
                    cgen_push_node(g, &nodes, type->as.type_form.final);
                }
                if (!module && binding) module = cgen_module_receiver_namespace(g, node->as.binding.value);
                if (!module && node->kind == AST_CONST_DECL && !node->as.declaration.type)
                    module = cgen_module_receiver_namespace(g, node->as.declaration.value);
                AstNode *component = binding ? NULL : cgen_type_component_receiver(node->as.declaration.type, "ComponentType");
                if (component) {
                    AstNode *array = semantic_component_shape(g->context, component);
                    AstNode *element = array && array->kind == AST_ARRAY_TYPE ?
                        semantic_component_shape(g->context, array->as.type_form.element) : NULL;
                    if (element && element->kind == AST_MODULE_TYPE) {
                        module = cgen_module_namespace(g, element);
                        if (!module) {
                            AstNode *syntax = array->as.type_form.element;
                            AstNode *name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
                            AstNode *definition = name->symbol ? name->symbol->declaration : NULL;
                            cgen_collect_module_type(g, element, definition && definition->kind == AST_TYPE_DECL ? definition : NULL);
                            module = cgen_module_namespace(g, element);
                            cgen_push_node(g, &nodes, element->as.type_form.members);
                            cgen_push_node(g, &nodes, element->as.type_form.initial);
                            cgen_push_node(g, &nodes, element->as.type_form.final);
                        }
                    }
                }
                if (!module) {
                    bool template = false;
                    for (Scope *scope = name->scope; scope; scope = scope->parent)
                        if (scope->kind == SCOPE_PROTOTYPE) template = true;
                    if (template) continue;
                    if (!resolving_constants && node->kind == AST_CONST_DECL && !node->as.declaration.type) {
                        cgen_push_node(g, &deferred, node);
                        break; /* Its source array may be prepared later in this pass. */
                    }
                    cgen_error(g, name, "C generation cannot prepare this module instance type"); break;
                }
                ModuleInstance *instance = malloc(sizeof(*instance));
                if (!instance) { cgen_error(g, name, "out of memory while preparing a module instance"); break; }
                AstNode *selection = binding ? NULL : cgen_module_type_selection(g, node->as.declaration.type);
                AstNode *receiver = selection ? selection->as.select.base : NULL;
                if (component && !semantic_expression_type(g->context, component).denotes_type) receiver = component;
                AstNode *qualifier = cgen_module_component_qualifier(g, node->as.declaration.type);
                if (!receiver && qualifier) receiver = cgen_module_component_array(g, qualifier);
                *instance = (ModuleInstance){.symbol = name->symbol, .module = module,
                    .constant_type = node->kind == AST_CONST_DECL ? module : NULL,
                    .owner = cgen_storage_owner(g, name->symbol), .type_receiver = receiver, .reference = binding,
                    .id = ++g->serial, .next = g->instances};
                if (name->symbol->scope->kind == SCOPE_MODULE && node->kind != AST_CONST_DECL) {
                    instance->parent = cgen_module_namespace(g, name->symbol->scope->owner);
                    if (binding) {
                        for (AstNode *value = node->as.binding.value; value && value->kind == AST_SELECT; value = value->as.select.base)
                            instance->hook_capacity++;
                        /* Closed type definitions may add implicit outer receivers. */
                        for (Scope *scope = name->scope; scope; scope = scope->parent)
                            if (scope->kind == SCOPE_MODULE) instance->hook_capacity++;
                    }
                }
                g->instances = instance;
                cgen_push_node(g, &nodes, type->as.type_form.initial);
                cgen_push_node(g, &nodes, type->as.type_form.final);
            }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t i = 0; i < count; i++)
            for (AstNode *child = children[i]; child; child = child->next) cgen_push_node(g, &nodes, child);
    }
    ast_nodes_dispose(&nodes);
    ast_nodes_dispose(&deferred);
    ast_nodes_dispose(&records);
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i != g->entry_instance && cgen_module_place(g, i).module->type == g->entry_module)
            g->multiple_entry_instances = true;
    /* Routine profiles can prepare record projections outside the lexical
     * declaration walk. Their module constants need real snapshot slots. */
    for (RecordLayout *record = g->records; record && !g->failed; record = record->next)
        for (RecordField *field = record->fields; field; field = field->next) {
            Symbol *symbol = field->component->name->symbol;
            if (!field->component->is_constant || !field->native || field->array || cgen_module_instance(g, symbol)) continue;
            ModuleInstance *value = calloc(1, sizeof(*value));
            if (!value) { cgen_error(g, field->component->name, "out of memory while preparing a record module constant"); break; }
            *value = (ModuleInstance){.symbol = symbol, .module = field->native, .declared_module = field->native,
                .constant_type = field->native, .owner = cgen_storage_owner(g, symbol), .id = ++g->serial, .next = g->instances};
            g->instances = value;
        }
    /* Constants keep their source representation. Settle chains before
     * prototypes are emitted, without evaluating definition expressions. */
    bool changed;
    do {
        changed = false;
        for (ModuleInstance *i = g->instances; i; i = i->next) {
            if (!i->constant_type || !i->symbol) continue;
            AstNode *value = i->symbol->declaration->as.declaration.value;
            ModuleNamespace *source = cgen_module_receiver_namespace(g, value);
            if (source && cgen_module_place(g, i).module != source) {
                i->module = source; changed = true;
            }
        }
    } while (changed);
    /* Immutable module imports occur in native type parameters. Prepare
     * their descriptors even when the imported value is a formal view. */
    do {
        changed = false;
        for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
            if (!m->record_component) continue;
            for (ScopeImport *input = m->type->scope->imports; input; input = input->next) {
                ModuleInstance *value = cgen_module_instance(g, input->symbol);
                if (!value || (input->symbol->kind != SYMBOL_CONSTANT && input->symbol->kind != SYMBOL_PARAMETER)) continue;
                ModuleNamespace *source = cgen_module_place(g, value).module;
                AstNode *origin = source->type->type_template ? source->type->type_template : source->type;
                for (ModuleNamespace *projection = g->modules; projection; projection = projection->next)
                    if ((projection->type->type_template ? projection->type->type_template : projection->type) == origin) {
                        changed |= !projection->record_component;
                        projection->record_component = true;
                    }
            }
        }
    } while (changed && !g->failed);
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next) {
        bool instantiated = m->type == g->entry_module || m->record_component || m->measure_context;
        for (AstNode *field = m->type->as.type_form.members; field; field = field->next) {
            if (field->kind != AST_VAR_DECL) continue;
            AstNode *shape = semantic_component_shape(g->context, field->as.declaration.type);
            if (shape && shape->kind == AST_COLLECTION_TYPE) {
                AstNode *object = semantic_component_shape(g->context, shape->as.type_form.element);
                if (shape->as.type_form.element->kind == AST_APPLY || (object && object->kind == AST_MODULE_TYPE))
                    m->memory = true;
            }
        }
        Symbol *definition = cgen_module_definition_symbol(m);
        Symbol *origin = definition && definition->scope->kind == SCOPE_MODULE ? cgen_module_original_symbol(definition) : NULL;
        for (ModuleInstance *i = g->instances; i; i = i->next)
            if (!i->reference || i->array_symbol) {
                ModuleNamespace *used = cgen_module_place(g, i).module;
                instantiated |= used == m || (origin && cgen_module_original_symbol(cgen_module_definition_symbol(used)) == origin);
            }
        for (Routine *r = g->routines; r; r = r->next)
            for (Parameter *p = r->parameters; p; p = p->next)
                instantiated |= p->array && cgen_array_module_namespace(g, cgen_array_element_type(g, &p->array->layout)) == m;
        for (AstNode *d = m->type->as.type_form.members; d && !g->failed; d = d->next) {
            if (d->kind == AST_BIND_DECL) {
                for (AstNode *b = d->as.list.items; b && !g->failed; b = b->next)
                    cgen_prepare_module_binding(g, m, b, instantiated);
            }
            if (d->kind == AST_CONVERTER_DECL && !cgen_check_converter(g, d, instantiated, NULL)) break;
            if (d->kind != AST_VAR_DECL) continue;
            for (AstNode *name = d->as.declaration.names; name; name = name->next) {
                ExpressionType type = semantic_expression_type(g->context, name);
                if (cgen_module_instance(g, name->symbol)) continue;
                if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
                    AggregateStorage *a = cgen_prepare_module_aggregate(g, m, name, d->as.declaration.type, type);
                    if (a && semantic_fixed_address(d)) {
                        a->external_storage = a->reference = a->binding = a->initialized = true;
                        if (a->record_type) a->runtime_value = a->record_type = a->id;
                    }
                    continue;
                }
                if (!cgen_ctype(type)) {
                    if (instantiated) {
                        cgen_error(g, name, "module state type has no prepared storage representation");
                        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, d->as.declaration.type->span,
                            "module variable has type '%s'", expression_type_name(type));
                    }
                    continue;
                }
                Variable *v = calloc(1, sizeof(*v));
                if (!v) { cgen_error(g, name, "out of memory while preparing module state"); break; }
                *v = (Variable){.symbol = name->symbol, .type = type, .id = ++g->serial,
                    .is_unsigned = cgen_storage_unsigned(g, type, name), .global = true,
                    .module = m, .track_initialization = true, .next = g->variables};
                g->variables = v;
                if (semantic_fixed_address(d)) v->external_storage = v->reference = v->initialized = true;
            }
        }
        cgen_prepare_invariant(g, m);
        if (m->invariant.routine) {
            for (Variable *v = g->variables; v; v = v->next)
                if (v->module == m && (!v->reference || v->external_storage) && cgen_module_exports(m, v->symbol)) {
                    v->write_hook = v->id;
                    fprintf(g->globals, "#define euc_hook_%zu ((EucInvariant){euc_w_%zu, (void *)euc_self_%zu})\n",
                        v->id, m->write_check, m->id);
                }
            for (AggregateStorage *a = g->aggregates; a; a = a->next)
                if (a->module == m && (!a->binding || a->external_storage) && cgen_module_exports(m, a->symbol)) {
                    a->write_hook = a->id;
                    fprintf(g->globals, "#define euc_hook_%zu ((EucInvariant){euc_w_%zu, (void *)euc_self_%zu})\n",
                        a->id, m->write_check, m->id);
                }
        }
        if (instantiated && !g->failed) {
            cgen_module_action(g, m, &m->initial, m->type->as.type_form.initial, "initial action");
            if (m->type->as.type_form.final || cgen_module_has_components(g, m) || cgen_contains_tracked_pointers(g, m->type) ||
                cgen_contains_owned_values(g, m->type, OWNED_COLLECTION_STATE))
                cgen_module_action(g, m, &m->final, m->type->as.type_form.final, "final action");
            for (AstNode *d = m->type->as.type_form.members; d && !g->failed; d = d->next)
                if (d->kind == AST_VAR_DECL)
                    cgen_record_routine_interface(g, d->as.declaration.type, m->initial.routine);
            for (AggregateStorage *a = g->aggregates; a; a = a->next)
                if (a->module == m && cgen_array_element_type(g, &a->layout).kind == TYPE_RECORD) {
                    RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, &a->layout), m->type);
                    if (cgen_record_has_environment(g, record)) {
                        a->record_type = a->id;
                        g->uses_record_runtime = true;
                    }
                }
        }
    }
    for (Routine *r = g->routines; r; r = r->next) {
        if (!r->module) r->module = cgen_enclosing_module(g, r->symbol->scope);
        ModuleNamespace *module = cgen_module_for_scope(g, r->symbol->scope);
        if (module && module->invariant.routine && r->symbol->kind == SYMBOL_PROCEDURE && cgen_module_exports(module, r->symbol)) {
            r->invariant_module = module;
        }
    }
    for (ModuleInstance *i = g->instances; i; i = i->next)
        if (i->symbol) i->owner = cgen_storage_owner(g, i->symbol);
    /* Capture storage can precede registration of module action routines.
     * Resolve its lexical owner now, before environments and ABIs are fixed. */
    for (AggregateStorage *a = g->aggregates; a; a = a->next)
        if (a->symbol && a->captured && !a->module)
            a->owner = cgen_storage_owner(g, a->symbol);
    for (Variable *v = g->variables; v; v = v->next)
        if (v->symbol && v->captured && !v->module && !v->argument_snapshot && !v->implicit_marker)
            v->owner = cgen_storage_owner(g, v->symbol);
    for (ModuleNamespace *m = g->modules; m && !g->failed; m = m->next)
        prepare_module_arguments(g, m);
    for (ModuleNamespace *m = g->modules; m; m = m->next) {
        m->qualifier_namespace = module_qualifier_namespace(g, m);
        TypeAccess access = semantic_type_access(g->context, m->application, m->declaration->scope, TYPE_ACCESS_ALL);
        AstNode *selection = access.selection;
        if (!selection) {
            /* Type qualifiers retain their declaring namespace without a value receiver. */
            AstNode *name = m->application && m->application->kind == AST_APPLY ? m->application->as.apply.callee : m->application;
            if (m->type->type_definition || (name && name->kind == AST_SELECT &&
                semantic_expression_type(g->context, name->as.select.base).denotes_type)) {
                AstNode *receiver = NULL;
                m->definition_owner_namespace = prototype_owner(g, m->application, &receiver);
            } else if (!m->application) {
                ModuleNamespace *parent = cgen_module_identity_owner(g, cgen_module_definition_symbol(m));
                if (parent != m) m->definition_owner_namespace = parent;
            }
            AstNode *source = access.component_array;
            if (source && cgen_module_receiver_requires_snapshot(g, source)) {
                ModuleNamespace *element = cgen_module_component_definition(g, m->application);
                prepare_saved_module_receiver(g, m, &m->owner_receiver, element, source);
            }
            continue;
        }
        m->definition_receiver = selection->as.select.base;
        m->definition_namespace = cgen_module_namespace(g, semantic_component_shape(g->context, m->definition_receiver));
        AstNode *receiver = NULL;
        m->definition_owner_namespace = prototype_owner(g, m->application, &receiver);
        m->owner_expression = receiver;
        prepare_intermediate_receivers(g, m);
        if (!receiver) {
            ModuleIntermediateReceiver *last = m->intermediate_receivers;
            if (!last) continue;
            while (last->next) last = last->next;
            /* Reuse the saved context; a global body has no separate value owner. */
            m->owner_receiver.instance = last->saved.instance;
        } else {
            if (!cgen_module_receiver_requires_snapshot(g, receiver) && !cgen_module_receiver_requires_snapshot(g, m->definition_receiver) &&
                !m->intermediate_receivers) continue;
            prepare_saved_module_receiver(g, m, &m->owner_receiver, m->definition_owner_namespace, receiver);
        }
        if (m->definition_receiver != receiver &&
            (cgen_module_receiver_requires_snapshot(g, m->definition_receiver) || m->intermediate_receivers))
            prepare_saved_module_receiver(g, m, &m->environment_receiver, m->definition_namespace, m->definition_receiver);
    }
}

static bool module_scope_contains(ModuleNamespace *module, Scope *scope)
{
    for (; module && scope; scope = scope->parent)
        if (scope == module->type->scope ||
            (module->type->type_template && scope == module->type->type_template->scope)) return true;
    return false;
}

/* Copied alias scopes can belong to a projected body of the same module.
 * Match the nearest defining body before considering an enclosing receiver. */
static bool module_scope_matches(ModuleNamespace *module, Scope *scope)
{
    if (!module || !scope) return false;
    if (scope == module->type->scope) return true;
    AstNode *body = scope->kind == SCOPE_MODULE ? scope->owner : NULL;
    AstNode *origin = module->type->type_template ? module->type->type_template : module->type;
    return body && (body->type_template ? body->type_template : body) == origin;
}

/* A parameterless child namespace uses its parent's saved value exporter. */
static ModuleNamespace *module_namespace_exporter(ModuleNamespace *module)
{
    for (; module; module = module->definition_owner_namespace)
        if (module->definition_namespace) return module->definition_namespace;
    return NULL;
}

static ModuleNamespace *module_alias_scope(ModuleNamespace *module, Scope *scope)
{
    if (!module) return NULL;
    for (; scope; scope = scope->parent) {
        if (module_scope_matches(module->definition_namespace, scope)) return module->definition_namespace;
        for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next) {
            if (module_scope_matches(step->module, scope)) return step->module;
            for (ModuleNamespace *qualifier = module->qualifier_namespace; qualifier; qualifier = qualifier->definition_owner_namespace)
                if (module_namespace_exporter(qualifier) == step->module && module_scope_matches(qualifier, scope))
                    return step->module;
        }
    }
    return NULL;
}

/* Resolve each input's source once, before captures, layouts or C output.
 * Both capture analysis and definition emission consume this ordered plan. */
static DefinitionInput definition_input(Generator *g, ModuleNamespace *module,
                                          AstNode *declaration, Scope *scope, bool body)
{
    (void)g;
    ModuleNamespace *source = module->definition_namespace ? module->definition_namespace : module->definition_owner_namespace;
    ModuleNamespace *provider = module->intermediate_receivers ? module_alias_scope(module, scope) : source;
    DefinitionInput input = {.declaration = declaration, .body = body,
        .provider = provider, .exported = module_scope_contains(source, scope)};
    Scope *evaluation = declaration->argument_scope;
    ModuleNamespace *owner = module_alias_scope(module, evaluation);
    if (owner && owner == module->definition_namespace) input.retained = module->environment_receiver.instance;
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step; step = step->next)
        if (owner == step->module) { input.retained = step->saved.instance; break; }
    return input;
}

void cgen_prepare_definition_plans(Generator *g)
{
    for (ModuleNamespace *module = g->modules; module && !g->failed; module = module->next) {
        DefinitionPlan *plan = &module->definition;
        if (plan->ready) continue;
        AstNode *type = module->type;
        NodeStack arguments = {0};
        for (AstNode *a = type->type_arguments; a; a = a->next) cgen_push_node(g, &arguments, a);
        size_t count = arguments.count;
        for (AstNode *p = type->type_preconditions; p; p = p->next) count++;
        plan->inputs = calloc(count ? count : 1, sizeof(*plan->inputs));
        if (!plan->inputs) { ast_nodes_dispose(&arguments); cgen_error(g, type, "out of memory while preparing a definition plan"); break; }
        AstNode *origin = type->type_template ? type->type_template : type;
        while (arguments.count) {
            AstNode *a = arguments.items[--arguments.count];
            Scope *scope = cgen_module_original_symbol(a->as.declaration.names->symbol)->scope;
            plan->inputs[plan->count++] = definition_input(g, module, a,
                a->as.declaration.names->symbol->scope, scope == origin->scope->parent);
        }
        ast_nodes_dispose(&arguments);
        plan->arguments = plan->count;
        Symbol *name = cgen_module_body_identifier(type);
        AstNode *body = name ? (name->definition ? name->definition : name->declaration) : NULL;
        for (AstNode *p = type->type_preconditions; p; p = p->next) {
            Symbol *source = p->precondition_declaration ? p->precondition_declaration->symbol : NULL;
            bool in_body = source && body && cgen_module_original_symbol(source) == cgen_module_original_symbol(body->symbol);
            plan->inputs[plan->count++] = definition_input(g, module, p, p->argument_scope, in_body);
        }
        plan->ready = true;
    }
}

static bool definition_input_exported(Generator *g, ModuleNamespace *module, const DefinitionInput *input,
                                       ModuleInstance *environment, ModuleApplicationPart part)
{
    if (module->intermediate_receivers) {
        if (part == MODULE_APPLICATION_CALLER) return input->provider != NULL;
        if (part == MODULE_APPLICATION_EXPORTED)
            return environment && input->provider &&
                cgen_module_original_symbol(cgen_module_definition_symbol(input->provider)) ==
                cgen_module_original_symbol(cgen_module_definition_symbol(cgen_module_place(g, environment).module));
    }
    return input->exported;
}

static bool module_application_includes(ModuleApplicationPart part, bool body, bool exported)
{
    switch (part) {
    case MODULE_APPLICATION_ALL: return true;
    case MODULE_APPLICATION_ALIASES: return !body;
    case MODULE_APPLICATION_BODY: return body;
    case MODULE_APPLICATION_CALLER: return !body && !exported;
    case MODULE_APPLICATION_EXPORTED: return !body && exported;
    }
    return false;
}

void cgen_argument_binding(Generator *g, Variable *value, AstNode *site)
{
    if (!value->argument_snapshot || !value->shared) return;
    fprintf(g->out, "euc_binding_%zu = euc_shared_binding_create(", value->id);
    cgen_location(g, site->span); fprintf(g->out, ");\neuc_i_%zu = false;\n", value->id);
    (void)cgen_pointer_cleanup(g, value, 0, false);
}

static void remember_scalar_input(Generator *g, DefinitionInput *input, Symbol *symbol,
    ExpressionType type, size_t id, bool is_unsigned, size_t binding)
{
    TypeValue *value = cgen_new_type_value(g);
    if (!value) return;
    value->proxy = symbol; value->formal = input->declaration->as.declaration.names->symbol;
    value->type = type; value->argument = input->declaration->as.declaration.value;
    value->id = id; value->is_unsigned = is_unsigned; value->shared_binding = binding;
    cgen_remember_type_input(g, value);
    cgen_bind_type_value(g, symbol, value);
}

static void module_application_part(Generator *g, AstNode *type,
    ModuleInstance *environment, ModuleInstance *owner, ModuleApplicationPart part)
{
    ModuleInstance *saved_environment = g->definition.environment, *saved_owner = g->definition.owner;
    ModuleNamespace *module = cgen_module_namespace(g, type);
    if (!module || !module->definition.ready) {
        cgen_error(g, type, "module definition has no prepared evaluation plan"); return;
    }
    DefinitionPlan *plan = &module->definition;
    for (size_t i = 0; i < plan->arguments && !g->failed; i++) {
        DefinitionInput *input = &plan->inputs[i];
        AstNode *a = input->declaration;
        bool exported = definition_input_exported(g, module, input, environment, part);
        if (!module_application_includes(part, input->body, exported)) continue;
        Symbol *symbol = cgen_module_argument_symbol(a);
        ExpressionType argument_type = cgen_prototype_value_type(g, a->as.declaration.type);
        if (cgen_structured_type_value(argument_type)) {
            CallBinding *bound = cgen_call_binding_exact(g, symbol);
            AggregateStorage *stored = cgen_declared_aggregate(g, symbol);
            ModuleInstance *stored_module = cgen_module_instance(g, symbol);
            if (!(bound && (bound->array || bound->module)) &&
                ((stored && stored->owner != g->current) ||
                 (stored_module && stored_module->owner != g->current))) continue;
            g->definition = (DefinitionContext){saved_environment, saved_owner};
            for (Scope *scope = a->argument_scope; environment && scope; scope = scope->parent)
                if (scope == cgen_module_place(g, environment).module->type->scope) {
                    g->definition = (DefinitionContext){environment, owner}; break;
                }
            if (input->retained) g->definition = (DefinitionContext){input->retained, input->retained};
            TypeValue *value = cgen_new_type_value(g);
            if (!value) break;
            value->proxy = symbol; value->formal = a->as.declaration.names->symbol;
            value->type = argument_type; value->argument = a->as.declaration.value;
            if (bound && (bound->array || bound->module)) {
                value->id = bound->value; value->aggregate = bound->array; value->module = bound->module;
                value->shared_binding = bound->shared_binding;
            } else {
                value->id = ++g->serial;
                cgen_freeze_type_values_mode(g, value, false, true);
            }
            cgen_remember_type_input(g, value);
            cgen_bind_type_value(g, symbol, value);
            g->definition = (DefinitionContext){environment, owner};
            continue;
        }
        Variable *stored = cgen_variable(g, symbol);
        Variable immediate = {.type = stored ? stored->type : semantic_expression_type(g->context, a->as.declaration.type),
            .owner = g->current};
        Variable *target = stored ? stored : &immediate;
        /* A manifest actual still needs checking against runtime bounds. */
        if (!stored && (!g->checks || !cgen_runtime_scalar_range(g, target->type))) continue;
        CallBinding *bound = cgen_call_binding_exact(g, cgen_module_argument_symbol(a));
        if (bound && bound->value && (!target->shared || bound->shared_binding)) {
            remember_scalar_input(g, input, symbol, argument_type, bound->value,
                bound->is_unsigned, bound->shared_binding);
            continue;
        }
        if (target->owner != g->current) continue; /* An enclosing application is already frozen. */
        g->definition = (DefinitionContext){saved_environment, saved_owner};
        /* Substitution moves expressions into application scopes. Keep their
         * original definition environment for unqualified routine calls. */
        for (Scope *scope = a->argument_scope; environment && scope; scope = scope->parent)
            if (scope == cgen_module_place(g, environment).module->type->scope) {
                g->definition = (DefinitionContext){environment, owner};
                break;
            }
        if (module && module->intermediate_receivers) {
            ModuleInstance *context = input->retained;
            if (context) g->definition = (DefinitionContext){context, context};
        }
        size_t value = cgen_expression(g, a->as.declaration.value);
        g->definition = (DefinitionContext){environment, owner};
        if (!stored) target->is_unsigned = g->last_unsigned;
        value = cgen_convert(g, value, g->last_unsigned, target->is_unsigned, a->as.declaration.value);
        cgen_check_pointer_types(g, target->type, a->as.declaration.type,
            semantic_expression_type(g->context, a->as.declaration.value), a->as.declaration.value, NULL);
        cgen_module_argument_range(g, target, value, a->as.declaration.value);
        if (stored) {
            cgen_argument_binding(g, target, a);
            cgen_value_copy(g, cgen_native_place(g, target), (ValueOperand){.temporary = value,
                .site = a->as.declaration.value});
            target->initialized = true;
        }
        remember_scalar_input(g, input, symbol, argument_type, value, target->is_unsigned,
            stored && stored->shared ? stored->id : 0);
    }
    g->definition = (DefinitionContext){environment, owner};
    for (size_t i = plan->arguments; i < plan->count && !g->failed; i++) {
        const DefinitionInput *input = &plan->inputs[i];
        bool exported = definition_input_exported(g, module, input, environment, part);
        if (module_application_includes(part, input->body, exported))
            cgen_module_precondition(g, input->declaration);
    }
    g->definition = (DefinitionContext){saved_environment, saved_owner};
}

void cgen_module_application(Generator *g, AstNode *type,
                               ModuleInstance *environment, ModuleInstance *owner)
{
    module_application_part(g, type, environment, owner, MODULE_APPLICATION_ALL);
}

/* A receiver expression still contains the alias declaration's formal names.
 * Rebind only these unqualified names to the already frozen actuals. */
void cgen_bind_module_receiver_arguments(Generator *g, AstNode *type, AstNode *receiver,
    ModuleInstance *caller_environment, ModuleInstance *caller_owner, Routine *callee)
{
    NodeStack nodes = {0};
    CallBinding *saved = g->call_bindings;
    cgen_push_node(g, &nodes, receiver);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        cgen_push_children(g, &nodes, node);
        if (node->kind != AST_NAME || !node->symbol) continue;
        CallBinding *existing = g->call_bindings;
        while (existing != saved && existing->symbol != cgen_storage_symbol(node->symbol)) existing = existing->next;
        if (existing != saved) continue;
        for (AstNode *a = type->type_arguments; a; a = a->next) {
            if (cgen_module_original_symbol(node->symbol) != cgen_module_original_symbol(a->as.declaration.names->symbol)) continue;
            Variable *value = cgen_variable(g, cgen_module_argument_symbol(a));
            if (callee && value && value->owner == callee) value = NULL;
            ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
            g->definition = (DefinitionContext){caller_environment, caller_owner};
            cgen_bind_type_argument_recipes(g, callee, a->as.declaration.value);
            size_t id = value ? cgen_read_storage(g, value, node, value->type, ++g->serial) : cgen_expression(g, a->as.declaration.value);
            g->definition = (DefinitionContext){environment, owner};
            bool is_unsigned = value ? value->is_unsigned : g->last_unsigned;
            if (g->failed) break;
            fprintf(g->out, "(void)euc_t_%zu;\n", id);
            CallBinding *binding = calloc(1, sizeof(*binding));
            if (!binding) { cgen_error(g, node, "out of memory while binding a module receiver argument"); break; }
            *binding = (CallBinding){.symbol = cgen_storage_symbol(node->symbol), .value = id,
                .is_unsigned = is_unsigned, .next = g->call_bindings};
            g->call_bindings = binding;
            break;
        }
    }
    ast_nodes_dispose(&nodes);
}

void cgen_module_definition_identity(Generator *g, AstNode *declaration)
{
    for (DefinitionKey *key = g->definition_keys; key; key = key->next) {
        AstNode *d = key->declaration ? key->declaration :
            key->prototype->definition ? key->prototype->definition : key->prototype->declaration;
        if (key->value && key->value->symbol == &key->capture && d == declaration) {
            cgen_variable_value(g, key->value); fputs(" = euc_definition_identity(", g->out);
            cgen_location(g, declaration->span); fputs(");\n", g->out); cgen_set_initialized(g, key->value);
        }
    }
}

static ModuleInstance *save_module_receiver(Generator *g, ModuleInstance *saved, ModuleInstance *value)
{
    if (!saved || !value) return value;
    /* A value parameter can have a specialized native frame. Retain that
     * binding with the receiver; routine emission restores its declared ABI. */
    saved->module = cgen_module_place(g, value).module;
    saved->identity = cgen_module_place(g, value).identity;
    saved->context = cgen_module_place(g, value).context;
    if (saved->shared_binding) {
        AstNode declaration = {.kind = AST_CONST_DECL, .scope = saved->symbol->scope, .span = saved->symbol->span,
            .as.declaration = {.type = cgen_module_place(g, value).module->type}};
        Symbol symbol = {.kind = SYMBOL_CONSTANT, .name = "saved type receiver source", .scope = saved->symbol->scope,
            .declaration = &declaration, .definition = &declaration, .span = saved->symbol->span};
        AstNode source = {.kind = AST_NAME, .symbol = &symbol, .scope = symbol.scope, .span = symbol.span};
        AstNode target = {.kind = AST_NAME, .symbol = saved->symbol, .scope = symbol.scope, .span = symbol.span};
        CallBinding binding = {.symbol = &symbol, .module = value, .next = g->call_bindings};
        g->call_bindings = &binding;
        cgen_module_snapshot_value(g, saved, &target, &source, &target, g->global_declarations, NULL);
        g->call_bindings = binding.next;
        size_t transfer = 0;
        cgen_begin_reference_transfer(g, &transfer);
        cgen_module_value_references(g, saved, transfer, true, source.span, 0);
        ModuleInstance *root = value;
        while (root->receiver) root = root->receiver;
        ValueCleanup *owned = cgen_owned_temporary(g, root->id);
        if (cgen_structured_temporary(owned)) cgen_consume_owned_temporary(g, owned, transfer, source.span);
        fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
        cgen_location(g, source.span); fputs(");\n", g->out);
        cgen_register_module_snapshot(g, saved, &target);
        return saved;
    }
    FILE *declarations = g->current ? g->functions : g->globals;
    const char *prefix = g->current ? "" : "static ";
    fprintf(declarations, "%sEucModule_%zu *euc_m_%zu = NULL;\n", prefix, cgen_module_place(g, saved).module->id, saved->id);
    if (g->write_hooks) {
        fprintf(declarations, "%sEucInvariant euc_mh_%zu = {0};\n", prefix, saved->id);
        if (g->current) fprintf(declarations, "(void)euc_mh_%zu;\n", saved->id);
    }
    fprintf(g->out, "euc_m_%zu = ", saved->id);
    cgen_module_pointer(g, value); fprintf(g->out, ";\n(void)euc_m_%zu;\n", saved->id);
    return saved;
}

static void module_definition_chain(Generator *g, ModuleNamespace *module,
    ModuleInstance **environment, ModuleInstance **owner)
{
    ModuleInstance *caller = g->definition.environment, *caller_owner = g->definition.owner;
    CallBinding *bindings = g->call_bindings;
    module_application_part(g, module->type, caller, caller_owner, MODULE_APPLICATION_CALLER);
    ModuleNamespace *qualifier_owner = module_qualifier_value_owner(g, module);
    if (!qualifier_owner) cgen_module_definition_qualifier(g, module);
    cgen_bind_module_receiver_arguments(g, module->type, module->definition_receiver, caller, caller_owner, NULL);
    ModuleInstance *context = g->failed ? NULL : cgen_module_receiver(g, module->definition_receiver);
    context = save_module_receiver(g, module->environment_receiver.instance, context);
    if (!context && !g->failed) cgen_error(g, module->definition_receiver, "module type requires an addressable exporting instance");
    g->definition = (DefinitionContext){caller, caller_owner};
    module_application_part(g, module->type, context, context, MODULE_APPLICATION_EXPORTED);
    if (!g->failed && context && qualifier_owner == cgen_module_place(g, context).module) {
        g->definition = (DefinitionContext){context, context};
        cgen_module_definition_qualifier(g, module);
    }
    for (ModuleIntermediateReceiver *step = module->intermediate_receivers; step && !g->failed; step = step->next) {
        g->definition = (DefinitionContext){context, context};
        cgen_bind_module_receiver_arguments(g, module->type, step->receiver, caller, caller_owner, NULL);
        context = g->failed ? NULL : cgen_module_receiver(g, step->receiver);
        context = save_module_receiver(g, step->saved.instance, context);
        if (!context && !g->failed) cgen_error(g, step->receiver, "module type requires an addressable intermediate instance");
        g->definition = (DefinitionContext){caller, caller_owner};
        module_application_part(g, module->type, context, context, MODULE_APPLICATION_EXPORTED);
        if (!g->failed && qualifier_owner == cgen_module_place(g, context).module) {
            g->definition = (DefinitionContext){context, context};
            cgen_module_definition_qualifier(g, module);
        }
    }
    g->definition = (DefinitionContext){context, context};
    if (module->owner_expression) {
        cgen_bind_module_receiver_arguments(g, module->type, module->owner_expression, caller, caller_owner, NULL);
        *owner = g->failed ? NULL : cgen_module_receiver(g, module->owner_expression);
        *owner = save_module_receiver(g, module->owner_receiver.instance, *owner);
    } else *owner = context; /* A global body needs the last alias context, not another instance. */
    if (!*owner && !g->failed) cgen_error(g, module->application, "module type requires an addressable defining instance");
    *environment = context;
    cgen_restore_call_bindings(g, bindings);
    g->definition = (DefinitionContext){caller, caller_owner};
}

void cgen_module_definition(Generator *g, AstNode *type, AstNode *site)
{
    if (type == g->entry_module) return;
    /* A value-derived component already owns its elaborated definition. */
    if (site->kind == AST_TYPE_DECL && !site->as.declaration.parameters &&
        cgen_module_component_array(g, site->as.declaration.type)) {
        if (cgen_storage_owner(g, site->as.declaration.names->symbol) == g->current)
            (void)cgen_module_component_source(g, site->as.declaration.type);
        return;
    }

    /* Emit an application's snapshots in its defining activation. A helper
     * may instantiate an alias, but must not move its definition there. */
    if (type->type_arguments &&
        cgen_storage_owner(g, cgen_module_argument_symbol(type->type_arguments)) != g->current) return;
    ModuleNamespace *module = g->modules;
    while (module && module->type != type) module = module->next;
    if (!module) { cgen_error(g, site, "C generation cannot locate this module definition"); return; }
    Symbol *prototype = cgen_module_definition_symbol(module);
    Routine *activation = module->owner_receiver.instance ? module->owner_receiver.instance->owner :
        prototype ? cgen_storage_owner(g, prototype) : NULL;
    /* A local body is frozen at its declaration. An application has its own
     * definition site, guarded by the ownership of its arguments above. */
    if (!type->type_arguments && activation && activation != g->current) return;
    if (module->prepared) return;
    module->prepared = true;
    /* Aliases can share receiver syntax while binding different actuals.
     * Reuse results within this definition, never across its activations. */
    size_t result_epoch = g->result_epoch;
    g->result_epoch = ++g->result_generation;
    if (module->declaration == &module->anonymous_declaration)
        cgen_module_definition_identity(g, module->declaration);
    ModuleNamespace *declaring = cgen_module_identity_owner(g, prototype);
    AstNode *component = module->definition_receiver ? NULL :
        cgen_module_component_qualifier(g, module->application);
    bool staged_namespace = !module->definition_receiver && (module->definition_owner_namespace || component);
    /* Namespace arguments can refer to the transparent alias's own snapshots. */
    if (staged_namespace)
        module_application_part(g, type, g->definition.environment, g->definition.owner, MODULE_APPLICATION_CALLER);
    if (!module->definition_receiver && !component) cgen_module_definition_qualifier(g, module);
    if (g->failed) return;
    ModuleInstance *saved_environment = g->definition.environment, *saved_owner = g->definition.owner;
    ModuleInstance *environment = saved_environment, *owner = saved_owner;
    CallBinding *component_bindings = g->call_bindings;
    if (component)
        cgen_bind_module_receiver_arguments(g, type, cgen_module_component_array(g, component),
            saved_environment, saved_owner, NULL);
    ModuleInstance *retained = component ? cgen_module_component_source(g, component) : NULL;
    cgen_restore_call_bindings(g, component_bindings);
    if (retained && module->owner_receiver.instance)
        retained = save_module_receiver(g, module->owner_receiver.instance, retained);
    /* A direct ComponentType alias already owns its complete definition.
     * Only arguments of a surrounding alias and the source view are new. */
    if (retained && cgen_module_component_array(g, module->application)) {
        g->result_epoch = result_epoch;
        return;
    }
    if (retained) {
        environment = owner = retained;
        g->definition = (DefinitionContext){retained, retained};
        cgen_module_definition_qualifier(g, module);
        g->definition = (DefinitionContext){saved_environment, saved_owner};
    }
    if (module->intermediate_receivers) {
        module_definition_chain(g, module, &environment, &owner);
        if (g->failed) return;
    } else if (module->definition_receiver) {
        CallBinding *bindings = g->call_bindings;
        bool snapshot_environment = module->owner_receiver.instance && cgen_module_receiver_requires_snapshot(g, module->definition_receiver);
        ModuleNamespace *qualifier_owner = module_qualifier_value_owner(g, module);
        /* A local or global alias has no exporting instance available before
         * its own receiver is produced. Freeze its inputs in the caller first. */
        if (snapshot_environment)
            module_application_part(g, type, saved_environment, saved_owner,
                module->environment_receiver.instance ? MODULE_APPLICATION_CALLER : MODULE_APPLICATION_ALIASES);
        if (!qualifier_owner) cgen_module_definition_qualifier(g, module);
        if (snapshot_environment)
            cgen_bind_module_receiver_arguments(g, type, module->definition_receiver, saved_environment, saved_owner, NULL);
        environment = g->failed ? NULL : cgen_module_receiver(g, module->definition_receiver);
        environment = save_module_receiver(g, module->environment_receiver.instance, environment);
        g->definition.environment = environment;
        if (module->owner_receiver.instance) {
            if (module->environment_receiver.instance)
                module_application_part(g, type, environment, saved_owner, MODULE_APPLICATION_EXPORTED);
            if (qualifier_owner && !g->failed) {
                g->definition.owner = environment;
                cgen_module_definition_qualifier(g, module);
                g->definition.owner = saved_owner;
            }
            if (!snapshot_environment) {
                g->definition = (DefinitionContext){saved_environment, saved_owner};
                module_application_part(g, type, environment, saved_owner, MODULE_APPLICATION_ALIASES);
                g->definition.environment = environment;
            }
            if (!snapshot_environment || module->definition_receiver != module->owner_expression)
                cgen_bind_module_receiver_arguments(g, type, module->owner_expression, saved_environment, saved_owner, NULL);
            ModuleInstance *selection_owner = g->definition.owner;
            g->definition.owner = environment;
            owner = g->failed ? NULL : module->definition_receiver == module->owner_expression ?
                environment : cgen_module_receiver(g, module->owner_expression);
            g->definition.owner = selection_owner;
            cgen_restore_call_bindings(g, bindings);
            owner = save_module_receiver(g, module->owner_receiver.instance, owner);
        } else owner = cgen_module_type_owner(g, module->application);
        g->definition.environment = saved_environment;
        if (!environment || !owner) {
            if (!g->failed) cgen_error(g, site, "module type application requires an addressable defining instance");
            return;
        }
    }
    /* Resolve receiver contexts before elaborating the declaring namespaces. */
    ModuleNamespace *record_owner = NULL;
    if (module->declaration == &module->anonymous_declaration && prototype &&
        (prototype->scope->kind == SCOPE_RECORD || prototype->scope->kind == SCOPE_VARIANT))
        for (Scope *scope = module->type->scope->parent; scope && !record_owner; scope = scope->parent)
            if (scope->kind == SCOPE_MODULE) record_owner = cgen_module_namespace(g, scope->owner);
    ModuleNamespace *definitions[] = {declaring, module->owner_expression ? NULL : module->definition_owner_namespace,
        record_owner};
    g->definition = (DefinitionContext){environment, owner};
    for (size_t i = 0; i < sizeof definitions / sizeof *definitions && !g->failed; i++) {
        ModuleNamespace *space = definitions[i];
        if (retained && space && cgen_module_original_symbol(cgen_module_definition_symbol(space)) ==
            cgen_module_original_symbol(cgen_module_definition_symbol(cgen_module_place(g, retained).module))) continue;
        if (space && space != module && !space->prepared)
            cgen_module_definition(g, space->type, space->declaration);
    }
    g->definition = (DefinitionContext){saved_environment, saved_owner};
    if (staged_namespace)
        module_application_part(g, type, environment, owner, MODULE_APPLICATION_EXPORTED);
    module_application_part(g, type, environment, owner,
        module->owner_receiver.instance || staged_namespace ? MODULE_APPLICATION_BODY : MODULE_APPLICATION_ALL);
    g->definition = (DefinitionContext){environment, owner};
    /* Constants and nested types are evaluated in the defining scope.
     * Variables and actions belong to each instance, not the namespace. */
    for (AstNode *member = type->as.type_form.members; member && !g->failed; member = member->next) {
        if (member->kind == AST_CONST_DECL && cgen_type_input_deferred(g, member->as.declaration.value)) {
            ExpressionType value_type = semantic_expression_type(g->context, member->as.declaration.names);
            if (cgen_structured_type_value(value_type)) {
                for (AstNode *name = member->as.declaration.names; name && !g->failed; name = name->next) {
                    TypeValue *value = cgen_new_type_value(g);
                    if (!value) break;
                    value->proxy = value->formal = name->symbol; value->type = value_type;
                    value->argument = member->as.declaration.value; value->id = ++g->serial;
                    cgen_freeze_type_value(g, value, false, true);
                    cgen_bind_type_input(g, value);
                }
                continue;
            }
        }
        if (member->kind == AST_CONST_DECL || member->kind == AST_TYPE_DECL)
            cgen_declaration(g, member);
        else if (member->kind == AST_VAR_DECL && member->as.declaration.type) {
            AstNode *syntax = member->as.declaration.type;
            AstNode *body = syntax->kind == AST_MODULE_TYPE ? syntax : syntax->type_instance;
            AstNode *shape = semantic_component_shape(g->context, syntax);
            NodeChain shape_chain = {0};
            while (node_chain_visit(&shape_chain, shape) && shape->kind == AST_ARRAY_TYPE) {
                syntax = shape->as.type_form.element;
                shape = semantic_component_shape(g->context, syntax);
                body = shape;
            }
            if (body && body->kind == AST_MODULE_TYPE) cgen_module_definition(g, body, member);
            else if (shape && shape->kind == AST_RECORD_TYPE) {
                RecordLayout *record = cgen_record_layout(g,
                    (ExpressionType){.kind = TYPE_RECORD, .identity = shape}, member);
                if (record && record->native_components) cgen_define_type(g, syntax);
            }
        }
    }
    g->definition = (DefinitionContext){saved_environment, saved_owner};
    g->result_epoch = result_epoch;
}

bool cgen_type_input_deferred(Generator *g, AstNode *expression)
{
    return g->open_type_context && constant_classify(expression,
        &g->context->diagnostics) == CONSTANT_CLASS_UNKNOWN;
}

void cgen_type_precondition(Generator *g, AstNode *pre, bool module)
{
    if (!pre || !pre->as.assertion.condition) return;
    if (cgen_type_input_deferred(g, pre->as.assertion.condition)) return;
    ConstantValue value = constant_evaluate(pre->as.assertion.condition, &g->context->diagnostics);
    if (value.kind == CONSTANT_BOOLEAN) {
        if (!value.boolean) cgen_error(g, pre, module ? "module type precondition is false" : "type precondition is false");
        return;
    }
    if (!g->checks || g->metadata_replay || !semantic_checking_enabled(pre->scope)) return;
    bool guarded = !g->expression_depth && cgen_collection_condition_guard(g, pre);
    size_t condition = cgen_expression(g, pre->as.assertion.condition);
    fprintf(g->out, "if (!euc_t_%zu) euc_check_fail(", condition);
    cgen_location(g, pre->span);
    fputs(module ? ", \"module type precondition failed\");\n" : ", \"type precondition failed\");\n", g->out);
    if (guarded) fputs("}\n", g->out);
}

void cgen_module_precondition(Generator *g, AstNode *pre)
{
    cgen_type_precondition(g, pre, true);
}
