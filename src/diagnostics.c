#include "diagnostics.h"
#include <stdarg.h>

void diagnostics_init(Diagnostics *diagnostics, FILE *stream)
{
    *diagnostics = (Diagnostics){stream, 0, 0};
}

static void emit(Diagnostics *diagnostics, DiagnosticLevel level,
                  SourceSpan span, const char *section, const char *format, va_list args)
{
    if (level == DIAGNOSTIC_ERROR) diagnostics->errors++;
    if (level == DIAGNOSTIC_WARNING) diagnostics->warnings++;
    if (!diagnostics->stream) return;

    static const char *const labels[] = {"error", "warning", "note"};
    fprintf(diagnostics->stream, "%s:%zu:%zu: %s: ",
            span.file_name ? span.file_name : "<input>",
            span.start.line, span.start.column, labels[level]);
    vfprintf(diagnostics->stream, format, args);
    if (section) fprintf(diagnostics->stream, " [Report %s]", section);
    fputc('\n', diagnostics->stream);
}

void diagnostic_emit(Diagnostics *diagnostics, DiagnosticLevel level,
                     SourceSpan span, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    emit(diagnostics, level, span, NULL, format, args);
    va_end(args);
}

void diagnostic_emit_report(Diagnostics *diagnostics, DiagnosticLevel level,
                            SourceSpan span, DiagnosticReportSection section,
                            const char *format, ...)
{
    static const char *const sections[] = {
        [REPORT_NONE] = NULL,
        [REPORT_DECLARING_IDENTIFIERS] = "7.3.1",
        [REPORT_EXPLICIT_IMPORTING] = "7.3.3",
        [REPORT_IMPLICIT_IMPORTING] = "7.3.2",
        [REPORT_MODULE_IMPORTING] = "6.2.3.2",
        [REPORT_FUNCTION_DECLARATIONS] = "11",
        [REPORT_ENUMERATED_TYPES] = "6.1.1",
        [REPORT_PROTOTYPES] = "6.3",
        [REPORT_BINDING] = "7.4",
        [REPORT_ASSIGNMENT_STATEMENTS] = "9.1.1",
        [REPORT_ESCAPE_STATEMENTS] = "9.1.3",
        [REPORT_MODULE_EXPORTING] = "6.2.3.1",
        [REPORT_IF_STATEMENTS] = "9.2.2.1",
        [REPORT_ASSERT_STATEMENTS] = "9.1.4",
        [REPORT_CASE_STATEMENTS] = "9.2.2.2",
        [REPORT_FOR_STATEMENTS] = "9.2.3.2",
        [REPORT_RECORD_TYPES] = "6.2.2",
        [REPORT_ARRAY_TYPES] = "6.2.1",
        [REPORT_SUBRANGE_TYPES] = "6.1.3",
        [REPORT_SET_TYPES] = "6.2.5",
        [REPORT_EXPRESSIONS] = "8",
        [REPORT_PROCEDURE_STATEMENTS] = "9.1.2",
        [REPORT_FUNCTION_DESIGNATORS] = "8.2",
        [REPORT_MULTIPLYING_OPERATORS] = "8.1.1",
        [REPORT_ADDING_OPERATORS] = "8.1.2",
        [REPORT_RELATIONAL_OPERATORS] = "8.1.3",
        [REPORT_LOGICAL_OPERATORS] = "8.1.4",
        [REPORT_TYPES] = "6",
        [REPORT_MODULE_TYPES] = "6.2.3",
        [REPORT_SCOPE_RULES] = "7.3",
        [REPORT_ROUTINE_DECLARATIONS] = "10",
        [REPORT_POINTER_COLLECTION_TYPES] = "6.2.6",
        [REPORT_INDEXED_VARIABLES] = "7.2.1",
        [REPORT_FIELD_DESIGNATORS] = "7.2.2",
        [REPORT_REFERENCED_VARIABLES] = "7.2.3",
        [REPORT_LITERAL_SYNTAX] = "4",
        [REPORT_STANDARD_SIMPLE_TYPES] = "6.1.2",
        [REPORT_CONSTANTS_VARIABLES] = "7",
        [REPORT_TYPE_COMPATIBILITY] = "6.4",
        [REPORT_EXPLICIT_CONVERSIONS] = "6.5",
        [REPORT_MACHINE_DEPENDENCY] = "6.2.3.3",
        [REPORT_MACHINE_RECORD_TYPES] = "6.2.4",
        [REPORT_VOCABULARY] = "3.1",
        [REPORT_MODULE_ABSTRACTIONS] = "6.2.3.5"
    };
    va_list args;
    va_start(args, format);
    emit(diagnostics, level, span, sections[section], format, args);
    va_end(args);
}
