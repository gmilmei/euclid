#include "cgen_fixed.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include <inttypes.h>
#include <stdlib.h>

typedef struct FixedRegion {
    uint64_t first, last;
    AstNode *site, *instance;
} FixedRegion;

typedef struct FixedInstance {
    AstNode *type, *site;
} FixedInstance;

typedef struct FixedStorage {
    FixedRegion *regions;
    FixedInstance *instances;
    size_t count, capacity, instance_count, instance_capacity;
} FixedStorage;

static bool fixed_size(Generator *g, AstNode *declaration, size_t *size)
{
    ExpressionType type = cgen_prototype_value_type(g, declaration->as.declaration.type);
    ExpressionType leaf = type;
    while (leaf.kind == TYPE_ARRAY) leaf = cgen_prototype_value_type(g, leaf.identity->as.type_form.element);
    if (cgen_module_type_value(leaf)) {
        cgen_error(g, declaration, "fixed-address module values are not yet supported");
        return false;
    }
    if (leaf.kind == TYPE_RECORD) {
        RecordLayout *record = cgen_record_layout(g, leaf, declaration);
        if (record && record->native_components) {
            cgen_error(g, declaration, "fixed-address module components require a defined standard representation");
            return false;
        }
    }
    if (!cgen_converter_size(g, type, declaration, size)) {
        if (!g->failed) cgen_error(g, declaration,
            "fixed-address storage requires a defined fixed native representation");
        return false;
    }
    return true;
}

static bool add_region(Generator *g, FixedStorage *storage, AstNode *field, AstNode *name, AstNode *instance)
{
    size_t size;
    if (!fixed_size(g, field, &size)) return false;
    uint64_t address = constant_evaluate(field->as.declaration.address->as.address.value,
        &g->context->diagnostics).magnitude;
    ExpressionType type = semantic_expression_type(g->context, field->as.declaration.type);
    size_t alignment = cgen_converter_alignment(g, type, field);
    if (!alignment || address % alignment) {
        while (type.kind == TYPE_ARRAY)
            type = cgen_prototype_value_type(g, type.identity->as.type_form.element);
        cgen_error_report(g, name,
            alignment && type.kind != TYPE_REAL && type.kind != TYPE_UNKNOWN && type.kind != TYPE_ERROR ? REPORT_TYPES : REPORT_NONE,
            "fixed address does not satisfy the variable type's alignment");
        return false;
    }
    if (!size) return true;
    if (address > UINT64_MAX - (size - 1)) {
        cgen_error(g, name, "fixed-address storage extends beyond the address space");
        return false;
    }
    FixedRegion region = {.first = address, .last = address + size - 1, .site = name, .instance = instance};
    for (size_t i = 0; i < storage->count; i++) {
        FixedRegion *other = &storage->regions[i];
        if (region.first <= other->last && other->first <= region.last) {
            cgen_error_report(g, name, REPORT_CONSTANTS_VARIABLES,
                "fixed-address variable overlaps another fixed-address variable");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, other->site->span,
                "overlapping variable is declared here");
            if (instance != g->entry_module)
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, instance->span,
                    "containing module instance is declared here");
            if (other->instance != g->entry_module && other->instance != instance)
                diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, other->instance->span,
                    "previous containing module instance is declared here");
            return false;
        }
    }
    FixedRegion *regions = worklist_reserve(storage->regions, &storage->capacity,
        storage->count, 1, sizeof(*regions));
    if (!regions) { cgen_error(g, name, "out of memory while checking fixed-address regions"); return false; }
    storage->regions = regions;
    regions[storage->count++] = region;
    return true;
}

static bool visit_module(Generator *g, FixedStorage *storage, AstNode *type, AstNode *site)
{
    if (!semantic_type_has_fixed_address(g->context, type)) return true;
    for (size_t i = 0; i < storage->instance_count; i++)
        if (storage->instances[i].type == type) {
            cgen_error_report(g, site, REPORT_CONSTANTS_VARIABLES,
                "module type with fixed-address components already has a variable instance");
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, storage->instances[i].site->span,
                "previous instance is declared here");
            return false;
        }
    FixedInstance *instances = worklist_reserve(storage->instances, &storage->instance_capacity,
        storage->instance_count, 1, sizeof(*instances));
    if (!instances) { cgen_error(g, site, "out of memory while checking fixed-address instances"); return false; }
    storage->instances = instances;
    instances[storage->instance_count++] = (FixedInstance){type, site};
    for (AstNode *field = type->as.type_form.members; field; field = field->next) {
        if (field->kind != AST_VAR_DECL) continue;
        bool absolute = semantic_fixed_address(field) != NULL;
        if (!absolute && !semantic_type_has_fixed_address(g->context, field->as.declaration.type)) continue;
        AstNode *shape = absolute ? NULL : semantic_component_shape(g->context, field->as.declaration.type);
        for (AstNode *name = field->as.declaration.names; name; name = name->next) {
            if (absolute) {
                if (!add_region(g, storage, field, name, site)) return false;
            } else if (shape && shape->kind == AST_MODULE_TYPE && !visit_module(g, storage, shape, name)) return false;
        }
    }
    return true;
}

void cgen_validate_fixed_storage(Generator *g)
{
    FixedStorage storage = {0};
    (void)visit_module(g, &storage, g->entry_module, g->entry_module);
    free(storage.regions); free(storage.instances);
}

void cgen_fixed_declaration(Generator *g, AstNode *declaration)
{
    size_t size;
    if (!fixed_size(g, declaration, &size)) return;
    ConstantValue address = constant_evaluate(declaration->as.declaration.address->as.address.value,
        &g->context->diagnostics);
    ExpressionType type = semantic_expression_type(g->context, declaration->as.declaration.type);
    for (AstNode *name = declaration->as.declaration.names; name && !g->failed; name = name->next) {
        AggregateStorage *a = cgen_aggregate_storage(g, name->symbol);
        Variable *v = cgen_variable(g, name->symbol);
        if (a) {
            CallBinding *saved = g->call_bindings;
            cgen_freeze_type_values(g, a->types, true);
            cgen_bind_type_values(g, a->types);
            cgen_define_type(g, declaration->as.declaration.type);
            if (!cgen_aggregate_is_record(a)) {
                ArrayLayout bounds = cgen_copy_array_layout(g, a->layout);
                cgen_runtime_array_bounds(g, &bounds, name);
                cgen_dimension_copy(g, &a->layout, &bounds);
            }
            if (a->runtime_value) {
                if (!g->uses_fixed_types) {
                    fputs("static EucMemoryScope euc_fixed_types = {0};\n", g->globals);
                    g->uses_fixed_types = true;
                }
                RecordEmission emission = cgen_record_emission_begin(g, false);
                size_t descriptor = cgen_record_component_type(g, type, a->layout.is_unsigned,
                    cgen_aggregate_is_record(a) ? NULL : &a->layout, name, &emission.types, 0);
                fprintf(g->out, "euc_field_%zu = (EucRecordValue){.type = euc_record_type_freeze(&euc_fixed_types, &euc_rt_%zu, ",
                    a->id, descriptor);
                cgen_location(g, name->span);
                fprintf(g->out, "), .data = (unsigned char *)(uintptr_t)UINT64_C(%" PRIu64 "), "
                    ".flags = euc_self_%zu->external_flags_%zu, .initialized = true};\n"
                    "memset(euc_ai_%zu, 1, sizeof euc_self_%zu->external_flags_%zu);\n",
                    address.magnitude, a->module->id, a->id, a->id, a->module->id, a->id);
                cgen_record_emission_end(g, &emission);
            } else fprintf(g->out, "euc_a_%zu = (%s *)(uintptr_t)UINT64_C(%" PRIu64 ");\n"
                "euc_ai_%zu = euc_self_%zu->external_flags_%zu;\n"
                "memset(euc_ai_%zu, 1, sizeof euc_self_%zu->external_flags_%zu);\n",
                a->id, cgen_native_ctype(g, cgen_array_element_type(g, &a->layout), a->layout.is_unsigned), address.magnitude,
                a->id, a->module->id, a->id, a->id, a->module->id, a->id);
            cgen_restore_call_bindings(g, saved);
        } else if (v) {
            cgen_module_field(g, v, "euc_v");
            fprintf(g->out, " = (%s *)(uintptr_t)UINT64_C(%" PRIu64 ");\n",
                cgen_native_ctype(g, type, v->is_unsigned), address.magnitude);
            cgen_module_field(g, v, "euc_i"); fputs(" = NULL;\n", g->out);
        } else cgen_error(g, name, "fixed-address storage has no prepared native view");
        if (!g->failed) {
            fprintf(g->out, "EUC_EXTERNAL_REGION(euc_external_%zu, UINT64_C(%" PRIu64 "), (size_t)%zu, ",
                a ? a->id : v->id, address.magnitude, size);
            cgen_location(g, name->span); fputs(");\n", g->out);
        }
    }
    AstNode *initializer = declaration->as.declaration.value;
    if (!initializer || g->failed) return;
    AstNode *first = declaration->as.declaration.names;
    AggregateStorage *aggregate = cgen_aggregate_storage(g, first->symbol);
    if (aggregate && first->next) {
        AggregateStorage *source = cgen_aggregate_value(g, initializer);
        if (!source) return;
        ValuePlace value = cgen_aggregate_place(g, source);
        cgen_value_ready(g, value, initializer, VALUE_READ);
        for (AstNode *name = first; name && !g->failed; name = name->next) {
            AggregateStorage *target = cgen_aggregate_storage(g, name->symbol);
            if (!cgen_array_compatible_mode(g, target, source, initializer, VALUE_ASSIGNMENT)) return;
            ValuePlace destination = cgen_aggregate_place(g, target);
            cgen_value_copy(g, destination, (ValueOperand){.place = value, .site = initializer, .borrowed = name->next != NULL});
            cgen_check_written_value(g, destination, initializer->span);
        }
    } else if (aggregate) cgen_value_assign(g, cgen_aggregate_place(g, aggregate), initializer);
    else cgen_value_assign(g, cgen_native_place(g, cgen_variable(g, first->symbol)), initializer);
}
