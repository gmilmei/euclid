#include "cgen_bound_objects.h"
#include "cgen_statements.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_collections.h"
#include "cgen_fixed.h"
#include "cgen_case_values.h"
#include "cgen_io.h"
#include "type_access.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

enum { FOR_RUNTIME_BOUNDS = 2 };

typedef struct CaseArm {
    AstNode *node;
    size_t label;
    struct CaseArm *next;
} CaseArm;

typedef struct CaseInterval {
    AstNode *node;
    CaseArm *arm;
    ConstantValue lower, upper;
    size_t match;
    CaseValueKey key;
    struct CaseInterval *next;
} CaseInterval;

static void declaration_body(Generator *g, AstNode *n);
static void statements(Generator *g, AstNode *list);

static bool owned_record_constant(Variable *value)
{
    return value && value->shared && value->symbol &&
        (value->symbol->scope->kind == SCOPE_RECORD || value->symbol->scope->kind == SCOPE_VARIANT);
}

static bool owned_aggregate_binding(Generator *g, AstNode *declaration)
{
    for (AstNode *name = declaration->as.declaration.names; name; name = name->next) {
        Symbol *symbol = name->symbol;
        AggregateStorage *value = cgen_aggregate_storage(g, symbol);
        if (value && value->shared_binding) return true;
    }
    return false;
}

void cgen_declaration(Generator *g, AstNode *n)
{
    AstNode *reference = g->reference_site;
    g->reference_site = n;
    ValueCleanup *declaration_temporaries = g->value_cleanups;
    DefinitionContext saved = g->definition;
    CallBinding *saved_bindings = g->call_bindings;
    if ((n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL) && n->as.declaration.type) {
        ExpressionType type = semantic_expression_type(g->context, n->as.declaration.type);
        AstNode *syntax = type.kind == TYPE_COLLECTION ? type.identity->as.type_form.element : n->as.declaration.type;
        AstNode *selection = (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD || type.kind == TYPE_POINTER ||
            type.kind == TYPE_COLLECTION) ? cgen_module_type_selection(g, syntax) : NULL;
        if (selection) {
            ModuleInstance *receiver = cgen_module_receiver(g, selection->as.select.base);
            if (receiver) g->definition = (DefinitionContext){receiver, receiver};
        }
        if (type.kind == TYPE_POINTER && syntax->kind == AST_APPLY) {
            TypeValue *arguments = cgen_array_type_values(g, syntax, g->current, false);
            cgen_freeze_type_values_mode(g, arguments, false, true);
            cgen_bind_type_values(g, arguments);
            cgen_define_type(g, syntax);
        } else if (g->context->has_type_preconditions && cgen_ctype(type) &&
            type.kind != TYPE_COLLECTION) cgen_define_scalar_type(g, syntax, type);
    }
    if (!g->failed && (n->kind == AST_VAR_DECL || n->kind == AST_CONST_DECL))
        cgen_freeze_pointer_collection(g, n);
    if (!g->failed) declaration_body(g, n);
    if (!g->failed)
        for (ValueCleanup *entry = g->value_cleanups; entry != declaration_temporaries; entry = entry->allocated_next)
            if (entry->kind == CLEANUP_POINTER_CONTEXT && !entry->consumed) {
                cgen_release_value_cleanup(g, entry, n->span); entry->consumed = true;
            }
    if (!g->failed && n->kind == AST_CONST_DECL)
        for (AstNode *name = n->as.declaration.names; name; name = name->next)
            if (owned_record_constant(cgen_variable(g, name->symbol)) || owned_aggregate_binding(g, n)) {
                cgen_release_value_temporaries(g, declaration_temporaries, 0, n->span);
                break;
            }
    cgen_restore_call_bindings(g, saved_bindings);
    g->definition = saved;
    g->reference_site = reference;
}

static void declaration_body(Generator *g, AstNode *n)
{
    if (n->kind == AST_ASSERT) { cgen_statement(g, n); return; }
    if (n->kind == AST_CONVERTER_DECL) { (void)cgen_check_converter(g, n, true, NULL); return; }
    if (n->kind == AST_BIND_DECL) { cgen_bind_declarations(g, n->as.list.items); return; }
    if (n->kind == AST_PROCEDURE_DECL || n->kind == AST_FUNCTION_DECL) {
        if (!cgen_routine(g, n->as.declaration.names->symbol))
            cgen_error(g, n, "C generation does not yet support routines in local scopes");
        return;
    }
    if (n->kind == AST_TYPE_DECL) {
        if (n->as.declaration.type && n->as.declaration.type->kind == AST_FORWARD) return;
        cgen_module_definition_identity(g, n);
        AstNode *parameters = n->as.declaration.parameters;
        for (AstNode *group = parameters ? parameters->as.list.items : NULL; group && !g->failed; group = group->next)
            if (semantic_closed_module_domain(g->context, group->as.declaration.type))
                cgen_module_definition(g, semantic_component_shape(g->context, group->as.declaration.type), group);
        AstNode *shape = semantic_component_shape(g->context, n->as.declaration.names);
        if (shape && shape->kind == AST_MODULE_TYPE) {
            if (n->as.declaration.parameters || n->as.declaration.names->symbol->declaration->as.declaration.parameters) return;
            for (AstNode *pre = n->type_preconditions; pre && !g->failed; pre = pre->next)
                cgen_module_precondition(g, pre);
            if (!g->failed) cgen_module_definition(g, shape, n);
            return;
        }
        ExpressionType t = semantic_expression_type(g->context, n->as.declaration.names);
        if (shape && shape->kind == AST_SYMBOL && !strcmp(shape->as.text.data, "StorageUnit") && !n->as.declaration.pre) return;
        if (n->as.declaration.parameters ||
                 n->as.declaration.names->symbol->declaration->as.declaration.parameters) {
            /* Applications own substituted components, including records
             * nested in arrays. A prototype creates no fields or constants. */
            if (t.kind == TYPE_RECORD && t.identity && (t.identity->flags & AST_FLAG_MACHINE))
                cgen_error_report(g, n, REPORT_MACHINE_RECORD_TYPES, "machine-dependent record must not define a prototype");
            else if (t.kind != TYPE_RECORD && t.kind != TYPE_ARRAY && !cgen_ctype(t))
                cgen_error(g, n, "C generation does not yet support this type prototype");
            return;
        }
        for (AstNode *pre = n->type_preconditions; pre && !g->failed; pre = pre->next)
            cgen_type_precondition(g, pre, false);
        if (g->failed) return;
        if (t.kind == TYPE_RECORD) (void)cgen_record_layout(g, t, n);
        else if (t.kind == TYPE_ARRAY) {
            ArrayLayout layout = {0};
            (void)cgen_array_layout(g, t, n, &layout);
        }
        else if (!cgen_ctype(t)) cgen_error(g, n, "C generation does not yet support this type definition");
        else if (!t.range ||
                 (constant_evaluate(t.range->as.range.lower, &g->context->diagnostics).kind != CONSTANT_UNKNOWN &&
                  constant_evaluate(t.range->as.range.upper, &g->context->diagnostics).kind != CONSTANT_UNKNOWN))
            (void)cgen_storage_unsigned(g, t, n);
        CallBinding *bindings = g->call_bindings;
        TypeValue *definition_values = (cgen_projected_type_definition(g, n->as.declaration.type) ||
            (n->as.declaration.type->kind == AST_APPLY &&
             (t.kind == TYPE_RECORD || t.kind == TYPE_ARRAY || t.kind == TYPE_POINTER ||
              semantic_type_identity(n->as.declaration.type, NULL) || n->as.declaration.type->type_preconditions))) ?
            cgen_array_type_values(g, n->as.declaration.type, g->current, false) : NULL;
        if (definition_values) {
            if (g->global_declarations) cgen_type_value_storage(g, g->globals, definition_values, "static ");
            cgen_freeze_type_values_mode(g, definition_values, g->global_declarations, true);
            cgen_bind_type_values(g, definition_values);
        }
        for (TypeValue *v = definition_values; v && !g->failed; v = v->next) {
            Variable *snapshot = cgen_variable(g, v->proxy);
            if (snapshot && snapshot->argument_snapshot) {
                if (snapshot->shared && v->shared_binding) {
                    cgen_alias_argument_binding(g, snapshot, v->shared_binding, n);
                } else {
                    cgen_argument_binding(g, snapshot, n);
                    cgen_value_copy(g, cgen_native_place(g, snapshot), (ValueOperand){.temporary = v->id});
                    snapshot->initialized = true;
                }
                if (snapshot->shared) v->shared_binding = snapshot->id;
            }
        }
        cgen_bind_type_values(g, definition_values);
        cgen_freeze_pointer_collection(g, n);
        if (!g->failed) cgen_define_type(g, n->as.declaration.type);
        if (!g->failed && cgen_ctype(t) && !cgen_type_component_receiver(n->as.declaration.type, "ItsType"))
            cgen_freeze_scalar_range(g, t);
        /* A context-free alias needs no runtime ownership. In particular,
         * an instance member's ItsType must not read a frame while preparing
         * its namespace, before any instance has been constructed. */
        if (!g->failed && (t.kind == TYPE_RECORD || t.kind == TYPE_ARRAY) &&
            cgen_contains_owned_values(g, n->as.declaration.type, OWNED_CONTEXTS)) {
            AggregateStorage view;
            AggregateStorage *source = cgen_stored_type_source(g, n->as.declaration.type, &view);
            if (source && cgen_aggregate_has_contexts(g, source)) {
                size_t context = cgen_retain_aggregate_context(g, source, n);
                ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_CONTEXT_HOLD, 0, false);
                if (cleanup) cleanup->context_hold = context;
            }
        }
        cgen_restore_call_bindings(g, bindings);
        return;
    }
    if (n->kind != AST_VAR_DECL && n->kind != AST_CONST_DECL) {
        cgen_error(g, n, "C generation does not yet support this declaration");
        return;
    }
    ExpressionType declared = semantic_expression_type(g->context, n->as.declaration.names);
    if (cgen_module_instance(g, n->as.declaration.names->symbol)) {
        if (n->kind == AST_CONST_DECL) cgen_module_constant(g, n);
        else cgen_module_declaration(g, n);
        return;
    }
    if (declared.kind == TYPE_RECORD) {
        AstNode *shape = semantic_component_shape(g->context, n->as.declaration.names);
        if (shape && shape->kind == AST_RECORD_TYPE) declared.identity = shape;
        ValueCleanup *saved = g->value_cleanups;
        bool borrowed = g->borrowed_values;
        bool owned = !borrowed && n->kind == AST_VAR_DECL && cgen_contains_tracked_pointers(g, n->as.declaration.type);
        g->borrowed_values = !owned;
        cgen_record_declaration(g, n, declared);
        g->borrowed_values = borrowed;
        if ((!borrowed || owned_aggregate_binding(g, n)) && !g->failed) {
            if (owned) {
                for (AstNode *name = n->as.declaration.names; name; name = name->next)
                    (void)cgen_register_aggregate_value(g, cgen_aggregate_storage(g, name->symbol), name, false, false);
            } else cgen_adopt_aggregate_declarations(g, n, saved);
        }
        return;
    }
    if (declared.kind == TYPE_ARRAY) {
        ValueCleanup *saved = g->value_cleanups;
        bool borrowed = g->borrowed_values;
        bool owned = !borrowed && n->kind == AST_VAR_DECL && cgen_contains_tracked_pointers(g, n->as.declaration.type);
        g->borrowed_values = !owned;
        cgen_array_declaration(g, n, declared);
        g->borrowed_values = borrowed;
        if ((!borrowed || owned_aggregate_binding(g, n)) && !g->failed) {
            if (owned) {
                for (AstNode *name = n->as.declaration.names; name; name = name->next)
                    (void)cgen_register_aggregate_value(g, cgen_aggregate_storage(g, name->symbol), name, false, false);
            } else cgen_adopt_aggregate_declarations(g, n, saved);
        }
        return;
    }
    if (n->kind == AST_CONST_DECL &&
        semantic_expression_type(g->context, n->as.declaration.names).kind == TYPE_OTHER) {
        ConstantValue value = constant_evaluate(n->as.declaration.value, &g->context->diagnostics);
        if (value.kind == CONSTANT_STRING) {
            if (n->as.declaration.type) cgen_error(g, n, "C generation does not yet support typed String constants");
            return;
        }
    }
    if (n->as.declaration.address) {
        cgen_fixed_declaration(g, n);
        return;
    }
    size_t value = 0;
    ScalarResult initializer = {0};
    bool value_unsigned = false;
    bool inferred_constant = cgen_inferred_constant_representation(g, n);
    Variable *profile_source = NULL;
    AstNode *scalar_receiver = cgen_type_component_receiver(n->as.declaration.type, "ItsType");
    if (scalar_receiver && cgen_ctype(declared)) {
        Variable *source = cgen_scalar_target(g, scalar_receiver);
        for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next)
            cgen_copy_scalar_profile(g, cgen_variable(g, name->symbol), source, scalar_receiver);
    } else if (!inferred_constant) cgen_freeze_scalar_range(g, declared);
    if (inferred_constant) {
        initializer = cgen_expression_value(g, n->as.declaration.value);
        value = initializer.value;
        profile_source = initializer.source;
        value_unsigned = g->last_unsigned;
    }
    for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
        ExpressionType t = semantic_expression_type(g->context, name);
        if (!cgen_ctype(t)) { cgen_error(g, n, "C generation requires a supported scalar declaration"); return; }
        bool is_unsigned = inferred_constant ? value_unsigned : cgen_storage_unsigned(g, t, n);
        Variable *v = cgen_variable(g, name->symbol);
        if (!inferred_constant && v && v->binding_bounds && v->binding_bounds->value_profile)
            is_unsigned = v->is_unsigned;
        if (v && v->module) {
            cgen_variable_value(g, v);
            if (t.kind == TYPE_SET || t.kind == TYPE_COLLECTION) fprintf(g->out, " = (%s){0};\n", cgen_native_ctype(g, t, false));
            else fputs(" = 0;\n", g->out);
            cgen_module_field(g, v, "euc_i"); fputs(" = false;\n", g->out);
            continue;
        }
        if (v && v->captured) {
            if (v->is_unsigned != is_unsigned) {
                cgen_error(g, n, "C generation cannot establish the native representation of a captured value");
                return;
            }
            v->initialized = false;
            if (v->shared) {
                fprintf(g->out, "euc_binding_%zu = euc_shared_binding_create(", v->id);
                cgen_location(g, name->span); fprintf(g->out, ");\neuc_i_%zu = false;\n", v->id);
                continue;
            }
            if (t.kind == TYPE_SET || t.kind == TYPE_COLLECTION) fprintf(g->out, "euc_v_%zu = (%s){0};\neuc_i_%zu = false;\n", v->id, cgen_native_ctype(g, t, false), v->id);
            else fprintf(g->out, "euc_v_%zu = 0;\neuc_i_%zu = false;\n", v->id, v->id);
            continue;
        }
        v = malloc(sizeof(*v));
        if (!v) { cgen_error(g, n, "out of memory while generating a declaration"); return; }
        *v = (Variable){.symbol = name->symbol, .type = t, .id = ++g->serial,
                        .is_unsigned = is_unsigned, .global = g->global_declarations,
                        .track_initialization = g->global_declarations || !n->as.declaration.value,
                        .owner = g->current,
                        .next = g->variables};
        g->variables = v;
        FILE *storage = v->global ? g->globals : g->out;
        fprintf(storage, "%s%s euc_v_%zu = {0};\n", v->global ? "static " : "",
                cgen_native_ctype(g, t, is_unsigned), v->id);
        fprintf(g->out, "(void)euc_v_%zu;\n", v->id);
        if (v->track_initialization)
            fprintf(storage, "%sbool euc_i_%zu = false;\n", v->global ? "static " : "", v->id);
        if (v->track_initialization) fprintf(g->out, "(void)euc_i_%zu;\n", v->id);
    }
    for (AstNode *name = n->as.declaration.names; name; name = name->next) {
        Variable *v = cgen_variable(g, name->symbol);
        if ((!g->borrowed_values || owned_record_constant(v)) && v && !v->module && cgen_tracked_pointer(g, v->type))
            cgen_pointer_cleanup(g, v, 0, false);
    }
    if (declared.kind == TYPE_COLLECTION) {
        for (AstNode *name = n->as.declaration.names; name; name = name->next) {
            Variable *v = cgen_variable(g, name->symbol);
            fputs("euc_collection_initialize_control(", g->out); cgen_variable_address(g, v); fputs(", ", g->out);
            cgen_quoted(g->out, name->symbol->name);
            fprintf(g->out, ", %s, ", declared.identity->flags & AST_FLAG_COUNTED ? "EUC_COLLECTION_COUNTED" :
                declared.identity->flags & AST_FLAG_CHECKABLE ? "EUC_COLLECTION_CHECKABLE" : "EUC_COLLECTION_ORDINARY");
            AstNode *maximum = declared.identity->as.type_form.count;
            if (maximum) cgen_literal(g, constant_evaluate(maximum, &g->context->diagnostics));
            else fputs("UINT64_MAX", g->out);
            fputs(", ", g->out); cgen_location(g, name->span); fputs(");\n", g->out);
            if (g->checks) {
                fputc('(', g->out); cgen_variable_address(g, v);
                fputs(")->parent_origin = ", g->out);
                cgen_reference_origin(g, cgen_native_place(g, v)); fputs(";\n", g->out);
            }
            cgen_collection_zone(g, v, declared.identity->as.type_form.zone);
            cgen_collection_definition(g, v, declared.identity->as.type_form.element, name);
            cgen_set_initialized(g, v); v->initialized = true;
        }
    }
    if (!inferred_constant && !scalar_receiver)
        for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
            Variable *slot = cgen_variable(g, name->symbol);
            if (slot && slot->binding_bounds && slot->binding_bounds->value_profile)
                cgen_initialize_scalar_profile(g, slot, n->as.declaration.type, name);
        }
    if (n->as.declaration.value && !g->failed) {
        if (!inferred_constant) {
            initializer = cgen_expression_value(g, n->as.declaration.value);
            value = initializer.value;
            profile_source = initializer.source;
            value_unsigned = g->last_unsigned;
        }
        ExpressionType t = semantic_expression_type(g->context, n->as.declaration.names);
        Variable *first = cgen_variable(g, n->as.declaration.names->symbol);
        cgen_bind_pointer_value_collection(g, n, initializer.pointer_collection);
        cgen_check_pointer_value_types(g, t, n->as.declaration.names,
            semantic_expression_type(g->context, n->as.declaration.value), n->as.declaration.value,
            NULL, 0, initializer.pointer_identity);
        if (cgen_wide(t)) value = cgen_convert(g, value, value_unsigned, first->is_unsigned, n->as.declaration.value);
        if (!first->binding_bounds || !first->binding_bounds->value_profile)
            cgen_check_range_for(g, t, value, first->is_unsigned, n->as.declaration.value, CGEN_RANGE_ASSIGNMENT);
        for (AstNode *name = n->as.declaration.names; name && !g->failed; name = name->next) {
            Variable *v = cgen_variable(g, name->symbol);
            if (inferred_constant) cgen_copy_scalar_profile(g, v, profile_source, n->as.declaration.value);
            cgen_check_scalar_type_arguments(g, n->as.declaration.type,
                n->as.declaration.value, v, profile_source, n->as.declaration.value);
            if (v->binding_bounds && v->binding_bounds->value_profile)
                cgen_check_storage_range(g, v, value, n->as.declaration.value);
            bool borrowed = g->borrowed_values;
            if (owned_record_constant(v)) g->borrowed_values = false;
            cgen_value_copy(g, cgen_native_place(g, v), (ValueOperand){.temporary = value, .borrowed = name->next != NULL,
                .site = n->as.declaration.value});
            g->borrowed_values = borrowed;
            v->initialized = !v->module;
            if (inferred_constant && !profile_source && v->binding_bounds && v->binding_bounds->value_profile)
                profile_source = v;
        }
        cgen_release_scalar_profile(g, profile_source, n->span);
    }
}

static void for_body(Generator *g, AstNode *n, ExpressionType t, bool is_unsigned,
                      size_t lower, size_t upper, int order)
{
    Variable *v = cgen_variable(g, n->as.for_stmt.name->symbol);
    if (!v) {
        v = calloc(1, sizeof(*v));
        if (!v) { cgen_error(g, n, "out of memory while generating a for statement"); return; }
        *v = (Variable){.symbol = n->as.for_stmt.name->symbol, .type = t, .id = ++g->serial,
                        .is_unsigned = is_unsigned, .owner = g->current, .next = g->variables};
        g->variables = v;
    }
    if (v->is_unsigned != is_unsigned) {
        cgen_error(g, n, "C generation cannot establish the native representation of a captured index");
        return;
    }
    v->initialized = true;
    v->type.denotes_type = false;
    bool decreasing = (n->flags & AST_FLAG_DECREASING) != 0;
    size_t end = decreasing ? lower : upper;
    fputs("{\n", g->out);
    if (v->captured) fprintf(g->out, "euc_i_%zu = true;\n", v->id);
    else fprintf(g->out, "%s ", cgen_native_ctype(g, t, is_unsigned));
    fprintf(g->out, "euc_v_%zu = euc_t_%zu;\nif (", v->id, decreasing ? upper : lower);
    if (order == FOR_RUNTIME_BOUNDS)
        fprintf(g->out, "euc_compare_%s(euc_t_%zu, euc_t_%zu) <= 0",
                cgen_wide(t) ? cgen_comparison(is_unsigned, is_unsigned) : "signed", lower, upper);
    else fputs(order > 0 ? "false" : "true", g->out);
    fputs(") for (;;) {\n", g->out);
    g->loops++;
    cgen_statement(g, n->as.for_stmt.body);
    g->loops--;
    fprintf(g->out, "if (euc_v_%zu == euc_t_%zu) break;\n", v->id, end);
    if (t.kind == TYPE_BOOLEAN)
        fprintf(g->out, "euc_v_%zu = %s;\n", v->id, decreasing ? "false" : "true");
    else if (t.kind == TYPE_CHAR && (order == FOR_RUNTIME_BOUNDS || !t.range ||
             (t.range->as.range.lower->constant.magnitude <= UINT64_C(0xd7ff) &&
              t.range->as.range.upper->constant.magnitude >= UINT64_C(0xe000))))
        fprintf(g->out, "if (euc_v_%zu == UINT32_C(%u)) euc_v_%zu = UINT32_C(%u); else %seuc_v_%zu;\n",
                v->id, decreasing ? 0xe000u : 0xd7ffu, v->id,
                decreasing ? 0xd7ffu : 0xe000u, decreasing ? "--" : "++", v->id);
    else fprintf(g->out, "%seuc_v_%zu;\n", decreasing ? "--" : "++", v->id);
    fputs("}\n}\n", g->out);
}

static void set_for(Generator *g, AstNode *node, ExpressionType type)
{
    SetLayout *set = cgen_set_layout(g, type);
    if (!set) return;
    AstNode *generator = node->as.for_stmt.generator;
    size_t value = cgen_expression(g, generator), cursor = ++g->serial;
    ExpressionType base = semantic_expression_type(g->context, type.identity->as.type_form.element);
    bool is_unsigned = cgen_storage_unsigned(g, base, generator);
    Variable *v = cgen_variable(g, node->as.for_stmt.name->symbol);
    if (!v) {
        v = calloc(1, sizeof(*v));
        if (!v) { cgen_error(g, node, "out of memory while preparing a set iterator"); return; }
        *v = (Variable){.symbol = node->as.for_stmt.name->symbol, .type = base,
            .is_unsigned = is_unsigned, .id = ++g->serial, .owner = g->current, .next = g->variables};
        g->variables = v;
    }
    v->initialized = true; v->type.denotes_type = false;
    fprintf(g->out, "{ size_t euc_cursor_%zu = 0, euc_element_%zu;\n"
        "while (euc_set_next(euc_t_%zu.words, (size_t)%zu, &euc_cursor_%zu, &euc_element_%zu)) {\n",
        cursor, cursor, value, set->domain.bits, cursor, cursor);
    if (v->captured) fprintf(g->out, "euc_i_%zu = true;\n", v->id);
    else fprintf(g->out, "%s ", cgen_native_ctype(g, base, is_unsigned));
    fprintf(g->out, "euc_v_%zu = (%s)(UINT64_C(%" PRIu64 ") + (uint64_t)euc_element_%zu);\n",
        v->id, cgen_native_ctype(g, base, is_unsigned), set_ordinal(set->domain.first), cursor);
    if (base.kind == TYPE_CHAR)
        fprintf(g->out, "if (euc_v_%zu >= UINT32_C(0xd800)) euc_v_%zu += UINT32_C(0x800);\n", v->id, v->id);
    fprintf(g->out, "(void)euc_v_%zu;\n", v->id);
    g->loops++;
    cgen_statement(g, node->as.for_stmt.body);
    g->loops--;
    fputs("} }\n", g->out);
}

static void emit_for(Generator *g, AstNode *n)
{
    AstNode *generator = n->as.for_stmt.generator;
    ExpressionType t = semantic_expression_type(g->context, generator);
    ConstantValue lower = {0}, upper = {0};
    if (t.kind == TYPE_SET && !t.denotes_type) { set_for(g, n, t); return; }
    if (t.kind == TYPE_ERROR) { g->failed = true; return; }
    if (!t.denotes_type || !cgen_ctype(t)) {
        /* OTHER can represent an unresolved module generator context. */
        DiagnosticReportSection section = t.kind == TYPE_UNKNOWN || t.kind == TYPE_REAL ||
            t.kind == TYPE_OTHER || t.kind == TYPE_VOID ? REPORT_NONE : REPORT_FOR_STATEMENTS;
        cgen_error_report(g, generator, section, "C generation requires a scalar index type generator");
        return;
    }
    AstNode *receiver = cgen_array_index_receiver(generator);
    bool stored = cgen_type_component_receiver(generator, "ItsType") ||
        (receiver && !semantic_expression_type(g->context, receiver).denotes_type);
    if (t.range) {
        ConstantClass a = constant_classify(t.range->as.range.lower, &g->context->diagnostics);
        ConstantClass b = constant_classify(t.range->as.range.upper, &g->context->diagnostics);
        if (!stored && (a < CONSTANT_CLASS_FIXED || b < CONSTANT_CLASS_FIXED)) {
            cgen_error_report(g, generator, REPORT_FOR_STATEMENTS, "for generator bounds must be constant");
            return;
        }
        if (stored || a != CONSTANT_CLASS_MANIFEST || b != CONSTANT_CLASS_MANIFEST) {
            ScalarBounds bounds = cgen_scalar_domain_bounds(g, generator);
            bool is_unsigned = bounds.lower_unsigned || bounds.upper_unsigned;
            size_t lo = bounds.lower, hi = bounds.upper;
            if (cgen_wide(t)) {
                lo = cgen_convert(g, lo, bounds.lower_unsigned, is_unsigned, generator);
                hi = cgen_convert(g, hi, bounds.upper_unsigned, is_unsigned, generator);
            }
            if (!g->failed) for_body(g, n, t, is_unsigned, lo, hi, FOR_RUNTIME_BOUNDS);
            return;
        }
        lower = constant_evaluate(t.range->as.range.lower, &g->context->diagnostics);
        upper = constant_evaluate(t.range->as.range.upper, &g->context->diagnostics);
    } else if (t.kind == TYPE_BOOLEAN) {
        lower = (ConstantValue){.kind = CONSTANT_BOOLEAN};
        upper = (ConstantValue){.kind = CONSTANT_BOOLEAN, .boolean = true};
    } else if (t.kind == TYPE_CHAR) {
        lower = (ConstantValue){.kind = CONSTANT_CHAR};
        upper = (ConstantValue){.kind = CONSTANT_CHAR, .magnitude = UINT64_C(0x10ffff)};
    } else if (t.kind == TYPE_ENUM && t.identity) {
        lower = (ConstantValue){.kind = CONSTANT_ENUM, .enum_type = t.identity};
        upper = lower;
        for (AstNode *value = t.identity->as.enumeration.values; value && value->next; value = value->next)
            upper.magnitude++;
    } else {
        /* Missing native StorageUnit bounds or enum identity is not an index-rule witness. */
        DiagnosticReportSection section = t.kind == TYPE_INTEGER || t.kind == TYPE_SET ||
            t.kind == TYPE_POINTER || t.kind == TYPE_COLLECTION ? REPORT_FOR_STATEMENTS : REPORT_NONE;
        cgen_error_report(g, generator, section, "for generator requires a bounded scalar index type");
        return;
    }
    int order;
    if (!constant_compare(lower, upper, &order)) {
        cgen_error(g, generator, "C generation requires known compatible generator bounds");
        return;
    }
    bool is_unsigned = cgen_storage_unsigned(g, t, generator);
    if (g->failed) return;
    if (order > 0) { /* An empty range needs no representable endpoint storage. */
        lower.magnitude = upper.magnitude = 0;
        lower.negative = upper.negative = false;
        lower.boolean = upper.boolean = false;
    }
    size_t lo = ++g->serial, hi = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t, is_unsigned), lo);
    cgen_literal(g, lower);
    fprintf(g->out, ";\nconst %s euc_t_%zu = ", cgen_native_ctype(g, t, is_unsigned), hi);
    cgen_literal(g, upper);
    fputs(";\n", g->out);
    for_body(g, n, t, is_unsigned, lo, hi, order);
}

static bool case_value(Generator *g, AstNode *n, ExpressionType selector, Variable *source, ConstantValue *value)
{
    if (constant_classify(n, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
        cgen_error_report(g, n, REPORT_CASE_STATEMENTS, "case label must be manifest");
        return false;
    }
    *value = constant_evaluate(n, &g->context->diagnostics);
    ConstantKind expected = selector.kind == TYPE_INTEGER ? CONSTANT_INTEGER :
        selector.kind == TYPE_BOOLEAN ? CONSTANT_BOOLEAN : selector.kind == TYPE_CHAR ? CONSTANT_CHAR : CONSTANT_ENUM;
    if (value->kind != expected || (expected == CONSTANT_ENUM && !semantic_enum_equal(value->enum_type, selector.identity))) {
        cgen_error_report(g, n, REPORT_CASE_STATEMENTS, "case label has an incompatible type for the selector");
        return false;
    }
    if (selector.range) {
        ConstantValue lo = constant_evaluate(selector.range->as.range.lower, &g->context->diagnostics);
        ConstantValue hi = constant_evaluate(selector.range->as.range.upper, &g->context->diagnostics);
        int a, b;
        bool lower_known = constant_compare(*value, lo, &a);
        bool upper_known = constant_compare(*value, hi, &b);
        if ((lower_known && a < 0) || (upper_known && b > 0)) {
            cgen_error_report(g, n, REPORT_CASE_STATEMENTS, "case label is outside the selector's subrange");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, selector.range->span,
                            "selector subrange is defined here");
            return false;
        }
        if (!lower_known || !upper_known) {
            if (cgen_checks_enabled(g, n)) {
                size_t label = ++g->serial;
                bool is_unsigned = source ? source->is_unsigned : cgen_storage_unsigned(g, selector, n);
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, selector, is_unsigned), label);
                cgen_literal(g, *value); fputs(";\n", g->out);
                if (source) cgen_check_storage_range_for(g, source, label, n, CGEN_RANGE_CASE_LABEL);
                else cgen_check_range_for(g, selector, label, is_unsigned, n, CGEN_RANGE_CASE_LABEL);
            }
            return !g->failed;
        }
    }
    return true;
}

/* A manifest label value can still carry a nonmanifest opaque context. */
static void case_scalar_context(Generator *g, AstNode *selector, ScalarResult selected, AstNode *label)
{
    if (!cgen_checks_enabled(g, label) ||
        !semantic_type_identity(semantic_value_type_syntax(selector), label->scope)) return;
    AstNode *bounds[] = {label->kind == AST_RANGE ? label->as.range.lower : label,
        label->kind == AST_RANGE ? label->as.range.upper : NULL};
    for (size_t i = 0; i < 2 && bounds[i] && !g->failed; i++) {
        ScalarResult value = cgen_expression_value(g, bounds[i]);
        fprintf(g->out, "(void)euc_t_%zu;\n", value.value);
        cgen_check_scalar_type_arguments(g, selector, bounds[i], selected.source, value.source, bounds[i]);
        cgen_release_scalar_profile(g, value.source, bounds[i]->span);
    }
}

static void case_comparison(Generator *g, ExpressionType t, size_t selector, bool is_unsigned,
                            ConstantValue bound, const char *relation)
{
    fprintf(g->out, "euc_compare_%s(", cgen_wide(t) ? cgen_comparison(is_unsigned, cgen_unsigned_constant(bound)) : "signed");
    fprintf(g->out, "%seuc_t_%zu, ", cgen_wide(t) ? "" : "(int64_t)", selector);
    cgen_literal(g, bound);
    fprintf(g->out, ") %s 0", relation);
}

static void case_discriminant_binding(Generator *g, AstNode *arm, AggregateStorage *source,
    TypeValue *outer_inputs)
{
    AstNode *binding = arm->as.arm.discriminant;
    AstNode *shape = binding ? semantic_discriminant_type(g->context, binding) : NULL;
    if (!shape) {
        if (!g->context->diagnostics.errors)
            cgen_error(g, arm, "discriminating case arm requires labels selecting one record variant");
        else g->failed = true;
        return;
    }
    cgen_bound_counter_case(g, binding, source);
    AggregateStorage *view = cgen_aggregate_storage(g, binding->as.binding.name->symbol);
    bool existing = view && view->captured;
    if (!existing) {
        view = calloc(1, sizeof(*view));
        if (!view) { cgen_error(g, arm, "out of memory while generating a case discriminant"); return; }
        *view = (AggregateStorage){.symbol = binding->as.binding.name->symbol,
            .layout = cgen_record_storage_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = shape}, arm),
            .id = ++g->serial, .owner = g->current,
            .view = true, .reference = true, .temporary = source->temporary,
            .readonly = !(binding->flags & AST_FLAG_VAR), .value_parameter = source->value_parameter,
            .root = cgen_aggregate_root(source), .memory_scope = source->memory_scope, .next = g->aggregates};
        view->record_type = view->id; view->payload_type = ++g->serial;
        g->aggregates = view;
        view->types = cgen_array_type_values(g, shape, g->current, false);
    } else {
        view->root = cgen_aggregate_root(source); view->memory_scope = source->memory_scope;
        view->temporary = source->temporary;
    }
    size_t id = view->id;
    fprintf(g->out, "EucRecordType euc_case_type_%zu; EucRecordConstant euc_case_tag_%zu;\n"
        "EucRecordValue euc_case_value_%zu = euc_record_variant_view(", id, id, id);
    cgen_record_value_expression(g, source);
    fprintf(g->out, ", &euc_case_type_%zu, &euc_case_tag_%zu, ", id, id);
    cgen_location(g, binding->span); fputs(");\n", g->out);
    bool expected_view = source->payload_type && source->payload_type != source->record_type;
    if (expected_view) {
        fprintf(g->out, "EucRecordType euc_case_expected_%zu = *(euc_type_%zu->alternative_count ? "
            "euc_record_variant_alternative(euc_type_%zu, euc_record_variant_tag(euc_case_value_%zu, ",
            id, source->record_type, source->record_type, id);
        cgen_location(g, binding->span); fputs("), ", g->out); cgen_location(g, binding->span);
        fprintf(g->out, ") : euc_type_%zu);\neuc_case_expected_%zu.variant_tag = euc_case_value_%zu.type->variant_tag;\n",
            source->record_type, id, id);
    }
    fprintf(g->out, "%seuc_type_%zu = ", existing ? "" : "const EucRecordType *", id);
    if (expected_view) fprintf(g->out, "&euc_case_expected_%zu;\n", id);
    else fprintf(g->out, "euc_case_value_%zu.type;\n", id);
    fprintf(g->out, "%seuc_a_%zu = euc_case_value_%zu.data; %seuc_ai_%zu = euc_case_value_%zu.flags;\n"
        "(void)euc_type_%zu; (void)euc_a_%zu; (void)euc_ai_%zu;\n",
        existing ? "" : "unsigned char *", id, id, existing ? "" : "bool *", id, id, id, id, id);
    fprintf(g->out, "%seuc_type_%zu = euc_case_value_%zu.type; (void)euc_type_%zu;\n",
        existing ? "" : "const EucRecordType *", view->payload_type, id, view->payload_type);
    RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &view->layout), arm);
    Symbol *tag_symbol = layout->definition->variant->as.variant.tag->symbol;
    Symbol *tag_formal = tag_symbol && tag_symbol->declaration &&
        tag_symbol->declaration->kind == AST_CONST_DECL && tag_symbol->declaration->as.declaration.names ?
        tag_symbol->declaration->as.declaration.names->symbol : NULL;
    for (TypeValue *t = view->types; t && !g->failed; t = t->next) {
        if (t->formal == tag_formal) {
            size_t value = cgen_record_tag_value(g, view, t->type, t->is_unsigned, binding);
            if (!existing) fprintf(g->out, "const %s ", cgen_native_ctype(g, t->type, t->is_unsigned));
            fprintf(g->out, "euc_t_%zu = euc_t_%zu", t->id, value);
        } else {
            TypeValue *original = source->types;
            while (original && original->formal != t->formal) original = original->next;
            if (!original) {
                /* A nested field's lexical descriptor contains its child
                 * inputs; outer alias inputs belong to the frozen root. */
                original = outer_inputs;
                while (original && original->formal != t->formal) original = original->next;
            }
            if (original) {
                size_t value = cgen_convert(g, original->id, original->is_unsigned, t->is_unsigned, binding);
                if (!existing) fprintf(g->out, "const %s ", cgen_native_ctype(g, t->type, t->is_unsigned));
                fprintf(g->out, "euc_t_%zu = euc_t_%zu;\n(void)euc_t_%zu;\n", t->id, value, t->id);
                continue;
            }
            size_t index;
            if (!cgen_record_argument_position(layout, t->formal, &index)) {
                cgen_error(g, arm, "case discriminant is missing a frozen type parameter"); break;
            }
            if (!existing) fprintf(g->out, "const %s ", cgen_native_ctype(g, t->type, t->is_unsigned));
            fprintf(g->out, "euc_t_%zu = ", t->id);
            cgen_record_argument_scalar(g, t, id, index);
        }
        fprintf(g->out, ";\n(void)euc_t_%zu;\n", t->id);
    }
}

static size_t case_match(Generator *g, AggregateStorage *selector, ScalarResult selected,
    AstNode *site, AstNode *label, ExpressionType type, bool emit)
{
    /* Bind the already evaluated selector for the ordinary equality emitter.
     * No recipe or function call is evaluated again for another label. */
    Symbol symbol = {.kind = SYMBOL_VARIABLE, .scope = site->scope, .span = site->span};
    AstNode left = {.kind = AST_NAME, .symbol = &symbol, .scope = site->scope,
        .span = site->span, .expression_type = type, .expression_type_state = 2};
    AstNode equality = {.kind = AST_BINARY, .scope = label->scope, .span = label->span, .operator_span = label->span,
        .as.binary = {.op = AST_EQUAL, .left = &left, .right = label}};
    CallBinding binding = {.symbol = &symbol, .array = selector, .value = selected.value,
        .pointer_identity = selected.pointer_identity, .pointer_collection = selected.pointer_collection,
        .next = g->call_bindings};
    g->call_bindings = &binding;
    ExpressionType result_type = semantic_expression_type(g->context, &equality);
    size_t result = 0;
    if (result_type.kind == TYPE_ERROR) g->failed = true;
    else if (emit) result = cgen_expression(g, &equality);
    else if (type.kind == TYPE_POINTER && cgen_checks_enabled(g, label) &&
        semantic_pointer_type_equality(g->context, type, semantic_expression_type(g->context, label)) != SCALAR_TYPES_EQUAL) {
        ScalarResult marker = cgen_expression_value(g, label);
        fprintf(g->out, "(void)euc_t_%zu;\n", marker.value);
        cgen_check_pointer_value_types(g, type, &left, semantic_expression_type(g->context, label), label,
            NULL, selected.pointer_identity, marker.pointer_identity);
        cgen_release_scalar_profile(g, marker.source, label->span);
    }
    cgen_restore_call_bindings(g, &binding);
    g->call_bindings = binding.next;
    return result;
}

static void emit_case_body(Generator *g, AstNode *n, AggregateStorage *discriminated,
    TypeValue *outer_inputs)
{
    AstNode *selector = n->as.case_stmt.selector;
    ExpressionType t = semantic_expression_type(g->context, selector);
    ValueCleanup *temporaries = g->value_cleanups;
    AggregateStorage *aggregate = (t.kind == TYPE_ARRAY || t.kind == TYPE_RECORD) ? cgen_aggregate_value(g, selector) : NULL;
    if (g->failed) return;
    ScalarResult selected = aggregate ? (ScalarResult){0} : cgen_expression_value(g, selector);
    size_t value = selected.value;
    bool equality = aggregate || t.kind == TYPE_SET || t.kind == TYPE_POINTER;
    bool is_unsigned = g->last_unsigned, singles = true;
    CaseArm *arms = NULL, **arm_tail = &arms, *otherwise = NULL;
    CaseInterval *labels = NULL, **label_tail = &labels;
    for (AstNode *a = n->as.case_stmt.arms; a && !g->failed; a = a->next) {
        CaseArm *arm = calloc(1, sizeof(*arm));
        if (!arm) { cgen_error(g, a, "out of memory while generating case arms"); break; }
        *arm = (CaseArm){.node = a, .label = ++g->serial};
        *arm_tail = arm;
        arm_tail = &arm->next;
        if (a->flags & AST_FLAG_OTHERWISE) { otherwise = arm; continue; }
        for (AstNode *l = a->as.arm.labels->as.list.items; l && !g->failed; l = l->next) {
            AstNode *lo = l->kind == AST_RANGE ? l->as.range.lower : l;
            AstNode *hi = l->kind == AST_RANGE ? l->as.range.upper : l;
            ConstantValue lower, upper;
            CaseValueKey key = {0};
            size_t match = 0;
            if (equality) {
                if (l->kind == AST_RANGE) {
                    cgen_error_report(g, l, REPORT_CASE_STATEMENTS, "case label range must use a simple type"); break;
                }
                if (constant_classify(l, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST) {
                    cgen_error_report(g, l, REPORT_CASE_STATEMENTS, "case label must be manifest"); break;
                }
                if (t.kind == TYPE_SET) case_scalar_context(g, selector, selected, l);
                match = case_match(g, aggregate, selected, selector, l, t, true);
                if (g->failed) break;
                AggregateStorage *label = aggregate ? cgen_aggregate_value(g, l) : NULL;
                if (!cgen_case_value_key(g, l, label, &key)) { free(key.items); break; }
                lower = upper = (ConstantValue){0};
            } else {
                if (!case_value(g, lo, t, selected.source, &lower)) break;
                if (hi == lo) upper = lower;
                else if (!case_value(g, hi, t, selected.source, &upper)) break;
                if (!discriminated) case_scalar_context(g, selector, selected, l);
                if (g->failed) break;
            }
            int order = 0;
            if (!equality && !constant_compare(lower, upper, &order)) {
                cgen_error_report(g, l, REPORT_CASE_STATEMENTS, "incompatible case label bounds"); break;
            }
            if (order > 0) continue;
            if (t.kind == TYPE_INTEGER &&
                ((is_unsigned && (lower.negative || upper.negative)) ||
                 (!is_unsigned && (cgen_unsigned_constant(lower) || cgen_unsigned_constant(upper))))) {
                cgen_error(g, l, "case label is outside the selector's runtime domain");
                break;
            }
            for (CaseInterval *p = labels; p; p = p->next) {
                int before, after;
                bool overlap = equality ? cgen_case_value_equal(&key, &p->key) :
                    constant_compare(lower, p->upper, &before) &&
                    constant_compare(upper, p->lower, &after) && before <= 0 && after >= 0;
                if (overlap) {
                    cgen_error_report(g, l, REPORT_CASE_STATEMENTS, "case labels overlap");
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, p->node->span,
                                    "previous overlapping label is here");
                    break;
                }
            }
            if (g->failed) { free(key.items); break; }
            CaseInterval *interval = malloc(sizeof(*interval));
            if (!interval) { free(key.items); cgen_error(g, l, "out of memory while generating case labels"); break; }
            *interval = (CaseInterval){.node = l, .arm = arm, .lower = lower, .upper = upper, .key = key, .match = match};
            *label_tail = interval;
            label_tail = &interval->next;
            singles = singles && order == 0;
        }
        if (!equality && !discriminated && !g->failed && a->as.arm.end_label)
            case_scalar_context(g, selector, selected, a->as.arm.end_label);
        if (equality && !g->failed && a->as.arm.end_label) {
            AstNode *marker = a->as.arm.end_label;
            if (marker->kind == AST_RANGE) {
                cgen_error_report(g, marker, REPORT_CASE_STATEMENTS, "case end marker range must use a simple type"); break;
            }
            if (t.kind == TYPE_SET) case_scalar_context(g, selector, selected, marker);
            AggregateStorage *end_value = aggregate ? cgen_aggregate_value(g, marker) : NULL;
            if (aggregate && end_value)
                cgen_array_compatible_mode(g, aggregate, end_value, marker, VALUE_COMPARISON);
            else case_match(g, NULL, selected, selector, marker, t, false);
            CaseValueKey key = {0};
            if (!g->failed) cgen_case_value_key(g, marker, end_value, &key);
            bool matched = false;
            for (CaseInterval *l = labels; l; l = l->next)
                if (l->arm == arm && cgen_case_value_equal(&key, &l->key)) matched = true;
            if (!g->failed && !matched) {
                cgen_error_report(g, marker, REPORT_CASE_STATEMENTS, "case end marker does not match any opening label");
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, a->as.arm.labels->span,
                    "opening case labels are specified here");
            }
            free(key.items);
        }
    }
    if (aggregate && !labels) cgen_array_ready(g, aggregate, selector);
    if (equality && !aggregate && !labels) fprintf(g->out, "(void)euc_t_%zu;\n", value);
    cgen_release_scalar_profile(g, selected.source, selector->span);
    if (aggregate || t.kind == TYPE_POINTER) cgen_release_value_temporaries(g, temporaries, 0, selector->span);
    if (!g->failed) {
        bool checked = cgen_checks_enabled(g, n);
        size_t end = ++g->serial, fallback = otherwise ? otherwise->label : checked ? ++g->serial : end;
        fputs("{\n", g->out);
        fprintf(g->out, "if (false) goto euc_label_%zu;\n", end);
        /* Empty label ranges still have a compiled body, but no live entry. */
        for (CaseArm *a = arms; a; a = a->next) fprintf(g->out, "if (false) goto euc_label_%zu;\n", a->label);
        if (equality) {
            for (CaseInterval *l = labels; l; l = l->next)
                fprintf(g->out, "if (euc_t_%zu) goto euc_label_%zu;\n", l->match, l->arm->label);
            fprintf(g->out, "goto euc_label_%zu;\n", fallback);
        } else if (singles) {
            fprintf(g->out, "switch (%seuc_t_%zu) {\n", t.kind == TYPE_BOOLEAN ? "(int)" : "", value);
            for (CaseInterval *l = labels; l; l = l->next) {
                fputs("case ", g->out);
                cgen_literal(g, l->lower);
                fprintf(g->out, ": goto euc_label_%zu;\n", l->arm->label);
            }
            fprintf(g->out, "default: goto euc_label_%zu;\n}\n", fallback);
        } else {
            for (CaseInterval *l = labels; l; l = l->next) {
                fputs("if (", g->out);
                case_comparison(g, t, value, is_unsigned, l->lower, ">=");
                fputs(" && ", g->out);
                case_comparison(g, t, value, is_unsigned, l->upper, "<=");
                fprintf(g->out, ") goto euc_label_%zu;\n", l->arm->label);
            }
            fprintf(g->out, "goto euc_label_%zu;\n", fallback);
        }
        for (CaseArm *a = arms; a && !g->failed; a = a->next) {
            fprintf(g->out, "euc_label_%zu: {\n", a->label);
            CleanupScope arm_scope = {.id = ++g->serial, .loop_depth = g->loops, .parent = g->cleanup};
            FILE *arm_outer = g->out, *arm_body = tmpfile();
            if (!arm_body) { cgen_error(g, a->node, "cannot create temporary case arm output"); break; }
            g->out = arm_body;
            g->cleanup = &arm_scope;
            if (discriminated) case_discriminant_binding(g, a->node, discriminated, outer_inputs);
            cgen_statement(g, a->node->as.arm.body);
            cgen_release_scope(g, &arm_scope, cgen_scope_end(a->node->span));
            g->cleanup = arm_scope.parent;
            g->out = arm_outer;
            if (arm_scope.allocated) fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n", arm_scope.id);
            if (!g->failed) cgen_copy_output(g, arm_body, arm_outer, a->node);
            fclose(arm_body);
            fprintf(g->out, "goto euc_label_%zu;\n}\n", end);
        }
        if (!otherwise && checked) {
            fprintf(g->out, "euc_label_%zu: euc_check_fail(", fallback);
            cgen_location(g, selector->span);
            fputs(", \"case selector does not match any label\");\n", g->out);
        }
        fprintf(g->out, "euc_label_%zu: ;\n}\n", end);
    }
    while (labels) { CaseInterval *next = labels->next; free(labels->key.items); free(labels); labels = next; }
    while (arms) { CaseArm *next = arms->next; free(arms); arms = next; }
}


void cgen_release_scope(Generator *g, CleanupScope *scope, SourceSpan site)
{
    ModuleCleanup *module = scope->modules;
    ValueCleanup *value = scope->values;
    while ((module || value) && !g->failed) {
        if (module && (!value || module->order > value->order)) {
            ModuleCleanup *c = module;
            module = module->next;
            if (c->array && c->snapshot) {
                size_t transfer = 0;
                cgen_begin_reference_transfer(g, &transfer);
                cgen_module_array_references(g, c->array, transfer, false, site, 0);
                fprintf(g->out, "euc_collection_reference_commit(&euc_transfer_%zu, ", transfer);
                cgen_location(g, site); fputs(");\n", g->out);
            } else if (c->array) cgen_module_array_finalize(g, c->array, site);
            else cgen_module_finalize(g, cgen_module_place(g, c->instance).module, c->instance, site);
        } else {
            ValueCleanup *entry = value;
            value = value->next;
            cgen_release_value_cleanup(g, entry, site);
        }
    }
    if (scope->variant_guard) {
        fprintf(g->out, "euc_record_variant_unbind(&euc_variant_guard_%zu, ", scope->variant_guard);
        cgen_location(g, scope->variant_site->span); fputs(");\n", g->out);
    }
    if (scope->allocated) fprintf(g->out, "euc_memory_release(&euc_memory_%zu);\n", scope->id);
}

static void emit_case(Generator *g, AstNode *n)
{
    AstNode *selector = n->as.case_stmt.selector;
    if (selector->kind != AST_DISCRIMINANT) { emit_case_body(g, n, NULL, NULL); return; }
    CleanupScope scope = {.id = ++g->serial, .loop_depth = g->loops, .parent = g->cleanup};
    FILE *outer = g->out, *body = tmpfile();
    if (!body) { cgen_error(g, n, "cannot create temporary discriminating case output"); return; }
    ValueCleanup *case_temporaries = g->value_cleanups;
    g->out = body; g->cleanup = &scope;
    if (selector->flags & AST_FLAG_BOUND) g->binding_object = cgen_collection_binding_root(g, selector->as.binding.value);
    AggregateStorage *source = cgen_aggregate_value(g, selector->as.binding.value);
    if (source) cgen_aggregate_source_profile(g, source, selector->as.binding.value);
    g->binding_object = NULL; g->cleanup = scope.parent;
    if (!source || source->layout.index.kind != TYPE_UNKNOWN || cgen_array_element_type(g, &source->layout).kind != TYPE_RECORD) {
        if (!g->failed) {
            ExpressionType actual = semantic_expression_type(g->context, selector->as.binding.value);
            DiagnosticReportSection section = actual.kind == TYPE_REAL || actual.kind == TYPE_RECORD ||
                actual.kind == TYPE_UNKNOWN || actual.kind == TYPE_ERROR ? REPORT_NONE : REPORT_CASE_STATEMENTS;
            cgen_error_report(g, selector, section, "discriminating case requires a variant record value");
        }
        goto done;
    }
    RecordLayout *layout = cgen_record_layout(g, cgen_array_element_type(g, &source->layout), selector);
    if (!layout || !layout->definition->variant) {
        if (!g->failed) cgen_error_report(g, selector, layout ? REPORT_CASE_STATEMENTS : REPORT_NONE,
            "discriminating case requires a variant record value");
        goto done;
    }
    g->cleanup = &scope;
    AggregateStorage view = cgen_record_typed_view(g, source, selector);
    if (selector->flags & AST_FLAG_BOUND) {
        scope.variant_guard = ++g->serial; scope.variant_site = selector;
        fprintf(g->out, "EucRecordVariantBinding euc_variant_guard_%zu = euc_record_variant_bind(", scope.variant_guard);
        cgen_record_value_expression(g, &view); fputs(", ", g->out); cgen_location(g, selector->span); fputs(");\n", g->out);
    } else {
        cgen_array_ready(g, source, selector->as.binding.value);
        cgen_ensure_memory_scope(g);
        size_t id = ++g->serial, type = view.record_type;
        if (source->runtime_value || cgen_aggregate_root(source)->runtime_value) {
            type = ++g->serial;
            fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_record_type_capture(&euc_memory_%zu, euc_type_%zu, ", type, scope.id, view.record_type);
            cgen_location(g, selector->span); fputs(");\n", g->out);
        }
        fprintf(g->out, "EucRecordValue euc_case_snapshot_%zu = euc_record_value_allocate(&euc_memory_%zu, euc_type_%zu, ",
            id, scope.id, type);
        cgen_location(g, selector->span); fputs(");\neuc_record_value_snapshot_checked(", g->out);
        fprintf(g->out, "euc_case_snapshot_%zu, ", id); cgen_record_value_expression(g, &view);
        fputs(", ", g->out); cgen_value_read_location(g, selector->as.binding.value, selector->span); fputs(");\n", g->out);
        fprintf(g->out, "unsigned char *euc_a_%zu = euc_case_snapshot_%zu.data; "
            "bool *euc_ai_%zu = euc_case_snapshot_%zu.flags;\n", id, id, id, id);
        view.id = id; view.record_type = type; view.payload_type = 0; view.runtime_value = 0;
        view.module = NULL; view.value_parameter = false; view.literal = false;
        view.owner = g->current; view.root = NULL; view.value_owner = NULL;
        view.memory_owner = view.shared_binding = view.context_hold = 0;
        view.memory_scope = scope.id; view.temporary = true; view.readonly = true;
        cgen_adopt_aggregate_value(g, &view, selector);
    }
    cgen_release_value_temporaries(g, case_temporaries, 0, selector->span);
    ExpressionType type = semantic_expression_type(g->context, layout->definition->variant->as.variant.tag);
    bool is_unsigned = type.kind == TYPE_INTEGER && (type.range ? cgen_storage_unsigned(g, type, selector) :
        cgen_unsigned_constant(layout->definition->tag));
    size_t id = cgen_record_tag_value(g, &view, type, is_unsigned, selector);
    fprintf(g->out, "const %s euc_v_%zu = euc_t_%zu;\n", cgen_native_ctype(g, type, is_unsigned), id, id);
    Symbol symbol = {.kind = SYMBOL_VARIABLE, .scope = selector->scope, .span = selector->span};
    Variable *variable = calloc(1, sizeof(*variable));
    if (!variable) cgen_error(g, selector, "out of memory while generating a discriminating case selector");
    else {
        *variable = (Variable){.symbol = &symbol, .site = selector, .type = type, .id = id, .owner = g->current,
            .initialized = true, .readonly = true, .is_unsigned = is_unsigned, .next = g->variables};
        g->variables = variable;
        AstNode name = {.kind = AST_NAME, .scope = selector->scope, .span = selector->span, .symbol = &symbol,
            .expression_type = type, .expression_type_state = 2};
        AstNode simple = *n; simple.as.case_stmt.selector = &name;
        emit_case_body(g, &simple, &view, cgen_aggregate_root(source)->types);
        Variable **link = &g->variables;
        while (*link && *link != variable) link = &(*link)->next;
        if (*link) *link = variable->next;
        free(variable);
    }
    cgen_release_scope(g, &scope, cgen_scope_end(n->span));
done:
    g->out = outer; g->cleanup = scope.parent;
    if (!g->failed) {
        fputs("{\n", outer);
        if (scope.allocated) fprintf(outer, "EucMemoryScope euc_memory_%zu = {0};\n", scope.id);
        cgen_copy_output(g, body, outer, n); fputs("}\n", outer);
    }
    fclose(body);
}

static void release_scopes(Generator *g, bool loop_exit, SourceSpan site)
{
    for (CleanupScope *scope = g->cleanup; scope; scope = scope->parent) {
        /* Routine-owned parameter snapshots remain live through postconditions. */
        if (!loop_exit && !scope->parent) break;
        if (loop_exit && scope->loop_depth < g->loops) break;
        cgen_release_scope(g, scope, site);
    }
}

static void statement_body(Generator *g, AstNode *n)
{
    if (!n || g->failed) return;
    switch (n->kind) {
    case AST_SCOPE: {
        CleanupScope scope = {.id = ++g->serial, .loop_depth = g->loops, .parent = g->cleanup};
        FILE *outer = g->out, *body = tmpfile();
        if (!body) { cgen_error(g, n, "cannot create temporary scope output"); break; }
        g->out = body;
        g->cleanup = &scope;
        for (AstNode *d = n->as.scope.declarations; d && !g->failed; d = d->next) cgen_declaration(g, d);
        statements(g, n->as.scope.statements);
        cgen_release_scope(g, &scope, cgen_scope_end(n->span));
        g->cleanup = scope.parent;
        g->out = outer;
        fputs("{\n", outer);
        if (scope.allocated) fprintf(outer, "EucMemoryScope euc_memory_%zu = {0};\n", scope.id);
        cgen_copy_output(g, body, outer, n);
        fclose(body);
        fputs("}\n", outer);
        break;
    }
    case AST_BLOCK: case AST_INITIAL_ACTION: case AST_FINAL_ACTION:
        cgen_statement(g, n->as.single.value); break;
    case AST_ROUTINE_BODY:
        cgen_statement(g, n->as.routine.pre);
        cgen_statement(g, n->as.routine.body);
        cgen_statement(g, n->as.routine.post);
        break;
    case AST_ASSIGN: {
        AstNode *target = n->as.assignment.target;
        AstNode *shape = semantic_component_shape(g->context, target);
        if (shape && shape->kind == AST_MODULE_TYPE) { cgen_module_assign(g, n, false); break; }
        AggregateStorage *array = cgen_aggregate_storage(g, target->symbol);
        if (array) array = cgen_module_aggregate_value(g, target, array);
        if (!array && (semantic_expression_type(g->context, target).kind == TYPE_ARRAY ||
                       semantic_expression_type(g->context, target).kind == TYPE_RECORD))
            array = cgen_aggregate_value(g, target);
        if (array) cgen_value_assign(g, cgen_aggregate_place(g, array), n->as.assignment.value);
        else {
            Variable *value = cgen_scalar_target(g, target);
            if (!value) { cgen_error(g, n, "C generation requires a scalar variable assignment target"); break; }
            cgen_value_assign(g, cgen_native_place(g, value), n->as.assignment.value);
        }
        break;
    }
    case AST_CALL_STATEMENT: {
        AstNode *value = n->as.single.value;
        AstNode *callee = value->kind == AST_APPLY ? value->as.apply.callee : value;
        if (callee->symbol && (callee->symbol->standard == STANDARD_WRITE ||
            callee->symbol->standard == STANDARD_WRITE_LN)) cgen_output_call(g, value, callee->symbol);
        else if (callee->symbol && (callee->symbol->standard == STANDARD_READ ||
            callee->symbol->standard == STANDARD_READ_LN)) cgen_input_call(g, value, callee->symbol);
        else if (callee->symbol && semantic_file_data_operation(callee->symbol->standard)) cgen_io_data_call(g, value);
        else if (callee->symbol && callee->symbol->standard == STANDARD_IO_FLUSH) cgen_io_flush_call(g, value);
        else if (callee->symbol && (callee->symbol->standard == STANDARD_COLLECTION_NEW ||
            callee->symbol->standard == STANDARD_COLLECTION_FREE)) cgen_collection_call(g, value);
        else if (callee->symbol && standard_io_query(callee->symbol->standard)) {
            size_t result = cgen_expression(g, value);
            fprintf(g->out, "(void)euc_t_%zu;\n", result);
        }
        else if (!cgen_routine(g, callee->symbol)) cgen_error(g, n, "C generation requires a known routine call");
        else (void)cgen_expression_mode(g, value, true);
        break;
    }
    case AST_RETURN: {
        Routine *r = g->current;
        if (!r) { cgen_error_report(g, n, REPORT_ESCAPE_STATEMENTS,
            "C generation requires return inside a declared routine"); break; }
        if (n->as.transfer.value) {
            if (!r->array_result && !r->result && !r->module_result) {
                cgen_error_report(g, n, REPORT_ESCAPE_STATEMENTS,
                    "return with a value requires a function result"); break;
            }
            if (r->module_result) {
                AstNode assignment = {.kind = AST_ASSIGN, .scope = n->scope, .span = n->span,
                    .as.assignment = {.target = r->symbol->declaration->as.declaration.result->as.declaration.names,
                        .value = n->as.transfer.value}};
                cgen_module_assign(g, &assignment, false);
            } else {
                ValuePlace result = r->array_result ? cgen_aggregate_place(g, r->array_result) : cgen_native_place(g, r->result);
                cgen_value_assign(g, result, n->as.transfer.value);
            }
        }
        release_scopes(g, false, n->span);
        fprintf(g->out, "goto euc_return_%zu;\n", r->id);
        break;
    }
    case AST_ASSERT: case AST_PRECONDITION: case AST_POSTCONDITION: {
        if (!g->checks || !semantic_checking_enabled(n->scope)) break;
        if (!n->as.assertion.condition) break;
        size_t condition = cgen_expression(g, n->as.assertion.condition);
        fprintf(g->out, "if (EUC_CHECKS) if (!euc_t_%zu) euc_check_fail(", condition);
        cgen_location(g, n->span);
        fputs(", \"assertion failed\");\n", g->out);
        break;
    }
    case AST_IF: {
        size_t end = ++g->serial;
        fputs("{\n", g->out);
        cgen_observe_control(g, n, CGEN_IF_BEGIN, 0, true);
        for (AstNode *b = n->as.list.items; b && !g->failed; b = b->next) {
            size_t next = ++g->serial;
            size_t condition = 0;
            if (b->as.branch.condition) {
                condition = cgen_expression(g, b->as.branch.condition);
                fprintf(g->out, "if (!euc_t_%zu) goto euc_label_%zu;\n", condition, next);
            }
            cgen_observe_control(g, b, CGEN_BRANCH_BEGIN, condition, true);
            cgen_statement(g, b->as.branch.body);
            cgen_observe_control(g, b, CGEN_BRANCH_END, condition, true);
            fprintf(g->out, "goto euc_label_%zu;\n", end);
            if (b->as.branch.condition) fprintf(g->out, "euc_label_%zu: ;\n", next);
        }
        cgen_observe_control(g, n, CGEN_IF_END, 0, true);
        fprintf(g->out, "euc_label_%zu: ;\n}\n", end);
        break;
    }
    case AST_LOOP:
        fputs("for (;;) {\n", g->out);
        g->loops++;
        cgen_statement(g, n->as.single.value);
        g->loops--;
        fputs("}\n", g->out);
        break;
    case AST_FOR: emit_for(g, n); break;
    case AST_CASE: emit_case(g, n); break;
    case AST_EXIT:
        if (!g->loops) { cgen_error_report(g, n, REPORT_ESCAPE_STATEMENTS,
            "exit requires an enclosing loop"); break; }
        if (n->as.transfer.value) { cgen_error(g, n, "C generation does not yet support this exit form"); break; }
        release_scopes(g, true, n->span);
        fputs("break;\n", g->out);
        break;
    default: cgen_error(g, n, "C generation does not yet support this statement"); break;
    }
}

/* A receiver obtained from a pointer-valued function stays owned until the
 * complete assignment or call has used its lvalue. Other expressions release
 * their intermediate owned results at their own evaluation boundary. */
void cgen_statement(Generator *g, AstNode *node)
{
    AstNode *reference = g->reference_site;
    g->reference_site = node;
    ValueCleanup *saved = g->value_cleanups;
    if (node && (node->kind == AST_RETURN || node->kind == AST_EXIT) && node->as.transfer.guard) {
        /* Manual 9.1.3 defines S when B as if B then S end if. Keep result
         * temporaries and their cleanup inside the selected branch scope. */
        AstNode transfer = *node;
        transfer.next = NULL;
        transfer.as.transfer.guard = NULL;
        AstNode scope = {.kind = AST_SCOPE, .scope = node->scope, .span = node->span,
            .as.scope = {.statements = &transfer}};
        AstNode branch = {.kind = AST_BRANCH, .scope = node->scope, .span = node->span,
            .as.branch = {.condition = node->as.transfer.guard, .body = &scope}};
        AstNode conditional = {.kind = AST_IF, .scope = node->scope, .span = node->span,
            .as.list = {.items = &branch}};
        cgen_statement(g, &conditional);
    } else statement_body(g, node);
    if (node && (node->kind == AST_ASSIGN || node->kind == AST_CALL_STATEMENT))
        cgen_release_value_temporaries(g, saved, 0, node->span);
    g->reference_site = reference;
}

static void statements(Generator *g, AstNode *list)
{
    for (AstNode *n = list; n && !g->failed; n = n->next) cgen_statement(g, n);
}
