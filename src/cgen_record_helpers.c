#include "cgen_record_helpers.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_collections.h"
#include "cgen_expressions.h"
#include <stdlib.h>
#include <string.h>

/* Record helper emission borrows layouts and owns its temporary initializer
 * bindings. Layout analysis and helper dependency scheduling stay separate. */
typedef struct RecordInitializerContext {
    Variable *variables;
    Binding *bindings;
    CallBinding *call_bindings;
    AggregateStorage *aggregates;
    bool global_declarations, initializer_context;
} RecordInitializerContext;

void cgen_record_constant_storage(Generator *g, RecordLayout *record)
{
    for (RecordField *field = record->fields; field && !g->failed; field = field->next) {
        if (!field->component->is_constant || !field->array || field->runtime_constant ||
            cgen_aggregate_storage(g, field->component->name->symbol)) continue;
        AggregateStorage *value = calloc(1, sizeof(*value));
        if (!value) { cgen_error(g, field->component->name, "out of memory while storing a constant record component"); return; }
        *value = (AggregateStorage){.symbol = cgen_storage_symbol(field->component->name->symbol), .layout = *field->array,
            .id = ++g->serial, .global = true, .literal = true, .readonly = true, .value_parameter = true,
            .next = g->aggregates};
        g->aggregates = value;
        value->types = cgen_array_type_values(g, field->component->name->symbol->declaration->as.declaration.type, NULL, false);
        for (TypeValue *t = value->types; t && !g->failed; t = t->next) {
            ConstantValue argument = constant_evaluate(t->argument, &g->context->diagnostics);
            if (!cgen_ctype(t->type) || constant_classify(t->argument, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
                argument.kind == CONSTANT_UNKNOWN || argument.kind == CONSTANT_ERROR) {
                cgen_error(g, t->argument, "C generation requires manifest scalar prototype arguments in record constants"); return;
            }
            fprintf(g->globals, "static const %s euc_t_%zu = ", cgen_type_value_ctype(g, t), t->id);
            cgen_literal(g, argument);
            fputs(";\n", g->globals);
        }
        fprintf(g->globals, "static const %s euc_a_%zu[%zu] = ",
            cgen_native_ctype(g, cgen_array_element_type(g, &value->layout), value->layout.is_unsigned), value->id,
            value->layout.count ? value->layout.count : 1);
        if (field->component->type.kind == TYPE_RECORD) fputc('{', g->globals);
        fputs(field->initial_data, g->globals);
        if (field->component->type.kind == TYPE_RECORD) fputc('}', g->globals);
        fputs(";\n", g->globals);
    }
}

static bool record_dependency_environment(Generator *g, RecordDependency *dependency)
{
    if (!dependency->array || cgen_array_element_type(g, dependency->array).kind != TYPE_RECORD) return false;
    RecordLayout *record = cgen_record_layout(g, cgen_array_element_type(g, dependency->array), dependency->name);
    return record && (record->type_owner || record->dynamic || dependency->capture_type);
}

static void record_initializer_begin(Generator *g, RecordLayout *record, RecordInitializerContext *saved)
{
    *saved = (RecordInitializerContext){g->variables, g->bindings, g->call_bindings, g->aggregates,
        g->global_declarations, g->initializer_context};
    g->variables = NULL; g->bindings = NULL; g->call_bindings = NULL;
    g->global_declarations = false; g->initializer_context = true;
    for (RecordDependency *d = record->dependencies; d && !g->failed; d = d->next) {
        if (d->array) {
            AggregateStorage *value = calloc(1, sizeof(*value));
            if (!value) { cgen_error(g, d->name, "out of memory while binding record initializer aggregates"); break; }
            *value = (AggregateStorage){.symbol = cgen_storage_symbol(d->name->symbol), .layout = *d->array, .types = d->types, .id = d->id,
                .readonly = true, .value_parameter = true, .temporary = true, .view = true,
                .owner = g->current, .next = g->aggregates};
            g->aggregates = value;
            if (record_dependency_environment(g, d)) {
                value->record_type = d->id;
                fprintf(g->out, "(void)euc_type_%zu;\n", d->id);
            }
            fprintf(g->out, "(void)euc_a_%zu;\n", d->id);
            for (TypeValue *t = d->types; t; t = t->next) fprintf(g->out, "(void)euc_t_%zu;\n", t->id);
            for (ArrayLayout *layout = d->array; layout; layout = layout->child)
                if (layout->dynamic) fprintf(g->out, "(void)euc_shape_%zu;\n", layout->runtime_id);
            continue;
        }
        Variable *value = calloc(1, sizeof(*value));
        if (!value) { cgen_error(g, d->name, "out of memory while binding record initializer constants"); break; }
        *value = (Variable){.symbol = cgen_storage_symbol(d->name->symbol), .type = d->type, .id = d->id,
            .is_unsigned = d->is_unsigned, .initialized = true, .owner = g->current, .next = g->variables};
        g->variables = value;
        fprintf(g->out, "(void)euc_v_%zu;\n", d->id);
    }
    for (RecordField *field = record->fields; field && !g->failed; field = field->next) {
        if (field->component->is_constant) continue;
        size_t id = ++g->serial;
        if (field->array) {
            AggregateStorage *view = calloc(1, sizeof(*view));
            if (!view) { cgen_error(g, field->component->name, "out of memory while binding record initializer storage"); break; }
            *view = (AggregateStorage){.symbol = field->component->name->symbol, .layout = *field->array, .field = field,
                .id = id, .owner = g->current, .view = true, .next = g->aggregates};
            g->aggregates = view;
            fprintf(g->out, "%s *euc_a_%zu = %svalue->euc_f_%zu;\n"
                "bool *euc_ai_%zu = flags + (size_t)%zu;\n(void)euc_a_%zu; (void)euc_ai_%zu;\n",
                cgen_native_ctype(g, cgen_array_element_type(g, &view->layout), view->layout.is_unsigned), id,
                field->component->type.kind == TYPE_RECORD ? "&" : "", field->slot, id, field->index, id, id);
        } else {
            Variable *value = calloc(1, sizeof(*value));
            if (!value) { cgen_error(g, field->component->name, "out of memory while binding record initializer storage"); break; }
            *value = (Variable){.symbol = field->component->name->symbol, .type = field->component->type, .is_unsigned = field->is_unsigned,
                .id = id, .reference = true, .field = field, .owner = g->current, .next = g->variables};
            g->variables = value;
            fprintf(g->out, "%s *euc_v_%zu = &value->euc_f_%zu;\n"
                "bool *euc_i_%zu = flags + (size_t)%zu;\n(void)euc_v_%zu; (void)euc_i_%zu;\n",
                cgen_native_ctype(g, value->type, value->is_unsigned), id, field->slot, id, field->index, id, id);
        }
    }
}

static void record_initializer_end(Generator *g, RecordInitializerContext *saved)
{
    while (g->variables) { Variable *next = g->variables->next; free(g->variables); g->variables = next; }
    while (g->bindings) { Binding *next = g->bindings->next; free(g->bindings); g->bindings = next; }
    cgen_restore_call_bindings(g, NULL);
    AggregateStorage **link = &g->aggregates;
    while (*link && *link != saved->aggregates) {
        AggregateStorage *array = *link;
        if (array->global && array->symbol) link = &array->next;
        else { *link = array->next; free(array); }
    }
    g->variables = saved->variables; g->bindings = saved->bindings; g->call_bindings = saved->call_bindings;
    g->global_declarations = saved->global_declarations; g->initializer_context = saved->initializer_context;
}

size_t cgen_record_dependency_type_position(RecordLayout *record, RecordDependency *dependency)
{
    size_t position = 0;
    for (RecordDependency *d = record->dependencies; d; d = d->next) position++;
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) position++;
    for (RecordDependency *d = record->dependencies; d != dependency; d = d->next)
        for (TypeValue *t = d->types; t; t = t->next) position++;
    return position;
}

static void record_constant_scalar(Generator *g, TypeValue *type, size_t environment,
    size_t position, bool argument)
{
    bool structured = cgen_structured_type_value(type->type);
    if (!structured) cgen_record_native_read_begin(g, type->type, type->is_unsigned);
    if (argument) {
        fprintf(g->out, "euc_record_prototype_view(euc_type_%zu, (size_t)%zu, ", environment, position);
        cgen_location(g, type->argument ? type->argument->span : g->context->program->span);
        fputc(')', g->out);
    } else fprintf(g->out, "(EucRecordValue){.type = euc_type_%zu->environment[%zu].type, "
        ".data = (void *)euc_type_%zu->environment[%zu].data, .initialized = true, .readonly = true}",
        environment, position, environment, position);
    if (!structured)
        cgen_record_native_read_end(g, type->type, type->argument ? type->argument : g->context->program);
}

void cgen_record_environment_scalar(Generator *g, TypeValue *type, size_t environment, size_t position)
{
    record_constant_scalar(g, type, environment, position, false);
}

void cgen_record_argument_scalar(Generator *g, TypeValue *type, size_t environment, size_t position)
{
    record_constant_scalar(g, type, environment, position, true);
}

static void record_environment_type(Generator *g, size_t environment, size_t index, size_t depth)
{
    fprintf(g->out, "euc_type_%zu->environment[%zu].type", environment, index);
    for (size_t i = 0; i < depth; i++) fputs("->element", g->out);
}

static void record_environment_bound(Generator *g, size_t environment, size_t index, size_t depth, bool upper)
{
    fputc('(', g->out); record_environment_type(g, environment, index, depth);
    fprintf(g->out, "->%s.negative ? UINT64_C(0) - ", upper ? "upper" : "lower");
    record_environment_type(g, environment, index, depth);
    fprintf(g->out, "->%s.magnitude : ", upper ? "upper" : "lower");
    record_environment_type(g, environment, index, depth);
    fprintf(g->out, "->%s.magnitude)", upper ? "upper" : "lower");
}

static size_t record_binding_position(RecordLayout *record, RecordDependency *dependency)
{
    size_t position = 0;
    for (RecordDependency *d = record->dependencies; d; d = d->next) {
        position++;
        for (TypeValue *t = d->types; t; t = t->next) position++;
    }
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) position++;
    for (RecordDependency *d = record->dependencies; d != dependency; d = d->next)
        if (d->shared) position++;
    return position;
}

void cgen_record_dependency_binding(Generator *g, RecordLayout *record,
    RecordDependency *dependency, size_t environment)
{
    if (environment) {
        fprintf(g->out, "euc_shared_record_binding(euc_type_%zu, (size_t)%zu, ",
            environment, record_binding_position(record, dependency));
        cgen_location(g, dependency->name->span); fputc(')', g->out);
        return;
    }
    Symbol *symbol = dependency->binding_source ? dependency->binding_source->symbol : dependency->name->symbol;
    CallBinding *bound = cgen_call_binding(g, symbol);
    if (bound && bound->shared_binding) {
        fprintf(g->out, "euc_binding_%zu", bound->shared_binding); return;
    }
    ModuleInstance *module = cgen_module_instance(g, symbol);
    if (module && module->shared_binding) {
        fprintf(g->out, "euc_binding_%zu", module->id); return;
    }
    AggregateStorage *array = cgen_aggregate_storage(g, symbol);
    if (array && array->shared_binding) {
        fprintf(g->out, "euc_binding_%zu", array->shared_binding); return;
    }
    Variable *scalar = cgen_variable(g, symbol);
    if (scalar && scalar->shared) {
        fputs("euc_shared_binding_from_pointer(", g->out); cgen_variable_address(g, scalar); fputc(')', g->out);
        return;
    }
    cgen_error(g, dependency->name, "C generation cannot locate a shared record initializer binding");
}

void cgen_record_initializer_arguments(Generator *g, RecordLayout *record, size_t environment)
{
    size_t index = 0;
    for (RecordDependency *d = record->dependencies; d && !g->failed; d = d->next, index++) {
        if (environment && !d->array) {
            fputs(", ", g->out);
            TypeValue type = {.type = d->type, .is_unsigned = d->is_unsigned, .argument = d->name};
            cgen_record_environment_scalar(g, &type, environment, index);
            continue;
        }
        if (d->array) {
            if (environment) {
                fprintf(g->out, ", (const %s *)euc_type_%zu->environment[%zu].data",
                    cgen_native_ctype(g, cgen_array_element_type(g, d->array), d->array->is_unsigned), environment, index);
                size_t depth = 0;
                for (ArrayLayout *a = d->array; a; a = a->child, depth++) {
                    if (!a->dynamic) continue;
                    fputs(", (EucArrayDimension){", g->out);
                    record_environment_bound(g, environment, index, depth, false); fputs(", ", g->out);
                    record_environment_bound(g, environment, index, depth, true); fputs(", ", g->out);
                    record_environment_type(g, environment, index, depth); fputs("->length, ", g->out);
                    record_environment_type(g, environment, index, depth);
                    fputs("->size / ", g->out);
                    size_t dimensions = 0;
                    for (ArrayLayout *leaf = d->array; leaf; leaf = leaf->child) dimensions++;
                    record_environment_type(g, environment, index, dimensions);
                    fputs("->size}", g->out);
                }
                if (record_dependency_environment(g, d)) {
                    fputs(", ", g->out);
                    record_environment_type(g, environment, index, d->array->index.kind == TYPE_UNKNOWN ? 0 : depth);
                }
                size_t position = cgen_record_dependency_type_position(record, d);
                for (TypeValue *t = d->types; t; t = t->next) {
                    fputs(", ", g->out); cgen_record_environment_scalar(g, t, environment, position++);
                }
                continue;
            }
            AggregateStorage *source = cgen_aggregate_storage(g, d->name->symbol);
            if (!cgen_aggregate_accessible(g, source)) {
                cgen_error(g, d->name, "C generation cannot locate a record initializer aggregate"); break;
            }
            fprintf(g->out, ", euc_a_%zu", source->id);
            ArrayLayout *actual = &source->layout;
            for (ArrayLayout *layout = d->array; layout && actual; layout = layout->child, actual = actual->child) {
                if (!layout->dynamic) continue;
                if (actual->dynamic) fprintf(g->out, ", euc_shape_%zu", actual->runtime_id);
                else {
                    fputs(", (EucArrayDimension){(uint64_t)", g->out); cgen_literal(g, actual->lower);
                    fputs(", (uint64_t)", g->out); cgen_literal(g, actual->upper);
                    fprintf(g->out, ", (size_t)%zu, (size_t)%zu}", actual->length, actual->count);
                }
            }
            if (record_dependency_environment(g, d)) {
                if (!source->record_type) { cgen_error(g, d->name, "initializer source has no runtime type environment"); break; }
                fprintf(g->out, ", euc_type_%zu", source->record_type);
            }
            TypeValue *actual_type = source->types;
            for (TypeValue *t = d->types; t && !g->failed; t = t->next) {
                if (!actual_type) { cgen_error(g, d->name, "initializer capture is missing frozen type arguments"); break; }
                fprintf(g->out, ", euc_t_%zu", actual_type->id);
                actual_type = actual_type->next;
            }
            continue;
        }
        CallBinding *bound = cgen_call_binding(g, d->name->symbol);
        if (bound && bound->value) {
            fprintf(g->out, ", euc_t_%zu", bound->value);
            continue;
        }
        Variable *v = cgen_variable(g, d->name->symbol);
        if (!v) { cgen_error(g, d->name, "C generation cannot locate a record initializer constant"); break; }
        fputs(", ", g->out);
        bool known = !cgen_value_read_checks_enabled(g, d->name) ||
            (v->initialized && (v->global ? !g->current : v->owner == g->current));
        if (!known) fprintf(g->out, "euc_read_%s(", cgen_wide(v->type) ?
            (v->is_unsigned ? "unsigned" : "signed") : v->type.kind == TYPE_CHAR ? "char" : "boolean");
        cgen_variable_value(g, v);
        if (!known) {
            fputs(", ", g->out); cgen_initialized_value(g, v); fputs(", ", g->out);
            cgen_location(g, d->name->span); fputc(')', g->out);
        }
    }
}

static void record_child_initialize(Generator *g, RecordField *field, RecordLayout *nested)
{
    if (field->component->type.kind == TYPE_RECORD)
        fprintf(g->out, "euc_record_initialize_%zu(&value->euc_f_%zu, flags + (size_t)%zu",
            nested->id, field->slot, field->index);
    else fprintf(g->out, "for (size_t i = 0; i < (size_t)%zu; ++i) "
        "euc_record_initialize_%zu(&value->euc_f_%zu[i], flags + (size_t)%zu + i * (size_t)%zu",
        field->array->count, nested->id, field->slot, field->index, nested->flags);
    cgen_record_initializer_arguments(g, nested, 0);
    fputs(");\n", g->out);
}

/* Nested values retain native struct storage. Generated helpers traverse
 * logical fields and their flat flag slices, never struct padding bytes. */
void cgen_emit_record_helpers(Generator *g, RecordLayout *record)
{
    FILE *saved = g->out;
    bool borrowed = g->borrowed_values; g->borrowed_values = true;
    g->out = g->globals;
    cgen_record_constant_storage(g, record);
    if (record->defaults && !record->inline_defaults) {
        FILE *body = tmpfile();
        if (!body) { cgen_error(g, record->definition->syntax, "cannot stage record initialization code"); goto record_helpers_done; }
        g->out = body;
        CleanupScope *saved_cleanup = g->cleanup;
        CleanupScope helper_scope = {.id = ++g->serial};
        g->cleanup = &helper_scope;
        fputs("(void)value; (void)flags;\n", g->out);
        bool runtime = record->dependencies != NULL;
        for (RecordField *field = record->fields; field; field = field->next) runtime |= field->runtime_initializer;
        RecordInitializerContext context = {0};
        if (runtime) record_initializer_begin(g, record, &context);
        AstNode *runtime_declaration = NULL;
        size_t runtime_value = 0;
        AggregateStorage *runtime_source = NULL;
        for (RecordField *field = record->fields; field && !g->failed; field = field->next) {
            if (field->component->is_constant) continue;
            if (field->initializer) {
                if (field->runtime_initializer) {
                    AstNode *declaration = field->component->name->symbol->declaration;
                    if (field->array) {
                        if (declaration != runtime_declaration) {
                            /* All names are declared before the shared assignment.
                             * Construct their component defaults before reading its source. */
                            if (cgen_array_element_type(g, field->array).kind == TYPE_RECORD && field->array->count) {
                                RecordLayout *nested = cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name);
                                if (nested->defaults)
                                    for (RecordField *item = field; item && item->component->name->symbol->declaration == declaration;
                                         item = item->next) record_child_initialize(g, item, nested);
                            }
                            runtime_source = cgen_aggregate_value(g, field->initializer);
                            if (!runtime_source) break;
                            AggregateStorage *target = cgen_aggregate_storage(g, field->component->name->symbol);
                            if (!cgen_array_compatible(g, target, runtime_source, field->initializer)) break;
                            cgen_array_ready(g, runtime_source, field->initializer);
                            runtime_declaration = declaration;
                        }
                        cgen_array_copy(g, cgen_aggregate_storage(g, field->component->name->symbol), runtime_source, field->initializer);
                        continue;
                    }
                    if (declaration != runtime_declaration) {
                        runtime_value = cgen_expression(g, field->initializer);
                        if (cgen_wide(field->component->type)) runtime_value = cgen_convert(g, runtime_value, g->last_unsigned,
                            field->is_unsigned, field->initializer);
                        cgen_check_range(g, field->component->type, runtime_value, field->is_unsigned, field->initializer);
                        runtime_declaration = declaration;
                    }
                    cgen_value_copy(g, (ValuePlace){.kind = VALUE_NATIVE, .inline_field = field},
                        (ValueOperand){.temporary = runtime_value});
                    continue;
                }
                if (field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD) {
                    RecordLayout *nested = cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name);
                    if (nested->runtime_defaults && field->array->count) record_child_initialize(g, field, nested);
                }
                if (!field->flags) continue;
                if (field->component->type.kind == TYPE_ARRAY) {
                    fprintf(g->out, "static const %s initial_%zu[%zu] = %s;\n"
                        "memcpy(value->euc_f_%zu, initial_%zu, sizeof initial_%zu);\n",
                        cgen_native_ctype(g, cgen_array_element_type(g, field->array), field->array->is_unsigned), field->slot,
                        field->array->count, field->initial_data, field->slot, field->slot, field->slot);
                } else if (field->component->type.kind == TYPE_RECORD)
                    fprintf(g->out, "value->euc_f_%zu = (%s)%s;\n", field->slot,
                        cgen_native_ctype(g, field->component->type, false), field->initial_data);
                else {
                    cgen_value_copy(g, (ValuePlace){.kind = VALUE_NATIVE, .inline_field = field},
                        (ValueOperand){.is_literal = true, .literal = field->initial});
                    continue;
                }
                if (field->flags == 1) fprintf(g->out, "flags[(size_t)%zu] = true;\n", field->index);
                else fprintf(g->out, "for (size_t i = 0; i < (size_t)%zu; ++i) flags[(size_t)%zu + i] = true;\n",
                    field->flags, field->index);
            } else if (field->array && field->array->count && cgen_array_element_type(g, field->array).kind == TYPE_RECORD) {
                RecordLayout *nested = cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name);
                if (!nested->defaults) continue;
                record_child_initialize(g, field, nested);
            }
        }
        if (runtime) record_initializer_end(g, &context);
        g->out = g->globals;
        fprintf(g->out, "static inline void euc_record_initialize_%zu(%s *value, bool *flags",
            record->id, record->native_name);
        for (RecordDependency *d = record->dependencies; d; d = d->next) {
            if (d->array) {
                fprintf(g->out, ", const %s *euc_a_%zu", cgen_native_ctype(g, cgen_array_element_type(g, d->array), d->array->is_unsigned), d->id);
                for (ArrayLayout *layout = d->array; layout; layout = layout->child)
                    if (layout->dynamic) fprintf(g->out, ", EucArrayDimension euc_shape_%zu", layout->runtime_id);
                if (record_dependency_environment(g, d)) fprintf(g->out, ", const EucRecordType *euc_type_%zu", d->id);
                for (TypeValue *t = d->types; t; t = t->next)
                    fprintf(g->out, ", %s euc_t_%zu", cgen_type_value_ctype(g, t), t->id);
            } else fprintf(g->out, ", %s euc_v_%zu", cgen_native_ctype(g, d->type, d->is_unsigned), d->id);
        }
        fputs(") {\n", g->out);
        if (helper_scope.allocated) fprintf(g->out, "EucMemoryScope euc_memory_%zu = {0};\n", helper_scope.id);
        cgen_copy_output(g, body, g->out, record->definition->syntax);
        fclose(body);
        if (helper_scope.allocated) fprintf(g->out, "euc_memory_release(&euc_memory_%zu);\n", helper_scope.id);
        fputs("}\n", g->out);
        g->cleanup = saved_cleanup;
    }
    fprintf(g->out, "static inline void euc_record_ready_%zu(const bool *flags, const char *site, size_t line, size_t column, const char *message) {\n"
        "(void)flags; (void)site; (void)line; (void)column; (void)message;\n", record->id);
    for (RecordField *field = record->fields; field; field = field->next) {
        if (!field->flags) continue;
        RecordLayout *nested = field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD ?
            cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name) : NULL;
        size_t count = nested ? field->array->count : field->flags;
        fprintf(g->out, "for (size_t i = 0; i < (size_t)%zu; ++i) {\n", count);
        if (nested) fprintf(g->out, "euc_record_ready_%zu(flags + (size_t)%zu + i * (size_t)%zu, site, line, column, message);\n",
            nested->id, field->index, nested->flags);
        else {
            fprintf(g->out, "if (EUC_CHECKS) if (!flags[(size_t)%zu + i]) euc_record_field_fail(site, line, column, message, ", field->index);
            cgen_quoted(g->out, field->component->name->symbol->name);
            fputs(", ", g->out);
            cgen_location(g, field->component->name->span);
            fputs(");\n", g->out);
        }
        fputs("}\n", g->out);
    }
    fputs("}\n", g->out);
    if (!record->canonical) {
        fprintf(g->out, "static inline bool euc_record_equal_%zu(const %s *left, const %s *right) {\n"
            "(void)left; (void)right;\n", record->id, record->native_name, record->native_name);
        for (RecordField *field = record->fields; field; field = field->next) {
            if (!field->flags) continue;
            RecordLayout *nested = field->array && cgen_array_element_type(g, field->array).kind == TYPE_RECORD ?
                cgen_record_layout(g, cgen_array_element_type(g, field->array), field->component->name) : NULL;
            if (nested) {
                RecordLayout *native = nested->canonical ? nested->canonical : nested;
                if (field->component->type.kind == TYPE_ARRAY) fprintf(g->out,
                    "for (size_t i = 0; i < (size_t)%zu; ++i) "
                    "if (!euc_record_equal_%zu(&left->euc_f_%zu[i], &right->euc_f_%zu[i])) return false;\n",
                    field->array->count, native->id, field->slot, field->slot);
                else fprintf(g->out, "if (!euc_record_equal_%zu(&left->euc_f_%zu, &right->euc_f_%zu)) return false;\n",
                    native->id, field->slot, field->slot);
            } else if (field->array) fprintf(g->out,
                "if (memcmp(left->euc_f_%zu, right->euc_f_%zu, sizeof left->euc_f_%zu)) return false;\n",
                field->slot, field->slot, field->slot);
            else if (field->component->type.kind == TYPE_SET) {
                SetLayout *set = cgen_set_layout(g, field->component->type);
                if (set) fprintf(g->out, "if (!euc_set_equal(left->euc_f_%zu.words, right->euc_f_%zu.words, (size_t)%zu)) return false;\n",
                    field->slot, field->slot, set->domain.bits);
            }
            else fprintf(g->out, "if (left->euc_f_%zu != right->euc_f_%zu) return false;\n", field->slot, field->slot);
        }
        fputs("return true;\n}\n", g->out);
    }
record_helpers_done:
    g->out = saved; g->borrowed_values = borrowed;
}
