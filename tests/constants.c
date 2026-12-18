#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test {
    const char *expression;
    ConstantKind kind;
    uint64_t magnitude;
    bool negative, boolean;
    const char *diagnostic;
} Test;

#define INT(expr, mag, neg) {expr, CONSTANT_INTEGER, mag, neg, false, NULL}
#define BOOL(expr, value) {expr, CONSTANT_BOOLEAN, 0, false, value, NULL}
#define UNKNOWN(expr) {expr, CONSTANT_UNKNOWN, 0, false, false, NULL}
#define CHAR(expr, code) {expr, CONSTANT_CHAR, code, false, false, NULL}
#define STRING(expr, count) {expr, CONSTANT_STRING, count, false, false, NULL}
#define ERROR(expr, message) {expr, CONSTANT_ERROR, 0, false, false, message}

static const Test tests[] = {
    INT("0", 0, false), INT("-0", 0, false), INT("42", 42, false),
    INT("17#8", 15, false), INT("0CAFE#16", 51966, false),
    INT("18446744073709551615", UINT64_MAX, false),
    INT("1777777777777777777777#8", UINT64_MAX, false),
    INT("0FFFFFFFFFFFFFFFF#16", UINT64_MAX, false),
    INT("-9223372036854775808", UINT64_C(9223372036854775808), true),
    INT("-(-9223372036854775808)", UINT64_C(9223372036854775808), false),
    INT("2 + 3 * 4", 14, false), INT("(2 + 3) * 4", 20, false),
    INT("5 - 8", 3, true), INT("-5 + 8", 3, false),
    INT("-5 - 8", 13, true), INT("-5 - (-8)", 3, false),
    INT("-2 * -3", 6, false), INT("-2 * 3", 6, true),
    INT("18446744073709551615 * 0", 0, false),
    INT("-7 div 3", 2, true), INT("7 div (-3)", 2, true),
    INT("-7 div (-3)", 2, false), INT("-7 mod 3", 1, true),
    INT("7 mod (-3)", 1, false), INT("-7 mod (-3)", 1, true),
    INT("-9223372036854775808 div (-1)", UINT64_C(9223372036854775808), false),
    INT("18446744073709551615 - 9223372036854775808", INT64_MAX, false),
    INT("-9223372036854775808 + 18446744073709551615", INT64_MAX, false),
    BOOL("true", true), BOOL("false", false), BOOL("not false", true),
    BOOL("true and false", false), BOOL("false or true", true),
    BOOL("true -> false", false), BOOL("false -> false", true),
    BOOL("-2 < -1", true), BOOL("-2 > -1", false),
    BOOL("2 <= 2", true), BOOL("2 >= 3", false), BOOL("-0 = 0", true),
    BOOL("-1 not = 1", true), BOOL("true = false", false),
    BOOL("true not = false", true),
    BOOL("false and (1 div 0 = 0)", false),
    BOOL("true or (18446744073709551615 + 1 = 0)", true),
    BOOL("false -> (18446744073709551616 = 0)", true),
    STRING("'text'", 4), CHAR("$A", 65), UNKNOWN("1 xor 2"),
    STRING("''", 0), STRING("'é😀'", 2), STRING("'$S$T$N$$$\''", 5),
    CHAR("$é", 233), CHAR("$😀", 0x1f600), CHAR("$$S", 32),
    CHAR("$$T", 9), CHAR("$$N", 10), CHAR("$$$", 36), CHAR("$$'", 39),
    BOOL("$A < $Z", true), BOOL("$é > $A", true), BOOL("$é = $é", true),
    BOOL("'a$Sb' = 'a b'", true), BOOL("'$N' not = '$T'", true),
    INT("stringMaxLength", INT64_MAX, false), INT("StringIndex.first", 0, false),
    INT("StringIndex.last", INT64_MAX, false), INT("String(5).length", 5, false),
    INT("SignedInt.first", UINT64_C(9223372036854775808), true),
    INT("SignedInt.last", INT64_MAX, false),
    INT("UnsignedInt.first", 0, false), INT("UnsignedInt.last", UINT64_MAX, false),
    INT("SignedInt.last + 1", UINT64_C(9223372036854775808), false),
    BOOL("SignedInt.last < UnsignedInt.last", true),
    INT("String(0).length", 0, false),
    INT("String(5).IndexType.first", 1, false),
    INT("String(5).IndexType.last", 5, false),
    INT("String(0).IndexType.last", 0, false),
    INT("String(2).IndexType.last + String(5).IndexType.last", 7, false),
    BOOL("false and (String(-1).IndexType.last = 0)", false),
    ERROR("String(-1).IndexType.last", "String length must be in the range 0..9223372036854775807"),
    ERROR("String(-1).length", "String length must be in the range 0..9223372036854775807"),
    ERROR("String(true).length", "String length must have type Integer"),
    ERROR("String(1, 2).length", "String prototype requires exactly one length argument"),
    BOOL("'é😀' = 'é😀'", true), BOOL("'' = ''", true),
    UNKNOWN("'a' = 'ab'"), UNKNOWN("'a' < 'b'"), UNKNOWN("$A = 'A'"),
    ERROR("'$065'", "numeric character escape requires a machine-dependent module"),
    ERROR("$$065", "numeric character escape requires a machine-dependent module"),
    ERROR("18446744073709551616", "source.euc:2:16: error: integer literal exceeds the 64-bit target range\n"),
    ERROR("2000000000000000000000#8", "integer literal exceeds the 64-bit target range"),
    ERROR("10000000000000000#16", "integer literal exceeds the 64-bit target range"),
    ERROR("1 div 0", "source.euc:2:18: error: division by zero in constant expression [Report 8.1.1]\n"),
    ERROR("1 mod 0", "division by zero in constant expression"),
    ERROR("18446744073709551615 + 1", "source.euc:2:37: error: constant arithmetic exceeds the 64-bit target range\n"),
    ERROR("-9223372036854775808 - 1", "constant arithmetic exceeds the 64-bit target range"),
    ERROR("18446744073709551615 * 2", "constant arithmetic exceeds the 64-bit target range"),
    ERROR("-9223372036854775808 * 2", "constant arithmetic exceeds the 64-bit target range"),
    ERROR("-18446744073709551615", "source.euc:2:16: error: constant arithmetic exceeds the 64-bit target range\n"),
    ERROR("true and (1 div 0 = 0)", "division by zero in constant expression"),
    ERROR("false or (1 div 0 = 0)", "division by zero in constant expression"),
    ERROR("true -> (1 div 0 = 0)", "division by zero in constant expression")
};

static bool check_bytes(const char *source, size_t source_length, const Test *test)
{
    FILE *stream = tmpfile();
    if (!stream) return false;
    TokenBuffer tokens;
    SemanticContext context;
    bool initialized = semantic_init(&context, stream);
    bool scanned = lexer_scan("project with spaces/source.euc", source,
                               source_length, &tokens, stream);
    bool declared = initialized && scanned && semantic_check_declarations(&context, &tokens);
    if (scanned) token_buffer_free(&tokens);
    bool resolved = declared && semantic_resolve_names(&context);
    bool ok = resolved == (test->kind != CONSTANT_ERROR);
    AstNode *value = NULL;
    if (initialized) {
        for (Scope *scope = context.scopes; scope; scope = scope->next_allocated)
            for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next)
                if (!strcmp(symbol->name, "value") && symbol->declaration &&
                    symbol->declaration->kind == AST_CONST_DECL)
                    value = symbol->declaration->as.declaration.value;
    }
    if (resolved) {
        ConstantValue result = value ? constant_evaluate(value, &context.diagnostics) :
            (ConstantValue){0};
        ok = ok && value && result.kind == test->kind &&
            result.magnitude == test->magnitude && result.negative == test->negative &&
            result.boolean == test->boolean;
        /* A cached evaluation must have no new diagnostic side effects. */
        size_t errors = context.diagnostics.errors;
        constant_evaluate(value, &context.diagnostics);
        ok = ok && errors == context.diagnostics.errors;
        constant_classify(value, &context.diagnostics);
        constant_classify(value, &context.diagnostics);
        ok = ok && errors == context.diagnostics.errors;
    }
    if (value && !resolved) {
        size_t errors = context.diagnostics.errors;
        constant_evaluate(value, &context.diagnostics);
        ok = ok && errors == context.diagnostics.errors;
    }
    rewind(stream);
    char output[4096];
    size_t length = fread(output, 1, sizeof(output) - 1, stream);
    output[length] = '\0';
    if (test->diagnostic) ok = ok && strstr(output, test->diagnostic);
    if (!ok) fprintf(stderr, "FAIL: constant expression %s\n%s", test->expression, output);
    if (initialized) semantic_destroy(&context);
    fclose(stream);
    return ok;
}

static bool check(const char *source, const Test *test)
{
    return check_bytes(source, strlen(source), test);
}

static bool properties(const char *source, ConstantClass expected, bool deferred)
{
    FILE *stream = tmpfile();
    if (!stream) return false;
    TokenBuffer tokens;
    SemanticContext context;
    bool initialized = semantic_init(&context, stream);
    bool scanned = lexer_scan("properties.euc", source, strlen(source), &tokens, stream);
    bool ok = initialized && scanned && semantic_check_declarations(&context, &tokens) &&
        semantic_resolve_names(&context);
    AstNode *value = NULL;
    for (Scope *scope = context.scopes; scope; scope = scope->next_allocated)
        for (Symbol *s = scope->symbols; s; s = s->next)
            if (!strcmp(s->name, "value") && s->declaration)
                value = s->declaration->as.declaration.value;
    ConstantClass actual = value ? constant_classify(value, &context.diagnostics) : CONSTANT_CLASS_UNKNOWN;
    ok = ok && value && actual == expected &&
        constant_classify(value, &context.diagnostics) == expected &&
        !context.diagnostics.errors && (context.deferred_bounds != 0) == deferred;
    if (!ok) {
        fprintf(stderr, "FAIL: constant classification: %s\n", source);
        fprintf(stderr, "expected class %d, got %d; deferred bounds: %zu\n",
            expected, actual, context.deferred_bounds);
        rewind(stream);
        for (int c; (c = fgetc(stream)) != EOF;) fputc(c, stderr);
    }
    if (scanned) token_buffer_free(&tokens);
    if (initialized) semantic_destroy(&context);
    fclose(stream);
    return ok;
}

int main(void)
{
    size_t count = 0, failed = 0;
    AstNode active = {.kind = AST_LITERAL, .constant_state = 1};
    Diagnostics active_diagnostics;
    diagnostics_init(&active_diagnostics, NULL);
    ConstantValue active_value = constant_evaluate(&active, &active_diagnostics);
    if (active_value.kind != CONSTANT_UNKNOWN || active.constant_state != 1 || active_diagnostics.errors) {
        fputs("FAIL: active constant evaluation must defer without modifying its caller\n", stderr);
        failed++;
    }
    count++;
    char source[4096];
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        snprintf(source, sizeof(source), "type M = module\nconst value := %s\nend M",
                 tests[i].expression);
        failed += !check(source, &tests[i]);
        count++;
    }
    static const struct { const char *source; Test expected; } programs[] = {
        {"type M = machine dependent module type OctetRange(last: Integer) = 0 .. last "
         "type Hardware = machine dependent record var octet(at 0 bits 0 .. 7): OctetRange(255) end Hardware "
         "const value := Hardware.size end M", INT("machine scalar prototype storage", 1, false)},
        {"type M = module type Bounds(n: Integer) = 0 .. n const value := Bounds(3).size end M",
         INT("instantiated scalar storage", 8, false)},
        {"type M = machine dependent module type Hardware = machine dependent record "
         "var octet(at 0 bits 0 .. 7): 0 .. 255 end Hardware const value := Hardware.size end M",
         INT("manifest machine record extent", 1, false)},
        {"type M = machine dependent module type Hardware = machine dependent record aligned mod 8 "
         "var octet(at 0 bits 0 .. 7): 0 .. 255 end Hardware const value := Hardware.alignment end M",
         INT("manifest machine record alignment", 8, false)},
        {"type M = machine dependent module type Hardware = machine dependent record aligned mod 8 "
         "var octet(at 0 bits 0 .. 7): 0 .. 255 end Hardware const value := Hardware.size end M",
         INT("alignment does not round machine extent", 1, false)},
        {"type M = machine dependent module type Hardware = machine dependent record aligned mod 8 "
         "var octet(at 0 bits 0 .. 7): 0 .. 255 end Hardware type Items = array 1 .. 2 of Hardware "
         "const value := Items.size end M", INT("machine record array stride", 16, false)},
        {"type M = machine dependent module type Hardware = machine dependent record "
         "var data(at 128 bits 0 .. -1): array 1 .. 0 of SignedInt end Hardware "
         "const value := Hardware.size end M", INT("empty machine span has no extent", 0, false)},
        {"type M = machine dependent module type Hardware = machine dependent record "
         "var octet(at Hardware.size bits 0 .. 7): 0 .. 255 end Hardware "
         "const value := Hardware.size end M", ERROR("cyclic machine type use", "incomplete type 'Hardware' may only be used as the object type of a collection")},
        {"type M = module type Holder = module exports (byteCount) var number: SignedInt "
         "const byteCount := size end Holder const value := Holder.byteCount end M",
         INT("private implicit module measure", 8, false)},
        {"type M = module var cells: collection of SignedInt type Link = ^cells "
         "const value := Link.size end M", INT("pointer size", 8, false)},
        {"type M = module var cells: collection of SignedInt var link: ^cells "
         "const value := link.alignment end M", INT("pointer value alignment", 8, false)},
        {"type M = module type Holder = module exports (size) var number: SignedInt end Holder "
         "const value := Holder.size end M", INT("module payload size", 8, false)},
        {"type M = module type Holder = module exports (size) end Holder "
         "const value := Holder.size end M", INT("empty module payload", 0, false)},
        {"type M = module type Box(n: Integer) = module exports (size) "
         "var letters: array 1 .. n of Char end Box type Items = Box(3) "
         "const value := Items.size end M", INT("instantiated module payload", 12, false)},
        {"type M = module type Box = module var number: SignedInt end Box "
         "type Holder = record var child: Box end Holder const value := Holder.size end M",
         INT("logical module component in record", 8, false)},
        {"type M = module type Box = module end Box "
         "type Holder = record var child: Box end Holder const value := Holder.size end M",
         INT("empty module record minimum", 1, false)},
        {"type M = module type Box = module var letters: array 1 .. 3 of Char end Box "
         "type Holder = record var flag: Boolean var child: Box var tail: Char end Holder "
         "const value := Holder.size end M", INT("logical module component padding", 20, false)},
        {"type M = module type Box = module var number: SignedInt end Box "
         "type Holder = record var child: Box end Holder type Rows = array 1 .. 2 of Holder "
         "const value := Rows.size end M", INT("logical module record array stride", 16, false)},
        {"type M = module type TestS = 1 .. Integer.size const value := 1 end M",
         ERROR("Integer has no deferred size", "Integer has no component 'size'")},
        {"type M = module var input: SignedInt := 0 const saved := input "
         "type Box(n: Integer) = module exports (alignment) "
         "var letters: array 1 .. n of Char end Box type Items = Box(saved) "
         "const value := Items.alignment end M", UNKNOWN("dynamic empty module alignment")},
        {"type M = module type Box(n: Integer) = module exports (alignment) "
         "var letters: array 1 .. n of Char end Box type Items = Box(0) "
         "const value := Items.alignment end M", INT("known empty module alignment", 1, false)},
        {"type M = module type Pair = record var left, right: SignedInt end Pair "
         "const value := Pair.size end M", INT("record size", 16, false)},
        {"type M = module type Pair = record var first: Boolean var last: Char end Pair "
         "const value := Pair.alignment end M", INT("record alignment", 4, false)},
        {"type M = module type Empty = record end Empty "
         "const value := Empty.size end M", INT("empty record size", 1, false)},
        {"type M = module type Pair = record var left, right: SignedInt end Pair "
         "type Items = array 1 .. 3 of Pair const value := Items.size end M",
         INT("array of records size", 48, false)},
        {"type M = module type Box(n: Integer) = record var letters: array 1 .. n of Char end Box "
         "const value := Box(3).size end M", INT("instantiated record size", 12, false)},
        {"type M = module type Choice(tag: Boolean) = record case tag of "
         "true => var number: SignedInt end true false => var letter: Char end false end case end Choice "
         "const value := Choice(false).size end M", INT("selected record size", 4, false)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS() = TestS(10 .. 5) end M", BOOL("set empty intervals", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := (TestS(-5, 0 .. 65) + TestS(130)) = TestS(-5, 0 .. 65, 130) end M", BOOL("set union", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(all) - TestS(0 .. 130) = TestS(-5 .. -1) end M", BOOL("set difference", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(-5, 1, 65) * TestS(0 .. 130) = TestS(1, 65) end M", BOOL("set intersection", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(1, 65) xor TestS(65, 130) = TestS(1, 130) end M", BOOL("set xor", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(1, 65) <= TestS(all) end M", BOOL("set inclusion", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(1) >= TestS(1, 2) end M", BOOL("set inclusion false", false)},
        {"type M = module type TestS = set of -5 .. 130 const value := TestS(1) not = TestS(2) end M", BOOL("set inequality", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := 65 in TestS(0 .. 65) end M", BOOL("set membership", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := 131 not in TestS(all) end M", BOOL("set outside membership", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := UnsignedInt.last in TestS(all) end M", BOOL("set unsigned outside", false)},
        {"type M = module type TestS = set of Boolean const value := TestS(Boolean) = TestS(false, true) end M", BOOL("set Boolean domain", true)},
        {"type M = module type TestE = (red, green, blue) type TestS = set of TestE const value := TestS(TestE) = TestS(red .. blue) end M", BOOL("set enum domain", true)},
        {"type M = module type TestS(n: Integer) = set of 1 .. n type TestT = TestS(129) const value := TestT(all) = TestT(1 .. 129) end M", BOOL("set prototype constant", true)},
        {"type M = module type TestS = set of -5 .. 130 const a := TestS(0 .. 64) const b := a const value := b = TestS(0 .. 64) end M", BOOL("set constant alias", true)},
        {"type M = module type TestS = set of -5 .. 130 const value := false and (0 in TestS(1000)) end M", BOOL("set lazy invalid constructor", false)},
        {"type M = module type TestP = record var x, y: SignedInt end TestP "
         "type TestR = record var inner: TestP end TestR const r: TestR := ((21, 42)) const value := r.inner.y end M",
         INT("nested record field projection", 42, false)},
        {"type M = module type TestP = record var x: SignedInt end TestP "
         "type TestR = record var inner: TestP end TestR const r: TestR := ((42)) const value := r.inner.x end M",
         INT("nested record singleton projection", 42, false)},
        {"type M = module type TestP = record var x, y: SignedInt end TestP "
         "type TestR = record var inner: TestP end TestR const p: TestP := (21, 42) const r: TestR := (p) "
         "const value := r.inner.y end M", INT("named nested record component", 42, false)},
        {"type M = module type TestP = record var x: SignedInt end TestP type TestQ = record var x: SignedInt end TestQ "
         "type TestR = record var inner: TestP end TestR const q: TestQ := (42) const r: TestR := (q) "
         "const value := r.inner.x end M", INT("structural named nested component", 42, false)},
        {"type M = module type TestP = record var x: SignedInt end TestP type TestA = record var inner: TestP end TestA "
         "type TestB = record var inner: TestP end TestB const a: TestA := ((42)) const b: TestB := (a) "
         "const value := b.inner.x end M", INT("parenthesized structural record copy", 42, false)},
        {"type M = module type TestP = record var x: SignedInt end TestP "
         "type TestR = record var data: array 1 .. 1 of TestP end TestR const r: TestR := (((42))) "
         "const value := r.data(1).x end M", INT("nested singleton record array projection", 42, false)},
        {"type M = module type TestP = record var x: SignedInt end TestP "
         "type TestR = record var inner: TestP end TestR var r: TestR const saved := r "
         "const value := saved.inner.x end M", UNKNOWN("nested record snapshot stays runtime")},
        {"type M = module type TestR = record var data: array 1 .. 2 of SignedInt end TestR "
         "const r: TestR := ((21, 42)) const value := r.data(2) end M", INT("record array component", 42, false)},
        {"type M = module type TestR = record var data: array 1 .. 1 of SignedInt end TestR "
         "const r: TestR := ((42)) const value := r.data(1) end M", INT("record singleton array component", 42, false)},
        {"type M = module type TestR = record var data: array 1 .. 1 of array 1 .. 1 of SignedInt end TestR "
         "const r: TestR := (((42))) const value := r.data(1)(1) end M", INT("record nested singleton array", 42, false)},
        {"type M = module type TestR = record var data: array 1 .. 2 of SignedInt end TestR "
         "const a: array 1 .. 1 of TestR := (((21, 42))) const value := a(1).data(2) end M",
         INT("array record array projection", 42, false)},
        {"type M = module type TestR = record var data: array 1 .. 2 of SignedInt end TestR "
         "const r: TestR := ((21, 42)) const saved := r.data const value := saved(2) end M",
         INT("record array component alias", 42, false)},
        {"type M = module type TestR = record var data: array 1 .. 1 of SignedInt end TestR "
         "var r: TestR const saved := r.data const value := saved(1) end M", UNKNOWN("runtime record array component")},
        {"type M = module type TestR = record var x, y: SignedInt end TestR "
         "const r: TestR := (21, 42) const value := r.y end M", INT("record field projection", 42, false)},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const r: TestR := (42) const alias := r const value := alias.x end M", INT("singleton record alias", 42, false)},
        {"type M = module type TestR = record const tag := 21 var x: SignedInt end TestR "
         "const r: TestR := (21, 42) const value := r.x end M", INT("record constant component offset", 42, false)},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const a: array 1 .. 2 of TestR := ((21), (42)) const value := a(2).x end M",
         INT("array singleton record field", 42, false)},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const a: array 1 .. 1 of TestR := ((42)) const value := a(1).x end M",
         INT("singleton array singleton record", 42, false)},
        {"type M = module type TestR = record var x, y: SignedInt end TestR "
         "const a: array 1 .. 1 of array 1 .. 1 of TestR := (((21, 42))) const value := a(1)(1).y end M",
         INT("nested array record field", 42, false)},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const r: TestR := (42) const a: array 1 .. 1 of TestR := (r) const value := a(1).x end M",
         INT("array named record initializer", 42, false)},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "var r: TestR const saved := r const value := saved.x end M", UNKNOWN("record runtime snapshot")},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const a: array 1 .. 1 of TestR := ((42)) var i: SignedInt const value := a(i).x end M",
         UNKNOWN("record runtime index")},
        {"type M = module type TestR = record var x: SignedInt end TestR "
         "const a: array 1 .. 1 of TestR := ((42)) const value := a(2).x end M",
         ERROR("record array invalid index", "constant array index is outside the declared bounds")},
        {"type M = module type TestR = record var x, y: SignedInt end TestR "
         "const r: TestR := (42) const value := r.y end M",
         ERROR("record invalid component count", "record constant component count does not match its field count")},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42)) "
         "const value := a(2)(2) end M", INT("nested manifest selection", 42, false)},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42)) "
         "const row := a(2) const alias := row const value := alias(2) end M", INT("selected row aliases", 42, false)},
        {"type M = module type RowKind = array 1 .. 2 of SignedInt type Matrix = array Boolean of RowKind "
         "const row: RowKind := (21, 42) const a: Matrix := (row, row) const value := a(true)(2) end M",
         INT("nested named row selection", 42, false)},
        {"type M = module type RowKind = array 1 .. 2 of SignedInt const row: RowKind := (21, 42) "
         "const a: array 1 .. 1 of RowKind := (row) const value := a(1)(2) end M",
         INT("singleton named row selection", 42, false)},
        {"type M = module const a: array 1 .. 2 of array 1 .. 1 of SignedInt := ((21), (42)) "
         "const value := a(2)(1) end M", INT("singleton sibling rows", 42, false)},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of SignedInt := ((42)) "
         "const value := a(1)(1) end M", INT("nested singleton selection", 42, false)},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of array 1 .. 1 of SignedInt := (((42))) "
         "const value := a(1)(1)(1) end M", INT("three singleton dimensions", 42, false)},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of SignedInt := ((42)) "
         "const value := a(1) end M", UNKNOWN("selected row remains aggregate")},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42)) "
         "const value := a(2) end M", UNKNOWN("multiple element row remains aggregate")},
        {"type M = module var a: array 1 .. 2 of array 1 .. 2 of SignedInt "
         "const value := a(2)(2) end M", UNKNOWN("nested variable selection")},
        {"type M = module var a: array 1 .. 2 of array 1 .. 2 of SignedInt const saved := a "
         "const value := saved(2)(2) end M", UNKNOWN("nested runtime snapshot")},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42)) "
         "var i: SignedInt const value := a(i)(2) end M", UNKNOWN("runtime outer index")},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42)) "
         "var i: SignedInt const value := a(2)(i) end M", UNKNOWN("runtime inner index")},
        {"type M = module const a: array 1 .. 2 of array 3 .. 4 of SignedInt := ((7, 14), (21, 42)) "
         "const value := a(2)(5) end M", ERROR("constant inner bound", "constant array index is outside the declared bounds")},
        {"type M = module const a: array 1 .. 2 of array 3 .. 4 of SignedInt := ((7, 14), (21, 42)) "
         "const value := a(3)(4) end M", ERROR("constant outer bound", "constant array index is outside the declared bounds")},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of SignedInt := ((42)) "
         "const value := false and (a(2)(2) = 0) end M", BOOL("lazy nested selection", false)},
        {"type M = module const a: array 1 .. 2 of array 1 .. 2 of SignedInt := ((7, 14), (21, 42, 63)) "
         "const value := a(2)(2) end M", ERROR("nested initializer count", "array constant component count does not match its index domain")},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of SignedInt := ((a(1)(1))) "
         "const value := a(1)(1) end M", ERROR("nested cyclic selection", "cyclic constant value dependency")},
        {"type M = module type RowKind = array 1 .. 2 of SignedInt const row: RowKind := (21, 42) "
         "const a: array 1 .. 1 of array 1 .. 1 of RowKind := ((row)) const value := a(1)(1)(2) end M",
         INT("multiple singleton wrappers around a named row", 42, false)},
        {"type M = module type TestE = (red, blue) const a: array Boolean of array TestE of Char "
         ":= (($A, $B), ($C, $😀)) const value := a(true)(blue) end M",
         CHAR("nested Boolean enum and Unicode components", 0x1f600)},
        {"type M = module const a: array 1 .. 1 of array 18446744073709551614 .. 18446744073709551615 "
         "of UnsignedInt := ((21, UnsignedInt.last)) const value := a(1)(UnsignedInt.last) end M",
         INT("nested native unsigned endpoints", UINT64_MAX, false)},
        {"type M = module const a: array $퟿ .. $ of array 1 .. 2 of SignedInt "
         ":= ((7, 14), (21, 42)) const value := a($)(2) end M",
         INT("nested Unicode surrogate gap", 42, false)},
        {"type M = module type Vector(n: Integer) = array 1 .. n of SignedInt "
         "const a: Vector(3) := (7, 14, 21) const value := a(3) end M",
         INT("instantiated array constant", 21, false)},
        {"type M = module type Vector(n: Integer) = array 1 .. n of SignedInt "
         "const a: Vector(2) := (21, 42) const b: Vector(3) := (7, 14, 21) "
         "const value := a(2) + b(3) end M", INT("independent prototype applications", 63, false)},
        {"type M = module type RowKind(n: Integer) = array 1 .. n of SignedInt "
         "type Matrix(rows, columns: Integer) = array 1 .. rows of RowKind(columns) "
         "const a: Matrix(2, 2) := ((7, 14), (21, 42)) const value := a(2)(2) end M",
         INT("nested instantiated array constant", 42, false)},
        {"type M = module type Vector(n: Integer) = array 1 .. n of SignedInt "
         "type Extended(n: Integer) = Vector(n + 1) const a: Extended(2) := (7, 14, 21) "
         "const value := a(3) end M", INT("instantiated array alias substitution", 21, false)},
        {"type M = module type Small(n: Integer) = 0 .. n "
         "type TestA(n: Integer) = array Small(n) of SignedInt const a: TestA(1) := (21, 42) "
         "const value := a(1) end M", INT("instantiated scalar index domain", 42, false)},
        {"type M = module var n: SignedInt const lower := n "
         "const a: array 1 .. 1 of array lower .. lower of SignedInt := ((42)) const value := a(1)(1) end M",
         UNKNOWN("nested nonmanifest domain")},
        {"type M = module var n: SignedInt const lower := n "
         "const a: array lower .. (lower + 1) of SignedInt := (21, 42) const value := a(1) end M",
         UNKNOWN("nonmanifest array domain")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) const value := a(2) end M",
         INT("manifest array component", 42, false)},
        {"type M = module const a: array -2 .. -1 of SignedInt := (-21, 42) const value := a(-2) end M",
         INT("negative array index", 21, true)},
        {"type M = module type TestA = array 5 .. 5 of SignedInt type TestB = TestA "
         "const a: TestB := (42) const value := a(5) end M", INT("singleton array component", 42, false)},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) "
         "const b := a const c := b const value := c(1) + c(2) end M", INT("array aliases", 63, false)},
        {"type M = module const a: array Boolean of SignedInt := (21, 42) const value := a(true) end M",
         INT("Boolean array index", 42, false)},
        {"type M = module type TestE = (red, blue) const a: array TestE of SignedInt := (21, 42) "
         "const value := a(blue) end M", INT("enum array index", 42, false)},
        {"type M = module const a: array $é .. $ê of Char := ($A, $😀) const value := a($ê) end M",
         CHAR("Unicode array component", 0x1f600)},
        {"type M = module const a: array $퟿ .. $ of SignedInt := (21, 42) "
         "const value := a($) end M", INT("Unicode scalar index gap", 42, false)},
        {"type M = module const a: array 18446744073709551614 .. 18446744073709551615 of SignedInt := (21, 42) "
         "const value := a(UnsignedInt.last) end M", INT("unsigned array index", 42, false)},
        {"type M = module const a: array SignedInt.first .. (SignedInt.first + 1) of SignedInt := (21, 42) "
         "const value := a(SignedInt.first) end M", INT("minimum signed array index", 21, false)},
        {"type M = module const a: array 1 .. 2 of Boolean := (true, false) "
         "const value := a(1) and not a(2) end M", BOOL("Boolean array components", true)},
        {"type M = module type TestE = (red, blue) const a: array 1 .. 2 of TestE := (blue, red) "
         "const value := a(1) = blue end M", BOOL("enum array components", true)},
        {"type M = module var a: array 1 .. 2 of SignedInt const value := a(1) end M",
         UNKNOWN("variable array component")},
        {"type M = module var a: array 1 .. 2 of SignedInt const b := a const value := b(1) end M",
         UNKNOWN("array runtime snapshot")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) var i: SignedInt "
         "const value := a(i) end M", UNKNOWN("variable array index")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) const value := a(0) end M",
         ERROR("constant array lower bound", "constant array index is outside the declared bounds")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) const value := a(3) end M",
         ERROR("constant array upper bound", "constant array index is outside the declared bounds")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42, 63) const value := a(1) end M",
         ERROR("array initializer count", "array constant component count does not match its index domain")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 1 div 0) const value := a(1) end M",
         ERROR("unused erroneous array component", "division by zero in constant expression")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (a(1), 42) const value := a(1) end M",
         ERROR("cyclic array component", "cyclic constant value dependency")},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) "
         "const value := false and (a(3) = 0) end M", BOOL("lazy array selection", false)},
        {"type M = module const a := 7 const b := a * 3 const value := b - a end M",
         INT("constant aliases", 14, false)},
        {"type M = module const n := 7 procedure p = imports (n) "
         "begin const value := n * 3 end p end M",
         INT("imported constant identity", 21, false)},
        {"type M = module const localTruth := 7 const value := localTruth + 1 end M",
         INT("ordinary named Integer constant", 8, false)},
        {"type M = module var x: Boolean const value := x and (1 div 0 = 0) end M",
         UNKNOWN("runtime short circuit")},
        {"type M = module procedure p(n: Integer) = begin const value := n + 1 end p end M",
         UNKNOWN("constant formal")},
        {"type M = module var x: SignedInt const a := x const value := a + 1 end M",
         UNKNOWN("runtime constant")},
        {"type M = module const value := value + 1 end M",
         ERROR("self dependency", "cyclic constant value dependency")},
        {"type M = module const bad := 1 div 0 const value := false and (bad = 0) end M",
         ERROR("separately declared bad constant", "division by zero in constant expression")},
        {"type M = module type Empty = 3 .. 1 const value := 1 end M",
         INT("empty subrange", 1, false)},
        {"type M = module type TestE = (red, green, blue) const value := TestE.blue > red end M",
         BOOL("enum ordinal comparison", true)},
        {"type M = module type TestE = (red, blue) const c := TestE.blue const value := c = blue end M",
         BOOL("enum constant identity", true)},
        {"type M = module type TestE = (a, b) type TestF = (c, d) const value := a = c end M",
         UNKNOWN("distinct enum identities")},
        {"type M = machine dependent module const value := $$000 end M", CHAR("numeric NUL character", 0)},
        {"type M = machine dependent module const value := $$999 end M", CHAR("numeric Unicode character", 999)},
        {"type M = machine dependent module const value := '$065$233' end M", STRING("numeric string characters", 2)},
        {"type M = machine dependent module const value := 'a$000b' not = 'a$000c' end M",
         BOOL("embedded NUL comparison", true)},
        {"type M = machine dependent module const s := '$233' const value := s = 'é' end M",
         BOOL("numeric and UTF-8 string equality", true)},
        {"type M = machine dependent module const value := $$233 = $é end M",
         BOOL("numeric and UTF-8 Char equality", true)},
        {"type M = module var text: String(4) const value := text.length end M",
         INT("declared String length", 4, false)},
        {"type M = module const text := 'é😀' const value := text.length end M",
         INT("inferred Unicode String length", 2, false)},
        {"type M = module const text := 'é😀' const value := text.IndexType.last end M",
         INT("inferred String index bound", 2, false)},
        {"type M = module type TextKind = String(7) var text: TextKind const value := text.IndexType.last end M",
         INT("aliased String index bound", 7, false)},
        {"type M = module type TestA = array -2 .. 3 of SignedInt const value := TestA.IndexType.first end M",
         INT("direct array index lower bound", 2, true)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "const value := TestV(5).IndexType.last end M", INT("prototype array upper bound", 5, false)},
        {"type M = module type TestV(n: Integer) = array -n .. n of SignedInt "
         "const value := TestV(5).IndexType.first end M", INT("prototype array lower bound", 5, true)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "const value := TestV(2).IndexType.last + TestV(5).IndexType.last end M",
         INT("independent prototype array applications", 7, false)},
        {"type M = module type TestV(a, b: Integer) = array a .. b of SignedInt "
         "const value := TestV(-2, 5).IndexType.first + TestV(3, 7).IndexType.last end M",
         INT("grouped prototype parameters", 5, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestW(k: Integer) = TestV(k + 1) "
         "const value := TestW(4).n end M", INT("inner alias public argument", 5, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestW(k: Integer) = TestV(k + 1) "
         "const value := TestW(4).k end M", INT("outer alias public argument", 4, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestW(k: Integer) = TestV(k + 1) type TestX(j: Integer) = TestW(j + 2) "
         "const value := TestX(4).n end M", INT("nested alias public argument", 7, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestW(n: Integer) = TestV(n + 1) "
         "const value := TestW(4).IndexType.last end M", INT("prototype alias environment", 5, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestW(n: Integer) = TestV(n + 1) type TestA = TestW(6) var a: TestA "
         "const value := a.IndexType.last end M", INT("declared prototype array receiver", 7, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "const value := TestV(3).IndexType.last end M", INT("computed prototype bound", 4, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "const value := TestV(0).IndexType.last end M", ERROR("projected division", "division by zero")},
        {"type M = module type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "const value := false and (TestV(0).IndexType.last = 0) end M",
         BOOL("unused prototype array bound", false)},
        {"type M = module type TextKind(n: Integer) = String(n) "
         "const value := TextKind(7).IndexType.last end M", INT("String prototype alias bound", 7, false)},
        {"type M = module type TextKind(n: Integer) = String(n) "
         "const value := TextKind(-1).IndexType.last end M",
         ERROR("String alias profile", "String length must be in the range")},
        {"type M = module type TextKind(n: Integer) = String(n) "
         "const value := false and (TextKind(-1).IndexType.last = 0) end M",
         BOOL("unused String alias profile", false)},
        {"type M = module type TestV(a, n: Integer) = array a .. n of SignedInt "
         "const value := TestV(1).IndexType.last end M",
         ERROR("missing projected actual", "too few actual parameters for prototype 'TestV'")},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "const value := TestV(1, 2).IndexType.last end M",
         ERROR("extra projected actual", "too many actual parameters for prototype 'TestV'")},
        {"type M = module type TestV(n: Integer) = array $A .. $Z of SignedInt "
         "const value := TestV(3).IndexType.last = $Z end M", BOOL("Char prototype index", true)},
        {"type M = module type TestV(n: Integer) = array (red, blue) of SignedInt "
         "const value := TestV(3).IndexType.first = TestV(7).IndexType.first end M",
         BOOL("prototype enum index identity", true)},
        {"type M = module type Limits = record const max := 7 end Limits "
         "type TestV(n: Integer) = array 1 .. (Limits.max + n) of SignedInt "
         "const value := TestV(3).IndexType.last end M", INT("selected projected bound", 10, false)},
        {"type M = module type TestE = (red, blue) type TestA = array TestE of SignedInt "
         "const value := TestA.IndexType.last = blue end M", BOOL("enum array index bound", true)},
        {"type M = module type Bounds(n: Integer) = -n .. n "
         "const value := Bounds(5).first end M", INT("scalar prototype lower bound", 5, true)},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "const value := Bounds(2).last + Bounds(5).last end M",
         INT("independent scalar applications", 7, false)},
        {"type M = module type Bounds(n: Integer) = -n .. n "
         "type TestV(n: Integer) = array Bounds(n + 1) of SignedInt "
         "const value := TestV(5).IndexType.first end M", INT("dependent scalar index lower bound", 6, true)},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "type TestV(n: Integer) = array Bounds(n + 1) of SignedInt "
         "const value := TestV(2).IndexType.last + TestV(5).IndexType.last end M",
         INT("independent dependent index applications", 9, false)},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "type TestV = array Bounds(7) of SignedInt "
         "const value := TestV.IndexType.last end M", INT("direct array scalar prototype index", 7, false)},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "type Alias(n: Integer) = Bounds(n + 2) "
         "type TestV(n: Integer) = array Alias(n + 1) of SignedInt var v: TestV(4) "
         "const value := v.IndexType.last end M", INT("scalar and array alias environments", 7, false)},
        {"type M = module type Bounds(n: Integer) = 1 .. (12 div n) "
         "type TestV(n: Integer) = array Bounds(n) of SignedInt "
         "const value := TestV(0).IndexType.last end M", ERROR("dependent index division", "division by zero")},
        {"type M = module type Bounds(n: Integer) = 1 .. (12 div n) "
         "type TestV(n: Integer) = array Bounds(n) of SignedInt "
         "const value := false and (TestV(0).IndexType.last = 0) end M",
         BOOL("unused dependent index bound", false)},
        {"type M = module type Letters(c: Char) = $A .. c "
         "const value := Letters($Z).last = $Z end M", BOOL("Char scalar prototype", true)},
        {"type M = module type Colors(n: Integer) = (red, blue) "
         "const value := Colors(1).first = Colors(2).first end M", BOOL("scalar enum identity", true)},
        {"type M = module type Bounds(a, b: Integer) = a .. b "
         "const value := Bounds(1).last end M",
         ERROR("missing scalar actual", "parameter 'b' requires an actual value")},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "const value := Bounds(1, 2).last end M",
         ERROR("extra scalar actual", "too many actual parameters for prototype 'Bounds'")},
        {"type M = module type Bounds(n: Integer) = 1 .. n var x: Bounds(7) "
         "const value := x.last end M", INT("declared scalar receiver", 7, false)},
        {"type M = module type TestS = SignedInt var x: TestS const value := x.first end M",
         INT("aliased standard signed receiver", UINT64_C(9223372036854775808), true)},
        {"type M = module type TestV = array UnsignedInt of SignedInt "
         "const value := TestV.IndexType.last end M", INT("standard unsigned array index", UINT64_MAX, false)},
        {"type M = module type LocalRange = 1 .. 2 const value := LocalRange.last end M",
         INT("local named range bounds", 2, false)},
        {"type M = module procedure p = begin const value := UnsignedInt.last end p end M",
         INT("pervasive standard range", UINT64_MAX, false)},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type Bounds(n: Integer) = TestV(n).IndexType "
         "const value := Bounds(2).last + Bounds(5).last end M",
         INT("scalar prototype of projected index", 7, false)},
        {"type M = module const text := '' const value := text.length end M",
         INT("empty inferred String length", 0, false)},
        {"type M = module type TextKind = String(7) type Alias = TextKind var text: Alias "
         "const value := text.length end M", INT("aliased String length", 7, false)},
        {"type M = module procedure p(n: Integer, readonly text: String(n)) = "
         "begin const value := text.length end p end M", UNKNOWN("dependent String length")},
        {"type M = module procedure p(length: Integer, readonly text: String(length)) = "
         "begin const value := text.length end p end M", UNKNOWN("formal named length")},
        {"type M = module const localMaximum := 2 var text: String(3) "
         "const value := text.length end M", INT("canonical maximum uses predefined profile", 3, false)},
        {"type M = module type LocalChar = Boolean var text: String(3) "
         "const value := text.length end M", INT("canonical Char uses predefined profile", 3, false)},
        {"type M = module type LocalString(n: Integer) = array 1 .. n of SignedInt "
         "var text: LocalString(3) const value := 1 end M", INT("local String prototype", 1, false)},
        {"type M = module procedure p = begin var text: String(2) "
         "const value := text.length end p end M", INT("pervasive String", 2, false)},
        {"type M = machine dependent module procedure p = begin const value := '$000' end p end M",
         STRING("routine in machine-dependent module", 1)},
        {"type M = machine dependent module type TestN = module const value := '$000' end TestN end M",
         ERROR("nested nonmachine module", "numeric character escape requires a machine-dependent module")},
        {"type M = machine dependent module type TestN = machine dependent module const value := '$000' end TestN end M",
         STRING("nested machine-dependent module", 1)},
        {"type M = module type TestN = machine dependent module end TestN const value := 1 end M",
         ERROR("machine module in regular module", "machine-dependent module declaration requires a machine-dependent enclosing module")},
        {"type M = module const value := ('é$065') end M",
         ERROR("grouped escape position", "source.euc:1:36: error: numeric character escape requires a machine-dependent module [Report 6.2.3.3]\n")},
        {"type M = module\nconst value := ('$065') end M",
         ERROR("multiline escape position", "source.euc:2:18: error: numeric character escape requires a machine-dependent module [Report 6.2.3.3]\n")},
        {"type M = module const value := false and ('$000' = '$000') end M",
         ERROR("short-circuit numeric escape", "numeric character escape requires a machine-dependent module")},
        {"type M = machine dependent module type TestR(tag: Char) = record case tag of "
         "$$000 .. $\xF4\x8F\xBF\xBF => var x: SignedInt end $$000 "
         "end case end TestR var data: TestR(any) const value := 1 end M",
         INT("full Unicode Char coverage", 1, false)},
        {"type M = machine dependent module type TestR(tag: Char) = record case tag of "
         "$$000 .. $\xED\x9F\xBF => var x: SignedInt end $$000 "
         "$\xEE\x80\x80 .. $\xF4\x8F\xBF\xBF => var y: SignedInt end $\xEE\x80\x80 "
         "end case end TestR var data: TestR(any) const value := 1 end M",
         INT("Char coverage skips surrogates", 1, false)}
    };
    for (size_t i = 0; i < sizeof(programs) / sizeof(*programs); i++) {
        failed += !check(programs[i].source, &programs[i].expected);
        count++;
    }
    const char *string_types[] = {"String", "TextKind", "TextAlias"};
    const char *string_queries[] = {"length", "IndexType.last"};
    const char *invalid_lengths[] = {"-1", "18446744073709551615"};
    const char *guards[] = {"false and", "true or", "false ->"};
    for (size_t t = 0; t < sizeof(string_types) / sizeof(*string_types); t++)
        for (size_t q = 0; q < sizeof(string_queries) / sizeof(*string_queries); q++)
            for (size_t n = 0; n < sizeof(invalid_lengths) / sizeof(*invalid_lengths); n++)
                for (size_t g = 0; g < sizeof(guards) / sizeof(*guards); g++) {
                    snprintf(source, sizeof(source), "type M = module "
                        "type TextKind(n: Integer) = String(n) type TextAlias(n: Integer) = TextKind(n) "
                        "const value := %s (%s(%s).%s = 0) end M",
                        guards[g], string_types[t], invalid_lengths[n], string_queries[q]);
                    Test expected = BOOL(source, g != 0);
                    failed += !check(source, &expected);
                    count++;
                }
    /* A written constant is still evaluated even when nobody refers to it. */
    for (size_t t = 0; t < sizeof(string_types) / sizeof(*string_types); t++) {
        snprintf(source, sizeof(source), "type M = module "
            "type TextKind(n: Integer) = String(n) type TextAlias(n: Integer) = TextKind(n) "
            "const unused := %s(-1).length const value := false end M", string_types[t]);
        Test expected = ERROR(source, "String length must be in the range");
        failed += !check(source, &expected);
        count++;
    }
    size_t terms = 10000;
    char *large = malloc(terms * 4 + 100);
    if (!large) return EXIT_FAILURE;
    size_t length = (size_t)sprintf(large, "type M = module const value := 0");
    for (size_t i = 0; i < terms; i++) length += (size_t)sprintf(large + length, " + 1");
    strcpy(large + length, " end M");
    Test deep = INT("deep expression", 10000, false);
    failed += !check(large, &deep);
    count++;
    free(large);
    size_t aliases = 1000;
    large = malloc(aliases * 60 + 100);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large, "type M = module const c0 := 0 ");
    for (size_t i = 1; i <= aliases; i++)
        length += (size_t)sprintf(large + length, "const c%zu := c%zu + 1 ", i, i - 1);
    sprintf(large + length, "const value := c%zu end M", aliases);
    Test chain = INT("long dependency chain", 1000, false);
    failed += !check(large, &chain);
    count++;
    free(large);
    static const struct { const char *source; ConstantClass expected; bool deferred; } classes[] = {
        {"type M = machine dependent module type Hardware = machine dependent record "
         "var octet(at 0 bits 0 .. 7): 0 .. 255 end Hardware const value := Hardware.size end M",
         CONSTANT_CLASS_MANIFEST, false},
        {"type M = machine dependent module var input: SignedInt const lastBit := input "
         "type Hardware = machine dependent record var octet(at 0 bits 0 .. lastBit): 0 .. 255 end Hardware "
         "const value := Hardware.alignment end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module var cells: collection of SignedInt type Link = ^cells "
         "const value := Link.size end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module var cells: collection of SignedInt type Links = array 1 .. 3 of ^cells "
         "const value := Links.size end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module type Holder = module exports (size) var number: SignedInt end Holder "
         "const value := Holder.size end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type Box(n: Integer) = module exports (size) "
         "var letters: array 1 .. n of Char const bytes := size + alignment end Box "
         "type Holder = Box(3) const value := Holder.size end M", CONSTANT_CLASS_MANIFEST, true},
        {"type M = module var input: SignedInt const saved := input "
         "type Box(n: Integer) = module exports (size) var letters: array 1 .. n of Char "
         "const bytes := size end Box type Holder = Box(saved) "
         "const value := Holder.size end M", CONSTANT_CLASS_FIXED, true},
        {"type M = module type TestS = set of 0 .. 129 var input: SignedInt const last := input "
         "type TestR = 0 .. last const value := TestS(TestR) end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module type TestS = set of Boolean const value := TestS(all) end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestS = set of 0 .. 129 const value := TestS(1, 64 .. 129) end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestS = set of 0 .. 129 var n: SignedInt const value := TestS(n) end M", CONSTANT_CLASS_VARIABLE, false},
        {"type M = module type TestS = set of 0 .. 129 var n: SignedInt const saved := n const value := TestS(saved) end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module var n: SignedInt const lower := n "
         "const a: array lower .. (lower + 1) of SignedInt := (21, 42) const value := a(1) end M",
         CONSTANT_CLASS_FIXED, false},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) const value := a(1) end M",
         CONSTANT_CLASS_MANIFEST, false},
        {"type M = module var a: array 1 .. 2 of SignedInt const value := a(1) end M",
         CONSTANT_CLASS_VARIABLE, false},
        {"type M = module var a: array 1 .. 2 of SignedInt const saved := a const value := saved(1) end M",
         CONSTANT_CLASS_FIXED, false},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) var i: SignedInt const value := a(i) end M",
         CONSTANT_CLASS_VARIABLE, false},
        {"type M = module const a: array 1 .. 2 of SignedInt := (21, 42) "
         "type TestA = array 1 .. 2 of 0 .. a(1) const value := 1 end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module const a: array 1 .. 1 of array 1 .. 1 of SignedInt := ((42)) "
         "const value := a(1)(1) end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module var a: array 1 .. 1 of array 1 .. 1 of SignedInt "
         "const value := a(1)(1) end M", CONSTANT_CLASS_VARIABLE, false},
        {"type M = module var a: array 1 .. 1 of array 1 .. 1 of SignedInt const saved := a "
         "const value := saved(1)(1) end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module var n: SignedInt const lower := n "
         "const a: array 1 .. 1 of array lower .. lower of SignedInt := ((42)) "
         "const value := a(1)(1) end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module const value := 2 + 3 end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module const value := 'abc' end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module const value := $A end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestE = (red, blue) const value := red end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestE = (red, blue) const value := TestE.blue end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module var n: SignedInt const value := n end M", CONSTANT_CLASS_VARIABLE, false},
        {"type M = module var n: SignedInt const copy := n const value := copy end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module procedure p(n: Integer) = begin const value := n + 1 end p end M",
         CONSTANT_CLASS_FIXED, false},
        {"type M = module procedure p(readonly n: SignedInt) = begin const value := n end p end M",
         CONSTANT_CLASS_VARIABLE, false},
        {"type M = module function f(x: Integer) returns r: SignedInt = begin return (x) end f "
         "const value := f(2) end M", CONSTANT_CLASS_FIXED, false},
        {"type M = module var n: SignedInt function f returns r: SignedInt = imports (n) "
         "begin return (n) end f const value := f end M", CONSTANT_CLASS_VARIABLE, false},
        {"type M = module var n: SignedInt const value := false and (n = 0) end M",
         CONSTANT_CLASS_VARIABLE, false},
        {"type M = module const value := true or (18446744073709551616 = 0) end M",
         CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestR = record const n := 2 end TestR var r: TestR "
         "const value := r.n end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestS(n: Integer) = 1 .. n "
         "var data: array 1 .. 2 of TestS(3) const value := 1 end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "var data: TestV(3) const value := 1 end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestR(n: Integer) = record var x: 0 .. n end TestR "
         "const value := 1 end M", CONSTANT_CLASS_MANIFEST, true},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "const value := TestV(7).IndexType.last end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type TestV(n: Integer) = array 1 .. n of SignedInt "
         "var x: SignedInt const n := x const value := TestV(n).IndexType.last end M",
         CONSTANT_CLASS_FIXED, false},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "const value := Bounds(7).last end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module type Bounds(n: Integer) = 1 .. n "
         "var x: SignedInt const n := x const value := Bounds(n).last end M",
         CONSTANT_CLASS_FIXED, false},
        {"type M = module procedure p(x: Char) = begin case x of $A => end $A "
         "end case end p const value := 1 end M", CONSTANT_CLASS_MANIFEST, false},
        {"type M = module procedure p = begin case 'a' of 'a' => end 'a' "
         "end case end p const value := 1 end M", CONSTANT_CLASS_MANIFEST, false}
    };
    for (size_t i = 0; i < sizeof(classes) / sizeof(*classes); i++) {
        failed += !properties(classes[i].source, classes[i].expected, classes[i].deferred);
        count++;
    }
    static const struct { const char *source; ConstantClass expected; } simple_components[] = {
        {"type M = module const saved := true const value := saved.size end M", CONSTANT_CLASS_MANIFEST},
        {"type M = module const saved := $A const value := saved.size end M", CONSTANT_CLASS_MANIFEST},
        {"type M = module const saved := true type CopyType = saved.ItsType "
         "const value := CopyType.size end M", CONSTANT_CLASS_MANIFEST},
        {"type M = module function ReadValue returns result: Boolean = begin return (true) end ReadValue "
         "const saved := ReadValue const value := saved.size end M", CONSTANT_CLASS_MANIFEST},
        {"type M = module var flag: Boolean function ReadValue returns result: Boolean = imports (flag) "
         "begin return (flag) end ReadValue const saved := ReadValue const value := saved.size end M", CONSTANT_CLASS_MANIFEST},
        {"type M = machine dependent module var cell: StorageUnit const value := cell.address end M", CONSTANT_CLASS_VARIABLE}
    };
    for (size_t i = 0; i < sizeof(simple_components) / sizeof(*simple_components); i++) {
        failed += !properties(simple_components[i].source, simple_components[i].expected, false);
        count++;
    }
    static const struct { const char *body; ConstantClass expected; } module_classes[] = {
        {"procedure Run = begin end Run", CONSTANT_CLASS_MANIFEST},
        {"procedure Run(n: Integer) = begin end Run", CONSTANT_CLASS_MANIFEST},
        {"function Seven returns result: SignedInt = begin return (7) end Seven", CONSTANT_CLASS_MANIFEST},
        {"initially begin end start finally begin end finish", CONSTANT_CLASS_MANIFEST},
        {"invariant (true)", CONSTANT_CLASS_MANIFEST},
        {"const bytes := size", CONSTANT_CLASS_MANIFEST},
        {"const bytes := size + alignment const doubled := 2 * bytes", CONSTANT_CLASS_MANIFEST},
        {"bind alias to number", CONSTANT_CLASS_FIXED},
        {"procedure Run(n: Integer) = begin assert (n = n) end Run", CONSTANT_CLASS_FIXED},
        {"invariant (number >= 0)", CONSTANT_CLASS_FIXED},
        {"bind var alias to number", CONSTANT_CLASS_FIXED},
        {"const bytes := size procedure Run(n: Integer) = begin assert (n = n) end Run", CONSTANT_CLASS_FIXED}
    };
    for (size_t i = 0; i < sizeof(module_classes) / sizeof(*module_classes); i++) {
        snprintf(source, sizeof(source), "type M = module type Holder = module exports (size) "
            "var number: SignedInt %s end Holder const value := Holder.size end M", module_classes[i].body);
        failed += !properties(source, module_classes[i].expected, false);
        count++;
    }
    static const struct { const char *body, *error; } bounds[] = {
        {"var x: SignedInt const n := x type TestS = 1 .. n", NULL},
        {"procedure p(n: Integer) = begin type TestS = 1 .. n end p", NULL},
        {"type TestR = record const n := 3 var data: array 1 .. n of SignedInt end TestR", NULL},
        {"type TestR = record var n: SignedInt var data: array 1 .. n of SignedInt end TestR",
         "subrange upper bound must be a constant expression"},
        {"var x: SignedInt const n := x type TestR = record var f: 1 .. n end TestR",
         "subrange upper bound of a record component must be manifest"},
        {"var x: SignedInt const n := x type TestA = array 1 .. 2 of 1 .. n",
         "subrange upper bound of an array component must be manifest"},
        {"var x: SignedInt const n := x type TestS = 1 .. n type Alias = TestS "
         "type TestR = record var f: Alias end TestR",
         "nonmanifest bound is defined here"},
        {"var x: SignedInt const n := x type TestS = 1 .. n type Alias = TestS "
         "type TestA = array 1 .. 2 of Alias",
         "subrange upper bound of an array component must be manifest"},
        {"procedure p(n: Integer) = begin type TestA = array 1 .. n of SignedInt end p", NULL},
        {"procedure p(n: Integer) = begin type TestA = array 1 .. 2 of 1 .. n end p",
         "subrange upper bound of an array component must be manifest"},
        {"procedure p(n: Integer) = begin type TestR = record var f: 1 .. n end TestR end p",
         "subrange upper bound of a record component must be manifest"},
        {"procedure p(n: Integer) = begin type TestR = record "
         "var f: array 1 .. n of SignedInt end TestR end p", NULL},
        {"type TestS = 3 .. 1 type TestR = record var f: TestS end TestR type TestA = array TestS of TestS", NULL},
        {"type TestE = (red, blue) type TestS = red .. blue type TestR = record var f: TestS end TestR", NULL},
        {"type TestS = $A .. $Z type TestA = array 1 .. 2 of TestS", NULL},
        {"type TestS = false .. true type TestR = record var f: TestS end TestR", NULL},
        {"type TestR = record const n := 3 end TestR type TestS = 1 .. TestR.n "
         "type TestA = array 1 .. 2 of TestS", NULL},
        {"type TestS = 0 .. 18446744073709551615 + 1",
         "constant arithmetic exceeds the 64-bit target range"},
        {"type TestS = 0 .. (1 div 0)", "division by zero in constant expression"},
        {"function f(x: Integer) returns r: SignedInt = begin return (x) end f "
         "type TestS = 0 .. f(2)", NULL},
        {"function f(x: Integer) returns r: SignedInt = begin return (x) end f "
         "type TestR = record var data: 0 .. f(2) end TestR",
         "subrange upper bound of a record component must be manifest"},
        {"function f returns r: Boolean = begin return (true) end f "
         "type TestR = record var flag: false .. (false and f) end TestR",
         "subrange upper bound of a record component must be manifest"},
        {"type Library = module exports (TestS) var x: SignedInt const n := x "
         "type TestS = 1 .. n end Library type TestR = record var f: Library.TestS end TestR",
         "subrange upper bound of a record component must be manifest"},
        {"type TestS(n: Integer) = 1 .. n type TestA = array 1 .. 2 of TestS(3)", NULL},
        {"type TestS(n: Integer) = 1 .. n type TestA = array 1 .. 2 of TestS(3) "
         "type TestB = array 1 .. 2 of TestS(7)", NULL},
        {"type TestS(a, b: Integer) = a .. b type TestA = array 1 .. 2 of TestS(3, 7)", NULL},
        {"type TestS(a: Integer, b: Integer) = a .. b type TestR = record var x: TestS(7, 3) end TestR", NULL},
        {"type TestS(n: Integer) = 1 .. n var x: SignedInt const n := x "
         "type TestA = array 1 .. 2 of TestS(n)", "subrange upper bound of an array component must be manifest"},
        {"type TestS(n: Integer) = 1 .. n var x: SignedInt const n := x type Alias = TestS(n) "
         "type TestR = record var component: Alias end TestR", "subrange upper bound of a record component must be manifest"},
        {"type TestS(n: Integer) = 1 .. n procedure p(n: Integer) = imports (TestS) "
         "begin var x: TestS(n) end p", NULL},
        {"type TestS(n: Integer) = 1 .. n procedure p(n: Integer) = imports (TestS) "
         "begin var x: array 1 .. 2 of TestS(n) end p", "subrange upper bound of an array component must be manifest"},
        {"type TestS(n: Integer) = 1 .. n type TestT(m: Integer) = TestS(m + 1) "
         "type TestA = array 1 .. 2 of TestT(3)", NULL},
        {"type TestS(n: Integer) = 1 .. n type TestT(m: Integer) = TestS(m + 1) "
         "var x: SignedInt const n := x type TestA = array 1 .. 2 of TestT(n)",
         "subrange upper bound of an array component must be manifest"},
        {"type TestS(n: Integer) = 1 .. n type TestT(m: Integer) = TestS(m + 1) "
         "type TestA = array 1 .. 2 of TestT(18446744073709551615)",
         "constant arithmetic exceeds the 64-bit target range"},
        {"type TestS(n: Integer) = 0 .. (12 div n) type TestA = array 1 .. 2 of TestS(0)",
         "division by zero in constant expression"},
        {"type TestS(n: Integer) = 0 .. (12 div n) type TestA = array 1 .. 2 of TestS(3) "
         "type TestB = array 1 .. 2 of TestS(0)", "division by zero in constant expression"},
        {"type TestS(n, m: Integer) = 0 .. n type TestA = array 1 .. 2 of TestS(1)",
         "too few actual parameters for prototype 'TestS'"},
        {"type TestS(n: Integer) = 0 .. n type TestA = array 1 .. 2 of TestS(1, 2)",
         "too many actual parameters for prototype 'TestS'"},
        {"type TestS(a, b: Integer) = a .. b type TestA = array 1 .. 2 of TestS(1)",
         "parameter 'b' requires an actual value"},
        {"type TestS(n: Integer) = forward type TestS = 0 .. n "
         "type TestA = array 1 .. 2 of TestS(3)", NULL},
        {"type TestS(n, m: Integer) = forward type TestS = 0 .. n "
         "type TestA = array 1 .. 2 of TestS(1)", "too few actual parameters for prototype 'TestS'"},
        {"type TestS(n: Integer) = 0 .. n type TestR = record var n: SignedInt "
         "var x: TestS(n) end TestR", "must be a constant expression"},
        {"type Library = module exports (TestS) type TestS(n: Integer) = 0 .. n end Library "
         "type TestA = array 1 .. 2 of Library.TestS(3)", NULL},
        {"type TestS(b: Boolean) = false .. (b and (1 div 0 = 0)) "
         "type TestA = array 1 .. 2 of TestS(false)", NULL},
        {"type TestS(b: Boolean) = false .. (b and (1 div 0 = 0)) "
         "type TestA = array 1 .. 2 of TestS(true)", "division by zero in constant expression"},
        {"type TestS(n: Integer) = 0 .. n type TestA = array 1 .. 2 of TestS(1 div 0)",
         "division by zero in constant expression"},
        {"type TestS(n: Integer) = 0 .. n const n := 3 "
         "type TestA = array 1 .. 2 of TestS(n)", NULL},
        {"function f(a, b: Integer) returns r: SignedInt = begin return (a + b) end f "
         "type TestS(n: Integer) = 0 .. f(n, n) type Alias = TestS(3)", NULL},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt var x: TestV(3)", NULL},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt var x: TestV(0)",
         "division by zero in constant expression"},
        {"type TestV(n: Integer) = array 1 .. n of SignedInt var x: SignedInt "
         "const n := x var data: TestV(n)", NULL},
        {"type TestV(n: Integer) = array 1 .. 2 of 0 .. n var x: SignedInt "
         "const n := x var data: TestV(n)", "subrange upper bound of an array component must be manifest"},
        {"type TestV(n: Integer) = array 1 .. 2 of 0 .. n var data: TestV(3)", NULL},
        {"type TestR(n: Integer) = record var x: 0 .. n end TestR var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var x: 0 .. n end TestR var x: SignedInt "
         "const n := x var data: TestR(n)", "subrange upper bound of a record component must be manifest"},
        {"type TestR(n: Integer) = record var data: array 1 .. n of SignedInt end TestR "
         "var x: SignedInt const n := x var data: TestR(n)", NULL},
        {"type TestR(n: Integer) = record var data: array 1 .. 2 of 0 .. n end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of an array component must be manifest"},
        {"type TestR(n: Integer) = record const limit := n + 1 var x: 0 .. limit end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record const limit := n + 1 var x: 0 .. limit end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestR(n: Integer) = record const limit := 12 div n var x: 0 .. limit end TestR "
         "var data: TestR(0)", "division by zero in constant expression"},
        {"type TestS(m: Integer) = 0 .. m type TestR(n: Integer) = record var x: TestS(n) end TestR var data: TestR(3)", NULL},
        {"type TestS(m: Integer) = 0 .. m type TestR(n: Integer) = record var x: TestS(n) end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestR(n: Integer) = record var inner: record var x: 0 .. n end record end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var inner: record var x: 0 .. n end record end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "type TestR(n: Integer) = record var x: TestV(n) end TestR var data: TestR(0)",
         "division by zero in constant expression"},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "type TestR(a, b: Integer) = record var x: TestV(a) var y: TestV(b) end TestR "
         "var data: TestR(3, 4)", NULL},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "type TestR(a, b: Integer) = record var x: TestV(a) var y: TestV(b) end TestR "
         "var data: TestR(0, 4)", "division by zero in constant expression"},
        {"type TestV(n: Integer) = array 1 .. (12 div n) of SignedInt "
         "type TestR(a, b: Integer) = record var x: TestV(a) var y: TestV(b) end TestR "
         "var data: TestR(3, 0)", "division by zero in constant expression"},
        {"type TestR(n: Integer) = record var x: array 1 .. (n + 1) of SignedInt end TestR "
         "var data: TestR(18446744073709551615)", "constant arithmetic exceeds the 64-bit target range"},
        {"type TestR(n: Integer) = forward type TestR = record var x: 0 .. n end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var x: array 1 .. (12 div n) of SignedInt end TestR "
         "type Alias(m: Integer) = TestR(m + 1) var data: Alias(-1)",
         "division by zero in constant expression"},
        {"type TestR(n: Integer) = record var x: array 1 .. (12 div n) of SignedInt end TestR "
         "var good: TestR(3) var bad: TestR(0)", "division by zero in constant expression"},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(false, 0)", NULL},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(true, 0)",
         "division by zero in constant expression"},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(false, 0)", NULL},
        {"type TestR(tag: Boolean, n: Integer) = record case tag default false of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(any, 0)",
         "division by zero in constant expression"},
        {"type TestR(tag: Boolean, n: Integer) = record case tag default false of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(any, 3)", NULL},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR "
         "type Alias(t: Boolean, m: Integer) = TestR(t, m) var data: Alias(any, 0)",
         "division by zero in constant expression"},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR "
         "var objects: collection of TestR(unknown, 0)", NULL},
        {"type TestR(tag: Boolean) = record case tag of true => var x: SignedInt end true "
         "false => var y: SignedInt end false end case end TestR "
         "var x: Boolean const tag := x var data: TestR(tag)", "variant tag must be manifest"},
        {"type TestR(tag: Integer, n: Integer) = record case tag of "
         "1 .. 3 => var x: array 1 .. (12 div n) of SignedInt end 1 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(4, 0)", NULL},
        {"type TestR(tag: Integer, n: Integer) = record case tag of "
         "1 .. 3 => var x: array 1 .. (12 div n) of SignedInt end 1 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(2, 0)",
         "division by zero in constant expression"},
        {"type TestR(tag: Integer) = record case tag of "
         "1, 3 => var x: SignedInt end 1 otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(tag: Integer) = record case tag of 1 => var x: SignedInt end 1 "
         "end case end TestR var data: TestR(2)", "no variant matches the manifest tag value"},
        {"type TestR(tag: Integer) = record case tag of "
         "1 .. 3 => var x: SignedInt end 1 3 .. 5 => var y: SignedInt end 3 "
         "end case end TestR var data: TestR(2)", "variant case labels overlap"},
        {"var x: SignedInt const c := x type TestR(tag: Integer) = record case tag of "
         "c => var component: SignedInt end c otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(2)", "variant case label must be manifest"},
        {"var x: Boolean const c := x type TestR(tag: Boolean) = record case tag default c of "
         "true => var component: SignedInt end true otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(any)", "variant default must be manifest"},
        {"type TestE = (red, green, blue) type TestR(tag: TestE, n: Integer) = record case tag of "
         "red .. green => var x: array 1 .. (12 div n) of SignedInt end red "
         "blue => var y: SignedInt end blue end case end TestR var data: TestR(blue, 0)", NULL},
        {"type TestE = (red, green, blue) type TestR(tag: TestE, n: Integer) = record case tag of "
         "red .. green => var x: array 1 .. (12 div n) of SignedInt end red "
         "blue => var y: SignedInt end blue end case end TestR var data: TestR(TestE.green, 0)",
         "division by zero in constant expression"},
        {"type TestE = (red, blue) const chosen := TestE.blue type TestR(tag: TestE, n: Integer) = record case tag of "
         "red => var x: array 1 .. (12 div n) of SignedInt end red "
         "blue => var y: SignedInt end blue end case end TestR var data: TestR(chosen, 0)", NULL},
        {"const chosen := false type TestR(n: Integer) = record case chosen of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(0)", NULL},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of true => "
         "var inner: record case tag of true => var x: array 1 .. (12 div n) of SignedInt "
         "end true otherwise => var y: SignedInt end case end record end true "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(true, 0)",
         "division by zero in constant expression"},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of true => "
         "var inner: record case tag of true => var x: SignedInt end true "
         "false => var y: array 1 .. (12 div n) of SignedInt end false end case end record end true "
         "false => var y: SignedInt end false end case end TestR var data: TestR(any, 0)", NULL},
        {"type TestR(tag: Integer, n: Integer) = record case tag of "
         "3 .. 1 => var x: array 1 .. (12 div n) of SignedInt end (3 .. 1) "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(any, 0)", NULL},
        {"type TestE = (red, green, blue) type TestR(tag: TestE) = record case tag of "
         "red, blue => var x: SignedInt end red end case end TestR var data: TestR(red)",
         "variant labels do not cover tag value 'green'"},
        {"type TestE = (red, green, blue) type TestR(tag: TestE) = record case tag of "
         "red .. blue => var x: SignedInt end red end case end TestR var data: TestR(any)", NULL},
        {"type TestE = (red, green, blue) type Alias = TestE type TestR(tag: Alias) = record case tag of "
         "red => var x: SignedInt end red otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(blue)", NULL},
        {"type TestR(tag: Boolean) = record case tag of true => var x: SignedInt end true "
         "end case end TestR var data: TestR(true)", "variant labels do not cover tag value 'false'"},
        {"type TestR(tag: Boolean) = record case tag of false .. true => var x: SignedInt end false "
         "end case end TestR var data: TestR(any)", NULL},
        {"type TestR(tag: Boolean) = record case tag of 1 => var x: SignedInt end 1 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(true)",
         "variant case label has an incompatible type for the variant tag"},
        {"type TestR(tag: Boolean) = record case tag of true => var x: SignedInt end true "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(1)",
         "variant tag value has an incompatible type for the variant tag"},
        {"type TestE = (red, blue) type TestF = (small, large) type TestR(tag: TestE) = record case tag of "
         "small => var x: SignedInt end small otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(red)", "variant case label has an incompatible type for the variant tag"},
        {"type TestE = (red, blue) type TestF = (small, large) type TestR(tag: TestE) = record case tag of "
         "red => var x: SignedInt end red otherwise => var y: SignedInt end case end TestR "
         "var data: TestR(small)", "variant tag value has an incompatible type for the variant tag"},
        {"type TestR(tag: Integer) = record case tag of true .. 1 => var x: SignedInt end 1 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(1)",
         "variant case label range bounds have incompatible types"},
        {"type TestI = 1 .. 3 type TestR(tag: TestI) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(2)",
         "variant case label is outside the variant tag type's range"},
        {"type TestI = 1 .. 3 type Alias = TestI type TestR(tag: Alias) = record case tag of "
         "1 => var x: SignedInt end 1 otherwise => var y: SignedInt end case end TestR var data: TestR(4)",
         "variant tag value is outside the variant tag type's range"},
        {"type TestE = (red, green, blue) type TestS = green .. blue type TestR(tag: TestS) = record case tag of "
         "green .. blue => var x: SignedInt end green end case end TestR var data: TestR(blue)", NULL},
        {"type TestE = (red, green, blue) type TestS = green .. blue type TestR(tag: TestS) = record case tag of "
         "blue => var x: SignedInt end blue end case end TestR var data: TestR(blue)",
         "variant labels do not cover tag value 'green'"},
        {"type TestE = (red, green, blue) type TestS = green .. blue type TestR(tag: TestS) = record case tag of "
         "red => var x: SignedInt end red otherwise => var y: SignedInt end case end TestR var data: TestR(blue)",
         "variant case label is outside the variant tag type's range"},
        {"type TestI = false .. false type TestR(tag: TestI) = record case tag of false => var x: SignedInt "
         "end false end case end TestR var data: TestR(false)", NULL},
        {"type TestI = 1 .. 3 const a: TestI := 1 const tag := a type TestR = record case tag of "
         "4 => var x: SignedInt end 4 otherwise => var y: SignedInt end case end TestR var data: TestR",
         "variant case label is outside the variant tag type's range"},
        {"type TestR(tag: Boolean) = record case tag default 1 of true => var x: SignedInt end true "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(any)",
         "variant default has an incompatible type for the variant tag"},
        {"type TestI = 1 .. 3 type TestR(tag: TestI) = record case tag default 4 of "
         "1 => var x: SignedInt end 1 otherwise => var y: SignedInt end case end TestR var data: TestR(any)",
         "variant default is outside the variant tag type's range"},
        {"type TestR(tag: Integer) = record case tag default 2 of 1 => var x: SignedInt end 1 "
         "end case end TestR var data: TestR(1)", "variant default does not match any variant"},
        {"type TestR(tag: Integer) = record case tag default 2 of 1 => var x: SignedInt end 1 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(any)", NULL},
        {"type TestR(tag: Boolean, n: Integer) = record case tag of true => var x: SignedInt end true "
         "false => var y: SignedInt end false otherwise => var z: array 1 .. (12 div n) of SignedInt "
         "end case end TestR var data: TestR(any, 0)", NULL},
        {"type TestI(n: Integer) = 0 .. n type TestR(limit: Integer, tag: TestI(limit)) = record case tag of "
         "0 => var x: SignedInt end 0 otherwise => var y: SignedInt end case end TestR var data: TestR(1, 2)",
         "variant tag value is outside the variant tag type's range"},
        {"type TestI(n: Integer) = 0 .. n type TestR(limit: Integer, tag: TestI(limit)) = record case tag of "
         "0 => var x: SignedInt end 0 otherwise => var y: SignedInt end case end TestR var data: TestR(3, 2)", NULL},
        {"type TestI(n: Integer) = 0 .. n type TestR(limit: Integer, tag: TestI(limit)) = record case tag of "
         "0 => var x: SignedInt end 0 otherwise => var y: SignedInt end case end TestR "
         "var x: SignedInt const n := x var data: TestR(n, 0)",
         "variant tag type upper bound must be manifest"},
        {"type TestI = 3 .. 1 type TestR(tag: TestI, n: Integer) = record case tag of "
         "otherwise => var x: array 1 .. (12 div n) of SignedInt end case end TestR "
         "var data: TestR(any, 0)", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 1 => x := 1 end 1 end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 1 => x := 1 end 2 end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(var x: SignedInt) = begin case x of 1, 2 => x := 1 end 2 end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 1, 2 => x := 1 end 3 end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(var x: SignedInt) = begin case x of 1 .. 3 => x := 1 end 2 end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 1 .. 3 => x := 1 end 4 end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(var x: SignedInt) = begin case x of 1 .. 3 => x := 1 end (1 .. 3) end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 1 .. 3 => x := 1 end (1 .. 2) end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(var x: SignedInt) = begin case x of 1 + 1 => x := 1 end (2) end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 15 => x := 1 end 17#8 end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of (1 + 1) .. 4 => x := 1 "
         "end (2 .. 4) end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of -1 => x := 1 end (-1) end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 3 .. 1 => x := 1 end (3 .. 1) end case end p", NULL},
        {"procedure p(var x: SignedInt) = begin case x of 3 .. 1 => x := 1 end 3 end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(var x: SignedInt) = begin case x of 2 => x := 1 end (2 .. 2) end case end p",
         "case end marker does not match any opening label"},
        {"const n := 1 const m := n procedure p = imports (n, m) begin "
         "case n of n => end m end case end p", NULL},
        {"procedure p(x: Boolean) = begin case x of false .. true => end false end case end p", NULL},
        {"procedure p(x: Boolean) = begin case x of true => end 1 end case end p",
         "case end marker has an incompatible type for the opening labels"},
        {"type TestE = (red, blue) procedure p(x: TestE) = imports (TestE) begin "
         "case x of red => end (TestE.red) end case end p", NULL},
        {"type TestE = (red, blue) procedure p(x: TestE) = imports (TestE) begin "
         "case x of red => end blue end case end p",
         "case end marker does not match any opening label"},
        {"type TestE = (a, b) type TestF = (c, d) procedure p(x: TestE) = imports (TestE, TestF) begin "
         "case x of a => end c end case end p",
         "case end marker has an incompatible type for the opening labels"},
        {"procedure p(x, n: Integer) = begin case x of 1 => end n end case end p",
         "case end marker must be manifest"},
        {"procedure p(x: Integer, var n: SignedInt) = begin case x of 1 => end n end case end p",
         "case end marker must be manifest"},
        {"var x: SignedInt const n := x procedure p = imports (n) begin "
         "case 1 of 1 => end n end case end p", "case end marker must be manifest"},
        {"procedure p(x: Integer) = begin case x of 1 => end Integer end case end p",
         "case end marker must denote a manifest constant"},
        {"type TestR(tag: Boolean) = record case tag of true => var x: SignedInt end true "
         "false => var y: SignedInt end true end case end TestR var data: TestR(true)",
         "case end marker does not match any opening label"},
        {"type TestR(tag, n: Integer) = record case tag of 1 => var x: SignedInt end n "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(1, 1)", NULL},
        {"type TestR(tag, n: Integer) = record case tag of 1 => var x: SignedInt end n "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(1, 2)",
         "case end marker does not match any opening label"},
        {"procedure p(x: Integer) = begin case x of 1 => end (18446744073709551615 + 1) "
         "end case end p", "constant arithmetic exceeds the 64-bit target range"},
        {"procedure p(x: Integer) = begin case x of 1 .. 3 => end (1 .. true) end case end p",
         "case end marker range bounds have incompatible types"},
        {"procedure p(x: Char) = begin case x of $A => end $B end case end p",
         "case end marker does not match any opening label"},
        {"procedure p(x: Char) = begin case x of $A .. $Z => end $M end case end p", NULL},
        {"procedure p(x: Char) = begin case x of $A .. $Z => end ($A .. $Z) end case end p", NULL},
        {"procedure p(x: Char) = begin case x of $é => end $é end case end p", NULL},
        {"procedure p(x: Char) = begin case x of $A => end 'A' end case end p",
         "case end marker has an incompatible type for the opening labels"},
        {"procedure p = begin case 'a b' of 'a b' => end 'a$Sb' end case end p", NULL},
        {"procedure p = begin case 'abc' of 'abc' => end 'abd' end case end p",
         "case end marker does not match any opening label"},
        {"procedure p = begin case 'abc' of 'abc' => end 'ab' end case end p",
         "case end marker has an incompatible type for the opening labels"},
        {"procedure p = begin case 'a' of 'a' .. 'z' => end 'a' end case end p",
         "case label range must use a simple type"},
        {"type TestR(tag: Char, n: Integer) = record case tag of "
         "$A => var x: array 1 .. (12 div n) of SignedInt end $A "
         "otherwise => var y: SignedInt end case end TestR var data: TestR($B, 0)", NULL},
        {"type TestR(tag: Char, n: Integer) = record case tag of "
         "$A => var x: array 1 .. (12 div n) of SignedInt end $A "
         "otherwise => var y: SignedInt end case end TestR var data: TestR($A, 0)",
         "division by zero in constant expression"},
        {"type TestI = $A .. $Z type TestR(tag: TestI) = record case tag of "
         "$é => var x: SignedInt end $é otherwise => var y: SignedInt end case end TestR "
         "var data: TestR($A)", "variant case label is outside the variant tag type's range"},
        {"type TestI = $A .. $C type TestR(tag: TestI) = record case tag of "
         "$A, $C => var x: SignedInt end $A end case end TestR var data: TestR($A)",
         "variant labels do not cover Char value U+0042"},
        {"const tag := 'x' type TestR = record case tag of 'x' => var x: SignedInt end 'x' "
         "end case end TestR var data: TestR", "variant tag must have a simple type"},
        {"type TestS = 'a' .. 'z' const tag: TestS := 'a' type TestR = record case tag of "
         "'a' => var x: SignedInt end 'a' otherwise => var y: SignedInt end case end TestR "
         "var data: TestR", "variant tag must have a simple type"},
        {"type LocalString(n: Integer) = packed array 1 .. n of Char "
         "type TestR(tag: LocalString(1)) = record case tag of 'a' => var x: SignedInt end 'a' "
         "otherwise => var y: SignedInt end case end TestR var data: TestR('a')",
         "variant tag must have a simple type"},
        {"type LocalString(n: Integer) = packed array 1 .. n of Char "
         "type TestR(s: LocalString(2), n: Integer) = record const chosen := s = 'aa' case chosen of "
         "true => var x: array 1 .. (12 div n) of SignedInt end true "
         "false => var y: SignedInt end false end case end TestR "
         "type Pair(n: Integer) = record var left: TestR('aa', n) var right: TestR('bb', n) end Pair "
         "var data: Pair(0)", "division by zero in constant expression"},
        {"var text: String(0)", NULL},
        {"var text: String(9223372036854775807)", NULL},
        {"var text: String(-1)", "String length must be in the range 0..9223372036854775807"},
        {"var text: String(9223372036854775808)", "String length must be in the range 0..9223372036854775807"},
        {"var text: String(true)", "String length must have type Integer"},
        {"var text: String", "String prototype requires one length argument"},
        {"var text: String(1, 2)", "too many actual parameters for prototype 'String'"},
        {"type TextKind = String(3) var text: TextKind type Index = 1 .. text.length", NULL},
        {"type TestR(n: Integer) = record var text: String(n) var x: 0 .. text.length end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var text: String(n) "
         "var x: array 1 .. (12 div text.length) of SignedInt end TestR var data: TestR(0)",
         "division by zero in constant expression"},
        {"type TestR(n: Integer) = record var text: String(n) "
         "var x: array 1 .. (12 div text.length) of SignedInt end TestR var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var text: String(n) var x: 0 .. text.length end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestC = String(3).ComponentType var c: TestC", NULL},
        {"type TestC = String(-1).ComponentType",
         "String length must be in the range 0..9223372036854775807"},
        {"type TestI = String(-1).IndexType",
         "String length must be in the range 0..9223372036854775807"},
        {"const text := 'abc' type TestC = text.ComponentType var c: TestC", NULL},
        {"type TestI = StringIndex const n := TestI.last var text: String(0)", NULL},
        {"var text: String(2) procedure p = imports (var text) "
         "begin text.length := 1 end p", "assignment target is a constant"},
        {"type Provider = module exports (TextKind with (length)) type TextKind = String(3) end Provider "
         "type Client = module imports (Provider) var text: Provider.TextKind const n := text.length end Client", NULL},
        {"type Provider = module exports (TextKind) type TextKind = String(3) end Provider "
         "type Client = module imports (Provider) var text: Provider.TextKind const n := text.length end Client",
         "not exported through this type"},
        {"type TestR(tag: StringIndex) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(9223372036854775808)",
         "variant tag value is outside the variant tag type's range"},
        {"var text: String(3) const n := text.lenght", "unknown component 'lenght'"},
        {"const n := StringIndex.frist", "unknown component 'frist'"},
        {"type TestI = String(5).IndexType var data: array TestI of SignedInt", NULL},
        {"type TestR = record var a: SignedInt var b: UnsignedInt end TestR var data: TestR", NULL},
        {"type TestR(tag: SignedInt) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(-9223372036854775808)", NULL},
        {"type TestR(tag: UnsignedInt) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(18446744073709551615)", NULL},
        {"type TestR(tag: SignedInt) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(9223372036854775808)",
         "variant tag value is outside the variant tag type's range"},
        {"type TestR(tag: UnsignedInt) = record case tag of 0 => var x: SignedInt end 0 "
         "otherwise => var y: SignedInt end case end TestR var data: TestR(-1)",
         "variant tag value is outside the variant tag type's range"},
        {"type Bounds(n: Integer) = 1 .. n var x: Bounds(3) type TestR = 0 .. x.last", NULL},
        {"var x: 1 .. 3 type TestR = 0 .. x.last", NULL},
        {"type Bounds(n: Integer) = 1 .. n var x: SignedInt type TestR = 0 .. Bounds(x).last",
         "free variable 'x' must not occur in a type definition"},
        {"type Bounds(n: Integer) = 1 .. n type TestV(n: Integer) = array Bounds(n) of SignedInt "
         "type TestR(n: Integer) = record var x: 0 .. TestV(n).IndexType.last end TestR var data: TestR(3)", NULL},
        {"type Bounds(n: Integer) = 1 .. n type TestV(n: Integer) = array Bounds(n) of SignedInt "
         "type TestR(n: Integer) = record var x: 0 .. TestV(n).IndexType.last end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestR(n: Integer) = record var x: TestV(n + 1).IndexType end TestR var data: TestR(3)", NULL},
        {"type TestV(n: Integer) = array 1 .. n of SignedInt "
         "type TestR(n: Integer) = record var x: TestV(n).IndexType end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestR(n: Integer) = record var text: String(n) var x: text.IndexType end TestR "
         "var data: TestR(3)", NULL},
        {"type TestR(n: Integer) = record var text: String(n) var x: text.IndexType end TestR "
         "var x: SignedInt const n := x var data: TestR(n)",
         "subrange upper bound of a record component must be manifest"},
        {"type TestA = array -2 .. 3 of SignedInt type Alias = TestA type TestI = Alias.IndexType "
         "var data: array TestI of SignedInt", NULL},
        {"type Provider = module exports (TextKind with (length)) type TextKind = String(3) end Provider "
         "type Client = module imports (Provider) var text: Provider.TextKind "
         "type TestI = text.IndexType end Client", "not exported through this type"}
    };
    for (size_t i = 0; i < sizeof(bounds) / sizeof(*bounds); i++) {
        snprintf(source, sizeof(source), "type M = module %s const value := 1 end M", bounds[i].body);
        Test test = bounds[i].error ? (Test)ERROR(bounds[i].body, bounds[i].error) :
            (Test)INT(bounds[i].body, 1, false);
        failed += !check(source, &test);
        count++;
    }
    const char *located = "type M = module\nvar x: SignedInt\nconst n := x\n"
        "type TestS = 1 .. n\ntype TestR = record var f: TestS end TestR\nconst value := 1\nend M";
    Test location = ERROR("alias bound diagnostic positions",
        "project with spaces/source.euc:5:28: error: subrange upper bound of a record component must be manifest [Report 6.1.3]\n"
        "project with spaces/source.euc:4:19: note: nonmanifest bound is defined here\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestV(n: Integer) = array 1 .. (12 div n) of SignedInt\n"
        "const value := TestV(0).IndexType.last\nend M";
    location = (Test)ERROR("projected bound diagnostic position",
        "project with spaces/source.euc:2:41: error: division by zero in constant expression [Report 8.1.1]\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype Bounds(a, b: Integer) = a .. b\n"
        "const value := Bounds(1).last\nend M";
    location = (Test)ERROR("scalar arity diagnostic positions",
        "project with spaces/source.euc:3:16: error: too few actual parameters for prototype 'Bounds' [Report 6.3]\n"
        "project with spaces/source.euc:2:16: note: parameter 'b' requires an actual value\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\nvar text: String(-1)\nconst value := 1\nend M";
    location = (Test)ERROR("String length argument diagnostic positions",
        "project with spaces/source.euc:2:18: error: String length must be in the range 0..9223372036854775807\n"
        "project with spaces/source.euc:2:11: note: while checking this prototype application\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\nprocedure p(var x: SignedInt) =\nbegin case x of\n"
        "1, 2 => x := 1 end 3\nend case end p\nconst value := 1\nend M";
    location = (Test)ERROR("case end marker diagnostic positions",
        "project with spaces/source.euc:4:20: error: case end marker does not match any opening label [Report 9.2.2.2]\n"
        "project with spaces/source.euc:4:1: note: opening case labels are specified here\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestE = (red, green, blue)\ntype Alias = TestE\n"
        "type TestR(tag: Alias) = record\ncase tag of\nred, blue => var x: SignedInt end red\n"
        "end case end TestR\nvar data: TestR(red)\nconst value := 1\nend M";
    location = (Test)ERROR("missing enum value diagnostic positions",
        "project with spaces/source.euc:5:1: error: variant labels do not cover tag value 'green' [Report 6.2.2]\n"
        "project with spaces/source.euc:4:17: note: variant tag type is specified here\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestR(tag: Boolean) = record\ncase tag of\n"
        "1 => var x: SignedInt end 1 otherwise => var y: SignedInt\nend case end TestR\n"
        "var data: TestR(true)\nconst value := 1\nend M";
    location = (Test)ERROR("incompatible variant label diagnostic positions",
        "project with spaces/source.euc:4:1: error: variant case label has an incompatible type for the variant tag [Report 6.2.2]\n"
        "project with spaces/source.euc:2:17: note: variant tag type is specified here\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestR(tag: Integer) = record\ncase tag of\n"
        "1 .. 3 => var x: SignedInt end 1\n3 .. 5 => var y: SignedInt end 3\n"
        "end case end TestR\nvar data: TestR(2)\nconst value := 1\nend M";
    location = (Test)ERROR("overlapping variant diagnostic positions",
        "project with spaces/source.euc:5:1: error: variant case labels overlap [Report 6.2.2]\n"
        "project with spaces/source.euc:4:1: note: overlapping case label is defined here\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestR(n: Integer) = record\n"
        "var data: array 1 .. (12 div n) of SignedInt\nend TestR\n"
        "var data: TestR(0)\nconst value := 1\nend M";
    location = (Test)ERROR("structured prototype diagnostic positions",
        "project with spaces/source.euc:3:26: error: division by zero in constant expression [Report 8.1.1]\n"
        "project with spaces/source.euc:5:11: note: while checking this prototype application\n");
    failed += !check(located, &location);
    count++;
    located = "type M = module\ntype TestS(n: Integer) = 0 .. (12 div n)\n"
        "type TestA = array 1 .. 2 of TestS(0)\nconst value := 1\nend M";
    location = (Test)ERROR("substituted bound diagnostic positions",
        "project with spaces/source.euc:2:35: error: division by zero in constant expression [Report 8.1.1]\n"
        "project with spaces/source.euc:3:30: note: while checking this prototype application\n");
    failed += !check(located, &location);
    count++;
    terms = 10000;
    large = malloc(terms * 4 + 200);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large, "type M = module type TestS(n: Integer) = 0 .. n");
    for (size_t i = 0; i < terms; i++) length += (size_t)sprintf(large + length, " + 1");
    strcpy(large + length, " type TestA = array 1 .. 2 of TestS(2) const value := 1 end M");
    Test substitution_depth = INT("deep substituted bound", 1, false);
    failed += !check(large, &substitution_depth);
    count++;
    free(large);
    const char raw_nul[] = "type M = module const value := 'a\0b' end M";
    Test nul_value = STRING("raw embedded NUL literal", 3);
    failed += !check_bytes(raw_nul, sizeof(raw_nul) - 1, &nul_value);
    count++;
    const char nul_equality[] = "type M = machine dependent module "
        "const value := 'a\0b' = 'a$000b' end M";
    Test nul_compare = BOOL("raw and escaped NUL equality", true);
    failed += !check_bytes(nul_equality, sizeof(nul_equality) - 1, &nul_compare);
    count++;
    aliases = 96;
    large = malloc(aliases * 80 + 200);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large, "type M = module type TestT0(n: Integer) = 0 .. n ");
    for (size_t i = 1; i <= aliases; i++)
        length += (size_t)sprintf(large + length,
            "type TestT%zu(n: Integer) = TestT%zu(n + 1) ", i, i - 1);
    sprintf(large + length, "type TestA = array 1 .. 2 of TestT%zu(2) const value := 1 end M", aliases);
    Test application_chain = INT("long prototype application chain", 1, false);
    failed += !check(large, &application_chain);
    count++;
    sprintf(large + length, "const value := TestT%zu(2).last end M", aliases);
    Test scalar_chain = INT("long scalar projection application chain", 98, false);
    failed += !check(large, &scalar_chain);
    count++;
    free(large);
    large = malloc(aliases * 80 + 250);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large,
        "type M = module type TestT0(n: Integer) = array 0 .. n of SignedInt ");
    for (size_t i = 1; i <= aliases; i++)
        length += (size_t)sprintf(large + length,
            "type TestT%zu(n: Integer) = TestT%zu(n + 1) ", i, i - 1);
    sprintf(large + length, "const value := TestT%zu(2).IndexType.last end M", aliases);
    Test projected_chain = INT("long array projection application chain", 98, false);
    failed += !check(large, &projected_chain);
    count++;
    free(large);
    aliases = 60;
    large = malloc(aliases * 160 + 300);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large,
        "type M = module type TestT0(n: Integer) = record var x: 0 .. n end TestT0 ");
    for (size_t i = 1; i <= aliases; i++)
        length += (size_t)sprintf(large + length,
            "type TestT%zu(n: Integer) = record var left: TestT%zu(n) var right: TestT%zu(n) end TestT%zu ",
            i, i - 1, i - 1, i);
    sprintf(large + length, "var data: TestT%zu(3) const value := 1 end M", aliases);
    Test shared_structure = INT("shared structured prototype expansion", 1, false);
    failed += !check(large, &shared_structure);
    count++;
    free(large);
    terms = 10000;
    large = malloc(terms * 4 + 300);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large, "type M = module procedure p(x: Integer) = begin "
        "case x of 10000 => end (0");
    for (size_t i = 0; i < terms; i++) length += (size_t)sprintf(large + length, " + 1");
    strcpy(large + length, ") end case end p const value := 1 end M");
    Test deep_marker = INT("deep case end marker expression", 1, false);
    failed += !check(large, &deep_marker);
    count++;
    free(large);
    aliases = 1000;
    large = malloc(aliases * 60 + 300);
    if (!large) return EXIT_FAILURE;
    length = (size_t)sprintf(large, "type M = module "
        "const a0: array 1 .. 1 of array 1 .. 1 of SignedInt := ((42)) ");
    for (size_t i = 1; i <= aliases; i++)
        length += (size_t)sprintf(large + length, "const a%zu := a%zu ", i, i - 1);
    sprintf(large + length, "const row := a%zu(1) const value := row(1) end M", aliases);
    Test nested_alias_chain = INT("long nested array alias chain", 42, false);
    failed += !check(large, &nested_alias_chain);
    count++;
    free(large);
    printf("%zu constant evaluation tests, %zu failed\n", count, failed);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
