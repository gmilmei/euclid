#include "cgen_io.h"
#include "cgen_values.h"
#include "cgen_types.h"
#include "cgen_modules.h"
#include "cgen_expressions.h"
#include "cgen_routines.h"
#include "type_access.h"
#include <string.h>

bool cgen_io_module(ModuleNamespace *module)
{
    Symbol *symbol = semantic_module_body_identifier(module->type);
    return symbol && standard_file_type(symbol->standard);
}

static AggregateStorage *prepare_status(Generator *g, AstNode *target, Variable *fields[2])
{
    AggregateStorage *record = cgen_aggregate_value(g, target);
    if (!record) return NULL;
    fields[0] = cgen_record_storage_field(g, record, "kind", target);
    fields[1] = cgen_record_storage_field(g, record, "hostError", target);
    return fields[0] && fields[1] ? record : NULL;
}

static void store_status(Generator *g, AstNode *target, Variable *fields[2], size_t status)
{
    static const char *const members[] = {"code", "host_error"};
    for (size_t i = 0; i < 2 && !g->failed; i++) {
        size_t id = ++g->serial;
        fprintf(g->out, "int64_t euc_t_%zu = (int64_t)euc_io_status_%zu.%s;\n", id, status, members[i]);
        g->last_unsigned = false;
        cgen_value_copy(g, cgen_native_place(g, fields[i]), (ValueOperand){.temporary = id, .site = target});
    }
    if (!g->failed) cgen_check_written_value(g, cgen_native_place(g, fields[0]), target->span);
}

void cgen_io_flush_call(Generator *g, AstNode *call)
{
    AstNode *target = call->as.apply.arguments;
    Variable *fields[2];
    if (!prepare_status(g, target, fields)) return;
    size_t status = ++g->serial;
    fprintf(g->out, "EucIOStatus euc_io_status_%zu = euc_io_flush_stdout(", status);
    cgen_location(g, call->span); fputs(");\n", g->out);
    store_status(g, target, fields, status);
}

bool cgen_io_routine_body(Generator *g, Routine *routine)
{
    StandardKind operation = routine->symbol->standard;
    if (operation != STANDARD_FILE_FINALIZE && !standard_file_operation(operation)) return false;
    Symbol *symbol = (Symbol *)scope_find_local(routine->module->type->scope, "streamState", 11);
    Variable *state = symbol ? cgen_variable(g, symbol) : NULL;
    if (!state) { cgen_error(g, routine->symbol->declaration, "file module has no stream state"); return true; }
    if (operation == STANDARD_FILE_FINALIZE) {
        fputs("euc_file_finalize(", g->out); cgen_variable_address(g, state); fputs(");\n", g->out);
        return true;
    }
    Parameter *last = routine->parameters;
    while (last && last->next) last = last->next;
    if (!last) { cgen_error(g, routine->symbol->declaration, "file operation requires a status parameter"); return true; }
    size_t status = ++g->serial;
    fprintf(g->out, "EucIOStatus euc_io_status_%zu = ", status);
    if (operation >= STANDARD_FILE_OPEN_READ && operation <= STANDARD_FILE_OPEN_APPEND) {
        AggregateStorage *name = routine->parameters->array;
        Symbol *type = semantic_module_body_identifier(routine->module->type);
        fputs("euc_file_open(", g->out); cgen_variable_address(g, state);
        fprintf(g->out, ", euc_a_%zu, ", name->id); cgen_array_count(g, &name->layout);
        fprintf(g->out, ", %s, %s, euc_call_file, euc_call_line, euc_call_column);\n",
            operation == STANDARD_FILE_OPEN_READ ? "EUC_STREAM_READ" :
            operation == STANDARD_FILE_OPEN_WRITE ? "EUC_STREAM_WRITE" : "EUC_STREAM_APPEND",
            type->standard == STANDARD_BINARY_FILE_TYPE ? "true" : "false");
    } else if (operation == STANDARD_FILE_CLOSE || operation == STANDARD_FILE_FLUSH) {
        fputs(operation == STANDARD_FILE_CLOSE ? "euc_file_close(" : "euc_file_flush(", g->out);
        cgen_variable_address(g, state);
        fputs(", euc_call_file, euc_call_line, euc_call_column);\n", g->out);
    } else {
        /* The temporary result is published only after successful input. */
        fprintf(g->out, "{0};\nbool euc_io_answer_%zu = false;\neuc_io_status_%zu = ", status, status);
        const char *query = operation == STANDARD_FILE_IS_OPEN ? "is_open" :
            operation == STANDARD_FILE_EOF ? "eof" : "eoln";
        fprintf(g->out, "euc_file_%s(", query); cgen_variable_address(g, state);
        fprintf(g->out, ", &euc_io_answer_%zu, euc_call_file, euc_call_line, euc_call_column);\n", status);
        size_t result = ++g->serial;
        fprintf(g->out, "if (euc_io_status_%zu.code == EUC_IO_OK) {\nbool euc_t_%zu = euc_io_answer_%zu;\n", status, result, status);
        cgen_value_copy(g, cgen_native_place(g, routine->parameters->variable),
            (ValueOperand){.temporary = result, .site = routine->parameters->name});
        fputs("}\n", g->out);
    }
    Variable *fields[2];
    if (prepare_status(g, last->name, fields)) store_status(g, last->name, fields, status);
    return true;
}

typedef struct FileArgument {
    AstNode *site;
    Variable *target;
    AggregateStorage *array;
    AggregateStorage view;
    ScalarBounds bounds;
    size_t value;
    bool is_unsigned;
    TypeKind kind;
} FileArgument;

static void prepare_input(Generator *g, FileArgument *argument)
{
    Variable *target = argument->target = cgen_scalar_target(g, argument->site);
    if (!target) { cgen_error(g, argument->site, "file input requires a scalar variable"); return; }
    argument->kind = target->type.kind;
    argument->is_unsigned = target->is_unsigned;
    if (target->type.range) {
        argument->bounds.lower = cgen_storage_range_bound(g, target, argument->site, false);
        argument->bounds.lower_unsigned = g->last_unsigned;
        argument->bounds.upper = cgen_storage_range_bound(g, target, argument->site, true);
        argument->bounds.upper_unsigned = g->last_unsigned;
    }
}

/* Library input ranges are mandatory and return status instead of asserting. */
static void publish_input(Generator *g, FileArgument *argument, size_t stream,
    size_t status, const char *condition)
{
    fprintf(g->out, "if (%s) {\n", condition);
    if (argument->bounds.lower) {
        ScalarBounds bounds = argument->bounds;
        fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) < 0 || euc_compare_%s(euc_t_%zu, euc_t_%zu) > 0) {\n",
            cgen_comparison(argument->is_unsigned, bounds.lower_unsigned), argument->value, bounds.lower,
            cgen_comparison(argument->is_unsigned, bounds.upper_unsigned), argument->value, bounds.upper);
        fprintf(g->out, "euc_stream_begin(euc_stream_%zu);\neuc_stream_error(euc_stream_%zu, EUC_IO_RANGE, \"input is outside the destination subrange\", false, ", stream, stream);
        cgen_location(g, argument->site->span);
        fprintf(g->out, ");\neuc_io_status_%zu = euc_stream_%zu->status;\n} else {\n", status, stream);
    }
    size_t stored = argument->value;
    if (argument->kind == TYPE_INTEGER && argument->is_unsigned != argument->target->is_unsigned)
        stored = cgen_convert(g, stored, argument->is_unsigned, argument->target->is_unsigned, argument->site);
    g->last_unsigned = argument->target->is_unsigned;
    cgen_value_copy(g, cgen_native_place(g, argument->target),
        (ValueOperand){.temporary = stored, .site = argument->site});
    cgen_check_written_value(g, cgen_native_place(g, argument->target), argument->site->span);
    if (argument->bounds.lower) fputs("}\n", g->out);
    fputs("}\n", g->out);
}

static const char *scalar_codec(FileArgument *argument)
{
    return argument->kind == TYPE_REAL ? "real" : argument->kind == TYPE_BOOLEAN ? "boolean" : argument->kind == TYPE_CHAR ? "char" :
        argument->is_unsigned ? "unsigned" : "signed";
}

void cgen_io_data_call(Generator *g, AstNode *call)
{
    AstNode *callee = call->kind == AST_APPLY ? call->as.apply.callee : call;
    const FileDataOperation *operation = semantic_file_data_operation(callee->symbol->standard);
    StandardKind kind = operation->kind;
    bool standard = callee->symbol->standard == STANDARD_IO_READ_LINE ||
        callee->symbol->standard == STANDARD_IO_WRITE_FIELD || callee->symbol->standard == STANDARD_IO_WRITE_TEXT;
    ModuleInstance *receiver = standard ? NULL : cgen_module_receiver(g, callee->as.select.base);
    if (!standard && !receiver) { cgen_error(g, callee, "file data operation requires an instance"); return; }
    bool binary = false;
    Variable state = {0};
    if (receiver) {
        Symbol *type = semantic_module_body_identifier(receiver->module->type);
        binary = type && type->standard == STANDARD_BINARY_FILE_TYPE;
        Symbol *symbol = (Symbol *)scope_find_local(receiver->module->type->scope, "streamState", 11);
        Variable *original = symbol ? cgen_variable(g, symbol) : NULL;
        if (!original) { cgen_error(g, callee, "file module has no stream state"); return; }
        state = *original; state.receiver = receiver;
    }
    FileArgument arguments[4] = {0};
    Variable *status_fields[2];
    AstNode *arg = call->kind == AST_APPLY ? call->as.apply.arguments : NULL;
    g->uses_file_data = g->uses_record_runtime = true;
    for (size_t i = 0; i < operation->arguments && arg && !g->failed; i++, arg = arg->next) {
        FileArgument *a = &arguments[i]; a->site = arg;
        if (i == operation->arguments - 1) {
            a->array = prepare_status(g, arg, status_fields);
            if (!a->array) return;
            continue;
        }
        ExpressionType supplied = semantic_expression_type(g->context, arg);
        a->kind = supplied.kind;
        if (supplied.kind == TYPE_ARRAY) {
            ConstantValue literal = constant_evaluate(arg, &g->context->diagnostics);
            a->array = literal.kind == CONSTANT_STRING ? cgen_literal_string_array(g, arg, literal) :
                cgen_aggregate_value(g, arg);
            if (!a->array) return;
            a->view = cgen_aggregate_runtime_view(g, a->array, arg);
        } else if (operation->writable_arguments & (1u << i)) prepare_input(g, a);
        else { a->value = cgen_expression(g, arg); a->is_unsigned = g->last_unsigned; }
    }
    for (size_t i = 0; i < operation->arguments && !g->failed; i++) {
        if (!(operation->writable_arguments & (1u << i))) continue;
        FileArgument *a = &arguments[i];
        ReferencePlace actual = {.native = a->array ? cgen_aggregate_place(g, a->array) : cgen_native_place(g, a->target)};
        for (size_t j = 0; j < i && !g->failed; j++) {
            if (!(operation->writable_arguments & (1u << j))) continue;
            FileArgument *b = &arguments[j];
            ReferencePlace other = {.native = b->array ? cgen_aggregate_place(g, b->array) : cgen_native_place(g, b->target)};
            cgen_check_reference_overlap(g, actual, other, a->site, b->site->span,
                REPORT_NONE,
                "reference arguments alias a writable parameter", "previous overlapping argument is here");
        }
    }
    if (g->failed) return;
    size_t stream = ++g->serial, status = ++g->serial;
    if (standard) {
        fprintf(g->out, "EucStream euc_standard_%zu = euc_stream_standard_%s();\nEucStream *euc_stream_%zu = &euc_standard_%zu;\n",
            stream, kind == STANDARD_FILE_READ_LINE ? "input" : "output", stream, stream);
    } else {
        fprintf(g->out, "EucFileResource euc_closed_%zu = {0};\nEucStream *euc_stream_%zu = &euc_file_resource(", stream, stream);
        cgen_variable_address(g, &state);
        fprintf(g->out, ", &euc_closed_%zu, ", stream); cgen_location(g, call->span); fputs(")->stream;\n", g->out);
    }
    bool input = kind == STANDARD_FILE_READ || kind == STANDARD_FILE_READ_BYTE;
    bool buffer_input = kind == STANDARD_FILE_READ_LINE || kind == STANDARD_FILE_READ_BYTES;
    size_t actual = 0;
    if (input) {
        FileArgument *a = &arguments[0]; a->value = ++g->serial;
        if (kind == STANDARD_FILE_READ_BYTE) fprintf(g->out, "unsigned char euc_byte_%zu = 0;\n", a->value);
        else fprintf(g->out, "%s euc_t_%zu = 0;\n", cgen_native_ctype(g, a->target->type, a->is_unsigned), a->value);
    }
    if (buffer_input) {
        actual = ++g->serial;
        fprintf(g->out, "size_t euc_actual_%zu = 0;\n", actual);
    }
    fprintf(g->out, "EucIOStatus euc_io_status_%zu = ", status);
    FileArgument *value = &arguments[0];
    if (input) {
        fprintf(g->out, "euc_io_read_%s%s(euc_stream_%zu, &euc_%s_%zu, ",
            binary ? "binary_" : "", kind == STANDARD_FILE_READ_BYTE ? "byte" : scalar_codec(value), stream,
            kind == STANDARD_FILE_READ_BYTE ? "byte" : "t", value->value);
    } else if (kind == STANDARD_FILE_READ_LN || kind == STANDARD_FILE_WRITE_LN) {
        fprintf(g->out, "euc_io_%s(euc_stream_%zu, ", kind == STANDARD_FILE_READ_LN ? "skip_line" : "newline", stream);
    } else if (kind == STANDARD_FILE_READ_LINE || kind == STANDARD_FILE_READ_BYTES ||
               kind == STANDARD_FILE_WRITE_BYTES || kind == STANDARD_FILE_WRITE_TEXT) {
        fprintf(g->out, "euc_io_%s(euc_stream_%zu, ", kind == STANDARD_FILE_READ_LINE ? "read_line" :
            kind == STANDARD_FILE_READ_BYTES ? "read_array_bytes" :
            kind == STANDARD_FILE_WRITE_TEXT ? "write_text_prefix" : "write_array_bytes", stream);
        cgen_record_value_expression(g, &value->view);
        if (kind != STANDARD_FILE_READ_LINE)
            fprintf(g->out, ", (uint64_t)euc_t_%zu, %s", arguments[1].value, arguments[1].is_unsigned ? "true" : "false");
        if (buffer_input) fprintf(g->out, ", &euc_actual_%zu", actual);
        fputs(", ", g->out); cgen_reference_checking(g, call); fputs(", ", g->out);
    } else {
        bool field = kind == STANDARD_FILE_WRITE_FIELD;
        if (value->array) {
            fprintf(g->out, "euc_io_write_text(euc_stream_%zu, ", stream);
            cgen_record_value_expression(g, &value->view); fputs(", ", g->out);
        } else {
            fprintf(g->out, "euc_io_write_%s%s%s(euc_stream_%zu, euc_t_%zu, ",
                binary ? "binary_" : "", kind == STANDARD_FILE_WRITE_BYTE ? "byte" : scalar_codec(value),
                field ? "_field" : "", stream, value->value);
        }
        if (field || value->array) {
            if (field) fprintf(g->out, "(uint64_t)euc_t_%zu, %s, ", arguments[1].value, arguments[1].is_unsigned ? "true" : "false");
            else fputs("UINT64_C(0), false, ", g->out);
        }
        if (value->array) { cgen_reference_checking(g, call); fputs(", ", g->out); }
    }
    cgen_location(g, call->span); fputs(");\n", g->out);
    if (input) {
        if (kind == STANDARD_FILE_READ_BYTE)
            fprintf(g->out, "%s euc_t_%zu = euc_byte_%zu;\n",
                cgen_native_ctype(g, value->target->type, value->is_unsigned), value->value, value->value);
        char condition[96]; snprintf(condition, sizeof condition, "euc_io_status_%zu.code == EUC_IO_OK", status);
        publish_input(g, value, stream, status, condition);
    }
    if (buffer_input) {
        FileArgument *length = &arguments[kind == STANDARD_FILE_READ_LINE ? 1 : 2];
        length->value = ++g->serial; length->is_unsigned = true;
        fprintf(g->out, "uint64_t euc_t_%zu = (uint64_t)euc_actual_%zu;\n", length->value, actual);
        publish_input(g, length, stream, status, "true");
        fprintf(g->out, "if (euc_actual_%zu) {\n", actual);
        cgen_check_written_value(g, cgen_aggregate_place(g, value->array), value->site->span);
        fputs("}\n", g->out);
    }
    store_status(g, arguments[operation->arguments - 1].site, status_fields, status);
}
