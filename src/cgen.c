#include "cgen_bound_objects.h"
#include "cgen_internal.h"
#include "cgen_integer.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_module_frames.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_statements.h"
#include "cgen_fixed.h"
#include "cgen_machine.h"
#include "cgen_collections.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* The generator borrows these streams while routing declarations and bodies.
 * Their owner closes each stream once, including partially opened output. */
typedef struct OutputStreams {
    FILE *stage, *globals, *functions;
} OutputStreams;

const char cgen_native_callback_location[] = "<native callback>";

void cgen_error(Generator *g, AstNode *n, const char *message)
{
    cgen_error_report(g, n, REPORT_NONE, message);
}

void cgen_error_report(Generator *g, AstNode *n, DiagnosticReportSection section, const char *message)
{
    if (!g->failed)
        diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, n->span, section, "%s", message);
    g->failed = true;
}

SourceSpan cgen_scope_end(SourceSpan span)
{
    span.start = span.end;
    return span;
}

void cgen_quoted(FILE *out, const char *s)
{
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(out, "\\%c", *p);
        else if (*p >= 32 && *p < 127 && *p != '?') fputc(*p, out);
        else fprintf(out, "\\%03o", *p);
    }
    fputc('"', out);
}

void cgen_location(Generator *g, SourceSpan span)
{
    if (span.file_name == cgen_native_callback_location) { fputs("file, line, column", g->out); return; }
    cgen_quoted(g->out, span.file_name ? span.file_name : "<source>");
    fprintf(g->out, ", (size_t)%zu, (size_t)%zu", span.start.line, span.start.column);
}

bool cgen_checks_enabled(Generator *g, AstNode *site)
{
    AstNode *operation = g->operation_site ? g->operation_site : site;
    return g->checks && !g->metadata_replay &&
        semantic_checking_enabled(operation ? operation->scope : NULL);
}

bool cgen_value_read_checks_enabled(Generator *g, AstNode *site)
{
    return !g->value_read_handled && cgen_checks_enabled(g, site);
}

void cgen_value_read_location(Generator *g, AstNode *site, SourceSpan span)
{
    fputs(cgen_value_read_checks_enabled(g, site) ? "true, " : "false, ", g->out);
    cgen_location(g, span);
}

void cgen_checking_location(Generator *g, AstNode *site, SourceSpan span)
{
    fputs(cgen_checks_enabled(g, site) ? "true, " : "false, ", g->out);
    cgen_location(g, span);
}

void cgen_push_node(Generator *g, NodeStack *stack, AstNode *node)
{
    if (!node || g->failed) return;
    if (!ast_nodes_push(stack, node))
        cgen_error(g, node, "out of memory while preparing nested routines");
}

void cgen_push_children(Generator *g, NodeStack *stack, AstNode *node)
{
    AstNode *children[AST_MAX_CHILDREN];
    size_t count = ast_compilation_children(node, children);
    for (size_t i = 0; i < count; i++) cgen_push_node(g, stack, children[i]);
}

void cgen_copy_output(Generator *g, FILE *input, FILE *output, AstNode *root)
{
    /* rewind would clear an earlier write error. Reject a damaged staging
     * stream before flushing or seeking, and check both operations too. */
    if (ferror(input) || fflush(input) || fseek(input, 0, SEEK_SET)) {
        cgen_error(g, root, "cannot read temporary C output");
        return;
    }
    char buffer[4096];
    size_t length;
    while (!g->failed && (length = fread(buffer, 1, sizeof(buffer), input)) != 0)
        if (fwrite(buffer, 1, length, output) != length) cgen_error(g, root, "cannot write C output");
    if (ferror(input)) cgen_error(g, root, "cannot read temporary C output");
}

static void output_streams_close(OutputStreams *streams)
{
    FILE *files[] = {streams->stage, streams->globals, streams->functions};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (files[i]) fclose(files[i]);
    *streams = (OutputStreams){0};
}

static bool output_streams_open(OutputStreams *streams)
{
    *streams = (OutputStreams){0};
    FILE **files[] = {&streams->stage, &streams->globals, &streams->functions};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (!(*files[i] = tmpfile())) { output_streams_close(streams); return false; }
    return true;
}

static void generator_destroy(Generator *g)
{
    cgen_restore_call_bindings(g, NULL);
    while (g->zones) { ZoneAdapter *next = g->zones->next; free(g->zones); g->zones = next; }
    while (g->sets) { SetLayout *next = g->sets->next; free(g->sets); g->sets = next; }
    while (g->value_cleanups) {
        ValueCleanup *next = g->value_cleanups->allocated_next;
        /* An adopted shared binding still keeps its compiler-owned view. */
        free(g->value_cleanups->aggregate); free(g->value_cleanups);
        g->value_cleanups = next;
    }
    while (g->variables) { Variable *next = g->variables->next; free(g->variables); g->variables = next; }
    while (g->pointer_collections) {
        PointerCollection *next = g->pointer_collections->next;
        while (g->pointer_collections->owners) {
            PointerCollectionOwner *owner = g->pointer_collections->owners;
            g->pointer_collections->owners = owner->next; free(owner);
        }
        free(g->pointer_collections); g->pointer_collections = next;
    }
    while (g->bindings) { Binding *next = g->bindings->next; free(g->bindings); g->bindings = next; }
    while (g->aggregates) { AggregateStorage *next = g->aggregates->next; free(g->aggregates); g->aggregates = next; }
    while (g->layouts) { ArrayLayout *next = g->layouts->next_allocated; free(g->layouts); g->layouts = next; }
    while (g->records) {
        RecordLayout *next = g->records->next;
        while (g->records->calls) {
            RecordCall *c = g->records->calls; g->records->calls = c->next; free(c);
        }
        while (g->records->dependencies) {
            RecordDependency *d = g->records->dependencies;
            g->records->dependencies = d->next; free(d);
        }
        while (g->records->fields) { RecordField *field = g->records->fields; g->records->fields = field->next; free(field->initial_data); free(field); }
        free(g->records);
        g->records = next;
    }
    while (g->variant_families) {
        VariantFamily *next = g->variant_families->next;
        free(g->variant_families); g->variant_families = next;
    }
    cgen_machine_dispose(g);
    while (g->modules) {
        ModuleNamespace *next = g->modules->next;
        while (g->modules->binding_owners) {
            ModuleBindingOwner *owner = g->modules->binding_owners;
            g->modules->binding_owners = owner->next; free(owner);
        }
        while (g->modules->receivers) {
            ReceiverCapture *capture = g->modules->receivers;
            g->modules->receivers = capture->next; free(capture);
        }
        while (g->modules->type_captures) {
            ModuleCapture *capture = g->modules->type_captures;
            g->modules->type_captures = capture->next; free(capture);
        }
        while (g->modules->contracts) {
            ModuleContract *c = g->modules->contracts;
            g->modules->contracts = c->next; free(c);
        }
        while (g->modules->environment) {
            Capture *capture = g->modules->environment;
            g->modules->environment = capture->next; free(capture);
        }
        while (g->modules->environment_modules) {
            ModuleCapture *capture = g->modules->environment_modules;
            g->modules->environment_modules = capture->next; free(capture);
        }
        if (g->modules->declaration == &g->modules->anonymous_declaration)
            g->modules->type->symbol = g->modules->original_type_symbol;
        while (g->modules->intermediate_receivers) {
            ModuleIntermediateReceiver *step = g->modules->intermediate_receivers;
            g->modules->intermediate_receivers = step->next; free(step);
        }
        while (g->modules->frame_fields) {
            ModuleFrameField *field = g->modules->frame_fields;
            g->modules->frame_fields = field->next; free(field->record_path); free(field);
        }
        free(g->modules->definition.inputs);
        free(g->modules); g->modules = next;
    }
    while (g->reference_contexts) {
        ModuleReferenceContext *next = g->reference_contexts->next;
        free(g->reference_contexts->bindings); free(g->reference_contexts); g->reference_contexts = next;
    }
    while (g->variants) { RoutineVariant *next = g->variants->next; free(g->variants->bindings); cgen_free_integer_arguments(g->variants->integers); free(g->variants); g->variants = next; }
    while (g->freezers) { ModuleFreezeRoutine *next = g->freezers->next; free(g->freezers); g->freezers = next; }
    while (g->instances) { ModuleInstance *next = g->instances->next; free(g->instances); g->instances = next; }
    while (g->module_cleanups) { ModuleCleanup *next = g->module_cleanups->next_allocated; free(g->module_cleanups); g->module_cleanups = next; }
    ast_nodes_dispose(&g->definitions);
    cgen_collection_inputs_dispose(g);
    record_model_destroy(g->record_templates);
    cgen_bound_counters_dispose(g);
    while (g->binding_bounds) { ScalarBindingBounds *next = g->binding_bounds->next; free(g->binding_bounds); g->binding_bounds = next; }
    while (g->scalar_bounds) { ScalarBounds *next = g->scalar_bounds->next; free(g->scalar_bounds); g->scalar_bounds = next; }
    while (g->type_values) { TypeValue *next = g->type_values->next_allocated; free(g->type_values); g->type_values = next; }
    while (g->strings) { StringData *next = g->strings->next; free(g->strings); g->strings = next; }
    while (g->definition_keys) { DefinitionKey *next = g->definition_keys->next; free(g->definition_keys); g->definition_keys = next; }
    while (g->routines) {
        Routine *next = g->routines->next;
        while (g->routines->parameters) {
            Parameter *p = g->routines->parameters;
            g->routines->parameters = p->next;
            free(p);
        }
        while (g->routines->captures) {
            Capture *c = g->routines->captures;
            g->routines->captures = c->next;
            free(c);
        }
        while (g->routines->calls) {
            CallEdge *e = g->routines->calls;
            g->routines->calls = e->next;
            free(e);
        }
        while (g->routines->receivers) {
            ReceiverCapture *capture = g->routines->receivers;
            g->routines->receivers = capture->next; free(capture);
        }
        while (g->routines->module_captures) {
            ModuleCapture *c = g->routines->module_captures;
            g->routines->module_captures = c->next; free(c);
        }
        free(g->routines);
        g->routines = next;
    }
    *g = (Generator){0};
}

static AstNode *entry_module(Generator *g, AstNode *main, const char *name)
{
    if (!name) name = "Main";
    size_t length = strlen(name);
    const Symbol *symbol = scope_find_local(main->scope, name, length);
    for (ScopeImport *import = main->scope->imports; !symbol && import; import = import->next)
        if (!import->implicit && import->symbol->length == length &&
            !memcmp(import->symbol->name, name, length)) symbol = import->symbol;
    if (!symbol) {
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, main->span,
                        "entry module type '%s' is not visible in the main source file", name);
        g->failed = true;
        return NULL;
    }
    if (symbol->kind == SYMBOL_TYPE && symbol->declaration->as.declaration.parameters) {
        cgen_error(g, symbol->declaration, "entry module prototype requires a parameterless application alias");
        return NULL;
    }
    AstNode *type = symbol->kind == SYMBOL_TYPE ?
        semantic_component_shape(g->context, symbol->declaration->as.declaration.names) : NULL;
    if (!type || type->kind != AST_MODULE_TYPE) {
        diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, symbol->span,
                        "entry '%s' must name a module type", name);
        g->failed = true;
        return NULL;
    }
    return type;
}

bool cgen_program_observed(SemanticContext *context, FILE *output,
    const char *entry, bool checks, const CgenObserver *observer)
{
    AstNode *root = context->program;
    if (!root || context->diagnostics.errors || !context->names_started) return false;
    OutputStreams streams;
    if (!output_streams_open(&streams)) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, root->span,
                        "cannot create temporary C output stream");
        return false;
    }
    FILE *stage = streams.stage, *globals = streams.globals, *functions = streams.functions;
    Generator g = {.context = context, .observer = observer, .out = stage,
        .globals = globals, .functions = functions, .checks = checks};
    AstNode *units = root->as.program.declarations;
    AstNode *main_unit = root;
    if (units && units->kind == AST_UNIT) {
        AstNode *last = units;
        while (last->next) last = last->next;
        main_unit = last->as.single.value;
    }
    /* Startup creates one implicit variable of the selected module type. */
    AstNode *module = entry_module(&g, main_unit, entry);
    g.entry_module = module;
    fputs("int main(void) {\n", stage);
    CleanupScope program_scope = {.id = ++g.serial, .allocated = true};
    fprintf(stage, "EucMemoryScope euc_memory_%zu = {0};\n", program_scope.id);
    g.cleanup = &program_scope;
    cgen_select_definitions(&g, main_unit);
    for (size_t i = 0; i < g.definitions.count && !g.failed; i++)
        cgen_collect_module(&g, g.definitions.items[i]);
    if (!g.failed) {
        ModuleNamespace *start = cgen_module_namespace(&g, module);
        ModuleInstance *instance = calloc(1, sizeof(*instance));
        if (!instance) cgen_error(&g, module, "out of memory while preparing the entry instance");
        else {
            *instance = (ModuleInstance){.module = start, .id = ++g.serial, .next = g.instances};
            g.instances = g.entry_instance = instance;
            start->memory = true; /* Also owns values evaluated among startup declarations. */
            cgen_prepare_modules(&g);
            cgen_prepare_definition_plans(&g);
            if (!g.failed) cgen_validate_fixed_storage(&g);
            for (ModuleInstance *i = g.instances; i; i = i->next) i->declared_module = cgen_module_place(&g, i).module;
        }
    }
    if (module && !g.failed) {
        for (ModuleInstance *instance = g.instances; instance; instance = instance->next) {
            Symbol *symbol = instance->array_symbol ? instance->array_symbol : instance->symbol;
            if (symbol && symbol->scope &&
                (symbol->scope->kind == SCOPE_RECORD || symbol->scope->kind == SCOPE_VARIANT))
                cgen_module_place(&g, instance).module->record_component = true;
        }
        /* Exported scalar profiles also retain local declaration keys. */
        cgen_prepare_definition_keys(&g);
        cgen_prepare_scalar_binding_bounds(&g);
        cgen_prepare_bound_counters(&g);
        cgen_prepare_pointer_collections(&g);
        cgen_prepare_collection_definitions(&g);
        /* Stored module arrays need native frame and owner support before
         * capture analysis decides how their imported values survive. */
        cgen_prepare_native_array_modules(&g);
        cgen_prepare_collection_closures(&g);
        cgen_prepare_captures(&g);
        cgen_prepare_collection_closures(&g);
        cgen_prepare_routine_array_bindings(&g, NULL);
        for (Routine *r = g.routines; r; r = r->next)
            cgen_prepare_routine_array_bindings(&g, r);
        cgen_prepare_module_contracts(&g);
        /* Bound array views discovered later still need native visitors
         * before generated frame layouts are frozen. */
        cgen_prepare_native_array_modules(&g);
        for (Routine *r = g.routines; r; r = r->next) {
            if (!r->module_result) continue;
            cgen_module_result_storage(&g, cgen_module_place(&g, r->module_result).module);
            if (cgen_module_result_captures(&g, cgen_module_place(&g, r->module_result).module, 0)) cgen_module_place(&g, r->module_result).module->memory = true;
        }
        for (Routine *r = g.routines; r && !g.failed; r = r->next)
            if (r->array_result && cgen_array_module_namespace(&g, cgen_array_element_type(&g, &r->array_result->layout)))
                cgen_module_result_storage(&g, cgen_array_module_namespace(&g, cgen_array_element_type(&g, &r->array_result->layout)));
        /* Native record fields need the same stable input cells as results. */
        for (ModuleNamespace *m = g.modules; m; m = m->next)
            if (m->record_component) cgen_module_result_storage(&g, m);
        cgen_prepare_module_frames(&g);
        for (ModuleNamespace *m = g.modules; m && !g.failed; m = m->next)
            fprintf(globals, "typedef struct EucModule_%zu EucModule_%zu;\n", m->frame ? m->frame->id : m->id, m->id);
        for (ModuleNamespace *m = g.modules; m && !g.failed; m = m->next)
            cgen_module_layout(&g, m, m->declaration);
        for (ModuleNamespace *m = g.modules; m && !g.failed; m = m->next)
            if (m->frame == m) fprintf(stage, "(void)&euc_native_abi_%zu;\n", m->id);
        if (!g.failed) {
            ModuleNamespace *entry = cgen_module_namespace(&g, module);
            fprintf(stage, "(void)euc_self_%zu;\n", entry->id);
            cgen_captured_storage(&g);
        }
        FILE *routine_output = g.functions;
        g.functions = g.globals;
        for (Routine *r = g.routines; r && !g.failed; r = r->next) {
            cgen_signature(&g, r);
            fputs(";\n", g.functions);
        }
        for (ModuleNamespace *m = g.modules; m; m = m->next)
            if (m->invariant.routine)
                fprintf(g.functions, "static void euc_w_%zu(void *, const char *, size_t, size_t, const char *);\n", m->write_check);
        g.functions = routine_output;
        g.routines_ready = true;
        for (Routine *r = g.routines; r; r = r->next)
            fprintf(stage, "(void)euc_r_%zu;\n", r->id);
        for (ModuleNamespace *m = g.modules; m; m = m->next)
            if (m->invariant.routine) fprintf(stage, "(void)euc_w_%zu;\n", m->write_check);
        g.global_declarations = true;
        for (AstNode *unit = units; unit && !g.failed;) {
            AstNode *source = unit->kind == AST_UNIT ? unit->as.single.value : root;
            for (AstNode *n = source->as.program.declarations; n && !g.failed; n = n->next)
                if (n->kind == AST_TYPE_DECL && n->as.declaration.type != module && cgen_definition_selected(&g, n))
                    cgen_declaration(&g, n);
            unit = unit->kind == AST_UNIT ? unit->next : NULL;
        }
        ModuleNamespace *entry_namespace = cgen_module_namespace(&g, module);
        cgen_module_precondition(&g, entry_namespace->declaration->as.declaration.pre);
        cgen_module_application(&g, module, NULL, NULL);
        CleanupScope fields_scope = {.id = entry_namespace->id, .parent = &program_scope};
        g.cleanup = &fields_scope;
        for (AstNode *d = module->as.type_form.members; d && !g.failed; d = d->next)
            cgen_declaration(&g, d);
        g.cleanup = &program_scope;
        /* Initializer interfaces need the frozen environments of entry
         * components, which are prepared by their declarations. */
        for (RecordLayout *r = g.records; r && !g.failed; r = r->next) cgen_ensure_record_helpers(&g, r);
        g.global_declarations = false;
        ModuleNamespace *entry = cgen_module_namespace(&g, module);
        cgen_module_initialize(&g, entry, g.entry_instance, module->as.type_form.initial ? module->as.type_form.initial->span : module->span, 0);
        cgen_module_finalize(&g, entry, g.entry_instance, module->as.type_form.final ? module->as.type_form.final->span : module->span);
    }
    g.cleanup = NULL;
    if (!g.failed) cgen_emit_routines(&g);
    /* Keep optional native helpers referenced under strict C warning modes. */
    for (RecordLayout *record = g.records; record && !g.failed; record = record->next) {
        if (record->dynamic) continue;
        fprintf(stage, "(void)euc_record_ready_%zu;\n", record->id);
        if (record->defaults && !record->inline_defaults) fprintf(stage, "(void)euc_record_initialize_%zu;\n", record->id);
        if (!record->canonical) fprintf(stage, "(void)euc_record_equal_%zu;\n", record->id);
        for (RecordField *field = record->fields; field; field = field->next) {
            if (!field->component->is_constant || !field->array || field->runtime_constant) continue;
            AggregateStorage *value = cgen_aggregate_storage(&g, field->component->name->symbol);
            if (!value) continue;
            fprintf(stage, "(void)euc_a_%zu;\n", value->id);
            for (TypeValue *t = value->types; t; t = t->next) fprintf(stage, "(void)euc_t_%zu;\n", t->id);
        }
    }
    cgen_release_scope(&g, &program_scope, cgen_scope_end(main_unit->span));
    if (g.uses_fixed_types) fputs("euc_memory_release(&euc_fixed_types);\n", stage);
    if (g.uses_output) {
        fputs("euc_flush_output(", stage);
        cgen_location(&g, root->span);
        fputs(");\n", stage);
    }
    fputs("return 0;\n}\n", stage);
    if (ferror(stage) || ferror(globals) || ferror(functions)) cgen_error(&g, root, "cannot write temporary C output");
    if (!g.failed) {
        fputs("/* Generated by euclidc. */\n", output);
        if (context->enable_real) fputs("#define EUC_REAL 1\n", output);
        if (!g.checks) fputs("#define EUC_CHECKS 0\n", output);
        if (g.uses_pointer_converters) fputs("#define EUC_POINTER_CONVERTERS 1\n", output);
        fputs(g.uses_record_runtime ? "#include \"record_runtime.h\"\n" : "#include \"euclid_runtime.h\"\n", output);
        if (g.uses_external_bindings) fputs("#include \"external_bindings.h\"\n", output);
        if (g.uses_collection_runtime) fputs("#include \"collection_runtime.h\"\n", output);
        if (g.uses_file_data) fputs("#include \"io_values.h\"\n", output);
        if (g.sets) fputs("#include \"set_runtime.h\"\n", output);
        for (SetLayout *set = g.sets; set; set = set->next) {
            SetLayout *prior = g.sets;
            while (prior != set && prior->domain.words != set->domain.words) prior = prior->next;
            if (prior == set) {
                fprintf(output, "typedef struct { uint64_t words[%zu]; } %s;\n",
                    set->domain.words ? set->domain.words : 1, set->native_name);
                bool reader = false;
                for (SetLayout *other = g.sets; other; other = other->next)
                    if (other->domain.words == set->domain.words && other->reader) reader = true;
                if (reader)
                    fprintf(output, "static inline %s %s_read(EucRecordValue value, bool checked, const char *file, size_t line, size_t column) "
                        "{ %s result; euc_record_set_read_checked(value, &result, checked, file, line, column); return result; }\n",
                        set->native_name, set->native_name, set->native_name);
            }
        }
        cgen_copy_output(&g, globals, output, root);
        cgen_copy_output(&g, functions, output, root);
        cgen_copy_output(&g, stage, output, root);
        if (fflush(output)) cgen_error(&g, root, "cannot write C output");
    }
    output_streams_close(&streams);
    bool success = !g.failed && context->diagnostics.errors == 0;
    generator_destroy(&g);
    return success;
}

bool cgen_program(SemanticContext *context, FILE *output, const char *entry, bool checks)
{
    return cgen_program_observed(context, output, entry, checks, NULL);
}
