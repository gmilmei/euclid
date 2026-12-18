#include "semantic.h"
#include "node_chain.h"
#include "ast_nodes.h"
#include "type_access.h"
#include <string.h>

AstNode *semantic_pointer_collection(ExpressionType type)
{
    return type.kind == TYPE_POINTER ? (type.collection ? type.collection :
        type.identity ? type.identity->as.type_form.element : NULL) : NULL;
}

/* Follow the written value/type path to the instance exporting a pointer's
 * collection. Field selections and inferred function results retain that path
 * even when their resolved field type is an unqualified alias. */
static AstNode *pointer_collection_receiver(AstNode *collection, AstNode *value)
{
    NodeChain value_chain = {0};
    while (node_chain_visit(&value_chain, value)) {
        if (value->kind == AST_SELECT) {
            AstNode *base = value->as.select.base;
            if (value->symbol && value->symbol->scope == collection->symbol->scope &&
                !(base->symbol && base->symbol->kind == SYMBOL_TYPE))
                return base;
            value = base;
        } else if (value->kind == AST_APPLY) value = value->as.apply.callee;
        else if (value->kind == AST_DEREFERENCE) value = value->as.dereference.operand;
        else if (value->kind == AST_ARRAY_TYPE || value->kind == AST_POINTER_TYPE || value->kind == AST_COLLECTION_TYPE)
            value = value->as.type_form.element;
        else if (value->kind == AST_NAME && value->symbol) {
            AstNode *declaration = value->symbol->definition ? value->symbol->definition : value->symbol->declaration;
            value = semantic_declaration_type_syntax(declaration);
        } else break;
    }
    return NULL;
}

/* A selected pointer alias retains the receiver of its collection field. */
AstNode *semantic_pointer_collection_site(ExpressionType type, AstNode *value, AstNode *selection)
{
    AstNode *collection = semantic_pointer_collection(type);
    Symbol *symbol = collection && collection->kind == AST_NAME ? collection->symbol : NULL;
    if (!symbol || symbol->scope->kind != SCOPE_MODULE) return collection;
    AstNode *receiver = pointer_collection_receiver(collection, value);
    if (!receiver) {
        /* Only the legacy selected-alias fallback uses the declaration's
         * explicit type. Inferred values retain their written path above. */
        AstNode *decl = value && value->symbol ? value->symbol->declaration : NULL;
        AstNode *syntax = value && value->kind == AST_SELECT && value->symbol && value->symbol->kind == SYMBOL_TYPE ? value :
            decl && (decl->kind == AST_VAR_DECL || decl->kind == AST_PARAMETER ||
            decl->kind == AST_CONST_DECL || decl->kind == AST_RESULT) ? decl->as.declaration.type : NULL;
        NodeChain syntax_chain = {0};
        while (node_chain_visit(&syntax_chain, syntax) && syntax->kind == AST_NAME) {
            AstNode *target = semantic_type_alias_target(syntax);
            if (!target) break;
            syntax = target;
        }
        if (syntax && syntax->kind == AST_SELECT) receiver = syntax->as.select.base;
    }
    if (!receiver) return collection;
    *selection = (AstNode){.kind = AST_SELECT, .symbol = symbol, .scope = value->scope,
        .span = value->span, .as.select = {.base = receiver, .field = symbol->name, .length = symbol->length}};
    bool external = true;
    for (Scope *scope = value->scope; scope; scope = scope->parent)
        if (scope == symbol->scope) { external = false; break; }
    AstNode *module = symbol->scope->owner;
    AstNode *exports = module ? module->as.type_form.exports : NULL;
    for (AstNode *item = external && exports ? exports->as.list.items : NULL; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (target->kind == AST_NAME && !strcmp(target->as.text.data, symbol->name) &&
            !(item->flags & AST_FLAG_VAR)) selection->binding_restriction = target;
    }
    return selection;
}

/* Only a name bound to the entire object preserves its standard components. */
AstNode *semantic_dynamic_variable(SemanticContext *context, AstNode *value)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, value)) {
        if (value->kind == AST_DEREFERENCE || (value->kind == AST_APPLY &&
            semantic_expression_type(context, value->as.apply.callee).kind == TYPE_COLLECTION)) return value;
        AstNode *binding = value->symbol ? value->symbol->declaration : NULL;
        if ((value->kind != AST_NAME && value->kind != AST_SELECT) || !binding ||
            (binding->kind != AST_BINDING && !(binding->kind == AST_DISCRIMINANT &&
                (binding->flags & AST_FLAG_BOUND)))) return NULL;
        value = binding->as.binding.value;
    }
    return NULL;
}

static AstNode *collection_alias(AstNode *node)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node) && node->kind == AST_NAME && node->symbol) {
        AstNode *decl = node->symbol->declaration;
        if (!decl || decl->kind != AST_BINDING) break;
        node = decl->as.binding.value;
    }
    return node;
}

static ScalarTypeEquality collection_equality(AstNode *a, AstNode *b)
{
    NodeChain left_chain = {0}, right_chain = {0};
    bool bound_receiver = false;
    while (a && b && node_chain_visit(&left_chain, a) && node_chain_visit(&right_chain, b)) {
        a = collection_alias(a); b = collection_alias(b);
        if (!a || !b) break;
        /* Evaluated selectors are recipes, not proofs of execution identity. */
        if (a == b && a->kind != AST_SELECT && a->kind != AST_APPLY && a->kind != AST_DEREFERENCE)
            return SCALAR_TYPES_EQUAL;
        if (a->kind == AST_NAME && b->kind == AST_NAME && a->symbol && b->symbol) {
            if (a->symbol == b->symbol) return SCALAR_TYPES_EQUAL;
            if (bound_receiver || a->symbol->kind == SYMBOL_PARAMETER || b->symbol->kind == SYMBOL_PARAMETER)
                return SCALAR_TYPES_UNKNOWN;
            return SCALAR_TYPES_DIFFERENT;
        }
        if (a->kind != AST_SELECT || b->kind != AST_SELECT || !a->symbol || !b->symbol) break;
        bool binding = (a->symbol->declaration && a->symbol->declaration->kind == AST_BINDING) ||
            (b->symbol->declaration && b->symbol->declaration->kind == AST_BINDING);
        if (a->symbol != b->symbol)
            return binding || bound_receiver ? SCALAR_TYPES_UNKNOWN : SCALAR_TYPES_DIFFERENT;
        bound_receiver |= binding;
        a = a->as.select.base; b = b->as.select.base;
    }
    return SCALAR_TYPES_UNKNOWN;
}

ScalarTypeEquality semantic_variable_identity_equality(AstNode *a, AstNode *b)
{
    return collection_equality(a, b);
}

/* A collection's objects are parts of its enclosing variable too. Keep
 * evaluated selectors unknown rather than replaying a binding's recipe. */
ScalarTypeEquality semantic_collection_part_relation(SemanticContext *context, AstNode *collection, AstNode *variable)
{
    AstNode selected = {0};
    ScalarTypeEquality same = SCALAR_TYPES_UNKNOWN;
    NodeChain collection_chain = {0};
    while (node_chain_visit(&collection_chain, collection)) {
        same = semantic_variable_identity_equality(collection, variable);
        if (same == SCALAR_TYPES_EQUAL) return same;
        if (collection->kind == AST_SELECT) collection = collection->as.select.base;
        else if (collection->kind == AST_APPLY) collection = collection->as.apply.callee;
        else if (collection->kind == AST_DEREFERENCE) {
            AstNode *pointer = collection->as.dereference.operand;
            collection = semantic_pointer_collection_site(
                semantic_expression_type(context, pointer), pointer, &selected);
            /* The selected view reuses stack storage. Compare it here, then
             * track its stable syntax base rather than the scratch address. */
            if (collection == &selected) {
                same = semantic_variable_identity_equality(collection, variable);
                if (same == SCALAR_TYPES_EQUAL) return same;
                collection = selected.as.select.base;
            }
        } else if (collection->kind == AST_NAME && collection->symbol && collection->symbol->declaration &&
                   collection->symbol->declaration->kind == AST_BINDING)
            collection = collection->symbol->declaration->as.binding.value;
        else break;
    }
    return same;
}

ScalarTypeEquality semantic_pointer_type_equality(SemanticContext *context, ExpressionType a, ExpressionType b)
{
    (void)context;
    if (a.kind != TYPE_POINTER || b.kind != TYPE_POINTER) return SCALAR_TYPES_DIFFERENT;
    return semantic_variable_identity_equality(semantic_pointer_collection(a), semantic_pointer_collection(b));
}

ScalarTypeEquality semantic_collection_type_equality(SemanticContext *context, ExpressionType a, ExpressionType b)
{
    if (a.kind != TYPE_COLLECTION || b.kind != TYPE_COLLECTION) return SCALAR_TYPES_DIFFERENT;
    if ((a.identity->flags ^ b.identity->flags) & (AST_FLAG_COUNTED | AST_FLAG_CHECKABLE)) return SCALAR_TYPES_DIFFERENT;
    ExpressionType x = semantic_expression_type(context, a.identity->as.type_form.element);
    ExpressionType y = semantic_expression_type(context, b.identity->as.type_form.element);
    if (x.kind != y.kind) return SCALAR_TYPES_DIFFERENT;
    if (x.kind >= TYPE_INTEGER && x.kind <= TYPE_ENUM) return semantic_scalar_type_equality(context, x, y);
    if (x.kind == TYPE_POINTER) return semantic_pointer_type_equality(context, x, y);
    return x.identity == y.identity ? SCALAR_TYPES_EQUAL : SCALAR_TYPES_UNKNOWN;
}

/* Queue value components, excluding routine bodies and namespace types.
 * Final-action queries also inspect constant fields. */
static bool storage_components(AstNodes *pending, AstNode *members, bool constants)
{
    for (AstNode *field = members; field; field = field->next) {
        AstNode *child = field->kind == AST_VARIANT ? field :
            (field->kind == AST_VAR_DECL || (constants && field->kind == AST_CONST_DECL)) ? field->as.declaration.type : NULL;
        if (!ast_nodes_push(pending, child)) return false;
    }
    return true;
}

static bool type_has_state(SemanticContext *context, AstNode *syntax, bool final_actions)
{
    AstNodes pending = {0}, visited = {0};
    bool result = false;
    if (!ast_nodes_push(&pending, syntax)) goto memory;
    while (pending.count) {
        AstNode *node = pending.items[--pending.count];
        AstNode *shape = node->kind == AST_VARIANT ? node : semantic_component_shape(context, node);
        if (!shape || shape->kind == AST_POINTER_TYPE) continue;
        if (shape->kind == AST_COLLECTION_TYPE) { result = !final_actions; if (result) break; else continue; }
        if (final_actions && shape->kind == AST_MODULE_TYPE && shape->as.type_form.final) { result = true; break; }
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++) if (visited.items[i] == shape) { seen = true; break; }
        if (seen) continue;
        if (!ast_nodes_push(&visited, shape)) goto memory;
        if (shape->kind == AST_ARRAY_TYPE) {
            if (!ast_nodes_push(&pending, shape->as.type_form.element)) goto memory;
        } else if (shape->kind == AST_VARIANT) {
            ConstantValue tag = {0};
            AstNode *selected = final_actions ? semantic_known_variant_arm(context, shape, &tag) : NULL;
            for (AstNode *arm = shape->as.variant.arms; arm; arm = arm->next)
                if ((!selected || arm == selected) && !storage_components(&pending, arm->as.arm.body, final_actions)) goto memory;
        } else if (shape->kind == AST_MODULE_TYPE || shape->kind == AST_RECORD_TYPE) {
            if (!storage_components(&pending, shape->as.type_form.members, final_actions)) goto memory;
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited); return result;
memory:
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, syntax->span,
        "out of memory while checking type storage properties");
    ast_nodes_dispose(&pending); ast_nodes_dispose(&visited); return false;
}

bool semantic_type_has_collection_state(SemanticContext *context, AstNode *syntax)
{
    return type_has_state(context, syntax, false);
}

bool semantic_type_has_final_action(SemanticContext *context, AstNode *syntax)
{
    return type_has_state(context, syntax, true);
}

static AstNode *collection_shape(SemanticContext *context, AstNode *node)
{
    AstNode *shape = semantic_component_shape(context, node);
    return shape && shape->kind == AST_COLLECTION_TYPE ? shape : NULL;
}

static void declaration_note(SemanticContext *context, AstNode *node)
{
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, node->span, "collection is declared here");
}

static bool zone_exported(AstNode *module, const char *name)
{
    AstNode *exports = module->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (target->kind == AST_NAME && !strcmp(target->as.text.data, name)) return true;
    }
    return false;
}

static bool zone_signature(SemanticContext *context, Symbol *routine, Symbol *blocks, bool allocate,
    DiagnosticReportSection *section)
{
    if (!routine || routine->kind != SYMBOL_PROCEDURE) return false;
    AstNode *decl = routine->declaration, *parameters = decl->as.declaration.parameters;
    size_t count = 0;
    Symbol *word = (Symbol *)scope_find_local(context->predefined, "UnsignedInt", 11);
    AstNode name = {.kind = AST_NAME, .symbol = word};
    ExpressionType integer = semantic_expression_type(context, &name);
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *formal = group->as.declaration.names; formal; formal = formal->next, count++) {
            bool pointer = allocate ? count == 2 : count == 0;
            if (count >= (allocate ? 3u : 2u)) return false;
            if (!!(group->flags & AST_FLAG_VAR) != (allocate && pointer) || (group->flags & AST_FLAG_READONLY)) return false;
            ExpressionType type = semantic_expression_type(context, group->as.declaration.type);
            if (type.kind == TYPE_REAL || type.kind == TYPE_ERROR || type.kind == TYPE_UNKNOWN)
                *section = REPORT_NONE;
            if (pointer) {
                AstNode *collection = collection_alias(semantic_pointer_collection(type));
                if (!collection || collection->symbol != blocks) {
                    if (!collection && type.kind == TYPE_POINTER) *section = REPORT_NONE;
                    return false;
                }
            } else {
                ScalarTypeEquality equality = semantic_scalar_type_equality(context, type, integer);
                if (equality != SCALAR_TYPES_EQUAL) {
                    if (equality == SCALAR_TYPES_UNKNOWN) *section = REPORT_NONE;
                    return false;
                }
            }
        }
    return count == (allocate ? 3u : 2u);
}

static void collection_zone_rules(SemanticContext *context, AstNode *zone)
{
    if (!zone || !zone->symbol || zone->symbol->standard == STANDARD_SYSTEM_ZONE) return;
    AstNode *module = semantic_component_shape(context, zone);
    if (!semantic_symbol_is_variable(zone->symbol) || !module || module->kind != AST_MODULE_TYPE || !(module->flags & AST_FLAG_MACHINE)) {
        TypeKind kind = semantic_expression_type(context, zone).kind;
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, zone->span,
            kind == TYPE_REAL || kind == TYPE_ERROR || kind == TYPE_UNKNOWN ||
                (kind == TYPE_OTHER && (!module || module->kind != AST_MODULE_TYPE)) ? REPORT_NONE : REPORT_POINTER_COLLECTION_TYPES,
            "collection zone requires a machine-dependent module variable"); return;
    }
    Symbol *blocks = (Symbol *)scope_find_local(module->scope, "storageBlocks", 13);
    Symbol *allocate = (Symbol *)scope_find_local(module->scope, "Allocate", 8);
    Symbol *deallocate = (Symbol *)scope_find_local(module->scope, "Deallocate", 10);
    AstNode block_name = {.kind = AST_NAME, .symbol = blocks};
    AstNode *collection = blocks ? collection_shape(context, &block_name) : NULL;
    AstNode *record = collection ? semantic_component_shape(context, collection->as.type_form.element) : NULL;
    Symbol *storage = record && record->kind == AST_RECORD_TYPE ?
        (Symbol *)scope_find_local(record->scope, "theStorage", 10) : NULL;
    AstNode *unit = storage && storage->declaration ? storage->declaration->as.declaration.type : NULL;
    NodeChain unit_chain = {0};
    while (node_chain_visit(&unit_chain, unit) && unit->kind == AST_NAME && unit->symbol) {
        if (unit->symbol->scope == context->predefined) break;
        AstNode *decl = unit->symbol->definition;
        if (!decl || decl->kind != AST_TYPE_DECL) break;
        unit = decl->as.declaration.type;
    }
    bool storage_unit = unit && unit->symbol && unit->symbol->scope == context->predefined &&
        !strcmp(unit->symbol->name, "StorageUnit");
    DiagnosticReportSection section = REPORT_POINTER_COLLECTION_TYPES;
    if (!blocks || blocks->kind != SYMBOL_VARIABLE || !storage || storage->kind != SYMBOL_FIELD || !storage_unit ||
        !zone_exported(module, "storageBlocks") || !zone_exported(module, "Allocate") || !zone_exported(module, "Deallocate") ||
        !zone_signature(context, allocate, blocks, true, &section) || !zone_signature(context, deallocate, blocks, false, &section)) {
        if (blocks && blocks->kind == SYMBOL_VARIABLE && storage && storage->kind == SYMBOL_FIELD && !storage_unit) {
            TypeKind kind = unit ? semantic_expression_type(context, unit).kind : TYPE_UNKNOWN;
            if (kind == TYPE_REAL || kind == TYPE_ERROR || kind == TYPE_UNKNOWN) section = REPORT_NONE;
        }
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, zone->span, section,
            "collection zone requires exported storageBlocks, Allocate(size, alignment: UnsignedInt, var pointer) and Deallocate(pointer, size: UnsignedInt)");
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, module->span,
            "zone storageBlocks must contain a record variable theStorage: StorageUnit");
    }
}

void semantic_collection_rules(SemanticContext *context, AstNode *node)
{
    if (node->kind == AST_POINTER_TYPE) {
        AstNode *collection = node->as.type_form.element;
        if (!collection_shape(context, collection))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, collection->span, REPORT_POINTER_COLLECTION_TYPES,
                "pointer type requires a collection variable");
        else if (semantic_expression_type(context, collection).denotes_type)
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, collection->span, REPORT_POINTER_COLLECTION_TYPES,
                "pointer type requires a collection variable, not a collection type");
    }
    if (node->kind == AST_COLLECTION_TYPE) {
        AstNode *element = node->as.type_form.element;
        collection_zone_rules(context, node->as.type_form.zone);
        ExpressionType object = semantic_expression_type(context, element);
        if (object.kind == TYPE_INTEGER && !object.range)
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, element->span,
                "collection object type requires an Integer subrange");
        if (object.kind != TYPE_UNKNOWN && object.kind != TYPE_ERROR && !object.denotes_type)
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, element->span, REPORT_POINTER_COLLECTION_TYPES,
                "collection object declaration requires a type");
        if (collection_shape(context, element))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, element->span, REPORT_POINTER_COLLECTION_TYPES,
                "collection object type must not be a collection");
        if (node->as.type_form.count) {
            ConstantValue maximum = constant_evaluate(node->as.type_form.count, &context->diagnostics);
            ConstantClass classification = constant_classify(node->as.type_form.count, &context->diagnostics);
            if (classification != CONSTANT_CLASS_MANIFEST ||
                maximum.kind != CONSTANT_INTEGER || maximum.negative)
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->as.type_form.count->span,
                    maximum.kind == CONSTANT_ERROR || classification == CONSTANT_CLASS_UNKNOWN ||
                    semantic_expression_type(context, node->as.type_form.count).kind == TYPE_REAL ?
                        REPORT_NONE : REPORT_POINTER_COLLECTION_TYPES,
                    "maximum reference count requires a manifest UnsignedInt constant");
        }
    }
    if (node->kind == AST_ARRAY_TYPE && collection_shape(context, node->as.type_form.element))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->as.type_form.element->span,
            REPORT_POINTER_COLLECTION_TYPES,
            "array component type must not be a collection");
    if (node->kind == AST_ASSIGN && semantic_expression_type(context, node->as.assignment.target).kind == TYPE_COLLECTION)
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span,
            REPORT_POINTER_COLLECTION_TYPES, "collections cannot be assigned");
    if (node->kind == AST_CONST_DECL && !node->as.declaration.type && node->as.declaration.value &&
        semantic_expression_type(context, node->as.declaration.value).kind == TYPE_COLLECTION)
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span,
            REPORT_POINTER_COLLECTION_TYPES, "collections cannot define constant values");
    if (node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL || node->kind == AST_PARAMETER || node->kind == AST_RESULT) {
        AstNode *type = node->as.declaration.type;
        if (type && collection_shape(context, type)) {
            if (node->kind == AST_CONST_DECL || node->kind == AST_RESULT ||
                (node->kind == AST_PARAMETER && !(node->flags & AST_FLAG_VAR)))
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_POINTER_COLLECTION_TYPES,
                    "collection values require a variable declaration or var parameter");
            if (node->as.declaration.value)
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->as.declaration.value->span,
                    REPORT_POINTER_COLLECTION_TYPES,
                    "collection declarations must not have a value initializer");
            Scope *scope = node->scope;
            while (scope && scope->kind == SCOPE_VARIANT) scope = scope->parent;
            if (scope && scope->kind == SCOPE_RECORD)
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, type->span, REPORT_POINTER_COLLECTION_TYPES,
                    "record component type must not be a collection");
        }
    }
    if (node->kind == AST_ASSIGN &&
        semantic_expression_type(context, node->as.assignment.target).kind != TYPE_COLLECTION &&
        semantic_type_has_collection_state(context, node->as.assignment.target))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_TYPES,
            "values containing collection state cannot be assigned");
    AstNode *declared = node->kind == AST_CONST_DECL || node->kind == AST_RESULT ||
        node->kind == AST_PARAMETER || node->kind == AST_VAR_DECL ? node->as.declaration.type : NULL;
    if (!declared && node->kind == AST_CONST_DECL) declared = node->as.declaration.value;
    if (declared && semantic_type_has_collection_state(context, declared) &&
        semantic_expression_type(context, declared).kind != TYPE_COLLECTION) {
        if (node->kind == AST_CONST_DECL || node->kind == AST_RESULT ||
            (node->kind == AST_PARAMETER && !(node->flags & (AST_FLAG_VAR | AST_FLAG_READONLY))) || node->as.declaration.value)
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_TYPES,
                "type containing collection state is not assignable");
    }
    if (node->kind != AST_APPLY) return;
    AstNode *callee = node->as.apply.callee;
    Symbol *symbol = callee->symbol;
    if (!symbol || symbol->standard < STANDARD_COLLECTION_INDEX || symbol->standard > STANDARD_COLLECTION_FREE) return;
    AstNode *collection = callee->standard_argument;
    AstNode *shape = collection_shape(context, collection);
    AstNode *argument = node->as.apply.arguments;
    if (!shape) return;
    if (!argument || (argument->next && !(symbol->standard == STANDARD_COLLECTION_NEW && node->allocation_type))) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, callee->span, REPORT_POINTER_COLLECTION_TYPES,
            "collection %s expects exactly one pointer argument", symbol->name);
        return;
    }
    ExpressionType pointer = semantic_expression_type(context, argument);
    AstNode expected = {.kind = AST_POINTER_TYPE, .as.type_form = {.element = collection}};
    if (pointer.kind != TYPE_POINTER || pointer.denotes_type ||
        semantic_pointer_type_equality(context, pointer, (ExpressionType){.kind = TYPE_POINTER, .identity = &expected}) == SCALAR_TYPES_DIFFERENT) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, argument->span,
            pointer.kind == TYPE_REAL || pointer.kind == TYPE_UNKNOWN || pointer.kind == TYPE_ERROR ?
                REPORT_NONE : REPORT_POINTER_COLLECTION_TYPES,
            "collection %s requires a pointer into the selected collection", symbol->name);
        declaration_note(context, shape);
    }
    if (symbol->standard == STANDARD_COLLECTION_FREE && semantic_checking_enabled(callee->scope) &&
        !(shape->flags & AST_FLAG_CHECKABLE))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, callee->span, REPORT_POINTER_COLLECTION_TYPES,
            "Free in a checked scope requires a checkable collection");
}
