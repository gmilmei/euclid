#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test {
    const char *name;
    const char *text;
    bool valid;
} Test;

static const Test cases[] = {
    {"top-level duplicate", "type T = I; type T = I", false},
    {"type and variable", "type T = module type X = I; var X: I; end T", false},
    {"variable group", "type T = module var x, x: I; end T", false},
    {"constant group", "type T = module const x, x := 1; end T", false},
    {"case-sensitive names", "type T = module var x, X: I; end T", true},
    {"module duplicate", "type T = module const x := 1; var x: I; end T", false},
    {"separate modules", "type A = module var x: I; end A; "
        "type B = module var x: I; end B", true},
    {"procedure duplicate", "type T = module procedure p = forward; "
        "procedure p = forward; end T", false},
    {"converter duplicate", "type T = module converter f(I) returns J; "
        "function f = forward; end T", false},
    {"parameter duplicate", "type T = module procedure p(x, x: I) = "
        "forward; end T", false},
    {"parameter sections", "type T = module procedure p(x: I, x: J) = "
        "forward; end T", false},
    {"parameter and local", "type T = module procedure p(x: I) = "
        "begin var x: I; end p; end T", false},
    {"result and parameter", "type T = module function f(x: I) returns x: I "
        "= forward; end T", false},
    {"result and local", "type T = module function f returns r: I = "
        "begin var r: I; end f; end T", false},
    {"separate routines", "type T = module procedure p(x: I) = forward; "
        "procedure q(x: I) = forward; procedure p = begin end p; "
        "procedure q = begin end q; end T", true},
    {"nested block", "type T = module procedure p(x: I) = "
        "begin begin var x: I; end end p; end T", true},
    {"nested routine", "type T = module procedure p(x: I) = begin "
        "procedure q(x: I) = forward; procedure q = begin end q; "
        "q(x) end p; end T", true},
    {"prototype duplicate", "type V(n: I, n: J) = array I of I", false},
    {"prototype name separation", "type V(n: I) = I; "
        "type W(n: I) = I", true},
    {"bind duplicate", "type T = module var x: I; bind x to y; end T", false},
    {"bind list", "type T = module bind (x to a, readonly x to b); end T", false},
    {"record duplicate", "type R = record var x, x: I; ; end R", false},
    {"record namespace", "type R = record const x := 1; var x: I; ; end R", false},
    {"machine fields", "type R = machine dependent record "
        "var x(at 0): I; var x(at 1): I; end R", false},
    {"variant alternatives", "type R = record case tag of "
        "red => var x: I; end red; blue => var x: I; end blue; "
        "end case; end R", true},
    {"variant duplicate", "type R = record case tag of "
        "red => var x, x: I; end red; end case; end R", false},
    {"enumerated values", "type E = (red, green); type F = (blue, white)", true},
    {"enum duplicate", "type E = (red, red)", false},
    {"enum and constant", "type T = module type E = (red, green); "
        "const red := 1; end T", false},
    {"single enum and constant", "type T = module type E = (red); "
        "const red := 1; end T", false},
    {"grouped bound is not enum", "type T = module var red: I; "
        "type R = (red) .. last; end T", true},
    {"action isolation", "type T = module ; "
        "initially begin var x: I; end init; "
        "finally begin var x: I; end done; end T", true},
    {"for scopes", "type T = module procedure p = begin "
        "for i in I; loop end loop; for i in I; loop end loop end p; end T", true},
    {"discriminating case", "type T = module procedure p = begin "
        "case x := y of red => f(x) end red; end case; "
        "case readonly x bound to y of ; end case end p; end T", true},
    {"syntax failure", "type T = module var x: ; end T", false},
    {"forward procedure", "type M = module procedure p(x: I) = forward "
        "procedure p = begin return end p end M", true},
    {"forward function", "type M = module function f(x: I) returns r: I = "
        "forward function f = begin return (x) end f end M", true},
    {"forward type", "type T = forward type U = collection of T "
        "type T = record var n: I end T", true},
    {"forward prototype", "type T(n: I) = forward "
        "type T = array 1 .. n of I", true},
    {"mutual forwards", "type M = module "
        "procedure p = imports (forward q) forward "
        "procedure q = imports (p) forward "
        "procedure p = imports () thus (p, q) begin q end p "
        "procedure q = imports () thus (q, p) begin p end q end M", true},
    {"forward assertions", "type M = module procedure p(x: I) = "
        "pre (x > 0) post (x > 0) forward "
        "procedure p = begin end p end M", true},
    {"forward code", "type M = module procedure p = forward "
        "procedure p = code 1; 2 end p end M", true},
    {"forward local duplicate", "type M = module procedure p(x: I) = "
        "forward procedure p = begin var x: I end p end M", false},
    {"forward result duplicate", "type M = module function f returns r: I = "
        "forward function f = begin var r: I end f end M", false},
    {"forward repeated formals", "type M = module procedure p(x: I) = "
        "forward procedure p(x: I) = begin end p end M", false},
    {"forward repeated result", "type M = module function f returns r: I = "
        "forward function f returns r: I = begin end f end M", false},
    {"forward repeated imports", "type M = module procedure p = "
        "imports (x) forward procedure p = imports (x) begin end p end M", false},
    {"forward added imports", "type M = module procedure p = forward "
        "procedure p = imports (x) begin end p end M", false},
    {"forward repeated pre", "type M = module procedure p = "
        "pre (true) forward procedure p = pre (true) begin end p end M", false},
    {"forward repeated post", "type M = module procedure p = "
        "post (true) forward procedure p = post (true) begin end p end M", false},
    {"forward repeated inline", "type M = module inline procedure p = forward "
        "inline procedure p = begin end p end M", false},
    {"forward repeated prototype", "type T(n: I) = forward "
        "type T(n: I) = array 1 .. n of I", false},
    {"forward wrong kind", "type M = module procedure p = forward "
        "function p = begin end p end M", false},
    {"forward type wrong kind", "type M = module type T = forward "
        "procedure T = begin end T end M", false},
    {"forward second definition", "type M = module procedure p = forward "
        "procedure p = begin end p procedure p = begin end p end M", false},
    {"ordinary second definition", "type M = module procedure p = begin end p "
        "procedure p = begin end p end M", false},
    {"forward after definition", "type M = module procedure p = begin end p "
        "procedure p = forward end M", false},
    {"missing forward type", "type T = forward", false},
    {"missing forward routine", "type M = module procedure p = forward end M", false},
    {"forward separate modules", "type A = module procedure p = forward "
        "procedure p = begin end p end A type B = module procedure p = forward "
        "procedure p = begin end p end B", true},
    {"forward closed scope isolation", "type M = module procedure p = forward "
        "procedure q = begin procedure p = begin end p end q end M", false},
    {"forward through open block", "type M = module procedure p = begin "
        "type T(n: I) = forward begin type T = array 1 .. n of I end "
        "end p end M", true},
    {"wrong procedure end", "type M = module procedure p = begin end q end M", false},
    {"wrong function end", "type M = module function f = begin end F end M", false},
    {"wrong code end", "type M = module procedure p = code 1 end q end M", false},
    {"wrong forward end", "type M = module procedure p = forward "
        "procedure p = begin end q end M", false},
    {"wrong named record end", "type R = record end Other", false},
    {"keyword named record end", "type R = record end record", false},
    {"wrong module end", "type M = module end Other", false},
    {"keyword named module end", "type M = module end module", false},
    {"module self is not type name", "type M = module self end self", false},
    {"module self and type name", "type M = module self end M", true},
    {"anonymous record end", "type A = array I of record end record", true},
    {"anonymous named record end", "type A = array I of record end A", false},
    {"anonymous module end", "type A = array I of module self end module", true},
    {"anonymous named module end", "type A = array I of module self end self", false},
    {"nested type end", "type M = module type R = record end R end M", true},
    {"nested wrong type end", "type M = module type R = record end M end M", false},
    {"prototype record end", "type R(n: I) = record end R", true},
    {"forward prototype record end", "type R(n: I) = forward "
        "type R = record end R", true},
    {"anonymous action end names", "type M = module initially begin end startup "
        "finally code 1 end cleanup end M", true}
};

static bool check(const Test *test)
{
    TokenBuffer tokens;
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    bool valid = lexer_scan(test->name, test->text, strlen(test->text),
                            &tokens, NULL);
    if (ok && valid) valid = semantic_check_declarations(&context, &tokens);
    ok = ok && valid == test->valid && context.current &&
        context.current->kind == SCOPE_GLOBAL;
    if (!ok) {
        fprintf(stderr, "FAIL: %s (expected %s)\n", test->name,
                test->valid ? "valid" : "invalid");
        SemanticContext replay;
        if (semantic_init(&replay, stderr))
            semantic_check_declarations(&replay, &tokens);
        semantic_destroy(&replay);
    }
    token_buffer_free(&tokens);
    semantic_destroy(&context);
    return ok;
}

static bool lifetime_test(void)
{
    const char *source = "type T = module procedure p(x: I) = begin "
        "var y: I; y := x end p; end T";
    char *copy = malloc(strlen(source) + 1);
    if (!copy) return false;
    strcpy(copy, source);
    TokenBuffer tokens;
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("lifetime.euc", copy, strlen(copy), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    free(copy);
    const Symbol *root = scope_find_local(context.current, "T", 1);
    Scope *module = NULL, *routine = NULL;
    for (Scope *s = context.scopes; s; s = s->next_allocated) {
        if (s->kind == SCOPE_MODULE) module = s;
        if (s->kind == SCOPE_ROUTINE) routine = s;
    }
    ok = ok && root && root->kind == SYMBOL_TYPE && module && routine;
    if (ok) {
        const Symbol *p = scope_find_local(module, "p", 1);
        const Symbol *x = scope_find_local(routine, "x", 1);
        const Symbol *y = scope_find_local(routine, "y", 1);
        ok = p && p->kind == SYMBOL_PROCEDURE && x && y &&
            x->kind == SYMBOL_PARAMETER && y->kind == SYMBOL_VARIABLE &&
            routine->parent == module && routine->span.end.byte_offset >
            routine->span.start.byte_offset;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: declaration ownership or routine scope\n", stderr);
    return ok;
}

static bool recovery_test(void)
{
    const char *source = "type A = module procedure p(x: I) = begin "
        "var y: ; end p; end A; type B = I";
    TokenBuffer tokens;
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("recovery.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) {
        ok = !semantic_check_declarations(&context, &tokens);
        ok = ok && context.current && context.current->kind == SCOPE_GLOBAL &&
            !context.current->symbols && !context.program;
    }
    token_buffer_free(&tokens);
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: declaration scope recovery\n", stderr);
    return ok;
}

static bool ast_links_test(void)
{
    const char *source =
        "type M = module type E = (red, blue) "
        "type V(n: I) = array I of I "
        "function f(x: I) returns r: I = begin var y: I "
        "begin var x: I end "
        "for i in I loop y := i end loop "
        "case z := y of red => y := z end red end case "
        "return (x) end f end M";
    AstContext ast;
    ast_context_init(&ast, NULL);
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    TokenBuffer tokens = {0};
    AstNode *root = NULL;
    if (ok && lexer_scan("links.euc", source, strlen(source), &tokens, NULL))
        root = ast_parse_program(&ast, &tokens);
    token_buffer_free(&tokens);
    ok = ok && root && semantic_check_ast(&context, root);
    if (ok) {
        AstNode *module_decl = root->as.program.declarations;
        AstNode *module = module_decl->as.declaration.type;
        AstNode *enumeration_decl = module->as.type_form.members;
        AstNode *enumeration = enumeration_decl->as.declaration.type;
        AstNode *prototype = enumeration_decl->next;
        AstNode *function = prototype->next;
        AstNode *parameter = function->as.declaration.parameters->as.list.items;
        AstNode *result = function->as.declaration.result;
        AstNode *body = function->as.declaration.body;
        AstNode *block = body->as.routine.body;
        AstNode *locals = block->as.single.value;
        AstNode *inner = locals->as.scope.statements;
        AstNode *loop = inner->next;
        AstNode *selection = loop->next;
        const Symbol *f = scope_find_local(module->scope, "f", 1);
        const Symbol *x = scope_find_local(function->scope, "x", 1);
        const Symbol *r = scope_find_local(function->scope, "r", 1);
        const Symbol *y = scope_find_local(function->scope, "y", 1);
        const Symbol *red = scope_find_local(module->scope, "red", 3);
        ok = context.current == root->scope && root->scope->owner == root &&
            module_decl->symbol && module_decl->symbol->declaration == module_decl &&
            module->scope->parent == root->scope && module->scope->owner == module &&
            prototype->scope->kind == SCOPE_PROTOTYPE &&
            prototype->scope->parent == module->scope &&
            scope_find_local(prototype->scope, "n", 1) &&
            f && function->symbol == f && f->declaration == function &&
            x && parameter->as.declaration.names->symbol == x &&
            x->declaration == parameter && r && r->declaration == result && y &&
            body->scope == function->scope && block->scope == function->scope &&
            locals->scope == function->scope && function->scope->owner == function &&
            inner->scope != function->scope &&
            inner->scope->parent == function->scope &&
            scope_find_local(inner->scope, "x", 1) != x &&
            loop->scope->parent == function->scope &&
            scope_find_local(loop->scope, "i", 1) == loop->as.for_stmt.name->symbol &&
            selection->scope->parent == function->scope &&
            scope_find_local(selection->scope, "z", 1) &&
            !scope_find_local(function->scope, "z", 1) &&
            red && red->declaration == enumeration &&
            enumeration->as.enumeration.values->symbol == red &&
            !scope_find_local(module->scope, "n", 1);
        AstNode *ret = selection->next;
        ok = ok && ret && ret->as.transfer.value &&
            ret->as.transfer.value->scope == function->scope &&
            !ret->as.transfer.value->symbol; /* Name uses remain unresolved. */
    }
    semantic_destroy(&context);
    ast_context_destroy(&ast);
    if (!ok) fputs("FAIL: AST declaration links and scopes\n", stderr);
    return ok;
}

static bool duplicate_diagnostic_test(void)
{
    const char *source = "type M = module\n var x: I\n const x := 1\nend M";
    FILE *stream = tmpfile();
    if (!stream) return false;
    SemanticContext context;
    bool ok = semantic_init(&context, stream);
    TokenBuffer tokens = {0};
    ok = lexer_scan("source with spaces.euc", source, strlen(source),
                    &tokens, stream) && ok;
    if (ok) ok = !semantic_check_declarations(&context, &tokens);
    rewind(stream);
    char text[512] = {0};
    size_t length = fread(text, 1, sizeof(text) - 1, stream);
    text[length] = 0;
    ok = ok && strcmp(text,
        "source with spaces.euc:3:8: error: duplicate declaration of 'x' [Report 7.3.1]\n"
        "source with spaces.euc:2:6: note: previous declaration of 'x' is here\n") == 0 &&
        context.diagnostics.errors == 1 && context.current->kind == SCOPE_GLOBAL;
    token_buffer_free(&tokens);
    semantic_destroy(&context);
    fclose(stream);
    if (!ok) fputs("FAIL: AST duplicate diagnostic locations\n", stderr);
    return ok;
}

static bool long_expression_test(void)
{
    size_t terms = 10000;
    char *source = malloc(terms * 2 + 80);
    if (!source) return false;
    size_t length = (size_t)sprintf(source, "type M = module const c := 1");
    for (size_t i = 1; i < terms; i++) {
        source[length++] = '+';
        source[length++] = '1';
    }
    strcpy(source + length, " end M");
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    TokenBuffer tokens = {0};
    ok = lexer_scan("long.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    free(source);
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: long expression declaration traversal\n", stderr);
    return ok;
}

static bool forward_links_test(void)
{
    const char *source = "type M = module "
        "type T(n: I) = forward type T = array 1 .. n of I "
        "function f(x: I) returns r: I = imports (a) pre (x > 0) forward "
        "function f = imports () thus (a) begin var y: I return (x) end f "
        "procedure p = begin end p end M";
    TokenBuffer tokens = {0};
    SemanticContext context;
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("forward.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) {
        AstNode *module = context.program->as.program.declarations->as.declaration.type;
        AstNode *type = module->as.type_form.members;
        AstNode *type_definition = type->next;
        AstNode *function = type_definition->next;
        AstNode *definition = function->next;
        AstNode *procedure = definition->next;
        const Symbol *t = scope_find_local(module->scope, "T", 1);
        const Symbol *f = scope_find_local(module->scope, "f", 1);
        size_t count = 0;
        for (Symbol *symbol = module->scope->symbols; symbol; symbol = symbol->next)
            count++;
        ok = count == 3 && t && f &&
            t->declaration == type && t->definition == type_definition &&
            type->symbol == t && type_definition->symbol == t &&
            type_definition->as.declaration.names->symbol == t &&
            type->scope == type_definition->scope &&
            type->scope->owner == type && scope_find_local(type->scope, "n", 1) &&
            f->declaration == function && f->definition == definition &&
            function->symbol == f && definition->symbol == f &&
            definition->as.declaration.names->symbol == f &&
            function->scope == definition->scope &&
            function->scope->owner == function &&
            scope_find_local(function->scope, "x", 1) &&
            scope_find_local(function->scope, "r", 1) &&
            scope_find_local(function->scope, "y", 1) &&
            definition->as.declaration.body->scope == function->scope &&
            function->as.declaration.body->as.routine.imports->scope ==
                definition->as.declaration.body->as.routine.imports->scope &&
            procedure->symbol->declaration == procedure &&
            procedure->symbol->definition == procedure &&
            context.current->kind == SCOPE_GLOBAL;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: forward symbols, signature lifetime or shared scopes\n", stderr);
    return ok;
}

static bool forward_diagnostic_test(void)
{
    static const struct { const char *source, *expected; } tests[] = {
        {"type T = forward",
         "forward.euc:1:6: error: forward declaration of 'T' has no definition [Report 6]\n"},
        {"type M = module\nprocedure p(x: I) = forward\n"
         "procedure p(x: I) = begin end p\nend M",
         "forward.euc:3:12: error: parameters for 'p' must appear in the forward declaration [Report 10]\n"
         "forward.euc:2:11: note: forward declaration of 'p' is here\n"},
        {"type M = module\nprocedure p = forward\n"
         "procedure p = begin end p\nprocedure p = begin end p\nend M",
         "forward.euc:4:11: error: duplicate definition of 'p' [Report 7.3.1]\n"
         "forward.euc:3:11: note: previous definition of 'p' is here\n"}
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        FILE *stream = tmpfile();
        if (!stream) return false;
        TokenBuffer tokens = {0};
        SemanticContext context;
        bool valid = semantic_init(&context, stream);
        valid = lexer_scan("forward.euc", tests[i].source, strlen(tests[i].source),
                           &tokens, stream) && valid;
        bool rejected = valid && !semantic_check_declarations(&context, &tokens);
        rewind(stream);
        char output[1024];
        size_t length = fread(output, 1, sizeof(output) - 1, stream);
        output[length] = 0;
        ok = rejected && strcmp(output, tests[i].expected) == 0 &&
            context.diagnostics.errors == 1 && ok;
        token_buffer_free(&tokens);
        semantic_destroy(&context);
        fclose(stream);
    }
    if (!ok) fputs("FAIL: forward diagnostic locations or notes\n", stderr);
    return ok;
}

static bool closing_diagnostic_test(void)
{
    const char *source = "type M = module\nprocedure p = begin end q\nend M";
    TokenBuffer tokens = {0};
    SemanticContext context;
    FILE *stream = tmpfile();
    if (!stream) return false;
    bool ok = semantic_init(&context, stream);
    ok = lexer_scan("closing names.euc", source, strlen(source), &tokens, stream) && ok;
    if (ok) ok = !semantic_check_declarations(&context, &tokens);
    rewind(stream);
    char output[512];
    size_t length = fread(output, 1, sizeof(output) - 1, stream);
    output[length] = 0;
    ok = ok && strcmp(output,
        "closing names.euc:2:25: error: closing name 'q' does not match procedure 'p' [Report 10]\n"
        "closing names.euc:2:11: note: procedure 'p' is declared here\n") == 0 &&
        context.diagnostics.errors == 1 && context.current->kind == SCOPE_GLOBAL;
    token_buffer_free(&tokens);
    semantic_destroy(&context);
    fclose(stream);
    if (!ok) fputs("FAIL: closing-name diagnostic locations\n", stderr);
    return ok;
}

int main(void)
{
    size_t failures = !lifetime_test() + !recovery_test() + !ast_links_test() +
        !duplicate_diagnostic_test() + !long_expression_test() +
        !forward_links_test() + !forward_diagnostic_test() + !closing_diagnostic_test();
    size_t count = sizeof(cases) / sizeof(*cases);
    for (size_t i = 0; i < count; i++) failures += !check(&cases[i]);
    printf("%zu declaration tests, %zu failures\n", count + 8, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
