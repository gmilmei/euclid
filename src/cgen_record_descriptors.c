#include "cgen_types.h"
#include "cgen_types_internal.h"
#include "node_chain.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_collections.h"
#include "type_access.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Record/scalar descriptor emission and frozen definition environments. */
RecordEmission cgen_record_emission_begin(Generator *g, bool environment)
{
    RecordEmission emission = {.previous_environment = g->emit_type_environment};
    g->emit_type_environment = environment;
    return emission;
}

void cgen_record_emission_end(Generator *g, RecordEmission *emission)
{
    while (emission->types) {
        RecordTypeEmission *next = emission->types->next;
        free(emission->types);
        emission->types = next;
    }
    g->emit_type_environment = emission->previous_environment;
}

void cgen_record_ordinal(Generator *g, ConstantValue value)
{
    if (value.kind == CONSTANT_REAL) {
        fputs("(EucRecordOrdinal){euc_real_bits(", g->out);
        cgen_literal(g, value); fputs("), false}", g->out); return;
    }
    fprintf(g->out, "(EucRecordOrdinal){UINT64_C(%" PRIu64 "), %s}",
        value.kind == CONSTANT_BOOLEAN ? (uint64_t)value.boolean : value.magnitude,
        value.negative ? "true" : "false");
}

void cgen_record_definition(Generator *g, size_t id, const char *kind,
                               const char *symbols, SourceSpan span)
{
    if (span.file_name == cgen_native_callback_location) span = g->native_callback_source;
    fprintf(g->out, "static const EucRecordDefinition euc_rd_%zu = {%s, ", id, kind);
    cgen_quoted(g->out, symbols);
    fputs(", NULL, {", g->out); cgen_location(g, span); fputs("}};\n", g->out);
}

static void record_bound_ordinal(Generator *g, ArrayLayout *array, bool upper)
{
    if (!array->dynamic) { cgen_record_ordinal(g, upper ? array->upper : array->lower); return; }
    bool is_unsigned = cgen_array_bound_unsigned(array, upper);
    fputs("(EucRecordOrdinal){", g->out);
    if (!is_unsigned) {
        fputc('(', g->out); cgen_array_bound(g, array, upper);
        fputs(" < 0 ? UINT64_C(0) - (uint64_t)(", g->out); cgen_array_bound(g, array, upper);
        fputs(") : (uint64_t)(", g->out); cgen_array_bound(g, array, upper); fputs(")), ", g->out);
        cgen_array_bound(g, array, upper); fputs(" < 0}", g->out);
    } else {
        fputs("(uint64_t)(", g->out); cgen_array_bound(g, array, upper); fputs("), false}", g->out);
    }
}

void cgen_record_temporary_ordinal(Generator *g, size_t value, bool is_unsigned)
{
    if (is_unsigned) fprintf(g->out, "(EucRecordOrdinal){(uint64_t)euc_t_%zu, false}", value);
    else fprintf(g->out, "(EucRecordOrdinal){euc_t_%zu < 0 ? UINT64_C(0) - (uint64_t)euc_t_%zu : "
        "(uint64_t)euc_t_%zu, euc_t_%zu < 0}", value, value, value, value);
}

/* A native reference can alias collection bytes whose domain was changed by
 * another pointer view. Keep ordinary locals and full Integer words direct. */
void cgen_check_storage_read(Generator *g, Variable *value, size_t result, AstNode *site)
{
    ExpressionType type = value->type;
    if (!cgen_value_read_checks_enabled(g, site) || !value->reference || value->runtime_value || value->argument_snapshot ||
        (!type.range && type.kind != TYPE_ENUM && type.kind != TYPE_CHAR)) return;
    if (type.range && type.kind == TYPE_INTEGER) {
        ConstantValue lower = constant_evaluate(type.range->as.range.lower, &g->context->diagnostics);
        ConstantValue upper = constant_evaluate(type.range->as.range.upper, &g->context->diagnostics);
        if (lower.kind == CONSTANT_INTEGER && upper.kind == CONSTANT_INTEGER &&
            ((!value->is_unsigned && lower.negative && lower.magnitude == UINT64_C(9223372036854775808) &&
              !upper.negative && upper.magnitude == INT64_MAX) ||
             (value->is_unsigned && !lower.negative && !lower.magnitude && !upper.negative && upper.magnitude == UINT64_MAX))) return;
    }
    bool saved_unsigned = g->last_unsigned;
    size_t epoch = g->result_epoch;
    ScalarBounds *existing = type.range && !value->binding_bounds && !value->module && !value->receiver &&
        !g->definition.environment ? cgen_type_frozen_scalar_bounds(g, type) : NULL;
    /* Conditional temporaries must never become cached results in ordinary
     * code. Preserve already frozen bounds from the enclosing activation. */
    g->result_epoch = ++g->result_generation;
    fputs("#if EUC_POINTER_CONVERTERS\n", g->out);
    ScalarBounds bounds = {0};
    if (type.range) bounds = existing ? *existing : cgen_type_storage_range_bounds(g, value, site);
    fputs("euc_record_reference_read(", g->out);
    cgen_record_temporary_ordinal(g, result, value->is_unsigned || !cgen_wide(type)); fputs(", ", g->out);
    if (type.range) {
        cgen_record_temporary_ordinal(g, bounds.lower, bounds.lower_unsigned || !cgen_wide(type)); fputs(", ", g->out);
        cgen_record_temporary_ordinal(g, bounds.upper, bounds.upper_unsigned || !cgen_wide(type));
    } else {
        cgen_record_ordinal(g, (ConstantValue){.kind = CONSTANT_INTEGER}); fputs(", ", g->out);
        size_t upper = UINT32_C(0x10ffff);
        if (type.kind == TYPE_ENUM) {
            upper = 0;
            for (AstNode *name = type.identity->as.enumeration.values; name; name = name->next) upper++;
            if (upper) upper--;
        }
        cgen_record_ordinal(g, (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = upper});
    }
    fputs(type.kind == TYPE_CHAR ? ", true, " : ", false, ", g->out);
    cgen_location(g, site->span); fputs(");\n#endif\n", g->out);
    g->result_epoch = epoch;
    g->last_unsigned = saved_unsigned;
}

size_t cgen_record_component_type(Generator *g, ExpressionType type, bool is_unsigned,
                                     ArrayLayout *array, AstNode *site, RecordTypeEmission **memo, size_t provided)
{
    if (provided && type.kind != TYPE_ARRAY) {
        size_t id = ++g->serial;
        fprintf(g->out, "EucRecordType euc_rt_%zu = *euc_type_%zu; euc_rt_%zu.owner = NULL; euc_rt_%zu.result_context = NULL;\n", id, provided, id, id);
        return id;
    }
    if (type.kind == TYPE_RECORD) return cgen_record_type_emission(g, cgen_record_layout(g, type, site), memo);
    if (!array) {
        ModuleNamespace *module = cgen_array_module_namespace(g, type);
        if (!module && type.kind == TYPE_OTHER) {
            AstNode *shape = semantic_component_shape(g->context, site);
            if (shape && shape->kind == AST_MODULE_TYPE) module = cgen_module_namespace(g, shape);
        }
        if (module) return cgen_native_module_type(g, module, site);
    }
    size_t id = ++g->serial;
    if (array) {
        /* Native module domains retain the receiver of the written element
         * type. The enclosing array declaration cannot supply that path. */
        AstNode *element_site = !array->child && cgen_module_type_value(cgen_array_element_type(g, array)) ?
            array->element_syntax : site;
        size_t child = cgen_record_component_type(g, array->child ? (ExpressionType){.kind = TYPE_ARRAY} : cgen_array_element_type(g, array),
            array->is_unsigned, array->child, element_site, memo, provided);
        if (!array->child && !provided) cgen_scalar_domain_parameters(g, child, array->element_syntax, memo);
        ExpressionType index_type = array->index;
        index_type.range = NULL;
        size_t index = cgen_record_component_type(g, index_type, array->lower_unsigned, NULL, site, memo, 0);
        {
            fprintf(g->out, "euc_rt_%zu.has_range = true; euc_rt_%zu.lower = ", index, index);
            record_bound_ordinal(g, array, false);
            fprintf(g->out, "; euc_rt_%zu.upper = ", index); record_bound_ordinal(g, array, true);
            fputs(";\n", g->out);
        }
        cgen_record_definition(g, id, "EUC_RECORD_ARRAY", array->packed ? "packed array" : "array", site->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_array_type(&euc_rd_%zu, &euc_rt_%zu, &euc_rt_%zu, ",
            id, id, index, child);
        record_bound_ordinal(g, array, false); fputs(", ", g->out); record_bound_ordinal(g, array, true);
        fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
        return id;
    }
    if (type.kind == TYPE_POINTER) {
        AstNode selected = {0};
        AstNode *collection = cgen_pointer_collection_site(g, type, site, &selected);
        Variable *storage = cgen_collection_storage(g, collection);
        if (!storage || g->failed) return 0;
        cgen_record_definition(g, id, "EUC_RECORD_POINTER", "pointer", site->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = {.definition = &euc_rd_%zu, .size = sizeof(EucPointer), "
            ".alignment = _Alignof(EucPointer), .flags = 1, EUC_POINTER_METADATA .collection = ", id, id);
        AstNode *shape = semantic_component_shape(g->context, collection);
        fputc('(', g->out); cgen_collection_address(g, storage);
        fprintf(g->out, ")->identity, .contains_references = %s};\n",
            shape && (shape->flags & (AST_FLAG_COUNTED | AST_FLAG_CHECKABLE)) ? "true" : "false");
        fprintf(g->out, "EUC_POINTER_COLLECTION(euc_rt_%zu, ", id);
        cgen_collection_address(g, storage); fputs(");\n", g->out);
        if (g->pointer_converter_types) {
            size_t object = cgen_pointer_object_type(g, collection, storage, site);
            if (object) fprintf(g->out, "euc_rt_%zu.pointer_object = &euc_rt_%zu;\n", id, object);
        }
        return id;
    }
    if (type.kind == TYPE_SET) {
        SetLayout *set = cgen_set_layout(g, type);
        if (!set) return id;
        size_t base = cgen_record_component_type(g, semantic_expression_type(g->context,
            type.identity->as.type_form.element), false, NULL, site, memo, 0);
        cgen_record_definition(g, id, "EUC_RECORD_SET", type.identity->flags & AST_FLAG_PACKED ? "packed set" : "set", site->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = {.definition = &euc_rd_%zu, .element = &euc_rt_%zu, "
            ".length = (size_t)%zu, .size = sizeof(%s), .alignment = _Alignof(%s), .flags = 1};\n",
            id, id, base, set->domain.bits, set->native_name, set->native_name);
        return id;
    }
    const char *kind = type.kind == TYPE_REAL ? "EUC_RECORD_REAL" : type.kind == TYPE_STORAGE_UNIT ? "EUC_RECORD_STORAGE" : type.kind == TYPE_INTEGER ? "EUC_RECORD_INTEGER" : type.kind == TYPE_CHAR ?
        "EUC_RECORD_CHAR" : type.kind == TYPE_BOOLEAN ? "EUC_RECORD_BOOLEAN" : "EUC_RECORD_ENUM";
    if (type.kind == TYPE_ENUM) {
        /* Names and order are the enumeration's basic symbols. Keep them in
         * descriptors too, so runtime checks follow the static comparison. */
        size_t length = 3;
        for (AstNode *name = type.identity->as.enumeration.values; name; name = name->next)
            length += name->as.text.length + 1;
        char *symbols = malloc(length);
        if (!symbols) { cgen_error(g, site, "out of memory while describing an enumeration"); return id; }
        char *end = symbols; *end++ = '(';
        for (AstNode *name = type.identity->as.enumeration.values; name; name = name->next) {
            if (name != type.identity->as.enumeration.values) *end++ = ',';
            memcpy(end, name->as.text.data, name->as.text.length); end += name->as.text.length;
        }
        *end++ = ')'; *end = 0;
        cgen_record_definition(g, id, kind, symbols, site->span);
        free(symbols);
    } else cgen_record_definition(g, id, kind, "simple", site->span);
    fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_scalar_type(&euc_rd_%zu, %s);\n",
        id, id, is_unsigned ? "true" : "false");
    if (type.range) {
        AstNode *bounds[] = {type.range->as.range.lower, type.range->as.range.upper};
        ConstantValue constants[2];
        size_t values[2] = {0};
        bool unsigned_values[2] = {0};
        for (size_t i = 0; i < 2; i++) {
            constants[i] = constant_evaluate(bounds[i], &g->context->diagnostics);
            cgen_collection_capture_constant(g, bounds[i], constants[i]);
            if (constants[i].kind == CONSTANT_UNKNOWN) {
                values[i] = cgen_expression(g, bounds[i]);
                unsigned_values[i] = g->last_unsigned || !cgen_wide(semantic_expression_type(g->context, bounds[i]));
            }
        }
        for (size_t i = 0; i < 2; i++) {
            fprintf(g->out, "euc_rt_%zu.%s = ", id, i ? "upper" : "lower");
            if (values[i]) cgen_record_temporary_ordinal(g, values[i], unsigned_values[i]);
            else cgen_record_ordinal(g, constants[i]);
            fputs(";\n", g->out);
        }
    } else if (type.kind == TYPE_INTEGER) fprintf(g->out, "euc_rt_%zu.has_range = false;\n", id);
    else if (type.kind == TYPE_ENUM) {
        AstNode *last = type.identity->as.enumeration.values;
        while (last && last->next) last = last->next;
        fprintf(g->out, "euc_rt_%zu.upper = ", id);
        cgen_record_ordinal(g, constant_evaluate(last, &g->context->diagnostics));
        fputs(";\n", g->out);
    }
    return id;
}

DefinitionKey *cgen_type_scalar_definition_key(Generator *g, Symbol *formal)
{
    for (DefinitionKey *key = g->definition_keys; key; key = key->next)
        if (key->value && key->value->symbol == formal && key->scalar_argument.kind == AST_CONST_DECL) return key;
    return NULL;
}

/* Internal declaration keys use the existing immutable profile protocol. */
bool cgen_scalar_context_arguments(Generator *g, AstNode *syntax, AstNodes *arguments)
{
    /* Native module frames already retain their declaring identity and
     * prototype contracts; a scalar profile must not replace that table. */
    if (cgen_module_type_value(cgen_prototype_value_type(g, syntax))) return true;
    if (!semantic_scalar_context_arguments(g->context, syntax, arguments)) return false;
    if (!g->checks) return true;
    for (AstNode *owner = semantic_scalar_exporting_module(g->context, syntax); owner; owner = semantic_enclosing_module(owner)) {
        ModuleNamespace *module = cgen_module_namespace(g, owner);
        DefinitionKey *key = module && module->definition_key && module->definition_key->value ?
            cgen_type_scalar_definition_key(g, module->definition_key->value->symbol) : NULL;
        if (!key) continue;
        bool found = false;
        for (size_t i = 0; i < arguments->count; i++) found |= arguments->items[i] == &key->scalar_argument;
        if (!found) cgen_push_node(g, arguments, &key->scalar_argument);
    }
    return !g->failed;
}

/* A selected scalar type gets owner inputs from the module value, even
 * when that value was returned by an activation which no longer exists. */
AstNode *cgen_type_scalar_export_receiver(Generator *g, AstNode *syntax)
{
    AstNode *owner = semantic_scalar_exporting_module(g->context, syntax);
    if (syntax && !semantic_expression_type(g->context, syntax).denotes_type) {
        AstNode *base = syntax->kind == AST_SELECT ? syntax->as.select.base : NULL;
        AstNode *shape = base ? semantic_component_shape(g->context, base) : NULL;
        if (shape && owner && (shape->type_template ? shape->type_template : shape) ==
            (owner->type_template ? owner->type_template : owner)) return base;
        syntax = semantic_value_type_syntax(syntax);
    }
    Symbol *identity = cgen_module_original_symbol(semantic_type_identity(syntax, NULL));
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        if (syntax->kind == AST_APPLY) { syntax = syntax->as.apply.callee; continue; }
        if (syntax->kind == AST_SELECT && !strcmp(syntax->as.select.field, "ItsType")) {
            syntax = semantic_value_type_syntax(syntax->as.select.base); continue;
        }
        if (identity && cgen_module_original_symbol(syntax->symbol) == identity) {
            AstNode *base = syntax->kind == AST_SELECT ? syntax->as.select.base : NULL;
            AstNode *shape = base ? semantic_component_shape(g->context, base) : NULL;
            return shape && shape->kind == AST_MODULE_TYPE &&
                !semantic_expression_type(g->context, base).denotes_type ? base : NULL;
        }
        syntax = semantic_type_alias_target(syntax);
    }
    return NULL;
}

bool cgen_type_scalar_export_argument(Generator *g, AstNode *syntax, Symbol *formal)
{
    for (AstNode *owner = semantic_scalar_exporting_module(g->context, syntax); owner; owner = semantic_enclosing_module(owner))
        for (AstNode *a = owner->type_arguments; a; a = a->next)
            if (cgen_module_original_symbol(a->as.declaration.names->symbol) == cgen_module_original_symbol(formal)) return true;
    return false;
}

AstNode cgen_type_scalar_export_selection(AstNode *receiver, Symbol *symbol, SourceSpan span)
{
    return (AstNode){.kind = AST_SELECT, .symbol = symbol, .scope = receiver->scope, .span = span,
        .as.select = {.base = receiver, .field = symbol->name, .length = symbol->length}};
}

bool cgen_scalar_domain_runtime_arguments(Generator *g, AstNode *syntax)
{
    AstNodes arguments = {0};
    if (!cgen_scalar_context_arguments(g, syntax, &arguments)) g->failed = true;
    bool runtime = false;
    for (size_t i = 0; i < arguments.count; i++)
        runtime |= constant_classify(arguments.items[i]->as.declaration.value, &g->context->diagnostics) != CONSTANT_CLASS_MANIFEST;
    ast_nodes_dispose(&arguments);
    return runtime;
}

void cgen_scalar_domain_parameters(Generator *g, size_t descriptor, AstNode *syntax, RecordTypeEmission **memo)
{
    AstNodes arguments = {0};
    if (!cgen_scalar_context_arguments(g, syntax, &arguments)) g->failed = true;
    if (!arguments.count) { ast_nodes_dispose(&arguments); return; }
    /* Shared record descriptors keep one immutable domain parameter table,
     * even when several array views describe the same element layout. */
    for (RecordTypeEmission *entry = *memo; entry; entry = entry->next)
        if (entry->id == descriptor) {
            if (entry->scalar_parameters) { ast_nodes_dispose(&arguments); return; }
            entry->scalar_parameters = true;
            break;
        }
    fprintf(g->out, "EucRecordConstant euc_sp_%zu[%zu] = {0};\n", descriptor, arguments.count);
    for (size_t index = 0; index < arguments.count && !g->failed; index++) {
        AstNode *argument = arguments.items[index];
        DefinitionKey *key = cgen_type_scalar_definition_key(g, argument->as.declaration.names->symbol);
        if (key) {
            size_t input = cgen_module_definition_value(g, key, cgen_type_scalar_export_receiver(g, syntax));
            size_t type = cgen_record_component_type(g, key->value->type, true, NULL, syntax, memo, 0);
            fprintf(g->out, "euc_sp_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n",
                descriptor, index, type, input);
            continue;
        }
        AstNode input = *argument->as.declaration.names;
        input.next = NULL;
        for (Symbol *symbol = argument->scope ? argument->scope->symbols : NULL; symbol; symbol = symbol->next)
            if (symbol->declaration == argument) { input.symbol = symbol; break; }
        AstNode *receiver = cgen_type_scalar_export_receiver(g, syntax);
        if (receiver && cgen_type_scalar_export_argument(g, syntax, argument->as.declaration.names->symbol))
            input = cgen_type_scalar_export_selection(receiver, input.symbol, input.span);
        CallBinding *bindings = g->call_bindings;
        if (input.kind != AST_SELECT && !cgen_call_binding(g, input.symbol)) {
            TypeValue *saved = cgen_prepared_type_input(g, input.symbol);
            if (saved) cgen_bind_type_input(g, saved);
        }
        size_t value = cgen_record_input_constant(g, &input, memo);
        cgen_restore_call_bindings(g, bindings);
        fprintf(g->out, "euc_sp_%zu[%zu] = euc_constant_%zu;\n", descriptor, index, value);
    }
    fprintf(g->out, "euc_rt_%zu.parameters = euc_sp_%zu; euc_rt_%zu.parameter_count = (size_t)%zu;\n",
        descriptor, descriptor, descriptor, arguments.count);
    ast_nodes_dispose(&arguments);
}

/* Metadata is a borrowed view of an immutable parameter binding. Capturing
 * the type graph freezes these bytes without making another language copy. */
size_t cgen_record_input_constant(Generator *g, AstNode *value, RecordTypeEmission **memo)
{
    ExpressionType type = cgen_prototype_value_type(g, value);
    size_t id = ++g->serial;
    if (cgen_module_type_value(type)) {
        /* A bound input already carries its descriptor. An unknown input
         * has an open descriptor and no concrete payload to inspect yet. */
        CallBinding *binding = value->kind == AST_NAME ? cgen_call_binding(g, value->symbol) : NULL;
        if (binding && binding->module && binding->value) {
            fprintf(g->out, "EucRecordConstant euc_constant_%zu = {euc_t_%zu.type, euc_t_%zu.data};\n",
                id, binding->value, binding->value);
            return id;
        }
        ModuleInstance *source = cgen_module_receiver(g, value);
        if (!source) return 0;
        ModuleInstance *environment = g->allocation_environment;
        g->allocation_environment = source;
        type.identity = cgen_module_place(g, source).module->type;
        size_t descriptor = cgen_record_component_type(g, type, false, NULL, value, memo, 0);
        g->allocation_environment = environment;
        fprintf(g->out, "EucRecordConstant euc_constant_%zu = {", id);
        if (source->shared_binding) {
            fprintf(g->out, "euc_record_type_capture(&euc_binding_%zu->module->memory, &euc_rt_%zu, ", source->id, descriptor);
            cgen_location(g, value->span); fputs("), ", g->out);
        } else fprintf(g->out, "&euc_rt_%zu, ", descriptor);
        cgen_module_pointer(g, source); fputs("};\n", g->out);
    } else if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) {
        AggregateStorage *source = cgen_aggregate_value(g, value);
        if (!source) return 0;
        if (!source->shared_binding || !source->argument_snapshot)
            cgen_value_ready(g, cgen_aggregate_place(g, source), value, VALUE_READ);
        fprintf(g->out, "EucRecordValue euc_input_%zu;\n", id);
        if (source->shared_binding && source->argument_snapshot)
            fprintf(g->out, "euc_input_%zu = euc_binding_%zu->aggregate->value", id, source->shared_binding);
        else {
            AggregateStorage view = cgen_aggregate_runtime_view(g, source, value);
            fprintf(g->out, "euc_input_%zu = ", id); cgen_record_value_expression(g, &view);
        }
        fprintf(g->out, ";\nEucRecordConstant euc_constant_%zu = {euc_input_%zu.type, euc_input_%zu.data};\n", id, id, id);
    } else {
        type.range = NULL;
        bool is_unsigned = cgen_expression_unsigned(g, value);
        size_t descriptor = cgen_record_component_type(g, type, is_unsigned, NULL, value, memo, 0);
        size_t actual = cgen_expression(g, value);
        fprintf(g->out, "EucRecordConstant euc_constant_%zu = {&euc_rt_%zu, &euc_t_%zu};\n", id, descriptor, actual);
    }
    return id;
}

static void record_parameter_emission(Generator *g, RecordLayout *record, RecordTypeEmission **memo, size_t id)
{
    NodeStack values = {0};
    cgen_type_record_variant_parameters(g, &values, record->definition->variant);
    /* Corresponding prototype formals preserve initializer syntax, while
     * their frozen values remain extended parameters of that definition. */
    NodeStack defaults = {0};
    for (RecordField *field = record->fields; field; field = field->next)
        if (!field->component->is_constant) cgen_push_node(g, &defaults, field->initializer);
    while (defaults.count && !g->failed) {
        AstNode *value = defaults.items[--defaults.count];
        cgen_push_node(g, &defaults, value->next);
        if (record_model_actual(value->symbol) || cgen_type_record_enclosing_constant(value, record->definition->syntax->scope))
            cgen_push_node(g, &values, value);
        else cgen_push_children(g, &defaults, value);
    }
    ast_nodes_dispose(&defaults);
    if (record->machine) {
        cgen_push_node(g, &values, record->definition->syntax->as.type_form.alignment);
        for (RecordField *field = record->fields; field; field = field->next) {
            if (field->component->is_constant) continue;
            cgen_push_node(g, &values, field->component->declaration->as.declaration.address->as.address.value);
            if (field->machine_bits) {
                cgen_push_node(g, &values, field->machine_bits->as.range.lower);
                cgen_push_node(g, &values, field->machine_bits->as.range.upper);
            }
        }
    }
    if (values.count) fprintf(g->out, "EucRecordConstant euc_vp_%zu[%zu] = {0};\n", id, values.count);
    for (size_t i = 0; i < values.count && !g->failed; i++) {
        size_t constant = cgen_record_input_constant(g, values.items[i], memo);
        fprintf(g->out, "euc_vp_%zu[%zu] = euc_constant_%zu;\n", id, i, constant);
    }
    if (values.count) fprintf(g->out, "euc_rt_%zu.parameters = euc_vp_%zu; euc_rt_%zu.parameter_count = (size_t)%zu;\n",
        id, id, id, values.count);
    ast_nodes_dispose(&values);
}

static void record_type_environment(Generator *g, RecordLayout *record, RecordTypeEmission **memo, size_t id)
{
    size_t argument_count = 0, argument_bindings = 0;
    for (Symbol *s = cgen_record_argument(record, NULL); s; s = cgen_record_argument(record, s)) {
        argument_count++;
        CallBinding *bound = cgen_call_binding(g, s);
        argument_bindings += bound && bound->shared_binding;
    }
    if (g->emit_type_environment && (record->dependencies || argument_count)) {
        size_t count = argument_count + argument_bindings;
        for (RecordDependency *d = record->dependencies; d; d = d->next) {
            count += 1 + d->shared;
            for (TypeValue *t = d->types; t; t = t->next) count++;
        }
        fprintf(g->out, "EucRecordConstant euc_re_%zu[%zu] = {0};\n", id, count);
        size_t index = 0;
        for (RecordDependency *d = record->dependencies; d && !g->failed; d = d->next, index++) {
            if (d->module) {
                size_t constant = cgen_record_input_constant(g, d->name, memo);
                fprintf(g->out, "euc_re_%zu[%zu] = euc_constant_%zu;\n", id, index, constant);
            } else if (d->array) {
                AggregateStorage *source = cgen_aggregate_value(g, d->name);
                if (!source) break;
                cgen_array_ready(g, source, d->name);
                size_t type = 0;
                for (RecordTypeEmission *p = *memo; p; p = p->next)
                    if (p->source == source) { type = p->id; break; }
                if (!type) {
                    bool environment = g->emit_type_environment;
                    g->emit_type_environment = false;
                    AggregateStorage typed = *source;
                    if (!cgen_aggregate_payload_type(&typed) &&
                        cgen_array_module_namespace(g, cgen_array_element_type(g, &source->layout)))
                        typed = cgen_record_typed_view(g, source, d->name);
                    type = cgen_record_component_type(g, d->type, d->is_unsigned, &source->layout,
                        d->name, memo, cgen_aggregate_payload_type(&typed));
                    g->emit_type_environment = environment;
                    RecordTypeEmission *entry = calloc(1, sizeof(*entry));
                    if (!entry) { cgen_error(g, d->name, "out of memory while preparing a frozen initializer source"); break; }
                    *entry = (RecordTypeEmission){.id = type, .source = source, .next = *memo}; *memo = entry;
                }
                fprintf(g->out, "euc_re_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, euc_a_%zu};\n", id, index, type, source->id);
            } else {
                size_t type = cgen_record_component_type(g, d->type, d->is_unsigned, NULL, d->name, memo, 0);
                size_t value = cgen_expression(g, d->name);
                fprintf(g->out, "euc_re_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n", id, index, type, value);
            }
        }
        fprintf(g->out, "euc_rt_%zu.argument_offset = (size_t)%zu; euc_rt_%zu.argument_count = (size_t)%zu;\n",
            id, index, id, argument_count);
        /* Selectable prototype arguments are retained separately from type
         * equality: only their occurrences in extended parameters constrain it. */
        for (Symbol *s = cgen_record_argument(record, NULL); s && !g->failed; s = cgen_record_argument(record, s)) {
            AstNode value = *s->declaration->as.declaration.names;
            value.symbol = s; value.next = NULL;
            value.expression_type_state = 0;
            value.constant_state = value.constant_class_state = 0;
            size_t constant = cgen_record_input_constant(g, &value, memo);
            fprintf(g->out, "euc_re_%zu[%zu] = euc_constant_%zu;\n", id, index++, constant);
        }
        for (RecordDependency *d = record->dependencies; d; d = d->next) {
            if (!d->types) continue;
            AggregateStorage *source = cgen_aggregate_storage(g, d->name->symbol);
            TypeValue *actual = source ? source->types : NULL;
            for (TypeValue *t = d->types; t && !g->failed; t = t->next, actual = actual->next) {
                if (!actual) { cgen_error(g, d->name, "initializer capture is missing frozen type arguments"); break; }
                size_t type = cgen_record_component_type(g, t->type, t->is_unsigned, NULL, d->name, memo, 0);
                fprintf(g->out, "euc_re_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n", id, index++, type, actual->id);
            }
        }
        bool binding_type = false;
        for (RecordDependency *d = record->dependencies; d && !g->failed; d = d->next) {
            if (!d->shared) continue;
            if (!binding_type) fprintf(g->out, "EucRecordType euc_binding_type_%zu = euc_shared_binding_type();\n", id);
            binding_type = true;
            size_t value = ++g->serial;
            fprintf(g->out, "EucSharedBinding *euc_saved_binding_%zu = ", value);
            cgen_record_dependency_binding(g, record, d, 0); fputs(";\n", g->out);
            fprintf(g->out, "euc_re_%zu[%zu] = (EucRecordConstant){&euc_binding_type_%zu, &euc_saved_binding_%zu};\n",
                id, index++, id, value);
        }
        fprintf(g->out, "euc_rt_%zu.argument_binding_offset = (size_t)%zu;\n", id, index);
        for (Symbol *symbol = cgen_record_argument(record, NULL); symbol && !g->failed; symbol = cgen_record_argument(record, symbol)) {
            CallBinding *bound = cgen_call_binding(g, symbol);
            if (!bound || !bound->shared_binding) continue;
            if (!binding_type) fprintf(g->out, "EucRecordType euc_binding_type_%zu = euc_shared_binding_type();\n", id);
            binding_type = true;
            fprintf(g->out, "euc_re_%zu[%zu] = (EucRecordConstant){&euc_binding_type_%zu, &euc_binding_%zu};\n",
                id, index++, id, bound->shared_binding);
        }
        fprintf(g->out, "euc_rt_%zu.environment = euc_re_%zu; euc_rt_%zu.environment_count = (size_t)%zu;\n", id, id, id, count);
    }
}

/* Prototype arguments are observable even when they do not affect bounds
 * or payload. The type environment is excluded from language equality. */
void cgen_type_argument_environment(Generator *g, TypeValue *arguments,
                                        size_t descriptor, AstNode *site, RecordTypeEmission **memo)
{
    size_t count = 0;
    for (TypeValue *t = arguments; t; t = t->next) count += 1 + (t->shared_binding != 0);
    if (!count) return;
    fprintf(g->out, "EucRecordConstant euc_ap_%zu[%zu] = {0};\n", descriptor, count);
    size_t index = 0;
    for (TypeValue *t = arguments; t && !g->failed; t = t->next, index++) {
        if (cgen_structured_type_value(t->type)) {
            fprintf(g->out, "euc_ap_%zu[%zu] = (EucRecordConstant){euc_t_%zu.type, euc_t_%zu.data};\n",
                descriptor, index, t->id, t->id);
        } else {
            size_t type = cgen_record_component_type(g, t->type, t->is_unsigned, NULL, site, memo, t->descriptor);
            fprintf(g->out, "euc_ap_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_t_%zu};\n",
                descriptor, index, type, t->id);
        }
    }
    bool binding_type = false;
    for (TypeValue *t = arguments; t && !g->failed; t = t->next) {
        if (!t->shared_binding) continue;
        if (!binding_type) fprintf(g->out, "EucRecordType euc_ap_binding_%zu = euc_shared_binding_type();\n", descriptor);
        binding_type = true;
        fprintf(g->out, "euc_ap_%zu[%zu] = (EucRecordConstant){&euc_ap_binding_%zu, &euc_binding_%zu};\n",
            descriptor, index++, descriptor, t->shared_binding);
    }
    fprintf(g->out, "euc_rt_%zu.environment = euc_ap_%zu; euc_rt_%zu.environment_count = (size_t)%zu;\n",
        descriptor, descriptor, descriptor, count);
}

size_t cgen_record_type_emission(Generator *g, RecordLayout *record, RecordTypeEmission **memo)
{
    if (!record || g->failed) return 0;
    g->uses_record_runtime = true;
    for (RecordTypeEmission *p = *memo; p; p = p->next)
        if (p->layout == record && p->environment == g->emit_type_environment) return p->id;
    RecordTypeEmission *entry = malloc(sizeof(*entry));
    if (!entry) { cgen_error(g, record->definition->syntax, "out of memory while preparing a runtime record type"); return 0; }
    size_t id = ++g->serial;
    *entry = (RecordTypeEmission){.layout = record, .id = id, .environment = g->emit_type_environment, .next = *memo}; *memo = entry;
    if (record->definition->parameter && !record->definition->active_variant) {
        AstNode *variant = record->definition->variant;
        AstNode *actual = record_model_actual(variant->as.variant.tag->symbol);
        if (actual && actual->kind == AST_ACTUAL && !cgen_implicit_variable(g, actual)) {
            cgen_error(g, actual, "record variant tag 'parameter' has no inferred routine argument");
            return 0;
        }
        ExpressionType tag_type = semantic_expression_type(g->context, variant->as.variant.tag);
        size_t tag = cgen_expression(g, variant->as.variant.tag);
        bool tag_unsigned = g->last_unsigned;
        cgen_ensure_memory_scope(g);
        fprintf(g->out, "const EucRecordType *euc_closed_type_%zu = NULL;\n", id);
        for (RecordAlternative *a = record->definition->alternatives; a && !g->failed;) {
            RecordAlternative *next = a->next;
            while (next && next->shape == a->shape) next = next->next;
            size_t condition = ++g->serial;
            if (!a->otherwise) {
                fprintf(g->out, "bool euc_closed_arm_%zu = false;\n", condition);
                for (RecordAlternative *label = a; label != next; label = label->next) {
                    AstNode *low = label->label->kind == AST_RANGE ? label->label->as.range.lower : label->label;
                    AstNode *high = label->label->kind == AST_RANGE ? label->label->as.range.upper : label->label;
                    size_t lower = cgen_expression(g, low); bool lower_unsigned = g->last_unsigned;
                    size_t upper = high == low ? lower : cgen_expression(g, high);
                    bool upper_unsigned = high == low ? lower_unsigned : g->last_unsigned;
                    fprintf(g->out, "euc_closed_arm_%zu = euc_closed_arm_%zu || (euc_compare_%s(%seuc_t_%zu, %seuc_t_%zu) >= 0 && "
                        "euc_compare_%s(%seuc_t_%zu, %seuc_t_%zu) <= 0);\n", condition, condition,
                        cgen_comparison(tag_unsigned, lower_unsigned), cgen_wide(tag_type) ? "" : "(int64_t)", tag,
                        cgen_wide(tag_type) ? "" : "(int64_t)", lower,
                        cgen_comparison(tag_unsigned, upper_unsigned), cgen_wide(tag_type) ? "" : "(int64_t)", tag,
                        cgen_wide(tag_type) ? "" : "(int64_t)", upper);
                }
                fprintf(g->out, "if (!euc_closed_type_%zu && euc_closed_arm_%zu) {\n", id, condition);
            } else fprintf(g->out, "if (!euc_closed_type_%zu) {\n", id);
            cgen_define_type(g, a->shape);
            RecordTypeEmission *branch = NULL;
            size_t concrete = cgen_record_type_emission(g,
                cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = a->shape}, a->arm), &branch);
            fprintf(g->out, "euc_closed_type_%zu = euc_record_type_capture(&euc_memory_%zu, &euc_rt_%zu, ",
                id, g->cleanup->id, concrete);
            cgen_location(g, variant->span); fputs(");\n}\n", g->out);
            while (branch) { RecordTypeEmission *after = branch->next; free(branch); branch = after; }
            a = next;
        }
        fprintf(g->out, "if (EUC_CHECKS) if (!euc_closed_type_%zu) euc_check_fail(", id);
        cgen_location(g, variant->span); fputs(", \"record variant tag does not select an alternative\");\n", g->out);
        fprintf(g->out, "EucRecordType euc_rt_%zu = *euc_closed_type_%zu;\n", id, id);
        return id;
    }
    if (record->definition->any) {
        RecordTemplate *definition = (RecordTemplate *)record->definition;
        size_t count = 0;
        for (RecordAlternative *a = definition->alternatives; a; a = a->next) count++;
        fprintf(g->out, "EucRecordAlternative euc_ra_%zu[%zu] = {0};\n", id, count);
        size_t index = 0;
        for (RecordAlternative *a = definition->alternatives; a && !g->failed; a = a->next, index++) {
            RecordLayout *arm = cgen_record_layout(g, (ExpressionType){.kind = TYPE_RECORD, .identity = a->shape}, a->arm);
            size_t child = cgen_record_type_emission(g, arm, memo);
            fprintf(g->out, "euc_ra_%zu[%zu] = (EucRecordAlternative){.type = &euc_rt_%zu, .otherwise = %s",
                id, index, child, a->otherwise ? "true" : "false");
            if (!a->otherwise) {
                fputs(", .lower = ", g->out); cgen_record_ordinal(g, a->lower);
                fputs(", .upper = ", g->out); cgen_record_ordinal(g, a->upper);
            }
            fputs("};\n", g->out);
        }
        AstNode *variant = definition->variant;
        ExpressionType tag_type = semantic_expression_type(g->context, variant->as.variant.tag);
        bool is_unsigned = tag_type.kind == TYPE_INTEGER && tag_type.range && cgen_storage_unsigned(g, tag_type, variant);
        size_t tag = cgen_record_component_type(g, tag_type, is_unsigned, NULL, variant, memo, 0);
        cgen_record_definition(g, id, "EUC_RECORD_STRUCTURE", "variant record", definition->syntax->span);
        fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_variant_type(&euc_rd_%zu, "
            "&euc_variant_family_%zu, &euc_rt_%zu, euc_ra_%zu, (size_t)%zu, (size_t)%zu, %s, ",
            id, id, record->variant_family, tag, id, count, definition->count,
            variant->as.variant.default_value ? "true" : "false");
        if (variant->as.variant.default_value)
            cgen_record_ordinal(g, constant_evaluate(variant->as.variant.default_value, &g->context->diagnostics));
        else fputs("(EucRecordOrdinal){0}", g->out);
        fputs(", ", g->out); cgen_location(g, variant->span); fputs(");\n", g->out);
        record_parameter_emission(g, record, memo, id);
        record_type_environment(g, record, memo, id);
        return id;
    }
    size_t count = record->definition->count, index = 0;
    fprintf(g->out, "EucRecordField euc_rf_%zu[%zu] = {0};\n", id, count ? count : 1);
    for (RecordField *field = record->fields; field && !g->failed; field = field->next, index++) {
        const RecordComponent *component = field->component;
        ExpressionType field_type = component->type;
        if (component->is_constant && cgen_ctype(field_type) &&
            !component->declaration->as.declaration.type) field_type.range = NULL;
        AggregateStorage *constant = component->is_constant && field->array ? cgen_aggregate_storage(g, component->name->symbol) : NULL;
        /* Load the selected module's saved profile before binding its inputs.
         * The declaration's cells may belong to another routine activation. */
        if (constant) constant = cgen_module_aggregate_value(g, component->name, constant);
        if (g->failed) break;
        ArrayLayout dimensions = field->array ? *field->array : (ArrayLayout){0};
        TypeValue *arguments = !component->is_constant && component->type.kind == TYPE_ARRAY ?
            cgen_array_type_values(g, component->declaration->as.declaration.type, g->current, false) : NULL;
        CallBinding *saved_arguments = g->call_bindings;
        cgen_freeze_type_values(g, arguments, false);
        cgen_bind_type_values(g, constant ? constant->types : arguments);
        if (!component->is_constant && dimensions.dynamic) {
            dimensions = cgen_copy_array_layout(g, dimensions);
            cgen_runtime_array_bounds(g, &dimensions, component->name);
        }
        AggregateStorage type_view;
        AggregateStorage *stored = field->array && !constant ?
            cgen_stored_record_source(g, component->declaration->as.declaration.type, &type_view) : NULL;
        size_t constant_type = constant ? constant->record_type : 0;
        if (constant && field->native && !constant_type) {
            AggregateStorage typed = cgen_record_typed_view(g, constant, component->name);
            constant_type = typed.record_type;
        }
        ModuleInstance *allocation = g->allocation_environment;
        if (component->is_constant && field->native && !field->array)
            g->allocation_environment = cgen_module_receiver(g, component->name);
        size_t type = cgen_record_component_type(g, field_type, field->is_unsigned,
            component->type.kind == TYPE_ARRAY ? (constant ? &constant->layout : &dimensions) : NULL,
            component->name, memo, constant ? constant_type : stored ? stored->record_type : 0);
        cgen_scalar_domain_parameters(g, type, component->declaration->as.declaration.type, memo);
        g->allocation_environment = allocation;
        if (constant && field->runtime_constant && component->type.kind == TYPE_ARRAY)
            cgen_type_argument_environment(g, constant->types, type, component->name, memo);
        cgen_type_argument_environment(g, arguments, type, component->name, memo);
        cgen_restore_call_bindings(g, saved_arguments);
        if (field->shared_constant) {
            Variable *value = cgen_variable(g, component->name->symbol);
            AggregateStorage *aggregate = cgen_aggregate_storage(g, component->name->symbol);
            ModuleInstance *module = cgen_module_instance(g, component->name->symbol);
            if ((!value || !value->shared) && (!aggregate || !aggregate->shared_binding) &&
                (!module || !module->shared_binding)) {
                cgen_error(g, component->name, "record constant has no prepared value binding"); break;
            }
            size_t saved_type = type;
            type = ++g->serial;
            fprintf(g->out, "EucRecordType euc_rt_%zu = euc_rt_%zu;\n"
                "EucRecordType euc_binding_type_%zu = euc_shared_binding_type();\n"
                "EucSharedBinding *euc_constant_binding_%zu = ", type, saved_type, type, type);
            if (module) fprintf(g->out, "euc_binding_%zu", module->id);
            else if (aggregate) fprintf(g->out, "euc_binding_%zu", aggregate->shared_binding);
            else {
                fputs("euc_shared_binding_from_pointer(", g->out);
                cgen_variable_address(g, value); fputc(')', g->out);
            }
            fprintf(g->out, ";\nEucRecordConstant euc_constant_environment_%zu[euc_rt_%zu.environment_count + 1];\n"
                "if (euc_rt_%zu.environment_count) memcpy(euc_constant_environment_%zu, euc_rt_%zu.environment, "
                "euc_rt_%zu.environment_count * sizeof *euc_constant_environment_%zu);\n"
                "euc_constant_environment_%zu[euc_rt_%zu.environment_count] = "
                "(EucRecordConstant){&euc_binding_type_%zu, &euc_constant_binding_%zu};\n"
                "euc_rt_%zu.environment = euc_constant_environment_%zu; euc_rt_%zu.environment_count++;\n",
                type, type, type, type, type, type, type, type, type, type, type, type, type, type);
        }
        fprintf(g->out, "euc_rf_%zu[%zu] = (EucRecordField){.name = ", id, index);
        cgen_quoted(g->out, component->name->symbol->name);
        fprintf(g->out, ", .type = &euc_rt_%zu, .is_constant = %s, .location = {", type,
            component->is_constant ? "true" : "false");
        cgen_location(g, component->name->span); fputs("}};\n", g->out);
        if (record->machine && !component->is_constant) {
            size_t low = 0, high = 0;
            if (field->machine_bits) {
                low = cgen_expression(g, field->machine_bits->as.range.lower);
                bool lower_unsigned = g->last_unsigned;
                high = cgen_expression(g, field->machine_bits->as.range.upper);
                bool upper_unsigned = g->last_unsigned;
                fprintf(g->out, "euc_record_machine_field_checked(&euc_rf_%zu[%zu], (size_t)%zu, ", id, index, field->machine_at);
                fprintf(g->out, "(EucRecordOrdinal){(uint64_t)euc_t_%zu, %s", low, lower_unsigned ? "false" : "");
                if (!lower_unsigned) fprintf(g->out, "euc_t_%zu < 0", low);
                fprintf(g->out, "}, (EucRecordOrdinal){(uint64_t)euc_t_%zu, %s", high, upper_unsigned ? "false" : "");
                if (!upper_unsigned) fprintf(g->out, "euc_t_%zu < 0", high);
                fputs("}, true, ", g->out);
            } else fprintf(g->out, "euc_record_machine_field_checked(&euc_rf_%zu[%zu], (size_t)%zu, "
                "(EucRecordOrdinal){0, false}, (EucRecordOrdinal){0, false}, false, ", id, index, field->machine_at);
            fputs(g->checks && semantic_checking_enabled(component->declaration->scope) ? "true, " : "false, ", g->out);
            cgen_location(g, component->declaration->as.declaration.address->span); fputs(");\n", g->out);
        }
        if (!component->is_constant) continue;
        if (field->native && !field->array) {
            ModuleInstance *value = cgen_module_receiver(g, component->name);
            if (!value) break;
            fprintf(g->out, "euc_rf_%zu[%zu].constant = ", id, index);
            cgen_module_pointer(g, value); fputs(";\n", g->out);
        } else if (field->array) {
            AggregateStorage *value = constant ? constant : cgen_aggregate_value(g, component->name);
            if (!value) { cgen_error(g, component->name, "C generation cannot locate a constant record component"); break; }
            fprintf(g->out, "euc_rf_%zu[%zu].constant = euc_a_%zu;\n", id, index, value->id);
        } else {
            AstNode *initializer = component->declaration->as.declaration.value;
            Symbol *formal = initializer && initializer->kind == AST_NAME ? initializer->symbol : NULL;
            if (formal && formal->type_formal) formal = formal->type_formal;
            /* A direct prototype alias already has a frozen argument here.
             * Its declaration snapshot may belong to another activation. */
            AstNode *constant = initializer && initializer->kind == AST_NAME &&
                formal && formal->scope && formal->scope->kind == SCOPE_PROTOTYPE &&
                cgen_call_binding(g, initializer->symbol) ? initializer : component->name;
            size_t value = cgen_expression(g, constant);
            fprintf(g->out, "euc_rf_%zu[%zu].constant = &euc_t_%zu;\n", id, index, value);
        }
    }
    cgen_record_definition(g, id, "EUC_RECORD_STRUCTURE", record->machine ? "machine record" : record->packed ? "packed record" : "record", record->definition->syntax->span);
    fprintf(g->out, "EucRecordType euc_rt_%zu = %s(&euc_rd_%zu, euc_rf_%zu, (size_t)%zu, ",
        id, record->machine ? "euc_record_machine_type_checked" : "euc_record_structure_type", id, id, count);
    if (record->machine) fprintf(g->out, "(size_t)%zu, %s, ", record->alignment,
        g->checks && semantic_checking_enabled(record->definition->syntax->scope) ? "true" : "false");
    cgen_location(g, record->definition->syntax->span); fputs(");\n", g->out);
    index = 0;
    for (RecordField *field = record->fields; field; field = field->next, index++)
        if (!record->dynamic && !field->component->is_constant)
            fprintf(g->out, "euc_rf_%zu[%zu].offset = offsetof(%s, euc_f_%zu);\n"
                "euc_rf_%zu[%zu].flag_offset = (size_t)%zu;\n", id, index,
                record->native_name, field->slot, id, index, field->index);
    if (!record->dynamic)
        fprintf(g->out, "euc_rt_%zu.size = sizeof(%s); euc_rt_%zu.alignment = _Alignof(%s);\n",
            id, record->native_name, id, record->native_name);
    if (record->definition->variant) {
        for (VariantFamily *family = g->variant_families; family; family = family->next)
            if (family->id == record->variant_family && !family->emitted) {
                fprintf(g->globals, "static const unsigned char euc_variant_family_%zu = 0;\n", family->id);
                family->emitted = true;
            }
        ExpressionType tag_type = semantic_expression_type(g->context, record->definition->variant->as.variant.tag);
        bool tag_unsigned = tag_type.kind == TYPE_INTEGER && (tag_type.range ?
            cgen_storage_unsigned(g, tag_type, record->definition->variant) : cgen_unsigned_constant(record->definition->tag));
        size_t tag = cgen_record_component_type(g, tag_type, tag_unsigned, NULL, record->definition->variant, memo, 0);
        size_t arm_index = 1;
        for (AstNode *arm = record->definition->variant->as.variant.arms;
             arm && arm != record->definition->active_variant; arm = arm->next) arm_index++;
        fprintf(g->out, "euc_rt_%zu.variant_index = (size_t)%zu;\n", id, arm_index);
        size_t actual_tag = 0;
        if (record->definition->tag.kind == CONSTANT_UNKNOWN) {
            actual_tag = cgen_expression(g, record->definition->variant->as.variant.tag);
            actual_tag = cgen_convert(g, actual_tag, g->last_unsigned, tag_unsigned, record->definition->variant);
            cgen_check_range(g, tag_type, actual_tag, tag_unsigned, record->definition->variant);
        }
        fprintf(g->out, "const %s euc_variant_tag_%zu = ", cgen_native_ctype(g, tag_type, tag_unsigned), id);
        if (actual_tag) fprintf(g->out, "euc_t_%zu", actual_tag);
        else cgen_literal(g, record->definition->tag);
        fprintf(g->out, ";\neuc_rt_%zu.variant_family = &euc_variant_family_%zu;\n"
            "euc_rt_%zu.variant_tag = (EucRecordConstant){&euc_rt_%zu, &euc_variant_tag_%zu};\n",
            id, record->variant_family, id, tag, id);
    }
    record_parameter_emission(g, record, memo, id);
    record_type_environment(g, record, memo, id);
    return id;
}
