#ifndef EUCLID_DIAGNOSTICS_H
#define EUCLID_DIAGNOSTICS_H

#include "source.h"
#include <stdio.h>

typedef enum DiagnosticLevel {
    DIAGNOSTIC_ERROR, DIAGNOSTIC_WARNING, DIAGNOSTIC_NOTE
} DiagnosticLevel;

/* Verified sections of the historical report, identical in PDF and Markdown. */
typedef enum DiagnosticReportSection {
    REPORT_NONE, /* Shared diagnostic paths without a report reference. */
    REPORT_DECLARING_IDENTIFIERS,
    REPORT_EXPLICIT_IMPORTING,
    REPORT_IMPLICIT_IMPORTING,
    REPORT_MODULE_IMPORTING,
    REPORT_FUNCTION_DECLARATIONS,
    REPORT_ENUMERATED_TYPES,
    REPORT_PROTOTYPES,
    REPORT_BINDING,
    REPORT_ASSIGNMENT_STATEMENTS,
    REPORT_ESCAPE_STATEMENTS,
    REPORT_MODULE_EXPORTING,
    REPORT_IF_STATEMENTS,
    REPORT_ASSERT_STATEMENTS,
    REPORT_CASE_STATEMENTS,
    REPORT_FOR_STATEMENTS,
    REPORT_RECORD_TYPES,
    REPORT_ARRAY_TYPES,
    REPORT_SUBRANGE_TYPES,
    REPORT_SET_TYPES,
    REPORT_EXPRESSIONS,
    REPORT_PROCEDURE_STATEMENTS,
    REPORT_FUNCTION_DESIGNATORS,
    REPORT_MULTIPLYING_OPERATORS,
    REPORT_ADDING_OPERATORS,
    REPORT_RELATIONAL_OPERATORS,
    REPORT_LOGICAL_OPERATORS,
    REPORT_TYPES,
    REPORT_MODULE_TYPES,
    REPORT_SCOPE_RULES,
    REPORT_ROUTINE_DECLARATIONS,
    REPORT_POINTER_COLLECTION_TYPES,
    REPORT_INDEXED_VARIABLES,
    REPORT_FIELD_DESIGNATORS,
    REPORT_REFERENCED_VARIABLES,
    REPORT_LITERAL_SYNTAX,
    REPORT_STANDARD_SIMPLE_TYPES,
    REPORT_CONSTANTS_VARIABLES,
    REPORT_TYPE_COMPATIBILITY,
    REPORT_EXPLICIT_CONVERSIONS,
    REPORT_MACHINE_DEPENDENCY,
    REPORT_MACHINE_RECORD_TYPES,
    REPORT_VOCABULARY,
    REPORT_MODULE_ABSTRACTIONS
} DiagnosticReportSection;

typedef struct Diagnostics {
    FILE *stream;
    size_t errors;
    size_t warnings;
} Diagnostics;

void diagnostics_init(Diagnostics *diagnostics, FILE *stream);
void diagnostic_emit(Diagnostics *diagnostics, DiagnosticLevel level,
                     SourceSpan span, const char *format, ...);
void diagnostic_emit_report(Diagnostics *diagnostics, DiagnosticLevel level,
                            SourceSpan span, DiagnosticReportSection section,
                            const char *format, ...);

#endif
