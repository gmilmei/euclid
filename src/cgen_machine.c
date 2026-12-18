#include "cgen_machine.h"
#include "node_chain.h"
#include "type_access.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_definitions.h"
#include "cgen_expressions.h"
#include "cgen_routines.h"
#include "native_storage.h"
#include <stdlib.h>

static bool append_field(Generator *g, ModuleMachineLayout *layout,
    ModuleMachineField ***tail, AstNode *name, ExpressionType type, bool binding)
{
    size_t size, alignment;
    if (binding) {
        size = 2 * sizeof(uint64_t); alignment = _Alignof(uint64_t);
    } else {
        if (!cgen_converter_size(g, type, name, &size)) {
            if (g->failed) return false;
            ModuleMachineField *field = calloc(1, sizeof(*field));
            if (!field) { cgen_error(g, name, "out of memory while preparing external module fields"); return false; }
            *field = (ModuleMachineField){.name = name, .type = type, .dynamic = true};
            **tail = field; *tail = &field->next;
            layout->known = false;
            return true;
        }
        alignment = cgen_converter_alignment(g, type, name);
    }
    if (!size) alignment = 1;
    NativeStorage storage = {layout->size, layout->alignment};
    if (!native_storage_append(&storage, (NativeStorage){size, alignment})) {
        cgen_error(g, name, "external module layout exceeds the native domain");
        return false;
    }
    size_t offset = storage.size - size;
    ModuleMachineField *field = calloc(1, sizeof(*field));
    if (!field) { cgen_error(g, name, "out of memory while preparing external module fields"); return false; }
    *field = (ModuleMachineField){.name = name, .type = type, .offset = offset,
        .size = size, .alignment = alignment, .binding = binding};
    **tail = field; *tail = &field->next;
    layout->size = storage.size;
    layout->alignment = storage.alignment;
    return true;
}

ModuleMachineLayout *cgen_machine_module_layout(Generator *g,
    ExpressionType type, AstNode *site)
{
    if (!cgen_module_type_value(type)) return NULL;
    for (ModuleMachineLayout *layout = g->machine_modules; layout; layout = layout->next)
        if (layout->type == type.identity) return layout->building ? NULL : layout;
    ModuleMachineLayout *layout = calloc(1, sizeof(*layout));
    if (!layout) { cgen_error(g, site, "out of memory while preparing an external module layout"); return NULL; }
    *layout = (ModuleMachineLayout){.type = type.identity, .alignment = 1,
        .building = true, .known = true, .next = g->machine_modules};
    g->machine_modules = layout;
    ModuleMachineField **tail = &layout->fields;
    bool known = true;
    for (AstNode *d = type.identity->as.type_form.members; d && known && !g->failed; d = d->next) {
        if (d->kind == AST_VAR_DECL)
            for (AstNode *name = d->as.declaration.names; name && known; name = name->next)
                known = append_field(g, layout, &tail, name,
                    cgen_prototype_value_type(g, d->as.declaration.type), semantic_fixed_address(d) != NULL);
        else if (d->kind == AST_BIND_DECL)
            for (AstNode *binding = d->as.list.items; binding && known; binding = binding->next)
                known = append_field(g, layout, &tail, binding->as.binding.name,
                    cgen_prototype_value_type(g, binding->as.binding.value), true);
    }
    if (known && layout->known) {
        NativeStorage storage = {layout->size, layout->alignment};
        if (!native_storage_repeat(&storage, 1))
            cgen_error(g, site, "external module layout exceeds the native domain");
        else layout->size = storage.size;
    }
    if (!known) layout->known = false;
    layout->building = false;
    return layout;
}

bool cgen_machine_payload_supported(Generator *g, ExpressionType type, AstNode *site)
{
    if (cgen_module_type_value(type)) {
        if (!cgen_machine_native_module_payload_supported(g, type, site)) return false;
        ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, site);
        layout->requested = true;
        for (ModuleFreezeRoutine *helper = g->freezers; helper; helper = helper->next)
            if (helper->native && helper->module->type == type.identity) helper->external = true;
        return true;
    }
    if (type.kind == TYPE_ARRAY)
        return cgen_machine_payload_supported(g, cgen_prototype_value_type(g, type.identity->as.type_form.element), site);
    if (type.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, type, site);
        if (!record) return false;
        for (RecordField *field = record->fields; field; field = field->next)
            if (!field->component->is_constant && !cgen_machine_payload_supported(g, field->native ?
                (ExpressionType){.kind = TYPE_OTHER, .identity = field->native->type} : field->component->type, site)) return false;
        if ((record->definition->parameter || record->definition->any) && !record->definition->active_variant)
            for (RecordAlternative *arm = record->definition->alternatives; arm; arm = arm->next)
                if (!cgen_machine_payload_supported(g, (ExpressionType){.kind = TYPE_RECORD, .identity = arm->shape}, site)) return false;
        return true;
    }
    return cgen_ctype(type) && type.kind != TYPE_POINTER && type.kind != TYPE_COLLECTION;
}

bool cgen_machine_native_aggregate(Generator *g, ExpressionType type, AstNode *site)
{
    if (type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) return false;
    while (type.kind == TYPE_ARRAY) type = cgen_prototype_value_type(g, type.identity->as.type_form.element);
    if (cgen_module_type_value(type)) return true;
    RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, site) : NULL;
    return record && record->native_components;
}

bool cgen_machine_module_requested(Generator *g, AstNode *type)
{
    AstNode *origin = type->type_template ? type->type_template : type;
    for (ModuleMachineLayout *layout = g->machine_modules; layout; layout = layout->next)
        if (layout->requested && (layout->type->type_template ? layout->type->type_template : layout->type) == origin) return true;
    return false;
}

/* Variant bindings need a persistent active-arm hold; native array leaves
 * need a conversion-wide callback session. Keep those integrations explicit. */
static bool binding_supported(Generator *g, ModuleMachineField *field)
{
    AstNode *binding = field->name->symbol->declaration;
    bool aggregate = field->type.kind == TYPE_ARRAY || field->type.kind == TYPE_RECORD;
    bool module = cgen_module_type_value(field->type);
    if (binding->kind != AST_BINDING || (!aggregate && !module && !cgen_ctype(field->type)) ||
        field->type.kind == TYPE_POINTER || field->type.kind == TYPE_SET || field->type.kind == TYPE_COLLECTION) return false;
    if (aggregate && !cgen_machine_payload_supported(g, field->type, field->name)) return false;
    AstNode *source = binding->as.binding.value;
    NodeChain source_chain = {0};
    while (node_chain_visit(&source_chain, source)) {
        ExpressionType type = cgen_prototype_value_type(g, source);
        if (cgen_machine_native_aggregate(g, type, source)) return false;
        while (type.kind == TYPE_ARRAY) type = cgen_prototype_value_type(g, type.identity->as.type_form.element);
        RecordLayout *record = type.kind == TYPE_RECORD ? cgen_record_layout(g, type, source) : NULL;
        if (record && record->definition->variant) return false;
        if (source->kind == AST_SELECT) source = source->as.select.base;
        else if (source->kind == AST_APPLY) source = source->as.apply.callee;
        else return true;
    }
    return false;
}

static bool module_payload_supported(Generator *g, ExpressionType type, AstNode *site, bool bindings)
{
    Symbol *symbol = semantic_module_body_identifier(type.identity);
    if (symbol && standard_file_type(symbol->standard)) return false;
    ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, site);
    if (!layout) return false;
    for (ModuleMachineField *field = layout->fields; field; field = field->next) {
        if (field->binding) {
            if (!bindings || !binding_supported(g, field)) return false;
            continue;
        }
        if (cgen_module_type_value(field->type)) {
            if (!module_payload_supported(g, field->type, field->name, bindings)) return false;
        } else if (field->type.kind == TYPE_ARRAY || field->type.kind == TYPE_RECORD) {
            if (!cgen_machine_payload_supported(g, field->type, field->name)) return false;
        } else if (!cgen_ctype(field->type) || field->type.kind == TYPE_POINTER || field->type.kind == TYPE_SET || field->type.kind == TYPE_COLLECTION) return false;
    }
    return true;
}

bool cgen_machine_module_payload_supported(Generator *g, ExpressionType type, AstNode *site)
{
    return module_payload_supported(g, type, site, true);
}

bool cgen_machine_native_module_payload_supported(Generator *g, ExpressionType type, AstNode *site)
{
    return module_payload_supported(g, type, site, false);
}

typedef struct MachineValue MachineValue;
typedef struct MachineFieldValue {
    ModuleMachineField *field;
    MachineValue *child;
    AggregateStorage *aggregate;
    ArrayLayout bounds;
    TypeValue *types;
    size_t type, index, native_type, binding_type, wire, object;
    bool type_pointer, native;
    struct MachineFieldValue *next;
} MachineFieldValue;

struct MachineValue {
    ModuleMachineLayout *layout;
    ModuleInstance *instance;
    MachineFieldValue *fields;
    size_t type;
};

static void machine_value_dispose(MachineValue *value)
{
    if (!value) return;
    while (value->fields) {
        MachineFieldValue *field = value->fields;
        value->fields = field->next;
        machine_value_dispose(field->child); free(field);
    }
    free(value);
}

static void field_type(Generator *g, MachineFieldValue *field)
{
    fprintf(g->out, field->type_pointer ? "euc_type_%zu" : "&euc_rt_%zu", field->type);
}

static MachineValue *machine_value(Generator *g, ModuleMachineLayout *layout,
    ModuleInstance *instance, AstNode *site, bool decoding, bool measuring)
{
    if (!layout) { if (!g->failed) cgen_error(g, site, "module payload has no concrete field plan"); return NULL; }
    MachineValue *value = calloc(1, sizeof(*value));
    if (!value) { cgen_error(g, site, "out of memory while preparing a module payload type"); return NULL; }
    *value = (MachineValue){.layout = layout, .instance = instance, .type = ++g->serial};
    MachineFieldValue **tail = &value->fields;
    size_t count = 0;
    RecordEmission emission = cgen_record_emission_begin(g, decoding && !measuring);
    DefinitionContext saved = g->definition;
    for (ModuleMachineField *plan = layout->fields; plan && !g->failed; plan = plan->next) {
        MachineFieldValue *field = calloc(1, sizeof(*field));
        if (!field) { cgen_error(g, site, "out of memory while preparing a module payload field"); break; }
        *field = (MachineFieldValue){.field = plan, .index = count++};
        *tail = field; tail = &field->next;
        g->definition = (DefinitionContext){instance, instance};
        CallBinding *bindings = g->call_bindings;
        if (plan->binding) {
            if (!measuring) {
                bool aggregate = plan->type.kind == TYPE_ARRAY || plan->type.kind == TYPE_RECORD;
                bool module = cgen_module_type_value(plan->type);
                Variable *slot = aggregate || module ? NULL : cgen_variable(g, plan->name->symbol);
                if (aggregate && decoding) {
                    AstNode *syntax = plan->name->symbol->declaration->as.binding.value;
                    field->types = cgen_array_type_values(g, syntax, g->current, false);
                    cgen_freeze_type_values(g, field->types, false); cgen_bind_type_values(g, field->types);
                    if (plan->type.kind == TYPE_ARRAY) {
                        if (!cgen_array_layout(g, plan->type, site, &field->bounds)) break;
                        cgen_runtime_array_bounds(g, &field->bounds, site);
                    }
                }
                if (!module && (!aggregate || decoding))
                    field->binding_type = cgen_record_component_type(g, plan->type, slot && slot->is_unsigned,
                        plan->type.kind == TYPE_ARRAY ? &field->bounds : NULL, site, &emission.types, 0);
            }
            size_t word = ++g->serial;
            field->type = ++g->serial;
            cgen_record_definition(g, word, "EUC_RECORD_INTEGER", "simple", site->span);
            cgen_record_definition(g, field->type, "EUC_RECORD_ARRAY", "array", site->span);
            fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_scalar_type(&euc_rd_%zu, true);\n"
                "EucRecordType euc_rt_%zu = euc_record_array_type(&euc_rd_%zu, &euc_rt_%zu, &euc_rt_%zu, "
                "(EucRecordOrdinal){1, false}, (EucRecordOrdinal){2, false}, ",
                word, word, field->type, field->type, word, word);
            cgen_location(g, site->span); fputs(");\n", g->out);
            cgen_restore_call_bindings(g, bindings);
            continue;
        }
        if (cgen_module_type_value(plan->type)) {
            ModuleInstance *child = cgen_module_instance(g, plan->name->symbol);
            ModuleInstance *view = child ? cgen_module_field_receiver(g, child, instance, MODULE_CHILD, site) : NULL;
            if (!view) { if (!g->failed) cgen_error(g, site, "cannot prepare an external module component"); break; }
            if (decoding) { view->type_environment = instance; cgen_module_prepare_external(g, view, site->span); }
            field->child = machine_value(g, cgen_machine_module_layout(g, plan->type, site), view, site, decoding, measuring);
            if (field->child) field->type = field->child->type;
        } else if (plan->type.kind == TYPE_ARRAY || plan->type.kind == TYPE_RECORD) {
            if (!decoding) {
                AstNode name = {.kind = AST_NAME, .symbol = plan->name->symbol, .scope = site->scope, .span = site->span};
                AggregateStorage *source = cgen_aggregate_value(g, &name);
                if (!source) { if (!g->failed) cgen_error(g, site, "cannot locate an external aggregate field"); break; }
                AggregateStorage view = cgen_aggregate_runtime_view(g, source, site);
                field->aggregate = source;
                field->type = cgen_aggregate_payload_type(&view); field->type_pointer = true;
            } else {
                AstNode *syntax = plan->name->symbol->declaration->as.declaration.type;
                field->types = cgen_array_type_values(g, syntax, g->current, false);
                cgen_freeze_type_values(g, field->types, false); cgen_bind_type_values(g, field->types);
                if (plan->type.kind == TYPE_ARRAY) {
                    if (!cgen_array_layout(g, plan->type, site, &field->bounds)) break;
                    cgen_runtime_array_bounds(g, &field->bounds, site);
                }
                field->type = cgen_record_component_type(g, plan->type, false,
                    plan->type.kind == TYPE_ARRAY ? &field->bounds : NULL, site, &emission.types, 0);
            }
        } else {
            Variable *slot = cgen_variable(g, plan->name->symbol);
            field->type = cgen_record_component_type(g, plan->type, slot && slot->is_unsigned,
                NULL, site, &emission.types, 0);
        }
        if (plan->type.kind == TYPE_ARRAY || plan->type.kind == TYPE_RECORD) {
            ExpressionType leaf = plan->type;
            while (leaf.kind == TYPE_ARRAY) leaf = cgen_prototype_value_type(g, leaf.identity->as.type_form.element);
            RecordLayout *record = leaf.kind == TYPE_RECORD ? cgen_record_layout(g, leaf, site) : NULL;
            field->native = cgen_module_type_value(leaf) || (record && record->native_components);
            if (field->native && !g->failed) {
                field->native_type = field->type;
                if (measuring) {
                    cgen_prepare_record_measure(g, plan->type, plan->name);
                    size_t measured = ++g->serial;
                    fprintf(g->out, "EucRecordType euc_rt_%zu = *(", measured);
                    field_type(g, field); fputs(");\n", g->out);
                    fprintf(g->out, "NativeStorage euc_measure_%zu = euc_record_storage_measure(&euc_rt_%zu, false, 0, ", measured, measured);
                    cgen_location(g, site->span); fputs(");\n", g->out);
                    fprintf(g->out, "euc_rt_%zu.size = euc_measure_%zu.size; euc_rt_%zu.alignment = euc_measure_%zu.alignment;\n",
                        measured, measured, measured, measured);
                    field->type = measured; field->type_pointer = false;
                    cgen_restore_call_bindings(g, bindings);
                    continue;
                }
                cgen_ensure_memory_scope(g);
                size_t external = ++g->serial;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = euc_record_external_type(&euc_memory_%zu, ", external, g->cleanup->id);
                field_type(g, field); fputs(", ", g->out); cgen_location(g, site->span); fputs(");\n", g->out);
                field->type = external; field->type_pointer = true;
            }
        }
        cgen_restore_call_bindings(g, bindings);
    }
    if (!g->failed) {
        cgen_record_definition(g, value->type, "EUC_RECORD_STRUCTURE", "external module", site->span);
        if (count) fprintf(g->out, "EucRecordField euc_external_fields_%zu[%zu] = {0};\n", value->type, count);
        for (MachineFieldValue *field = value->fields; field; field = field->next) {
            fprintf(g->out, "euc_external_fields_%zu[%zu] = (EucRecordField){.name = ", value->type, field->index);
            cgen_quoted(g->out, field->field->name->symbol->name);
            fputs(", .type = ", g->out); field_type(g, field);
            fputs(", .location = {", g->out); cgen_location(g, field->field->name->span); fputs("}};\n", g->out);
        }
        fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_module_payload_type(&euc_rd_%zu, ", value->type, value->type);
        if (count) fprintf(g->out, "euc_external_fields_%zu", value->type); else fputs("NULL", g->out);
        fprintf(g->out, ", %zu, ", count); cgen_location(g, site->span); fputs(");\n", g->out);
    }
    g->definition = saved; cgen_record_emission_end(g, &emission);
    return value;
}

void cgen_prepare_record_measure(Generator *g, ExpressionType type, AstNode *site)
{
    AstNodes pending = {0};
    cgen_push_node(g, &pending, type.identity);
    while (pending.count && !g->failed) {
        AstNode *shape = pending.items[--pending.count];
        ExpressionType current = cgen_prototype_value_type(g, shape);
        if (shape->kind == AST_RECORD_TYPE) current = (ExpressionType){.kind = TYPE_RECORD, .identity = shape};
        if (shape->kind == AST_MODULE_TYPE) current = (ExpressionType){.kind = TYPE_OTHER, .identity = shape};
        if (current.kind == TYPE_ARRAY) {
            ArrayLayout array = {0};
            if (!cgen_array_layout(g, current, site, &array)) break;
            current = cgen_array_element_type(g, &array);
        }
        ModuleNamespace *module = cgen_module_type_value(current) ? cgen_module_namespace(g, current.identity) : NULL;
        if (module) {
            AstNode *origin = module->type->type_template ? module->type->type_template : module->type;
            for (ModuleNamespace *m = g->modules; m; m = m->next)
                if ((m->type->type_template ? m->type->type_template : m->type) == origin)
                    m->measure_layout = m->record_component = true;
            for (ModuleFreezeRoutine *helper = g->freezers; helper; helper = helper->next)
                if (helper->native && helper->module->measure_layout) helper->measure = true;
            continue;
        }
        if (current.kind != TYPE_RECORD) continue;
        RecordLayout *record = cgen_record_layout(g, current, site);
        if (!record || record->measure_prepared) continue;
        record->measure_prepared = true;
        for (RecordField *field = record->fields; field; field = field->next)
            if (!field->component->is_constant)
                cgen_push_node(g, &pending, field->component->declaration->as.declaration.type);
        for (RecordAlternative *arm = record->definition->alternatives; arm; arm = arm->next)
            cgen_push_node(g, &pending, arm->shape);
    }
    ast_nodes_dispose(&pending);
}

size_t cgen_machine_module_measure(Generator *g, ExpressionType type, AstNode *site,
                                  ModuleInstance *stored, bool alignment)
{
    ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, site);
    if (!layout || g->failed) return 0;
    size_t descriptor = 0;
    MachineValue *schema = NULL;
    if (!layout->known) {
        g->uses_record_runtime = true;
        ModuleInstance *context = stored ? stored : cgen_module_measure_context(g, type, site);
        if (!context) { if (!g->failed) cgen_error(g, site, "module type measure requires its definition context"); return 0; }
        type.identity = cgen_module_place(g, context).module->type;
        layout = cgen_machine_module_layout(g, type, site);
        /* Build only metadata. Bind targets and payload transfer belong to
         * converters, not to size/alignment queries. */
        schema = machine_value(g, layout, context, site, stored || type.denotes_type, true);
        if (!schema || g->failed) { machine_value_dispose(schema); return 0; }
        descriptor = schema->type;
    }
    size_t result = ++g->serial;
    fprintf(g->out, "const int64_t euc_t_%zu = ", result);
    if (descriptor) fprintf(g->out, "(int64_t)euc_rt_%zu.%s", descriptor, alignment ? "alignment" : "size");
    else fprintf(g->out, "INT64_C(%zu)", alignment ? layout->alignment : layout->size);
    fputs(";\n", g->out);
    machine_value_dispose(schema);
    return result;
}

static size_t wire_field(Generator *g, size_t parent, size_t index, AstNode *site)
{
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_field_%zu = euc_record_field_view(euc_field_%zu, %zu, ", id, parent, index);
    cgen_location(g, site->span); fputs(");\n", g->out);
    return id;
}

static size_t scalar_object(Generator *g, Variable *slot, size_t type)
{
    size_t id = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_object_%zu = ", id);
    if (slot->runtime_value) {
        cgen_module_field(g, slot, "bound_value"); fprintf(g->out, "; euc_object_%zu.type = &euc_rt_%zu;\n", id, type);
        return id;
    }
    fprintf(g->out, "(EucRecordValue){.type = &euc_rt_%zu, .data = (void *)", type);
    cgen_variable_address(g, slot); fputs(", .flags = (bool *)", g->out);
    cgen_variable_flags_address(g, slot);
    if (g->write_hooks) { fputs(", .write_hook = ", g->out); cgen_write_hook_value(g, cgen_native_place(g, slot)); }
    fputs("};\n", g->out);
    return id;
}

enum { BINDING_VALUES = 1, BINDING_MODULES = 2 };

static unsigned binding_kinds(MachineValue *value)
{
    unsigned kinds = 0;
    for (MachineFieldValue *field = value->fields; field; field = field->next) {
        if (field->field->binding) {
            kinds |= BINDING_VALUES;
            if (cgen_module_type_value(field->field->type)) kinds |= BINDING_MODULES;
        }
        if (field->child) kinds |= binding_kinds(field->child);
    }
    return kinds;
}

static size_t module_object(Generator *g, ModuleInstance *instance, AstNode *site, size_t *type)
{
    ModuleInstance *saved = g->allocation_environment;
    g->allocation_environment = instance;
    AstNode definition = *site; definition.symbol = NULL;
    *type = cgen_native_module_type(g, cgen_module_place(g, instance).module, &definition);
    g->allocation_environment = saved;
    if (g->failed) return 0;
    size_t object = ++g->serial;
    fprintf(g->out, "EucRecordValue euc_object_%zu = {.type = &euc_rt_%zu, .data = ", object, *type);
    cgen_module_pointer(g, instance);
    if (g->write_hooks) { fputs(", .write_hook = ", g->out); cgen_module_reference_hook(g, instance); }
    fputs(", .initialized = true};\n", g->out);
    return object;
}

static void transfer_fields(Generator *g, MachineValue *value, size_t wire,
    AstNode *site, bool decoding, unsigned mapping, const char *checked)
{
    DefinitionContext saved = g->definition;
    for (MachineFieldValue *field = value->fields; field && !g->failed; field = field->next) {
        ModuleMachineField *plan = field->field;
        size_t part = wire_field(g, wire, field->index, site);
        field->wire = part;
        g->definition = (DefinitionContext){value->instance, value->instance};
        if (plan->binding) continue;
        if (field->child) {
            transfer_fields(g, field->child, part, site, decoding, mapping, checked);
            if (mapping & BINDING_MODULES)
                field->object = module_object(g, field->child->instance, site, &field->native_type);
        }
        else if (plan->type.kind == TYPE_ARRAY || plan->type.kind == TYPE_RECORD) {
            AggregateStorage *aggregate = field->aggregate;
            if (decoding) aggregate = cgen_module_external_aggregate(g, value->instance, plan->name,
                field->native ? field->native_type : field->type,
                plan->type.kind == TYPE_ARRAY ? &field->bounds : NULL, field->types, site);
            if (!aggregate) break;
            AggregateStorage view;
            if (decoding) {
                /* Fresh native slots have no value context yet. Their saved
                 * destination descriptor already supplies every type input. */
                view = *aggregate; view.record_type = ++g->serial; view.payload_type = 0;
                fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n",
                    view.record_type, field->native ? field->native_type : field->type);
            } else view = cgen_aggregate_runtime_view(g, aggregate, site);
            if (mapping) {
                field->object = ++g->serial;
                fprintf(g->out, "EucRecordValue euc_object_%zu = ", field->object);
                cgen_record_value_expression(g, &view); fputs(";\n", g->out);
            }
            if (field->native) {
                if (!decoding) {
                    fputs("euc_record_value_ready_checked(", g->out); cgen_record_value_expression(g, &view);
                    fprintf(g->out, ", %s, ", checked); cgen_location(g, site->span); fputs(");\n", g->out);
                }
                fputs("euc_record_external_transfer_checked(", g->out); cgen_record_value_expression(g, &view);
                fprintf(g->out, ", euc_field_%zu, %s, %s, ", part, decoding ? "true" : "false", checked);
                cgen_location(g, site->span); fputs(");\n", g->out);
            } else if (!decoding) {
                fprintf(g->out, "euc_record_require_assignable_checked(euc_field_%zu.type, euc_type_%zu, %s, ",
                    part, cgen_aggregate_payload_type(&view), checked); cgen_location(g, site->span); fputs(");\n", g->out);
                fputs("euc_record_value_ready_checked(", g->out); cgen_record_value_expression(g, &view);
                fprintf(g->out, ", %s, ", checked); cgen_location(g, site->span); fputs(");\n", g->out);
                /* Copy language fields into the zeroed payload. An ordinary
                 * byte converter would preserve padding from the live source. */
                fprintf(g->out, "euc_field_%zu.readonly = false;\neuc_record_copy_payload_mode(euc_field_%zu, ", part, part);
                cgen_record_value_expression(g, &view); fprintf(g->out, ", false, %s, ", checked);
                cgen_location(g, site->span); fputs(");\n", g->out);
            } else {
                fputs("euc_record_convert_into_checked(", g->out); cgen_record_value_expression(g, &view);
                fprintf(g->out, ", euc_field_%zu, NULL, %s, ", part, checked);
                cgen_location(g, site->span); fputs(");\n", g->out);
                if (cgen_converter_needs_normalization(g, plan->type, site)) {
                    fprintf(g->out, "if (!(EUC_CHECKS && %s) && !euc_type_%zu->contains_variants) euc_record_converter_finish_checked(",
                        checked, cgen_aggregate_payload_type(&view));
                    cgen_record_value_expression(g, &view); fputs(", true, false, ", g->out);
                    cgen_location(g, site->span); fputs(");\n", g->out);
                }
            }
        } else {
            AstNode name = {.kind = AST_NAME, .symbol = plan->name->symbol, .scope = site->scope, .span = site->span};
            Variable *storage = cgen_selected_variable(g, &name);
            if (!storage) { if (!g->failed) cgen_error(g, site, "cannot locate an external scalar field"); break; }
            size_t object = mapping || !decoding ? scalar_object(g, storage, field->type) : 0;
            if (mapping) field->object = object;
            size_t ordinal = ++g->serial;
            if (!decoding) fprintf(g->out, "euc_object_%zu.field = euc_field_%zu.field;\n", object, part);
            fprintf(g->out, "EucRecordOrdinal euc_external_%zu = euc_record_external_scalar_checked(euc_%s_%zu, %s, ",
                ordinal, decoding ? "field" : "object", decoding ? part : object, checked);
            cgen_location(g, site->span); fputs(");\n", g->out);
            if (!decoding) {
                fprintf(g->out, "euc_field_%zu.readonly = false;\neuc_record_scalar_write_checked(euc_field_%zu, euc_external_%zu, false, ", part, part, ordinal);
                cgen_location(g, site->span); fputs(");\n", g->out);
            } else {
                size_t scalar = ++g->serial;
                fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, plan->type, storage->is_unsigned), scalar);
                if (cgen_wide(plan->type)) {
                    fprintf(g->out, "euc_record_%s_ordinal(euc_external_%zu, ", storage->is_unsigned ? "unsigned" : "signed", ordinal);
                    cgen_location(g, site->span); fputs(");\n", g->out);
                } else fprintf(g->out, "euc_external_%zu.magnitude;\n", ordinal);
                /* The codec has applied the caller's policy. Store the decoded
                 * payload without repeating checks from the helper's scope. */
                AstNode payload_owner = {.kind = AST_BLOCK, .flags = AST_FLAG_UNCHECKED};
                Scope payload_scope = {.owner = &payload_owner, .parent = site->scope};
                AstNode payload_site = *site; payload_site.scope = &payload_scope;
                AstNode *operation = g->operation_site;
                g->operation_site = &payload_site;
                cgen_value_copy(g, cgen_native_place(g, storage), (ValueOperand){.temporary = scalar, .site = &payload_site});
                g->operation_site = operation;
            }
        }
    }
    if (decoding) cgen_module_activate_external(g, value->instance);
    g->definition = saved;
}

static size_t binding_objects(Generator *g, MachineValue *value, size_t root, size_t table, size_t index)
{
    for (MachineFieldValue *field = value->fields; field; field = field->next) {
        if (field->object) {
            if (table) fprintf(g->out, "euc_binding_objects_%zu[%zu] = (EucExternalBindingObject){"
                ".value = euc_object_%zu, .position = (uint64_t)((unsigned char *)euc_field_%zu.data - (unsigned char *)euc_field_%zu.data), "
                ".logical = %zu, .empty_payload = euc_field_%zu.type->size == 0};\n",
                table, index, field->object, field->wire, root, index, field->wire);
            index++;
        }
        if (field->child) index = binding_objects(g, field->child, root, table, index);
    }
    return index;
}

static MachineFieldValue *module_binding_target(Generator *g, MachineValue *value, ModuleNamespace *module)
{
    for (MachineFieldValue *field = value->fields; field; field = field->next) {
        if (!field->child) continue;
        if (cgen_module_place(g, field->child->instance).module == module) return field;
        MachineFieldValue *found = module_binding_target(g, field->child, module);
        if (found) return found;
    }
    return NULL;
}

static void transfer_bindings(Generator *g, MachineValue *root, MachineValue *value, size_t table,
    AstNode *site, bool decoding)
{
    DefinitionContext saved = g->definition;
    for (MachineFieldValue *field = value->fields; field && !g->failed; field = field->next) {
        if (field->child) { transfer_bindings(g, root, field->child, table, site, decoding); continue; }
        if (!field->field->binding) continue;
        g->definition = (DefinitionContext){value->instance, value->instance};
        AstNode name = {.kind = AST_NAME, .symbol = field->field->name->symbol, .scope = site->scope, .span = site->span};
        bool aggregate = field->field->type.kind == TYPE_ARRAY || field->field->type.kind == TYPE_RECORD;
        bool native = cgen_module_type_value(field->field->type);
        ModuleInstance *module = native ? cgen_module_instance(g, name.symbol) : NULL;
        AggregateStorage *alias = aggregate ? cgen_declared_aggregate(g, name.symbol) : NULL;
        Variable *slot = aggregate || native ? NULL : cgen_selected_variable(g, &name);
        if (!module && !alias && !slot) { if (!g->failed) cgen_error(g, site, "cannot locate external binding storage"); break; }
        bool readonly = native ? !(name.symbol->declaration->flags & AST_FLAG_VAR) : aggregate ? alias->readonly : slot->readonly;
        size_t hook = native ? module->id : aggregate ? alias->id : slot->id;
        if (native && decoding) {
            MachineFieldValue *target = module_binding_target(g, root, cgen_module_place(g, module).module);
            if (!target) { cgen_error(g, site, "C generation cannot restore this module binding's type context"); break; }
            field->binding_type = target->native_type;
        }
        size_t id = ++g->serial;
        fprintf(g->out, "const EucExternalBindingSite euc_binding_site_%zu = {", id);
        cgen_quoted(g->out, name.symbol->name); fputs(", {", g->out);
        cgen_location(g, field->field->name->span); fputs("}};\n", g->out);
        if (!decoding) {
            size_t object;
            if (native) {
                ModuleInstance *source = cgen_module_receiver(g, &name);
                if (!source) break;
                size_t type;
                object = module_object(g, source, site, &type);
                if (!object) break;
            } else if (aggregate) {
                AggregateStorage *source = cgen_aggregate_value(g, &name);
                if (!source) break;
                AggregateStorage view = cgen_aggregate_runtime_view(g, source, site);
                object = ++g->serial;
                fprintf(g->out, "EucRecordValue euc_object_%zu = ", object);
                cgen_record_value_expression(g, &view); fputs(";\n", g->out);
            } else object = scalar_object(g, slot, field->binding_type);
            fprintf(g->out, "euc_external_binding_write(euc_field_%zu.data, euc_field_%zu.type->size, "
                "euc_external_binding_encode(&euc_bindings_%zu, euc_object_%zu, SIZE_MAX, false, euc_binding_site_%zu, ",
                field->wire, field->wire, table, object, id);
            cgen_location(g, site->span); fprintf(g->out, "), euc_binding_site_%zu, ", id);
            cgen_location(g, site->span); fputs(");\n", g->out);
            continue;
        }
        fprintf(g->out, "EucExternalBindingDescriptor euc_binding_descriptor_%zu = euc_external_binding_read(euc_field_%zu.data, "
            "euc_field_%zu.type->size, euc_binding_site_%zu, ", id, field->wire, field->wire, id);
        cgen_location(g, site->span); fputs(");\n", g->out);
        fprintf(g->out, "EucRecordValue euc_bound_%zu = euc_external_binding_decode(&euc_bindings_%zu, euc_binding_descriptor_%zu, "
            "&euc_rt_%zu, %s, euc_binding_site_%zu, ", id, table, id, field->binding_type, readonly ? "false" : "true", id);
        cgen_location(g, site->span); fputs(");\n", g->out);
        if (native) {
            cgen_module_pointer(g, value->instance); fprintf(g->out, "->child_%zu = euc_bound_%zu.data;\n", module->id, id);
        } else if (aggregate) {
            cgen_module_external_aggregate_binding(g, value->instance, field->field->name, id,
                field->field->type.kind == TYPE_ARRAY ? &field->bounds : NULL, field->types, site);
        } else if (slot->runtime_value) {
            cgen_ensure_memory_scope(g);
            cgen_module_field(g, slot, "bound_value");
            fprintf(g->out, " = euc_record_binding_capture(&euc_memory_%zu, euc_bound_%zu, ", g->cleanup->id, id);
            cgen_location(g, site->span); fputs(");\n", g->out);
        } else {
            cgen_module_field(g, slot, "euc_v");
            fprintf(g->out, " = (%s *)euc_bound_%zu.data;\n", cgen_native_ctype(g, slot->type, slot->is_unsigned), id);
            cgen_module_field(g, slot, "euc_i"); fprintf(g->out, " = euc_bound_%zu.flags;\n", id);
        }
        if (g->write_hooks && !readonly) {
            cgen_module_pointer(g, value->instance);
            fprintf(g->out, "->%s_%zu = (EucInvariantBinding){.source = euc_bound_%zu.write_hook", native ? "module_hook" : "binding", hook, id);
            if (cgen_module_exports(cgen_module_place(g, value->instance).module, name.symbol)) {
                fputs(", .owner = {euc_invariant_binding_check, &", g->out);
                cgen_module_pointer(g, value->instance); fputs("->assignment_binding}", g->out);
            }
            fputs("};\n", g->out);
        }
    }
    g->definition = saved;
}

static void transfer_value(Generator *g, MachineValue *value, size_t wire, AstNode *site, bool decoding, const char *checked)
{
    unsigned bindings = binding_kinds(value);
    transfer_fields(g, value, wire, site, decoding, bindings, checked);
    if (!bindings || g->failed) return;
    g->uses_external_bindings = true;
    size_t count = binding_objects(g, value, wire, 0, 0), id = ++g->serial;
    if (count) fprintf(g->out, "EucExternalBindingObject euc_binding_objects_%zu[%zu];\n", id, count);
    binding_objects(g, value, wire, id, 0);
    fprintf(g->out, "EucExternalBindings euc_bindings_%zu = euc_external_bindings(", id);
    if (count) fprintf(g->out, "euc_binding_objects_%zu", id); else fputs("NULL", g->out);
    fprintf(g->out, ", %zu, NULL, NULL, ", count); cgen_location(g, site->span); fputs(");\n", g->out);
    transfer_bindings(g, value, value, id, site, decoding);
}

static AggregateStorage *allocate_payload(Generator *g, MachineValue *schema, AstNode *value)
{
    AggregateStorage *storage = calloc(1, sizeof(*storage));
    if (!storage) { cgen_error(g, value, "out of memory while preparing an external module value"); return NULL; }
    ModuleMachineLayout *layout = schema->layout;
    size_t id = schema->type;
    *storage = (AggregateStorage){.id = id, .record_type = id, .runtime_value = id,
        .reference = true, .view = true, .readonly = true, .initialized = true,
        .value_parameter = true,
        .owner = g->current, .next = g->aggregates};
    g->aggregates = storage;
    fprintf(g->out, "const EucRecordType *euc_type_%zu = &euc_rt_%zu;\n", id, id);
    /* Keep large payloads off the C stack, as for ordinary converters. */
    if (layout->known && layout->size <= 4096 && layout->alignment <= _Alignof(max_align_t))
        fprintf(g->out, "_Alignas(%zu) unsigned char euc_a_%zu[%zu] = {0};\n",
            layout->alignment, id, layout->size ? layout->size : 1);
    else {
        cgen_ensure_memory_scope(g);
        fprintf(g->out, "unsigned char *euc_a_%zu = euc_array_allocate_fields_aligned(&euc_memory_%zu, 1, euc_rt_%zu.size ? euc_rt_%zu.size : 1, 0, euc_rt_%zu.alignment, ",
            id, g->cleanup->id, id, id, id);
        cgen_location(g, value->span); fputs(");\n", g->out);
        fprintf(g->out, "memset(euc_a_%zu, 0, euc_rt_%zu.size);\n", id, id);
    }
    fprintf(g->out, "EucRecordValue euc_field_%zu = {.type = euc_type_%zu, .data = euc_a_%zu, .initialized = true, .readonly = true};\n",
        id, id, id);
    g->uses_record_runtime = true;
    return storage;
}

AggregateStorage *cgen_machine_module_encode(Generator *g, AstNode *call)
{
    AstNode *value = call->as.apply.arguments;
    ExpressionType type = cgen_prototype_value_type(g, value);
    if (!cgen_machine_module_payload_supported(g, type, value)) {
        if (!g->failed) cgen_error(g, value, "module converter input requires supported external payload fields");
        return NULL;
    }
    ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, value);
    ModuleInstance *instance = cgen_module_receiver(g, value);
    if (!instance) {
        if (!g->failed) cgen_error_report(g, value, type.denotes_type ? REPORT_EXPLICIT_CONVERSIONS : REPORT_NONE,
            "module converter argument requires a module value");
        return NULL;
    }
    AstNode *syntax = call->as.apply.callee->symbol->declaration->as.converter.source_type;
    ExpressionType required = cgen_prototype_value_type(g, syntax);
    ModuleNamespace *expected = cgen_module_namespace(g, required.identity);
    if (!expected) { cgen_error(g, value, "module converter source has no prepared type context"); return NULL; }
    CallBinding *bindings = g->call_bindings;
    ModuleTypeOperand actual = {.value = value};
    ModuleTypeOperand formal = {.environment = cgen_call_environment(g, NULL, call->as.apply.callee)};
    ModuleInstance *selected = cgen_module_type_environment(g, syntax, formal.environment);
    if (selected) formal.environment = selected;
    Symbol *prototype = cgen_module_type_identifier(syntax, call->scope);
    (void)cgen_module_value_context(g, cgen_module_instance_identifier(g, value, call->scope), prototype,
        &actual, &formal, value, cgen_module_place(g, instance).module, expected, VALUE_MODULE_ARGUMENT, 0);
    if (!g->failed) cgen_module_argument_preconditions(g, expected, prototype, &formal, instance, value);
    cgen_restore_call_bindings(g, bindings);
    if (g->failed) return NULL;
    MachineValue *schema = machine_value(g, layout, instance, value, false, false);
    AggregateStorage *storage = schema && !g->failed ? allocate_payload(g, schema, value) : NULL;
    if (storage) transfer_value(g, schema, storage->id, value, false, cgen_checks_enabled(g, call) ? "true" : "false");
    machine_value_dispose(schema);
    return storage;
}

static void converter_input(Generator *g, AstNode *call, AggregateStorage *destination)
{
    ExpressionType type = cgen_converter_source_type(g, call->as.apply.callee->symbol->declaration);
    AggregateStorage *aggregate = NULL;
    size_t scalar = 0;
    bool is_unsigned = false;
    bool actual_unsigned = false;
    if (cgen_module_type_value(type)) aggregate = cgen_machine_module_encode(g, call);
    else {
        AstNode *declaration = call->as.apply.callee->symbol->declaration;
        bool routine_address = declaration->as.converter.source_type->kind == AST_SYMBOL;
        scalar = routine_address ?
            cgen_converter_routine_address(g, call) : cgen_expression(g, call->as.apply.arguments);
        actual_unsigned = routine_address || g->last_unsigned;
        if (type.kind == TYPE_ARRAY || type.kind == TYPE_RECORD) aggregate = cgen_aggregate_by_id(g, scalar);
    }
    if (g->failed) return;
    ModuleInstance *environment = cgen_call_environment(g, NULL, call->as.apply.callee);
    if (environment) g->definition = (DefinitionContext){environment, environment};
    if (!aggregate) {
        is_unsigned = cgen_converter_unsigned(g, type, call);
        if (cgen_wide(type)) scalar = cgen_convert(g, scalar, actual_unsigned, is_unsigned, call);
        cgen_converter_range_check(g, type, scalar, is_unsigned, call->as.apply.arguments, true);
    }
    RecordEmission emission = cgen_record_emission_begin(g, false);
    ArrayLayout array = {0};
    if (type.kind == TYPE_ARRAY) {
        if (!cgen_array_layout(g, type, call, &array)) { cgen_record_emission_end(g, &emission); return; }
        cgen_runtime_array_bounds(g, &array, call);
    }
    size_t required = aggregate && cgen_module_type_value(type) ? aggregate->record_type :
        cgen_record_component_type(g, type, is_unsigned, type.kind == TYPE_ARRAY ? &array : NULL, call, &emission.types, 0);
    AggregateStorage source = {0};
    if (aggregate) source = cgen_module_type_value(type) ? *aggregate : cgen_aggregate_runtime_view(g, aggregate, call);
    if (aggregate && !cgen_module_type_value(type) &&
        !cgen_machine_native_aggregate(g, type, call) && cgen_checks_enabled(g, call)) {
        fprintf(g->out, "euc_record_require_assignable(&euc_rt_%zu, euc_type_%zu, ",
            required, cgen_aggregate_payload_type(&source));
        cgen_location(g, call->span); fputs(");\n", g->out);
    }
    /* Read representation bytes before checking individual fields, so scalar
     * failures retain the field declaration and its precise range diagnostic. */
    size_t raw = ++g->serial;
    fprintf(g->out, "EucRecordType euc_input_type_%zu = {.definition = &euc_rd_%zu, .size = euc_rt_%zu.size, .alignment = euc_rt_%zu.alignment};\n",
        raw, destination->id, destination->id, destination->id);
    fprintf(g->out, "EucRecordValue euc_input_%zu = euc_field_%zu; euc_input_%zu.type = &euc_input_type_%zu;\n",
        raw, destination->id, raw, raw);
    fprintf(g->out, cgen_machine_native_aggregate(g, type, call) ?
        "euc_record_convert_external_checked(euc_input_%zu, " : "euc_record_convert_into_checked(euc_input_%zu, ", raw);
    if (aggregate) cgen_record_value_expression(g, &source);
    else fprintf(g->out, "(EucRecordValue){.type = &euc_rt_%zu, .data = (void *)&euc_t_%zu, .initialized = true}", required, scalar);
    fprintf(g->out, ", &euc_rt_%zu, %s, ", required, cgen_checks_enabled(g, call) ? "true" : "false"); cgen_location(g, call->span); fputs(");\n", g->out);
    cgen_record_emission_end(g, &emission);
}

size_t cgen_machine_module_decode(Generator *g, AstNode *call, bool pointers)
{
    CallBinding *bindings = g->call_bindings;
    DefinitionContext definition = g->definition;
    bool pointer_types = g->pointer_converter_types;
    g->pointer_converter_types = pointers;
    /* Module snapshot cleanup shares the existing reference transaction ABI. */
    g->uses_collection_runtime = true;
    if (pointers) g->uses_pointer_converters = g->uses_collection_runtime = true;
    AstNode *syntax = call->as.apply.callee->symbol->declaration->as.converter.target_type;
    ExpressionType type = cgen_prototype_value_type(g, syntax);
    ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, call);
    ModuleNamespace *module = cgen_module_namespace(g, type.identity);
    AggregateStorage *payload = NULL;
    MachineValue *schema = NULL;
    ModuleInstance *result = NULL;
    if (!layout || !module) { if (!g->failed) cgen_error(g, call, "module converter result has no concrete layout"); goto finish; }
    ModuleInstance *environment = cgen_call_environment(g, NULL, call->as.apply.callee);
    if (environment) g->definition = (DefinitionContext){environment, environment};
    size_t descriptor = cgen_native_module_type(g, module, syntax);
    if (g->failed) goto finish;
    result = calloc(1, sizeof(*result));
    if (!result) { cgen_error(g, call, "out of memory while preparing a decoded module value"); goto finish; }
    *result = (ModuleInstance){.module = module, .declared_module = module, .reference = true,
        .owner = g->current, .id = ++g->serial, .result_site = call, .result_epoch = g->result_epoch,
        .result_environment = definition.environment, .result_owner = definition.owner, .next = g->instances};
    g->instances = result;
    cgen_ensure_memory_scope(g);
    fprintf(g->out, "EucModule_%zu *euc_m_%zu;\nif (euc_rt_%zu.native->copy_context) euc_m_%zu = "
        "euc_rt_%zu.native->copy_context(euc_rt_%zu.native_context, &euc_memory_%zu, ",
        module->id, result->id, descriptor, result->id, descriptor, descriptor, g->cleanup->id);
    cgen_location(g, call->span); fputs(");\nelse {\n", g->out);
    fprintf(g->out, "euc_m_%zu = euc_array_value_allocate(&euc_memory_%zu, 1, sizeof *euc_m_%zu, ",
        result->id, g->cleanup->id, result->id);
    cgen_location(g, call->span); fprintf(g->out, "); *euc_m_%zu = (EucModule_%zu){0};\n}\n", result->id, module->id);
    cgen_module_pointer(g, result); fputs("->managed_memory = true;\n", g->out);
    if (g->write_hooks) fprintf(g->out, "const EucInvariant euc_mh_%zu = {0}; (void)euc_mh_%zu;\n", result->id, result->id);
    schema = machine_value(g, layout, result, call, true, false);
    payload = schema && !g->failed ? allocate_payload(g, schema, call) : NULL;
    if (!payload || g->failed) goto finish;
    g->definition = definition;
    converter_input(g, call, payload);
    if (g->failed) goto finish;
    transfer_value(g, schema, payload->id, call, true, cgen_checks_enabled(g, call) ? "true" : "false");
    cgen_module_external_memory(g, result, call);
    fprintf(g->out, "euc_rt_%zu.native->check((EucRecordValue){.type = &euc_rt_%zu, .data = euc_m_%zu, "
        ".owner = &euc_memory_%zu, .initialized = true}, ", descriptor, descriptor, result->id, g->cleanup->id);
    cgen_location(g, call->span); fputs(");\n", g->out);
    result->context = cgen_prepare_reference_context(g, result, call->span);
    if (!g->failed) cgen_register_module_snapshot(g, result, call);
finish:
    machine_value_dispose(schema);
    cgen_restore_call_bindings(g, bindings);
    g->definition = definition; g->pointer_converter_types = pointer_types;
    return result && !g->failed ? result->id : 0;
}

/* Adapters share the direct-module field plan. Their owner is supplied by
 * the surrounding aggregate, not by an independently constructed instance. */
/* External profiles identify the language type, independent of the private
 * C frame selected for a particular argument recipe. Local definition keys
 * remain parameters; two executions of a declaration stay distinct. */
static void external_profile(Generator *g, ModuleNamespace *module,
    ModuleInstance *instance, size_t type)
{
    AstNode *origin = module->type->type_template ? module->type->type_template : module->type;
    if (!module->external_identity) {
        for (ModuleNamespace *m = g->modules; m; m = m->next)
            if (m->external_identity && (m->type->type_template ? m->type->type_template : m->type) == origin)
                module->external_identity = m->external_identity;
        if (!module->external_identity) {
            module->external_identity = ++g->serial;
            fprintf(g->globals, "static const unsigned char euc_external_identity_%zu = 0;\n", module->external_identity);
        }
    }
    size_t definition = ++g->serial;
    fprintf(g->out, "static const EucRecordDefinition euc_rd_%zu = {EUC_RECORD_STRUCTURE, \"external module\", &euc_external_identity_%zu, {",
        definition, module->external_identity);
    cgen_location(g, module->type->span); fputs("}};\n", g->out);
    fprintf(g->out, "euc_rt_%zu.definition = &euc_rd_%zu;\n", type, definition);
    size_t count = 0;
    for (Capture *c = module->environment; c; c = c->next)
        if (c->place.kind == VALUE_NATIVE && c->place.storage.scalar->definition_identity) count++;
    for (ModuleContract *c = module->contracts; c; c = c->next)
        if (c->sample && c->sample->definition_identity) count++;
    if (!count) return;
    size_t scalar = ++g->serial;
    cgen_record_definition(g, scalar, "EUC_RECORD_INTEGER", "simple", module->type->span);
    fprintf(g->out, "EucRecordType euc_rt_%zu = euc_record_scalar_type(&euc_rd_%zu, true);\n"
        "EucRecordConstant euc_external_keys_%zu[%zu];\n", scalar, scalar, type, count);
    size_t index = 0;
    for (Capture *c = module->environment; c; c = c->next) {
        if (c->place.kind != VALUE_NATIVE || !c->place.storage.scalar->definition_identity) continue;
        fprintf(g->out, "euc_external_keys_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_m_%zu->definition_%zu};\n",
            type, index++, scalar, instance->id, c->place.storage.scalar->id);
    }
    for (ModuleContract *c = module->contracts; c; c = c->next) {
        if (!c->sample || !c->sample->definition_identity) continue;
        fprintf(g->out, "euc_external_keys_%zu[%zu] = (EucRecordConstant){&euc_rt_%zu, &euc_m_%zu->contract_%zu.bits};\n",
            type, index++, scalar, instance->id, c->id);
    }
    fprintf(g->out, "euc_rt_%zu.parameters = euc_external_keys_%zu; euc_rt_%zu.parameter_count = %zu;\n", type, type, type, count);
}

void cgen_emit_module_measure(Generator *g, ModuleFreezeRoutine *helper)
{
    FILE *out = g->out;
    Routine *current = g->current;
    CleanupScope *cleanup = g->cleanup;
    DefinitionContext definition = g->definition;
    bool global = g->global_declarations, private = g->private_operations;
    SourceSpan callback = g->native_callback_source;
    AstNode site = helper->site;
    g->native_callback_source = site.span;
    site.span.file_name = cgen_native_callback_location;
    g->out = g->functions; g->current = &helper->routine;
    g->global_declarations = false; g->private_operations = true;
    CleanupScope scope = {.id = ++g->serial, .allocated = true};
    g->cleanup = &scope;
    ModuleInstance *instance = helper->to;
    g->definition = (DefinitionContext){instance, instance};
    fprintf(g->out, "static NativeStorage euc_measure_module_%zu(const EucRecordType *type, const char *file, size_t line, size_t column) {\n"
        "(void)file; (void)line; (void)column;\nEucMemoryScope euc_memory_%zu = {0};\n"
        "EucRecordValue value = {.type = type, .owner = &euc_memory_%zu}; (void)value;\n"
        "EucModule_%zu *euc_m_%zu;\n"
        "if (type->native->copy_context) euc_m_%zu = type->native->copy_context(type->native_context, value.owner, file, line, column);\n"
        "else { euc_m_%zu = euc_array_value_allocate(value.owner, 1, sizeof *euc_m_%zu, file, line, column); "
        "*euc_m_%zu = (EucModule_%zu){0}; }\n",
        helper->id, scope.id, scope.id, helper->module->id, instance->id, instance->id,
        instance->id, instance->id, instance->id, helper->module->id);
    ExpressionType type = {.kind = TYPE_OTHER, .identity = helper->module->type};
    MachineValue *schema = machine_value(g, cgen_machine_module_layout(g, type, &site), instance, &site, true, true);
    if (schema && !g->failed) {
        cgen_module_external_memory(g, instance, &site);
        fprintf(g->out, "NativeStorage result = {euc_rt_%zu.size, euc_rt_%zu.alignment};\n"
            "euc_memory_release(&euc_memory_%zu); return result;\n}\n"
            "static const EucRecordMeasureOperations euc_measure_ops_%zu = {euc_measure_module_%zu};\n",
            schema->type, schema->type, scope.id, helper->id, helper->id);
    }
    machine_value_dispose(schema);
    cgen_restore_call_bindings(g, NULL);
    g->out = out; g->current = current; g->cleanup = cleanup;
    g->definition = definition; g->global_declarations = global;
    g->private_operations = private; g->native_callback_source = callback;
}

void cgen_emit_machine_module(Generator *g, ModuleFreezeRoutine *helper)
{
    FILE *out = g->out;
    Routine *current = g->current;
    CleanupScope *cleanup = g->cleanup;
    DefinitionContext definition = g->definition;
    bool global = g->global_declarations, private = g->private_operations;
    SourceSpan callback = g->native_callback_source;
    AstNode site = helper->site;
    g->native_callback_source = site.span;
    site.span.file_name = cgen_native_callback_location;
    g->out = g->functions; g->current = &helper->routine;
    g->global_declarations = false; g->private_operations = true;
    CleanupScope scope = {.id = ++g->serial, .allocated = true};
    g->cleanup = &scope;
    fprintf(g->globals, "#define euc_memory_%zu (*value.owner)\n", scope.id);
    ExpressionType type = {.kind = TYPE_OTHER, .identity = helper->module->type};
    ModuleMachineLayout *layout = cgen_machine_module_layout(g, type, &site);
    for (unsigned operation = 0; operation < 3 && !g->failed; operation++) {
        bool descriptor = operation == 0, decoding = operation != 1;
        ModuleInstance *instance = decoding ? helper->to : helper->from;
        g->definition = (DefinitionContext){instance, instance};
        if (descriptor) {
            fprintf(g->out, "static const EucRecordType *euc_external_type_%zu(const EucRecordType *type, EucMemoryScope *owner, const char *file, size_t line, size_t column) {\n"
                "EucRecordValue value = {.type = type, .owner = owner}; (void)value;\n", helper->id);
        } else {
            fprintf(g->out, "static void euc_external_%s_%zu(EucRecordValue value, EucRecordValue bytes, bool checked, const char *file, size_t line, size_t column) {\n",
                decoding ? "decode" : "encode", helper->id);
            fputs("(void)checked;\n", g->out);
        }
        fputs("(void)file; (void)line; (void)column;\n", g->out);
        if (descriptor) {
            fprintf(g->out, "EucModule_%zu *euc_m_%zu;\nif (type->native->copy_context) euc_m_%zu = type->native->copy_context(type->native_context, owner, file, line, column);\n"
                "else { euc_m_%zu = euc_array_value_allocate(owner, 1, sizeof *euc_m_%zu, file, line, column); *euc_m_%zu = (EucModule_%zu){0}; }\n",
                helper->module->id, instance->id, instance->id, instance->id, instance->id, instance->id, helper->module->id);
        } else {
            fprintf(g->out, "EucModule_%zu *euc_m_%zu = value.data; (void)euc_m_%zu;\n",
                helper->module->id, instance->id, instance->id);
            if (decoding) fprintf(g->out,
                "if (value.type->native->copy_context) *euc_m_%zu = *(EucModule_%zu *)value.type->native->copy_context(value.type->native_context, value.owner, file, line, column);\n"
                "else *euc_m_%zu = (EucModule_%zu){0};\n",
                instance->id, helper->module->id, instance->id, helper->module->id);
        }
        MachineValue *schema = machine_value(g, layout, instance, &site, decoding, false);
        if (!schema || g->failed) { machine_value_dispose(schema); break; }
        if (descriptor) {
            cgen_module_external_memory(g, instance, &site);
            external_profile(g, helper->module, instance, schema->type);
            fprintf(g->out, "return euc_record_type_capture(owner, &euc_rt_%zu, file, line, column);\n", schema->type);
        } else {
            fprintf(g->out, "EucRecordValue euc_field_%zu = bytes; euc_field_%zu.type = &euc_rt_%zu; (void)euc_field_%zu;\n",
                schema->type, schema->type, schema->type, schema->type);
            transfer_value(g, schema, schema->type, &site, decoding, "checked");
            if (decoding) cgen_module_external_memory(g, instance, &site);
        }
        fputs("}\n", g->out);
        machine_value_dispose(schema);
        cgen_restore_call_bindings(g, NULL);
    }
    fprintf(g->out, "static void euc_external_transfer_%zu(EucRecordValue value, EucRecordValue bytes, bool decoding, bool checked, const char *file, size_t line, size_t column) {\n"
        "if (decoding) euc_external_decode_%zu(value, bytes, checked, file, line, column); else euc_external_encode_%zu(value, bytes, checked, file, line, column);\n}\n"
        "static const EucRecordExternalOperations euc_external_ops_%zu = {euc_external_type_%zu, euc_external_transfer_%zu};\n",
        helper->id, helper->id, helper->id, helper->id, helper->id, helper->id);
    g->out = out; g->current = current; g->cleanup = cleanup;
    g->definition = definition; g->global_declarations = global;
    g->private_operations = private; g->native_callback_source = callback;
}

void cgen_machine_dispose(Generator *g)
{
    while (g->machine_modules) {
        ModuleMachineLayout *layout = g->machine_modules;
        g->machine_modules = layout->next;
        while (layout->fields) {
            ModuleMachineField *field = layout->fields;
            layout->fields = field->next; free(field);
        }
        free(layout);
    }
}
