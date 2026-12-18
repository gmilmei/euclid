#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test {
    const char *body, *diagnostic;
    bool deferred;
} Test;

static bool check(const char *source, const char *diagnostic, bool deferred)
{
    FILE *stream = tmpfile();
    if (!stream) return false;
    TokenBuffer tokens;
    SemanticContext context;
    bool initialized = semantic_init(&context, stream);
    bool scanned = lexer_scan("project with spaces/types.euc", source, strlen(source), &tokens, stream);
    bool declared = initialized && scanned && semantic_check_declarations(&context, &tokens);
    bool resolved = declared;
    if (scanned) token_buffer_free(&tokens);
    if (resolved) resolved = semantic_resolve_names(&context);
    bool valid = resolved && semantic_check_expressions(&context);
    /* Manifest constructor errors can be reported by the constant pass. */
    bool ok = declared && (resolved || diagnostic) && valid == (diagnostic == NULL);
    if (valid) ok = ok && (context.deferred_types != 0) == deferred;
    rewind(stream);
    char output[8192];
    size_t length = fread(output, 1, sizeof(output) - 1, stream);
    output[length] = '\0';
    if (diagnostic) ok = ok && strstr(output, diagnostic);
    if (!ok) fprintf(stderr, "FAIL: expression type test\n%s\n%s", source, output);
    if (initialized) semantic_destroy(&context);
    fclose(stream);
    return ok;
}

static bool annotations(void)
{
    const char *source = "type M = module type TestE = (red, blue) type Alias = TestE "
        "var x: SignedInt var color: Alias const sum := x + 1 end M";
    FILE *stream = tmpfile();
    if (!stream) return false;
    TokenBuffer tokens;
    SemanticContext c;
    bool initialized = semantic_init(&c, stream);
    bool scanned = lexer_scan("annotations.euc", source, strlen(source), &tokens, stream);
    bool ok = initialized && scanned && semantic_check_declarations(&c, &tokens);
    if (scanned) token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&c) && semantic_check_expressions(&c);
    AstNode *enumeration = NULL;
    Symbol *x = NULL, *color = NULL, *sum = NULL, *alias = NULL;
    for (Scope *s = c.scopes; s; s = s->next_allocated)
        for (Symbol *symbol = s->symbols; symbol; symbol = symbol->next) {
            if (!strcmp(symbol->name, "TestE")) enumeration = symbol->declaration->as.declaration.type;
            if (!strcmp(symbol->name, "x")) x = symbol;
            if (!strcmp(symbol->name, "color")) color = symbol;
            if (!strcmp(symbol->name, "sum")) sum = symbol;
            if (!strcmp(symbol->name, "Alias")) alias = symbol;
        }
    ok = ok && x && color && sum && alias && enumeration;
    if (ok) {
        ExpressionType a = semantic_expression_type(&c, x->declaration->as.declaration.names);
        ExpressionType b = semantic_expression_type(&c, color->declaration->as.declaration.names);
        AstNode *expression = sum->declaration->as.declaration.value;
        ExpressionType result = semantic_expression_type(&c, expression);
        ExpressionType t = semantic_expression_type(&c, alias->declaration->as.declaration.names);
        ok = a.kind == TYPE_INTEGER && a.range && !a.denotes_type &&
            b.kind == TYPE_ENUM && b.identity == enumeration && !b.denotes_type &&
            result.kind == TYPE_INTEGER && !result.range && expression->expression_type_state == 2 &&
            t.kind == TYPE_ENUM && t.identity == enumeration && t.denotes_type;
        size_t deferred = c.deferred_types;
        ok = semantic_check_expressions(&c) && c.deferred_types == deferred && ok;
    }
    if (!ok) fputs("FAIL: cached type annotations\n", stderr);
    if (initialized) semantic_destroy(&c);
    fclose(stream);
    return ok;
}

static bool projected_namespace_constant(void)
{
    const char *source =
        "type Seed = module exports (One) function One returns r: SignedInt = "
        "begin return (1) end One end Seed "
        "type Library = module imports (Seed) exports (TestT) const offset := Seed.One "
        "type TestT(n: Integer) = module imports (offset) const total := offset + n end TestT end Library "
        "type Main = module imports (Library) var value: Library.TestT(23) end Main";
    SemanticContext c;
    TokenBuffer tokens = {0};
    bool initialized = semantic_init(&c, stderr);
    bool scanned = lexer_scan("projected namespace.euc", source, strlen(source), &tokens, stderr);
    bool ok = initialized && scanned && semantic_check_declarations(&c, &tokens);
    if (scanned) token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&c) && semantic_check_expressions(&c);
    AstNode *application = NULL;
    if (ok) {
        AstNode *main = c.program->as.program.declarations->next->next->as.declaration.type;
        application = main->as.type_form.members->as.declaration.type;
    }
    ok = ok && application && application->type_instance && !c.deferred_members;
    if (ok) {
        AstNode *total = application->type_instance->as.type_form.members;
        ExpressionType t = semantic_expression_type(&c, total->as.declaration.value);
        ok = t.kind == TYPE_INTEGER && !t.denotes_type;
    }
    if (!ok) fputs("FAIL: inferred type of a projected namespace constant\n", stderr);
    if (initialized) semantic_destroy(&c);
    return ok;
}


static bool nil_constant_type(void)
{
    const char *source = "type M = module var cells: collection of SignedInt const seed := cells.nil end M";
    SemanticContext c;
    TokenBuffer tokens = {0};
    bool initialized = semantic_init(&c, stderr);
    bool scanned = lexer_scan("nil constant.euc", source, strlen(source), &tokens, stderr);
    bool ok = initialized && scanned && semantic_check_declarations(&c, &tokens);
    if (scanned) token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&c) && semantic_check_expressions(&c);
    if (ok) {
        AstNode *body = c.program->as.program.declarations->as.declaration.type;
        AstNode *seed = body->as.type_form.members->next->as.declaration.value;
        AstNode *value = seed->symbol->declaration->as.declaration.value;
        ConstantValue constant = constant_evaluate(value, &c.diagnostics);
        ExpressionType type = semantic_expression_type(&c, value);
        ok = constant.kind == CONSTANT_NIL && constant.pointer_type &&
            type.kind == TYPE_POINTER && type.identity == constant.pointer_type && !type.denotes_type;
    }
    if (!ok) fputs("FAIL: intrinsic nil constant value and type\n", stderr);
    if (initialized) semantic_destroy(&c);
    return ok;
}

int main(void)
{
    static const Test tests[] = {
        {"type Resource = module finally begin end finish end Resource "
         "function Create returns result: Resource = begin end Create",
         "function result type containing final actions is not assignable", false},
        {"type Resource = module finally begin end finish end Resource type Alias = Resource "
         "function Create returns result: Alias = begin end Create",
         "function result type containing final actions is not assignable", false},
        {"type Resource = module finally begin end finish end Resource "
         "function Create returns result: array 1 .. 1 of Resource = begin end Create",
         "function result type containing final actions is not assignable", false},
        {"type Resource = module finally begin end finish end Resource "
         "function Create returns result: record var member: Resource end record = "
         "imports(Resource) begin end Create",
         "function result type containing final actions is not assignable", false},
        {"type TestRange = Char.first .. Char.last "
         "type TestBox(n: Char) = n .. n "
         "var letter: TestBox(TestRange.Succ($B)) := $C", NULL, true},
        {"type TestInput(n: Integer) = array 1 .. n of SignedInt "
         "type TestRange(seed: TestInput(parameter)) = 0 .. 5",
         "'parameter' requires a routine parameter type, not a prototype declaration", false},
        {"type TestInput(n: Integer) = module exports (:=) end TestInput "
         "type TestRange(seed: TestInput(parameter)) = 0 .. 5",
         "'parameter' requires a routine parameter type, not a prototype declaration", false},
        {"type TestInput(n: Integer) = array 1 .. n of SignedInt "
         "type TestOwner(n: Integer) = module imports (TestInput) procedure Check(readonly data: TestInput(parameter)) = "
         "begin end Check end TestOwner", NULL, true},
        {"type TestInput = record var limit: Boolean end TestInput "
         "type TestRange(seed: TestInput) = 0 .. seed.limit",
         "subrange bounds must be values of the same simple type", false},
        {"type TestInput = record var limit: SignedInt end TestInput "
         "type TestRange(seed: TestInput) = 0 .. seed.limit + true",
         "operator '+' requires Integer operands; found Boolean", false},
        {"type TestInput = module exports (Read) function Read returns result: Boolean = "
         "begin return (true) end Read end TestInput "
         "type TestRange(seed: TestInput) = 0 .. seed.Read",
         "subrange bounds must be values of the same simple type", false},
        {"var c: counted collection of SignedInt var p: ^c const n := p^.refCount", NULL, false},
        {"var c: checkable collection of SignedInt var p: ^c const n := p^.refCount", NULL, false},
        {"var c: counted collection of SignedInt var p: ^c const n := c(p).refCount", NULL, false},
        {"var c: collection of SignedInt var p: ^c const n := p^.refCount", "refCount requires", false},
        {"var c: counted collection of SignedInt var p: ^c procedure Bad = imports (c, p) begin p^.refCount := 0 end Bad", "constant", false},
        {"var c: counted collection of SignedInt var p: ^c procedure Clear = imports (c, var p) begin p := c.nil end Clear", "assignment zone", false},
        {"imports (var systemZone) var c: counted collection of SignedInt var p: ^c procedure Clear = imports (c, var p, var systemZone) begin p := c.nil end Clear", NULL, false},

        {"var c: collection of SignedInt const wrong := c = c", "no value operators", false},
        {"type TestC = collection of SignedInt const wrong := TestC.nil", "require a collection variable", false},
        {"var c: collection of SignedInt var p: ^c const wrong := p in 1 .. 3", "does not accept pointer", false},

        {"var cells: collection of SignedInt type Link = ^cells var p: Link := cells.nil const yes := p = cells.nil", NULL, false},
        {"var cells: collection of SignedInt type Item = cells.ObjectType var value: Item := 42", NULL, true},
        {"var cells: collection of SignedInt var p: ^cells var value: SignedInt := p^", NULL, false},
        {"var cells: collection of SignedInt var p: ^cells var value: SignedInt := cells(p)", NULL, false},
        {"var cells: collection of Integer", "Integer subrange", false},
        {"var first,second: collection of SignedInt var p: ^first := second.nil", "requires pointer", false},
        {"var cells: collection of SignedInt var p: ^cells const wrong := p < cells.nil", "pointer comparison", false},
        {"var cells: collection of SignedInt var p: ^cells const wrong := p + 1", "pointer comparison", false},
        {"var cells: collection of SignedInt type Link = ^cells var a: array Link of Char", "simple type", false},
        {"var cells: collection of SignedInt const value := cells", "collections cannot define constant", false},
        {"type TestR = record var value: collection of SignedInt end TestR", "must not be a collection", false},
        {"var a: array 1 .. 2 of collection of SignedInt", "must not be a collection", false},
        {"var a: collection of collection of SignedInt", "must not be a collection", false},
        {"var n: SignedInt type TestP = ^n", "collection variable", false},
        {"type TestC = collection of SignedInt type TestP = ^TestC", "collection variable", false},
        {"var input: UnsignedInt const maximum := input var c: counted maximum collection of SignedInt", "manifest UnsignedInt", false},
        {"var c: counted collection of SignedInt var p: ^c procedure Bad = imports (var c, var p) begin c.Free(p) end Bad", "do not have a Free", false},
        {"var zone: SignedInt var c: collection of SignedInt in zone", "machine-dependent module variable", false},
        {"type TestZ = machine dependent module end TestZ var zone: TestZ var c: collection of SignedInt in zone", "requires exported storageBlocks", false},
        {"type TestZ = machine dependent module exports (Block, TestP, storageBlocks, Allocate, Deallocate) "
         "type Block = record var theStorage: StorageUnit end Block "
         "var storageBlocks: collection of Block type TestP = ^storageBlocks "
         "procedure Allocate(size, alignment: UnsignedInt, var pointer: TestP) = begin end Allocate "
         "procedure Deallocate(pointer: TestP, size: UnsignedInt) = begin end Deallocate end TestZ "
         "var zone: TestZ var c: collection of SignedInt in zone", NULL, false},

        {"type TestS = set of 1 .. 3 const yes := true or (1 in TestS(1000))", NULL, false},
        {"type TestS = set of 1 .. 3 var guard: Boolean const yes := guard or (1 in TestS(1000))", NULL, false},
        {"type TestS = set of 1 .. 3 const yes := false or (1 in TestS(1000))", "set element is outside the base type range", false},
        {"const invalid := 1 in 2", "membership requires a set value or an index type", false},
        {"type TestS = set of Boolean procedure p = imports (TestS) begin for b in TestS; loop end loop end p",
         "set generator requires a set value, found a type", false},
        {"type TestS(n: Integer) = set of 1 .. n var s: TestS(129)", NULL, true},
        {"type TestS(n: Integer) = set of 1 .. n type TestT = TestS(129) var s: TestT := TestT(1, 129)", NULL, true},
        {"type TestS(n: Integer) = set of 1 .. n type TestT = TestS(129) var s: TestT := TestT(130)", "set element is outside the base type range", false},
        {"type TestP(n: Integer) = record var s: set of 1 .. n end TestP var p: TestP(5)", NULL, true},
        {"var sourceValue: SignedInt const k := sourceValue type TestS(n: Integer) = set of 1 .. n var s: TestS(k)", "set base type must be manifest", false},
        {"var n: SignedInt const k := n type TestP(m: Integer) = record var s: set of 1 .. m end TestP var p: TestP(k)", "set base type must be manifest", false},
        {"type TestS(n: Integer) = set of 1 .. n type TestT = TestS(129) const s := TestT(1, 65) type TestB = s.ItsType.BaseType const value: TestB := 65", NULL, true},
        {"type TestS(n: Integer) = set of 1 .. n var s: TestS(129) := TestS(129)", "initializer requires set; found type set", false},
        {"type TestS = set of Boolean type TestT = set of Char const x := TestS() = TestT()", "operator '=' requires values of the same set type", false},
        {"type TestE = (a, b) type TestF = (a1, b1) type TestS = set of TestE type TestT = set of TestF var s: TestS := TestT()", "initializer requires a set with the same base type", false},
        {"type TestS = set of Boolean const n := -TestS()", "operator '-' requires Integer operands; found set", false},
        {"type TestS = set of Boolean const n := TestS() or TestS()", "operator 'or' is not defined for sets", false},
        {"type TestS = set of Boolean const n := TestS() -> TestS()", "operator '->' is not defined for sets", false},
        {"type TestS = set of Boolean const n := TestS() in TestS()", "set membership requires a simple value compatible", false},
        {"type TestS = set of Boolean const n := TestS + TestS", "operator '+' requires values of the same set type", false},
        {"type TestE = (a, b) type TestS = set of TestE type TestT = set of TestE const n := TestS(a) + TestT(b)", NULL, false},
        {"type TestS = set of 1 .. 3 procedure p(readonly s: TestS) = begin end p procedure q = imports (TestS, p) begin var value: TestS := TestS(1) p(value) end q", NULL, false},
        {"type TestS = set of 1 .. 3 type TestT = set of 1 .. 4 procedure p(readonly s: TestS) = begin end p procedure q = imports (TestT, p) begin var value: TestT := TestT(1) p(value) end q", "argument for parameter 's' requires a set with the same base type", false},
        {"type TestS = set of 1 .. 3 type TestT = set of 1 .. 4 function f returns r: TestS = imports (TestT) begin return (TestT(1)) end f", "function return requires a set with the same base type", false},
        {"type TestE = (red, blue) type TestS = set of TestE procedure p = imports (TestS) begin for c in TestS(all); loop const invalid := c + 1 end loop end p", "operator '+' requires Integer operands; found enumeration", false},
        {"procedure Bad(lo, hi: StorageUnit) = begin type TestRange = lo .. hi end Bad", "subrange bounds require ordered simple values; found StorageUnit and StorageUnit", false},
        {"var cells: collection of SignedInt type TestLink = ^cells procedure Bad(lo, hi: TestLink) = begin type TestRange = lo .. hi end Bad", "subrange bounds require ordered simple values; found pointer and pointer", false},
        {"type TestRecord = record var value: SignedInt end TestRecord procedure Bad(lo, hi: TestRecord) = begin type TestRange = lo .. hi end Bad", "subrange bounds require ordered simple values; found record and record", false},
        {"type TestS = set of 1 .. 2 type TestT = set of 1 .. 3 type TestR = TestS() .. TestT()", "subrange bounds require ordered simple values", false},
        {"type Library = module exports (TestS with (BaseType with (:=))) type TestS = set of Boolean end Library type TestB = Library.TestS.BaseType var b: TestB := true", NULL, false},
        {"type TestS = set of Boolean var s: TestS := TestS()", NULL, false},
        {"type TestS = set of -5 .. 130 var s: TestS := TestS(-5, 0 .. 64, 130, -5)", NULL, false},
        {"type TestS = set of Boolean var s: TestS := TestS(all)", NULL, false},
        {"type TestS = set of Boolean var s: TestS := TestS(Boolean)", NULL, false},
        {"type TestS = set of 1 .. 0 var s: TestS := TestS(all, 5 .. 4)", NULL, false},
        {"type TestE = (red, green, blue) type TestS = set of TestE const s := TestS(red, green .. blue)", NULL, false},
        {"type TestE = (red, green, blue) type TestS = set of TestE const s := TestS(TestE)", NULL, false},
        {"type TestS = set of $A .. $Z const s := TestS($A, $Z) const yes := $M in s", NULL, false},
        {"type TestS = set of 0 .. 1000 type TestB = TestS.BaseType const n: TestB := 42", NULL, true},
        {"type TestS = set of Boolean type TestA = TestS type TestB = TestA.BaseType var b: TestB := true", NULL, false},
        {"type TestS = set of Boolean const s := TestS(true) type TestB = s.ItsType.BaseType var b: TestB := false", NULL, false},
        {"type TestS = set of 0 .. 100 type TestT = set of 0 .. 50 + 50 var a: TestS := TestT(0, 100)", NULL, false},
        {"type TestS = set of Boolean var a: TestS := TestS(true) const b := a + TestS(false) const c := a - b const d := a * b const e := a xor b", NULL, false},
        {"type TestS = set of Boolean const a := TestS(true) const b := TestS(false) const eq := a = b const ne := a not = b const sub := a <= b const sup := a >= b", NULL, false},
        {"type TestS = set of Boolean const a := TestS(true) const yes := true in a const no := false not in a", NULL, false},
        {"type TestS = set of Boolean function f(n: TestS) returns r: TestS = imports (TestS) begin return (n + TestS(true)) end f", NULL, false},
        {"type TestS = set of Boolean procedure p(var a: TestS, readonly b: TestS) = begin a := b end p", NULL, false},
        {"type TestS = set of Boolean type TestR = record var s: TestS end TestR type TestA = array 1 .. 2 of TestS", NULL, false},
        {"type TestS = set of Boolean procedure p = imports (TestS) begin for b in TestS(all); loop assert (b or not b) end loop end p", NULL, false},
        {"type TestS = set of 1 .. 129 procedure p = imports (TestS) begin for n in TestS(all); loop const x := n + 1 end loop end p", NULL, false},
        {"type TestS = set of SignedInt var s: TestS := TestS(SignedInt.first, SignedInt.last)", NULL, false},
        {"type TestS = set of UnsignedInt const s := TestS(18446744073709551615)", NULL, false},
        {"type TestS = set of Integer", "set base requires a finite simple type", false},
        {"type TestS = set of StorageUnit", "set base requires a finite simple type", false},
        {"type TestR = record end TestR type TestS = set of TestR", "set base requires a finite simple type", false},
        {"type TestA = array 1 .. 2 of Char type TestS = set of TestA", "set base requires a finite simple type", false},
        {"type TestS = set of Boolean type TestT = set of TestS", "set base requires a finite simple type", false},
        {"const b := true type TestS = set of b", "set base requires a finite simple type", false},
        {"var n: SignedInt const limit := n type TestS = set of 0 .. limit", "set base type must be manifest", false},
        {"type TestS = set of 1 .. 3 const s := TestS(0)", "set element is outside the base type range", false},
        {"type TestS = set of 1 .. 3 const s := TestS(4)", "set element is outside the base type range", false},
        {"type TestS = set of 1 .. 3 const s := TestS(0 .. 2)", "set element is outside the base type range", false},
        {"type TestS = set of 1 .. 3 const s := TestS(2 .. 4)", "set element is outside the base type range", false},
        {"type TestS = set of 1 .. 0 const s := TestS(1)", "set element is outside the base type range", false},
        {"type TestS = set of Boolean const s := TestS(1)", "set element requires a value or simple type compatible", false},
        {"type TestS = set of 1 .. 3 const s := TestS(true)", "set element requires a value or simple type compatible", false},
        {"type TestE = (red, blue) type TestF = (one, two) type TestS = set of TestE const s := TestS(one)", "set element requires a value or simple type compatible", false},
        {"type TestS = set of 1 .. 3 const s := TestS(Integer)", "set element type requires a finite simple type", false},
        {"type TestS = set of Boolean const s := TestS(TestS(true))", "set element requires a value or simple type compatible", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s + 1", "operator '+' requires values of the same set type", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s div s", "operator 'div' is not defined for sets", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s mod s", "operator 'mod' is not defined for sets", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s < s", "operator '<' is not defined for sets", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s > s", "operator '>' is not defined for sets", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := s and s", "operator 'and' is not defined for sets", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := not s", "operator 'not' requires Boolean operands; found set", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := 1 in s", "set membership requires a simple value compatible", false},
        {"type TestS = set of Boolean const s := TestS(true) const x := true in TestS", "set membership requires a simple value compatible", false},
        {"type TestS = set of 1 .. 2 type TestT = set of 1 .. 3 const x := TestS() + TestT()", "operator '+' requires values of the same set type", false},
        {"type TestS = set of 1 .. 2 type TestT = set of 1 .. 3 var s: TestS := TestT()", "initializer requires a set with the same base type", false},
        {"type TestS = set of Boolean var s: TestS := true", "initializer requires set; found Boolean", false},
        {"type TestS = set of Boolean var b: Boolean := TestS()", "initializer requires Boolean; found set", false},
        {"type TestS = set of Boolean var s: TestS := TestS", "initializer requires set; found type set", false},
        {"type TestS = set of Boolean type TestA = array TestS of Char", "array index declaration requires a simple type", false},

        {"type TestR(tag: Boolean) = record case tag of true => var value: SignedInt end true "
            "false => var value: Char end false end case end TestR "
            "procedure read(readonly a: TestR(parameter)) = imports (TestR) begin "
            "const b: TestR(a.itsTag) := (42) const bad := b.itsTag + 1 end read",
            "operator '+' requires Integer operands; found Boolean", false},
        {"type TestA = array 1 .. 2 of SignedInt type TestR(seed: TestA) = record end TestR",
            NULL, false},
        {"type TestP = record var x: SignedInt end TestP type TestR(seed: TestP) = record end TestR",
            NULL, false},
        {"type TestN = SignedInt type TestR(seed: TestN) = record const tag := seed end TestR",
            NULL, false},
        /* Deliberately invalid Integer storage checks. */
        {"var x: Integer", "variables of type Integer are not allowed", false},
        {"type Number = Integer var x: Number", "type 'Number' is an alias of Integer", false},
        {"procedure p(var n: Integer) = begin end p", "variable parameter requires an Integer subrange", false},
        {"procedure p(readonly n: Integer) = begin end p", "variable parameter requires an Integer subrange", false},
        {"function f returns r: Integer = begin r := 1 end f", "function result variable requires an Integer subrange", false},
        {"type TestA = array 1 .. 2 of Integer", "array component type requires an Integer subrange", false},
        {"type TestA = array Integer of SignedInt", "array index type requires a finite Integer subrange", false},
        {"type TestR = record var n: Integer end TestR", "variables of type Integer are not allowed", false},
        {"type Number = Integer const x: Number := 42", NULL, false},
        {"procedure p(n: Integer) = begin const copy: Integer := n end p", NULL, false},

        {"const n := 2 + 3 * 4 const b := n > 3", NULL, false},
        {"var x: SignedInt := 1 var b: Boolean := false", NULL, true},
        {"var x: Char := $é", NULL, false},
        {"type Small = 1 .. 3 var x: Small := 2", NULL, true},
        {"type TestB = Boolean type Alias = TestB var b: Alias := true", NULL, false},
        {"type TestE = (red, blue) var x: TestE := red const b := x < blue", NULL, false},
        {"type TestE = (red, blue) type Alias = TestE var x: Alias := blue", NULL, false},
        {"const x := 1 + true", "operator '+' requires Integer operands; found Boolean", false},
        {"const x := true + 1", "operator '+' requires Integer operands; found Boolean", false},
        {"const x := -true", "operator '-' requires Integer operands; found Boolean", false},
        {"const x := not 1", "operator 'not' requires Boolean operands; found Integer", false},
        {"const x := true and 1", "operator 'and' requires Boolean operands; found Integer", false},
        {"const x := 1 or false", "operator 'or' requires Boolean operands; found Integer", false},
        {"const x := true -> 1", "operator '->' requires Boolean operands; found Integer", false},
        {"const x := 1 xor 2", "operator 'xor' requires set operands", false},
        {"const x := $A + 1", "operator '+' requires Integer operands; found Char", false},
        {"const x := 1 = true", "comparison requires compatible values; found Integer and Boolean", false},
        {"const x := $A = 1", "comparison requires compatible values; found Char and Integer", false},
        {"type TestE = (red, blue) type TestF = (one, two) const x := red = one",
         "right operand belongs to a different enumeration", false},
        {"var x: Boolean := 1", "initializer requires Boolean; found Integer", false},
        {"const x: Char := true", "initializer requires Char; found Boolean", false},
        {"type TestE = (red, blue) type TestF = (one, two) var x: TestE := one",
         "initializer requires enumeration; found enumeration", false},
        {"const x := Integer", "initializer requires Integer; found type Integer", false},
        {"const x := 1 + Integer", "operator '+' requires Integer operands; found type Integer", false},
        {"const x := Integer = Integer", "comparison requires compatible values", false},
        {"const x := false and (1 div 0 = 0)", NULL, false},
        {"const x := false and (1 + true = 0)", "operator '+' requires Integer operands", false},
        {"procedure p = begin var x: SignedInt := 1 x := x + 2 end p", NULL, true},
        {"procedure p = begin var x: SignedInt x := false end p",
         "assignment requires Integer; found Boolean", false},
        {"procedure p = begin var x: Char x := $A end p", NULL, false},
        {"procedure p = begin if true then elseif false then else end if end p", NULL, false},
        {"procedure p = begin if 1 then end if end p", "if condition requires Boolean; found Integer", false},
        {"procedure p = begin loop exit when false end loop end p", NULL, false},
        {"procedure p = begin loop exit when 1 end loop end p", "exit condition requires Boolean; found Integer", false},
        {"procedure p = begin assert (true) end p", NULL, false},
        {"procedure p = begin assert (3) end p", "assertion condition requires Boolean; found Integer", false},
        {"type TestV(n: Integer) = array 1 .. 2 of SignedInt var a: TestV(true)",
         "argument for prototype parameter 'n' requires Integer; found Boolean", false},
        {"type TestV(n: 1 .. 3) = array 1 .. n of SignedInt var a: TestV(4)",
         "argument for prototype parameter 'n' is outside the declared subrange", false},
        {"type TestV(n: Integer, k: 0 .. n) = array 1 .. n of SignedInt var a: TestV(3, 4)",
         "argument for prototype parameter 'k' is outside the declared subrange", false},
        {"type TestV(n: Integer) = array 1 .. 2 of SignedInt "
         "function make returns r: TestV(3) = begin end make "
         "const a := make const wrong := a.n and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type TestV(n: Integer) = array 1 .. 2 of SignedInt "
         "function make returns r: TestV(3) = begin end make "
         "const wrong := make.n and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type TestP(m: Integer) = record var x: SignedInt end TestP "
         "type TestV(n: Integer) = array 1 .. 2 of TestP(n) "
         "function make returns r: TestV(3) = begin end make "
         "const a := make const wrong := a(1).m and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type TestR = record var x: SignedInt end TestR "
         "function Make(n: Integer) returns r: TestR = begin end Make type TestT = Make(1).ItsType",
         "ItsType requires a named variable or constant", false},
        {"type TestR = record var x: SignedInt end TestR "
         "function Make returns r: TestR = begin end Make type TestT = Make.ItsType",
         "ItsType requires a named variable or constant", false},
        {"type TestR = record var x: SignedInt end TestR "
         "function Make returns r: TestR = begin end Make const saved := Make type TestT = saved.ItsType", NULL, true},
        {"type TestR = record var x: SignedInt end TestR var a: array 1 .. 2 of TestR type TestT = a(1).ItsType", NULL, true},
        {"type TestR = record var x: SignedInt end TestR var cells: collection of TestR var p: ^cells type TestT = p^.ItsType", NULL, false},
        {"type TestS = set of 1 .. 3 type TestT = TestS(1).ItsType",
         "ItsType requires a named variable or constant", false},
        {"var a: array 1 .. 2 of SignedInt var b: a.ItsType const wrong := b(1) and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type TestR = record var x: SignedInt end TestR var a: TestR var b: a.ItsType const wrong := b.x and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type Cell = module exports (Read) function Read returns r: SignedInt = begin return (42) end Read end Cell "
         "var a: array 1 .. 2 of Cell var b: a.ComponentType const wrong := b.Read and true",
         "operator 'and' requires Boolean operands; found Integer", false},
        {"type TestR = record var x: SignedInt end TestR var r: TestR const x := r", NULL, true},
        {"type TestR(n: Integer) = record var data: array 1 .. n of SignedInt end TestR "
         "var input: SignedInt const length := input var r: TestR(length)", NULL, true},
        {"type TestR(n: Integer) = record var x: SignedInt := n end TestR "
         "var a: TestR(21) var b: TestR(42) const x := a.x + b.x", NULL, true},
        {"type TestR(n: Integer) = record var x: SignedInt end TestR "
         "procedure p = imports (TestR) begin var r: TestR(2) r.x := false end p",
         "assignment requires Integer; found Boolean", false},
        {"type TestR(n: Integer) = record var x: SignedInt end TestR "
         "var r: TestR(2) const wrong := r.n + true",
         "operator '+' requires Integer operands; found Boolean", false},
        {"const x := 'text'", NULL, true},
        {"function f(n: Integer) returns r: SignedInt = begin return (n) end f "
         "var x: SignedInt := f(2)", NULL, true},
        {"function f(n: Integer) returns r: SignedInt = begin return (n) end f "
         "var x: SignedInt := f(false)", "parameter 'n' of 'f' is declared here", false},
        {"function f returns r: Boolean = begin return (1) end f",
         "function return requires Boolean; found Integer", false},
        {"procedure p = begin return (1) end p",
         "return with a value requires a function result declaration", false},
        {"procedure p = begin end p const value := p",
         "initializer requires a value; this routine has no result", false},
        {"function f returns r: SignedInt = begin return (1) end f var x: f",
         "declaration requires a type, found a value of type Integer", false},
        {"type TestA = 1 .. 3 type TestB = 2 - 1 .. 3 "
         "procedure p(var x: TestB) = begin end p "
         "procedure q = imports (TestA, p) begin var x: TestA p(x) end q", NULL, false},
        {"type TestA = 1 .. 3 type TestB = 1 .. 4 "
         "procedure p(var x: TestB) = begin end p "
         "procedure q = imports (TestA, p) begin var x: TestA p(x) end q",
         "reference parameter requires identical scalar types, including subrange bounds", false},
        {"type TestA = 1 .. 3 type TestB = 2 .. 3 "
         "procedure p(readonly x: TestB) = begin end p "
         "procedure q = imports (TestA, p) begin var x: TestA p(x) end q",
         "reference parameter requires identical scalar types, including subrange bounds", false},
        {"procedure p(n: Integer, var x: 1 .. n) = begin end p "
         "procedure q(n: Integer, var x: 1 .. n) = imports (p) begin p(n, x) end q",
         NULL, true},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt a(1) := 42 "
         "assert (a(1) = 42) end p", NULL, true},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt a(true) := 42 end p",
         "array index requires Integer; found Boolean", false},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt a(1) := true end p",
         "assignment requires Integer; found Boolean", false},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt const n := a(1, 2) end p",
         "array access requires exactly one index", false},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt const n := a + 1 end p",
         "operator '+' requires Integer operands; found array", false},
        {"procedure p = begin var a: array 1 .. 3 of SignedInt var n: SignedInt := a end p",
         "initializer requires Integer; found array", false},
        {"const n := true var a: array n of SignedInt",
         "array index declaration requires a simple type", false},
        {"const n := 1 var a: array 1 .. 3 of n",
         "array component declaration requires a type", false},
        {"const a: array 1 .. 2 of SignedInt := (21, 42)", NULL, true},
        {"const a: array 1 .. 1 of SignedInt := (42)", NULL, true},
        {"const a: array 1 .. 2 of SignedInt := (21, true)",
         "array constant component requires Integer; found Boolean", false},
        {"var n: SignedInt const a: array 1 .. 2 of SignedInt := (n, 42)",
         "array constant components must be manifest", false},
        {"const a: array 1 .. 2 of SignedInt := ((1, 2), 42)",
         "array constant component requires Integer; found a structured constant", false},
        {"const a: array 1 .. 1 of SignedInt := (42) type Bad = a .. a",
         "subrange bounds require ordered simple values", false},
        {"type Proof = module abstraction function Model(x: MathematicalDomain) "
         "returns r: MathematicalValue = begin var values: set of Missing "
         "var text: String(Unknown(1)) return (Undefined) end Model "
         "invariant (true) end Proof", NULL, false},
        {"type Value(n: Integer) = pre (n not = 0) array 1 .. (10 div n) of SignedInt "
         "var data: Value(0)", "type precondition is false", false},
        {"type Base(n: Integer) = record var value: SignedInt end Base "
         "type Value(n: Integer) = pre (n > 1) Base(n) var first: Base(1) var second: Value(1)",
         "type precondition is false", false},
        {"const n := 1 type Wrong = n",
         "declaration requires a type, found a value of type Integer", false}
    };
    size_t failures = !annotations() + !projected_namespace_constant() + !nil_constant_type(), count = 3;
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        size_t capacity = strlen(tests[i].body) + 64;
        char *source = malloc(capacity);
        if (!source) return EXIT_FAILURE;
        /* Zone fixtures declare their machine-dependent type in M. */
        const char *machine = strstr(tests[i].body, "type TestZ = machine dependent module") ? "machine dependent " : "";
        snprintf(source, capacity, "type M = %smodule %s end M", machine, tests[i].body);
        failures += !check(source, tests[i].diagnostic, tests[i].deferred);
        count++;
        free(source);
    }
    const char *located = "type M = module\n"
        "type TestInput(n: Integer) = array 1 .. n of SignedInt\n"
        "type TestRange(seed: TestInput(parameter)) = 0 .. 5\nend M";
    failures += !check(located,
        "project with spaces/types.euc:3:32: error: 'parameter' requires a routine parameter type, not a prototype declaration [Report 10]\n", false);
    count++;
    located = "type M = module\nprocedure p = begin\nvar x: SignedInt\nx := true\nend p\nend M";
    failures += !check(located,
        "project with spaces/types.euc:4:6: error: assignment requires Integer; found Boolean [Report 9.1.1]\n", false);
    count++;
    located = "type M = module\nfunction f(n: Integer) returns r: SignedInt =\n"
        "begin return (n) end f\nvar result: SignedInt := f(true)\nend M";
    failures += !check(located,
        "project with spaces/types.euc:4:28: error: argument for parameter 'n' requires Integer; found Boolean [Report 8.2]\n"
        "project with spaces/types.euc:2:12: note: parameter 'n' of 'f' is declared here\n", false);
    count++;
    located = "type M = module\ntype TestS = set of 1 .. 2\n"
        "type TestT = set of 1 .. 3\nvar value: TestS := TestT()\nend M";
    failures += !check(located,
        "project with spaces/types.euc:4:21: error: initializer requires a set with the same base type\n"
        "project with spaces/types.euc:2:21: note: destination set base type is defined here\n"
        "project with spaces/types.euc:3:21: note: source set base type is defined here\n", false);
    count++;
    located = "type M = module\ntype TestS = set of 1 .. 3\nconst bad := TestS(4)\nend M";
    failures += !check(located,
        "project with spaces/types.euc:3:20: error: set element is outside the base type range [Report 8]\n", false);
    count++;
    size_t terms = 10000;
    char *large = malloc(terms * 4 + 100);
    if (!large) return EXIT_FAILURE;
    size_t length = (size_t)sprintf(large, "type M = module const value := 0");
    for (size_t i = 0; i < terms; i++) length += (size_t)sprintf(large + length, " + 1");
    strcpy(large + length, " end M");
    failures += !check(large, NULL, false);
    count++;
    free(large);
    printf("%zu expression type tests, %zu failures\n", count, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
