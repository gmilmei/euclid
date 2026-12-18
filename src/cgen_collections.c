#include "cgen_bound_objects.h"
#include "cgen_collections.h"
#include "node_chain.h"
#include "cgen_bounds.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_statements.h"
#include "type_access.h"
#include "ast_pairs.h"
#include "set_values.h"
#include "scalar_standard.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static void collection_module_arguments(Generator *g, ModuleNamespace *module, TypeValue *values);

static bool unknown_input(AstNode *value)
{
    return value && value->kind == AST_ACTUAL && !strcmp(value->as.text.data, "unknown");
}

bool cgen_collection_access_node(Generator *g, AstNode *node)
{
    return node && (node->kind == AST_DEREFERENCE || (node->kind == AST_APPLY &&
        semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_COLLECTION));
}

AstNode *cgen_collection_binding_root(Generator *g, AstNode *source)
{
    AstNode *object = source;
    while (object && (object->kind == AST_SELECT || (object->kind == AST_APPLY &&
        semantic_expression_type(g->context, object->as.apply.callee).kind == TYPE_ARRAY)))
        object = object->kind == AST_SELECT ? object->as.select.base : object->as.apply.callee;
    return cgen_collection_access_node(g, object) ? object : NULL;
}

/* Resolving a receiver can emit declarations. Prepare it before writing
 * the C expression that uses its address. */
Variable *cgen_collection_storage(Generator *g, AstNode *node)
{
    Variable *collection = cgen_selected_variable(g, node);
    if (!collection || collection->type.kind != TYPE_COLLECTION) {
        cgen_error(g, node, "C generation cannot locate this collection instance"); return NULL;
    }
    g->uses_collection_runtime = g->uses_record_runtime = true;
    return collection;
}

void cgen_collection_address(Generator *g, Variable *collection)
{
    if (collection) cgen_variable_address(g, collection);
    else fputs("NULL", g->out);
}

static void collection_identity(Generator *g, Variable *collection)
{
    fputc('(', g->out); cgen_collection_address(g, collection); fputs(")->identity", g->out);
}

size_t cgen_pointer_array_type(Generator *g, Variable *pointer)
{
    AggregateStorage *array = pointer->array;
    return array && array->record_type && cgen_array_element_type(g, &array->layout).kind == TYPE_POINTER ?
        cgen_aggregate_payload_type(array) : 0;
}

/* Native fields use their prepared receiver; described fields already carry
 * the collection identity. Neither emitter resolves a new receiver. */
Variable *cgen_pointer_collection_storage(Generator *g, Variable *pointer, ExpressionType type, AstNode *site)
{
    if (pointer->runtime_value || cgen_pointer_array_type(g, pointer)) return NULL;
    AstNode snapshot = {.kind = AST_NAME, .symbol = pointer->symbol,
        .scope = pointer->symbol ? pointer->symbol->scope : NULL};
    /* Prototype snapshots use their frozen formal type. Their initializer
     * belongs to the producer and may name uncaptured local bindings. */
    if (pointer->argument_snapshot) site = &snapshot;
    else if (pointer->site) site = pointer->site;
    DefinitionContext saved = g->definition;
    if (pointer->receiver) g->definition = (DefinitionContext){pointer->receiver, pointer->receiver};
    AstNode selected = {0};
    Variable *collection = cgen_collection_storage(g, cgen_pointer_collection_site(g, type, site, &selected));
    g->definition = saved;
    return collection;
}

void cgen_pointer_type_identity(Generator *g, Variable *pointer, Variable *collection)
{
    if (pointer->runtime_value)
        fprintf(g->out, "euc_field_%zu.type->collection", pointer->runtime_value);
    else if (cgen_pointer_array_type(g, pointer))
        fprintf(g->out, "euc_type_%zu->collection", cgen_pointer_array_type(g, pointer));
    else collection_identity(g, collection);
}

static Variable *pointer_collection_storage(Generator *g, AstNode *value)
{
    AstNode selected = {0};
    return cgen_collection_storage(g, cgen_pointer_collection_site(g,
        semantic_expression_type(g->context, value), value, &selected));
}

/* Check type identity independently of the pointer value: nil carries no
 * object entry from which a dynamic collection identity could be recovered. */
void cgen_check_pointer_value_types(Generator *g, ExpressionType expected, AstNode *target,
    ExpressionType actual, AstNode *source, ExprFrame *frame, size_t target_identity, size_t source_identity)
{
    if (frame && cgen_pointer_profile(g, frame->parameter->name->symbol->declaration)) return;
    if (g->value_read_handled || !cgen_checks_enabled(g, source) || expected.kind != TYPE_POINTER || actual.kind != TYPE_POINTER ||
        semantic_pointer_type_equality(g->context, expected, actual) == SCALAR_TYPES_EQUAL) return;
    AstNode a = {0}, b = {0};
    AstNode *from = source_identity ? NULL : cgen_pointer_collection_site(g, actual, source, &a);
    AstNode *to = target_identity ? NULL : cgen_pointer_collection_site(g, expected, target, &b);
    Variable *provided = from ? cgen_selected_variable(g, from) : NULL, *required = NULL;
    CallBinding *saved = g->call_bindings;
    DefinitionContext definition = g->definition;
    if (frame) {
        size_t index = 0;
        for (Parameter *p = frame->callee->parameters; p != frame->parameter; p = p->next, index++)
            if (to && to->kind == AST_NAME && to->symbol == p->name->symbol &&
                frame->arguments[index].passing == ARGUMENT_SCALAR_REFERENCE)
                required = frame->arguments[index].reference;
        cgen_bind_call_actuals(g, frame);
        AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
        ModuleInstance *environment = cgen_call_environment(g, frame->callee, callee);
        g->definition = (DefinitionContext){environment, environment};
    }
    if (!required && to) required = cgen_selected_variable(g, to);
    if ((!provided && !source_identity) || (!required && !target_identity)) cgen_error(g, source, "C generation cannot resolve this pointer type's collection instance");
    else {
        if (target_identity || source_identity) {
            fputs("euc_collection_require_type_identity(", g->out);
            if (target_identity) fprintf(g->out, "euc_pointer_type_%zu", target_identity);
            else { fputc('(', g->out); cgen_variable_address(g, required); fputs(")->identity", g->out); }
            fputs(", ", g->out);
            if (source_identity) fprintf(g->out, "euc_pointer_type_%zu", source_identity);
            else { fputc('(', g->out); cgen_variable_address(g, provided); fputs(")->identity", g->out); }
        } else {
            fputs("euc_collection_require_type(", g->out); cgen_variable_address(g, required);
            fputs(", ", g->out); cgen_variable_address(g, provided);
        }
        fputs(", ", g->out); cgen_location(g, source->span); fputs(");\n", g->out);
    }
    g->definition = definition;
    cgen_restore_call_bindings(g, saved);
}

void cgen_check_pointer_types(Generator *g, ExpressionType expected, AstNode *target,
    ExpressionType actual, AstNode *source, ExprFrame *frame)
{
    cgen_check_pointer_value_types(g, expected, target, actual, source, frame, 0, 0);
}

size_t cgen_collection_object_view(Generator *g, AstNode *node)
{
    bool bound_object = g->binding_object == node;
    AstNode *pointer = node->kind == AST_DEREFERENCE ? node->as.dereference.operand : node->as.apply.arguments;
    AstNode selected = {0};
    AstNode *collection = node->kind == AST_DEREFERENCE ?
        cgen_pointer_collection_site(g, semantic_expression_type(g->context, pointer), pointer, &selected) : node->as.apply.callee;
    ScalarResult evaluated = cgen_expression_value(g, pointer);
    Variable *storage = evaluated.pointer_identity ? NULL : cgen_collection_storage(g, collection);
    size_t value = evaluated.value, id = ++g->serial;
    if (g->failed) return 0;
    ModuleBindingOwner *binding_owner = g->binding_owner;
    PointerCollection *pointer_owner = cgen_pointer_collection_owner(g, node);
    if (g->binding_object == node || pointer_owner) {
        if (g->binding_object == node) g->binding_object = NULL;
        if (cgen_tracked_pointer(g, semantic_expression_type(g->context, pointer))) {
            size_t token = ++g->serial;
            fprintf(g->out, "EucPointer euc_t_%zu = euc_t_%zu;\n", token, value);
            ValueCleanup *owned = cgen_owned_temporary(g, value);
            if (pointer_owner) {
                fputs("euc_collection_context_bind_checked(", g->out); cgen_pointer_binding_context(g, pointer_owner); fputs(", ", g->out);
                if (evaluated.pointer_collection) fprintf(g->out, "euc_pointer_collection_%zu", evaluated.pointer_collection);
                else cgen_collection_address(g, storage);
                fprintf(g->out, ", euc_t_%zu, ", token);
                if (owned) fprintf(g->out, "&euc_t_%zu", value); else fputs("NULL", g->out);
                fputs(", ", g->out); cgen_reference_checking(g, node); fputs(", ", g->out); cgen_location(g, node->span); fputs(");\n", g->out);
                if (owned) owned->consumed = true;
            } else if (binding_owner) {
                ModuleBindingOwner *owner = binding_owner;
                fprintf(g->out, "euc_collection_pointer_store_checked((EucRecordValue){.data = &euc_self_%zu->bound_object_%zu, .initialized = true}, euc_t_%zu, ",
                    owner->module->id, owner->id, token);
                if (owned) fprintf(g->out, "&euc_t_%zu", value);
                else fputs("NULL", g->out);
                fputs(", ", g->out); cgen_reference_checking(g, node); fputs(", ", g->out); cgen_location(g, node->span); fputs(");\n", g->out);
                if (owned) owned->consumed = true;
            } else if (owned) { fprintf(g->out, "euc_t_%zu = NULL;\n", value); owned->consumed = true; }
            else {
                fprintf(g->out, "euc_collection_retain_checked(euc_t_%zu, ", token); cgen_reference_checking(g, node); fputs(", ", g->out); cgen_location(g, node->span); fputs(");\n", g->out);
            }
            if (!binding_owner && !pointer_owner) cgen_pointer_cleanup(g, NULL, token, false);
            value = token;
        }
    }
    if (bound_object) cgen_bound_counter_object(g, node, value);
    if (evaluated.pointer_identity)
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_collection_access_identity_checked(euc_pointer_type_%zu",
            id, evaluated.pointer_identity);
    else {
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_collection_access_checked(", id);
        cgen_collection_address(g, storage);
    }
    fprintf(g->out, ", euc_t_%zu, ", value);
    cgen_checking_location(g, node, node->span); fprintf(g->out, ");\n(void)euc_field_%zu;\n", id);
    return id;
}

Variable *cgen_collection_scalar(Generator *g, AstNode *node)
{
    size_t view = cgen_collection_object_view(g, node);
    return !view || g->failed ? NULL : cgen_described_scalar_view(g,
        semantic_expression_type(g->context, node), node, view, false);
}

AggregateStorage *cgen_collection_aggregate(Generator *g, AstNode *node)
{
    size_t view = cgen_collection_object_view(g, node);
    return !view || g->failed ? NULL : cgen_described_aggregate_view(g,
        semantic_expression_type(g->context, node), node, view, false);
}

size_t cgen_collection_index(Generator *g, AstNode *node)
{
    if (node->kind != AST_APPLY || !node->as.apply.arguments ||
        (node->as.apply.arguments->next && !node->allocation_type)) {
        cgen_error_report(g, node, REPORT_POINTER_COLLECTION_TYPES, "collection Index requires exactly one pointer argument"); return 0;
    }
    AstNode *argument = node->as.apply.arguments;
    ScalarResult evaluated = cgen_expression_value(g, argument);
    cgen_check_pointer_value_types(g, (ExpressionType){.kind = TYPE_POINTER, .collection = node->as.apply.callee->standard_argument},
        node->as.apply.callee, semantic_expression_type(g->context, argument), argument, NULL, 0, evaluated.pointer_identity);
    size_t pointer = evaluated.value, id = ++g->serial;
    Variable *storage = cgen_collection_storage(g, node->as.apply.callee->standard_argument);
    if (cgen_checks_enabled(g, node)) {
        fputs("euc_collection_require(", g->out); cgen_collection_address(g, storage);
        fprintf(g->out, ", euc_t_%zu, ", pointer); cgen_location(g, node->span); fputs(");\n", g->out);
    }
    fprintf(g->out, "const uint64_t euc_t_%zu = (uint64_t)(uintptr_t)euc_t_%zu;\n", id, pointer);
    g->last_unsigned = true;
    cgen_release_scalar_profile(g, evaluated.source, argument->span);
    return id;
}

/* A collection retains the zone receiver selected at its declaration. The
 * adapter reuses routine ABI captures; it does not create a second closure. */
void cgen_collection_zone(Generator *g, Variable *collection, AstNode *zone)
{
    if (!zone || (zone->symbol && zone->symbol->standard == STANDARD_SYSTEM_ZONE)) return;
    ModuleInstance *receiver = cgen_module_receiver(g, zone);
    if (!receiver) { cgen_error(g, zone, "collection zone requires an addressable module instance"); return; }
    ModuleNamespace *module = cgen_module_place(g, receiver).module;
    ModuleReferenceContext *context = cgen_prepare_reference_context(g, receiver, zone->span);
    ZoneAdapter *adapter = g->zones;
    while (adapter && (adapter->module != module || adapter->context != context)) adapter = adapter->next;
    if (!adapter) {
        adapter = calloc(1, sizeof(*adapter));
        if (!adapter) { cgen_error(g, zone, "out of memory while preparing zone callbacks"); return; }
        *adapter = (ZoneAdapter){.id = ++g->serial, .module = module, .context = context,
            .site = zone, .next = g->zones};
        g->zones = adapter;
        fprintf(g->globals, "static EucZoneAllocation euc_zone_allocate_%zu(void *, size_t, size_t, const char *, size_t, size_t);\n"
            "static void euc_zone_deallocate_%zu(void *, EucPointer, size_t, const char *, size_t, size_t);\n", adapter->id, adapter->id);
    }
    fputc('(', g->out); cgen_variable_address(g, collection);
    fprintf(g->out, ")->zone = (EucZone){.receiver = "); cgen_module_pointer(g, receiver);
    fprintf(g->out, ", .allocate = euc_zone_allocate_%zu, .deallocate = euc_zone_deallocate_%zu};\n", adapter->id, adapter->id);
}

static AstNodes collection_argument_nodes(Generator *g, AstNode *syntax);

struct CollectionClosureInput {
    Symbol *source, formal;
    AstNode declaration, name, value;
    bool root;
    size_t key;
    CollectionClosureInput *next;
};

struct CollectionCondition {
    AstNode *object, *pre, *range, *input;
    size_t id;
    CollectionCondition *next;
};

static size_t collection_condition_id(Generator *g, AstNode *object, AstNode *pre);
static size_t collection_validator(Generator *g, Variable *collection, AstNode *site);

void cgen_collection_inputs_dispose(Generator *g)
{
    while (g->collection_conditions) {
        CollectionCondition *next = g->collection_conditions->next;
        free(g->collection_conditions); g->collection_conditions = next;
    }
    while (g->collection_closure_inputs) {
        CollectionClosureInput *input = g->collection_closure_inputs;
        g->collection_closure_inputs = input->next;
        ast_release_constant_data(&input->name);
        ast_release_constant_data(&input->value);
        free(input);
    }
}

static CollectionClosureInput *collection_closure_input(Generator *g, Symbol *symbol)
{
    CollectionClosureInput *input = g->collection_closure_inputs;
    while (input && input->source != symbol) input = input->next;
    bool existing = input != NULL;
    if (!input) input = calloc(1, sizeof(*input));
    if (!input) { cgen_error(g, symbol->declaration, "out of memory while preparing collection closure inputs"); return NULL; }
    /* Prepare declaration slots, not live argument views whose shared cell
     * may differ from their descriptor id. */
    Variable *scalar = cgen_variable(g, symbol);
    ModuleInstance *module = scalar && scalar->definition_identity ? NULL : cgen_module_instance(g, symbol);
    AggregateStorage *aggregate = cgen_declared_aggregate(g, symbol);
    if (module) {
        module->shared_binding = true;
        cgen_prepare_native_module(g, cgen_module_place(g, module).module);
    }
    else if (aggregate) {
        /* Routine parameters already have ABI storage. Only declarations
         * need a separately emitted captured payload. */
        if (symbol->declaration->kind != AST_PARAMETER) aggregate->captured = true;
        aggregate->shared_binding = aggregate->id;
        if (!aggregate->record_type) aggregate->record_type = aggregate->id;
    } else if (scalar && cgen_tracked_pointer(g, scalar->type)) scalar->shared = true;
    /* Capture analysis can discover storage after the syntax was cached. */
    if (existing) return input;
    input->source = symbol;
    input->key = ++g->serial;
    input->formal = (Symbol){.kind = SYMBOL_CONSTANT, .name = symbol->name,
        .length = symbol->length, .span = symbol->span, .scope = symbol->scope,
        .declaration = &input->declaration, .definition = &input->declaration};
    input->value = (AstNode){.kind = AST_NAME, .span = symbol->span, .scope = symbol->scope,
        .symbol = symbol, .as.text = {.data = symbol->name, .length = symbol->length}};
    if (scalar && scalar->definition_identity) {
        input->value.expression_type = scalar->type;
        input->value.expression_type_state = 2;
    }
    input->name = input->value;
    input->name.symbol = &input->formal;
    input->declaration = (AstNode){.kind = AST_CONST_DECL, .span = symbol->span, .scope = symbol->scope,
        .as.declaration = {.names = &input->name, .type = &input->value, .value = &input->value}};
    input->next = g->collection_closure_inputs;
    g->collection_closure_inputs = input;
    return input;
}

/* The synthetic formal identifies metadata; the proxy supplies the original
 * stored binding to the normal call ABI, without replaying its initializer. */
static TypeValue *collection_prepare_values(Generator *g, AstNodes *nodes, Routine *owner, bool formals)
{
    TypeValue *values = cgen_prepare_type_values(g, nodes, owner, formals);
    TypeValue *captures = NULL, **tail = &captures, **link = &values;
    while (*link) {
        TypeValue *value = *link;
        CollectionClosureInput *input = g->collection_closure_inputs;
        while (input && value->formal != &input->formal) input = input->next;
        if (!input) { link = &value->next; continue; }
        value->proxy = input->source;
        if (cgen_module_type_value(value->type))
            value->module_slot = cgen_module_instance(g, input->source);
        /* The private slot carries a value, not a declaration of its range. */
        value->type.range = NULL;
        *link = value->next;
        *tail = value; tail = &value->next;
    }
    *tail = values;
    return captures;
}

static void collection_closure_arguments(Generator *g, AstNode *syntax, AstNodes *nodes);

/* The collection's own inputs precede object inputs. Repeated formals from
 * an expanded object body still denote the same immutable binding. */
static void append_collection_arguments(Generator *g, AstNodes *nodes, AstNodes *inner)
{
    for (size_t i = 0; i < inner->count; i++) {
        Symbol *formal = cgen_module_original_symbol(inner->items[i]->as.declaration.names->symbol);
        bool repeated = false;
        for (size_t j = 0; j < nodes->count; j++)
            if (cgen_module_original_symbol(nodes->items[j]->as.declaration.names->symbol) == formal)
                repeated = true;
        if (!repeated) cgen_push_node(g, nodes, inner->items[i]);
    }
}

static AstNodes collection_object_arguments(Generator *g, AstNode *shape, AstNode *object, AstNode *allocated)
{
    AstNodes nodes = cgen_declared_type_argument_nodes(g, shape->type_arguments);
    AstNodes actuals = cgen_declared_type_argument_nodes(g, allocated);
    append_collection_arguments(g, &nodes, &actuals);
    ast_nodes_dispose(&actuals);
    AstNodes inner = collection_argument_nodes(g, object);
    append_collection_arguments(g, &nodes, &inner);
    ast_nodes_dispose(&inner);
    return nodes;
}

/* Planning collects input syntax; declarations freeze the actual values. */
static AstNodes collection_argument_nodes(Generator *g, AstNode *syntax)
{
    AstNode *shape = semantic_component_shape(g->context, syntax);
    if (shape && shape->kind == AST_COLLECTION_TYPE)
        return collection_object_arguments(g, shape, shape->as.type_form.element, NULL);
    AstNodes nodes = shape && shape->kind == AST_MODULE_TYPE ?
        cgen_declared_type_argument_nodes(g, shape->type_arguments) : cgen_type_argument_nodes(g, syntax);
    collection_closure_arguments(g, syntax, &nodes);
    return nodes;
}

static TypeValue *collection_argument_values(Generator *g, AstNode *syntax)
{
    AstNodes nodes = collection_argument_nodes(g, syntax);
    TypeValue *values = collection_prepare_values(g, &nodes, g->current, false);
    ast_nodes_dispose(&nodes);
    return values;
}

TypeValue *cgen_aggregate_profile_values(Generator *g, AstNode *syntax)
{
    return collection_argument_values(g, syntax);
}

/* Prepare local contract captures before storage and ABI emission. A second
 * pass joins transitive captures discovered by routine analysis. */
void cgen_prepare_collection_closures(Generator *g)
{
    /* Local collections need the same planning as captured/reference
     * collections, before their constants or any routine ABI are emitted. */
    AstNodes pending = {0};
    cgen_push_node(g, &pending, g->context->program);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        if ((node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) && node->as.declaration.type) {
            ExpressionType type = semantic_expression_type(g->context, node->as.declaration.type);
            if (type.kind == TYPE_COLLECTION) {
                AstNodes nodes = collection_argument_nodes(g, type.identity);
                ast_nodes_dispose(&nodes);
            }
        }
        if (node->allocation_type) {
            AstNodes nodes = collection_argument_nodes(g, node->allocation_type);
            ast_nodes_dispose(&nodes);
        }
        /* Converter results attach the same closed-input profiles. Decide
         * their retained bindings before nested routine signatures are fixed. */
        if (node->kind == AST_APPLY && node->as.apply.callee->symbol &&
            node->as.apply.callee->symbol->kind == SYMBOL_CONVERTER) {
            AstNode *target = node->as.apply.callee->symbol->declaration->as.converter.target_type;
            ExpressionType type = semantic_expression_type(g->context, target);
            if (type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY) {
                AstNodes nodes = collection_argument_nodes(g, target);
                ast_nodes_dispose(&nodes);
            }
        }
        cgen_push_node(g, &pending, node->next);
        cgen_push_children(g, &pending, node);
    }
    ast_nodes_dispose(&pending);
    /* Formal aggregate profiles use the same closed-input protocol.
     * Resolve retained owners before declarations, calls and bodies emit ABI. */
    for (Routine *routine = g->routines; routine && !g->failed; routine = routine->next)
        for (Parameter *parameter = routine->parameters; parameter; parameter = parameter->next) {
            if (!parameter->array || !parameter->array->record_type ||
                !cgen_aggregate_alias_profile(g, parameter->array)) continue;
            AstNodes nodes = collection_argument_nodes(g, parameter->type_syntax);
            ast_nodes_dispose(&nodes);
        }
    for (Variable *value = g->variables; value && !g->failed; value = value->next) {
        if (value->type.kind != TYPE_COLLECTION) continue;
        AstNodes nodes = collection_argument_nodes(g, value->type.identity);
        ast_nodes_dispose(&nodes);
    }
}

void cgen_prepare_collection_definitions(Generator *g)
{
    for (Variable *value = g->variables; value; value = value->next) {
        if (!value->module || value->reference || value->type.kind != TYPE_COLLECTION) continue;
        AstNodes arguments = collection_argument_nodes(g, value->type.identity);
        AstNode *object = semantic_component_shape(g->context, value->type.identity->as.type_form.element);
        if (arguments.count || (object && object->kind == AST_MODULE_TYPE)) value->module->memory = true;
        ast_nodes_dispose(&arguments);
    }
}

/* Keep substituted domains separately from the formal declaration identity. */
typedef struct CollectionInput {
    Symbol *formal, *binding;
    AstNode *argument, *domain;
    TypeValue *value;
    size_t index, group;
    bool open, projection, captured;
} CollectionInput;

typedef struct CollectionRecipe {
    AstNode *syntax;
    size_t *children, count, slot, group;
    bool root, materializable, call, lazy, action, observed_dependent;
} CollectionRecipe;

typedef struct CollectionInputs {
    CollectionInput *items;
    size_t count, slots, tail;
    CollectionRecipe *recipes;
    size_t recipe_count, recipe_capacity;
} CollectionInputs;

static void collection_inputs_dispose(CollectionInputs *map)
{
    for (size_t i = 0; i < map->recipe_count; i++) free(map->recipes[i].children);
    free(map->recipes); free(map->items);
    *map = (CollectionInputs){0};
}

static int compare_collection_inputs(const void *left, const void *right)
{
    const CollectionInput *a = left, *b = right;
    uintptr_t x = (uintptr_t)a->formal, y = (uintptr_t)b->formal;
    return x != y ? (x > y ? 1 : -1) : (a->index > b->index) - (a->index < b->index);
}

/* Sort formal lookup independently of evaluation order. Profiles can replace
 * the initial declaration positions with structural storage slots. */
static CollectionInputs collection_inputs(Generator *g, AstNodes *nodes, TypeValue *values)
{
    CollectionInputs map = {.count = nodes ? nodes->count : 0};
    if (!nodes) for (TypeValue *v = values; v; v = v->next) map.count++;
    map.slots = map.count;
    if (!map.count) return map;
    map.items = calloc(map.count, sizeof(*map.items));
    if (!map.items) {
        cgen_error(g, g->context->program, "out of memory while preparing collection inputs");
        map.count = 0; return map;
    }
    for (size_t i = 0; i < map.count; i++) {
        AstNode *node = nodes ? nodes->items[i] : NULL;
        Symbol *formal = node ? node->as.declaration.names->symbol : values->formal;
        CollectionClosureInput *closure = g->collection_closure_inputs;
        while (closure && &closure->formal != formal) closure = closure->next;
        /* A closed scalar actual also witnesses the binding that another
         * family may retain as a private domain capture. */
        AstNode *argument = node ? node->as.declaration.value : values->argument;
        Symbol *source = argument && argument->kind == AST_NAME ? cgen_storage_symbol(argument->symbol) : NULL;
        if (!closure && source && source->scope && !semantic_symbol_is_variable(source) &&
            (source->scope->kind == SCOPE_BLOCK || source->scope->kind == SCOPE_ROUTINE) &&
            !source->type_formal && source->declaration && !source->declaration->argument_scope &&
            constant_classify(argument, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
            ExpressionType type = cgen_prototype_value_type(g, argument);
            if (type.kind >= TYPE_INTEGER && type.kind <= TYPE_ENUM) {
                closure = collection_closure_input(g, source);
                if (closure) closure->root = true;
            }
        }
        map.items[i] = (CollectionInput){.formal = cgen_module_original_symbol(formal),
            .binding = closure && closure->root ? closure->source : NULL,
            .captured = closure != NULL,
            .argument = node ? node->as.declaration.value : values->argument,
            .domain = node ? node->as.declaration.type : formal->declaration->as.declaration.type,
            .value = nodes ? NULL : values, .index = i};
        if (!nodes) values = values->next;
    }
    qsort(map.items, map.count, sizeof(*map.items), compare_collection_inputs);
    return map;
}

static CollectionInput *collection_input(CollectionInputs *map, Symbol *formal)
{
    formal = cgen_module_original_symbol(formal);
    uintptr_t key = (uintptr_t)formal;
    size_t first = 0, end = map->count;
    while (first < end) {
        size_t middle = first + (end - first) / 2;
        if ((uintptr_t)map->items[middle].formal < key) first = middle + 1;
        else end = middle;
    }
    return first < map->count && map->items[first].formal == formal ? &map->items[first] : NULL;
}

static CollectionInput *collection_node_input(Generator *g, CollectionInputs *map, AstNode *node)
{
    if (!map || !node || !node->symbol) return NULL;
    CollectionInput *input = collection_input(map, node->symbol);
    if (!input && node->symbol->type_formal) input = collection_input(map, node->symbol->type_formal);
    /* Definition constants belong to the receiver's completed type, not to
     * the value expression used to select them. Match its prepared namespace
     * before looking up the saved constant, without evaluating that receiver. */
    if (!input && node->kind == AST_SELECT && node->symbol->kind == SYMBOL_CONSTANT) {
        ModuleNamespace *module = cgen_module_receiver_namespace(g, node->as.select.base);
        Symbol *symbol = module ? (Symbol *)scope_find_local(module->type->scope,
            node->symbol->name, node->symbol->length) : NULL;
        CollectionInput *projected = NULL;
        bool ambiguous = false;
        for (CollectionClosureInput *closure = g->collection_closure_inputs; symbol && closure; closure = closure->next) {
            CollectionInput *candidate = collection_input(map, &closure->formal);
            if (!candidate) continue;
            if (closure->source == symbol) { input = candidate; break; }
            if (cgen_module_original_symbol(closure->source) == cgen_module_original_symbol(symbol)) {
                ambiguous |= projected && projected != candidate;
                projected = candidate;
            }
        }
        /* Independently prepared views keep the same declaration origin.
         * Multiple applications must still supply an unambiguous binding. */
        if (!input && !ambiguous) input = projected;
    }
    if (!input && node->kind == AST_NAME) {
        Symbol *binding = cgen_storage_symbol(node->symbol);
        for (size_t i = 0; binding && i < map->count; i++) {
            CollectionInput *candidate = &map->items[i];
            if (candidate->binding == binding || (!candidate->open && candidate->argument &&
                candidate->argument->kind == AST_NAME &&
                cgen_storage_symbol(candidate->argument->symbol) == binding)) return candidate;
        }
    }
    return input;
}

static Symbol *recipe_fixed_root(Generator *g, AstNode *node);

/* Child prototypes forward completed inputs through copied aliases.
 * Resolve only compiler-created prototype proxies absent from this profile. */
static AstNode *collection_recipe_actual(Generator *g, CollectionInputs *map, AstNode *node)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node) && node->kind == AST_NAME) {
        if (collection_node_input(g, map, node) || recipe_fixed_root(g, node)) break;
        ExpressionType type = semantic_expression_type(g->context, node);
        if (type.denotes_type) break;
        AstNode *actual = record_model_actual(node->symbol);
        if (!actual || actual == node) break;
        node = actual;
    }
    return node;
}

static CollectionInput *collection_slot(CollectionInputs *map, size_t slot)
{
    for (size_t i = 0; i < map->count; i++) if (map->items[i].index == slot) return &map->items[i];
    return NULL;
}

static CollectionRecipe *collection_slot_recipe(CollectionInputs *map, size_t slot)
{
    for (size_t i = 0; i < map->recipe_count; i++) if (map->recipes[i].slot == slot) return &map->recipes[i];
    return NULL;
}

/* Only unknown roots make a recipe open. An inferred parameter, including
 * expressions depending on it, is already fixed in the saved definition. */
/* Read-only profile queries need one condition per shared syntax node. */
static bool recipe_visit(Generator *g, AstNodes *visited, AstNode *node)
{
    for (size_t i = 0; i < visited->count; i++) if (visited->items[i] == node) return false;
    cgen_push_node(g, visited, node);
    return !g->failed;
}

static bool collection_recipe_open(Generator *g, CollectionInputs *map, AstNode *recipe)
{
    AstNodes pending = {0}, visited = {0};
    cgen_push_node(g, &pending, recipe);
    bool open = false;
    while (pending.count && !open && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        /* A projected definition constant can be an input's own argument.
         * Follow its initializer here before matching that saved input: its
         * dependencies may still be open. Recipe emission keeps the binding. */
        NodeChain constants = {0};
        while (node_chain_visit(&constants, node) && node->kind == AST_NAME) {
            Symbol *origin = cgen_storage_symbol(node->symbol);
            Symbol *original = cgen_module_original_symbol(origin);
            /* Executable copies can live in the entry action while their
             * definition still depends on an unknown allocation argument.
             * Inspect the original scope and the copied initializer. */
            if (recipe_fixed_root(g, node) && original == origin) break;
            AstNode *declaration = original && original->scope &&
                original->scope->kind == SCOPE_MODULE ? origin->declaration : NULL;
            if (!declaration || declaration->kind != AST_CONST_DECL) break;
            node = declaration->as.declaration.value;
        }
        node = collection_recipe_actual(g, map, node);
        if (!node || !recipe_visit(g, &visited, node)) continue;
        CollectionInput *input = collection_node_input(g, map, node);
        if (input) { open = input->open; continue; }
        if (unknown_input(node)) { open = true; continue; }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++)
            for (AstNode *child = children[i]; child; child = child->next)
                cgen_push_node(g, &pending, child);
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return open;
}

static bool collection_expression_inputs(Generator *g, CollectionInputs *inputs, AstNode *expression);
static bool collection_total_recipe(Generator *g, CollectionInputs *inputs, AstNode *expression);
static bool collection_total_receiver(Generator *g, CollectionInputs *inputs, AstNode *expression);
static bool collection_observed_receiver(Generator *g, CollectionInputs *inputs, AstNode *expression);
static bool collection_frozen_projection(Generator *g, AstNode *node);
static bool collection_structured_projection(Generator *g, AstNode *node);
static bool recipe_profile_call(Generator *g, CollectionInputs *inputs, AstNode *node);

static bool recipe_lazy_operation(AstNode *node)
{
    return node->kind == AST_BINARY && (node->as.binary.op == AST_AND ||
        node->as.binary.op == AST_OR || node->as.binary.op == AST_IMPLIES);
}

static bool collection_manifest_domain(Generator *g, AstNode *syntax, Scope *scope);
static bool collection_recipe_conditions(Generator *g, AstNode *syntax);
static bool collection_fixed_pointer_domain(Generator *g, ExpressionType type);

static bool collection_pointer_value(ExpressionType type)
{
    return !type.denotes_type && type.kind == TYPE_POINTER && semantic_pointer_collection(type);
}

/* These recipe values use ordinary native copies and have no binding owner. */
static bool collection_native_value(ExpressionType type)
{
    return !type.denotes_type &&
        ((type.kind >= TYPE_INTEGER && type.kind <= TYPE_ENUM) || type.kind == TYPE_SET);
}

static bool recipe_set_constructor(Generator *g, AstNode *node)
{
    return constant_set_constructor(node) &&
        node->as.apply.callee->kind == AST_NAME &&
        collection_manifest_domain(g, node->as.apply.callee, node->scope);
}

/* A constrained scalar application is an observable definition action.
 * The operator can still be matched; its completed value must be retained. */
static AstNode *recipe_scalar_domain(AstNode *node)
{
    AstNode *callee = node && node->kind == AST_APPLY ? scalar_standard_callee(node) : NULL;
    return callee ? callee->symbol->standard_receiver : NULL;
}

static bool recipe_scalar_definition(AstNode *node)
{
    AstNode *domain = recipe_scalar_domain(node);
    return domain && domain->kind == AST_APPLY && domain->type_preconditions;
}

static bool recipe_scalar_standard(Generator *g, AstNode *node)
{
    if (node->kind != AST_APPLY) return false;
    AstNode *callee = scalar_standard_callee(node);
    if (!callee) return false;
    AstNode *base = callee->symbol->standard_receiver;
    if (!base) return callee->kind == AST_NAME;
    AstNode *domain = semantic_expression_type(g->context, base).denotes_type ?
        base : semantic_value_type_syntax(base);
    return domain != NULL;
}

static bool recipe_scalar_equal(Generator *g, AstNode *left, AstNode *right)
{
    if (!recipe_scalar_standard(g, left) || !recipe_scalar_standard(g, right)) return false;
    AstNode *a = scalar_standard_callee(left), *b = scalar_standard_callee(right);
    if (a->symbol->standard != b->symbol->standard) return false;
    if (!a->symbol->standard_receiver || !b->symbol->standard_receiver)
        return !a->symbol->standard_receiver && !b->symbol->standard_receiver;
    AstNode *ar = a->symbol->standard_receiver, *br = b->symbol->standard_receiver;
    Symbol *ai = semantic_type_identity(ar, a->scope), *bi = semantic_type_identity(br, b->scope);
    if (cgen_module_original_symbol(ai) != cgen_module_original_symbol(bi)) return false;
    ConstantValue al, au, bl, bu;
    if (scalar_standard_bounds(a, &al, &au, &g->context->diagnostics) &&
        scalar_standard_bounds(b, &bl, &bu, &g->context->diagnostics))
        return constant_equal(al, bl) && constant_equal(au, bu);
    ExpressionType at = semantic_expression_type(g->context, ar), bt = semantic_expression_type(g->context, br);
    if (recipe_scalar_definition(left) && recipe_scalar_definition(right)) {
        AstNode *an = ar->as.apply.callee, *bn = br->as.apply.callee;
        return an->symbol && cgen_module_original_symbol(an->symbol) == cgen_module_original_symbol(bn->symbol);
    }
    return at.range && at.range == bt.range;
}

static bool recipe_operation(Generator *g, AstNode *node)
{
    if (node->kind == AST_APPLY)
        return recipe_scalar_standard(g, node) || recipe_set_constructor(g, node) ||
            semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY;
    if (node->kind == AST_SELECT) {
        ExpressionType base = cgen_prototype_value_type(g, node->as.select.base);
        AstNode *declaration = node->symbol ? node->symbol->declaration : NULL;
        bool module_field = !base.denotes_type && cgen_module_type_value(base) && declaration &&
            (declaration->kind == AST_VAR_DECL || declaration->kind == AST_CONST_DECL) &&
            collection_frozen_projection(g, node);
        StandardKind standard = node->symbol ? node->symbol->standard : STANDARD_NONE;
        return base.kind == TYPE_RECORD || module_field || standard == STANDARD_STRING_LENGTH || standard == STANDARD_TYPE_SIZE ||
            standard == STANDARD_TYPE_ALIGNMENT || (standard == STANDARD_COMPONENT &&
            ((base.kind >= TYPE_INTEGER && base.kind <= TYPE_ENUM) ||
             base.kind == TYPE_ARRAY || base.kind == TYPE_SET));
    }
    return node->kind == AST_RANGE || node->kind == AST_UNARY || (node->kind == AST_BINARY &&
        node->as.binary.op != AST_AND && node->as.binary.op != AST_OR &&
        node->as.binary.op != AST_IMPLIES);
}

/* Only the fixed entry and its once-run initial action have one storage
 * identity across allocations. Repeated local declarations do not. */
static bool collection_fixed_location(Generator *g, Symbol *symbol, ModuleNamespace *module, Routine *owner)
{
    if (!symbol) return false;
    if (module && cgen_fixed_entry(g, module)) return true;
    if (!owner || !cgen_fixed_entry(g, owner->module) || owner != owner->module->initial.routine) return false;
    for (Scope *scope = symbol->scope; scope; scope = scope->parent)
        if (scope->owner && (scope->owner->kind == AST_LOOP || scope->owner->kind == AST_FOR)) return false;
    return true;
}

static bool collection_fixed_storage(Generator *g, Variable *storage)
{
    return storage && collection_fixed_location(g, storage->symbol, storage->module, storage->owner);
}

/* Borrow fixed entry constants through the ordinary capture interface. Their
 * value and saved type environment already outlive every allocation call. */
static bool recipe_fixed_capture(Generator *g, Capture *capture)
{
    Variable *storage = cgen_variable(g, capture->symbol);
    if (storage && storage->type.kind == TYPE_COLLECTION)
        return collection_fixed_storage(g, storage);
    if (capture->writable || capture->symbol->kind != SYMBOL_CONSTANT) return false;
    if (storage)
        return collection_fixed_storage(g, storage) &&
            (collection_native_value(storage->type) || collection_pointer_value(storage->type));
    AggregateStorage *aggregate = cgen_aggregate_storage(g, capture->symbol);
    AstNode *declaration = capture->symbol->declaration;
    /* Borrowing a frozen aggregate does not copy its module frames or
     * collection state. Its declaration already established their ownership. */
    return aggregate && declaration && declaration->kind == AST_CONST_DECL &&
        collection_fixed_location(g, aggregate->symbol, aggregate->module, aggregate->owner);
}

/* Ordinary constants at a fixed declaration keep one stored binding. */
static bool recipe_fixed_declaration(Generator *g, Symbol *symbol, ModuleNamespace *module, Routine *owner)
{
    return symbol && symbol->kind == SYMBOL_CONSTANT && symbol->declaration &&
        symbol->declaration->kind == AST_CONST_DECL && !symbol->declaration->argument_scope &&
        collection_fixed_location(g, symbol, module, owner);
}

/* Definition captures use their existing saved environment. Domain and
 * hidden-receiver checks remain separate from their activation lifetime. */
static bool recipe_definition(Generator *g, ModuleNamespace *module)
{
    AstNode *declaration = module ? module->declaration : NULL;
    if (!declaration || declaration->kind != AST_TYPE_DECL ||
        declaration->as.declaration.parameters || !declaration->scope ||
        (module->definition_key && module->definition_key->value) ||
        module->definition_receiver || module->owner_receiver.instance ||
        module->environment_receiver.instance || module->type_captures || module->receivers) return false;
    for (AstNode *argument = module->type->type_arguments; argument; argument = argument->next)
        if (constant_classify(argument->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)
            return false;
    return true;
}

static ModuleNamespace *recipe_module_definition(Generator *g, ModuleInstance *value)
{
    Symbol *symbol = value->symbol;
    AstNode *declaration = symbol ? symbol->declaration : NULL;
    if (value->argument_snapshot || value->profile_slot || value->parent || !declaration || declaration->kind != AST_CONST_DECL ||
        declaration->argument_scope || symbol->scope->kind != SCOPE_MODULE) return NULL;
    ModuleNamespace *module = cgen_module_namespace(g, symbol->scope->owner);
    if (!recipe_definition(g, module)) return NULL;
    for (AstNode *member = module->type->as.type_form.members; member; member = member->next)
        if (member == declaration) return module;
    return NULL;
}

/* Only global definition bindings can also serve as fixed recipe roots. */
static bool recipe_fixed_module_definition(Generator *g, ModuleInstance *value)
{
    ModuleNamespace *module = recipe_module_definition(g, value);
    Scope *scope = module ? module->declaration->scope : NULL;
    return !value->owner && scope && (scope->kind == SCOPE_GLOBAL || scope->kind == SCOPE_UNIT);
}

static bool recipe_fixed_module_value(Generator *g, ModuleInstance *value)
{
    return value && !value->argument_snapshot && !value->profile_slot &&
        (recipe_fixed_declaration(g, value->symbol, value->parent, value->owner) ||
         recipe_fixed_module_definition(g, value));
}

static bool recipe_closure_symbol(Generator *g, Symbol *symbol)
{
    Variable *storage = symbol ? cgen_variable(g, symbol) : NULL;
    if (storage && storage->definition_identity) return true;
    if (!symbol || semantic_symbol_is_variable(symbol) ||
        (symbol->kind != SYMBOL_CONSTANT && symbol->kind != SYMBOL_PARAMETER)) return false;
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
    ExpressionType type = cgen_prototype_value_type(g, &name);
    /* A closed input supplies its completed type and owner. It needs no
     * static proof equating independently evaluated recipe domains. */
    return collection_native_value(type) || type.kind == TYPE_STORAGE_UNIT ||
        type.kind == TYPE_POINTER || cgen_structured_type_value(type);
}

static bool recipe_closure_module(Generator *g, ModuleInstance *value)
{
    return value && !value->parent && recipe_closure_symbol(g, value->symbol);
}

/* Pointer type captures borrow collection identities through the normal ABI.
 * They do not serialize mutable collection contents. Semantic analysis has
 * already rejected recipe functions that import language variables. */
static bool recipe_collection_capture(Generator *g, Capture *capture)
{
    Variable *storage = cgen_variable(g, capture->symbol);
    return !capture->writable && storage && storage->type.kind == TYPE_COLLECTION;
}

static Routine *recipe_function(Generator *g, CollectionInputs *inputs, AstNode *callee);

static bool collection_contract_capture_needed(Generator *g, Symbol *symbol)
{
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
    ExpressionType type = cgen_prototype_value_type(g, &name);
    return type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM ||
        constant_classify(&name, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
}

static void collection_prepare_contract_capture(Generator *g, Symbol *symbol)
{
    if (g->routines_ready || symbol->scope->kind == SCOPE_MODULE || cgen_module_instance(g, symbol) ||
        cgen_declared_aggregate(g, symbol) || cgen_variable(g, symbol)) return;
    AstNode name = {.kind = AST_NAME, .symbol = symbol, .scope = symbol->scope, .span = symbol->span};
    ExpressionType type = cgen_prototype_value_type(g, &name);
    if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD || cgen_tracked_pointer(g, type)) {
        /* Pointer constants also need declaration slots before a retained
         * contract marks them as shared, including constants whose value is nil. */
        Capture capture = {.symbol = symbol};
        cgen_prepare_capture_storage(g, &capture);
    }
}

static void collection_append_closure(Generator *g, AstNodes *nodes, Symbol *symbol, bool root)
{
    if (symbol->scope->kind == SCOPE_BLOCK || symbol->scope->kind == SCOPE_ROUTINE)
        symbol = cgen_storage_symbol(symbol);
    if (!symbol) return;
    CollectionClosureInput *input = collection_closure_input(g, symbol);
    if (input) input->root |= root;
    for (size_t i = 0; input && i < nodes->count; i++)
        if (nodes->items[i] == &input->declaration) return;
    if (input) cgen_push_node(g, nodes, &input->declaration);
}

/* Closed closure inputs join the collection's existing stored-input protocol.
 * Include transitive captures already discovered by routine analysis. */
static void collection_closure_arguments(Generator *g, AstNode *syntax, AstNodes *nodes)
{
    AstNodes pending = {0}, contracts = {0}, seen = {0}, seen_contracts = {0};
    cgen_push_node(g, &pending, syntax);
    AstNode *shape = semantic_component_shape(g->context, syntax);
    if (shape && shape != syntax) cgen_push_node(g, &pending, shape);
    for (size_t i = 0; i < nodes->count; i++) {
        CollectionClosureInput *closure = g->collection_closure_inputs;
        while (closure && &closure->declaration != nodes->items[i]) closure = closure->next;
        if (!closure) {
            /* A New actual is evaluated by the caller. Only its completed
             * public argument belongs to the object, not its source operands. */
            if (!nodes->items[i]->allocation_argument)
                cgen_push_node(g, &pending, nodes->items[i]->as.declaration.value);
            cgen_push_node(g, &pending, nodes->items[i]->as.declaration.type);
            if (g->checks)
                cgen_push_node(g, &contracts, nodes->items[i]->as.declaration.type);
        }
    }
    while ((pending.count || contracts.count) && !g->failed) {
        bool contract = contracts.count != 0;
        AstNodes *work = contract ? &contracts : &pending;
        AstNodes *visited_nodes = contract ? &seen_contracts : &seen;
        AstNode *node = work->items[--work->count];
        bool visited = false;
        for (size_t i = 0; i < visited_nodes->count; i++) visited |= visited_nodes->items[i] == node;
        if (visited) continue;
        cgen_push_node(g, visited_nodes, node);
        /* Scalar operations inside an initializer also depend on the
         * declaring activation of an opaque receiver type. Carry its keys
         * through the same saved-input protocol as other type arguments. */
        AstNode *standard = scalar_standard_callee(node);
        if (standard && standard->symbol->standard_receiver) {
            AstNodes context = {0};
            if (!cgen_scalar_context_arguments(g, standard->symbol->standard_receiver, &context)) g->failed = true;
            for (size_t i = 0; i < context.count; i++) {
                AstNode *argument = context.items[i];
                for (DefinitionKey *key = g->definition_keys; key; key = key->next)
                    if (argument == &key->scalar_argument) {
                        collection_append_closure(g, nodes, key->value->symbol, true);
                    }
            }
            ast_nodes_dispose(&context);
        }
        for (AstNode *pre = node->type_preconditions; pre; pre = pre->next)
            if (g->checks && semantic_checking_enabled(pre->scope))
                cgen_push_node(g, &contracts, pre->as.assertion.condition);
        /* A selected constant of an already bound module definition is a
         * closed input even when its selecting expression is not evaluated. */
        if (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_CONSTANT) {
            ModuleNamespace *module = cgen_module_receiver_namespace(g, node->as.select.base);
            Symbol *member = module ? (Symbol *)scope_find_local(module->type->scope,
                node->symbol->name, node->symbol->length) : NULL;
            bool closed = module != NULL;
            for (AstNode *argument = module ? module->type->type_arguments : NULL; argument; argument = argument->next) {
                AstNode *marker = semantic_actual_marker(argument->as.declaration.value);
                if (marker && marker->kind == AST_ACTUAL) closed = false;
            }
            ModuleInstance *value = member && cgen_module_original_symbol(member) == cgen_module_original_symbol(node->symbol) ?
                cgen_module_instance(g, member) : NULL;
            if (closed && recipe_closure_module(g, value) && !recipe_fixed_module_value(g, value) &&
                !recipe_module_definition(g, value))
                collection_append_closure(g, nodes, value->symbol, true);
        }
        bool form = node->kind >= AST_ARRAY_TYPE && node->kind <= AST_MODULE_TYPE;
        bool named_type = node->symbol && node->symbol->kind == SYMBOL_TYPE;
        if (form || named_type || node->type_instance) {
            AstNode *shape = form ? node : semantic_component_shape(g->context, node);
            if (shape && shape != node) cgen_push_node(g, work, shape);
            for (AstNode *argument = shape ? shape->type_arguments : NULL; argument; argument = argument->next)
                if (!argument->allocation_argument) cgen_push_node(g, work, argument->as.declaration.value);
        }
        if (node->kind == AST_MODULE_TYPE || node->kind == AST_FUNCTION_DECL ||
            node->kind == AST_PROCEDURE_DECL || node->kind == AST_CONVERTER_DECL) continue;
        Symbol *symbol = node->kind == AST_NAME ? cgen_storage_symbol(node->symbol) : NULL;
        /* An explicit argument already carries this value through the public
         * input ABI; only otherwise closed roots need a private capture. */
        bool public_input = false;
        for (size_t i = 0; symbol && i < nodes->count; i++) {
            AstNode *value = nodes->items[i]->as.declaration.value;
            if (value && value->kind == AST_NAME &&
                cgen_storage_symbol(value->symbol) == symbol) {
                CollectionClosureInput *closure = g->collection_closure_inputs;
                while (closure && &closure->declaration != nodes->items[i]) closure = closure->next;
                public_input |= closure == NULL;
            }
        }
        if (symbol && symbol->declaration &&
            (symbol->declaration->kind == AST_CONST_DECL ||
             symbol->declaration->kind == AST_PARAMETER) && !symbol->declaration->argument_scope &&
            !public_input &&
            !symbol->type_formal && (symbol->scope->kind == SCOPE_BLOCK || symbol->scope->kind == SCOPE_ROUTINE ||
                (contract && symbol->scope->kind == SCOPE_MODULE)) &&
            (!contract || collection_contract_capture_needed(g, symbol)) &&
            (contract || !collection_fixed_location(g, symbol, NULL, cgen_storage_owner(g, symbol))) &&
            recipe_closure_symbol(g, symbol)) {
            if (contract) collection_prepare_contract_capture(g, symbol);
            collection_append_closure(g, nodes, symbol, true);
        }
        if (node->kind == AST_NAME && node->symbol && node->symbol->kind == SYMBOL_FUNCTION) {
            Routine *routine = recipe_function(g, NULL, node);
            for (ModuleCapture *c = routine ? routine->module_captures : NULL; c; c = c->next) {
                if ((!contract && (recipe_fixed_module_value(g, c->instance) || recipe_module_definition(g, c->instance))) ||
                    !recipe_closure_module(g, c->instance)) continue;
                collection_append_closure(g, nodes, c->instance->symbol, contract);
            }
            for (Capture *c = routine ? routine->captures : NULL; c; c = c->next) {
                if (c->writable || (contract && !collection_contract_capture_needed(g, c->symbol)) ||
                    (!contract && recipe_fixed_capture(g, c)) || recipe_collection_capture(g, c) ||
                    !recipe_closure_symbol(g, c->symbol)) continue;
                if (contract) collection_prepare_contract_capture(g, c->symbol);
                collection_append_closure(g, nodes, c->symbol, contract);
            }
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++) {
            if (form && children[i] == node->as.type_form.name) continue;
            for (AstNode *child = children[i]; child; child = child->next) cgen_push_node(g, work, child);
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&contracts);
    ast_nodes_dispose(&seen); ast_nodes_dispose(&seen_contracts);
}

/* Resolve projected names to their frozen storage, never their initializer.
 * Two constants initialized from one variable can hold different snapshots. */
static Symbol *recipe_fixed_root(Generator *g, AstNode *node)
{
    if (!node || node->kind != AST_NAME || !node->symbol || node->symbol->kind != SYMBOL_CONSTANT) return NULL;
    Variable *scalar = cgen_variable(g, node->symbol);
    if (scalar && !scalar->argument_snapshot && collection_native_value(scalar->type) &&
        recipe_fixed_declaration(g, scalar->symbol, scalar->module, scalar->owner)) return scalar->symbol;
    AggregateStorage *aggregate = cgen_aggregate_storage(g, node->symbol);
    if (aggregate && !aggregate->argument_snapshot &&
        recipe_fixed_declaration(g, aggregate->symbol, aggregate->module, aggregate->owner)) return aggregate->symbol;
    ModuleInstance *module = cgen_module_instance(g, node->symbol);
    return recipe_fixed_module_value(g, module) ? module->symbol : NULL;
}

static bool recipe_fixed_value_equal(Generator *g, AstNode *a, AstNode *b)
{
    Symbol *root = recipe_fixed_root(g, a);
    return root && root == recipe_fixed_root(g, b);
}

/* Resolve a receiver's routine symbolically. Calling the general receiver
 * resolver here could evaluate a selected expression during profile planning. */
static Routine *recipe_function(Generator *g, CollectionInputs *inputs, AstNode *callee)
{
    if (callee->kind == AST_SELECT) {
        AstNode *base = callee->as.select.base;
        if (!callee->symbol) return NULL;
        /* A computed receiver is available through its observed result,
         * not through the proof that a frozen projection is total. */
        bool observed = collection_observed_receiver(g, inputs, base);
        if (!observed && !collection_total_receiver(g, inputs, base)) return NULL;
        ModuleNamespace *module = cgen_module_receiver_namespace(g, base);
        /* Deferred prototype inputs have no value instance during planning.
         * Their declared module type still fixes the native call ABI. */
        if (!module && (inputs || observed)) {
            ExpressionType type = cgen_prototype_value_type(g, base);
            if (cgen_module_type_value(type)) module = cgen_module_namespace(g, type.identity);
        }
        if (!module) return NULL;
        Symbol *symbol = (Symbol *)scope_find_local(module->type->scope, callee->symbol->name, callee->symbol->length);
        if (!symbol || cgen_module_original_symbol(symbol) != cgen_module_original_symbol(callee->symbol)) return NULL;
        Routine *routine = cgen_routine(g, symbol);
        return routine && routine->module == module ? routine : NULL;
    }
    if (callee->kind != AST_NAME) return NULL;
    Routine *routine = cgen_routine(g, callee->symbol);
    if (!routine || routine->receivers || routine->needs_receiver || routine->invariant_module) return NULL;
    /* Definition constants can be borrowed through the ordinary capture ABI
     * and retained with the observed result, without becoming fixed roots. */
    for (ModuleCapture *capture = routine->module_captures; capture; capture = capture->next)
        if (!recipe_fixed_module_value(g, capture->instance) &&
            !recipe_module_definition(g, capture->instance) &&
            !recipe_closure_module(g, capture->instance)) return NULL;
    for (Capture *capture = routine->captures; capture; capture = capture->next)
        if (!recipe_fixed_capture(g, capture) && !recipe_collection_capture(g, capture) &&
            (capture->writable || !recipe_closure_symbol(g, capture->symbol))) return NULL;
    return routine;
}

static bool recipe_profile_call(Generator *g, CollectionInputs *inputs, AstNode *node)
{
    AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
    Routine *routine = recipe_function(g, inputs, callee);
    return routine && (node->kind == AST_APPLY ||
        ((node->kind == AST_NAME || node->kind == AST_SELECT) && !routine->parameters));
}

static bool recipe_function_call(Generator *g, AstNode *node)
{
    return recipe_profile_call(g, NULL, node);
}

/* Plain aggregate intermediates have no separate language ownership rule.
 * Retain their immutable values through the existing shared binding runtime. */
static bool collection_plain_value(Generator *g, AstNode *node)
{
    ExpressionType type = semantic_expression_type(g->context, node);
    return (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) &&
        !cgen_contains_owned_values(g, node, OWNED_VALUES) &&
        !cgen_contains_owned_values(g, node, OWNED_CONTEXTS) &&
        !cgen_contains_owned_values(g, node, OWNED_MODULE_VALUES) &&
        !cgen_contains_owned_values(g, node, OWNED_FINAL_ACTIONS) &&
        !cgen_contains_owned_values(g, node, OWNED_COLLECTION_STATE);
}

static bool collection_plain_projection(Generator *g, AstNode *node)
{
    return (recipe_function_call(g, node) || node->kind == AST_SELECT ||
        (node->kind == AST_APPLY &&
         semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY)) &&
        collection_plain_value(g, node);
}

/* Module components, like aggregate fields, belong to their frozen input.
 * Routine selections and type namespaces are not containing value paths. */
AstNode *cgen_collection_projection_root(Generator *g, AstNode *node)
{
    while (node) {
        node = cgen_aggregate_projection_root(g, node);
        if (!node || node->kind != AST_SELECT) break;
        ExpressionType base = cgen_prototype_value_type(g, node->as.select.base);
        AstNode *declaration = node->symbol ? node->symbol->declaration : NULL;
        if (base.denotes_type || !cgen_module_type_value(base) || !declaration ||
            (declaration->kind != AST_VAR_DECL && declaration->kind != AST_CONST_DECL)) break;
        node = node->as.select.base;
    }
    return node;
}

static bool collection_frozen_projection(Generator *g, AstNode *node)
{
    AstNode *root = cgen_collection_projection_root(g, node);
    Symbol *symbol = root && root->kind == AST_NAME ? root->symbol : NULL;
    return (root && recipe_function_call(g, root)) ||
        (symbol && ((symbol->kind == SYMBOL_PARAMETER && symbol->scope->kind == SCOPE_PROTOTYPE) ||
            symbol->type_formal || (symbol->declaration && symbol->declaration->argument_scope) ||
            recipe_fixed_root(g, root) || recipe_closure_symbol(g, symbol)));
}

static bool collection_pointer_projection(Generator *g, AstNode *node)
{
    return collection_pointer_value(semantic_expression_type(g->context, node)) &&
        (node->kind == AST_SELECT || node->kind == AST_APPLY) && collection_frozen_projection(g, node);
}

/* Frozen components share their containing binding; observed function
 * results transfer their temporary owner into a retained binding. */
static bool collection_structured_projection(Generator *g, AstNode *node)
{
    if (collection_plain_projection(g, node)) return true;
    ExpressionType type = cgen_prototype_value_type(g, node);
    if (cgen_module_type_value(type)) {
        bool projection = node->kind == AST_SELECT || (node->kind == AST_APPLY &&
            semantic_expression_type(g->context, node->as.apply.callee).kind == TYPE_ARRAY);
        return ((projection && collection_frozen_projection(g, node)) || recipe_function_call(g, node)) &&
            !cgen_contains_owned_values(g, node, OWNED_FINAL_ACTIONS) &&
            !cgen_contains_owned_values(g, node, OWNED_COLLECTION_STATE);
    }
    if ((type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) ||
        (!cgen_contains_owned_values(g, node, OWNED_VALUES) &&
         !cgen_contains_owned_values(g, node, OWNED_MODULE_VALUES)) ||
        (node->kind != AST_SELECT && node->kind != AST_APPLY && !recipe_function_call(g, node)) ||
        cgen_contains_owned_values(g, node, OWNED_FINAL_ACTIONS) ||
        cgen_contains_owned_values(g, node, OWNED_COLLECTION_STATE)) return false;
    return collection_frozen_projection(g, node);
}

/* Folded scalar components do not evaluate their receiver. A field chain
 * rooted in a frozen input can still supply a public structured argument,
 * without executing an index expression or a hidden function call. */
static bool collection_frozen_field_projection(Generator *g, CollectionInputs *map, AstNode *node)
{
    if (node->kind != AST_SELECT || !collection_structured_projection(g, node)) return false;
    while (node->kind == AST_SELECT) node = node->as.select.base;
    return collection_node_input(g, map, node) != NULL;
}

/* Expansion copies retain the lexical application path. Equal expression
 * spans inside a prototype do not identify separate applications of it. */
static bool collection_scope_equal(const Scope *a, const Scope *b)
{
    for (; a != b; a = a->parent, b = b->parent) {
        if (!a || !b || a->kind != b->kind || !source_same_file(a->span, b->span) ||
            a->span.start.byte_offset != b->span.start.byte_offset ||
            a->span.end.byte_offset != b->span.end.byte_offset) return false;
    }
    return true;
}

static bool recipe_syntax_equal(Generator *g, AstNode *a, AstNode *b)
{
    if (recipe_fixed_value_equal(g, a, b)) return true;
    if (constant_classify(a, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
        constant_classify(b, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST)
        return constant_equal(constant_evaluate(a, &g->context->diagnostics), constant_evaluate(b, &g->context->diagnostics));
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case AST_NAME: case AST_SYMBOL:
        if (a->symbol && a->symbol->kind == SYMBOL_FUNCTION) return a->symbol == b->symbol;
        return cgen_module_original_symbol(a->symbol) == cgen_module_original_symbol(b->symbol);
    case AST_UNARY: return a->as.unary.op == b->as.unary.op;
    case AST_BINARY: return a->as.binary.op == b->as.binary.op;
    case AST_SELECT: return !strcmp(a->as.select.field, b->as.select.field);
    case AST_APPLY:
        return recipe_scalar_standard(g, a) || recipe_scalar_standard(g, b) ? recipe_scalar_equal(g, a, b) : true;
    default: return a == b;
    }
}

/* Number evaluated recipe subterms, rather than prototype declarations.
 * Transparent aliases can name the same subterm at different expansion levels.
 * Calls and conditional expressions retain their existing evaluation boundary. */
typedef enum RecipeStage { RECIPE_START, RECIPE_FORWARD, RECIPE_DOMAIN,
    RECIPE_DOMAIN_RESULT, RECIPE_CHILDREN, RECIPE_CHILD_RESULT, RECIPE_FINISH,
    RECIPE_COMPLETE } RecipeStage;

typedef struct RecipeFrame {
    struct RecipeFrame *next, *parent, *child;
    AstNode *node, *domain, *cursor, *children[AST_MAX_CHILDREN];
    CollectionInput *input;
    CollectionRecipe recipe;
    ExpressionType type;
    size_t owner, result, children_count, children_index, children_capacity;
    RecipeStage stage;
    bool stored, eager, observe_calls, callee_name;
    bool native, folded, observe_children, constructor, standard;
} RecipeFrame;

/* Context flags identify evaluation boundaries as well as syntax. Memoizing
 * a completed frame never merges distinct call sites or input groups. */
static RecipeFrame *recipe_frame(Generator *g, CollectionInputs *map, RecipeFrame **entries,
    AstNode *node, bool stored, bool eager, bool observe_calls, bool callee_name, size_t owner)
{
    node = collection_recipe_actual(g, map, node);
    if (!node || g->failed) return NULL;
    for (RecipeFrame *f = *entries; f; f = f->next)
        if (f->node == node && f->stored == stored && f->eager == eager &&
            f->observe_calls == observe_calls && f->callee_name == callee_name && f->owner == owner) return f;
    RecipeFrame *f = calloc(1, sizeof(*f));
    if (!f) { cgen_error(g, node, "out of memory while preparing a collection recipe path"); return NULL; }
    *f = (RecipeFrame){.next = *entries, .node = node, .owner = owner,
        .stored = stored, .eager = eager, .observe_calls = observe_calls, .callee_name = callee_name,
        .result = SIZE_MAX};
    *entries = f;
    return f;
}

static bool recipe_append(Generator *g, RecipeFrame *f, size_t value)
{
    if (value == SIZE_MAX) {
        if (!g->failed) cgen_error(g, f->node, "collection recipe requires a value expression");
        return false;
    }
    size_t *items = worklist_reserve(f->recipe.children, &f->children_capacity,
        f->recipe.count, 1, sizeof(*items));
    if (!items) { cgen_error(g, f->node, "out of memory while preparing collection recipes"); return false; }
    f->recipe.children = items;
    f->recipe.children[f->recipe.count++] = value;
    return true;
}

static size_t store_collection_recipe(Generator *g, CollectionInputs *map, RecipeFrame *f)
{
    AstNode *node = f->node;
    CollectionInput *input = f->input;
    CollectionRecipe recipe = f->recipe;
    ExpressionType type = f->type;
    f->recipe.children = NULL; /* The store operation consumes this buffer. */
    bool native = f->native, stored = f->stored || input != NULL;
    for (size_t i = 0; i < map->recipe_count && !g->failed; i++) {
        CollectionRecipe *other = &map->recipes[i];
        if (other->root != recipe.root || other->call != recipe.call || other->lazy != recipe.lazy || other->action != recipe.action || other->count != recipe.count ||
            (recipe.root ? other->group != recipe.group : !recipe_syntax_equal(g, other->syntax, node))) continue;
        /* Calls and structured values can own separate constant bindings. */
        bool projection = collection_structured_projection(g, node) || collection_pointer_projection(g, node);
        if (!recipe.root && ((!native && !projection) || !recipe.materializable || !other->materializable) &&
            recipe.group != other->group) continue;
        /* Keep distinct call and conditional-result observation sites separate. */
        if ((recipe.call || recipe.lazy || (recipe.action && recipe_scalar_definition(node))) && (recipe.group != other->group ||
            !source_same_file(node->span, other->syntax->span) ||
            node->span.start.byte_offset != other->syntax->span.start.byte_offset ||
            node->span.end.byte_offset != other->syntax->span.end.byte_offset ||
            !collection_scope_equal(node->scope, other->syntax->scope))) continue;
        bool same = true;
        for (size_t j = 0; j < recipe.count; j++) same &= recipe.children[j] == other->children[j];
        if (!same) continue;
        if (other->slot == SIZE_MAX && stored) other->slot = map->slots++;
        if (input) input->index = other->slot;
        free(recipe.children); return i;
    }
    if (g->failed) { free(recipe.children); return SIZE_MAX; }
    if (map->recipe_count == map->recipe_capacity) {
        CollectionRecipe *grown = worklist_reserve(map->recipes, &map->recipe_capacity,
            map->recipe_count, 1, sizeof(*grown));
        if (!grown) { free(recipe.children); cgen_error(g, node, "out of memory while storing collection recipes"); return SIZE_MAX; }
        map->recipes = grown;
    }
    bool aggregate = recipe.materializable && collection_structured_projection(g, node);
    bool pointer = (recipe.call && collection_pointer_value(type)) || collection_pointer_projection(g, node);
    if (stored || (recipe.materializable && (native || pointer)) || aggregate) recipe.slot = map->slots++;
    if (input) input->index = recipe.slot;
    map->recipes[map->recipe_count] = recipe;
    return map->recipe_count++;
}


static size_t collection_recipe(Generator *g, CollectionInputs *map, AstNode *node,
    bool stored, bool eager, bool observe_calls, bool callee_name, size_t owner)
{
    RecipeFrame *entries = NULL;
    RecipeFrame *root = recipe_frame(g, map, &entries, node, stored, eager, observe_calls, callee_name, owner);
    RecipeFrame *top = root;
    while (top && !g->failed) {
        RecipeFrame *f = top;
        node = f->node;
        AstNode *child = NULL;
        bool child_stored = false, child_eager = false, child_observe = false, child_callee = false;
        size_t child_owner = SIZE_MAX;
        switch (f->stage) {
        case RECIPE_START: {
            f->input = collection_node_input(g, map, node);
            if (f->input && (f->input->open || f->input->projection) && !unknown_input(f->input->argument)) {
                child = f->input->argument; child_stored = true; child_eager = f->eager;
                child_observe = f->observe_calls; child_callee = f->callee_name; child_owner = f->input->group;
                f->stage = RECIPE_FORWARD;
                break;
            }
            f->type = semantic_expression_type(g->context, node);
            f->native = collection_native_value(f->type);
            f->recipe = (CollectionRecipe){.syntax = node, .slot = SIZE_MAX, .root = f->input != NULL,
                .group = f->input ? f->input->group : f->owner};
            if (f->input) { f->stage = RECIPE_FINISH; continue; }
            bool runtime = collection_recipe_open(g, map, node) ||
                constant_classify(node, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
            bool result = f->native || collection_pointer_value(f->type) ||
                cgen_structured_type_value(cgen_prototype_value_type(g, node));
            f->recipe.call = !f->callee_name && f->eager && f->observe_calls && runtime && result && recipe_profile_call(g, map, node);
            bool total_lazy = f->eager && runtime && recipe_lazy_operation(node) && collection_total_recipe(g, map, node);
            f->recipe.lazy = f->eager && f->observe_calls && runtime && recipe_lazy_operation(node) &&
                !total_lazy && collection_expression_inputs(g, map, node);
            f->recipe.action = f->eager && f->observe_calls && runtime && f->native &&
                !f->recipe.call && !f->recipe.lazy && recipe_operation(g, node) && !collection_total_recipe(g, map, node);
            f->recipe.observed_dependent = f->recipe.call || f->recipe.lazy || f->recipe.action;
            bool frozen_field = collection_frozen_field_projection(g, map, node);
            f->recipe.materializable = (f->eager || frozen_field) && runtime &&
                (f->recipe.call || f->recipe.lazy || total_lazy || recipe_operation(g, node));
            /* A known storage measure does not evaluate its receiver, even
             * when the receiver's type identity is not manifest. */
            f->folded = f->native && (constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST ||
                (constant_measure_receiver(node) && constant_evaluate(node, &g->context->diagnostics).kind == CONSTANT_INTEGER));
            f->observe_children = f->observe_calls && !f->folded;
            f->constructor = recipe_set_constructor(g, node); f->standard = recipe_scalar_standard(g, node);
            f->children_count = ast_children(node, f->children);
            AstNode *domain = recipe_scalar_definition(node) ? recipe_scalar_domain(node) : NULL;
            f->domain = domain ? domain->as.apply.arguments : NULL;
            f->stage = RECIPE_DOMAIN;
            continue;
        }
        case RECIPE_FORWARD:
            f->result = f->child->result;
            f->stage = RECIPE_COMPLETE;
            continue;
        case RECIPE_DOMAIN_RESULT:
            if (!recipe_append(g, f, f->child->result)) continue;
            f->stage = RECIPE_DOMAIN;
            continue;
        case RECIPE_DOMAIN:
            if (f->domain) {
                child = f->domain; f->domain = child->next;
                child_eager = f->eager; child_observe = f->observe_children;
                f->stage = RECIPE_DOMAIN_RESULT;
                break;
            }
            f->cursor = f->children_count ? f->children[0] : NULL;
            f->stage = RECIPE_CHILDREN;
            continue;
        case RECIPE_CHILD_RESULT:
            if (!recipe_append(g, f, f->child->result)) continue;
            f->stage = RECIPE_CHILDREN;
            continue;
        case RECIPE_CHILDREN:
            while (!f->cursor && f->children_index < f->children_count) {
                f->children_index++;
                f->cursor = f->children_index < f->children_count ? f->children[f->children_index] : NULL;
            }
            if (!f->cursor) { f->stage = RECIPE_FINISH; continue; }
            child = f->cursor; f->cursor = child->next;
            if (f->standard && child == node->as.apply.callee) continue;
            child_eager = (f->callee_name || f->recipe.materializable) && !f->folded &&
                !(f->recipe.lazy && child == node->as.binary.right);
            child_observe = f->observe_children;
            child_callee = f->recipe.call && node->kind == AST_APPLY && child == node->as.apply.callee;
            f->stage = RECIPE_CHILD_RESULT;
            break;
        case RECIPE_FINISH:
            for (size_t i = 0; f->recipe.materializable && i < f->recipe.count; i++) {
                CollectionRecipe *part = &map->recipes[f->recipe.children[i]];
                f->recipe.observed_dependent |= part->observed_dependent;
                bool leaf = part->root || ((f->recipe.call || f->constructor) && i == 0) ||
                    (f->constructor && part->syntax->kind == AST_ALL) ||
                    constant_classify(part->syntax, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST;
                if (!f->recipe.lazy && !f->folded) f->recipe.materializable = leaf || part->materializable;
            }
            if (!g->failed) f->result = store_collection_recipe(g, map, f);
            f->stage = RECIPE_COMPLETE;
            continue;
        case RECIPE_COMPLETE:
            if (f->input && f->result != SIZE_MAX) f->input->index = map->recipes[f->result].slot;
            top = f->parent;
            continue;
        }
        f->child = recipe_frame(g, map, &entries, child, child_stored, child_eager,
            child_observe, child_callee, child_owner);
        if (!f->child) {
            if (!g->failed) cgen_error(g, node, "collection recipe requires a value expression");
            break;
        }
        if (f->child->stage == RECIPE_COMPLETE) {
            if (f->child->input && f->child->result != SIZE_MAX)
                f->child->input->index = map->recipes[f->child->result].slot;
        } else if (f->child->stage == RECIPE_START) {
            f->child->parent = f; top = f->child;
        } else { cgen_error(g, child, "cyclic collection argument recipe"); break; }
    }
    size_t result = !g->failed && root ? root->result : SIZE_MAX;
    while (entries) {
        RecipeFrame *next = entries->next;
        free(entries->recipe.children); free(entries); entries = next;
    }
    return result;
}

static CollectionInput *collection_corresponding_input(CollectionInputs *map, CollectionInput *input)
{
    if (input->binding && !input->open) {
        for (size_t i = 0; i < map->count; i++)
            if (!map->items[i].open && (map->items[i].binding == input->binding ||
                (map->items[i].argument->kind == AST_NAME &&
                 cgen_storage_symbol(map->items[i].argument->symbol) == input->binding))) return &map->items[i];
        /* A saved actual of an explicit formal still occupies its public
         * structural slot. Its value is checked at the reference boundary. */
        if (input->formal->declaration->kind != AST_PARAMETER) return NULL;
    }
    return collection_slot(map, input->index);
}

static bool collection_closed_tail(Generator *g, CollectionInputs *map)
{
    for (size_t slot = map->tail; slot < map->slots; slot++) {
        CollectionInput *input = collection_slot(map, slot);
        if (!input || input->open || !input->binding || input->argument->kind != AST_NAME) return false;
        ExpressionType type = cgen_prototype_value_type(g, input->argument);
        if ((type.kind < TYPE_INTEGER || type.kind > TYPE_ENUM) &&
            !cgen_structured_type_value(type)) return false;
    }
    return true;
}

static void collection_input_key(Generator *g, CollectionInput *input)
{
    if (!input || !input->binding || input->open) { fputs("NULL", g->out); return; }
    CollectionClosureInput *capture = g->collection_closure_inputs;
    while (capture && capture->source != input->binding) capture = capture->next;
    if (!capture) { cgen_error(g, input->binding->declaration, "cannot locate a stored collection capture key"); return; }
    fprintf(g->out, "\"capture:%zu\"", capture->key);
}

static bool collection_member_in(AstNode *members, const char *name)
{
    for (AstNode *member = members; member; member = member->next) {
        if (member->kind != AST_VAR_DECL && member->kind != AST_CONST_DECL) continue;
        if (member->as.declaration.address) continue;
        for (AstNode *field = member->as.declaration.names; field; field = field->next)
            if (!strcmp(field->as.text.data, name)) return true;
    }
    return false;
}

/* A frozen aggregate is already initialized. Common fields and selected
 * fixed arms need no new guard; indexing additionally needs a total index
 * whose complete result interval lies inside a fixed declared index type. */
static bool collection_projection(Generator *g, AstNode *node,
    AstNode **receiver, AstNode **index, bool modules, bool total)
{
    *index = NULL;
    if (node->kind == AST_SELECT) {
        *receiver = node->as.select.base;
        ExpressionType type = cgen_prototype_value_type(g, *receiver);
        AstNode *shape = semantic_component_shape(g->context, *receiver);
        if (!shape || (shape->flags & AST_FLAG_MACHINE) ||
            (shape->kind != AST_RECORD_TYPE && !(modules && !type.denotes_type && shape->kind == AST_MODULE_TYPE))) return false;
        if (collection_member_in(shape->as.type_form.members, node->as.select.field)) return true;
        for (AstNode *member = shape->as.type_form.members; member; member = member->next)
            if (member->kind == AST_VARIANT) {
                ConstantValue tag;
                AstNode *arm = semantic_known_variant_arm(g->context, member, &tag);
                if (arm && collection_member_in(arm->as.arm.body, node->as.select.field)) return true;
            }
        return false;
    }
    if (node->kind != AST_APPLY) return false;
    *receiver = node->as.apply.callee;
    ExpressionType type = semantic_expression_type(g->context, *receiver);
    if (type.denotes_type || type.kind != TYPE_ARRAY) return false;
    *index = node->as.apply.arguments;
    if (!*index || (*index)->next) return false;
    AstNode *shape = semantic_component_shape(g->context, *receiver);
    if (!shape || shape->kind != AST_ARRAY_TYPE || (shape->flags & AST_FLAG_MACHINE)) return false;
    if (!total) return true;
    if (!collection_manifest_domain(g, shape->as.type_form.index, node->scope)) return false;
    ConstantValue first, last, lower, upper;
    int a, b;
    return constant_simple_bounds(shape->as.type_form.index, &first, &last, &g->context->diagnostics) &&
        cgen_scalar_recipe_bounds(g, *index, &lower, &upper) &&
        constant_compare(first, lower, &a) && a <= 0 &&
        constant_compare(upper, last, &b) && b <= 0;
}

/* Check frozen projections and scalar subterms without introducing or
 * suppressing an original failure. Receivers also need a fixed root. */
static bool collection_total_value(Generator *g, CollectionInputs *inputs, AstNode *expression, bool fixed_receiver)
{
    if (!expression) return false;
    ExpressionType result = cgen_prototype_value_type(g, expression);
    if (result.denotes_type || (fixed_receiver ? !cgen_module_type_value(result) : !collection_native_value(result))) return false;
    AstNodes pending = {0}, visited = {0};
    cgen_push_node(g, &pending, expression);
    bool supported = true;
    while (pending.count && supported && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        node = collection_recipe_actual(g, inputs, node);
        if (!node || !recipe_visit(g, &visited, node)) continue;
        ExpressionType type = cgen_prototype_value_type(g, node);
        bool module = fixed_receiver && !type.denotes_type && cgen_module_type_value(type);
        if (fixed_receiver && recipe_fixed_root(g, node)) continue;
        bool leaf = node->kind == AST_NAME || node->kind == AST_SELECT || node->kind == AST_LITERAL;
        if (collection_native_value(type) && leaf &&
            constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        bool aggregate = !type.denotes_type && !cgen_module_type_value(type) &&
            (type.kind == TYPE_RECORD || type.kind == TYPE_ARRAY);
        if (collection_node_input(g, inputs, node) && (collection_native_value(type) || aggregate || module)) continue;
        AstNode *receiver, *index;
        if ((collection_native_value(type) || aggregate || module) &&
            collection_projection(g, node, &receiver, &index, fixed_receiver, true)) {
            cgen_push_node(g, &pending, receiver);
            cgen_push_node(g, &pending, index);
            continue;
        }
        if (!collection_native_value(type) || leaf) { supported = false; break; }
        ConstantValue lower, upper;
        if (recipe_scalar_standard(g, node) && !recipe_scalar_definition(node) &&
            (scalar_standard_is_total(g->context, node) ||
             cgen_scalar_recipe_bounds(g, node, &lower, &upper))) {
            for (AstNode *argument = node->as.apply.arguments; argument; argument = argument->next)
                cgen_push_node(g, &pending, argument);
            continue;
        }
        bool logical = (node->kind == AST_UNARY && node->as.unary.op == AST_NOT) || recipe_lazy_operation(node);
        bool compare = node->kind == AST_BINARY &&
            node->as.binary.op >= AST_EQUAL && node->as.binary.op <= AST_NOT_IN;
        bool set = node->kind == AST_BINARY &&
            semantic_expression_type(g->context, node).kind == TYPE_SET;
        bool integer = ((node->kind == AST_UNARY && node->as.unary.op == AST_NEGATE) ||
            (node->kind == AST_BINARY && node->as.binary.op >= AST_ADD && node->as.binary.op <= AST_MODULO)) &&
            cgen_scalar_recipe_bounds(g, node, &lower, &upper);
        if (!logical && !compare && !set && !integer) {
            supported = false; break;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++) cgen_push_node(g, &pending, children[i]);
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return supported && !g->failed;
}

static bool collection_total_recipe(Generator *g, CollectionInputs *inputs, AstNode *expression)
{
    return collection_total_value(g, inputs, expression, false);
}

static bool collection_total_receiver(Generator *g, CollectionInputs *inputs, AstNode *expression)
{
    return collection_total_value(g, inputs, expression, true);
}

/* The enclosing method result is observed at its original evaluation site.
 * Receiver indices may fail there; metadata never evaluates them again. */
static bool collection_observed_receiver(Generator *g, CollectionInputs *inputs, AstNode *expression)
{
    ExpressionType type = cgen_prototype_value_type(g, expression);
    if (type.denotes_type || !cgen_module_type_value(type)) return false;
    for (AstNode *node = expression; node && !g->failed;) {
        if (collection_node_input(g, inputs, node) || recipe_fixed_root(g, node)) return true;
        if (recipe_profile_call(g, inputs, node)) {
            if (!cgen_module_namespace(g, type.identity) ||
                cgen_contains_owned_values(g, node, OWNED_FINAL_ACTIONS) ||
                cgen_contains_owned_values(g, node, OWNED_COLLECTION_STATE)) return false;
            ExpressionType root = cgen_prototype_value_type(g, node);
            return cgen_module_type_value(root) || root.kind == TYPE_RECORD || root.kind == TYPE_ARRAY;
        }
        AstNode *receiver, *index;
        if (!collection_projection(g, node, &receiver, &index, true, false) ||
            (index && !collection_expression_inputs(g, inputs, index))) return false;
        node = receiver;
    }
    return false;
}

/* Inactive arms cannot supply observed calls or failing computations.
 * Total scalar subterms can still be rebuilt from the frozen inputs. */
static void collection_variant_recipes(Generator *g, CollectionInputs *map, AstNode *arms)
{
    AstNodes pending = {0}, visited = {0};
    for (AstNode *arm = arms; arm; arm = arm->next) cgen_push_node(g, &pending, arm);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        node = collection_recipe_actual(g, map, node);
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++) seen |= visited.items[i] == node;
        if (seen) continue;
        cgen_push_node(g, &visited, node);
        if (node->kind == AST_MODULE_TYPE) continue;
        if (collection_node_input(g, map, node)) {
            (void)collection_recipe(g, map, node, true, true, false, false, SIZE_MAX);
            continue;
        }
        bool expression = node->kind == AST_UNARY || node->kind == AST_BINARY ||
            node->kind == AST_APPLY || node->kind == AST_SELECT;
        if (expression && collection_recipe_open(g, map, node) &&
            collection_total_recipe(g, map, node)) {
            (void)collection_recipe(g, map, node, false, true, false, false, SIZE_MAX);
            continue;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++)
            for (AstNode *child = children[i]; child; child = child->next)
                cgen_push_node(g, &pending, child);
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
}

/* Storage slots follow structural recipe dependencies. Formal evaluation
 * remains in declaration order, so dependent calls keep their original order. */
static CollectionInputs collection_profile(Generator *g, AstNode *syntax, AstNodes *nodes)
{
    CollectionInputs map = collection_inputs(g, nodes, NULL);
    if (!map.count) return map;
    /* Follow compiler-created forwarding proxies before grouping inputs.
     * An input's own proxy must not hide its dependency on another input.
     * Value emission still uses the original stored argument binding. */
    for (size_t i = 0; i < map.count; i++) {
        AstNode *argument = map.items[i].argument;
        NodeChain chain = {0};
        while (node_chain_visit(&chain, argument) && argument->kind == AST_NAME &&
               !recipe_fixed_root(g, argument)) {
            CollectionInput *input = collection_node_input(g, &map, argument);
            if (input && input != &map.items[i]) break;
            AstNode *actual = record_model_actual(argument->symbol);
            if (!actual || actual == argument) break;
            argument = actual;
        }
        map.items[i].argument = argument;
    }
    AstNodes pending = {0}, visited = {0};
    size_t *aliases = calloc(map.count ? map.count : 1, sizeof(*aliases));
    if (!aliases) {
        cgen_error(g, syntax, "out of memory while preparing collection input aliases");
        return map;
    }
    for (size_t i = 0; i < map.count; i++) aliases[i] = i;
    for (size_t i = 0; i < map.count; i++) {
        AstNode *argument = map.items[i].argument;
        CollectionInput *source = collection_node_input(g, &map, argument);
        for (size_t j = 0; j < map.count; j++) {
            AstNode *other = map.items[j].argument;
            bool repeated = (unknown_input(argument) || argument->kind == AST_LITERAL) &&
                argument->kind == other->kind && source_same_file(argument->span, other->span) &&
                argument->span.start.byte_offset == other->span.start.byte_offset;
            if (!repeated && source != &map.items[j]) continue;
            size_t a = i, b = j;
            while (aliases[a] != a) a = aliases[a];
            while (aliases[b] != b) b = aliases[b];
            if (a != b) aliases[a > b ? a : b] = a < b ? a : b;
        }
    }
    for (size_t i = 0; i < map.count; i++) {
        size_t root = i;
        while (aliases[root] != root) root = aliases[root];
        aliases[i] = root;
    }
    for (size_t i = 0; i < map.count; i++) {
        AstNode *argument = map.items[i].argument;
        if (!collection_node_input(g, &map, argument))
            map.items[aliases[i]].argument = argument;
    }
    for (size_t i = 0; i < map.count; i++) {
        map.items[i].argument = map.items[aliases[i]].argument;
        map.items[i].group = aliases[i];
        map.items[i].index = SIZE_MAX;
    }
    /* A formal forwarding a closed capture denotes that same binding.
     * Its public name does not turn it into an independent recipe root. */
    for (size_t i = 0; i < map.count; i++)
        if (map.items[i].binding && !map.items[i].open)
            for (size_t j = 0; j < map.count; j++)
                if (map.items[j].group == map.items[i].group && !map.items[j].open)
                    map.items[j].binding = map.items[i].binding;
    bool changed;
    do {
        changed = false;
        for (size_t i = 0; i < map.count && !g->failed; i++) {
            CollectionInput *input = &map.items[i];
            if (!input->open && collection_recipe_open(g, &map, input->argument))
                input->open = changed = true;
        }
    } while (changed && !g->failed);
    for (size_t i = 0; i < map.count; i++) {
        CollectionInput *input = &map.items[i];
        ExpressionType type = cgen_prototype_value_type(g, input->argument);
        input->projection = !input->open && !unknown_input(input->argument) &&
            (cgen_module_type_value(type) || cgen_contains_owned_values(g, input->argument, OWNED_MODULE_VALUES)) &&
            collection_frozen_field_projection(g, &map, input->argument);
    }
    map.slots = 0;
    AstNode *shape = semantic_component_shape(g->context, syntax);
    if (shape && shape->kind == AST_COLLECTION_TYPE) shape = shape->as.type_form.element;
    cgen_push_node(g, &pending, shape);
    while (pending.count && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        node = collection_recipe_actual(g, &map, node);
        if (!node) continue;
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++) seen |= visited.items[i] == node;
        if (seen) continue;
        cgen_push_node(g, &visited, node);
        CollectionInput *input = collection_node_input(g, &map, node);
        if (input) {
            (void)collection_recipe(g, &map, node, true, true, true, false, SIZE_MAX);
            continue;
        }
        /* Runtime actions and unsafe inactive expressions are not eager
         * type recipes. Explicit prototype inputs are appended below. */
        if (node->kind == AST_MODULE_TYPE) continue;
        if (node->kind == AST_VARIANT) {
            collection_variant_recipes(g, &map, node->as.variant.arms);
            cgen_push_node(g, &pending, node->as.variant.tag); continue;
        }
        if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL) {
            AstNode *value = node->as.declaration.value;
            if (value && collection_recipe_open(g, &map, value) &&
                collection_total_recipe(g, &map, value))
                (void)collection_recipe(g, &map, value, false, true, true, false, SIZE_MAX);
            cgen_push_node(g, &pending, node->as.declaration.type); continue;
        }
        ExpressionType type = semantic_expression_type(g->context, node);
        AstNode *expanded = type.denotes_type ? semantic_component_shape(g->context, node) : NULL;
        if (expanded && expanded != node) { cgen_push_node(g, &pending, expanded); continue; }
        if (!type.denotes_type && (node->kind == AST_UNARY || node->kind == AST_BINARY ||
            node->kind == AST_APPLY || node->kind == AST_SELECT) && collection_recipe_open(g, &map, node)) {
            (void)collection_recipe(g, &map, node, false, true, true, false, SIZE_MAX);
            continue;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        bool form = node->kind >= AST_ARRAY_TYPE && node->kind <= AST_MODULE_TYPE;
        while (count) {
            AstNode *child = children[--count];
            if (form && child == node->as.type_form.name) continue;
            size_t first = pending.count;
            for (; child; child = child->next) cgen_push_node(g, &pending, child);
            for (size_t a = first, b = pending.count; a < b && a < --b; a++) {
                AstNode *swap = pending.items[a];
                pending.items[a] = pending.items[b]; pending.items[b] = swap;
            }
        }
    }
    map.tail = map.slots;
    /* Inputs absent from the payload retain their declaration order. */
    for (size_t i = 0; i < nodes->count; i++) {
        (void)collection_recipe(g, &map, nodes->items[i]->as.declaration.names, true, true, true, false, SIZE_MAX);
    }
    free(aliases);
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return map;
}

/* Find an already planned expression in the retained object profile.
 * A child view must not interpret another family's local argument table. */
size_t cgen_collection_recipe_index(Generator *g, AstNode *object, AstNode *expression)
{
    /* A value carries a type recipe; it is not another closed type input. */
    AstNode *type = semantic_value_type_syntax(object);
    if (type) object = type;
    AstNodes nodes = collection_argument_nodes(g, object);
    CollectionInputs profile = collection_profile(g, object, &nodes);
    size_t count = profile.recipe_count;
    size_t recipe = collection_recipe(g, &profile, expression, false, true, true, false, SIZE_MAX);
    size_t slot = recipe < count ? profile.recipes[recipe].slot : SIZE_MAX;
    collection_inputs_dispose(&profile);
    ast_nodes_dispose(&nodes);
    return slot;
}

TypeValue *cgen_collection_parameter_values(Generator *g, AstNode *syntax, Routine *owner)
{
    AstNodes nodes = collection_argument_nodes(g, syntax);
    CollectionInputs profile = collection_profile(g, syntax, &nodes);
    size_t kept = 0;
    for (size_t i = 0; i < nodes.count && !g->failed; i++) {
        CollectionInput *input = collection_input(&profile, nodes.items[i]->as.declaration.names->symbol);
        if (!input->open) nodes.items[kept++] = nodes.items[i];
    }
    nodes.count = kept;
    TypeValue *values = collection_prepare_values(g, &nodes, owner, true);
    collection_inputs_dispose(&profile);
    ast_nodes_dispose(&nodes);
    return values;
}

static size_t collection_input_index(Generator *g, AstNode *node)
{
    AstNode *shape = semantic_component_shape(g->context, node->standard_argument);
    AstNodes arguments = collection_argument_nodes(g, shape);
    Symbol *formal = cgen_module_original_symbol(node->symbol->type_formal);
    CollectionInputs profile = collection_profile(g, shape, &arguments);
    CollectionInput *input = collection_input(&profile, formal);
    size_t index = input ? input->index : 0;
    if (!input) cgen_error(g, node, "C generation cannot locate this collection type input");
    collection_inputs_dispose(&profile);
    ast_nodes_dispose(&arguments);
    return index;
}

size_t cgen_collection_input_descriptor(Generator *g, AstNode *node)
{
    size_t index = collection_input_index(g, node), id = ++g->serial;
    Variable *storage = cgen_collection_storage(g, node->standard_argument);
    fprintf(g->out, "EucRecordValue euc_field_%zu = euc_collection_argument(", id);
    cgen_collection_address(g, storage);
    fprintf(g->out, ", (size_t)%zu, ", index); cgen_location(g, node->span); fputs(");\n", g->out);
    return id;
}

size_t cgen_collection_input_binding(Generator *g, AstNode *node)
{
    size_t index = collection_input_index(g, node), id = ++g->serial;
    Variable *storage = cgen_collection_storage(g, node->standard_argument);
    fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_collection_argument_binding(", id);
    cgen_collection_address(g, storage);
    fprintf(g->out, ", (size_t)%zu, ", index); cgen_location(g, node->span);
    fprintf(g->out, "); (void)euc_binding_%zu;\n", id);
    return id;
}

size_t cgen_collection_input(Generator *g, AstNode *node)
{
    size_t view = cgen_collection_input_descriptor(g, node), id = ++g->serial;
    ExpressionType type = semantic_expression_type(g->context, node);
    bool is_unsigned = type.kind == TYPE_INTEGER && cgen_storage_unsigned(g, type, node);
    cgen_record_native_temporary_begin(g, type, is_unsigned, id);
    fprintf(g->out, "euc_field_%zu", view);
    cgen_record_native_read_end(g, type, node); fputs(";\n", g->out);
    g->last_unsigned = is_unsigned;
    return id;
}

size_t cgen_collection_object_input(Generator *g, AstNode *node)
{
    AstNode *base = node->as.select.base, selected = {0};
    AstNode *pointer = base->kind == AST_DEREFERENCE ? base->as.dereference.operand : base->as.apply.arguments;
    AstNode *collection = base->kind == AST_DEREFERENCE ?
        cgen_pointer_collection_site(g, semantic_expression_type(g->context, pointer), pointer, &selected) : base->as.apply.callee;
    AstNode *shape = semantic_component_shape(g->context, collection);
    AstNode *object = shape->as.type_form.element;
    AstNodes nodes = collection_argument_nodes(g, object);
    CollectionInputs profile = collection_profile(g, object, &nodes);
    CollectionInput *input = collection_input(&profile, node->symbol->declaration->as.declaration.names->symbol);
    size_t index = input ? input->index : 0;
    if (!input) cgen_error(g, node, "C generation cannot locate this collection object input");
    ast_nodes_dispose(&nodes); collection_inputs_dispose(&profile);
    size_t view = cgen_collection_object_view(g, base), id = ++g->serial;
    if (g->failed) return 0;
    fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_prototype_view("
        "euc_field_%zu.type->collection_arguments, (size_t)%zu, ", id, view, index);
    cgen_location(g, node->span); fputs(");\n", g->out);
    return id;
}

size_t cgen_collection_prototype_index(Generator *g, AstNode *object, Symbol *formal)
{
    /* Array elements retain the enclosing array alias's input profile. A
     * leaf-only recipe can number the same formal at a different slot. */
    while (object->kind == AST_APPLY &&
           !(object->as.apply.callee->symbol && (object->as.apply.callee->symbol->kind == SYMBOL_FUNCTION ||
             object->as.apply.callee->symbol->kind == SYMBOL_CONVERTER)) &&
           !semantic_expression_type(g->context, object->as.apply.callee).denotes_type &&
           semantic_expression_type(g->context, object->as.apply.callee).kind == TYPE_ARRAY)
        object = object->as.apply.callee;
    AstNode *type = semantic_value_type_syntax(object);
    if (type) object = type;
    AstNodes nodes = collection_argument_nodes(g, object);
    CollectionInputs profile = collection_profile(g, object, &nodes);
    CollectionInput *input = collection_input(&profile, formal);
    size_t index = input ? input->index : SIZE_MAX;
    ast_nodes_dispose(&nodes); collection_inputs_dispose(&profile);
    return index;
}

/* Prepare immutable input views from an already evaluated object. Consumers
 * freeze native values or retain shared bindings using their usual paths. */
TypeValue *cgen_collection_object_values(Generator *g, AstNode *object, size_t descriptor)
{
    /* The descriptor stores the object's type inputs, not the operands
     * used to select that object (such as a routine's pointer parameter). */
    AstNode *syntax = semantic_value_type_syntax(object);
    if (!syntax) syntax = object;
    AstNodes nodes = collection_argument_nodes(g, syntax);
    CollectionInputs profile = collection_profile(g, syntax, &nodes);
    TypeValue *values = collection_prepare_values(g, &nodes, g->current, false);
    ast_nodes_dispose(&nodes);
    for (TypeValue *value = values; value && !g->failed; value = value->next) {
        CollectionInput *input = collection_input(&profile, value->formal);
        value->type.range = NULL;
        size_t id = ++g->serial, index = ++g->serial;
        fprintf(g->out, "const size_t euc_slot_%zu = euc_record_profile_index(euc_field_%zu.type->collection_arguments, (size_t)%zu, ",
            index, descriptor, input->index);
        collection_input_key(g, input); fputs(");\n", g->out);
        if (value->type.kind == TYPE_POINTER) {
            value->descriptor = id;
            /* A saved object input can outlive the collection entry that
             * owns its prototype. Retaining the shared value alone does not
             * retain this descriptor or its nested type context. */
            cgen_ensure_memory_scope(g);
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_record_type_capture("
                "&euc_memory_%zu, euc_record_prototype_view("
                "euc_field_%zu.type->collection_arguments, euc_slot_%zu, ",
                id, g->cleanup->id, descriptor, index);
            cgen_location(g, object->span); fputs(").type, ", g->out);
            cgen_location(g, object->span);
            fprintf(g->out, "); (void)euc_type_%zu;\n", id);
        }
        if (cgen_type_value_has_binding(g, value)) {
            value->implicit = NULL;
            value->profile_binding = true;
            value->shared_binding = id;
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_shared_record_binding("
                "euc_field_%zu.type->collection_arguments, euc_field_%zu.type->collection_arguments->argument_count + euc_slot_%zu, ",
                id, descriptor, descriptor, index);
            cgen_location(g, object->span); fprintf(g->out, "); (void)euc_binding_%zu;\n", id);
            if (cgen_structured_type_value(value->type)) {
                fprintf(g->out, "euc_shared_binding_describe(euc_binding_%zu, euc_record_prototype_view("
                    "euc_field_%zu.type->collection_arguments, euc_slot_%zu, ", id, descriptor, index);
                cgen_location(g, object->span); fputs("), ", g->out);
                cgen_location(g, object->span); fputs(");\n", g->out);
            }
        } else {
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_prototype_view("
                "euc_field_%zu.type->collection_arguments, euc_slot_%zu, ", id, descriptor, index);
            cgen_location(g, object->span); fputs(");\n", g->out);
            value->implicit = cgen_described_scalar_view(g, value->type, object, id, true);
            if (value->implicit) value->implicit->is_unsigned = value->is_unsigned;
        }
    }
    collection_inputs_dispose(&profile);
    return values;
}

typedef struct CollectionCallValue {
    AstNode *syntax;
    size_t id, binding;
    ModulePlace module_place;
    bool is_unsigned, written, pointer, module, recomputable;
} CollectionCallValue;

struct CollectionCapture {
    CollectionCallValue *calls;
    size_t count;
    Routine *owner;
    FILE *out;
    bool replay;
    TypeValue *bindings;
};

static CollectionCallValue *collection_captured_call(Generator *g, AstNode *node)
{
    CollectionCapture *capture = g->collection_capture;
    if (!capture || capture->owner != g->current || capture->out != g->out) return NULL;
    CollectionCallValue *single = NULL;
    bool repeated = false;
    for (size_t i = 0; i < capture->count; i++) {
        CollectionCallValue *call = &capture->calls[i];
        if (node->kind != call->syntax->kind || !source_same_file(node->span, call->syntax->span) ||
            node->span.start.byte_offset != call->syntax->span.start.byte_offset ||
            node->span.end.byte_offset != call->syntax->span.end.byte_offset) continue;
        if (collection_scope_equal(node->scope, call->syntax->scope)) return call;
        repeated |= single != NULL;
        single = call;
    }
    /* A unique site can cross an independently prepared native view. A
     * repeated site must identify its application before reading its value. */
    return repeated ? NULL : single;
}

size_t cgen_collection_capture_binding(Generator *g, AstNode *node)
{
    CollectionCallValue *call = collection_captured_call(g, node);
    return call ? call->binding : 0;
}

static size_t collection_projection_binding(Generator *g, AstNode *node)
{
    AstNode *root = cgen_collection_projection_root(g, node);
    size_t binding = root ? cgen_collection_capture_binding(g, root) : 0;
    CallBinding *input = root && root->kind == AST_NAME ? cgen_call_binding(g, root->symbol) : NULL;
    if (binding) return binding;
    return input ? input->shared_binding : 0;
}

static void collection_freeze_aggregate(Generator *g, TypeValue *value, AggregateStorage *source);
static void collection_freeze_module(Generator *g, TypeValue *value, ModuleInstance *source);

size_t cgen_collection_captured_value(Generator *g, AstNode *node, bool *is_unsigned)
{
    if (!g->collection_capture || !g->collection_capture->replay ||
        g->collection_capture->owner != g->current || g->collection_capture->out != g->out) return 0;
    CollectionCallValue *call = collection_captured_call(g, node);
    if (!call) {
        if (recipe_function_call(g, node)) cgen_error(g, node, "cannot locate the retained collection argument value");
        return 0;
    }
    if (!call->written) {
        /* A transparent alias can have computed a pure operation through its
         * parameter binding instead of this syntax occurrence. Its frozen
         * inputs still reproduce that value; calls and new contracts cannot. */
        if (call->recomputable) return 0;
        cgen_error(g, node, "cannot locate the evaluated collection argument value"); return 0;
    }
    *is_unsigned = call->is_unsigned;
    if (call->binding && !call->pointer) {
        size_t descriptor = ++g->serial;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", descriptor, call->id);
        if (call->module) {
            ExpressionType type = cgen_prototype_value_type(g, node);
            type.identity = call->module_place.module->type;
            ModuleInstance *view = cgen_module_argument_view(g, type, node, descriptor);
            if (view) { view->context = call->module_place.context; view->identity = call->module_place.identity; }
            return view ? view->id : 0;
        }
        AggregateStorage *view = cgen_described_constant_view(g,
            semantic_expression_type(g->context, node), node, descriptor);
        if (view) { view->shared_binding = call->binding; view->argument_snapshot = true; }
        return view ? view->id : 0;
    }
    return call->id;
}

/* Receiver lookup must read the observed frame before its result cache.
 * The original temporary may already have transferred its language owner. */
ModuleInstance *cgen_collection_captured_module(Generator *g, AstNode *node)
{
    if (!g->collection_capture || !g->collection_capture->replay) return NULL;
    CollectionCallValue *call = collection_captured_call(g, node);
    if (!call || !call->module) return NULL;
    bool is_unsigned = false;
    size_t value = cgen_collection_captured_value(g, node, &is_unsigned);
    return value ? cgen_module_by_id(g, value) : NULL;
}

void cgen_collection_capture_constant(Generator *g, AstNode *node, ConstantValue value)
{
    if (value.kind != CONSTANT_BOOLEAN || !recipe_lazy_operation(node) ||
        !g->collection_capture || g->collection_capture->replay) return;
    CollectionCallValue *call = collection_captured_call(g, node);
    if (!call) return;
    fprintf(g->out, "euc_t_%zu = %s;\n", call->id, value.boolean ? "true" : "false");
    call->written = true;
}

static void collection_own_binding(Generator *g, size_t binding)
{
    TypeValue *held = cgen_new_type_value(g);
    if (held) { held->shared_binding = binding; held->binding_owner = true;
        held->next = g->collection_capture->bindings; g->collection_capture->bindings = held; }
}

static void collection_hold_binding(Generator *g, size_t binding)
{
    ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_SHARED_BINDING, 0, false);
    if (cleanup) cleanup->shared_binding = binding;
    collection_own_binding(g, binding);
}

void cgen_collection_capture_value(Generator *g, AstNode *node, size_t value)
{
    if (g->failed || !g->collection_capture || g->collection_capture->replay) return;
    CollectionCallValue *call = collection_captured_call(g, node);
    if (!call) return;
    if (call->binding && !call->pointer) {
        TypeValue retained = {.argument = node, .type = cgen_prototype_value_type(g, node),
            .id = call->id, .shared_binding = call->binding};
        if (call->module) {
            ModuleInstance *source = cgen_module_by_id(g, value);
            if (!source) { cgen_error(g, node, "cannot locate the observed module result"); return; }
            call->module_place = cgen_module_place(g, source);
            collection_freeze_module(g, &retained, source);
        } else collection_freeze_aggregate(g, &retained, cgen_aggregate_by_id(g, value));
    } else {
        fprintf(g->out, "euc_t_%zu = euc_t_%zu;\n", call->id, value);
        if (call->binding) {
            ValueCleanup *owner = cgen_owned_temporary(g, value);
            if (!owner || owner->kind != CLEANUP_POINTER_TEMPORARY) {
                cgen_error(g, node, "pointer collection observation requires a pointer result owner"); return;
            }
            fprintf(g->out, "euc_binding_%zu = euc_shared_binding_create(", call->binding);
            cgen_location(g, node->span); fputs(");\n", g->out);
            fprintf(g->out, "euc_binding_%zu->value = euc_t_%zu;\n", call->binding, value);
            owner->consumed = true;
            collection_hold_binding(g, call->binding);
        }
    }
    call->written = !g->failed;
}

static CollectionCapture collection_capture_begin(Generator *g, AstNode *collection)
{
    CollectionCapture capture = {.owner = g->current, .out = g->out};
    AstNodes nodes = collection_argument_nodes(g, collection);
    CollectionInputs profile = collection_profile(g, collection, &nodes);
    ast_nodes_dispose(&nodes);
    capture.calls = calloc(profile.recipe_count ? profile.recipe_count : 1, sizeof(*capture.calls));
    if (!capture.calls) cgen_error(g, collection, "out of memory while retaining collection call results");
    for (size_t i = 0; i < profile.recipe_count && !g->failed; i++) {
        CollectionRecipe *recipe = &profile.recipes[i];
        ExpressionType type = cgen_prototype_value_type(g, recipe->syntax);
        bool native = collection_native_value(type);
        bool projection = recipe->call || recipe->lazy || recipe->action || recipe->syntax->kind == AST_SELECT ||
            (recipe->syntax->kind == AST_APPLY && !recipe_set_constructor(g, recipe->syntax) &&
             !recipe_scalar_standard(g, recipe->syntax));
        if (native && constant_classify(recipe->syntax, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        bool structured = recipe->call && collection_structured_projection(g, recipe->syntax);
        bool pointer = recipe->call && collection_pointer_value(type);
        if ((!native && !structured && !pointer) || !projection || !recipe->observed_dependent || !recipe->materializable ||
            collection_slot(&profile, recipe->slot)) continue;
        CollectionCallValue *call = &capture.calls[capture.count++];
        call->syntax = recipe->syntax;
        call->recomputable = recipe->action && !recipe_scalar_definition(recipe->syntax);
        call->pointer = pointer; call->module = cgen_module_type_value(type);
        call->id = ++g->serial;
        call->is_unsigned = native && cgen_expression_unsigned(g, call->syntax);
        if (structured || (pointer && cgen_tracked_pointer(g, type))) {
            call->binding = ++g->serial;
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = NULL; (void)euc_binding_%zu;\n",
                call->binding, call->binding);
        }
        fprintf(g->out, "%s euc_t_%zu = {0}; (void)euc_t_%zu;\n",
            structured ? "EucRecordValue" : cgen_native_ctype(g, type, call->is_unsigned), call->id, call->id);
    }
    collection_inputs_dispose(&profile);
    return capture;
}

static void collection_freeze_aggregate(Generator *g, TypeValue *value, AggregateStorage *source)
{
    if (!source) {
        if (!g->failed) cgen_error(g, value->argument, "cannot locate the aggregate collection argument value");
        return;
    }
    AggregateStorage view = cgen_aggregate_runtime_view(g, source, value->argument);
    bool declared = value->shared_binding != 0;
    size_t binding = declared ? value->shared_binding : ++g->serial;
    AggregateStorage *root = cgen_aggregate_root(source);
    bool owning = cgen_contains_owned_values(g, value->argument, OWNED_VALUES);
    size_t parent = collection_projection_binding(g, value->argument);
    if (!parent && root) parent = root->shared_binding;
    /* An observed result is creating this binding, not projecting from it. */
    if (parent == value->shared_binding) parent = 0;
    ValueCleanup *owner = !parent && owning && root && recipe_function_call(g, value->argument) ?
        cgen_owned_temporary(g, root->id) : NULL;
    if (!parent && owning && (!owner || owner->kind != CLEANUP_AGGREGATE)) {
        cgen_error(g, value->argument, "owning intermediate requires a frozen binding or an aggregate result owner"); return;
    }
    fprintf(g->out, "%seuc_binding_%zu = %s(",
        declared ? "" : "EucSharedBinding *", binding, parent ? "euc_shared_binding_project" : "euc_shared_binding_adopt");
    cgen_record_value_expression(g, &view);
    if (parent) fprintf(g->out, ", euc_binding_%zu", parent);
    fputs(", NULL, NULL, ", g->out); cgen_location(g, value->argument->span); fputs(");\n", g->out);
    fprintf(g->out, "%seuc_t_%zu = euc_binding_%zu->aggregate->value;\n"
        "(void)euc_t_%zu;\n", declared ? "" : "const EucRecordValue ", value->id, binding, value->id);
    if (owner) {
        /* Adoption clones storage and metadata, while taking over the
         * temporary's existing language references without retaining them. */
        owner->consumed = true;
        cgen_release_context(g, owner->context_hold, 0, value->argument->span);
        root->shared_binding = binding;
        root->argument_snapshot = true;
    }
    value->shared_binding = binding; value->binding_owner = true;
    collection_hold_binding(g, binding);
}

/* Components share their frozen input; results transfer their own value.
 * The ordinary native adapter preserves frames and their internal bindings. */
static void collection_freeze_module(Generator *g, TypeValue *value, ModuleInstance *source)
{
    size_t parent = collection_projection_binding(g, value->argument);
    if (parent == value->shared_binding) parent = 0;
    if (!source && !parent) {
        cgen_error(g, value->argument, "module intermediate requires a retained containing binding"); return;
    }
    if (!source) source = cgen_module_receiver(g, value->argument);
    if (!source || g->failed) return;
    ValueCleanup *owner = !parent ? cgen_owned_temporary(g, source->id) : NULL;
    bool tracked = cgen_contains_tracked_pointers(g, cgen_module_place(g, source).module->type);
    if (!parent && (!source->result || (tracked && !owner) || (owner && owner->kind != CLEANUP_MODULE))) {
        cgen_error(g, value->argument, "module intermediate requires a module result owner"); return;
    }
    RecordEmission emission = cgen_record_emission_begin(g, false);
    ModuleInstance *environment = g->allocation_environment;
    g->allocation_environment = source;
    ExpressionType actual = value->type;
    actual.identity = cgen_module_place(g, source).module->type;
    size_t type = cgen_record_component_type(g, actual, false, NULL,
        value->argument, &emission.types, 0);
    g->allocation_environment = environment;
    bool declared = value->shared_binding != 0;
    size_t binding = declared ? value->shared_binding : ++g->serial;
    fprintf(g->out, "%seuc_binding_%zu = %s("
        "(EucRecordValue){.type = &euc_rt_%zu, .data = ", declared ? "" : "EucSharedBinding *", binding,
        parent ? "euc_shared_binding_project" : "euc_shared_binding_adopt", type);
    cgen_module_pointer(g, source);
    fputs(", .initialized = true, .readonly = true}", g->out);
    if (parent) fprintf(g->out, ", euc_binding_%zu", parent);
    fputs(", NULL, NULL, ", g->out);
    cgen_location(g, value->argument->span); fputs(");\n", g->out);
    fprintf(g->out, "%seuc_t_%zu = euc_binding_%zu->aggregate->value;\n"
        "(void)euc_t_%zu;\n", declared ? "" : "const EucRecordValue ", value->id, binding, value->id);
    if (owner) {
        owner->consumed = true;
        fprintf(g->out, "euc_result_owned_%zu = false;\n", source->id);
        cgen_release_context(g, owner->context_hold, 0, value->argument->span);
    }
    value->shared_binding = binding; value->binding_owner = true;
    collection_hold_binding(g, binding);
    cgen_record_emission_end(g, &emission);
}

static void collection_profile_value(Generator *g, TypeValue *value, size_t id,
    size_t index, size_t slots, AstNode *site, RecordTypeEmission **memo)
{
    if (cgen_structured_type_value(value->type))
        fprintf(g->out, "euc_cp_%zu[%zu] = (EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data};\n",
            id, index, value->id, value->id);
    else {
        ExpressionType scalar = value->type; scalar.range = NULL;
        size_t type = cgen_record_component_type(g, scalar, value->is_unsigned, NULL, site, memo, value->descriptor);
        fprintf(g->out, "euc_cp_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n",
            id, index, type, value->id);
    }
    if (value->shared_binding)
        fprintf(g->out, "euc_cp_%zu[%zu] = (EucRecordConstant){&euc_cp_binding_%zu, &euc_binding_%zu};\n",
            id, slots + index, id, value->shared_binding);
    else fprintf(g->out, "euc_cp_%zu[%zu] = euc_cp_%zu[%zu];\n", id, slots + index, id, index);
}

void cgen_aggregate_type_profile(Generator *g, AstNode *object, TypeValue *values,
    size_t descriptor, AstNode *site, RecordTypeEmission **memo)
{
    g->uses_collection_runtime = g->uses_record_runtime = true;
    AstNodes nodes = collection_argument_nodes(g, object);
    CollectionInputs profile = collection_profile(g, object, &nodes);
    ast_nodes_dispose(&nodes);
    if (!profile.slots) { collection_inputs_dispose(&profile); return; }
    /* Ordinary aggregate descriptions can include lexical captures absent
     * from the alias argument list. Their native environment remains the
     * source of those values; do not attach an incomplete recipe profile. */
    for (size_t slot = 0; slot < profile.slots; slot++) {
        bool supplied = false;
        for (TypeValue *value = values; value; value = value->next) {
            CollectionInput *input = collection_input(&profile, value->formal);
            if (input && input->index == slot && !unknown_input(value->argument)) supplied = true;
        }
        if (!collection_slot(&profile, slot))
            for (size_t i = 0; i < profile.recipe_count; i++)
                supplied |= profile.recipes[i].slot == slot && profile.recipes[i].materializable;
        if (!supplied) { collection_inputs_dispose(&profile); return; }
    }
    size_t id = ++g->serial;
    cgen_record_definition(g, id, "EUC_RECORD_STRUCTURE", "<collection object inputs>", site->span);
    fprintf(g->out, "EucRecordConstant euc_cp_%zu[%zu] = {0};\n"
        "EucRecordType euc_cp_binding_%zu = euc_shared_binding_type(); (void)euc_cp_binding_%zu;\n",
        id, 2 * profile.slots, id, id);
    for (TypeValue *value = values; value && !g->failed; value = value->next) {
        CollectionInput *input = collection_input(&profile, value->formal);
        if (!input || unknown_input(value->argument)) continue;
        collection_profile_value(g, value, id, input->index, profile.slots, site, memo);
    }
    for (size_t i = 0; i < profile.recipe_count && !g->failed; i++) {
        CollectionRecipe *recipe = &profile.recipes[i];
        if (recipe->slot == SIZE_MAX || !recipe->materializable || collection_slot(&profile, recipe->slot)) continue;
        TypeValue value = {.argument = recipe->syntax, .type = cgen_prototype_value_type(g, recipe->syntax),
            .is_unsigned = cgen_expression_unsigned(g, recipe->syntax), .id = ++g->serial};
        /* The eager type expression was checked when its layout was built.
         * Materialize metadata from its frozen inputs without another check. */
        bool metadata_replay = g->metadata_replay; g->metadata_replay = true;
        CollectionCapture *capture = g->collection_capture;
        bool replay = capture && capture->replay;
        if (capture) capture->replay = true;
        if (cgen_structured_type_value(value.type)) {
            if (!capture) cgen_error(g, value.argument, "aggregate profile intermediate has no allocation context");
            else {
                CollectionCallValue *observed = collection_captured_call(g, value.argument);
                if (observed && observed->binding && observed->written) {
                    value.id = observed->id;
                    value.shared_binding = observed->binding;
                } else if (cgen_module_type_value(value.type)) collection_freeze_module(g, &value, NULL);
                else collection_freeze_aggregate(g, &value, cgen_aggregate_value(g, value.argument));
            }
        } else {
            cgen_freeze_type_value(g, &value, false, false);
            if (capture && value.binding_owner) {
                collection_own_binding(g, value.shared_binding);
                value.binding_owner = false;
            }
        }
        if (capture) capture->replay = replay;
        g->metadata_replay = metadata_replay;
        if (!g->failed) collection_profile_value(g, &value, id, recipe->slot, profile.slots, site, memo);
    }
    bool keyed = false;
    for (size_t i = 0; i < profile.count; i++) keyed |= profile.items[i].binding && !profile.items[i].open;
    if (keyed) {
        fprintf(g->out, "EucRecordField euc_cp_domains_%zu[%zu] = {0};\n", id, profile.slots);
        for (size_t slot = 0; slot < profile.slots; slot++) {
            CollectionInput *input = collection_slot(&profile, slot);
            fprintf(g->out, "euc_cp_domains_%zu[%zu] = (EucRecordField){.name = ", id, slot);
            if (input && input->binding && !input->open) collection_input_key(g, input);
            else fputs("\"\"", g->out);
            fprintf(g->out, ", .type = euc_cp_%zu[%zu].type};\n", id, slot);
        }
    }
    fprintf(g->out, "EucRecordType euc_cp_type_%zu = {.definition = &euc_rd_%zu, .alignment = 1, "
        ".environment = euc_cp_%zu, .environment_count = (size_t)%zu, .argument_count = (size_t)%zu",
        id, id, id, 2 * profile.slots, profile.slots);
    if (keyed) fprintf(g->out, ", .fields = euc_cp_domains_%zu, .field_count = (size_t)%zu", id, profile.slots);
    fprintf(g->out, "};\neuc_rt_%zu.collection_arguments = &euc_cp_type_%zu;\n", descriptor, id);
    collection_inputs_dispose(&profile);
}

static void collection_object_profile(Generator *g, AstNode *collection, TypeValue *values,
    size_t descriptor, AstNode *site, RecordTypeEmission **memo)
{
    AstNode *shape = semantic_component_shape(g->context, collection);
    cgen_aggregate_type_profile(g, shape->as.type_form.element, values, descriptor, site, memo);
}

/* A domain witness has no value payload. Retain its completed type graph
 * separately from the placeholder used for an unknown language input. */
static size_t collection_domain_type(Generator *g, ExpressionType type, AstNode *syntax,
    RecordTypeEmission **memo)
{
    ArrayLayout layout = {0};
    if (type.kind == TYPE_ARRAY) {
        if (!cgen_array_layout(g, type, syntax, &layout)) return 0;
        if (layout.dynamic) cgen_runtime_array_bounds(g, &layout, syntax);
    }
    return cgen_record_component_type(g, type, cgen_storage_unsigned(g, type, syntax),
        type.kind == TYPE_ARRAY ? &layout : NULL, syntax, memo, 0);
}

static bool collection_same_domain_application(Generator *g, CollectionInputs *profile,
    AstNode *left, AstNode *right);

/* A parameter group forms one domain, even when it declares several inputs.
 * Closed applications belong to definition/reference formation; domains
 * depending on allocation arguments are formed by New. */
static void collection_domain_preconditions(Generator *g, CollectionInputs *profile,
    AstNode *syntax, bool open, AstNodes *seen)
{
    if (!syntax || !syntax->type_preconditions || collection_recipe_open(g, profile, syntax) != open) return;
    for (size_t i = 0; i < seen->count; i++)
        if (seen->items[i] == syntax ||
            collection_same_domain_application(g, profile, seen->items[i], syntax)) return;
    cgen_push_node(g, seen, syntax);
    cgen_type_preconditions(g, syntax);
}

static void collection_type_domains(Generator *g, CollectionInputs *profile, TypeValue *values, bool open)
{
    AstNodes seen = {0};
    for (TypeValue *value = values; value && !g->failed; value = value->next) {
        CollectionInput *input = collection_input(profile, value->formal);
        if (input) collection_domain_preconditions(g, profile,
            input->domain, open, &seen);
    }
    ast_nodes_dispose(&seen);
}

void cgen_collection_definition(Generator *g, Variable *collection, AstNode *syntax, AstNode *site)
{
    TypeValue *arguments = collection_argument_values(g, collection->type.identity);
    AstNodes nodes = collection_argument_nodes(g, collection->type.identity);
    CollectionInputs profile = collection_profile(g, collection->type.identity, &nodes);
    ast_nodes_dispose(&nodes);
    size_t count = 0;
    bool known = false, pointer_input = false, domain_input = false, all_known = true;
    for (TypeValue *value = arguments; value; value = value->next) {
        count++;
        bool open = collection_input(&profile, value->formal)->open;
        known |= !open;
        all_known &= !open;
        pointer_input |= value->type.kind == TYPE_POINTER;
        domain_input |= value->type.kind == TYPE_ARRAY || value->type.kind == TYPE_RECORD;
    }
    for (size_t i = 0; i < profile.recipe_count; i++)
        pointer_input |= profile.recipes[i].slot != SIZE_MAX &&
            semantic_expression_type(g->context, profile.recipes[i].syntax).kind == TYPE_POINTER;
    AstNode *shape = semantic_component_shape(g->context, syntax);
    ModuleNamespace *module = shape && shape->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, shape) : NULL;
    if (all_known && module && !module->definition_receiver) cgen_module_definition_qualifier(g, module);
    size_t validator = collection_validator(g, collection, site);
    if (validator) {
        fputs("(", g->out); cgen_variable_address(g, collection);
        fprintf(g->out, ")->validate = euc_collection_validate_%zu;\n", validator);
    }
    if (!known && !module && !pointer_input && !domain_input && !validator) { collection_inputs_dispose(&profile); return; }
    count = profile.slots;
    cgen_ensure_memory_scope(g);
    RecordEmission emission = cgen_record_emission_begin(g, true);
    CallBinding *saved = g->call_bindings;
    size_t id = ++g->serial;
    cgen_record_definition(g, id, "EUC_RECORD_STRUCTURE", "<collection inputs>", site->span);
    fprintf(g->out, "EucRecordType euc_binding_type_%zu = euc_shared_binding_type();\n"
        "EucRecordConstant euc_inputs_%zu[%zu] = {0};\n", id, id, count ? 2 * count : 1);
    for (TypeValue *value = arguments; value && !g->failed; value = value->next) {
        size_t index = collection_input(&profile, value->formal)->index;
        bool unknown = collection_input(&profile, value->formal)->open;
        ExpressionType scalar = value->type; scalar.range = NULL;
        size_t type = cgen_structured_type_value(value->type) ? 0 :
            cgen_record_component_type(g, scalar, value->is_unsigned, NULL, site, &emission.types, 0);
        if (!unknown && value->type.kind == TYPE_POINTER && cgen_checks_enabled(g, site)) {
            Variable *actual_collection = pointer_collection_storage(g, value->argument);
            fprintf(g->out, "euc_collection_require_type_identity(euc_rt_%zu.collection, ", type);
            collection_identity(g, actual_collection); fputs(", ", g->out);
            cgen_location(g, value->argument->span); fputs(");\n", g->out);
        }
        if (unknown && cgen_structured_type_value(value->type)) {
            cgen_open_type_value(g, value, site, &emission.types);
        } else if (unknown) {
            fprintf(g->out, "const %s euc_t_%zu = {0};\n", cgen_type_value_ctype(g, value), value->id);
        } else {
            cgen_freeze_type_value(g, value, false, false);
            cgen_bind_type_input(g, value);
        }
        if (unknown && value->shared_binding && !cgen_module_type_value(value->type))
            fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){euc_binding_%zu->aggregate->value.type, "
                "euc_binding_%zu->aggregate->value.data};\n", id, 2 * index, value->shared_binding, value->shared_binding);
        else if (cgen_structured_type_value(value->type))
            fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data};\n", id, 2 * index, value->id, value->id);
        else fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n",
            id, 2 * index, type, value->id);
        if (cgen_type_value_has_binding(g, value) && (!unknown || module)) {
            if (!value->shared_binding) {
                value->shared_binding = cgen_type_argument_binding(g, value, site);
                value->binding_owner = true;
            }
            fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){&euc_binding_type_%zu, &euc_binding_%zu};\n",
                id, 2 * index + 1, id, value->shared_binding);
        } else fprintf(g->out, "euc_inputs_%zu[%zu] = euc_inputs_%zu[%zu];\n", id, 2 * index + 1, id, 2 * index);
        cgen_bind_type_input(g, value);
    }
    CollectionCapture projections = {.owner = g->current, .out = g->out, .replay = true};
    size_t placeholder = 0, placeholder_type = 0;
    for (size_t i = 0; i < profile.recipe_count; i++) {
        CollectionRecipe *recipe = &profile.recipes[i];
        if (recipe->slot == SIZE_MAX || collection_slot(&profile, recipe->slot)) continue;
        ExpressionType intermediate = cgen_prototype_value_type(g, recipe->syntax);
        if (!collection_recipe_open(g, &profile, recipe->syntax) &&
            collection_frozen_field_projection(g, &profile, recipe->syntax) &&
            (cgen_module_type_value(intermediate) || cgen_contains_owned_values(g, recipe->syntax, OWNED_MODULE_VALUES))) {
            TypeValue value = {.type = intermediate, .argument = recipe->syntax, .id = ++g->serial};
            CollectionCapture *capture = g->collection_capture;
            bool metadata_replay = g->metadata_replay;
            g->collection_capture = &projections; g->metadata_replay = true;
            if (cgen_module_type_value(intermediate)) collection_freeze_module(g, &value, NULL);
            else collection_freeze_aggregate(g, &value, cgen_aggregate_value(g, recipe->syntax));
            g->collection_capture = capture; g->metadata_replay = metadata_replay;
            fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data};\n"
                "euc_inputs_%zu[%zu] = (EucRecordConstant){&euc_binding_type_%zu, &euc_binding_%zu};\n",
                id, 2 * recipe->slot, value.id, value.id, id, 2 * recipe->slot + 1, id, value.shared_binding);
            continue;
        }
        size_t empty = placeholder, type = placeholder_type;
        if (intermediate.kind == TYPE_POINTER) {
            /* New validates this identity before the slot has a value. */
            empty = ++g->serial;
            type = cgen_record_component_type(g, intermediate, false, NULL, site, &emission.types, 0);
            fprintf(g->out, "const EucPointer euc_placeholder_%zu = NULL;\n", empty);
        } else {
            if (!placeholder) {
                placeholder = ++g->serial;
                placeholder_type = cgen_record_component_type(g, (ExpressionType){.kind = TYPE_INTEGER}, false,
                    NULL, site, &emission.types, 0);
                fprintf(g->out, "const int64_t euc_placeholder_%zu = 0;\n", placeholder);
            }
            empty = placeholder; type = placeholder_type;
        }
        fprintf(g->out, "euc_inputs_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_placeholder_%zu};\n"
            "euc_inputs_%zu[%zu] = euc_inputs_%zu[%zu];\n", id, 2 * recipe->slot, type, empty,
            id, 2 * recipe->slot + 1, id, 2 * recipe->slot);
    }
    size_t fallback = collection_domain_type(g, (ExpressionType){.kind = TYPE_INTEGER}, site, &emission.types);
    fprintf(g->out, "(void)euc_rt_%zu;\nEucRecordField euc_domains_%zu[%zu] = {0};\n", fallback, id, count ? count : 1);
    for (size_t slot = 0; slot < count && !g->failed; slot++) {
        CollectionInput *input = collection_slot(&profile, slot);
        CollectionRecipe *recipe = collection_slot_recipe(&profile, slot);
        AstNode *domain = input ? input->domain :
            recipe ? semantic_value_type_syntax(recipe->syntax) : NULL;
        /* A captured constant already has a completed domain, including
         * any bounds supplied by New. Its old syntax may still be open. */
        bool frozen = input && input->captured && !input->open && domain &&
            cgen_structured_type_value(cgen_prototype_value_type(g, domain));
        size_t type = fallback;
        if (!frozen && domain && !collection_recipe_open(g, &profile, domain)) {
            ExpressionType required = cgen_prototype_value_type(g, domain);
            type = collection_domain_type(g, required, domain, &emission.types);
        }
        fprintf(g->out, "euc_domains_%zu[%zu] = (EucRecordField){.name = ", id, slot);
        if (input && input->binding && !input->open) collection_input_key(g, input);
        else fputs("\"\"", g->out);
        if (frozen) fprintf(g->out, ", .type = euc_inputs_%zu[%zu].type};\n", id, 2 * slot);
        else fprintf(g->out, ", .type = &euc_rt_%zu};\n", type);
    }
    size_t context = 0;
    collection_type_domains(g, &profile, arguments, false);
    if (all_known) cgen_type_preconditions(g, syntax);
    if (module) {
        collection_module_arguments(g, module, arguments);
        if (!all_known) module->prepared = false;
        bool transient = g->transient_type_context; g->transient_type_context = true;
        bool open = g->open_type_context; g->open_type_context = !all_known;
        context = cgen_native_module_type(g, module, site);
        g->open_type_context = open;
        g->transient_type_context = transient;
    }
    fprintf(g->out, "EucRecordType euc_definition_%zu = {.definition = &euc_rd_%zu, .alignment = 1, "
        ".environment = euc_inputs_%zu, .environment_count = (size_t)%zu, "
        ".fields = euc_domains_%zu, .field_count = (size_t)%zu};\n"
        "(void)euc_binding_type_%zu;\n", id, id, id, 2 * count, id, count, id);
    if (context) fprintf(g->out, "euc_definition_%zu.element = &euc_rt_%zu;\n", id, context);
    fputs("euc_collection_define(", g->out);
    cgen_variable_address(g, collection);
    if (collection->module) fprintf(g->out, ", &euc_self_%zu->memory", collection->module->id);
    else fprintf(g->out, ", &euc_memory_%zu", g->cleanup->id);
    fprintf(g->out, ", &euc_definition_%zu, ", id);
    cgen_location(g, site->span); fputs(");\n", g->out);
    bool references = projections.bindings || (module && module->shared_contexts);
    for (TypeValue *value = arguments; value; value = value->next) references |= value->shared_binding != 0;
    if (references && !collection->module) {
        size_t hold = ++g->serial;
        fprintf(g->out, "EucSharedBindingHold *euc_context_%zu = (", hold); cgen_variable_address(g, collection);
        fputs(")->definition->context;\n", g->out);
        ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_CONTEXT_HOLD, 0, false);
        if (cleanup) cleanup->context_hold = hold;
    }
    for (TypeValue *value = arguments; value; value = value->next)
        cgen_release_type_binding(g, value);
    for (TypeValue *value = projections.bindings; value; value = value->next)
        cgen_release_type_binding(g, value);
    cgen_restore_call_bindings(g, saved);
    cgen_record_emission_end(g, &emission);
    collection_inputs_dispose(&profile);
}

/* Both positional inputs and keyed captures use the same retained value. */
static void collection_saved_input(Generator *g, Variable *storage, size_t index,
    size_t slot, AstNode *site, bool binding)
{
    fputs(binding ? "euc_collection_argument_binding(" : "euc_collection_argument(", g->out);
    cgen_collection_address(g, storage);
    if (slot) fprintf(g->out, ", euc_slot_%zu, ", slot);
    else fprintf(g->out, ", (size_t)%zu, ", index);
    cgen_location(g, site->span); fputc(')', g->out);
}

/* Evaluate open inputs and their dependent arguments. Known inputs come from
 * the collection definition, even when they do not affect the payload. */
static TypeValue *collection_type_values(Generator *g, AstNode *collection, Variable *storage, AstNode *syntax, AstNode *site, TypeValue *values)
{
    bool reference = values != NULL;
    AstNode *shape = semantic_component_shape(g->context, collection);
    AstNodes nodes = collection_argument_nodes(g, shape);
    CollectionInputs schema = collection_profile(g, shape, &nodes);
    if (!values) {
        AstNodes arguments = collection_object_arguments(g, shape, syntax,
            site->allocation_type ? site->type_arguments : NULL);
        /* Allocation syntax can omit private definition inputs used only by
         * initializer checks. Keep the collection's closed captures too. */
        for (size_t i = 0; i < nodes.count; i++) {
            CollectionInput *input = collection_input(&schema,
                nodes.items[i]->as.declaration.names->symbol);
            if (input && input->captured && !input->open) {
                AstNode *argument = nodes.items[i];
                AstNodes captured = {.items = &argument, .count = 1};
                append_collection_arguments(g, &arguments, &captured);
            }
        }
        values = collection_prepare_values(g, &arguments, g->current, false);
        ast_nodes_dispose(&arguments);
    }
    ast_nodes_dispose(&nodes);
    AstNode *object = semantic_component_shape(g->context, shape->as.type_form.element);
    ModuleNamespace *module = object && object->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, object) : NULL;
    if (module && site->allocation_type) cgen_reset_module_definition(g, module);
    for (TypeValue *value = values; value && !g->failed; value = value->next) {
        if (unknown_input(value->argument)) continue;
        /* Alias actuals precede body inputs. Their exporter must be ready
         * before a dependent body argument reads its structured snapshots. */
        if (module && module->qualifier_namespace && !module->qualifier_namespace->prepared &&
            cgen_module_body_argument(module, value->formal))
            cgen_module_definition_qualifier(g, module);
        CollectionInput *input = collection_input(&schema, value->formal);
        size_t index = input ? input->index : 0;
        bool unknown = input && input->open;
        if (reference && unknown) {
            value->argument = input->argument;
            continue;
        }
        size_t retained = 0;
        Variable *capture = input && input->binding ? cgen_variable(g, input->binding) : NULL;
        bool declaration_key = capture && capture->definition_identity;
        if (input && !unknown && input->binding && value->type.kind != TYPE_POINTER &&
            (declaration_key || (storage->symbol && storage->symbol->kind == SYMBOL_VARIABLE &&
             storage->type.identity == shape))) {
            /* This declaration wrote the same capture keys at definition time.
             * Read its frozen input without evaluating a discarded fallback. */
            retained = ++g->serial;
            fprintf(g->out, "const size_t euc_slot_%zu = euc_record_profile_index((", retained);
            cgen_collection_address(g, storage); fputs(")->definition->type, 0, ", g->out);
            collection_input_key(g, input); fputs(");\n", g->out);
        }
        if (!input || unknown) {
            if (input && value->type.kind == TYPE_POINTER && cgen_checks_enabled(g, site)) {
                Variable *actual_collection = pointer_collection_storage(g, value->argument);
                fputs("euc_collection_require_type_identity(euc_collection_argument(", g->out);
                cgen_collection_address(g, storage); fprintf(g->out, ", (size_t)%zu, ", index);
                cgen_location(g, site->span); fputs(").type->collection, ", g->out);
                collection_identity(g, actual_collection); fputs(", ", g->out);
                cgen_location(g, value->argument->span); fputs(");\n", g->out);
            }
            /* Dependent inputs use the retained definition's projections,
             * not unprepared copies made for the allocation syntax. */
            AstNode *actual = value->argument;
            if (input && input->argument->kind != AST_ACTUAL && module && module->qualifier_namespace &&
                cgen_module_body_argument(module, value->formal)) {
                AstNode *argument = cgen_module_definition_argument(g, module, value->formal);
                value->argument = argument ? argument->as.declaration.value : input->argument;
            }
            cgen_freeze_type_value(g, value, false, false);
            value->argument = actual;
        } else if (!retained && input->binding && !cgen_structured_type_value(value->type) && value->type.kind != TYPE_POINTER) {
            TypeValue local = *value; local.id = ++g->serial; local.argument = input->argument;
            cgen_freeze_type_value(g, &local, false, false);
            size_t slot = ++g->serial;
            fprintf(g->out, "const size_t euc_slot_%zu = euc_record_profile_index((", slot);
            cgen_collection_address(g, storage); fputs(")->definition ? (", g->out);
            cgen_collection_address(g, storage); fputs(")->definition->type : NULL, 0, ", g->out);
            collection_input_key(g, input); fputs(");\n", g->out);
            fprintf(g->out, "const %s euc_t_%zu = euc_slot_%zu == SIZE_MAX ? euc_t_%zu : ",
                cgen_type_value_ctype(g, value), value->id, slot, local.id);
            cgen_record_native_read_begin(g, value->type, value->is_unsigned);
            fputs("euc_collection_argument(", g->out); cgen_collection_address(g, storage);
            fprintf(g->out, ", euc_slot_%zu, ", slot); cgen_location(g, site->span); fputc(')', g->out);
            cgen_record_native_read_end(g, value->type, site); fputs(";\n", g->out);
        } else if (!retained && input->binding && cgen_structured_type_value(value->type)) {
            TypeValue local = *value; local.id = ++g->serial; local.argument = input->argument;
            cgen_freeze_type_value(g, &local, false, false);
            size_t slot = ++g->serial;
            fprintf(g->out, "const size_t euc_slot_%zu = euc_record_profile_index((", slot);
            cgen_collection_address(g, storage); fputs(")->definition ? (", g->out);
            cgen_collection_address(g, storage); fputs(")->definition->type : NULL, 0, ", g->out);
            collection_input_key(g, input); fputs(");\n", g->out);
            fprintf(g->out, "const EucRecordValue euc_t_%zu = euc_slot_%zu == SIZE_MAX ? euc_t_%zu : euc_collection_argument(",
                value->id, slot, local.id);
            cgen_collection_address(g, storage); fprintf(g->out, ", euc_slot_%zu, ", slot);
            cgen_location(g, site->span); fputs(");\n", g->out);
            value->shared_binding = ++g->serial;
            fprintf(g->out, "EucSharedBinding *euc_binding_%zu = euc_slot_%zu == SIZE_MAX ? euc_binding_%zu : euc_collection_argument_binding(",
                value->shared_binding, slot, local.shared_binding);
            cgen_collection_address(g, storage); fprintf(g->out, ", euc_slot_%zu, ", slot);
            cgen_location(g, site->span); fputs(");\n", g->out);
            size_t view = ++g->serial;
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", view, value->id);
            if (cgen_module_type_value(value->type)) value->module = cgen_type_value_module_view(g, value, view);
            else value->aggregate = cgen_described_constant_view(g, value->type, site, view);
            if (local.binding_owner && g->collection_capture) collection_own_binding(g, local.shared_binding);
        } else if (cgen_structured_type_value(value->type)) {
            fprintf(g->out, "const EucRecordValue euc_t_%zu = ", value->id);
            collection_saved_input(g, storage, index, retained, site, false); fputs(";\n", g->out);
            size_t view = ++g->serial;
            fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu;\n", view, value->id);
            if (cgen_module_type_value(value->type)) value->module = cgen_type_value_module_view(g, value, view);
            else value->aggregate = cgen_described_constant_view(g, value->type, site, view);
        } else {
            size_t descriptor = 0;
            if (value->type.kind == TYPE_POINTER) {
                descriptor = value->descriptor = ++g->serial;
                fprintf(g->out, "EucRecordValue euc_field_%zu = euc_collection_argument(", descriptor);
                cgen_collection_address(g, storage); fprintf(g->out, ", (size_t)%zu, ", index);
                cgen_location(g, site->span);
                fprintf(g->out, ");\nconst EucRecordType *euc_type_%zu = euc_field_%zu.type; "
                    "(void)euc_type_%zu;\n", descriptor, descriptor, descriptor);
            }
            cgen_record_native_temporary_begin(g, value->type, value->is_unsigned, value->id);
            if (descriptor) fprintf(g->out, "euc_field_%zu", descriptor);
            else {
                collection_saved_input(g, storage, index, retained, site, false);
            }
            cgen_record_native_read_end(g, value->type, site);
            fputs(";\n", g->out);
        }
        fprintf(g->out, "(void)euc_t_%zu;\n", value->id);
        if (cgen_type_value_has_binding(g, value) && !value->shared_binding) {
            if (!input || unknown) {
                if (!value->shared_binding) {
                    value->shared_binding = cgen_type_argument_binding(g, value, site);
                    value->binding_owner = true;
                }
            } else {
                value->shared_binding = ++g->serial;
                fprintf(g->out, "EucSharedBinding *euc_binding_%zu = ", value->shared_binding);
                collection_saved_input(g, storage, index, retained, site, true);
                fprintf(g->out, "; (void)euc_binding_%zu;\n", value->shared_binding);
            }
        }
        if (value->aggregate) {
            value->aggregate->shared_binding = value->shared_binding;
            value->aggregate->argument_snapshot = true;
        }
        cgen_bind_type_input(g, value);
    }
    collection_inputs_dispose(&schema);
    return values;
}

static void collection_module_arguments(Generator *g, ModuleNamespace *module, TypeValue *values)
{
    CollectionInputs map = collection_inputs(g, NULL, values);
    for (AstNode *argument = module->type->type_arguments; argument && !g->failed; argument = argument->next) {
        CollectionInput *input = collection_input(&map, argument->as.declaration.names->symbol);
        if (input) cgen_bind_type_value(g, cgen_module_argument_symbol(argument), input->value);
    }
    collection_inputs_dispose(&map);
}

TypeValue *cgen_collection_reference_inputs(Generator *g, Variable *storage, AstNode *site)
{
    AstNode *shape = semantic_component_shape(g->context, site);
    TypeValue *values = collection_argument_values(g, shape);
    return collection_type_values(g, site, storage, shape->as.type_form.element, site, values);
}

TypeValue *cgen_collection_inferred_input(Generator *g, Parameter *parameter, Symbol *formal,
    Variable *source, TypeValue *provided)
{
    AstNodes nodes = collection_argument_nodes(g, parameter->type_syntax);
    CollectionInputs required = collection_profile(g, parameter->type_syntax, &nodes);
    ast_nodes_dispose(&nodes);
    nodes = collection_argument_nodes(g, source->type.identity);
    CollectionInputs actual = collection_profile(g, source->type.identity, &nodes);
    CollectionInput *input = collection_input(&required, formal);
    while (provided && input) {
        CollectionInput *candidate = collection_input(&actual, provided->formal);
        if (candidate && candidate->index == input->index) break;
        provided = provided->next;
    }
    CollectionInput *candidate = provided ? collection_input(&actual, provided->formal) : NULL;
    bool found = input && candidate && !candidate->open;
    ast_nodes_dispose(&nodes); collection_inputs_dispose(&required); collection_inputs_dispose(&actual);
    return found ? provided : NULL;
}

/* New resolves module layouts in the retained collection definition.
 * Only applications with unknown inputs require a fresh definition pass. */
static ModuleNamespace *collection_module_context(Generator *g, Variable *storage, AstNode *schema,
    TypeValue *values, ModuleInstance *environment, bool instantiate)
{
    if (!schema || schema->kind != AST_MODULE_TYPE) return NULL;
    ModuleNamespace *module = cgen_module_namespace(g, schema);
    if (!module) return NULL;
    collection_module_arguments(g, module, values);
    if (instantiate) module->prepared = false;
    environment->module = module;
    if (!environment->id) environment->id = ++g->serial;
    fprintf(g->out, "EucModule_%zu *euc_m_%zu = (void *)(", module->id, environment->id);
    cgen_collection_address(g, storage);
    fprintf(g->out, ")->definition->type->element->native_context; (void)euc_m_%zu;\n", environment->id);
    g->allocation_environment = environment;
    return module;
}

/* Describe a closed target without allocating an object or executing defaults.
 * Nested pointer descriptors stop at collection identity, avoiding recursive
 * expansion of linked object types. Open targets need a separate layout rule. */
static size_t closed_object_type(Generator *g, AstNode *collection, AstNode *syntax,
    AstNode *site, TypeValue *values)
{
    cgen_define_type(g, syntax);
    bool describe = g->pointer_converter_types;
    g->pointer_converter_types = false;
    ExpressionType object = semantic_expression_type(g->context, syntax);
    ArrayLayout array = {0};
    size_t result = 0;
    if (object.kind == TYPE_ARRAY) {
        if (!cgen_array_layout(g, object, site, &array)) goto done;
        if (array.dynamic) cgen_runtime_array_bounds(g, &array, site);
    }
    RecordEmission emission = cgen_record_emission_begin(g, true);
    result = cgen_record_component_type(g, object, cgen_storage_unsigned(g, object, syntax),
        object.kind == TYPE_ARRAY ? &array : NULL, syntax, &emission.types, 0);
    if (object.kind == TYPE_ARRAY || cgen_ctype(object)) cgen_type_argument_environment(g, values, result, syntax, &emission.types);
    collection_object_profile(g, collection, values, result, site, &emission.types);
    cgen_record_emission_end(g, &emission);
done:
    g->pointer_converter_types = describe;
    return result;
}

size_t cgen_pointer_object_type(Generator *g, AstNode *collection, Variable *storage, AstNode *site)
{
    AstNode *shape = semantic_component_shape(g->context, collection);
    AstNode *syntax = shape->as.type_form.element;
    AstNode *object_shape = semantic_component_shape(g->context, syntax);
    TypeValue *inputs = collection_argument_values(g, shape);
    for (TypeValue *input = inputs; input; input = input->next)
        if (input->argument->kind == AST_ACTUAL && !strcmp(input->argument->as.text.data, "unknown")) return 0;
    if (object_shape && object_shape->kind == AST_MODULE_TYPE) {
        /* The declaration already captured the complete closed module type,
         * including its immutable bindings. Do not execute that definition
         * again merely to interpret an address. */
        size_t result = ++g->serial;
        fprintf(g->out, "EucRecordType euc_rt_%zu = *((", result);
        cgen_collection_address(g, storage);
        fputs(")->definition->type->element);\n", g->out);
        AstNodes nodes = collection_argument_nodes(g, shape);
        CollectionInputs profile = collection_profile(g, shape, &nodes);
        ast_nodes_dispose(&nodes);
        if (profile.slots) {
            /* The definition stores value/binding pairs. Object profiles use
             * separate value and binding halves. Retain the saved inputs when
             * interpreting an address, without replaying the module recipe. */
            fprintf(g->out, "const EucRecordType *euc_cp_definition_%zu = (", result);
            cgen_collection_address(g, storage);
            fprintf(g->out, ")->definition->type;\nEucRecordConstant euc_cp_%zu[%zu];\n",
                result, 2 * profile.slots);
            for (size_t i = 0; i < profile.slots; i++)
                fprintf(g->out, "euc_cp_%zu[%zu] = euc_cp_definition_%zu->environment[%zu];\n"
                    "euc_cp_%zu[%zu] = euc_cp_definition_%zu->environment[%zu];\n",
                    result, i, result, 2 * i, result, profile.slots + i, result, 2 * i + 1);
            fprintf(g->out, "EucRecordType euc_cp_type_%zu = {.definition = euc_cp_definition_%zu->definition, "
                ".alignment = 1, .environment = euc_cp_%zu, .environment_count = %zu, .argument_count = %zu, "
                ".fields = euc_cp_definition_%zu->fields, .field_count = euc_cp_definition_%zu->field_count};\n"
                "euc_rt_%zu.collection_arguments = &euc_cp_type_%zu;\n",
                result, result, result, 2 * profile.slots, profile.slots, result, result, result, result);
        }
        collection_inputs_dispose(&profile);
        return result;
    }
    CallBinding *bindings = g->call_bindings;
    TypeValue *values = collection_type_values(g, collection, storage, syntax, site, inputs);
    size_t result = closed_object_type(g, collection, syntax, site, values);
    cgen_restore_call_bindings(g, bindings);
    return result;
}

static CollectionInput *family_input(Generator *g, CollectionInputs *inputs, AstNode *node)
{
    CollectionInput *input = collection_node_input(g, inputs, node);
    if (input)
        for (size_t i = 0; i < inputs->count; i++)
            if (inputs->items[i].index == input->index) return &inputs->items[i];
    return input;
}

static bool family_origin(AstNode *a, AstNode *b)
{
    return a && b && a->kind == b->kind && source_same_file(a->span, b->span) &&
        a->span.start.byte_offset == b->span.start.byte_offset;
}

static AstNode *family_formal(Symbol *symbol)
{
    for (AstNode *name = symbol->declaration->as.declaration.names; name; name = name->next)
        if (cgen_module_original_symbol(name->symbol) == symbol) return name;
    return NULL;
}

/* Synthetic closed inputs use their value as a type witness. Compare the
 * completed domain with an explicit formal type, rather than value syntax. */
static AstNode *family_input_domain(Generator *g, CollectionInput *input)
{
    AstNode *syntax = input->domain;
    if (syntax && !semantic_expression_type(g->context, syntax).denotes_type) {
        AstNode *type = semantic_value_type_syntax(syntax);
        if (type) syntax = type;
    }
    return syntax;
}

static bool family_external_constant(AstNode *node)
{
    Symbol *symbol = node->symbol;
    return symbol && symbol->kind == SYMBOL_CONSTANT && symbol->scope &&
        symbol->scope->kind != SCOPE_RECORD && symbol->scope->kind != SCOPE_VARIANT;
}

static size_t family_children(AstNode *node, AstNode **children)
{
    size_t count = ast_children(node, children), kept = 0;
    bool type = node->kind >= AST_ARRAY_TYPE && node->kind <= AST_MODULE_TYPE;
    for (size_t i = 0; i < count; i++)
        if (!type || children[i] != node->as.type_form.name) children[kept++] = children[i];
    return kept;
}

/* Recipe roots are single expressions, even when their source node still
 * belongs to an actual-argument list. Queue siblings only for child lists. */
static AstPairExpansion family_sequence(AstPairs *pending, AstNode *a, AstNode *b)
{
    while (a && b) {
        if (!ast_pairs_push(pending, a, b)) return AST_PAIRS_NO_MEMORY;
        a = a->next; b = b->next;
    }
    return a == b ? AST_PAIRS_READY : AST_PAIRS_DIFFERENT_SHAPE;
}

static AstPairExpansion family_members(AstPairs *pending, AstPairs *initializers, AstNode *a, AstNode *b)
{
    AstNode *an = NULL, *bn = NULL;
    while (a && b) {
        if (a->kind != b->kind || a->flags != b->flags) return AST_PAIRS_DIFFERENT_SHAPE;
        if (a->kind == AST_VAR_DECL || a->kind == AST_CONST_DECL) {
            if (!an) an = a->as.declaration.names;
            if (!bn) bn = b->as.declaration.names;
            if (!an || !bn || strcmp(an->as.text.data, bn->as.text.data)) return AST_PAIRS_DIFFERENT_SHAPE;
            if (!ast_pairs_push(pending, a->as.declaration.type, b->as.declaration.type) ||
                !ast_pairs_push(a->kind == AST_VAR_DECL ? initializers : pending,
                    a->as.declaration.value, b->as.declaration.value) ||
                !ast_pairs_push(pending, a->as.declaration.address, b->as.declaration.address)) return AST_PAIRS_NO_MEMORY;
            an = an->next; bn = bn->next;
            if (!an) a = a->next;
            if (!bn) b = b->next;
        } else if (a->kind == AST_VARIANT) {
            if (!ast_pairs_push(pending, a->as.variant.tag, b->as.variant.tag) ||
                !ast_pairs_push(pending, a->as.variant.default_value, b->as.variant.default_value)) return AST_PAIRS_NO_MEMORY;
            AstPairExpansion step = family_sequence(pending, a->as.variant.arms, b->as.variant.arms);
            if (step != AST_PAIRS_READY) return step;
            a = a->next; b = b->next;
        } else return AST_PAIRS_DIFFERENT_SHAPE;
    }
    return a == b ? AST_PAIRS_READY : AST_PAIRS_DIFFERENT_SHAPE;
}

typedef enum FamilyComparison {
    FAMILY_PATTERN, FAMILY_CONDITION, FAMILY_MANIFEST_DOMAIN, FAMILY_STORED_DOMAIN, FAMILY_DYNAMIC_DOMAIN
} FamilyComparison;

/* Open scalar inputs keep their representation and nominal origin. Their
 * additional transparent ranges are obligations of the eventual New call. */
static bool collection_scalar_domains(Generator *g, AstNode *left, AstNode *right, Scope *scope)
{
    if (semantic_type_identity(left, scope) || semantic_type_identity(right, scope)) return false;
    ExpressionType a = cgen_prototype_value_type(g, left), b = cgen_prototype_value_type(g, right);
    if (a.kind < TYPE_INTEGER || a.kind > TYPE_ENUM || b.kind != a.kind) return false;
    a.range = b.range = NULL;
    return semantic_scalar_type_equality(g->context, a, b) == SCALAR_TYPES_EQUAL;
}

/* Compare expanded type patterns and their structural input slots, preserving
 * domains and repeated-unknown correlations independently of parameter names. */
static bool open_family_equal(Generator *g, AstNode *left, AstNode *right,
    CollectionInputs *required, CollectionInputs *provided, Scope *scope, FamilyComparison mode, bool *remap)
{
    AstPairs pending = {0}, visited = {0}, unknowns = {0}, domains = {0}, initializers = {0};
    bool equal = true, strict = false, expression = mode == FAMILY_CONDITION;
    if (!ast_pairs_push(&pending, left, right)) goto no_memory;
    for (size_t i = 0; !expression && i < required->count; i++) {
        CollectionInput *x = &required->items[i], *y = collection_corresponding_input(provided, x);
        if (!y) continue;
        AstNode *a = family_input_domain(g, x), *b = family_input_domain(g, y);
        bool deferred = mode == FAMILY_PATTERN && x->open && y->open &&
            collection_scalar_domains(g, a, b, scope);
        if ((!deferred && !ast_pairs_push(&domains, a, b)) ||
            (x->open && y->open && !ast_pairs_push(&pending, x->argument, y->argument))) goto no_memory;
    }
    while ((pending.count || domains.count || initializers.count) && equal && !g->failed) {
        if (!pending.count) {
            ast_pairs_dispose(&pending);
            if (domains.count) { pending = domains; domains = (AstPairs){0}; }
            else {
                pending = initializers; initializers = (AstPairs){0};
                /* An initializer may reuse a node compared earlier as a
                 * constant. Its basic expression syntax still needs a check. */
                ast_pairs_dispose(&visited);
                strict = true;
            }
        }
        AstPair pair = pending.items[--pending.count];
        AstNode *a = pair.left, *b = pair.right;
        a = collection_recipe_actual(g, required, a);
        b = collection_recipe_actual(g, provided, b);
        if (!a || !b) { equal = a == b; continue; }
        if (expression && semantic_checking_enabled(a->scope) != semantic_checking_enabled(b->scope)) {
            equal = false; continue;
        }
        if (mode == FAMILY_DYNAMIC_DOMAIN && !strict) {
            ExpressionType at = semantic_expression_type(g->context, a), bt = semantic_expression_type(g->context, b);
            if (!at.denotes_type && !bt.denotes_type && at.kind == bt.kind &&
                at.kind >= TYPE_INTEGER && at.kind <= TYPE_ENUM &&
                (constant_classify(a, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
                 constant_classify(b, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)) continue;
        }
        CollectionInput *x = family_input(g, required, a), *y = family_input(g, provided, b);
        if (x || y) {
            if (x && y) {
                /* Explicit closed actuals compare by their saved values at the
                 * call boundary. Private captures still need a binding map. */
                bool explicit = x->formal->declaration->kind == AST_PARAMETER &&
                    y->formal->declaration->kind == AST_PARAMETER;
                if (!explicit && (x->binding || y->binding) && x->binding != y->binding) {
                    /* A closed explicit parameter can forward the same saved
                     * constant as a private domain capture. */
                    bool shared = !x->open && !y->open &&
                        x->argument->kind == AST_NAME && y->argument->kind == AST_NAME &&
                        cgen_storage_symbol(x->argument->symbol) == cgen_storage_symbol(y->argument->symbol);
                    if (!shared) { equal = false; continue; }
                }
                *remap |= x->index != y->index && !(x->binding && x->binding == y->binding && !x->open && !y->open);
                equal = x->open == y->open;
                if (equal && x->open) {
                    equal = unknown_input(x->argument) == unknown_input(y->argument);
                    if (equal && !unknown_input(x->argument) &&
                        !ast_pairs_push(&pending, x->argument, y->argument)) goto no_memory;
                }
                if (equal && unknown_input(x->argument)) {
                    AstNode *xd = family_formal(x->formal), *yd = family_formal(y->formal);
                    if (!xd || !yd) {
                        cgen_error(g, a, "cannot locate the declaration of an open prototype parameter");
                        break;
                    }
                    bool seen = false;
                    for (size_t i = 0; i < unknowns.count; i++) {
                        AstPair known = unknowns.items[i];
                        if (known.left == xd || known.right == yd) {
                            seen = true;
                            if (known.left != xd || known.right != yd) equal = false;
                        }
                    }
                    if (!seen && !ast_pairs_push(&unknowns, xd, yd)) goto no_memory;
                }
            } else {
                AstNode *av = x ? x->argument : a, *bv = y ? y->argument : b;
                if ((x && (x->open || x->projection) && !unknown_input(av)) ||
                    (y && (y->open || y->projection) && !unknown_input(bv))) {
                    if (!ast_pairs_push(&pending, av, bv)) goto no_memory;
                    continue;
                }
                equal = constant_classify(av, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                    constant_classify(bv, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                    constant_equal(constant_evaluate(av, &g->context->diagnostics),
                        constant_evaluate(bv, &g->context->diagnostics));
            }
            continue;
        }
        if (!expression && (recipe_lazy_operation(a) || recipe_lazy_operation(b) ||
            recipe_scalar_standard(g, a) || recipe_scalar_standard(g, b)) &&
            semantic_checking_enabled(a->scope) != semantic_checking_enabled(b->scope)) {
            equal = false; continue;
        }
        ExpressionType at = semantic_expression_type(g->context, a), bt = semantic_expression_type(g->context, b);
        if (at.denotes_type || bt.denotes_type) {
            if (!at.denotes_type || !bt.denotes_type) { equal = false; continue; }
            Symbol *ai = semantic_type_identity(a, scope), *bi = semantic_type_identity(b, scope);
            if ((ai || bi) && cgen_module_original_symbol(ai) != cgen_module_original_symbol(bi)) {
                equal = false; continue;
            }
            AstNode *shape = semantic_component_shape(g->context, a);
            if (shape) a = shape;
            shape = semantic_component_shape(g->context, b);
            if (shape) b = shape;
        }
        bool scalar_values = mode == FAMILY_MANIFEST_DOMAIN && !at.denotes_type && !bt.denotes_type &&
            at.kind >= TYPE_INTEGER && at.kind <= TYPE_ENUM &&
            semantic_scalar_type_equality(g->context, at, bt) == SCALAR_TYPES_EQUAL;
        /* Projected names can denote one stored constant even when it has
         * no scalar representation. Compare its binding identity. */
        if (recipe_fixed_value_equal(g, a, b)) continue;
        if (!strict && (scalar_values || family_external_constant(a) || family_external_constant(b)) &&
            constant_classify(a, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
            constant_classify(b, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
            equal = constant_equal(constant_evaluate(a, &g->context->diagnostics),
                constant_evaluate(b, &g->context->diagnostics));
            continue;
        }
        if (!strict && (recipe_scalar_standard(g, a) || recipe_scalar_standard(g, b))) {
            equal = recipe_scalar_equal(g, a, b);
            if (!equal) continue;
            bool ad = recipe_scalar_definition(a), bd = recipe_scalar_definition(b);
            if (ad != bd) { equal = false; continue; }
            if (ad) {
                AstNode *ar = recipe_scalar_domain(a), *br = recipe_scalar_domain(b);
                AstPairExpansion args = family_sequence(&pending, ar->as.apply.arguments, br->as.apply.arguments);
                AstPairExpansion checks = family_sequence(&pending, ar->type_preconditions, br->type_preconditions);
                if (args == AST_PAIRS_NO_MEMORY || checks == AST_PAIRS_NO_MEMORY) goto no_memory;
                if (args != AST_PAIRS_READY || checks != AST_PAIRS_READY) { equal = false; continue; }
            }
            AstPairExpansion step = family_sequence(&pending, a->as.apply.arguments, b->as.apply.arguments);
            if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
            if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
            continue;
        }
        if (a->kind != b->kind) { equal = false; continue; }
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i].left == a && visited.items[i].right == b) seen = true;
        if (seen) continue;
        if (!ast_pairs_push(&visited, a, b)) goto no_memory;
        unsigned flags = AST_FLAG_PACKED | AST_FLAG_MACHINE | AST_FLAG_CONST | AST_FLAG_VAR | AST_FLAG_READONLY | AST_FLAG_OTHERWISE;
        if ((a->flags ^ b->flags) & flags) { equal = false; continue; }
        switch (a->kind) {
        case AST_NAME: case AST_SYMBOL:
            equal = a->symbol && b->symbol && a->symbol == b->symbol;
            if (!equal && a->kind == AST_NAME && a->symbol && b->symbol &&
                !family_external_constant(a) && !family_external_constant(b) &&
                (a->symbol->kind == SYMBOL_FIELD || a->symbol->kind == SYMBOL_CONSTANT) &&
                (b->symbol->kind == SYMBOL_FIELD || b->symbol->kind == SYMBOL_CONSTANT))
                equal = !strcmp(a->as.text.data, b->as.text.data);
            if (!equal && a->kind == AST_SYMBOL) equal = !strcmp(a->as.text.data, b->as.text.data);
            break;
        case AST_LITERAL:
            equal = a->as.literal.kind == b->as.literal.kind && a->as.literal.length == b->as.literal.length &&
                !memcmp(a->as.literal.text, b->as.literal.text, a->as.literal.length); break;
        case AST_UNARY: equal = a->as.unary.op == b->as.unary.op; break;
        case AST_BINARY: equal = a->as.binary.op == b->as.binary.op; break;
        case AST_SELECT: equal = !strcmp(a->as.select.field, b->as.select.field); break;
        case AST_RECORD_TYPE: {
            if (!ast_pairs_push(&pending, a->as.type_form.alignment, b->as.type_form.alignment)) goto no_memory;
            AstPairExpansion step = family_members(&pending, &initializers, a->as.type_form.members, b->as.type_form.members);
            if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
            if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
            continue;
        }
        case AST_VARIANT_ARM: {
            AstPairExpansion labels = family_sequence(&pending, a->as.arm.labels, b->as.arm.labels);
            AstPairExpansion members = family_members(&pending, &initializers, a->as.arm.body, b->as.arm.body);
            if (labels == AST_PAIRS_NO_MEMORY || members == AST_PAIRS_NO_MEMORY) goto no_memory;
            if (labels == AST_PAIRS_DIFFERENT_SHAPE || members == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
            continue;
        }
        case AST_MODULE_TYPE:
            equal = family_origin(a, b);
            if (equal && (mode == FAMILY_STORED_DOMAIN || mode == FAMILY_DYNAMIC_DOMAIN)) {
                AstPairExpansion step = family_sequence(&pending, a->type_arguments, b->type_arguments);
                if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
                if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
            }
            if (equal && mode == FAMILY_MANIFEST_DOMAIN) {
                AstNode *x = a->type_arguments, *y = b->type_arguments;
                for (; x && y && equal; x = x->next, y = y->next)
                    equal = constant_equal(
                        constant_evaluate(x->as.declaration.value, &g->context->diagnostics),
                        constant_evaluate(y->as.declaration.value, &g->context->diagnostics));
                equal &= !x && !y;
            }
            continue;
        case AST_ENUMERATION:
            equal = family_origin(a, b); continue;
        case AST_POINTER_TYPE:
            equal = a == b || semantic_pointer_type_equality(g->context,
                semantic_expression_type(g->context, a), semantic_expression_type(g->context, b)) == SCALAR_TYPES_EQUAL;
            continue;
        case AST_ACTUAL: equal = !strcmp(a->as.text.data, b->as.text.data); break;
        default: break;
        }
        if (!equal) continue;
        AstNode *ac[AST_MAX_CHILDREN], *bc[AST_MAX_CHILDREN];
        size_t count = family_children(a, ac);
        if (count != family_children(b, bc)) { equal = false; continue; }
        for (size_t i = 0; i < count; i++) {
            AstPairExpansion step = family_sequence(&pending, ac[i], bc[i]);
            if (step == AST_PAIRS_NO_MEMORY) goto no_memory;
            if (step == AST_PAIRS_DIFFERENT_SHAPE) equal = false;
        }
    }
    ast_pairs_dispose(&pending); ast_pairs_dispose(&visited); ast_pairs_dispose(&unknowns);
    ast_pairs_dispose(&domains); ast_pairs_dispose(&initializers);
    return equal && !g->failed;
no_memory:
    ast_pairs_dispose(&pending); ast_pairs_dispose(&visited); ast_pairs_dispose(&unknowns);
    ast_pairs_dispose(&domains); ast_pairs_dispose(&initializers);
    cgen_error(g, left, "out of memory while comparing open collection object types");
    return false;
}

/* Substitution can clone a grouped domain's syntax while retaining its
 * completed input bindings. Reuse that application only when both the
 * written site and every input binding agree. Independent sites stay separate. */
static bool collection_same_domain_application(Generator *g, CollectionInputs *profile,
    AstNode *left, AstNode *right)
{
    if (!family_origin(left, right)) return false;
    AstNodes a = cgen_type_argument_nodes(g, left), b = cgen_type_argument_nodes(g, right);
    bool equal = a.count == b.count, remap = false;
    for (size_t i = 0; equal && i < a.count; i++) {
        AstNode *x = a.items[i], *y = b.items[i];
        equal = x->as.declaration.names->symbol == y->as.declaration.names->symbol &&
            open_family_equal(g, x->as.declaration.value, y->as.declaration.value,
                profile, profile, left->scope, FAMILY_CONDITION, &remap) && !remap;
    }
    ast_nodes_dispose(&a); ast_nodes_dispose(&b);
    AstNode *x = left->type_preconditions, *y = right->type_preconditions;
    for (; equal && x && y; x = x->next, y = y->next)
        equal = open_family_equal(g, x, y, profile, profile,
            left->scope, FAMILY_CONDITION, &remap) && !remap;
    return equal && !x && !y;
}

static bool collection_recipe_conditions(Generator *g, AstNode *syntax)
{
    NodeChain syntax_chain = {0};
    while (node_chain_visit(&syntax_chain, syntax)) {
        if (syntax->type_preconditions) return true;
        AstNode *name = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
        AstNode *declaration = name->symbol ? name->symbol->declaration : NULL;
        if (declaration && declaration->kind == AST_TYPE_DECL && declaration->type_preconditions) return true;
        AstNode *shape = semantic_component_shape(g->context, syntax);
        if (shape && shape->kind == AST_COLLECTION_TYPE) { syntax = shape->as.type_form.element; continue; }
        syntax = semantic_type_alias_target(name);
    }
    return false;
}

/* Validate closed expressions without transferring a hidden environment.
 * This serves both condition matching and completed conditional results. */
static bool collection_expression_inputs(Generator *g, CollectionInputs *inputs, AstNode *expression)
{
    AstNodes pending = {0}, visited = {0};
    cgen_push_node(g, &pending, expression);
    bool supported = true;
    while (pending.count && supported && !g->failed) {
        AstNode *node = collection_recipe_actual(g, inputs, pending.items[--pending.count]);
        if (!node || !recipe_visit(g, &visited, node)) continue;
        if (!node || collection_node_input(g, inputs, node) || recipe_fixed_root(g, node) ||
            constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) continue;
        if (recipe_profile_call(g, inputs, node) || recipe_function(g, inputs, node) ||
            recipe_set_constructor(g, node) || recipe_scalar_standard(g, node)) {
            AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
            if (callee->kind == AST_SELECT &&
                cgen_module_type_value(cgen_prototype_value_type(g, callee->as.select.base)) &&
                !collection_total_receiver(g, inputs, callee->as.select.base) &&
                !collection_observed_receiver(g, inputs, callee->as.select.base))
                cgen_push_node(g, &pending, callee->as.select.base);
            if (node->kind == AST_APPLY)
                for (AstNode *argument = node->as.apply.arguments; argument; argument = argument->next)
                    cgen_push_node(g, &pending, argument);
            continue;
        }
        if (node->kind != AST_BINARY && !recipe_operation(g, node)) { supported = false; break; }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++)
            for (AstNode *child = children[i]; child; child = child->next)
                cgen_push_node(g, &pending, child);
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return supported && !g->failed;
}

/* Check keys use the same structural input map as the object family. A
 * domain key includes its checked input: equal bounds on two independent
 * inputs are separate checks. Keys never identify language types or values. */
static size_t collection_check_id(Generator *g, AstNode *object, AstNode *pre,
    AstNode *range, AstNode *input)
{
    AstNodes nodes = collection_argument_nodes(g, object);
    CollectionInputs map = collection_profile(g, object, &nodes);
    ast_nodes_dispose(&nodes);
    AstNode *expression = pre ? pre : range;
    size_t id = 0;
    for (CollectionCondition *condition = g->collection_conditions; condition; condition = condition->next) {
        if ((pre != NULL) != (condition->pre != NULL)) continue;
        AstNodes other_nodes = collection_argument_nodes(g, condition->object);
        CollectionInputs other = collection_profile(g, condition->object, &other_nodes);
        ast_nodes_dispose(&other_nodes);
        bool remap = false;
        bool equal = open_family_equal(g, expression, pre ? condition->pre : condition->range,
            &map, &other, expression->scope, FAMILY_CONDITION, &remap) && !remap;
        if (equal && range)
            equal = open_family_equal(g, input, condition->input, &map, &other,
                expression->scope, FAMILY_CONDITION, &remap) && !remap;
        collection_inputs_dispose(&other);
        if (equal) { id = condition->id; break; }
    }
    collection_inputs_dispose(&map);
    if (!id && !g->failed) {
        CollectionCondition *condition = calloc(1, sizeof(*condition));
        if (!condition) cgen_error(g, object, "out of memory while preparing collection check keys");
        else {
            id = ++g->serial;
            *condition = (CollectionCondition){.object = object, .pre = pre, .range = range,
                .input = input, .id = id, .next = g->collection_conditions};
            g->collection_conditions = condition;
        }
    }
    return id;
}

static size_t collection_condition_id(Generator *g, AstNode *object, AstNode *pre)
{
    return collection_check_id(g, object, pre, NULL, NULL);
}

static size_t collection_range_id(Generator *g, AstNode *object, Symbol *formal, AstNode *range)
{
    return collection_check_id(g, object, NULL, range, family_formal(formal));
}

bool cgen_collection_condition_guard(Generator *g, AstNode *pre)
{
    if (!g->collection_condition_object) return false;
    if (!g->collection_validator) {
        if (g->collection_executed_conditions) cgen_push_node(g, g->collection_executed_conditions, pre);
        return false;
    }
    size_t id = collection_condition_id(g, g->collection_condition_object, pre);
    fprintf(g->out, "if (!euc_collection_condition_done(euc_conditions, euc_condition_count, (size_t)%zu)) {\n", id);
    return true;
}

/* The declaration owns the contract, while New supplies its completed input
 * profile. Stored bindings also supply transitive function captures; a helper
 * never borrows the declaring C stack or reconstructs an argument recipe. */
static size_t collection_validator(Generator *g, Variable *collection, AstNode *site)
{
    if (!g->checks) return 0;
    AstNode *syntax = collection->type.identity;
    AstNodes nodes = collection_argument_nodes(g, syntax);
    CollectionInputs profile = collection_profile(g, syntax, &nodes);
    ast_nodes_dispose(&nodes);
    bool needed = collection_recipe_conditions(g, syntax);
    bool open = false;
    for (size_t i = 0; i < profile.count; i++) {
        CollectionInput *input = &profile.items[i];
        ExpressionType domain = cgen_prototype_value_type(g, input->domain);
        open |= input->open;
        needed |= input->open && (domain.range ||
            collection_recipe_conditions(g, input->domain));
    }
    if (!needed || !open) { collection_inputs_dispose(&profile); return 0; }
    FILE *body = tmpfile();
    if (!body) { cgen_error(g, site, "cannot stage a collection declaration contract"); collection_inputs_dispose(&profile); return 0; }
    FILE *out = g->out;
    CleanupScope *cleanup = g->cleanup, scope = {.id = ++g->serial};
    CallBinding *bindings = g->call_bindings;
    AstNode *condition_object = g->collection_condition_object;
    AstNodes *executed = g->collection_executed_conditions;
    bool validator = g->collection_validator, borrowed = g->borrowed_values;
    CollectionCapture *capture = g->collection_capture;
    DefinitionContext definition = g->definition;
    Routine *current = g->current;
    AstNode *operation = g->operation_site;
    bool global = g->global_declarations, replay = g->metadata_replay;
    size_t epoch = g->result_epoch, condition_depth = g->expression_depth;
    size_t id = ++g->serial, descriptor = ++g->serial;
    g->out = body; g->cleanup = &scope; g->call_bindings = NULL;
    g->collection_condition_object = syntax; g->collection_executed_conditions = NULL;
    g->collection_validator = true; g->borrowed_values = true; g->expression_depth = 0;
    g->collection_capture = NULL; g->definition = (DefinitionContext){0}; g->current = NULL;
    g->operation_site = NULL; g->global_declarations = false; g->metadata_replay = false;
    g->result_epoch = ++g->result_generation;
    fprintf(body, "EucRecordValue euc_field_%zu = {.type = euc_object_type};\n"
        "(void)euc_conditions; (void)euc_condition_count; (void)file; (void)line; (void)column;\n", descriptor);
    TypeValue *values = cgen_collection_object_values(g, syntax, descriptor);
    cgen_freeze_type_values(g, values, false);
    cgen_bind_type_values(g, values);
    AstNodes domains = {0};
    for (TypeValue *value = values; value && !g->failed; value = value->next) {
        CollectionInput *input = collection_input(&profile, value->formal);
        if (!input || (!input->open && !input->projection)) continue;
        AstNode *domain_syntax = input->domain;
        ExpressionType domain = cgen_prototype_value_type(g, domain_syntax);
        collection_domain_preconditions(g, &profile, domain_syntax, true, &domains);
        if (domain.range && cgen_checks_enabled(g, value->argument)) {
            size_t key = collection_range_id(g, syntax, value->formal, domain.range);
            fprintf(body, "if (!euc_collection_condition_done(euc_conditions, euc_condition_count, (size_t)%zu)) {\n", key);
            /* The value came from another profile, so its old syntax cannot
             * prove this destination range. Report the actual New site. */
            AstNode check = {.span = {.file_name = cgen_native_callback_location}, .scope = value->argument->scope};
            cgen_check_range(g, domain, value->id, value->is_unsigned, &check);
            fputs("}\n", body);
        }
    }
    ast_nodes_dispose(&domains);
    AstNode *shape = semantic_component_shape(g->context, syntax);
    AstNode *element = shape->as.type_form.element;
    AstNode *object = semantic_component_shape(g->context, element);
    if (object && object->kind == AST_MODULE_TYPE) {
        for (AstNode *pre = object->type_preconditions; pre && !g->failed; pre = pre->next)
            cgen_module_precondition(g, pre);
    } else cgen_type_preconditions(g, element);
    cgen_release_scope(g, &scope, site->span);
    cgen_restore_call_bindings(g, NULL);
    g->call_bindings = bindings;
    g->out = out; g->cleanup = cleanup; g->definition = definition; g->current = current;
    g->operation_site = operation; g->global_declarations = global; g->metadata_replay = replay;
    g->result_epoch = epoch; g->expression_depth = condition_depth;
    g->collection_condition_object = condition_object; g->collection_executed_conditions = executed;
    g->collection_validator = validator; g->borrowed_values = borrowed; g->collection_capture = capture;
    fprintf(g->globals, "static void euc_collection_validate_%zu(const EucRecordType *, const size_t *, size_t, const char *, size_t, size_t);\n", id);
    fprintf(g->globals, "static void euc_collection_validate_%zu(const EucRecordType *euc_object_type, const size_t *euc_conditions, size_t euc_condition_count, const char *file, size_t line, size_t column) {\n", id);
    if (scope.allocated) fprintf(g->globals, "EucMemoryScope euc_memory_%zu = {0};\n", scope.id);
    cgen_copy_output(g, body, g->globals, site);
    fputs("}\n", g->globals);
    fclose(body);
    collection_inputs_dispose(&profile);
    return id;
}

/* Equal syntax cannot prove equal aggregate domains across activations when
 * bounds or stored constants are dynamic. Those cases need runtime checks. */
static bool collection_fixed_pointer_domain(Generator *g, ExpressionType type)
{
    AstNode *collection = semantic_pointer_collection(type);
    Variable *storage = collection && collection->kind == AST_NAME ? cgen_variable(g, collection->symbol) : NULL;
    return collection_fixed_storage(g, storage);
}

/* A global nominal origin with fixed arguments has one type domain.
 * Native adapters retain each value's saved definition context separately. */
static bool collection_static_module_domain(Generator *g, AstNode *shape)
{
    ModuleNamespace *module = cgen_module_namespace(g, shape);
    if (!module) return false;
    AstNode *origin = shape->type_template ? shape->type_template : shape;
    Scope *scope = origin->scope ? origin->scope->parent : NULL;
    while (scope && scope->kind == SCOPE_PROTOTYPE) scope = scope->parent;
    for (Capture *capture = module->environment; capture; capture = capture->next) {
        AstNode *declaration = capture->symbol->declaration;
        if (!declaration || declaration->kind != AST_CONST_DECL ||
            constant_classify(declaration->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)
            return false;
    }
    for (ModuleCapture *capture = module->environment_modules; capture; capture = capture->next)
        if (!recipe_module_definition(g, capture->instance)) return false;
    return scope && (scope->kind == SCOPE_GLOBAL || scope->kind == SCOPE_UNIT) &&
        (!module->definition_key || !module->definition_key->value) &&
        !module->definition_receiver && !module->owner_receiver.instance &&
        !module->environment_receiver.instance &&
        !module->type_captures && !module->receivers &&
        !cgen_contains_owned_values(g, shape, OWNED_FINAL_ACTIONS) &&
        !cgen_contains_owned_values(g, shape, OWNED_COLLECTION_STATE);
}

static bool collection_manifest_domain(Generator *g, AstNode *syntax, Scope *scope)
{
    AstNodes pending = {0}, visited = {0};
    cgen_push_node(g, &pending, syntax);
    bool manifest = true;
    while (pending.count && manifest && !g->failed) {
        AstNode *node = pending.items[--pending.count];
        if (!node) continue;
        AstNode *shape = semantic_component_shape(g->context, node);
        bool module = shape && shape->kind == AST_MODULE_TYPE && collection_static_module_domain(g, shape);
        if (collection_recipe_conditions(g, node) || (!module && semantic_type_identity(node, scope))) {
            manifest = false; break;
        }
        ExpressionType type = semantic_expression_type(g->context, node);
        if (type.range && (constant_classify(type.range->as.range.lower, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
            constant_classify(type.range->as.range.upper, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)) {
            manifest = false; break;
        }
        if (!shape) continue;
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++) seen |= visited.items[i] == shape;
        if (seen) continue;
        cgen_push_node(g, &visited, shape);
        if (shape->flags & AST_FLAG_MACHINE) { manifest = false; break; }
        for (AstNode *argument = shape->type_arguments; argument; argument = argument->next)
            if (constant_classify(argument->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)
                manifest = false;
        if (type.kind == TYPE_ARRAY) {
            cgen_push_node(g, &pending, shape->as.type_form.index);
            cgen_push_node(g, &pending, shape->as.type_form.element);
        } else if (type.kind == TYPE_RECORD) {
            for (AstNode *member = shape->as.type_form.members; member && manifest; member = member->next) {
                if (member->kind != AST_VAR_DECL && member->kind != AST_CONST_DECL) { manifest = false; break; }
                if (member->as.declaration.address || (member->as.declaration.value &&
                    constant_classify(member->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST)) {
                    manifest = false; break;
                }
                cgen_push_node(g, &pending, member->as.declaration.type ? member->as.declaration.type :
                    semantic_value_type_syntax(member->as.declaration.value));
            }
        } else if (type.kind == TYPE_SET) cgen_push_node(g, &pending, shape->as.type_form.element);
        else if (type.kind == TYPE_POINTER) manifest = collection_fixed_pointer_domain(g, type);
        else if (type.kind == TYPE_OTHER) manifest = module;
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited);
    return manifest && !g->failed;
}

/* Representation and nominal domains must correspond at the reference
 * transition. Scalar restrictions can depend on New arguments, and belong
 * to the retained declaration contract instead. */
static bool collection_recipe_domain(Generator *g, CollectionInput *input,
    CollectionRecipe *recipe, Scope *scope, CollectionInputs *required, CollectionInputs *provided, bool *check)
{
    AstNode *syntax = input->domain;
    ExpressionType domain = cgen_prototype_value_type(g, syntax);
    ExpressionType value = cgen_prototype_value_type(g, recipe->syntax);
    bool module = cgen_module_type_value(domain) && cgen_module_type_value(value);
    AstNode *value_syntax = semantic_value_type_syntax(recipe->syntax);
    Symbol *required_identity = semantic_type_identity(syntax, scope);
    Symbol *provided_identity = semantic_type_identity(value_syntax, scope);
    if (!module && cgen_module_original_symbol(required_identity) !=
        cgen_module_original_symbol(provided_identity)) return false;
    if (domain.kind == TYPE_POINTER && value.kind == TYPE_POINTER) {
        if (!semantic_pointer_collection(domain) || !collection_pointer_value(value)) return false;
        ScalarTypeEquality equality = semantic_pointer_type_equality(g->context, domain, value);
        if ((domain.identity && domain.identity == value.identity) || equality == SCALAR_TYPES_EQUAL) return true;
        *check = equality == SCALAR_TYPES_UNKNOWN && !collection_recipe_open(g, required, syntax) &&
            !collection_recipe_open(g, provided, value_syntax);
        return *check;
    }
    if (domain.kind == value.kind &&
        (domain.kind == TYPE_ARRAY || domain.kind == TYPE_RECORD || domain.kind == TYPE_SET || module)) {
        if (domain.kind != TYPE_SET && !collection_structured_projection(g, recipe->syntax)) return false;
        bool native = module || (cgen_contains_owned_values(g, syntax, OWNED_MODULE_VALUES) &&
            cgen_contains_owned_values(g, recipe->syntax, OWNED_MODULE_VALUES));
        bool stored = native || !collection_manifest_domain(g, syntax, scope) ||
            !collection_manifest_domain(g, value_syntax ? value_syntax : value.identity, scope);
        bool remap = false;
        bool equal = open_family_equal(g, syntax, value_syntax ? value_syntax : value.identity,
            required, provided, scope, stored ? FAMILY_STORED_DOMAIN : FAMILY_MANIFEST_DOMAIN, &remap) && !remap;
        if (!equal && stored &&
            !collection_recipe_open(g, required, syntax) &&
            !collection_recipe_open(g, provided, value_syntax ? value_syntax : value.identity)) {
            remap = false;
            *check = open_family_equal(g, syntax, value_syntax ? value_syntax : value.identity,
                required, provided, scope, FAMILY_DYNAMIC_DOMAIN, &remap) && !remap;
            return *check;
        }
        return equal;
    }
    ExpressionType base = domain, source = value;
    base.range = source.range = NULL;
    if (semantic_scalar_type_equality(g->context, base, source) != SCALAR_TYPES_EQUAL) return false;
    return true;
}

static void collection_check_domain(Generator *g, ExprFrame *frame, Variable *actual,
    CollectionInput *input, CollectionRecipe *recipe, size_t slot, bool formal_input)
{
    if (!cgen_checks_enabled(g, frame->actual)) return;
    CallBinding *saved = g->call_bindings;
    DefinitionContext definition = g->definition;
    cgen_bind_call_actuals(g, frame);
    AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
    ModuleInstance *environment = cgen_call_environment(g, frame->callee, callee);
    g->definition = (DefinitionContext){environment, environment};
    if (formal_input) {
        AstNode *formal = frame->parameter->variable->type.identity;
        AstNodes nodes = collection_argument_nodes(g, formal);
        CollectionInputs inputs = collection_profile(g, formal, &nodes);
        TypeValue *values = collection_prepare_values(g, &nodes, g->current, false);
        for (TypeValue *value = values; value && !g->failed; value = value->next) {
            CollectionInput *binding = collection_input(&inputs, value->formal);
            if (binding && !binding->open && value->type.kind >= TYPE_INTEGER && value->type.kind <= TYPE_ENUM &&
                (value->argument->kind == AST_NAME || value->argument->kind == AST_LITERAL)) {
                cgen_freeze_type_value(g, value, false, false);
                cgen_bind_type_input(g, value);
            }
        }
        collection_inputs_dispose(&inputs); ast_nodes_dispose(&nodes);
    }
    AstNode *syntax = formal_input ? input->domain :
        semantic_value_type_syntax(recipe->syntax);
    /* The callee's substituted domain can name snapshots that have no
     * storage in this caller. Bind their recipes before constructing it. */
    cgen_bind_type_argument_recipes(g, frame->callee, syntax);
    AstNodes arguments = collection_argument_nodes(g, syntax);
    for (size_t i = 0; i < arguments.count && !g->failed; i++) {
        AstNode name = *arguments.items[i]->as.declaration.names;
        name.symbol = cgen_module_argument_symbol(arguments.items[i]);
        name.next = NULL;
        cgen_bind_type_argument_recipes(g, frame->callee, &name);
    }
    ast_nodes_dispose(&arguments);
    RecordEmission emission = cgen_record_emission_begin(g, true);
    size_t type = collection_domain_type(g, cgen_prototype_value_type(g, syntax), syntax,
        &emission.types);
    fputs("euc_collection_require_domain(", g->out); cgen_collection_address(g, actual);
    fprintf(g->out, ", (size_t)%zu, &euc_rt_%zu, ", slot, type);
    cgen_location(g, frame->actual->span); fputs(");\n", g->out);
    cgen_record_emission_end(g, &emission);
    g->definition = definition;
    cgen_restore_call_bindings(g, saved);
}

static bool open_collection_reference(Generator *g, ExprFrame *frame, Variable *actual)
{
    AstNode *formal = frame->parameter->variable->type.identity;
    AstNode *provided = actual->type.identity;
    AstNodes required_inputs = collection_argument_nodes(g, formal);
    AstNodes provided_inputs = collection_argument_nodes(g, provided);
    bool open = false;
    for (size_t i = 0; i < required_inputs.count; i++) open |= unknown_input(required_inputs.items[i]->as.declaration.value);
    for (size_t i = 0; i < provided_inputs.count; i++) open |= unknown_input(provided_inputs.items[i]->as.declaration.value);
    if (!open) goto done;
    AstNode *x = semantic_component_shape(g->context, formal->as.type_form.element);
    AstNode *y = semantic_component_shape(g->context, provided->as.type_form.element);
    CollectionInputs map = collection_profile(g, formal, &required_inputs);
    CollectionInputs source = collection_profile(g, provided, &provided_inputs);
    bool tails = map.tail == source.tail && collection_closed_tail(g, &map) && collection_closed_tail(g, &source);
    bool remap = map.slots != source.slots && !tails;
    bool pattern = open_family_equal(g, x, y, &map, &source, frame->actual->scope, FAMILY_PATTERN, &remap);
    bool same = pattern && !remap;
    if (!pattern) remap = false;
    /* Application conditions belong to New, not to the reference transition. */
    for (size_t slot = 0; same && slot < map.slots; slot++) {
        CollectionInput *a = collection_slot(&map, slot), *b = collection_slot(&source, slot);
        if (tails && slot >= map.tail) continue;
        if ((!a && !b) || (a && b)) continue;
        CollectionRecipe *recipe = collection_slot_recipe(a ? &source : &map, slot);
        CollectionInput *input = a ? a : b;
        bool check = false;
        bool supported = recipe && recipe->materializable && (input->open || input->projection) &&
            collection_recipe_domain(g, input, recipe, frame->actual->scope, a ? &map : &source, a ? &source : &map, &check);
        if (supported && check) collection_check_domain(g, frame, actual, input, recipe, slot, a != NULL);
        if (!supported) {
            cgen_error(g, frame->actual, "C generation cannot yet remap this intermediate collection argument domain or preconditions");
            AstNode *name = family_formal(input->formal);
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE,
                name ? name->span : input->formal->declaration->span,
                "intermediate prototype parameter '%s' is declared here", input->formal->name);
            same = false;
        }
    }
    for (size_t i = 0; same && i < map.count; i++) {
        CollectionInput *input = &map.items[i], *supplied = collection_corresponding_input(&source, input);
        CollectionRecipe *recipe = collection_slot_recipe(&source, input->index);
        same = supplied ? input->open == supplied->open :
            (tails && input->binding && !input->open && input->index >= map.tail) ||
            ((input->open || input->projection) && recipe && recipe->materializable);
        if (supplied) input->argument = supplied->argument;
    }
    if (!same) {
        if (!g->failed) cgen_error(g, frame->actual, remap ?
            "C generation cannot yet remap open collection argument layouts" :
            "collection reference requires matching open object definitions and unknown positions");
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, frame->parameter->name->span,
            "collection reference parameter is declared here");
    } else if (cgen_checks_enabled(g, frame->actual)) {
        CallBinding *bindings = g->call_bindings;
        DefinitionContext definition = g->definition;
        AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
        ModuleInstance *environment = cgen_call_environment(g, frame->callee, callee);
        g->definition = (DefinitionContext){environment, environment};
        RecordEmission emission = cgen_record_emission_begin(g, true);
        TypeValue *values = collection_argument_values(g, formal);
        for (TypeValue *value = values; value && !g->failed; value = value->next) {
            CollectionInput *supplied = collection_input(&map, value->formal);
            if (supplied->open) continue;
            if (!collection_corresponding_input(&source, supplied)) {
                cgen_freeze_type_value(g, value, false, false);
                cgen_bind_type_input(g, value);
                continue;
            }
            cgen_freeze_type_value(g, value, false, false);
            ExpressionType type = value->type; type.range = NULL;
            size_t descriptor = cgen_structured_type_value(type) ? 0 :
                cgen_record_component_type(g, type, value->is_unsigned, NULL,
                    frame->parameter->name, &emission.types, 0);
            fputs("euc_collection_require_input((EucRecordConstant){", g->out);
            if (descriptor) fprintf(g->out, "&euc_rt_%zu, &euc_t_%zu", descriptor, value->id);
            else fprintf(g->out, "euc_t_%zu.type, euc_t_%zu.data", value->id, value->id);
            fputs("}, ", g->out); cgen_collection_address(g, actual);
            fputs(", ", g->out);
            CollectionInput *provided_input = collection_corresponding_input(&source, supplied);
            if (provided_input->binding) {
                fputs("euc_record_profile_index((", g->out); cgen_collection_address(g, actual);
                fputs(")->definition->type, 0, ", g->out); collection_input_key(g, provided_input); fputc(')', g->out);
            } else fprintf(g->out, "(size_t)%zu", provided_input->index);
            fputs(", ", g->out); cgen_quoted(g->out, value->formal->name); fputs(", ", g->out);
            cgen_location(g, frame->actual->span); fputs(");\n", g->out);
            cgen_bind_type_input(g, value);
        }
        collection_type_domains(g, &map, values, false);
        for (TypeValue *value = values; value; value = value->next)
            if (!collection_input(&map, value->formal)->open) cgen_release_type_binding(g, value);
        cgen_record_emission_end(g, &emission);
        g->definition = definition;
        cgen_restore_call_bindings(g, bindings);
    }
    collection_inputs_dispose(&map); collection_inputs_dispose(&source);
done:
    ast_nodes_dispose(&required_inputs); ast_nodes_dispose(&provided_inputs);
    return open;
}

void cgen_check_collection_reference(Generator *g, ExprFrame *frame, Variable *actual, ScalarTypeEquality equality)
{
    if (open_collection_reference(g, frame, actual)) return;
    if (equality == SCALAR_TYPES_EQUAL) return;
    if (!cgen_checks_enabled(g, frame->actual)) return;
    AstNode *formal = frame->parameter->variable->type.identity;
    AstNode *syntax = formal->as.type_form.element;
    size_t provided = cgen_pointer_object_type(g, frame->actual, actual, frame->actual);
    CallBinding *saved = g->call_bindings;
    DefinitionContext definition = g->definition;
    AstNode *callee = frame->node->kind == AST_APPLY ? frame->node->as.apply.callee : frame->node;
    ModuleInstance *environment = cgen_call_environment(g, frame->callee, callee);
    g->definition = (DefinitionContext){environment, environment};
    TypeValue *values = collection_argument_values(g, syntax);
    cgen_freeze_type_values(g, values, false);
    cgen_bind_type_values(g, values);
    size_t required = g->failed ? 0 : closed_object_type(g, formal, syntax, frame->parameter->name, values);
    cgen_restore_call_bindings(g, saved);
    g->definition = definition;
    if (!provided || !required || g->failed) {
        if (!g->failed) cgen_error(g, frame->actual, "cannot resolve the collection reference object type");
        return;
    }
    fprintf(g->out, "euc_record_require_type_for(&euc_rt_%zu, &euc_rt_%zu, \"collection reference\", ", required, provided);
    cgen_location(g, frame->actual->span); fputs(");\n", g->out);
}

void cgen_collection_call(Generator *g, AstNode *node)
{
    if (node->kind != AST_APPLY || !node->as.apply.arguments ||
        (node->as.apply.arguments->next && !node->allocation_type)) {
        cgen_error_report(g, node, REPORT_POINTER_COLLECTION_TYPES, "collection operation requires exactly one pointer argument"); return;
    }
    AstNode *callee = node->as.apply.callee, *argument = node->as.apply.arguments;
    AstNode *collection = callee->as.select.base;
    ExpressionType type = semantic_expression_type(g->context, collection);
    Variable *storage = cgen_collection_storage(g, collection);
    if (!storage || g->failed) return;
    cgen_check_pointer_types(g, (ExpressionType){.kind = TYPE_POINTER, .collection = collection},
        collection, semantic_expression_type(g->context, argument), argument, NULL);
    Variable *destination = cgen_scalar_target(g, argument);
    if (!destination) { cgen_error(g, argument, "collection operation requires an addressable pointer variable"); return; }
    if (callee->symbol->standard == STANDARD_COLLECTION_FREE) {
        size_t pointer = cgen_read_storage(g, destination, argument, destination->type, ++g->serial);
        fputs("euc_collection_free_checked(", g->out); cgen_collection_address(g, storage);
        fprintf(g->out, ", euc_t_%zu, %s, ", pointer, cgen_checks_enabled(g, node) ? "true" : "false");
        cgen_location(g, node->span); fputs(");\n", g->out);
        if (destination->runtime_value) {
            fprintf(g->out, "euc_record_pointer_write(euc_field_%zu, NULL, ", destination->runtime_value);
            cgen_location(g, node->span); fputs(");\n", g->out);
        } else { cgen_variable_value(g, destination); fputs(" = NULL;\n", g->out); cgen_set_initialized(g, destination); }
        return;
    }
    AstNode *syntax = node->allocation_type ? node->allocation_type : type.identity->as.type_form.element;
    CollectionCapture capture = collection_capture_begin(g, collection);
    CollectionCapture *previous_capture = g->collection_capture;
    g->collection_capture = &capture;
    CallBinding *saved_types = g->call_bindings;
    AstNodes executed = {0};
    TypeValue *types = collection_type_values(g, collection, storage, syntax, node, NULL);
    ModuleInstance *previous_environment = g->allocation_environment;
    ModuleInstance environment = {.reference = true, .owner = g->current, .id = ++g->serial};
    if (g->failed) goto cleanup;
    AstNode *schema = semantic_component_shape(g->context, type.identity->as.type_form.element);
    if (collection_module_context(g, storage, schema, types, &environment, node->allocation_type != NULL)) syntax = schema;
    AstNode *condition_object = g->collection_condition_object;
    AstNodes *condition_list = g->collection_executed_conditions;
    g->collection_condition_object = collection;
    g->collection_executed_conditions = &executed;
    AstNodes schema_nodes = collection_argument_nodes(g, collection);
    CollectionInputs application = collection_profile(g, collection, &schema_nodes);
    ast_nodes_dispose(&schema_nodes);
    collection_type_domains(g, &application, types, true);
    collection_inputs_dispose(&application);
    cgen_define_type(g, syntax);
    g->collection_condition_object = condition_object;
    g->collection_executed_conditions = condition_list;
    ExpressionType object = semantic_expression_type(g->context, syntax); object.denotes_type = false;
    ArrayLayout array = {0};
    if (object.kind == TYPE_ARRAY && !cgen_array_layout(g, object, syntax, &array)) {
        cgen_error(g, syntax, "C generation does not yet support unresolved collection object layouts"); goto cleanup;
    }
    if (object.kind == TYPE_RECORD) (void)cgen_record_layout(g, object, syntax);
    if (object.kind == TYPE_ARRAY && array.dynamic) cgen_runtime_array_bounds(g, &array, syntax);
    AstNode *module_shape = semantic_component_shape(g->context, syntax);
    ModuleNamespace *module = module_shape && module_shape->kind == AST_MODULE_TYPE ? cgen_module_namespace(g, module_shape) : NULL;
    if (object.kind != TYPE_RECORD && object.kind != TYPE_ARRAY && !module && !cgen_ctype(object)) {
        cgen_error(g, syntax, "C generation does not yet support this collection object type"); goto cleanup;
    }
    RecordEmission emission = cgen_record_emission_begin(g, true);
    bool transient = g->transient_type_context; g->transient_type_context = true;
    size_t descriptor = cgen_record_component_type(g, object, cgen_storage_unsigned(g, object, syntax),
        object.kind == TYPE_ARRAY ? &array : NULL, syntax, &emission.types, 0);
    g->transient_type_context = transient;
    g->allocation_environment = previous_environment;
    if (object.kind == TYPE_ARRAY || cgen_ctype(object)) cgen_type_argument_environment(g, types, descriptor, syntax, &emission.types);
    collection_object_profile(g, collection, types, descriptor, node, &emission.types);
    size_t result = ++g->serial, checks = 0, condition_count = executed.count;
    if (g->checks) {
        checks = ++g->serial;
        fprintf(g->out, "const size_t euc_conditions_%zu[] = {0", checks);
        for (size_t i = 0; i < executed.count; i++)
            fprintf(g->out, ", (size_t)%zu", collection_condition_id(g, collection, executed.items[i]));
        for (TypeValue *value = types; value; value = value->next)
            if (value->type.range && cgen_checks_enabled(g, value->argument)) {
                fprintf(g->out, ", (size_t)%zu", collection_range_id(g, collection, value->formal, value->type.range));
                condition_count++;
            }
        fputs("};\n", g->out);
    }
    fprintf(g->out, "EucPointer euc_t_%zu = euc_collection_new_uninitialized%s(",
        result, checks ? "_contract" : "");
    cgen_collection_address(g, storage);
    fprintf(g->out, ", &euc_rt_%zu, ", descriptor);
    if (checks) fprintf(g->out, "euc_conditions_%zu + 1, (size_t)%zu, ", checks, condition_count);
    cgen_location(g, node->span); fputs(");\n", g->out);
    bool owned_payload = cgen_contains_tracked_pointers(g, syntax);
    if (object.kind == TYPE_RECORD || object.kind == TYPE_ARRAY) {
        AggregateStorage value = {.layout = object.kind == TYPE_ARRAY ? array : cgen_record_storage_layout(g, object, syntax),
            .id = ++g->serial, .owner = g->current, .view = true};
        fprintf(g->out, "%s *euc_a_%zu = euc_t_%zu->value.data; bool *euc_ai_%zu = euc_t_%zu->value.flags;\n"
            "(void)euc_a_%zu; (void)euc_ai_%zu;\n", cgen_native_ctype(g, cgen_array_element_type(g, &value.layout), value.layout.is_unsigned),
            value.id, result, value.id, result, value.id, value.id);
        value.record_type = value.runtime_value = value.id;
        fprintf(g->out, "EucRecordValue euc_field_%zu = euc_t_%zu->value; const EucRecordType *euc_type_%zu = euc_field_%zu.type; (void)euc_type_%zu;\n",
            value.id, result, value.id, value.id, value.id);
        bool borrowed = g->borrowed_values; g->borrowed_values = !owned_payload;
        cgen_value_initialize(g, cgen_aggregate_place(g, &value));
        g->borrowed_values = borrowed;
    }
    if (module) {
        fprintf(g->out, "euc_record_value_initialize(euc_t_%zu->value, ", result);
        cgen_location(g, node->span); fputs(");\n", g->out);
    }
    if (!owned_payload) {
        fprintf(g->out, "euc_collection_value_retain_checked(euc_t_%zu->value, ", result);
        cgen_reference_checking(g, node); fputs(", ", g->out);
        cgen_location(g, node->span); fputs(");\n", g->out);
    }
    cgen_record_emission_end(g, &emission);
    if (!g->failed) cgen_value_copy(g, cgen_native_place(g, destination), (ValueOperand){.temporary = result, .site = node});
cleanup:
    ast_nodes_dispose(&executed);
    for (TypeValue *binding = capture.bindings; binding; binding = binding->next)
        cgen_release_type_binding(g, binding);
    g->collection_capture = previous_capture;
    free(capture.calls);
    g->allocation_environment = previous_environment;
    for (TypeValue *value = types; value; value = value->next)
        cgen_release_type_binding(g, value);
    cgen_restore_call_bindings(g, saved_types);
}
