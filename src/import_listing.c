#include "import_listing.h"
#include "worklist.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct ImportSite {
    AstNode *node;
    Scope *scope;
    size_t start, end;
    bool synthetic, leading;
    Symbol **names;
    size_t count;
    AstNode *formal, *parameters;
    Symbol *prototype;
} ImportSite;

typedef struct Listing {
    ImportSite *sites;
    size_t count, capacity;
} Listing;

static bool add_site(Listing *listing, AstNode *node, bool synthetic)
{
    ImportSite *grown = worklist_reserve(listing->sites, &listing->capacity,
        listing->count, 1, sizeof(*grown));
    if (!grown) return false;
    listing->sites = grown;
    listing->sites[listing->count++] = (ImportSite){.node = node, .scope = node->scope,
        .synthetic = synthetic, .start = node->span.start.byte_offset};
    return true;
}

/* The loader owns exactly the written nodes. Semantic projections have the
 * same source spans, but belong to a different allocation list. */
static bool collect_sites(Listing *listing, const ProgramContext *program)
{
    for (AstNode *node = program->ast.nodes; node; node = node->next_allocated) {
        if (node->flags & AST_FLAG_ANNOTATION) continue;
        if (node->kind == AST_IMPORT) {
            if (!add_site(listing, node, false)) return false;
        } else if ((node->kind == AST_MODULE_TYPE && !node->as.type_form.imports) ||
                   (node->kind == AST_ROUTINE_BODY && !node->as.routine.imports))
            if (!add_site(listing, node, true)) return false;
        if (node->kind != AST_APPLY) continue;
        Symbol *type = node->as.apply.callee->symbol;
        AstNode *declaration = type && type->kind == SYMBOL_TYPE ? type->declaration : NULL;
        AstNode *formals = declaration ? declaration->as.declaration.parameters : NULL;
        AstNode *actual = node->as.apply.arguments;
        for (AstNode *group = formals ? formals->as.list.items : NULL; group; group = group->next)
            for (AstNode *name = group->as.declaration.names; name && actual;
                 name = name->next, actual = actual->next) {
                if (actual->kind != AST_ACTUAL || strcmp(actual->as.text.data, "parameter")) continue;
                AstNode *owner = NULL;
                for (AstNode *parameter = program->ast.nodes; parameter; parameter = parameter->next_allocated) {
                    AstNode *syntax = parameter->kind == AST_PARAMETER ? parameter->as.declaration.type : NULL;
                    if (syntax && source_same_file(syntax->span, node->span) &&
                        syntax->span.start.byte_offset <= node->span.start.byte_offset &&
                        syntax->span.end.byte_offset >= node->span.end.byte_offset) {
                        owner = parameter; break;
                    }
                }
                if (!owner) continue;
                if (!add_site(listing, actual, false)) return false;
                ImportSite *site = &listing->sites[listing->count - 1];
                site->formal = name;
                site->parameters = owner->as.declaration.names;
                site->prototype = type;
            }
    }
    return true;
}

static int site_order(const void *left, const void *right)
{
    const ImportSite *a = left, *b = right;
    int file = strcmp(a->node->span.file_name, b->node->span.file_name);
    if (file) return file;
    return (a->start > b->start) - (a->start < b->start);
}

static int name_order(const void *left, const void *right)
{
    Symbol *const *a = left, *const *b = right;
    return strcmp((*a)->name, (*b)->name);
}

/* A dependency is attributed to its earliest causing import. Dependencies
 * from a formal signature precede the clauses and belong to the first one. */
static size_t import_site(const Listing *listing, Scope *scope, SourceSpan cause)
{
    size_t first = listing->count, synthetic = listing->count;
    for (size_t i = 0; i < listing->count; i++) {
        const ImportSite *site = &listing->sites[i];
        if (site->formal || site->scope != scope) continue;
        if (site->synthetic) { if (synthetic == listing->count) synthetic = i; continue; }
        if (first == listing->count) first = i;
        SourceSpan span = site->node->span;
        if (source_same_file(span, cause) && cause.start.byte_offset >= span.start.byte_offset &&
            cause.start.byte_offset < span.end.byte_offset) return i;
    }
    return first != listing->count ? first : synthetic;
}

static bool assign_imports(Listing *listing)
{
    if (listing->count) qsort(listing->sites, listing->count, sizeof(*listing->sites), site_order);
    for (size_t i = 0; i < listing->count; i++) {
        ImportSite *site = &listing->sites[i];
        if (site->formal) continue;
        size_t count = 0;
        for (ScopeImport *entry = site->scope->imports; entry; entry = entry->next)
            if (entry->implicit && import_site(listing, site->scope, entry->span) == i) count++;
        if (!count) continue;
        site->names = calloc(count, sizeof(*site->names));
        if (!site->names) return false;
        for (ScopeImport *entry = site->scope->imports; entry; entry = entry->next)
            if (entry->implicit && import_site(listing, site->scope, entry->span) == i)
                site->names[site->count++] = entry->symbol;
        qsort(site->names, site->count, sizeof(*site->names), name_order);
    }
    return true;
}

static bool site_offsets(ImportSite *site, const TokenBuffer *tokens)
{
    if (site->formal) {
        site->start = site->end = site->node->span.end.byte_offset;
        return true;
    }
    size_t i = site->node->first_token;
    if (site->synthetic) {
        if (site->node->kind == AST_MODULE_TYPE) {
            while (i < tokens->count && !token_is(&tokens->tokens[i], "module")) i++;
            if (++i >= tokens->count) return false;
            if (tokens->tokens[i].kind == TOKEN_IDENTIFIER) i++;
            site->start = site->end = tokens->tokens[i - 1].span.end.byte_offset;
            site->leading = true;
        } else {
            if (i >= tokens->count) return false;
            site->start = site->end = tokens->tokens[i].span.start.byte_offset;
        }
        return true;
    }
    while (i < tokens->count && !token_is(&tokens->tokens[i], ")")) i++;
    if (i == tokens->count) return false;
    site->start = site->end = tokens->tokens[i++].span.end.byte_offset;
    site->leading = true;
    if (i < tokens->count && token_is(&tokens->tokens[i], "thus")) {
        site->start = tokens->tokens[i].span.start.byte_offset;
        site->leading = false;
        while (i < tokens->count && !token_is(&tokens->tokens[i], ")")) i++;
        if (i == tokens->count) return false;
        site->end = tokens->tokens[i].span.end.byte_offset;
    }
    return true;
}

static const char parameter_annotation[] = " { euclidc implicit formals: ";

/* Annotation text must not introduce comment delimiters, even when a type
 * contains a character literal or an included path contains braces. */
static void comment_text(FILE *stream, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '{' || c == '}') fprintf(stream, "\\x%02X", c);
        else fputc(c == '\n' || c == '\r' || c == '\t' ? ' ' : c, stream);
    }
}

static bool write_parameter(const ProgramContext *program, SemanticContext *context,
    ImportSite *site, FILE *stream, size_t *serial)
{
    AstNode *type = site->formal->symbol->declaration->as.declaration.type;
    size_t length;
    const char *source = program_source(program, type->span.file_name, &length);
    if ((!source || type->span.end.byte_offset > length) && type->kind != AST_NAME) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->node->span,
            "cannot locate implicit formal type in original source");
        return false;
    }
    fputs(parameter_annotation, stream);
    for (AstNode *parameter = site->parameters; parameter; parameter = parameter->next) {
        if (parameter != site->parameters) fputs("; ", stream);
        fprintf(stream, "const euc_parameter_%zu: ", ++*serial);
        if (source && type->span.end.byte_offset <= length)
            comment_text(stream, source + type->span.start.byte_offset,
                type->span.end.byte_offset - type->span.start.byte_offset);
        else comment_text(stream, type->as.text.data, type->as.text.length);
        fprintf(stream, " <- %s.%s for %s", site->prototype->name,
            site->formal->as.text.data, parameter->as.text.data);
    }
    fputs(" }", stream);
    return true;
}

static void file_heading(FILE *stream, const char *path)
{
    fputs("{ File: ", stream);
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p == '{' || *p == '}' || *p < 32 || *p == 127) fprintf(stream, "\\x%02X", *p);
        else fputc(*p, stream);
    fputs(" }\n", stream);
}

static bool write_unit(Listing *listing, const ProgramContext *program,
    SemanticContext *context, AstNode *unit, FILE *stream)
{
    const char *path = unit->span.file_name;
    size_t length;
    const char *source = program_source(program, path, &length);
    TokenBuffer tokens = {0};
    if (!source || !lexer_scan(path, source, length, &tokens, context->diagnostics.stream)) {
        token_buffer_free(&tokens);
        return false;
    }
    if (program->unit_count > 1) file_heading(stream, path);
    size_t cursor = 0, serial = 0;
    bool ok = true;
    for (size_t i = 0; i < listing->count; i++) {
        ImportSite *site = &listing->sites[i];
        if (!source_same_file(site->node->span, unit->span) || (site->synthetic && !site->count)) continue;
        if (!site_offsets(site, &tokens) || site->start < cursor || site->end > length) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, site->node->span,
                "cannot locate import clause in original source");
            ok = false; break;
        }
        fwrite(source + cursor, 1, site->start - cursor, stream);
        if (site->formal) {
            /* Replace only our immediately adjacent annotation on replay. */
            size_t prefix = sizeof(parameter_annotation) - 1;
            if (prefix <= length - site->end &&
                !memcmp(source + site->end, parameter_annotation, prefix)) {
                const char *close = memchr(source + site->end + prefix, '}', length - site->end - prefix);
                if (close) site->end = (size_t)(close - source) + 1;
            }
            if (!write_parameter(program, context, site, stream, &serial)) { ok = false; break; }
            cursor = site->end;
            continue;
        }
        if (site->leading) fputc(' ', stream);
        if (site->synthetic) fputs("imports () ", stream);
        fputs("thus (", stream);
        for (size_t n = 0; n < site->count; n++) fprintf(stream, "%s%s", n ? ", " : "", site->names[n]->name);
        fputc(')', stream);
        if (site->synthetic && !site->leading) fputc(' ', stream);
        cursor = site->end;
    }
    if (ok) fwrite(source + cursor, 1, length - cursor, stream);
    if (program->unit_count > 1 && (!length || source[length - 1] != '\n')) fputc('\n', stream);
    token_buffer_free(&tokens);
    return ok;
}

bool import_listing_write(const ProgramContext *program, SemanticContext *context, FILE *stream)
{
    Listing listing = {0};
    bool ok = collect_sites(&listing, program) && assign_imports(&listing);
    if (!ok) diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, context->program->span,
        "out of memory while preparing import listing");
    for (AstNode *unit = program->program->as.program.declarations; ok && unit; unit = unit->next)
        ok = write_unit(&listing, program, context, unit, stream);
    if (ok && (fflush(stream) != 0 || ferror(stream))) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, context->program->span,
            "cannot write import listing: %s", strerror(errno));
        ok = false;
    }
    for (size_t i = 0; i < listing.count; i++) free(listing.sites[i].names);
    free(listing.sites);
    return ok;
}
