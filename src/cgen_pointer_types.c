#include "cgen_collections.h"
#include "node_chain.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_definitions.h"
#include "type_access.h"
#include <stdlib.h>

static bool value_collection(PointerCollection *binding)
{
    return !binding->declaration->as.declaration.type;
}

PointerCollection *cgen_pointer_collection_binding(Generator *g, ExpressionType type)
{
    if (type.kind != TYPE_POINTER) return NULL;
    for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next)
        if (!value_collection(binding) && binding->type == type.identity) return binding;
    return NULL;
}

PointerCollection *cgen_pointer_profile(Generator *g, AstNode *declaration)
{
    if (!declaration || (declaration->kind != AST_PARAMETER && declaration->kind != AST_RESULT)) return NULL;
    for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next)
        if (binding->declaration == declaration) return binding;
    return NULL;
}

bool cgen_pointer_context_type(Generator *g, ExpressionType type)
{
    if (type.kind != TYPE_POINTER) return false;
    PointerCollection *binding = cgen_pointer_collection_binding(g, type);
    if (binding && (binding->owners || binding->declaration->kind == AST_PARAMETER || binding->declaration->kind == AST_RESULT)) return true;
    AstNode *collection = semantic_pointer_collection(type);
    while (collection && collection->kind == AST_SELECT) collection = collection->as.select.base;
    return collection && (collection->kind == AST_APPLY || collection->kind == AST_DEREFERENCE ||
        (collection->kind == AST_NAME && collection->symbol && !cgen_module_storage(collection->symbol)));
}

bool cgen_pointer_result_context(Generator *g, Routine *routine)
{
    return routine && routine->result && cgen_pointer_context_type(g, routine->result_type);
}

bool cgen_pointer_stored_expression(Generator *g, AstNode *node)
{
    bool component = (node->kind == AST_SELECT &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD) ||
        (node->kind == AST_APPLY && semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY);
    if (component) {
        PointerCollection *binding = cgen_pointer_collection_binding(g, semantic_expression_type(g->context, node));
        if (!binding) return false;
        for (Scope *scope = node->scope; scope; scope = scope->parent)
            if (scope == binding->symbol.scope) return false;
        return true; /* A departed producer supplies the profile through its value. */
    }
    AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
    return cgen_pointer_result_context(g, cgen_routine(g, callee->symbol));
}

size_t cgen_pointer_argument_identity(Generator *g, Parameter *parameter,
    AstNode *source, Variable *storage, size_t identity)
{
    if (!g->checks || !cgen_pointer_profile(g, parameter->name->symbol->declaration)) return 0;
    if (identity) return identity;
    ExpressionType type = semantic_expression_type(g->context, source);
    AstNode selected = {0};
    Variable *collection = storage ? cgen_pointer_collection_storage(g, storage, type, source) :
        cgen_collection_storage(g, cgen_pointer_collection_site(g, type, source, &selected));
    if (g->failed) return 0;
    identity = ++g->serial;
    fprintf(g->out, "const uint64_t euc_pointer_type_%zu = ", identity);
    if (storage) cgen_pointer_type_identity(g, storage, collection);
    else { fputc('(', g->out); cgen_collection_address(g, collection); fputs(")->identity", g->out); }
    fputs(";\n", g->out);
    return identity;
}

AstNode *cgen_pointer_collection(Generator *g, ExpressionType type)
{
    PointerCollection *binding = cgen_pointer_collection_binding(g, type);
    return binding ? &binding->name : semantic_pointer_collection(type);
}

AstNode *cgen_pointer_collection_site(Generator *g, ExpressionType type,
    AstNode *site, AstNode *selection)
{
    AstNode *receiver = cgen_type_component_receiver(site, "ItsType");
    AstNode *value = receiver ? receiver : site;
    NodeChain value_chain = {0};
    while (node_chain_visit(&value_chain, value)) {
        if (value->kind == AST_APPLY) value = value->as.apply.callee;
        /* Projected constants read the original value snapshot and therefore
         * the original frozen collection, in analysis and emission alike. */
        Symbol *symbol = value->symbol && value->symbol->constant_origin ?
            cgen_storage_symbol(value->symbol) : value->symbol;
        AstNode *declaration = symbol ? symbol->declaration : NULL;
        for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next)
            if (value_collection(binding) && binding->declaration == declaration) {
                type.collection = &binding->name;
                return semantic_pointer_collection_site(type, site, selection);
            }
        AstNode *syntax = declaration ? semantic_declaration_type_syntax(declaration) : NULL;
        while (syntax && syntax->kind == AST_ARRAY_TYPE) syntax = syntax->as.type_form.element;
        AstNode *receiver = cgen_type_component_receiver(syntax, "ItsType");
        if (receiver) value = receiver;
        else if (syntax && (syntax->kind == AST_NAME || syntax->kind == AST_SELECT)) value = syntax;
        else break;
    }
    type.collection = cgen_pointer_collection(g, type);
    return semantic_pointer_collection_site(type, site, selection);
}

/* Stable named components need no extra storage. An evaluated receiver must
 * be selected at declaration execution, before any selector can change. */
static bool evaluated_collection(AstNode *expression)
{
    while (expression && expression->kind == AST_SELECT) expression = expression->as.select.base;
    return expression && (expression->kind == AST_APPLY || expression->kind == AST_DEREFERENCE);
}

/* Retain every dynamic ancestor, not selector arguments or unrelated calls. */
static void prepare_collection_owners(Generator *g, PointerCollection *binding)
{
    NodeStack nodes = {0};
    cgen_push_node(g, &nodes, binding->expression);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        if (node->kind == AST_SELECT) cgen_push_node(g, &nodes, node->as.select.base);
        else if (cgen_collection_access_node(g, node)) {
            AstNode *pointer = node->kind == AST_DEREFERENCE ? node->as.dereference.operand : node->as.apply.arguments;
            if (cgen_tracked_pointer(g, semantic_expression_type(g->context, pointer))) {
                PointerCollectionOwner *owner = calloc(1, sizeof(*owner));
                if (!owner) { cgen_error(g, node, "out of memory while retaining a pointer collection owner"); break; }
                owner->object = node; owner->next = binding->owners; binding->owners = owner;
            }
            cgen_push_node(g, &nodes, pointer);
            if (node->kind == AST_APPLY) cgen_push_node(g, &nodes, node->as.apply.callee);
        } else if (node->kind == AST_APPLY &&
            semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY)
            cgen_push_node(g, &nodes, node->as.apply.callee);
    }
    ast_nodes_dispose(&nodes);
    if (binding->owners && binding->slot->module) {
        binding->context = cgen_prepare_module_binding_owner(g, binding->slot->module,
            &binding->storage, binding->declaration, &binding->symbol);
        if (binding->context) binding->context->context = true;
    }
}

PointerCollection *cgen_pointer_collection_owner(Generator *g, AstNode *object)
{
    for (PointerCollectionOwner *owner = g->binding_collection ? g->binding_collection->owners : NULL;
         owner; owner = owner->next)
        if (owner->object == object) return g->binding_collection;
    return NULL;
}

void cgen_pointer_binding_context(Generator *g, PointerCollection *binding)
{
    if (binding->context)
        fprintf(g->out, "euc_self_%zu->bound_context_%zu", binding->context->module->id, binding->context->id);
    else fprintf(g->out, "euc_binding_%zu", binding->slot->id);
}

static void prepare_pointer(Generator *g, AstNode *declaration, AstNode *syntax)
{
    ExpressionType type = semantic_expression_type(g->context, syntax);
    AstNode *expression = semantic_pointer_collection(type);
    bool retained = !declaration->as.declaration.type;
    AstNode *value = declaration->as.declaration.value;
    bool inferred_nil = retained && value && value->kind == AST_SELECT && value->symbol &&
        value->symbol->standard == STANDARD_COLLECTION_NIL;
    if (inferred_nil) expression = value->as.select.base;
    if (retained)
        for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next)
            if (binding->declaration == declaration) return;
    AstNode *root = expression;
    while (root && root->kind == AST_SELECT) root = root->as.select.base;
    bool local_profile = declaration->kind == AST_RESULT &&
        root && root->kind == AST_NAME && root->symbol && !cgen_module_storage(root->symbol);
    if ((!evaluated_collection(expression) && !local_profile && !retained) ||
        (!retained && cgen_pointer_collection_binding(g, type))) return;
    PointerCollection *binding = calloc(1, sizeof(*binding));
    Variable *slot = calloc(1, sizeof(*slot));
    if (!binding || !slot) {
        free(binding); free(slot);
        cgen_error(g, declaration, "out of memory while preparing a pointer type collection"); return;
    }
    AstNode *name = declaration->as.declaration.names;
    ExpressionType collection = semantic_expression_type(g->context, expression);
    binding->declaration = declaration; binding->type = type.identity;
    binding->expression = retained && !inferred_nil ? NULL : expression;
    /* A constant's frozen collection belongs to the same definition
     * activation as its value, including in local module namespaces. */
    binding->symbol = (Symbol){.kind = declaration->kind == AST_CONST_DECL ? SYMBOL_CONSTANT : SYMBOL_VARIABLE,
        .name = name->symbol->name,
        .length = name->symbol->length, .span = syntax->span, .scope = name->symbol->scope,
        .declaration = &binding->storage, .definition = &binding->storage};
    binding->name = (AstNode){.kind = AST_NAME, .scope = name->scope, .span = syntax->span,
        .symbol = &binding->symbol, .expression_type = collection, .expression_type_state = 2,
        .as.text = {.data = binding->symbol.name, .length = binding->symbol.length}};
    binding->storage = (AstNode){.kind = AST_VAR_DECL, .scope = name->scope, .span = syntax->span,
        .as.declaration = {.names = &binding->name, .type = collection.identity}};
    ModuleNamespace *module = name->symbol->scope->kind == SCOPE_MODULE && declaration->kind != AST_CONST_DECL ?
        cgen_enclosing_module(g, name->symbol->scope) : NULL;
    *slot = (Variable){.symbol = &binding->symbol, .type = collection, .id = ++g->serial,
        .captured = true, .reference = true, .readonly = true, .initialized = true,
        .owner = module ? NULL : cgen_storage_owner(g, name->symbol), .module = module,
        .next = g->variables};
    slot->global = module || !slot->owner;
    g->variables = slot; binding->slot = slot;
    binding->next = g->pointer_collections; g->pointer_collections = binding;
    prepare_collection_owners(g, binding);
}

static void prepare_collection(Generator *g, AstNode *declaration)
{
    if ((declaration->kind != AST_TYPE_DECL && declaration->kind != AST_VAR_DECL &&
         declaration->kind != AST_CONST_DECL && declaration->kind != AST_PARAMETER &&
         declaration->kind != AST_RESULT) || declaration->as.declaration.parameters) return;
    AstNode *name = declaration->as.declaration.names;
    Symbol *symbol = name ? name->symbol : NULL;
    if (!symbol || !symbol->scope) return;
    if (symbol->standard == STANDARD_COMPONENT) return; /* Transparent type components own no new binding. */
    if ((declaration->kind == AST_PARAMETER || declaration->kind == AST_RESULT) &&
        semantic_expression_type(g->context, declaration->as.declaration.type).kind != TYPE_POINTER) return;
    if (symbol->scope->kind == SCOPE_RECORD || symbol->scope->kind == SCOPE_VARIANT) return;
    NodeStack types = {0};
    cgen_push_node(g, &types, declaration->as.declaration.type);
    while (types.count && !g->failed) {
        AstNode *type = types.items[--types.count];
        if (type->kind == AST_POINTER_TYPE) prepare_pointer(g, declaration, type);
        else if (type->kind == AST_ARRAY_TYPE) cgen_push_node(g, &types, type->as.type_form.element);
        else if (type->kind == AST_RECORD_TYPE) {
            for (AstNode *field = type->as.type_form.members; field; field = field->next)
                cgen_push_node(g, &types, field);
        } else if (type->kind == AST_VAR_DECL || type->kind == AST_CONST_DECL)
            cgen_push_node(g, &types, type->as.declaration.type);
        else if (type->kind == AST_VARIANT) {
            for (AstNode *arm = type->as.variant.arms; arm; arm = arm->next)
                for (AstNode *field = arm->as.arm.body; field; field = field->next)
                    cgen_push_node(g, &types, field);
        } else if (type->kind == AST_APPLY)
            cgen_push_node(g, &types, type->type_instance);
    }
    ast_nodes_dispose(&types);
}

void cgen_pointer_collection_dependencies(Generator *g, AstNode *declaration, NodeStack *nodes)
{
    for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next)
        if (binding->declaration == declaration && !value_collection(binding)) {
            cgen_push_node(g, nodes, binding->expression);
            for (AstNode *argument = binding->type->type_arguments; argument; argument = argument->next)
                cgen_push_node(g, nodes, argument->as.declaration.value);
        }
}

void cgen_prepare_pointer_collections(Generator *g)
{
    NodeStack nodes = {0}, visited = {0}, inferred = {0};
    for (size_t i = 0; i < g->definitions.count; i++) cgen_push_node(g, &nodes, g->definitions.items[i]);
    for (ModuleNamespace *module = g->modules; module; module = module->next)
        cgen_push_node(g, &nodes, module->type->as.type_form.members);
    for (Routine *routine = g->routines; routine; routine = routine->next)
        cgen_push_node(g, &nodes, routine->symbol->definition);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        if (node->kind == AST_MODULE_TYPE) continue;
        if (node->kind == AST_PROCEDURE_DECL || node->kind == AST_FUNCTION_DECL || node->kind == AST_TYPE_DECL) {
            bool seen = false;
            for (size_t i = 0; i < visited.count; i++) if (visited.items[i] == node) { seen = true; break; }
            if (seen) continue;
            cgen_push_node(g, &visited, node);
        }
        if (node->kind == AST_TYPE_DECL && node->as.declaration.parameters) continue;
        if ((node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) && !node->as.declaration.type)
            cgen_push_node(g, &inferred, node);
        prepare_collection(g, node);
        cgen_push_children(g, &nodes, node);
    }
    ast_nodes_dispose(&nodes); ast_nodes_dispose(&visited);
    for (size_t i = 0; i < inferred.count; i++) {
        AstNode *declaration = inferred.items[i];
        if (!declaration->as.declaration.names || !declaration->as.declaration.names->symbol) continue;
        ScopeKind scope = declaration->as.declaration.names->symbol->scope->kind;
        if (scope == SCOPE_RECORD || scope == SCOPE_VARIANT) continue;
        ExpressionType type = semantic_expression_type(g->context, declaration->as.declaration.names);
        if (cgen_pointer_context_type(g, type))
            prepare_pointer(g, declaration, type.identity);
    }
    ast_nodes_dispose(&inferred);
    /* Projected namespaces use the same frame role as the source definition. */
    for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next) {
        Symbol *source = cgen_module_original_symbol(binding->declaration->as.declaration.names->symbol);
        for (PointerCollection *original = g->pointer_collections; original; original = original->next)
            if (original != binding && original->declaration->as.declaration.names->symbol == source &&
                original->type->span.start.byte_offset == binding->type->span.start.byte_offset &&
                source_same_file(original->type->span, binding->type->span))
                binding->symbol.projection_origin = &original->symbol;
    }
}

static void freeze_collection(Generator *g, PointerCollection *binding)
{
    if (value_collection(binding) && !binding->expression) return;
    Variable *slot = binding->slot;
    if (slot->module && slot->module->type != g->entry_module &&
        g->current != slot->module->initial.routine) return;
    TypeValue *inputs = cgen_array_type_values(g, binding->type, g->current, false);
    for (TypeValue *input = inputs; input && !g->failed; input = input->next) {
        CallBinding *saved = cgen_call_binding(g, input->proxy);
        if (saved) {
            input->id = saved->value; input->aggregate = saved->array; input->module = saved->module;
            input->shared_binding = saved->shared_binding; input->is_unsigned = saved->is_unsigned;
        } else cgen_freeze_type_value(g, input, false, false);
        cgen_bind_type_input(g, input);
    }
    if (binding->owners) {
        if (!binding->context) fprintf(g->out, "EucSharedBinding *euc_binding_%zu", slot->id);
        else cgen_pointer_binding_context(g, binding);
        fputs(" = euc_collection_context_create(", g->out); cgen_location(g, binding->declaration->span); fputs(");\n", g->out);
        if (!binding->context) {
            ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
            if (cleanup) cleanup->shared_binding = slot->id;
        }
    }
    PointerCollection *saved_binding = g->binding_collection;
    g->binding_collection = binding;
    Variable *target = cgen_collection_storage(g, binding->expression);
    g->binding_collection = saved_binding;
    if (!target || g->failed) return;
    if (slot->module) cgen_module_field(g, slot, "euc_v");
    else fprintf(g->out, "euc_v_%zu", slot->id);
    fputs(" = ", g->out);
    if (binding->owners) {
        fputs("euc_collection_context_save(", g->out); cgen_pointer_binding_context(g, binding); fputs(", ", g->out);
    }
    cgen_collection_address(g, target);
    if (binding->owners) { fputs(", ", g->out); cgen_location(g, binding->declaration->span); fputc(')', g->out); }
    fputs(";\n", g->out);
    if (slot->module) cgen_module_field(g, slot, "euc_i");
    else fprintf(g->out, "euc_i_%zu", slot->id);
    fputs(" = NULL;\n", g->out);
}

void cgen_bind_pointer_value_collection(Generator *g, AstNode *declaration, size_t collection)
{
    for (PointerCollection *binding = g->pointer_collections; binding; binding = binding->next) {
        if (binding->declaration != declaration || !value_collection(binding) || binding->expression) continue;
        Variable *source = NULL;
        if (!collection) {
            AstNode selected = {0}, *value = declaration->as.declaration.value;
            source = cgen_collection_storage(g, cgen_pointer_collection_site(g,
                semantic_expression_type(g->context, value), value, &selected));
            if (!source || g->failed) return;
        }
        if (binding->slot->module) cgen_module_field(g, binding->slot, "euc_v");
        else fprintf(g->out, "euc_v_%zu", binding->slot->id);
        fputs(" = ", g->out);
        if (collection) fprintf(g->out, "euc_pointer_collection_%zu", collection);
        else cgen_collection_address(g, source);
        fputs(";\n", g->out);
        fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_collection_context_acquire(", binding->slot->id);
        cgen_collection_address(g, binding->slot); fputs(");\n", g->out);
        ValueCleanup *cleanup = NULL;
        for (ValueCleanup *entry = g->cleanup->values; entry; entry = entry->next)
            if (entry->kind == CLEANUP_POINTER_CELL && entry->scalar->symbol->declaration == declaration) cleanup = entry;
        if (!cleanup) cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
        if (cleanup) cleanup->shared_binding = binding->slot->id;
    }
}

void cgen_freeze_pointer_collection(Generator *g, AstNode *declaration)
{
    for (PointerCollection *binding = g->pointer_collections; binding && !g->failed; binding = binding->next)
        if (binding->declaration == declaration) freeze_collection(g, binding);
}
