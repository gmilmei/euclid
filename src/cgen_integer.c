#include "cgen_integer.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_routines.h"
#include "cgen_modules.h"
#include "cgen_definitions.h"
#include "scalar_standard.h"
#include "type_access.h"
#include "node_chain.h"
#include <stdlib.h>

/* A representation proof must not evaluate an operand from a lazy branch. */
static ConstantValue known_value(Generator *g, AstNode *node)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, node)) {
        if (node->constant_state == 2) return node->constant;
        if (node->kind == AST_LITERAL) return constant_evaluate(node, &g->context->diagnostics);
        Symbol *symbol = node->kind == AST_NAME ? node->symbol : NULL;
        AstNode *declaration = symbol ? symbol->declaration : NULL;
        if (!symbol || symbol->kind != SYMBOL_CONSTANT || !declaration || declaration->kind != AST_CONST_DECL) break;
        node = declaration->as.declaration.value;
    }
    return (ConstantValue){0};
}

static bool nonnegative(Generator *g, AstNode *node)
{
    ConstantValue value = known_value(g, node);
    if (value.kind == CONSTANT_INTEGER) return !value.negative;
    ExpressionType type = semantic_expression_type(g->context, node);
    if (type.range) {
        value = known_value(g, type.range->as.range.lower);
        if (value.kind == CONSTANT_INTEGER) return !value.negative;
    }
    AstNode *callee = scalar_standard_callee(node);
    return callee && (scalar_standard_operation(callee->symbol) == EUC_SCALAR_ABS ||
        scalar_standard_operation(callee->symbol) == EUC_SCALAR_ORD);
}

/* Extended operands are a language property, not the chosen carrier of an
 * earlier product. In particular, a small unsigned product may enter a
 * signed sum without making that sum an extended-range operation. */
static bool extended_operand(Generator *g, AstNode *node)
{
    NodeStack pending = {0};
    bool extended = false;
    cgen_push_node(g, &pending, node);
    while (pending.count && !extended && !g->failed) {
        AstNode *value = pending.items[--pending.count];
        if (value->kind == AST_BINARY) {
            if (value->as.binary.op == AST_ADD || value->as.binary.op == AST_SUBTRACT) {
                cgen_push_node(g, &pending, value->as.binary.left);
                cgen_push_node(g, &pending, value->as.binary.right);
            }
            continue;
        }
        ExpressionType type = semantic_expression_type(g->context, value);
        if (type.range) extended = cgen_storage_unsigned(g, type, value);
        else extended = cgen_unsigned_constant(known_value(g, value));
    }
    ast_nodes_dispose(&pending);
    return extended;
}

bool cgen_integer_result_unsigned(Generator *g, AstNode *node, bool left, bool right)
{
    AstOperator op = node->as.binary.op;
    if (op == AST_ADD || op == AST_SUBTRACT) {
        if (!left && !right) return false;
        if (extended_operand(g, node->as.binary.left) || extended_operand(g, node->as.binary.right)) return true;
        if (op == AST_ADD) return (left && right) ||
            nonnegative(g, left ? node->as.binary.right : node->as.binary.left);
        ConstantValue zero = known_value(g, node->as.binary.right);
        return left && zero.kind == CONSTANT_INTEGER && !zero.magnitude;
    }
    if (left == right) return left;
    /* The remainder follows its dividend. Its carrier does not make it an
     * extended operand in a later sum or difference. */
    if (op == AST_MODULO) return left || nonnegative(g, node->as.binary.left);
    return nonnegative(g, left ? node->as.binary.right : node->as.binary.left);
}

/* Integer constants have no fixed representation. A native routine entry
 * selects signed or unsigned words from the actual constant bindings. */
bool cgen_integer_parameter(const Parameter *parameter)
{
    Variable *value = parameter->variable;
    return value && !value->reference && value->type.kind == TYPE_INTEGER && !value->type.range;
}

static void append(Generator *g, IntegerRepresentation ***tail, Variable *value, bool is_unsigned, AstNode *site)
{
    IntegerRepresentation *entry = malloc(sizeof(*entry));
    if (!entry) { cgen_error(g, site, "out of memory while specializing Integer inputs"); return; }
    *entry = (IntegerRepresentation){.variable = value, .is_unsigned = is_unsigned};
    **tail = entry; *tail = &entry->next;
}

IntegerRepresentation *cgen_integer_arguments(Generator *g, Routine *routine, Argument *arguments, AstNode *site)
{
    IntegerRepresentation *values = NULL, **tail = &values;
    size_t index = 0;
    for (Parameter *p = routine->parameters; p && !g->failed; p = p->next, index++) {
        if (cgen_integer_parameter(p)) append(g, &tail, p->variable, arguments && arguments[index].is_unsigned, site);
        for (TypeValue *t = p->array ? p->array->types : p->types; t; t = t->next) {
            if (!t->implicit || t->type.kind != TYPE_INTEGER || t->type.range) continue;
            TypeValue *actual = arguments ? arguments[index].types : NULL;
            while (actual && cgen_module_original_symbol(actual->formal) != cgen_module_original_symbol(t->formal)) actual = actual->next;
            append(g, &tail, t->implicit, actual && actual->is_unsigned, site);
        }
    }
    for (Capture *c = routine->captures; c && !g->failed; c = c->next) {
        if (c->place.kind != VALUE_NATIVE) continue;
        Variable *value = c->place.storage.scalar;
        Variable *actual = cgen_variable(g, c->symbol);
        /* Specializations outlive temporary initializer environment views. */
        if (value && value->type.kind == TYPE_INTEGER && !value->type.range)
            append(g, &tail, value, actual ? actual->is_unsigned : value->is_unsigned, site);
    }
    return values;
}

bool cgen_same_integer_arguments(IntegerRepresentation *a, IntegerRepresentation *b)
{
    for (; a && b; a = a->next, b = b->next)
        if (a->variable != b->variable || a->is_unsigned != b->is_unsigned) return false;
    return !a && !b;
}

void cgen_free_integer_arguments(IntegerRepresentation *values)
{
    while (values) { IntegerRepresentation *next = values->next; free(values); values = next; }
}

/* Written function result recipes refer to formal names. Bind only their
 * representation while inspecting them; no argument expression is run. */
static Variable *recipe_context(Generator *g, AstNode *syntax)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        AstNode *receiver = cgen_type_component_receiver(syntax, "ItsType");
        if (receiver) return cgen_variable(g, receiver->symbol);
        AstNode *domain = scalar_standard_domain_receiver(syntax);
        if (domain) { syntax = domain; continue; }
        AstNode *callee = syntax->kind == AST_APPLY ? syntax->as.apply.callee : syntax;
        Symbol *symbol = callee->symbol;
        if (!symbol) return NULL;
        if (symbol->kind == SYMBOL_FUNCTION) {
            Routine *routine = cgen_routine(g, symbol);
            AstNode *actual = syntax->kind == AST_APPLY ? syntax->as.apply.arguments : NULL;
            for (Parameter *p = routine ? routine->parameters : NULL; p && actual; p = p->next, actual = actual->next) {
                if (!cgen_integer_parameter(p)) continue;
                bool is_unsigned = cgen_expression_unsigned(g, actual);
                CallBinding *binding = calloc(1, sizeof(*binding));
                if (!binding) { cgen_error(g, syntax, "out of memory while inspecting an Integer result recipe"); return NULL; }
                *binding = (CallBinding){.symbol = p->name->symbol, .is_unsigned = is_unsigned, .next = g->call_bindings};
                g->call_bindings = binding;
            }
            return NULL;
        }
        Variable *stored = cgen_variable(g, symbol);
        if (stored && stored->binding_bounds) return stored;
        AstNode *declaration = symbol->declaration;
        if (declaration && declaration->kind == AST_CONST_DECL && !declaration->as.declaration.type)
            syntax = declaration->as.declaration.value;
        else return NULL;
    }
    return NULL;
}

bool cgen_integer_profile(Generator *g, Variable *value, AstNode *syntax)
{
    ScalarBindingBounds *profile = value->binding_bounds;
    if (!profile || !profile->value_profile) return false;
    bool changed = false;
    CallBinding *bindings = g->call_bindings;
    Variable *source = recipe_context(g, syntax);
    for (TypeValue *t = profile->types; t && !g->failed; t = t->next) {
        if (t->type.kind != TYPE_INTEGER || t->type.range || t->profile_binding) continue;
        TypeValue *input = source && source->binding_bounds ? source->binding_bounds->types : NULL;
        while (input && cgen_module_original_symbol(input->formal) != cgen_module_original_symbol(t->formal)) input = input->next;
        bool is_unsigned = input ? input->is_unsigned : cgen_expression_unsigned(g, t->argument);
        changed |= t->is_unsigned != is_unsigned || t->implicit->is_unsigned != is_unsigned;
        t->is_unsigned = is_unsigned;
        t->implicit->is_unsigned = t->is_unsigned;
    }
    if (value->type.range) {
        AstNode *bounds[] = {value->type.range->as.range.lower, value->type.range->as.range.upper};
        for (size_t i = 0; i < 2; i++) {
            if (!profile->values[i]) continue;
            bool is_unsigned = source && source->binding_bounds && source->binding_bounds->values[i] ?
                source->binding_bounds->values[i]->is_unsigned : cgen_expression_unsigned(g, bounds[i]);
            changed |= profile->values[i]->is_unsigned != is_unsigned;
            profile->values[i]->is_unsigned = is_unsigned;
        }
        bool is_unsigned = source ? source->is_unsigned : cgen_storage_unsigned(g, value->type, syntax);
        changed |= value->is_unsigned != is_unsigned;
        value->is_unsigned = is_unsigned;
    }
    cgen_restore_call_bindings(g, bindings);
    return changed;
}

typedef struct IntegerSave {
    bool *value, previous;
    struct IntegerSave *next;
} IntegerSave;

static void remember(Generator *g, IntegerScope *scope, bool *value)
{
    for (IntegerSave *s = scope->values; s; s = s->next) if (s->value == value) return;
    IntegerSave *save = malloc(sizeof(*save));
    if (!save) { cgen_error(g, g->context->program, "out of memory while retaining Integer representations"); return; }
    *save = (IntegerSave){value, *value, scope->values}; scope->values = save;
}

static bool input_cell(IntegerRepresentation *arguments, Variable *value)
{
    for (; arguments; arguments = arguments->next) if (arguments->variable == value) return true;
    return false;
}

IntegerScope cgen_integer_enter(Generator *g, Routine *routine, IntegerRepresentation *arguments)
{
    IntegerScope scope = {0};
    size_t count = 0;
    remember(g, &scope, &routine->result_unsigned);
    for (Variable *v = g->variables; v; v = v->next)
        if (v->owner == routine) { remember(g, &scope, &v->is_unsigned); count++; }
    for (TypeValue *t = g->type_values; t; t = t->next_allocated)
        if (t->implicit && (t->implicit->owner == routine || input_cell(arguments, t->implicit)))
            remember(g, &scope, &t->is_unsigned);
    for (IntegerRepresentation *entry = arguments; entry; entry = entry->next) {
        remember(g, &scope, &entry->variable->is_unsigned);
        entry->variable->is_unsigned = entry->is_unsigned;
    }
    for (TypeValue *t = g->type_values; t; t = t->next_allocated)
        if (t->implicit && (t->implicit->owner == routine || input_cell(arguments, t->implicit)))
            t->is_unsigned = t->implicit->is_unsigned;
    /* Prepared locals may depend on earlier constants. Their declaration
     * graph is acyclic; propagate native domains without evaluating values. */
    for (size_t pass = 0; pass <= count && !g->failed; pass++) {
        bool changed = false;
        for (Variable *v = g->variables; v; v = v->next) {
            if (v->owner != routine || !v->symbol) continue;
            AstNode *d = v->symbol->declaration;
            if (!d) continue;
            bool previous = v->is_unsigned;
            if (d->kind == AST_CONST_DECL && d->as.declaration.value && cgen_inferred_constant_representation(g, d))
                v->is_unsigned = cgen_expression_unsigned(g, d->as.declaration.value);
            if (d->kind == AST_FOR) v->is_unsigned = cgen_for_unsigned(g, d);
            if (v->binding_bounds && v->binding_bounds->value_profile) {
                AstNode *syntax = semantic_declaration_type_syntax(d);
                changed |= cgen_integer_profile(g, v, syntax);
            }
            changed |= previous != v->is_unsigned;
        }
        if (!changed) break;
    }
    if (routine->result) routine->result_unsigned = routine->result->is_unsigned;
    return scope;
}

void cgen_integer_leave(IntegerScope scope)
{
    while (scope.values) {
        IntegerSave *save = scope.values;
        *save->value = save->previous; scope.values = save->next; free(save);
    }
}
