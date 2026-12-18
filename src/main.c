#include "parser.h"
#include "ast.h"
#include "semantic.h"
#include "program.h"
#include "driver.h"
#include "import_listing.h"
#include "legality_report.h"
#include "version.h"
#include <stdlib.h>
#include <string.h>

static void usage(const char *name)
{
    printf("Usage: %s [OPTION]... SOURCE\n", name);
    puts("Compile Euclid SOURCE to an executable.\n"
         "\n"
         "Options:\n"
         "  -h, --help          Display this help and exit.\n"
         "      --version       Display the compiler version and exit.\n"
         "      --help-debug    Describe internal debugging modes.\n"
         "      --debug=MODE    Run an internal debugging mode.\n"
         "      --check-syntax  Check syntax only; produce no output files.\n"
         "      --emit-c        Write C source instead of an executable.\n"
         "      --enable-real   Enable the Real and RealMath extension.\n"
         "      --list-legality List observed scalar range checks (partial).\n"
         "      --legality-format FORMAT\n"
         "                      Select json (default) or text for the report.\n"
         "      --main NAME     Select the entry module type (default: Main).\n"
         "      --no-checks     Disable optional runtime language checks.\n"
         "  -I DIR              Add an include search directory (repeatable).\n"
         "  -o FILE             Write output to FILE.\n"
         "  -O                  Enable C compiler optimization (-O2).\n"
         "  -v                  Show compilation phases on stderr.\n"
         "  -vv                 Also show source and C compiler details.\n"
         "  --                  Treat remaining arguments as filenames.\n"
         "\n"
         "Without -o, replace the source extension with .c for --emit-c,\n"
         "or remove it for an executable. Compilation leaves no intermediate files.\n"
         "\n"
         "Environment:\n"
         "  CC                  C compiler executable (default: cc).");
}

static void debug_usage(void)
{
    puts("Internal debugging modes (--debug=MODE):\n"
         "  tokens          List tokens.\n"
         "  declarations    Check declarations.\n"
         "  names           Resolve names.\n"
         "  imports         Annotate imports and implicit formals.\n"
         "  types           Check expression types.\n"
         "  expression-ast  Print an expression AST.\n"
         "  ast             Print the program AST.\n"
         "\n"
         "These diagnostic formats are internal and may change without notice.\n"
         "Use --check-syntax for syntax-only checking.");
}

static char *read_source(const char *path, size_t *length)
{
    Diagnostics diagnostics;
    diagnostics_init(&diagnostics, stderr);
    char *source = NULL;
    return source_read_file(path, &source, length, &diagnostics) ? source : NULL;
}

static bool entry_identifier(const char *name)
{
    TokenBuffer tokens;
    size_t length = strlen(name);
    bool ok = lexer_scan("<command line>", name, length, &tokens, NULL);
    ok = ok && tokens.count == 2 && tokens.tokens[0].kind == TOKEN_IDENTIFIER &&
         tokens.tokens[0].length == length;
    token_buffer_free(&tokens);
    return ok;
}

static bool source_progress(const char *path, const char *bytes, size_t length,
                            const AstNode *unit, void *user)
{
    (void)unit;
    (void)user;
    if (bytes) fprintf(stderr, "euclidc: Source: %s (%zu bytes)\n", path, length);
    return true;
}

static int run(int argc, char **argv, ProgramContext *program)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    enum {
        MODE_PARSE, MODE_TOKENS, MODE_DECLARATIONS, MODE_EXPRESSION_AST,
        MODE_PROGRAM_AST, MODE_NAMES, MODE_IMPORT_LISTING, MODE_TYPES, MODE_C, MODE_BINARY, MODE_LEGALITY
    };
    int mode = MODE_BINARY;
    bool mode_set = false;
    const char *path = NULL;
    const char *output = NULL;
    const char *entry = NULL;
    bool optimize = false, operands = false, checks = true, enable_real = false;
    bool legality_text = false, legality_format = false;
    unsigned verbosity = 0;
    for (int i = 1; i < argc; i++) {
        if (!operands && strcmp(argv[i], "--") == 0) { operands = true; continue; }
        if (!operands && (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h"))) {
            usage(name); return 0;
        }
        if (!operands && !strcmp(argv[i], "--version")) {
            puts("euclidc " EUCLID_VERSION); return 0;
        }
        if (!operands && !strcmp(argv[i], "--help-debug")) {
            debug_usage(); return 0;
        }
        if (!operands && !strcmp(argv[i], "-v")) {
            if (verbosity < 2) verbosity++;
            continue;
        }
        if (!operands && !strcmp(argv[i], "-vv")) { verbosity = 2; continue; }
        if (!operands && (!strcmp(argv[i], "--legality-format") ||
            !strncmp(argv[i], "--legality-format=", 18))) {
            const char *format;
            if (!strcmp(argv[i], "--legality-format")) {
                if (i + 1 == argc) {
                    fputs("euclidc: --legality-format requires json or text\n", stderr); return 2;
                }
                format = argv[++i];
            } else format = argv[i] + 18;
            if (legality_format || (strcmp(format, "json") && strcmp(format, "text"))) {
                fputs("euclidc: --legality-format requires one value, json or text\n", stderr); return 2;
            }
            legality_format = true; legality_text = !strcmp(format, "text");
            continue;
        }
        if (!operands && strcmp(argv[i], "--main") == 0) {
            if (entry || i + 1 == argc || !entry_identifier(argv[i + 1])) {
                fputs("euclidc: --main requires one module type identifier\n", stderr);
                return 2;
            }
            entry = argv[++i];
            continue;
        }
        if (!operands && strncmp(argv[i], "-I", 2) == 0) {
            const char *directory = argv[i] + 2;
            if (!*directory) {
                if (i + 1 == argc || !*argv[i + 1]) {
                    fputs("euclidc: -I requires an include directory\n", stderr);
                    return 2;
                }
                directory = argv[++i];
            }
            if (!program_add_include_directory(program, directory)) return 2;
            continue;
        }
        if (!operands && strcmp(argv[i], "-o") == 0) {
            if (output || i + 1 == argc || !*argv[i + 1]) {
                fputs("euclidc: -o requires one output filename\n", stderr);
                return 2;
            }
            output = argv[++i];
            continue;
        }
        if (!operands && strcmp(argv[i], "-O") == 0) { optimize = true; continue; }
        if (!operands && strcmp(argv[i], "--enable-real") == 0) { enable_real = true; continue; }
        if (!operands && strcmp(argv[i], "--no-checks") == 0) { checks = false; continue; }
        int requested = -1;
        if (strcmp(argv[i], "--check-syntax") == 0) requested = MODE_PARSE;
        if (strcmp(argv[i], "--emit-c") == 0) requested = MODE_C;
        if (strcmp(argv[i], "--list-legality") == 0) requested = MODE_LEGALITY;
        if (!operands && strncmp(argv[i], "--debug=", 8) == 0) {
            static const struct { const char *name; int mode; } modes[] = {
                {"tokens", MODE_TOKENS}, {"declarations", MODE_DECLARATIONS},
                {"names", MODE_NAMES}, {"imports", MODE_IMPORT_LISTING},
                {"types", MODE_TYPES}, {"expression-ast", MODE_EXPRESSION_AST},
                {"ast", MODE_PROGRAM_AST}
            };
            for (size_t j = 0; j < sizeof(modes) / sizeof(modes[0]); j++)
                if (!strcmp(argv[i] + 8, modes[j].name)) requested = modes[j].mode;
            if (requested < 0) {
                fprintf(stderr, "euclidc: unknown debug mode: %s\nTry --help-debug for available modes.\n",
                        argv[i] + 8);
                return 2;
            }
        }
        if (!operands && requested >= 0) {
            if (mode_set && mode != requested) {
                fputs("euclidc: conflicting frontend modes\n", stderr);
                return 2;
            }
            mode_set = true;
            mode = requested;
        } else if ((!operands && argv[i][0] == '-') || path) {
            fprintf(stderr, "euclidc: invalid argument: %s\n", argv[i]);
            return 2;
        } else path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "%s: missing source file\nTry '%s --help' for more information.\n", name, name);
        return 2;
    }
    if (legality_format && mode != MODE_LEGALITY) {
        fputs("euclidc: --legality-format requires --list-legality\n", stderr); return 2;
    }
    if (entry && mode != MODE_C && mode != MODE_BINARY && mode != MODE_LEGALITY) {
        fputs("euclidc: --main requires C or binary output, or a legality report\n", stderr);
        return 2;
    }
    if (!checks && mode != MODE_C && mode != MODE_BINARY) {
        fputs("euclidc: --no-checks requires C or binary output\n", stderr);
        return 2;
    }
    if ((output && mode != MODE_C && mode != MODE_BINARY) || (optimize && mode != MODE_BINARY)) {
        fputs("euclidc: -o requires C or binary output; -O requires binary output\n", stderr);
        return 2;
    }
    if (mode == MODE_NAMES || mode == MODE_IMPORT_LISTING || mode == MODE_TYPES || mode == MODE_C || mode == MODE_BINARY || mode == MODE_LEGALITY) {
        program->enable_real = enable_real;
        driver_progress(verbosity, 1, "Loading and parsing sources");
        AstNode *root = program_load(program, path);
        if (verbosity >= 2) program_visit_sources(program, source_progress, NULL);
        SemanticContext context = {0};
        bool ok = root && semantic_init(&context, stderr);
        context.enable_real = enable_real;
        if (ok) {
            driver_progress(verbosity, 1, "Checking semantics");
            driver_progress(verbosity, 2, "Checking declarations");
            ok = semantic_check_ast(&context, root);
        }
        if (ok) {
            driver_progress(verbosity, 2, "Resolving names and access rights");
            ok = semantic_resolve_names(&context);
        }
        if (ok && mode == MODE_IMPORT_LISTING) {
            driver_progress(verbosity, 1, "Writing import listing");
            ok = import_listing_write(program, &context, stdout);
        }
        if (ok && (mode == MODE_TYPES || mode == MODE_C || mode == MODE_BINARY || mode == MODE_LEGALITY)) {
            driver_progress(verbosity, 2, "Checking expression types");
            ok = semantic_check_expressions(&context);
        }
        if (ok && mode == MODE_LEGALITY) {
            driver_progress(verbosity, 1, "Writing legality report");
            ok = legality_report_write(program, &context, stdout, entry, legality_text);
        }
        int driver_status = 0;
        if (ok && (mode == MODE_C || mode == MODE_BINARY)) {
            driver_status = driver_generate(&context, path, output, entry, mode == MODE_C, optimize, checks, verbosity);
            ok = driver_status == 0;
        }
        if (ok && mode == MODE_TYPES && context.deferred_types)
            fprintf(stderr, "%s:1:1: note: deferred %zu expression type checks\n",
                    path, context.deferred_types);
        if (ok && (mode == MODE_NAMES || mode == MODE_TYPES || mode == MODE_IMPORT_LISTING) && (context.deferred_members || context.deferred_includes ||
                   context.deferred_bindings || context.deferred_bounds))
            fprintf(stderr, "%s:1:1: note: deferred %zu member checks, %zu binding checks, %zu includes and %zu bound/case checks\n",
                    path, context.deferred_members, context.deferred_bindings,
                    context.deferred_includes, context.deferred_bounds);
        if (ok && (mode == MODE_NAMES || mode == MODE_TYPES))
            for (size_t i = 0; i < BINDING_DEFER_COUNT; i++)
                if (context.binding_deferrals[i])
                    fprintf(stderr, "%s:1:1: note: deferred %zu binding checks for %s\n",
                        path, context.binding_deferrals[i], semantic_binding_deferral_name((BindingDeferral)i));
        bool io_error = program->io_error;
        semantic_destroy(&context);
        if (ok && mode != MODE_C && mode != MODE_BINARY)
            driver_progress(verbosity, 1, "Checks completed");
        return ok ? 0 : driver_status ? driver_status : io_error ? 2 : 1;
    }
    size_t length;
    driver_progress(verbosity, 1, "Reading source");
    char *source = read_source(path, &length);
    if (!source) return 2;
    if (verbosity >= 2) source_progress(path, source, length, NULL, NULL);
    TokenBuffer tokens;
    driver_progress(verbosity, 1, "Tokenizing source");
    bool ok = lexer_scan_options(path, source, length, &tokens, stderr, enable_real);
    if (mode == MODE_TOKENS) {
        for (size_t i = 0; i < tokens.count; i++) {
            Token *t = &tokens.tokens[i];
            printf("%zu:%zu %s ", t->span.start.line, t->span.start.column,
                   token_kind_name(t->kind));
            if (t->length) fwrite(t->text, 1, t->length, stdout);
            putchar('\n');
        }
    } else if (ok && mode == MODE_DECLARATIONS) {
        driver_progress(verbosity, 1, "Checking declarations");
        SemanticContext context;
        ok = semantic_init(&context, stderr);
        context.enable_real = enable_real;
        if (ok) ok = semantic_check_declarations(&context, &tokens);
        semantic_destroy(&context);
    } else if (ok && (mode == MODE_EXPRESSION_AST || mode == MODE_PROGRAM_AST)) {
        driver_progress(verbosity, 1, "Parsing source and writing AST");
        AstContext context;
        ast_context_init(&context, stderr);
        AstNode *root = mode == MODE_PROGRAM_AST ?
            ast_parse_program(&context, &tokens) :
            ast_parse_expression(&context, &tokens);
        ok = root != NULL;
        if (ok && !ast_dump(stdout, root)) {
            fprintf(stderr, "%s:1:1: error: cannot write AST output\n", path);
            ok = false;
        }
        ast_context_destroy(&context);
    } else if (ok) {
        driver_progress(verbosity, 1, "Checking syntax");
        ok = parser_program(&tokens, NULL, stderr);
    }
    token_buffer_free(&tokens);
    free(source);
    if (ok) driver_progress(verbosity, 1, "Checks completed");
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    ProgramContext program;
    program_context_init(&program, stderr);
    int status = run(argc, argv, &program);
    program_context_destroy(&program);
    return status;
}
