#include "parser.h"
#include "ast.h"
#include "worklist.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test {
    const char *name;
    const char *text;
    bool valid;
} Test;

static const Test cases[] = {
    {"standard type", "type T = Integer", true},
    {"enumeration", "type T = (red, green, blue)", true},
    {"subrange", "type T = -10 .. 10 + 2", true},
    {"parenthesized bound", "type T = (first) .. last", true},
    {"singleton enumeration", "type T = (only)", true},
    {"grouped argument", "type T = module const n := F((a) + 1); end T", true},
    {"grouped relation argument", "type T = module const n := "
        "F((a) in I); end T", true},
    {"expression bounds", "type T = (a + b) .. M.last", true},
    {"qualified type", "type T = M.Types.Element", true},
    {"type application", "type T = M.Vector(10, any, unknown, parameter)", true},
    {"array", "type T = packed array 1 .. 10 of array I of Char", true},
    {"set", "type T = set of (red, green)", true},
    {"collection", "type T = collection of SignedInt in zone", true},
    {"counted collection", "type T = counted 2 collection of T", true},
    {"unbounded counted", "type T = counted collection of T", true},
    {"checkable collection", "type T = checkable collection of T", true},
    {"pointer", "type T = ^M.objects", true},
    {"forward type", "type T = forward", true},
    {"prototype", "type T(n, m: I, tag: E) = pre (n > 0); array I of T", true},
    {"empty record", "type T = record ; end record", true},
    {"record fields", "type T = record const n := 2; var x: T; ; end T", true},
    {"record address", "type T = record var x(at 0): T := 1; ; end T", true},
    {"variant record", "type T = record case tag default red of "
        "red, green => var x: I; end red; "
        "blue => const n := 3; end blue; end case; end T", true},
    {"otherwise variant", "type T = record case tag of "
        "red => var x: I; end red; otherwise => var y: I; "
        "end case; end record", true},
    {"machine record", "type T = machine dependent record aligned mod 8 "
        "const n := 2; var x(at n bits 0 .. 7): forward := 0; end T", true},
    {"empty machine record", "type T = machine dependent record ; end T", true},
    {"module", "type T = module ; end module", true},
    {"machine module", "type T = machine dependent module Named ; end Named", true},
    {"imports", "type T = module imports (); imports "
        "(forward pervasive readonly x, var y) thus (const z); ; end T", true},
    {"exports", "type T = module exports "
        "(const x with (y), :=, =, ^, 1 .. 4); ; end T", true},
    {"module declarations", "type T = module checked "
        "pervasive const a, b: I := 1; var x(at 0): I := 2; "
        "bind readonly y to x; bind (var z to x, w to M.v); "
        "type U = I; assert (x > 0); end T", true},
    {"converter", "type T = module converter cv(procedure) returns U; "
        "converter cf(function) returns U; converter ct(I) returns U; end T", true},
    {"routine forward", "type T = module "
        "procedure p = imports (); pre; post (true); forward; "
        "inline function f(pervasive readonly x, y: I, var z: T) "
        "returns r: I = forward; end T", true},
    {"routine block", "type T = module procedure p(x: I) = "
        "begin var y: I; y := x; return end p; end T", true},
    {"routine code", "type T = module procedure p = code 1; 2 end p; end T", true},
    {"actions", "type T = module ; initially begin end init; "
        "invariant (true); finally begin end done; end T", true},
    {"abstraction", "type T = module ; abstraction function f = forward; "
        "invariant; end T", true},
    {"inline abstraction", "type T = module ; abstraction inline "
        "function f = forward; invariant; end T", true},
    {"structured constant", "type T = module const c: R := "
        "(1, (2, 3), (), 'hello'); end T", true},
    {"block", "type T = module procedure p = begin not checked "
        "begin ; end; assert; assert (true) end p; end T", true},
    {"assertion among declarations", "type T = module procedure p = "
        "begin assert (true); var x: I; x := 1 end p; end T", true},
    {"conditional", "type T = module procedure p = begin "
        "if a then x := 1 elseif b then elseif c then x := 2 "
        "else x := 3 end if end p; end T", true},
    {"loop", "type T = module procedure p = begin "
        "loop exit when done; return (x) when ok end loop end p; end T", true},
    {"for", "type T = module procedure p = begin "
        "for i decreasing in 10 .. 20; loop P(i) end loop; "
        "for x in M.Iterator; loop end loop; "
        "for x in S(1, 2); loop end loop end p; end T", true},
    {"case", "type T = module procedure p = begin "
        "case x of 1, 2 => p end 1; 3 .. 8 => q end (3 .. 8); "
        "otherwise => r; end case end p; end T", true},
    {"discrimination", "type T = module procedure p = begin "
        "case const x := y of red => p end red; end case; "
        "case readonly x bound to y of ; end case; "
        "case x bound to y of ; end case end p; end T", true},
    {"operators", "type T = module const x := "
        "not a not = b and c < d or e <= f -> g >= h; "
        "const y := a > b; const z := a = b; "
        "const n := -a * b div c mod d + e - f xor g; "
        "const k := a not in I; const j := a in 1 .. 4; end T", true},
    {"designators", "type T = module procedure p = begin "
        "M.p(x); a(i).field := c(ptr)^; c(ptr)^.field := f(x).field "
        "end p; end T", true},
    {"set elements", "type T = module const s := "
        "S(); const t := S(1, 2 .. 4, U, (red, green)); end T", true},
    {"include", "include A, B from 'one'; 'two'; type T = I; type U = T", true},
    {"utf8", "{comment} type T = module const s := 'Grüße $N$T$S$$$\''; "
        "const c := $é; const d := $$065; const r := $\r const raw := 'a\rb'; end T", true},
    {"bases", "type T = module const a := 717#8; "
        "const b := 0CAD1#16; const c := 123#16; end T", true},
    {"empty input", "", false},
    {"adjacent top-level declarations", "type A = I type B = J", true},
    {"same-line statements", "type T = module procedure p = begin "
        "x := 1 y := 2 P(x) Q(y) end p end T", true},
    {"semicolon in literals", "type T = module const s := ';' "
        "const c := $; end T", true},
    {"typed grouped expression without separator", "type T = module "
        "const n: I := (1 + 2) * 3 var x: I end T", true},
    {"typed tuple without separator", "type T = module "
        "const n: R := (1, (2, 3)) var x: I end T", true},
    {"code without separators", "type T = module procedure p = "
        "code 1 2 x + 3 end p end T", true},
    {"trailing code separator", "type T = module procedure p = "
        "code 1; end p end T", false},
    {"missing enum comma", "type T = (red green)", false},
    {"missing argument comma", "type T = module const s := S(1 2) end T", false},
    {"missing assignment operator", "type T = module procedure p = "
        "begin x 1 end p end T", false},
    {"missing keyword separator", "typeT = I", false},
    {"all set element", "type T = module const s := S(all); end T", true},
    {"mixed all elements", "type T = module const s := S(1, all, U); end T", true},
    {"nested all constructor", "type T = Vector(S(all))", true},
    {"all is reserved", "type all = I", false},
    {"all keyword case", "type All = I", true},
    {"bare all expression", "type T = module const s := all; end T", false},
    {"all type argument", "type T = Vector(all)", false},
    {"all procedure argument", "type T = module procedure p = begin "
        "Q(all) end p; end T", false},
    {"all assignment target", "type T = module procedure p = begin "
        "S(all) := x end p; end T", false},
    {"bare all generator", "type T = module procedure p = begin "
        "for i in all; loop end loop end p; end T", false},
    {"all set generator", "type T = module procedure p = begin "
        "for i in S(all); loop end loop end p; end T", true},
    {"type-only arithmetic argument", "type T = module const x := "
        "S(T(any) + 1); end T", false},
    {"type-only logical argument", "type T = module const x := "
        "S(T(any) and x); end T", false},
    {"type-only unary argument", "type T = module const x := "
        "S(-T(any)); end T", false},
    {"type-only negated argument", "type T = module const x := "
        "S(not T(any)); end T", false},
    {"set membership constructor", "type T = module type S = set of 0 .. 129 "
        "const x := 1 in S() const y := 2 not in S(all) "
        "const z := 3 in S(1) + S(2, 3) end T", true},
    {"membership type application", "type T = module const x := "
        "n not in Range(unknown); end T", true},
    {"type-only range bound", "type T = Range(any) .. last", false},
    {"negative end label", "type T = module procedure p = begin "
        "case x of -1 => q end -1; end case end p; end T", false},
    {"parenthesized negative end label", "type T = module procedure p = "
        "begin case x of -1 => q end (-1); end case end p; end T", true},
    {"four-byte utf8", "type T = module const s := '€😀'; "
        "const c := $😀; end T", true},
    {"truncated utf8", "type T = module const s := '\xc2'; end T", false},
    {"surrogate utf8", "type T = module const s := '\xed\xa0\x80'; end T", false},
    {"out-of-range utf8", "type T = module const s := '\xf4\x90\x80\x80'; end T", false},
    {"overlong four-byte utf8", "type T = module const s := '\xf0\x80\x80\x80'; end T", false},
    {"bare dereference type", "type T = p^", false},
    {"empty procedure call", "type T = module procedure p = begin "
        "q() end p; end T", false},
    {"empty case body", "type T = module procedure p = begin "
        "case x of end case end p; end T", true},
    {"empty case alternative", "type T = module procedure p = begin "
        "case x of ; end case end p; end T", true},
    {"otherwise separator", "type T = module procedure p = begin "
        "case x of otherwise => ; end case end p; end T", true},
    {"empty alternative before otherwise", "type T = module procedure p = "
        "begin case x of ; otherwise => ; end case end p; end T", true},
    {"marker generator", "type T = module procedure p = begin "
        "for i in any; loop end loop end p; end T", false},
    {"structured generator", "type T = module procedure p = begin "
        "for i in array I of T; loop end loop end p; end T", false},
    {"decreasing expression generator", "type T = module procedure p = begin "
        "for i decreasing in a + b; loop end loop end p; end T", false},
    {"decreasing range generator", "type T = module procedure p = begin "
        "for i decreasing in a + b .. last; loop end loop end p; end T", true},
    {"binding to function", "type T = module bind x to f(a, b); end T", false},
    {"binding to empty set", "type T = module bind x to S(); end T", false},
    {"binding to index", "type T = module bind x to a(i); end T", true},
    {"pointer to empty set", "type T = ^S()", false},
    {"pointer to function result", "type T = ^f(a, b)", true},
    {"logical range label", "type T = module procedure p = begin "
        "case x of not a .. b => end (a); end case end p; end T", false},
    {"tuple arithmetic", "type T = module const c: R := (1, 2) + 3; end T", false},
    {"untyped tuple", "type T = module const c := (1, 2); end T", false},
    {"empty untyped constant", "type T = module const c := (); end T", false},
    {"grouped constant", "type T = module const c: I := (1 + 2) * 3; end T", true},
    {"nested grouped constant", "type T = module const c: R := "
        "((1 + 2) * 3, (4, (5, 6))); end T", true},
    {"missing equals", "type T Integer", false},
    {"missing type", "type T =", false},
    {"trailing input", "type T = I garbage", false},
    {"bare bound", "type T = 7", false},
    {"type arithmetic", "type T = I + J", false},
    {"missing range bound", "type T = 1 ..", false},
    {"empty enumeration", "type T = ()", false},
    {"array index", "type T = array record ; end R of I", false},
    {"packed scalar", "type T = packed I", false},
    {"missing dependency", "type T = machine module ; end T", false},
    {"empty exports", "type T = module exports (); ; end T", false},
    {"bad abstraction", "type T = module ; abstraction procedure p = "
        "forward; invariant; end T", false},
    {"bad import", "type T = module imports (x,); ; end T", false},
    {"bound export operator", "type T = module exports (var :=); ; end T", false},
    {"bound export range", "type T = module exports (const 1 .. 4); ; end T", false},
    {"range export with", "type T = module exports (1 .. 4 with (x)); ; end T", false},
    {"readonly case assignment", "type T = module procedure p = begin "
        "case readonly x := y of ; end case end p; end T", false},
    {"var case assignment", "type T = module procedure p = begin "
        "case var x := y of ; end case end p; end T", false},
    {"missing prototype type", "type T(n:) = I", false},
    {"empty formals", "type T = module procedure p() = forward; end T", false},
    {"missing routine name", "type T = module procedure p = begin end; end T", false},
    {"bad statement", "type T = module procedure p = begin 1 := x end p; end T", false},
    {"bad assignment", "type T = module procedure p = begin x := end p; end T", false},
    {"bad operator", "type T = module const x := a +; end T", false},
    {"chained comparison", "type T = module const x := a < b < c; end T", false},
    {"chained implication", "type T = module const x := a -> b -> c; end T", false},
    {"bad return", "type T = module procedure p = begin return () end p; end T", false},
    {"missing then", "type T = module procedure p = begin if a end if end p; end T", false},
    {"missing end marker", "type T = module procedure p = begin "
        "case x of 1 => p; end case end p; end T", false},
    {"wrong keyword case", "Type T = Integer", false},
    {"unterminated comment", "{comment", false},
    {"unterminated string", "type T = module const s := 'x", false},
    {"invalid escape", "type T = module const s := '$X'; end T", false},
    {"short escape", "type T = module const c := $$12; end T", false},
    {"invalid octal", "type T = module const n := 89#8; end T", false},
    {"missing hex suffix", "type T = module const n := 1ABC; end T", false},
    {"invalid base", "type T = module const n := 123#2; end T", false},
    {"number suffix", "type T = module const n := 123#16z; end T", false},
    {"invalid character", "type T = @", false},
    {"invalid utf8", "type T = module const s := '\xc0\xaf'; end T", false}
};

typedef struct EventEntry {
    ParseConstruct kind;
    size_t start;
} EventEntry;

typedef struct EventState {
    size_t count, failures, depth, capacity;
    bool invalid;
    EventEntry *entries;
} EventState;

static void event(void *context, const ParseEvent *event)
{
    EventState *state = context;
    state->count++;
    if (event->entering) {
        EventEntry *entries = worklist_reserve(state->entries, &state->capacity,
            state->depth, 1, sizeof(*entries));
        if (!entries) {
            state->invalid = true;
            return;
        }
        state->entries = entries;
        entries[state->depth++] = (EventEntry){event->kind, event->first_token};
    } else {
        if (state->depth <= 0) { state->invalid = true; return; }
        state->depth--;
        if (state->entries[state->depth].kind != event->kind ||
            state->entries[state->depth].start != event->first_token)
            state->invalid = true;
        if (!event->success) state->failures++;
    }
    if (event->next_token < event->first_token ||
        event->span.end.byte_offset < event->span.start.byte_offset ||
        (event->entering && (event->next_token != event->first_token ||
         event->span.end.byte_offset != event->span.start.byte_offset)))
        state->invalid = true;
}

static bool check(const Test *test)
{
    TokenBuffer tokens;
    EventState state = {0};
    ParseEvents events = {&state, event, NULL};
    bool valid = lexer_scan(test->name, test->text, strlen(test->text),
                            &tokens, NULL);
    if (valid) valid = parser_program(&tokens, &events, NULL);
    bool ok = valid == test->valid && !state.invalid && state.depth == 0;
    if (valid && (!state.count || state.failures)) ok = false;
    if (valid) {
        AstContext context;
        ast_context_init(&context, NULL);
        AstNode *root = ast_parse_program(&context, &tokens);
        if (!root || root->kind != AST_PROGRAM) {
            fprintf(stderr, "FAIL: program AST for %s\n", test->name);
            AstContext replay;
            ast_context_init(&replay, stderr);
            ast_parse_program(&replay, &tokens);
            ast_context_destroy(&replay);
            ok = false;
        }
        ast_context_destroy(&context);
    }
    if (!ok) {
        fprintf(stderr, "FAIL: %s (expected %s)\n", test->name,
                test->valid ? "valid" : "invalid");
        token_buffer_free(&tokens);
        if (lexer_scan(test->name, test->text, strlen(test->text),
                       &tokens, stderr))
            parser_program(&tokens, NULL, stderr);
    }
    token_buffer_free(&tokens);
    free(state.entries);
    return ok;
}

static bool token_test(void)
{
    const char *text = "{comment}\ntype Type a_b 17#8 0FF#16 "
        "'é' $A := => -> .. <= >= + - * = < > ( ) . , ; : ^ #";
    TokenBuffer b;
    bool ok = lexer_scan("tokens", text, strlen(text), &b, stderr);
    const TokenKind kinds[] = {
        TOKEN_KEYWORD, TOKEN_IDENTIFIER, TOKEN_IDENTIFIER,
        TOKEN_NUMBER, TOKEN_NUMBER, TOKEN_STRING, TOKEN_CHARACTER
    };
    const char *const symbols[] = {
        ":=", "=>", "->", "..", "<=", ">=", "+", "-", "*", "=", "<", ">",
        "(", ")", ".", ",", ";", ":", "^", "#"
    };
    ok = ok && b.count == 28 && b.tokens[0].span.start.line == 2 &&
        b.tokens[0].span.start.column == 1;
    for (size_t i = 0; ok && i < 7; i++) ok = b.tokens[i].kind == kinds[i];
    for (size_t i = 0; ok && i < sizeof symbols / sizeof *symbols; i++)
        ok = b.tokens[i + 7].kind == TOKEN_SYMBOL &&
             token_is(&b.tokens[i + 7], symbols[i]);
    if (!ok) fputs("FAIL: token kinds, spelling or positions\n", stderr);
    token_buffer_free(&b);
    return ok;
}

static size_t deep_grammar_tests(size_t *total)
{
    const struct {
        const char *name, *prefix, *opening, *leaf, *closing, *suffix;
        size_t depth;
    } probes[] = {
        {"deep arrays", "type Main = module type Data = ", "array 1 .. 1 of ",
            "SignedInt", "", " end Main", 4096},
        {"deep records", "type Main = module var data: ", "record var field: ",
            "SignedInt", " end record", " end Main", 1025},
        {"deep modules", "type Main = module var data: ", "module var field: ",
            "SignedInt", " end module", " end Main", 1025},
        {"deep blocks", "type Main = module initially begin ", "begin ",
            "assert(true)", " end", " end start end Main", 4096},
        {"deep branches", "type Main = module initially begin ", "if true then ",
            "assert(true)", " end if", " end start end Main", 4096},
        {"deep loops", "type Main = module initially begin ", "loop ",
            "exit", " end loop", " end start end Main", 4096},
        {"deep cases", "type Main = module initially begin ", "case 0 of 0 => ",
            "assert(true)", " end 0 end case", " end start end Main", 1025},
        {"deep grouping", "type Main = module const value := ", "(",
            "1", ")", " end Main", 4096},
        {"deep unary operands", "type Main = module const value := ", "-",
            "1", "", " end Main", 4096},
        {"deep call arguments", "type Main = module const value := ", "F(",
            "1", ")", " end Main", 4096},
        {"deep exports", "type Main = module exports(", "entry with (",
            "entry", ")", ") end Main", 4096},
        {"deep routine declarations", "type Main = module ", "procedure Run = begin ",
            "assert(true)", " end Run", " end Main", 1025},
        {"deep structured constants", "type Main = module const value: Data := ", "(",
            "1, 2", ", 2)", " end Main", 513},
    };
    size_t failures = 0;
    *total = 0;
    for (size_t i = 0; i < sizeof probes / sizeof *probes; i++) {
        size_t length = strlen(probes[i].prefix) + strlen(probes[i].leaf) +
            probes[i].depth * (strlen(probes[i].opening) + strlen(probes[i].closing)) +
            strlen(probes[i].suffix);
        char *source = malloc(length + 1);
        if (!source) { failures++; continue; }
        char *at = source;
#define APPEND(text) do { size_t size = strlen(text); memcpy(at, text, size); at += size; } while (0)
        APPEND(probes[i].prefix);
        for (size_t j = 0; j < probes[i].depth; j++) APPEND(probes[i].opening);
        APPEND(probes[i].leaf);
        size_t truncated = (size_t)(at - source);
        for (size_t j = 0; j < probes[i].depth; j++) APPEND(probes[i].closing);
        APPEND(probes[i].suffix);
#undef APPEND
        *at = 0;
        Test valid = {probes[i].name, source, true};
        failures += !check(&valid);
        source[truncated] = 0;
        Test invalid = {probes[i].name, source, false};
        failures += !check(&invalid);
        *total += 2;
        free(source);
    }
    return failures;
}

static bool robustness_tests(void)
{
    unsigned random = 173;
    const char *const parts[] = {
        "x ", "1 ", "; ", "( ", ") ", "end ", "type ", "if ", "then ",
        "begin ", "case ", "of ", "=> ", ":= ", "var ", "not ",
        "in ", ".. ", "array ", "^ ", "'text' ", ", ", "module ", "* "
    };
    for (size_t i = 0; i < 2000; i++) {
        char input[2048] = "type T = module procedure p = begin ";
        for (size_t j = 0; j < 80; j++) {
            random = random * 1664525u + 1013904223u;
            strcat(input, parts[random % (sizeof(parts) / sizeof(*parts))]);
        }
        strcat(input, " end p; end T");
        TokenBuffer tokens;
        EventState state = {0};
        ParseEvents events = {&state, event, NULL};
        if (lexer_scan("random", input, strlen(input), &tokens, NULL))
            parser_program(&tokens, &events, NULL);
        token_buffer_free(&tokens);
        bool balanced = !state.depth && !state.invalid;
        free(state.entries);
        if (!balanced) return false;
    }
    /* Validate error recovery at independent declarations. */
    const char *bad = "type A = ; type B = array of I; type C = I";
    TokenBuffer tokens;
    FILE *diagnostics = tmpfile();
    if (!diagnostics) return false;
    bool ok = lexer_scan("recovery", bad, strlen(bad), &tokens, diagnostics);
    ok = ok && !parser_program(&tokens, NULL, diagnostics);
    rewind(diagnostics);
    char line[512];
    size_t errors = 0;
    while (fgets(line, sizeof(line), diagnostics)) errors++;
    fclose(diagnostics);
    token_buffer_free(&tokens);
    return ok && errors >= 2;
}

static bool keywords_test(void)
{
    const char *text =
        "abstraction aligned all and any array assert at begin bind bits bound "
        "case checkable checked code collection const converter counted "
        "decreasing default dependent div else elseif end exit exports "
        "finally for forward from function if imports in include initially "
        "inline invariant loop machine mod module not of or otherwise packed "
        "parameter pervasive post pre procedure readonly record return "
        "returns set then thus to type unknown var when with xor";
    TokenBuffer tokens;
    bool ok = lexer_scan("keywords", text, strlen(text), &tokens, NULL);
    for (size_t i = 0; i + 1 < tokens.count; i++)
        if (tokens.tokens[i].kind != TOKEN_KEYWORD) ok = false;
    token_buffer_free(&tokens);
    if (!ok) fputs("FAIL: keyword vocabulary\n", stderr);
    return ok;
}

typedef struct ExpectedOperation {
    const char *text;
    unsigned operands;
} ExpectedOperation;

static const ExpectedOperation expected_operations[] = {
    {"*", 2}, {"+", 2}, {"-", 1}, {"div", 2}, {"-", 2},
    {"not =", 2}, {"not", 1}, {"not in", 2}, {"and", 2},
    {"or", 2}, {"->", 2}
};

typedef struct OperationState {
    const TokenBuffer *tokens;
    size_t count;
    bool invalid;
} OperationState;

static void operation_event(void *context, const ParseOperation *operation)
{
    OperationState *state = context;
    size_t count = sizeof(expected_operations) / sizeof(*expected_operations);
    if (state->count >= count ||
        operation->next_token <= operation->first_token ||
        operation->next_token >= state->tokens->count) {
        state->invalid = true;
        return;
    }
    const ExpectedOperation *expected = &expected_operations[state->count++];
    const Token *first = &state->tokens->tokens[operation->first_token];
    const Token *last = &state->tokens->tokens[operation->next_token - 1];
    size_t length = last->span.end.byte_offset - first->span.start.byte_offset;
    if (operation->operands != expected->operands ||
        length != strlen(expected->text) ||
        memcmp(first->text, expected->text, length) != 0 ||
        operation->span.start.byte_offset != first->span.start.byte_offset ||
        operation->span.end.byte_offset != last->span.end.byte_offset)
        state->invalid = true;
}

static bool operations_test(void)
{
    const char *source = "type T = module "
        "const x := a + b * c - -d div e; "
        "const y := not a not = b and c not in I or x -> y; end T";
    TokenBuffer tokens;
    bool ok = lexer_scan("operations", source, strlen(source), &tokens, NULL);
    OperationState state = {&tokens, 0, false};
    ParseEvents events = {&state, NULL, operation_event};
    ok = ok && parser_program(&tokens, &events, NULL);
    ok = ok && !state.invalid && state.count ==
        sizeof(expected_operations) / sizeof(*expected_operations);
    token_buffer_free(&tokens);
    if (!ok) fputs("FAIL: operator spans, precedence or arity\n", stderr);
    return ok;
}

typedef struct ShapeTest {
    const char *text;
    bool expression, type, variable, procedure;
} ShapeTest;

static size_t shape_tests(size_t *count)
{
    /* Expectations follow the grammar's four distinct syntactic contexts. */
    static const ShapeTest shapes[] = {
        {"a", true, true, true, true},
        {"a.b", true, true, true, true},
        {"a^", true, false, true, false},
        {"a^.b", true, true, true, true},
        {"a()", true, false, false, false},
        {"a().b", false, false, false, false},
        {"a()^", false, false, false, false},
        {"a()(x)", false, false, false, false},
        {"a(1)", true, true, true, true},
        {"a(1, 2)", true, true, false, true},
        {"a(1)(2)", true, false, true, false},
        {"a(1, 2)(3)", true, false, true, false},
        {"a(1)^", true, false, true, false},
        {"a(1)^.T", true, true, true, true},
        {"a(1).T(2)", true, true, true, true},
        {"a(1).T(2, 3)", true, true, false, true},
        {"a(any)", false, true, false, false},
        {"a(unknown)", false, true, false, false},
        {"a(parameter)", false, true, false, false},
        {"a(any, 1)", false, true, false, false},
        {"a(any).b", false, false, false, false},
        {"a(any)^", false, false, false, false},
        {"a(any)(1)", false, false, false, false},
        {"a(1 .. 3)", true, false, false, false},
        {"a(1 .. 3).x", false, false, false, false},
        {"a((red, green))", true, false, false, false},
        {"a((red))", true, true, true, true},
        {"a(T(any))", true, false, false, false},
        {"a(a())", true, true, true, true},
        {"M.a()", false, false, false, false},
        {"M.a(1)", true, true, true, true},
        {"M.a(any)", false, true, false, false},
        {"M.a(1 .. 3)", false, false, false, false},
        {"M.a((red, green))", false, false, false, false},
        {"M.a(T(any))", false, false, false, false},
        {"a(array I of T)", false, false, false, false},
        {"a(^c)", false, false, false, false},
        {"a(record ; end R)", false, false, false, false},
        {"a(1 < 2)", true, true, true, true},
        {"a(not x)", true, true, true, true},
        {"a(1 < 2 .. 3)", false, false, false, false},
        {"a(1 .. 2, 3)", true, false, false, false},
        {"a^(1, 2)", false, false, false, false},
        {"a^(1)", true, false, true, false},
        {"a^.f(1, 2)", true, true, false, true},
        {"((a))", true, false, false, false},
        {"(a)", true, true, false, false},
        {"(a, b)", false, true, false, false},
        {"1 .. 2", false, true, false, false},
        {"-1 .. 2", false, true, false, false},
        {"a + 1", true, false, false, false},
        {"a + 1 .. 2", false, true, false, false},
        {"not a .. b", false, false, false, false}
    };
    static const char *const formats[] = {
        "type Result = module const value := %s; end Result",
        "type Result = %s",
        "type Result = module procedure p = begin %s := 1 end p; end Result",
        "type Result = module procedure p = begin %s end p; end Result"
    };
    size_t failed = 0;
    *count = 0;
    for (size_t i = 0; i < sizeof(shapes) / sizeof(*shapes); i++) {
        bool expected[] = {shapes[i].expression, shapes[i].type,
                           shapes[i].variable, shapes[i].procedure};
        for (size_t j = 0; j < 4; j++) {
            char source[512], name[128];
            snprintf(source, sizeof(source), formats[j], shapes[i].text);
            snprintf(name, sizeof(name), "shape %zu context %zu: %s",
                     i, j, shapes[i].text);
            Test test = {name, source, expected[j]};
            failed += !check(&test);
            (*count)++;
        }
    }
    return failed;
}

static bool nested_calls_test(void)
{
    char source[512] = "type T = module const value := ";
    for (size_t i = 0; i < 32; i++) strcat(source, "f(");
    strcat(source, "x");
    for (size_t i = 0; i < 32; i++) strcat(source, ")");
    strcat(source, "; end T");
    Test test = {"nested calls", source, true};
    return check(&test);
}

static bool nul_literals_test(void)
{
    const char source[] = {'\'', 0, '\'', ' ', '$', 0};
    TokenBuffer tokens;
    bool ok = lexer_scan("nul literals", source, sizeof(source), &tokens, NULL);
    ok = ok && tokens.count == 3 && tokens.tokens[0].kind == TOKEN_STRING &&
        tokens.tokens[0].length == 3 &&
        tokens.tokens[1].kind == TOKEN_CHARACTER && tokens.tokens[1].length == 2;
    token_buffer_free(&tokens);
    if (!ok) fputs("FAIL: embedded NUL in UTF-8 literals\n", stderr);
    return ok;
}

static size_t semicolon_tests(size_t *count)
{
    size_t failures = 0;
    *count = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        if (!cases[i].valid) continue;
        TokenBuffer tokens;
        size_t length = strlen(cases[i].text);
        if (!lexer_scan(cases[i].name, cases[i].text, length, &tokens, NULL)) {
            token_buffer_free(&tokens);
            failures++;
            continue;
        }
        size_t semicolons = 0;
        for (size_t j = 0; j < tokens.count; j++)
            if (token_is(&tokens.tokens[j], ";")) semicolons++;
        size_t variants = semicolons > 1 ? 3 : semicolons;
        for (size_t variant = 0; variant < variants; variant++) {
            char *source = malloc(length + 1);
            if (!source) { failures++; break; }
            memcpy(source, cases[i].text, length + 1);
            size_t ordinal = 0;
            for (size_t j = 0; j < tokens.count; j++) {
                const Token *token = &tokens.tokens[j];
                if (!token_is(token, ";")) continue;
                if (variant == 0 || ordinal % 2 == variant - 1)
                    source[token->span.start.byte_offset] = ' ';
                ordinal++;
            }
            char name[160];
            snprintf(name, sizeof(name), "semicolon variant %zu: %s",
                     variant, cases[i].name);
            Test test = {name, source, true};
            failures += !check(&test);
            (*count)++;
            free(source);
        }
        token_buffer_free(&tokens);
    }
    return failures;
}

static size_t lexical_diagnostic_tests(size_t *count)
{
    static const struct {
        const char *text, *message;
        size_t line, column, errors;
    } tests[] = {
        {"_name", "unexpected source character [Report 3.1]", 1, 1, 1},
        {"12foo", "invalid number suffix [Report 4]", 1, 1, 1},
        {"17_name", "invalid number suffix [Report 4]", 1, 1, 1},
        {"1ABC", "hexadecimal number requires #16 [Report 4]", 1, 1, 1},
        {"0ff#16", "invalid number suffix [Report 4]", 1, 1, 1},
        {"8#8", "invalid octal number [Report 4]", 1, 1, 1},
        {"0A#8", "invalid octal number [Report 4]", 1, 1, 1},
        {"1#3", "expected base suffix #8 or #16 [Report 4]", 1, 1, 2},
        {"a @", "unexpected source character [Report 3.1]", 1, 3, 1},
        {"\n\t@", "unexpected source character [Report 3.1]", 2, 2, 1},
        {"\r@", "unexpected source character [Report 3.1]", 1, 2, 1},
        {"\r\n@", "unexpected source character [Report 3.1]", 2, 1, 1},
        {"'é' @", "unexpected source character [Report 3.1]", 1, 6, 1},
        {"$😀 @", "unexpected source character [Report 3.1]", 1, 7, 1},
        {"{\n", "unterminated comment [Report 3.1]", 1, 1, 1},
        {"'a", "unterminated string literal [Report 4]", 1, 1, 1},
        {"'a\tb'", "tab in string literal requires $T [Report 4]", 1, 3, 1},
        {"'a\nb'", "newline in string literal requires $N [Report 4]", 1, 3, 1},
        {"'a\r\nb'", "newline in string literal requires $N [Report 4]", 1, 3, 1},
        {"$\t", "tab in character literal requires $$T [Report 4]", 1, 2, 1},
        {"$\n", "newline in character literal requires $$N [Report 4]", 1, 2, 1},
        {"$\r\n", "newline in character literal requires $$N [Report 4]", 1, 2, 1},
        {"'$X'", "invalid string character or escape [Report 4]", 1, 2, 1},
        {"'\xc0\xaf'", "invalid string character or escape", 1, 2, 2}
    };
    const char *file = "project with spaces/lexical \"é.euc";
    size_t failures = 0;
    *count = sizeof tests / sizeof *tests;
    for (size_t i = 0; i < *count; i++) {
        FILE *diagnostics = tmpfile();
        if (!diagnostics) { failures++; continue; }
        TokenBuffer tokens;
        bool valid = lexer_scan(file, tests[i].text, strlen(tests[i].text), &tokens, diagnostics);
        char expected[512], actual[512];
        snprintf(expected, sizeof expected, "%s:%zu:%zu: error: %s\n", file,
            tests[i].line, tests[i].column, tests[i].message);
        rewind(diagnostics);
        if (valid || tokens.errors != tests[i].errors ||
            !fgets(actual, sizeof actual, diagnostics) || strcmp(actual, expected)) {
            fprintf(stderr, "FAIL: lexical diagnostic %zu\n", i);
            failures++;
        }
        token_buffer_free(&tokens);
        fclose(diagnostics);
    }
    return failures;
}

int main(void)
{
    size_t failed = !token_test() + !keywords_test() + !operations_test();
    size_t lexical_count;
    failed += lexical_diagnostic_tests(&lexical_count);
    size_t shape_count;
    failed += shape_tests(&shape_count);
    size_t semicolon_count;
    failed += semicolon_tests(&semicolon_count);
    failed += !nested_calls_test();
    failed += !nul_literals_test();
    size_t count = sizeof(cases) / sizeof(*cases);
    for (size_t i = 0; i < count; i++) failed += !check(&cases[i]);
    /* Deep grammar and event frames grow without consuming the C stack. */
    char nested[2200];
    size_t n = 0;
    const char *prefix = "type T = ";
    memcpy(nested, prefix, strlen(prefix));
    n = strlen(prefix);
    for (size_t i = 0; i < 1000; i++) nested[n++] = '(';
    nested[n++] = '1';
    for (size_t i = 0; i < 1000; i++) nested[n++] = ')';
    memcpy(nested + n, " .. 1", 5);
    n += 5;
    nested[n] = 0;
    Test depth = {"deep parenthesized range", nested, true};
    failed += !check(&depth);
    size_t deep_count;
    failed += deep_grammar_tests(&deep_count);
    if (!robustness_tests()) {
        fputs("FAIL: recovery or randomized input\n", stderr);
        failed++;
    }
    printf("%zu frontend tests and 2000 robustness cases, %zu failures\n",
           count + shape_count + semicolon_count + lexical_count + deep_count + 7, failed);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
