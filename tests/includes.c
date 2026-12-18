#define _XOPEN_SOURCE 700
#include "program.h"
#include "semantic.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char directory[] = "/tmp/euclid-includes-XXXXXX";
static size_t failures, count;

static bool write_source(const char *name, const char *source)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", directory, name);
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = fputs(source, file) >= 0;
    return fclose(file) == 0 && ok;
}

static bool run(const char *name, const char *source, bool valid,
                 const char *diagnostic)
{
    count++;
    if (!write_source("main.euc", source)) { failures++; return false; }
    char path[1024];
    snprintf(path, sizeof(path), "%s/main.euc", directory);
    FILE *stream = tmpfile();
    if (!stream) { failures++; return false; }
    ProgramContext program;
    program_context_init(&program, stream);
    if (!program_add_include_directory(&program, directory)) abort();
    SemanticContext semantic = {0};
    AstNode *root = program_load(&program, path);
    bool result = root && semantic_init(&semantic, stream);
    if (result) result = semantic_check_ast(&semantic, root);
    if (result) result = semantic_resolve_names(&semantic);
    bool ok = result == valid;
    if (diagnostic) {
        rewind(stream);
        char output[8192];
        size_t length = fread(output, 1, sizeof(output) - 1, stream);
        output[length] = 0;
        ok = ok && strstr(output, diagnostic);
        if (!ok) fprintf(stderr, "Diagnostics for %s:\n%s", name, output);
    }
    if (valid) ok = ok && !semantic.deferred_includes;
    if (!ok) fprintf(stderr, "FAIL: include test: %s\n", name);
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    fclose(stream);
    failures += !ok;
    return ok;
}

static Symbol *imported(Scope *scope, const char *name)
{
    for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
        if (!entry->implicit && strcmp(entry->symbol->name, name) == 0) return entry->symbol;
    return NULL;
}

static void identity_test(void)
{
    count++;
    bool ok = write_source("main.euc",
        "include Library from 'library.euc'; Library from './library.euc' "
        "type App = module imports (Library) end App");
    char path[1024];
    snprintf(path, sizeof(path), "%s/main.euc", directory);
    ProgramContext program;
    program_context_init(&program, stderr);
    if (!program_add_include_directory(&program, directory)) abort();
    SemanticContext semantic = {0};
    AstNode *root = ok ? program_load(&program, path) : NULL;
    ok = root && semantic_init(&semantic, stderr);
    if (ok) ok = semantic_check_ast(&semantic, root);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (ok) {
        AstNode *last = root->as.program.declarations;
        while (last->next) last = last->next;
        AstNode *main = last->as.single.value;
        AstNode *first = main->as.program.includes;
        AstNode *second = first->next;
        Scope *provider = first->as.include.unit->scope;
        Symbol *library = (Symbol *)scope_find_local(provider, "Library", 7);
        ok = program.unit_count == 3 && first->as.include.unit == second->as.include.unit &&
            first->as.include.names->symbol == library &&
            second->as.include.names->symbol == library &&
            imported(last->scope, "Library") == library &&
            !imported(last->scope, "Helper") && !imported(last->scope, "Hidden") &&
            imported(provider, "Helper") && library->scope == provider;
    }
    if (!ok) fputs("FAIL: include identities or private dependency namespace\n", stderr);
    failures += !ok;
    semantic_destroy(&semantic);
    program_context_destroy(&program);
}

static void diagnostic_test(void)
{
    count++;
    bool ok = write_source("main.euc",
        "include Missing from 'library.euc'\ntype App = module end App");
    char path[1024], expected[1400];
    snprintf(path, sizeof(path), "%s/main.euc", directory);
    snprintf(expected, sizeof(expected),
        "%s:1:9: error: included unit has no module named 'Missing'\n", path);
    FILE *stream = tmpfile();
    if (!stream) { failures++; return; }
    ProgramContext program;
    program_context_init(&program, stream);
    if (!program_add_include_directory(&program, directory)) abort();
    SemanticContext semantic = {0};
    AstNode *root = ok ? program_load(&program, path) : NULL;
    ok = root && semantic_init(&semantic, stream);
    if (ok) ok = semantic_check_ast(&semantic, root);
    if (ok) ok = !semantic_resolve_names(&semantic);
    rewind(stream);
    char output[2048];
    size_t length = fread(output, 1, sizeof(output) - 1, stream);
    output[length] = 0;
    ok = ok && strncmp(output, expected, strlen(expected)) == 0 &&
        strstr(output, "library.euc:1:1: note: included unit is here");
    if (!ok) fprintf(stderr, "FAIL: include diagnostic locations\n%s", output);
    failures += !ok;
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    fclose(stream);
}

static void cycle_identity_test(void)
{
    count++;
    bool ok = write_source("main.euc",
        "include Cycle from 'cycle.euc' type App = module end App");
    char path[1024];
    snprintf(path, sizeof(path), "%s/main.euc", directory);
    ProgramContext program;
    program_context_init(&program, stderr);
    if (!program_add_include_directory(&program, directory)) abort();
    SemanticContext semantic = {0};
    AstNode *root = ok ? program_load(&program, path) : NULL;
    ok = root && semantic_init(&semantic, stderr);
    if (ok) ok = semantic_check_ast(&semantic, root);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (ok) {
        AstNode *cycle = root->as.program.declarations, *main = cycle->next;
        AstNode *back = cycle->as.single.value->as.program.includes;
        const Symbol *app = scope_find_local(main->scope, "App", 3);
        const Symbol *type = scope_find_local(cycle->scope, "Cycle", 5);
        ok = program.unit_count == 2 && !main->next &&
            back->as.include.unit == main && imported(main->scope, "Cycle") == type &&
            imported(cycle->scope, "App") == app;
    }
    if (!ok) fputs("FAIL: cyclic include unit and symbol identities\n", stderr);
    failures += !ok;
    semantic_destroy(&semantic);
    program_context_destroy(&program);
}

static void deep_test(void)
{
    count++;
    size_t units = 96;
    bool ok = true;
    for (size_t i = 0; i < units; i++) {
        char name[80], source[300];
        snprintf(name, sizeof(name), "depth%zu.euc", i);
        if (i + 1 < units)
            snprintf(source, sizeof(source),
                "include Unit%zu from 'depth%zu.euc' type Unit%zu = module end Unit%zu",
                i + 1, i + 1, i, i);
        else snprintf(source, sizeof(source), "type Unit%zu = module end Unit%zu", i, i);
        ok = write_source(name, source) && ok;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/depth0.euc", directory);
    ProgramContext program;
    program_context_init(&program, stderr);
    if (!program_add_include_directory(&program, directory)) abort();
    SemanticContext semantic = {0};
    AstNode *root = ok ? program_load(&program, path) : NULL;
    ok = root && program.unit_count == units && semantic_init(&semantic, stderr);
    if (ok) ok = semantic_check_ast(&semantic, root);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (!ok) fputs("FAIL: iterative deep include loading\n", stderr);
    failures += !ok;
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    for (size_t i = 0; i < units; i++) {
        snprintf(path, sizeof(path), "%s/depth%zu.euc", directory, i);
        unlink(path);
    }
}

int main(void)
{
    if (!mkdtemp(directory)) return EXIT_FAILURE;
    const char *library = "include Helper from 'helper.euc' "
        "type Library = module imports (Helper) exports (run) "
        "procedure run = imports (Helper) begin Helper.run end run end Library "
        "type Hidden = module end Hidden";
    bool ready =
        write_source("helper.euc", "type Helper = module exports (run) "
            "procedure run = begin end run end Helper") &&
        write_source("library.euc", library) &&
        write_source("other.euc", "type Library = module end Library") &&
        write_source("scalar.euc", "type I = Integer") &&
        write_source("broken.euc", "type Broken = module var x: end Broken") &&
        write_source("function.euc", "type Provider = module exports (f) var n: SignedInt "
            "function f(x: Integer) returns r: SignedInt = imports (n) "
            "begin return (n) end f end Provider") &&
        write_source("prototype.euc", "type Provider = module exports (S) "
            "type S(n: Integer) = 0 .. (12 div n) end Provider") &&
        write_source("structured.euc", "type Provider = module exports (R)\n"
            "type R(n: Integer) = record\nvar data: array 1 .. (12 div n) of SignedInt\n"
            "end R\nend Provider") &&
        write_source("variant.euc", "type Provider = module exports (R)\n"
            "type R(tag: Boolean, n: Integer) = record\ncase tag of\n"
            "true => var x: array 1 .. (12 div n) of SignedInt end true\n"
            "false => var y: SignedInt end false\nend case end R\nend Provider") &&
        write_source("coverage.euc", "type Provider = module exports (R)\n"
            "type E = (red, green, blue)\ntype R(tag: E) = record\ncase tag of\n"
            "red, blue => var x: SignedInt end red\nend case end R\nend Provider") &&
        write_source("marker.euc", "type Provider = module exports (R)\n"
            "type R(tag, n: Integer) = record\ncase tag of\n"
            "1 => var x: SignedInt end n\notherwise => var y: SignedInt\nend case end R\nend Provider") &&
        write_source("text.euc", "type Provider = machine dependent module exports (text) "
            "const text := '$233' end Provider") &&
        write_source("strings.euc", "type Provider = module exports (Text with (length)) "
            "type Text = String(3) end Provider") &&
        write_source("arrays.euc", "type Provider = module exports (V with (IndexType with (last)))\n"
            "type V(n: Integer) = array 1 .. (12 div n) of SignedInt\nend Provider") &&
        write_source("scalars.euc", "type Provider = module "
            "exports (Bounds with (last), V with (IndexType with (last)))\n"
            "type Bounds(n: Integer) = 1 .. (12 div n)\n"
            "type V(n: Integer) = array Bounds(n) of SignedInt\nend Provider") &&
        write_source("cycle.euc", "include 'main.euc' type Cycle = module end Cycle") &&
        write_source("lib file.euc", library) &&
        write_source("módulo.euc", "type Library = module end Library") &&
        write_source("dollar$quote'.euc", "type Library = module end Library");
    char path[1024];
    snprintf(path, sizeof(path), "%s/sub", directory);
    ready = mkdir(path, 0700) == 0 && ready;
    snprintf(path, sizeof(path), "%s/link.euc", directory);
    ready = symlink("library.euc", path) == 0 && ready;
    if (!ready) failures++;
    if (ready) {
        run("selected module", "include Library from 'library.euc' type App = module "
            "imports (Library) procedure p = imports (Library) begin Library.run end p end App",
            true, NULL);
        run("private dependency", "include Library from 'library.euc' type App = module "
            "imports (Helper) end App", false, "only implicitly imported");
        run("unselected module", "include Library from 'library.euc' type App = module "
            "imports (Hidden) end App", false, "unknown identifier 'Hidden'");
        run("all modules and transitive include", "include 'library.euc' type App = module "
            "imports (Library, Helper, Hidden) end App", true, NULL);
        run("transitive selection", "include Helper from 'library.euc' type App = module "
            "imports (Helper) end App", true, NULL);
        run("same identity via symlink", "include Library from 'library.euc'; "
            "Library from 'link.euc' type App = module imports (Library) end App", true, NULL);
        run("normalized paths", "include Library from 'library.euc'; "
            "Library from 'sub/../library.euc' type App = module end App", true, NULL);
        run("different origin conflict", "include Library from 'library.euc'; "
            "Library from 'other.euc' type App = module end App", false, "conflicting imports");
        run("local declaration conflict", "include Library from 'library.euc' "
            "type Library = module end Library", false, "conflicts with a local declaration");
        run("missing selected module", "include Missing from 'library.euc' "
            "type App = module end App", false, "no module named 'Missing'");
        run("nonmodule selection", "include I from 'scalar.euc' type App = module end App",
            false, "compilation-unit declaration 'I' must denote a module type");
        run("local scalar type", "type ScalarKind = SignedInt type App = module end App",
            false, "compilation-unit declaration 'ScalarKind' must denote a module type");
        run("local record type", "type Row = record end Row type App = module end App",
            false, "compilation-unit declaration 'Row' must denote a module type");
        run("local array prototype", "type Row(n: Integer) = array 1 .. n of SignedInt "
            "type App = module end App", false,
            "compilation-unit declaration 'Row' must denote a module type");
        run("module alias", "type Original = module end Original type App = Original", true, NULL);
        run("module prototype alias", "type Original(n: Integer) = module const sizeValue := n "
            "end Original type App = Original(3)", true, NULL);
        run("missing file", "include 'absent.euc' type App = module end App",
            false, "cannot resolve source file");
        run("malformed dependency", "include 'broken.euc' type App = module end App",
            false, "included from here");
        run("cycle", "include 'cycle.euc' type App = module end App", true, NULL);
        run("self selection", "include App from 'main.euc' type App = module end App", true, NULL);
        run("empty filename", "include '' type App = module end App", false, "must not be empty");
        run("nul filename", "include '$000' type App = module end App", false, "non-control bytes");
        run("space escape", "include Library from 'lib$Sfile.euc' type App = module end App",
            true, NULL);
        run("numeric escape", "include Library from 'lib$032file.euc' type App = module end App",
            true, NULL);
        run("utf8 filename", "include Library from 'módulo.euc' type App = module end App",
            true, NULL);
        run("escaped punctuation", "include Library from 'dollar$$quote$'.euc' "
            "type App = module end App", true, NULL);
        run("imported function in type", "include Provider from 'function.euc' "
            "type App = module imports (Provider) type A = 1 .. Provider.f(1) end App",
            false, "because it imports variable 'n'");
        run("imported subrange prototype", "include Provider from 'prototype.euc' "
            "type App = module imports (Provider) type A = array 1 .. 2 of Provider.S(3) end App",
            true, NULL);
        run("imported prototype bound error", "include Provider from 'prototype.euc' "
            "type App = module imports (Provider) type A = array 1 .. 2 of Provider.S(0) end App",
            false, "prototype.euc:1:66: error: division by zero in constant expression");
        run("imported structured prototype", "include Provider from 'structured.euc' "
            "type App = module imports (Provider) var data: Provider.R(3) end App", true, NULL);
        run("imported structured bound error", "include Provider from 'structured.euc' "
            "type App = module imports (Provider) var data: Provider.R(0) end App",
            false, "structured.euc:3:26: error: division by zero in constant expression");
        run("imported unselected variant", "include Provider from 'variant.euc' "
            "type App = module imports (Provider) var data: Provider.R(false, 0) end App", true, NULL);
        run("imported selected variant error", "include Provider from 'variant.euc' "
            "type App = module imports (Provider) var data: Provider.R(true, 0) end App",
            false, "variant.euc:4:31: error: division by zero in constant expression");
        run("imported tag type mismatch", "include Provider from 'variant.euc' "
            "type App = module imports (Provider) var data: Provider.R(1, 3) end App",
            false, "variant.euc:3:6: error: variant tag value has an incompatible type for the variant tag");
        run("imported enum coverage error", "include Provider from 'coverage.euc' "
            "type App = module imports (Provider) end App",
            false, "coverage.euc:4:1: error: variant labels do not cover tag value 'green'");
        run("imported contextual end marker", "include Provider from 'marker.euc' "
            "type App = module imports (Provider) var data: Provider.R(1, 1) end App", true, NULL);
        run("imported end marker mismatch", "include Provider from 'marker.euc' "
            "type App = module imports (Provider) var data: Provider.R(1, 2) end App",
            false, "marker.euc:4:27: error: case end marker does not match any opening label");
        run("imported decoded string marker", "include Provider from 'text.euc' "
            "type App = module imports (Provider) procedure p = imports (Provider) "
            "begin case 'é' of 'é' => end (Provider.text) end case end p end App", true, NULL);
        run("imported decoded string mismatch", "include Provider from 'text.euc' "
            "type App = module imports (Provider) procedure p = imports (Provider) "
            "begin case 'e' of 'e' => end (Provider.text) end case end p end App",
            false, "case end marker does not match any opening label");
        run("imported standard String metadata", "include Provider from 'strings.euc' "
            "type App = module imports (Provider) var text: Provider.Text "
            "const n := text.length type Index = 1 .. n end App", true, NULL);
        run("imported String length in case marker", "include Provider from 'strings.euc' "
            "type App = module imports (Provider) var text: Provider.Text procedure p = imports (text) "
            "begin case 3 of 3 => end (text.length) end case end p end App", true, NULL);
        run("imported prototype array projection", "include Provider from 'arrays.euc' "
            "type App = module imports (Provider) const value := Provider.V(3).IndexType.last end App",
            true, NULL);
        run("imported prototype array bound error", "include Provider from 'arrays.euc' "
            "type App = module imports (Provider) const value := Provider.V(0).IndexType.last end App",
            false, "arrays.euc:2:37: error: division by zero in constant expression");
        run("imported scalar prototype projection", "include Provider from 'scalars.euc' "
            "type App = module imports (Provider) const value := Provider.Bounds(3).last end App",
            true, NULL);
        run("imported scalar prototype opaque component", "include Provider from 'scalars.euc' "
            "type App = module imports (Provider) const value := Provider.Bounds(3).first end App",
            false, "component 'first' is not exported through this type");
        run("imported scalar prototype bound error", "include Provider from 'scalars.euc' "
            "type App = module imports (Provider) const value := Provider.Bounds(0).last end App",
            false, "scalars.euc:2:36: error: division by zero in constant expression");
        run("imported dependent scalar index", "include Provider from 'scalars.euc' "
            "type App = module imports (Provider) const value := Provider.V(3).IndexType.last end App",
            true, NULL);
        run("imported dependent scalar index error", "include Provider from 'scalars.euc' "
            "type App = module imports (Provider) const value := Provider.V(0).IndexType.last end App",
            false, "scalars.euc:2:36: error: division by zero in constant expression");
        identity_test();
        cycle_identity_test();
        diagnostic_test();
        deep_test();
    }
    static const char *const files[] = {"main.euc", "helper.euc", "library.euc",
        "other.euc", "scalar.euc", "scalars.euc", "broken.euc", "function.euc", "prototype.euc", "structured.euc", "variant.euc", "coverage.euc", "marker.euc", "text.euc", "strings.euc", "arrays.euc", "cycle.euc", "lib file.euc",
        "módulo.euc", "dollar$quote'.euc", "link.euc"};
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); i++) {
        snprintf(path, sizeof(path), "%s/%s", directory, files[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/sub", directory);
    rmdir(path);
    rmdir(directory);
    printf("%zu include loading tests, %zu failures\n", count, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
