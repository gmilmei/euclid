#include "cgen_bound_objects.h"
#include "cgen_collections.h"
#include "cgen_modules.h"
#include "cgen_module_frames.h"
#include "cgen_routines.h"
#include "cgen_values.h"
#include "node_chain.h"
#include <stdlib.h>

/* A borrowed counter address adds no language reference. The ordinary binding
 * owns the object; its metadata uses the existing scalar capture/frame ABI. */
struct BoundCounter {
    Symbol *alias;
    Symbol symbol;
    AstNode name, declaration;
    Variable *slot;
    BoundCounter *next;
};

struct BoundCounterUse {
    AstNode *property;
    AstNode expression;
    BoundCounterUse *next;
};

static BoundCounter *find_counter(Generator *g, Symbol *alias)
{
    for (BoundCounter *c = g->bound_counters; c; c = c->next)
        if (c->alias == alias) return c;
    return NULL;
}

/* Walk storage projections and earlier bindings without replaying their
 * expressions. A component borrows its containing dynamic object's life. */
static AstNode *binding_source(AstNode *value)
{
    AstNode *decl = value->symbol ? value->symbol->declaration : NULL;
    if (decl && (decl->kind == AST_BINDING ||
        (decl->kind == AST_DISCRIMINANT && (decl->flags & AST_FLAG_BOUND))))
        return decl->as.binding.value;
    if (value->kind == AST_SELECT) return value->as.select.base;
    if (value->kind == AST_APPLY) return value->as.apply.callee;
    return NULL;
}

static bool indirect_object_binding(Generator *g, AstNode *binding)
{
    AstNode *value = binding->as.binding.value;
    if (cgen_collection_binding_root(g, value)) return false;
    NodeChain chain = {0};
    while (value && node_chain_visit(&chain, value)) {
        if (cgen_collection_access_node(g, value)) {
            AstNode *pointer = value->kind == AST_DEREFERENCE ?
                value->as.dereference.operand : value->as.apply.arguments;
            return cgen_tracked_pointer(g, semantic_expression_type(g->context, pointer));
        }
        value = binding_source(value);
    }
    return false;
}

static BoundCounter *prepare_counter(Generator *g, AstNode *value)
{
    BoundCounter *first = NULL;
    NodeChain chain = {0};
    while (value && !cgen_collection_access_node(g, value) && node_chain_visit(&chain, value)) {
        AstNode *decl = value->symbol ? value->symbol->declaration : NULL;
        if (!decl || (decl->kind != AST_BINDING && decl->kind != AST_DISCRIMINANT)) {
            value = binding_source(value);
            continue;
        }
        BoundCounter *c = find_counter(g, value->symbol);
        if (c) return first ? first : c;
        c = calloc(1, sizeof(*c));
        Variable *slot = calloc(1, sizeof(*slot));
        if (!c || !slot) {
            free(c); free(slot); cgen_error(g, value, "out of memory while preparing a bound object counter"); return NULL;
        }
        c->alias = value->symbol;
        c->symbol = (Symbol){.name = "bound object counter", .length = 20,
            .kind = SYMBOL_VARIABLE, .scope = c->alias->scope, .span = value->span,
            .declaration = &c->declaration, .definition = &c->declaration};
        /* Separate metadata role, shared across expansions of one binding. */
        for (BoundCounter *prior = g->bound_counters; prior; prior = prior->next)
            if (cgen_module_original_symbol(prior->alias) == cgen_module_original_symbol(c->alias)) {
                c->symbol.type_formal = prior->symbol.type_formal ? prior->symbol.type_formal : &prior->symbol;
                break;
            }
        AstNode type = {.kind = AST_NAME, .symbol = (Symbol *)scope_find_local(g->context->predefined, "UnsignedInt", 11)};
        ExpressionType scalar = semantic_expression_type(g->context, &type); scalar.denotes_type = false;
        c->name = (AstNode){.kind = AST_NAME, .symbol = &c->symbol, .scope = c->alias->scope,
            .span = value->span, .expression_type = scalar, .expression_type_state = 2};
        c->declaration = (AstNode){.kind = AST_VAR_DECL, .scope = c->alias->scope, .span = value->span,
            .as.declaration = {.names = &c->name}};
        ModuleNamespace *module = c->alias->scope->kind == SCOPE_MODULE ? cgen_enclosing_module(g, c->alias->scope) : NULL;
        *slot = (Variable){.symbol = &c->symbol, .type = scalar, .id = ++g->serial,
            .is_unsigned = true, .reference = true, .readonly = true, .initialized = true,
            .captured = true, .global = module != NULL, .module = module,
            .owner = cgen_storage_owner(g, c->alias), .next = g->variables};
        c->slot = slot; g->variables = slot;
        c->next = g->bound_counters; g->bound_counters = c;
        if (module && indirect_object_binding(g, decl))
            (void)cgen_prepare_module_binding_owner(g, module, decl, decl, c->alias);
        if (!first) first = c;
        value = c->alias->declaration->as.binding.value;
    }
    return first;
}

static void prepare_use(Generator *g, AstNode *site, AstNode *value)
{
    if (cgen_bound_counter_expression(g, site)) return;
    BoundCounter *c = prepare_counter(g, value);
    if (!c) return;
    NodeChain chain = {0};
    while (value && value->symbol != c->alias && node_chain_visit(&chain, value))
        value = binding_source(value);
    if (!value) { cgen_error(g, site, "cannot locate a bound counter receiver"); return; }
    BoundCounterUse *use = calloc(1, sizeof(*use));
    if (!use) { cgen_error(g, site, "out of memory while preparing a bound counter use"); return; }
    use->property = site;
    use->expression = value->kind == AST_SELECT ? *value : c->name;
    use->expression.symbol = &c->symbol;
    use->expression.member_policy = NULL;
    if (use->expression.kind == AST_SELECT) {
        use->expression.as.select.field = c->symbol.name;
        use->expression.as.select.length = c->symbol.length;
    }
    use->expression.expression_type = c->slot->type;
    use->expression.expression_type_state = 2;
    use->expression.next = NULL;
    use->next = g->bound_counter_uses; g->bound_counter_uses = use;
}

void cgen_prepare_bound_counters(Generator *g)
{
    NodeStack nodes = {0};
    for (Routine *r = g->routines; r; r = r->next)
        cgen_push_node(g, &nodes, r->symbol->definition->as.declaration.body);
    for (ModuleNamespace *m = g->modules; m; m = m->next)
        cgen_push_node(g, &nodes, m->type->as.type_form.members);
    while (nodes.count && !g->failed) {
        AstNode *node = nodes.items[--nodes.count];
        cgen_push_node(g, &nodes, node->next);
        if (node->kind == AST_MODULE_TYPE) continue;
        cgen_push_children(g, &nodes, node);
        AstNode *binding = node->kind == AST_BINDING ? node :
            node->kind == AST_CASE_ARM ? node->as.arm.discriminant : NULL;
        if (binding && (binding->kind == AST_BINDING || (binding->flags & AST_FLAG_BOUND)) &&
            indirect_object_binding(g, binding)) {
            (void)prepare_counter(g, binding->as.binding.name);
            prepare_use(g, node, binding->as.binding.value);
        }
        if (node->kind != AST_SELECT || !node->symbol || node->symbol->standard != STANDARD_COLLECTION_REF_COUNT ||
            cgen_collection_access_node(g, node->as.select.base) || cgen_bound_counter_expression(g, node)) continue;
        prepare_use(g, node, node->as.select.base);
    }
    ast_nodes_dispose(&nodes);
    if (!g->bound_counters) return;
    /* The metadata role belongs to the module ABI, even when only a formal
     * receiver queries it. Constructors of every expansion initialize it. */
    for (ModuleNamespace *m = g->modules; m; m = m->next) {
        cgen_push_node(g, &nodes, m->type->as.type_form.members);
        while (nodes.count && !g->failed) {
            AstNode *binding = nodes.items[--nodes.count];
            cgen_push_node(g, &nodes, binding->next);
            if (binding->kind == AST_MODULE_TYPE) continue;
            cgen_push_children(g, &nodes, binding);
            if (binding->kind != AST_BINDING || binding->scope != m->type->scope ||
                !semantic_dynamic_variable(g->context, binding->as.binding.value)) continue;
            Symbol *alias = binding->as.binding.name->symbol;
            for (BoundCounter *known = g->bound_counters; known; known = known->next)
                if (cgen_module_original_symbol(alias) == cgen_module_original_symbol(known->alias)) {
                    (void)prepare_counter(g, binding->as.binding.name);
                    break;
                }
        }
    }
    ast_nodes_dispose(&nodes);
}

AstNode *cgen_bound_counter_expression(Generator *g, AstNode *property)
{
    for (BoundCounterUse *use = g->bound_counter_uses; use; use = use->next)
        if (use->property == property) return &use->expression;
    return NULL;
}

void cgen_bound_counter_begin(Generator *g, AstNode *binding)
{
    g->binding_counter = find_counter(g, binding->as.binding.name->symbol);
}

static void counter_target(Generator *g, BoundCounter *counter)
{
    if (counter->slot->module) cgen_module_field(g, counter->slot, "euc_v");
    else fprintf(g->out, "euc_v_%zu", counter->slot->id);
}

void cgen_bound_counter_object(Generator *g, AstNode *object, size_t pointer)
{
    if (g->binding_counter) {
        counter_target(g, g->binding_counter);
        fprintf(g->out, " = &euc_t_%zu->references;\n", pointer);
        g->binding_counter = NULL;
    }
    /* Arm discriminants share the selector's one frozen object access. */
    for (BoundCounter *c = g->bound_counters; c; c = c->next) {
        AstNode *binding = c->alias->declaration;
        if (binding->kind != AST_DISCRIMINANT || binding->as.binding.value != object) continue;
        counter_target(g, c);
        fprintf(g->out, " = &euc_t_%zu->references;\n", pointer);
    }
}

void cgen_bound_counter_bind(Generator *g, AstNode *binding, ReferencePlace place)
{
    BoundCounter *counter = g->binding_counter;
    if (!counter) return;
    BoundCounter *source = NULL;
    NodeChain chain = {0};
    for (AstNode *value = binding->as.binding.value; value && node_chain_visit(&chain, value);
         value = binding_source(value)) {
        source = find_counter(g, value->symbol);
        if (source) break;
    }
    if (!source) { cgen_error(g, binding, "cannot locate the frozen bound object counter"); return; }
    Variable slot = *source->slot;
    if (slot.module) {
        slot.receiver = place.module ? place.module->receiver :
            place.native.kind == VALUE_AGGREGATE ? place.native.storage.aggregate->value_owner : place.native.storage.scalar->receiver;
        while (slot.receiver && !cgen_module_frame_equal(slot.module, slot.receiver->module))
            slot.receiver = slot.receiver->receiver;
    }
    counter_target(g, counter); fputs(" = ", g->out);
    cgen_variable_address(g, &slot); fputs(";\n", g->out);
    size_t token = ++g->serial;
    fprintf(g->out, "EucPointer euc_t_%zu = euc_collection_counter_object(", token);
    counter_target(g, counter); fputs(");\n", g->out);
    if (g->binding_owner) {
        ModuleBindingOwner *owner = g->binding_owner;
        fprintf(g->out, "euc_collection_pointer_store_checked((EucRecordValue){.data = &euc_self_%zu->bound_object_%zu, .initialized = true}, euc_t_%zu, NULL, ",
            owner->module->id, owner->id, token);
    } else {
        fprintf(g->out, "euc_collection_retain_checked(euc_t_%zu, ", token);
        cgen_pointer_cleanup(g, NULL, token, false);
    }
    cgen_reference_checking(g, binding); fputs(", ", g->out);
    cgen_location(g, binding->span); fputs(");\n", g->out);
    g->binding_counter = NULL;
}

void cgen_bound_counter_case(Generator *g, AstNode *binding, AggregateStorage *source)
{
    if (!(binding->flags & AST_FLAG_BOUND) ||
        cgen_collection_access_node(g, binding->as.binding.value)) return;
    cgen_bound_counter_begin(g, binding);
    cgen_bound_counter_bind(g, binding, (ReferencePlace){.native = cgen_aggregate_place(g, source)});
}

void cgen_bound_counters_dispose(Generator *g)
{
    while (g->bound_counter_uses) {
        BoundCounterUse *next = g->bound_counter_uses->next;
        free(g->bound_counter_uses); g->bound_counter_uses = next;
    }
    while (g->bound_counters) {
        BoundCounter *next = g->bound_counters->next;
        free(g->bound_counters); g->bound_counters = next;
    }
}
