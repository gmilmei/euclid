#include "legality_program.h"
#include "legality.h"
#include "worklist.h"
#include <stdint.h>
#include <stdlib.h>

/* The hash table is an internal identity map. Its keys never reach JSON. */
typedef enum RecordKind { UNIT, LEXICAL_SCOPE, SYMBOL, SYNTAX } RecordKind;
typedef struct LegalityProgramRecord {
    const void *key;
    RecordKind kind;
    const char *path, *bytes;
    size_t length;
} Record;
typedef LegalityProgram Provenance;

void legality_program_init(LegalityProgram *p, Diagnostics *diagnostics)
{
    *p = (LegalityProgram){.diagnostics = diagnostics};
}

void legality_program_destroy(LegalityProgram *p)
{
    free(p->records); free(p->slots);
    *p = (LegalityProgram){0};
}

static bool fail(Provenance *p, SourceSpan site, const char *message)
{
    if (!site.file_name || site.file_name[0] == '<') site = p->site;
    if (!p->failed && p->diagnostics)
        diagnostic_emit(p->diagnostics, DIAGNOSTIC_ERROR, site, "%s", message);
    p->failed = true;
    return false;
}

static size_t hash(const void *key)
{
    uintptr_t value = (uintptr_t)key;
    value ^= value >> 4;
    value *= (uintptr_t)UINT64_C(0x9e3779b97f4a7c15);
    return (size_t)(value ^ (value >> 16));
}

static size_t find(const Provenance *p, const void *key)
{
    if (!key || !p->slot_count) return SIZE_MAX;
    size_t slot = hash(key) & (p->slot_count - 1);
    while (p->slots[slot]) {
        size_t index = p->slots[slot] - 1;
        if (p->records[index].key == key) return index;
        slot = (slot + 1) & (p->slot_count - 1);
    }
    return SIZE_MAX;
}

static LegalityId lookup(const Provenance *p, const void *key, RecordKind kind)
{
    if (!p->collected || p->failed) return LEGALITY_NONE;
    size_t index = find(p, key);
    return index != SIZE_MAX && p->records[index].kind == kind ? index : LEGALITY_NONE;
}

LegalityId legality_program_unit(const LegalityProgram *p, const AstNode *unit)
{
    return lookup(p, unit, UNIT);
}

LegalityId legality_program_scope(const LegalityProgram *p, const Scope *scope)
{
    return lookup(p, scope, LEXICAL_SCOPE);
}

LegalityId legality_program_symbol(const LegalityProgram *p, const Symbol *symbol)
{
    return lookup(p, symbol, SYMBOL);
}

LegalityId legality_program_syntax(const LegalityProgram *p, const AstNode *syntax)
{
    return lookup(p, syntax, SYNTAX);
}

static bool add(Provenance *p, Record record, SourceSpan site)
{
    if (!record.key || find(p, record.key) != SIZE_MAX)
        return fail(p, site, "duplicate or missing legality provenance identity");
    if (p->count >= p->slot_count / 2) {
        size_t next = p->slot_count ? p->slot_count * 2 : 64;
        if (next < p->slot_count || next > SIZE_MAX / sizeof(*p->slots))
            return fail(p, site, "legality provenance table is too large");
        size_t *slots = calloc(next, sizeof(*slots));
        if (!slots) return fail(p, site, "out of memory while collecting legality provenance");
        for (size_t i = 0; i < p->count; i++) {
            size_t slot = hash(p->records[i].key) & (next - 1);
            while (slots[slot]) slot = (slot + 1) & (next - 1);
            slots[slot] = i + 1;
        }
        free(p->slots);
        p->slots = slots;
        p->slot_count = next;
    }
    Record *records = worklist_reserve(p->records, &p->capacity,
        p->count, 1, sizeof(*records));
    if (!records) return fail(p, site, "out of memory while collecting legality provenance");
    p->records = records;
    size_t slot = hash(record.key) & (p->slot_count - 1);
    while (p->slots[slot]) slot = (slot + 1) & (p->slot_count - 1);
    p->slots[slot] = p->count + 1;
    p->records[p->count++] = record;
    return true;
}

static bool collect_source(const char *path, const char *bytes, size_t length,
    const AstNode *unit, void *user)
{
    Provenance *p = user;
    SourceSpan site = unit ? unit->span : (SourceSpan){.file_name = path,
        .start = {0, 1, 1}, .end = {0, 1, 1}};
    if (!bytes || !unit || unit->kind != AST_UNIT || !unit->as.single.value)
        return fail(p, site, "legality provenance requires successfully loaded sources");
    return add(p, (Record){unit, UNIT, path, bytes, length}, site);
}

static bool reference(Provenance *p, const void *key, RecordKind kind, SourceSpan site)
{
    if (!key) return true;
    size_t index = find(p, key);
    return (index != SIZE_MAX && p->records[index].kind == kind) ||
        fail(p, site, "unresolved identity in legality provenance");
}

static bool validate(Provenance *p)
{
    for (size_t i = 0; i < p->count; i++) {
        Record record = p->records[i];
        if (record.kind == UNIT) {
            const AstNode *unit = record.key;
            if (!reference(p, unit->scope, LEXICAL_SCOPE, unit->span)) return false;
            const AstNode *root = unit->as.single.value;
            for (const AstNode *edge = root->as.program.includes; edge; edge = edge->next) {
                if (!edge->as.include.unit ||
                    !reference(p, edge->as.include.unit, UNIT, edge->span))
                    return fail(p, edge->span, "unresolved include in legality provenance");
                for (const AstNode *name = edge->as.include.names; name; name = name->next)
                    if (!name->symbol || !reference(p, name->symbol, SYMBOL, name->span))
                        return fail(p, name->span, "unresolved include selection in legality provenance");
            }
        } else if (record.kind == LEXICAL_SCOPE) {
            const Scope *scope = record.key;
            if ((unsigned)scope->kind > SCOPE_UNIT)
                return fail(p, scope->span, "unknown scope kind in legality provenance");
            if (!reference(p, scope->parent, LEXICAL_SCOPE, scope->span)) return false;
            for (const ScopeImport *entry = scope->imports; entry; entry = entry->next)
                if (!entry->symbol || !reference(p, entry->symbol, SYMBOL, entry->span))
                    return fail(p, entry->span, "unresolved import in legality provenance");
        } else if (record.kind == SYMBOL) {
            const Symbol *symbol = record.key;
            if ((unsigned)symbol->kind > SYMBOL_CONVERTER || !symbol->name)
                return fail(p, symbol->span, "invalid symbol in legality provenance");
            if (!reference(p, symbol->scope, LEXICAL_SCOPE, symbol->span) ||
                !reference(p, symbol->projection_origin, SYMBOL, symbol->span) ||
                !reference(p, symbol->constant_origin, SYMBOL, symbol->span) ||
                !reference(p, symbol->type_formal, SYMBOL, symbol->span)) return false;
        } else {
            const AstNode *syntax = record.key;
            if ((unsigned)syntax->kind > AST_UNIT)
                return fail(p, syntax->span, "unknown syntax kind in legality provenance");
            if (!reference(p, syntax->scope, LEXICAL_SCOPE, syntax->span) ||
                !reference(p, syntax->symbol, SYMBOL, syntax->span)) return false;
        }
    }
    return true;
}

/* Original bytes are hex, including paths: arbitrary filesystem bytes or
 * bytes in comments must not become invalid UTF-8 or change meaning in JSON.
 * This representation is lossless and independent of the process locale. */
static void bytes(FILE *stream, const char *data, size_t length)
{
    legality_json_bytes(stream, data, length);
}

static void identity(const Provenance *p, FILE *stream, const void *key)
{
    size_t index = find(p, key);
    if (index == SIZE_MAX) fputs("null", stream);
    else fprintf(stream, "\"%c%zu\"", "uqyn"[p->records[index].kind], index);
}

static void span(FILE *stream, SourceSpan source)
{
    fputs("{\"file_bytes\":", stream);
    if (source.file_name) bytes(stream, source.file_name, strlen(source.file_name));
    else fputs("null", stream);
    fprintf(stream, ",\"start\":{\"byte_offset\":%zu,\"line\":%zu,\"column\":%zu},"
        "\"end\":{\"byte_offset\":%zu,\"line\":%zu,\"column\":%zu}}",
        source.start.byte_offset, source.start.line, source.start.column,
        source.end.byte_offset, source.end.line, source.end.column);
}

static void scopes(const Provenance *p, FILE *stream)
{
    static const char *const kinds[] = {"global", "module", "routine", "block",
        "record", "variant", "prototype", "unit"};
    fputs("\"lexical_scopes\":[", stream);
    bool comma = false;
    for (size_t i = 0; i < p->count; i++) {
        if (p->records[i].kind != LEXICAL_SCOPE) continue;
        const Scope *scope = p->records[i].key;
        if (comma) fputc(',', stream);
        comma = true;
        fputs("{\"id\":", stream); identity(p, stream, scope);
        fputs(",\"parent\":", stream); identity(p, stream, scope->parent);
        fputs(",\"kind\":", stream);
        legality_json_string(stream, kinds[scope->kind], strlen(kinds[scope->kind]));
        fprintf(stream, ",\"checking\":%s,\"source\":",
            semantic_checking_enabled((Scope *)scope) ? "true" : "false");
        span(stream, scope->span); fputc('}', stream);
    }
    fputc(']', stream);
}

static void symbols(const Provenance *p, FILE *stream)
{
    static const char *const kinds[] = {"type", "constant", "variable", "procedure",
        "function", "field", "module", "enum_value", "parameter", "result", "converter"};
    fputs("\"symbols\":[", stream);
    bool comma = false;
    for (size_t i = 0; i < p->count; i++) {
        if (p->records[i].kind != SYMBOL) continue;
        const Symbol *symbol = p->records[i].key;
        if (comma) fputc(',', stream);
        comma = true;
        fputs("{\"id\":", stream); identity(p, stream, symbol);
        fputs(",\"name\":", stream); legality_json_string(stream, symbol->name, symbol->length);
        fputs(",\"kind\":", stream);
        legality_json_string(stream, kinds[symbol->kind], strlen(kinds[symbol->kind]));
        fputs(",\"scope\":", stream); identity(p, stream, symbol->scope);
        fputs(",\"projection_origin\":", stream); identity(p, stream, symbol->projection_origin);
        fputs(",\"constant_origin\":", stream); identity(p, stream, symbol->constant_origin);
        fputs(",\"type_formal\":", stream); identity(p, stream, symbol->type_formal);
        fputs(",\"source\":", stream); span(stream, symbol->span); fputc('}', stream);
    }
    fputc(']', stream);
}

static void units(const Provenance *p, FILE *stream)
{
    fputs("\"source_units\":[", stream);
    bool comma = false;
    for (size_t i = 0; i < p->count; i++) {
        Record record = p->records[i];
        if (record.kind != UNIT) continue;
        const AstNode *unit = record.key;
        if (comma) fputc(',', stream);
        comma = true;
        fputs("{\"id\":", stream); identity(p, stream, unit);
        fputs(",\"scope\":", stream); identity(p, stream, unit->scope);
        fputs(",\"path_bytes\":", stream); bytes(stream, record.path, strlen(record.path));
        fprintf(stream, ",\"byte_length\":%zu,\"content_bytes\":", record.length);
        bytes(stream, record.bytes, record.length); fputc('}', stream);
    }
    fputc(']', stream);
}

static void edges(const Provenance *p, FILE *stream)
{
    fputs("\"includes\":[", stream);
    bool comma = false;
    for (size_t i = 0; i < p->count; i++) {
        if (p->records[i].kind != UNIT) continue;
        const AstNode *unit = p->records[i].key;
        const AstNode *root = unit->as.single.value;
        for (const AstNode *edge = root->as.program.includes; edge; edge = edge->next) {
            if (comma) fputc(',', stream);
            comma = true;
            fputs("{\"from\":", stream); identity(p, stream, unit);
            fputs(",\"to\":", stream); identity(p, stream, edge->as.include.unit);
            fputs(",\"source\":", stream); span(stream, edge->span);
            fputs(",\"selections\":[", stream);
            for (const AstNode *name = edge->as.include.names; name; name = name->next) {
                if (name != edge->as.include.names) fputc(',', stream);
                fputs("{\"symbol\":", stream); identity(p, stream, name->symbol);
                fputs(",\"source\":", stream); span(stream, name->span); fputc('}', stream);
            }
            fputs("]}", stream);
        }
    }
    fputs("],\n\"imports\":[", stream);
    comma = false;
    for (size_t i = 0; i < p->count; i++) {
        if (p->records[i].kind != LEXICAL_SCOPE) continue;
        const Scope *scope = p->records[i].key;
        for (const ScopeImport *entry = scope->imports; entry; entry = entry->next) {
            if (comma) fputc(',', stream);
            comma = true;
            fputs("{\"scope\":", stream); identity(p, stream, scope);
            fputs(",\"symbol\":", stream); identity(p, stream, entry->symbol);
            fprintf(stream, ",\"implicit\":%s,\"pervasive\":%s,\"readonly\":%s,"
                "\"variable\":%s,\"constant\":%s,\"source\":",
                entry->implicit ? "true" : "false",
                entry->flags & AST_FLAG_PERVASIVE ? "true" : "false",
                entry->flags & AST_FLAG_READONLY ? "true" : "false",
                entry->flags & AST_FLAG_VAR ? "true" : "false",
                entry->flags & AST_FLAG_CONST ? "true" : "false");
            span(stream, entry->span); fputc('}', stream);
        }
    }
    fputc(']', stream);
}

static void syntax_sites(const Provenance *p, FILE *stream)
{
    fputs("\"syntax_sites\":[", stream);
    bool comma = false;
    for (size_t i = 0; i < p->count; i++) {
        if (p->records[i].kind != SYNTAX) continue;
        const AstNode *syntax = p->records[i].key;
        if (comma) fputc(',', stream);
        comma = true;
        fputs("{\"id\":", stream); identity(p, stream, syntax);
        fputs(",\"kind\":", stream);
        const char *kind = ast_kind_name(syntax->kind);
        legality_json_string(stream, kind, strlen(kind));
        fputs(",\"scope\":", stream); identity(p, stream, syntax->scope);
        fputs(",\"symbol\":", stream); identity(p, stream, syntax->symbol);
        fputs(",\"source\":", stream); span(stream, syntax->span);
        fputc('}', stream);
    }
    fputc(']', stream);
}

bool legality_program_collect(LegalityProgram *p,
    const ProgramContext *program, const SemanticContext *semantic)
{
    if (p->failed) return false;
    bool ok = program && program->program && semantic && semantic->names_started &&
        semantic->program == program->program && !semantic->diagnostics.errors &&
        !program->diagnostics.errors && !p->count && !p->collected;
    SourceSpan site = program && program->program ? program->program->span : (SourceSpan){0};
    p->site = site;
    if (!ok) fail(p, site, "legality provenance requires a fresh map and a loaded and resolved program");
    if (ok) ok = program_visit_sources(program, collect_source, p);
    for (const Scope *scope = ok ? semantic->scopes : NULL; scope && ok; scope = scope->next_allocated) {
        ok = add(p, (Record){.key = scope, .kind = LEXICAL_SCOPE}, scope->span);
        for (const Symbol *symbol = scope->symbols; symbol && ok; symbol = symbol->next)
            ok = add(p, (Record){.key = symbol, .kind = SYMBOL}, symbol->span);
    }
    const AstNode *lists[] = {program ? program->ast.nodes : NULL,
        semantic ? semantic->ast.nodes : NULL};
    for (size_t i = 0; i < 2 && ok; i++)
        for (const AstNode *syntax = lists[i]; syntax && ok; syntax = syntax->next_allocated) {
            /* Unit wrappers already have unit identities. A token-based
             * semantic context may share its syntax ownership list. */
            if (find(p, syntax) != SIZE_MAX) continue;
            ok = add(p, (Record){.key = syntax, .kind = SYNTAX}, syntax->span);
        }
    if (ok) ok = validate(p);
    p->collected = ok;
    return ok;
}

bool legality_program_write_members(const LegalityProgram *p, FILE *stream)
{
    if (p->failed || !p->collected || !stream) return false;
    units(p, stream); fputs(",\n", stream);
    scopes(p, stream); fputs(",\n", stream);
    symbols(p, stream); fputs(",\n", stream);
    edges(p, stream); fputs(",\n", stream);
    syntax_sites(p, stream);
    return !ferror(stream);
}
