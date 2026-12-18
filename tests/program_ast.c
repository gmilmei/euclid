#include "ast.h"
#include <stdlib.h>
#include <string.h>

static size_t failures;

#define CHECK(value) do { if (!(value)) { \
    fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #value); \
    failures++; goto cleanup; \
} } while (0)

static bool named(const AstNode *node, const char *name)
{
    return node && node->kind == AST_NAME && strcmp(node->as.text.data, name) == 0;
}

static void structure_test(void)
{
    const char *source =
        "include Runtime from 'runtime.euc' "
        "type I = 1 .. 10 "
        "type M = module exports (p) "
        "const n: I := (1 + 2) * 3 "
        "var x(at 0): I := 1 "
        "function f(a, b: I, readonly c: J) returns r: I = "
        "pre (a > 0) post (r > 0) begin return (a + b) when c end f "
        "procedure p(var y: I) = begin var i: I := 1 "
        "if y > 0 then y := f(y, i, true) "
        "elseif y = 0 then y := 1 else assert (y < 0) end if "
        "for j decreasing in I loop y := j end loop "
        "case y of 1, 2 => exit when y = 1 end 1 "
        "otherwise => return end case end p end M";
    TokenBuffer tokens;
    AstContext context;
    ast_context_init(&context, stderr);
    CHECK(lexer_scan("structure.euc", source, strlen(source), &tokens, stderr));
    AstNode *root = ast_parse_program(&context, &tokens);
    CHECK(root && root->kind == AST_PROGRAM);
    AstNode *include = root->as.program.includes;
    CHECK(include && named(include->as.include.names, "Runtime"));
    CHECK(strcmp(include->as.include.path->as.literal.text, "'runtime.euc'") == 0);
    AstNode *decl = root->as.program.declarations;
    CHECK(decl && decl->kind == AST_TYPE_DECL && named(decl->as.declaration.names, "I"));
    CHECK(decl->as.declaration.type->kind == AST_RANGE);
    decl = decl->next;
    CHECK(decl && named(decl->as.declaration.names, "M"));
    AstNode *module = decl->as.declaration.type;
    CHECK(module && module->kind == AST_MODULE_TYPE && named(module->end_name, "M"));
    CHECK(module->as.type_form.exports->as.list.items->kind == AST_EXPORT_ITEM);
    AstNode *constant = module->as.type_form.members;
    CHECK(constant && constant->kind == AST_CONST_DECL);
    CHECK(constant->as.declaration.value->kind == AST_BINARY &&
          constant->as.declaration.value->as.binary.op == AST_MULTIPLY);
    AstNode *variable = constant->next;
    CHECK(variable && variable->kind == AST_VAR_DECL);
    CHECK(variable->as.declaration.address->kind == AST_ADDRESS);
    CHECK(variable->as.declaration.value->kind == AST_LITERAL);
    AstNode *function = variable->next;
    CHECK(function && function->kind == AST_FUNCTION_DECL);
    AstNode *parameter = function->as.declaration.parameters->as.list.items;
    CHECK(parameter && parameter->kind == AST_PARAMETER &&
          parameter->flags & AST_FLAG_CONST);
    CHECK(named(parameter->as.declaration.names, "a") &&
          named(parameter->as.declaration.names->next, "b"));
    CHECK(parameter->next && parameter->next->flags & AST_FLAG_READONLY);
    CHECK(named(function->as.declaration.result->as.declaration.names, "r"));
    AstNode *body = function->as.declaration.body;
    CHECK(body && body->kind == AST_ROUTINE_BODY && named(body->end_name, "f"));
    CHECK(body->as.routine.pre->kind == AST_PRECONDITION &&
          body->as.routine.post->kind == AST_POSTCONDITION);
    AstNode *scope = body->as.routine.body->as.single.value;
    CHECK(scope && scope->kind == AST_SCOPE);
    AstNode *transfer = scope->as.scope.statements;
    CHECK(transfer && transfer->kind == AST_RETURN &&
          transfer->as.transfer.value->kind == AST_BINARY &&
          named(transfer->as.transfer.guard, "c"));
    AstNode *procedure = function->next;
    CHECK(procedure && procedure->kind == AST_PROCEDURE_DECL);
    CHECK(procedure->as.declaration.parameters->as.list.items->flags & AST_FLAG_VAR);
    scope = procedure->as.declaration.body->as.routine.body->as.single.value;
    CHECK(scope->as.scope.declarations->kind == AST_VAR_DECL);
    AstNode *conditional = scope->as.scope.statements;
    CHECK(conditional && conditional->kind == AST_IF);
    AstNode *branch = conditional->as.list.items;
    CHECK(branch && branch->kind == AST_BRANCH && branch->next && branch->next->next);
    CHECK(branch->next->next->flags & AST_FLAG_OTHERWISE);
    AstNode *loop = conditional->next;
    CHECK(loop && loop->kind == AST_FOR && loop->flags & AST_FLAG_DECREASING);
    CHECK(named(loop->as.for_stmt.name, "j"));
    AstNode *selection = loop->next;
    CHECK(selection && selection->kind == AST_CASE);
    AstNode *arm = selection->as.case_stmt.arms;
    CHECK(arm && arm->as.arm.labels->as.list.items->next);
    CHECK(arm->as.arm.end_label && arm->as.arm.end_label->kind == AST_LITERAL);
    CHECK(arm->as.arm.body->as.scope.statements->kind == AST_EXIT);
    CHECK(arm->as.arm.body->as.scope.statements->as.transfer.guard);
    CHECK(arm->next && arm->next->flags & AST_FLAG_OTHERWISE);
    token_buffer_free(&tokens);
    CHECK(named(module->end_name, "M"));
cleanup:
    token_buffer_free(&tokens);
    ast_context_destroy(&context);
}

static char *read_file(const char *path, size_t *length)
{
    FILE *stream = fopen(path, "rb");
    if (!stream) return NULL;
    if (fseek(stream, 0, SEEK_END) != 0) { fclose(stream); return NULL; }
    long end = ftell(stream);
    if (end < 0) { fclose(stream); return NULL; }
    rewind(stream);
    char *text = malloc((size_t)end + 1);
    if (!text) { fclose(stream); return NULL; }
    *length = fread(text, 1, (size_t)end, stream);
    bool ok = *length == (size_t)end && !ferror(stream);
    fclose(stream);
    if (!ok) { free(text); return NULL; }
    text[*length] = 0;
    return text;
}

static char *dump(const AstNode *root)
{
    FILE *stream = tmpfile();
    if (!stream) return NULL;
    if (!ast_dump(stream, root)) { fclose(stream); return NULL; }
    long end = ftell(stream);
    if (end < 0) { fclose(stream); return NULL; }
    rewind(stream);
    char *text = malloc((size_t)end + 1);
    if (!text) { fclose(stream); return NULL; }
    size_t length = fread(text, 1, (size_t)end, stream);
    bool ok = length == (size_t)end && !ferror(stream);
    fclose(stream);
    if (!ok) { free(text); return NULL; }
    text[length] = 0;
    return text;
}

static bool balanced(const char *text)
{
    size_t depth = 0;
    bool quoted = false, escape = false;
    for (; *text; text++) {
        if (quoted) {
            if (escape) escape = false;
            else if (*text == '\\') escape = true;
            else if (*text == '"') quoted = false;
        } else if (*text == '"') quoted = true;
        else if (*text == '(') depth++;
        else if (*text == ')') { if (!depth) return false; depth--; }
    }
    return !depth && !quoted;
}

static void fixture_test(const char *path)
{
    size_t length;
    char *source = read_file(path, &length);
    char *first = NULL, *second = NULL;
    TokenBuffer tokens = {0};
    AstContext context;
    ast_context_init(&context, stderr);
    CHECK(source);
    CHECK(lexer_scan(path, source, length, &tokens, stderr));
    AstNode *root = ast_parse_program(&context, &tokens);
    CHECK(root && root->kind == AST_PROGRAM);
    first = dump(root);
    CHECK(first && balanced(first));
    for (size_t mode = 0; mode < 3; mode++) {
        token_buffer_free(&tokens);
        ast_context_destroy(&context);
        ast_context_init(&context, stderr);
        CHECK(lexer_scan(path, source, length, &tokens, stderr));
        char *variant = malloc(length + 1);
        CHECK(variant);
        memcpy(variant, source, length + 1);
        size_t separator = 0;
        for (size_t i = 0; i < tokens.count; i++)
            if (token_is(&tokens.tokens[i], ";")) {
                if (!mode || separator % 2 == mode - 1)
                    variant[tokens.tokens[i].span.start.byte_offset] = ' ';
                separator++;
            }
        token_buffer_free(&tokens);
        bool lexical = lexer_scan(path, variant, length, &tokens, stderr);
        root = lexical ? ast_parse_program(&context, &tokens) : NULL;
        token_buffer_free(&tokens);
        free(variant);
        CHECK(root);
        second = dump(root);
        CHECK(second && balanced(second) && strcmp(first, second) == 0);
        free(second);
        second = NULL;
    }
cleanup:
    free(source);
    free(first);
    free(second);
    token_buffer_free(&tokens);
    ast_context_destroy(&context);
}

static void grouping_test(void)
{
    const char *source = "type T = module const a: I := 1 "
        "const b: I := (1) const c: R := ((1)) end T";
    TokenBuffer tokens = {0};
    AstContext context;
    ast_context_init(&context, stderr);
    CHECK(lexer_scan("grouping.euc", source, strlen(source), &tokens, stderr));
    AstNode *root = ast_parse_program(&context, &tokens);
    CHECK(root);
    AstNode *module = root->as.program.declarations->as.declaration.type;
    AstNode *decl = module->as.type_form.members;
    CHECK(decl->as.declaration.value->parentheses == 0);
    CHECK(decl->next->as.declaration.value->parentheses == 1);
    CHECK(decl->next->next->as.declaration.value->parentheses == 2);
cleanup:
    token_buffer_free(&tokens);
    ast_context_destroy(&context);
}

static AstNode *parse(AstContext *context, const char *source)
{
    TokenBuffer tokens = {0};
    AstNode *root = NULL;
    if (lexer_scan("structure.euc", source, strlen(source), &tokens, stderr))
        root = ast_parse_program(context, &tokens);
    token_buffer_free(&tokens);
    return root;
}

static void type_structure_test(void)
{
    AstContext context;
    ast_context_init(&context, stderr);
    AstNode *root = parse(&context,
        "type E = (red, green) "
        "type A(n, m: I) = pre (n > 0) packed array 1 .. n of I "
        "type S = set of E "
        "type P = ^M.objects "
        "type C = counted 3 collection of R in zone "
        "type D = checkable collection of R "
        "type U = counted collection of R "
        "type R = record var common: I case tag default red of "
        "red, green => var value: I end red "
        "otherwise => var other: I end case end R "
        "type Bits = machine dependent record aligned mod 8 "
        "var status(at 0 bits 0 .. 7): forward := 1 end Bits");
    CHECK(root);
    AstNode *decl = root->as.program.declarations;
    AstNode *type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_ENUMERATION &&
          named(type->as.enumeration.values, "red") &&
          named(type->as.enumeration.values->next, "green"));
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(decl->as.declaration.parameters &&
          named(decl->as.declaration.parameters->as.list.items->as.declaration.names, "n"));
    CHECK(decl->as.declaration.pre &&
          decl->as.declaration.pre->as.assertion.condition->kind == AST_BINARY);
    CHECK(type && type->kind == AST_ARRAY_TYPE && type->flags & AST_FLAG_PACKED);
    CHECK(type->as.type_form.index->kind == AST_RANGE &&
          named(type->as.type_form.index->as.range.upper, "n") &&
          named(type->as.type_form.element, "I"));
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_SET_TYPE && named(type->as.type_form.element, "E"));
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_POINTER_TYPE &&
          type->as.type_form.element->kind == AST_SELECT &&
          named(type->as.type_form.element->as.select.base, "M") &&
          strcmp(type->as.type_form.element->as.select.field, "objects") == 0);
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_COLLECTION_TYPE &&
          type->flags & AST_FLAG_COUNTED && type->as.type_form.count &&
          strcmp(type->as.type_form.count->as.literal.text, "3") == 0 &&
          named(type->as.type_form.element, "R") &&
          named(type->as.type_form.zone, "zone"));
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_COLLECTION_TYPE &&
          type->flags & AST_FLAG_CHECKABLE && !type->as.type_form.count);
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_COLLECTION_TYPE &&
          type->flags & AST_FLAG_COUNTED && !type->as.type_form.count);
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_RECORD_TYPE && named(type->end_name, "R"));
    AstNode *variant = type->as.type_form.members->next;
    CHECK(variant && variant->kind == AST_VARIANT &&
          named(variant->as.variant.tag, "tag") &&
          named(variant->as.variant.default_value, "red"));
    AstNode *arm = variant->as.variant.arms;
    CHECK(arm && arm->kind == AST_VARIANT_ARM &&
          arm->as.arm.labels->as.list.items->next &&
          named(arm->as.arm.end_label, "red") &&
          named(arm->as.arm.body->as.declaration.names, "value"));
    CHECK(arm->next && arm->next->flags & AST_FLAG_OTHERWISE &&
          !arm->next->as.arm.end_label &&
          named(arm->next->as.arm.body->as.declaration.names, "other"));
    decl = decl->next;
    type = decl->as.declaration.type;
    CHECK(type && type->kind == AST_RECORD_TYPE && type->flags & AST_FLAG_MACHINE &&
          type->as.type_form.alignment->kind == AST_LITERAL);
    AstNode *field = type->as.type_form.members;
    CHECK(field && field->as.declaration.type->kind == AST_FORWARD &&
          field->as.declaration.value->kind == AST_LITERAL);
    AstNode *address = field->as.declaration.address;
    CHECK(address && address->as.address.value->kind == AST_LITERAL &&
          address->as.address.bits->kind == AST_BITS &&
          address->as.address.bits->as.single.value->kind == AST_RANGE);
    CHECK(type->end_span.start.column > type->span.start.column &&
          type->end_span.end.byte_offset == type->end_name->span.end.byte_offset);
cleanup:
    ast_context_destroy(&context);
}

static void module_structure_test(void)
{
    AstContext context;
    ast_context_init(&context, stderr);
    AstNode *root = parse(&context,
        "type M = machine dependent module self "
        "imports (forward pervasive readonly dep) thus (const helper) "
        "exports (const item with (field), :=, =, ^, 1 .. 4) not checked "
        "pervasive const pair: R := (1, (2, 3)) "
        "bind (readonly b to x, var c to y) "
        "converter cv(function) returns I "
        "inline procedure p = code 1; 2 end p "
        "initially begin end startup "
        "abstraction function abs returns r: I = begin return (1) end abs "
        "invariant (true) finally begin end cleanup end M");
    CHECK(root);
    AstNode *module = root->as.program.declarations->as.declaration.type;
    CHECK(module && module->kind == AST_MODULE_TYPE && named(module->as.type_form.name, "self") &&
          module->flags & AST_FLAG_MACHINE && module->flags & AST_FLAG_UNCHECKED);
    AstNode *import = module->as.type_form.imports;
    CHECK(import && import->flags & AST_FLAG_THUS &&
          named(import->as.import.items, "dep") &&
          import->as.import.items->flags & AST_FLAG_FORWARD &&
          import->as.import.items->flags & AST_FLAG_PERVASIVE &&
          import->as.import.items->flags & AST_FLAG_READONLY &&
          named(import->as.import.thus, "helper") &&
          import->as.import.thus->flags & AST_FLAG_CONST);
    AstNode *export = module->as.type_form.exports->as.list.items;
    CHECK(export && export->flags & AST_FLAG_CONST &&
          named(export->as.export.target, "item") &&
          named(export->as.export.with->as.list.items->as.export.target, "field"));
    CHECK(export->next->as.export.target->kind == AST_SYMBOL &&
          strcmp(export->next->as.export.target->as.text.data, ":=") == 0);
    CHECK(export->next->next->next->next->as.export.target->kind == AST_RANGE);
    AstNode *decl = module->as.type_form.members;
    CHECK(decl && decl->flags & AST_FLAG_PERVASIVE &&
          decl->as.declaration.value->kind == AST_STRUCTURED_CONSTANT);
    AstNode *items = decl->as.declaration.value->as.list.items;
    CHECK(items && items->kind == AST_LITERAL && items->next &&
          items->next->kind == AST_STRUCTURED_CONSTANT &&
          items->next->as.list.items->next);
    decl = decl->next;
    CHECK(decl && decl->kind == AST_BIND_DECL &&
          decl->as.list.items->flags & AST_FLAG_READONLY &&
          decl->as.list.items->next->flags & AST_FLAG_VAR &&
          named(decl->as.list.items->as.binding.name, "b"));
    decl = decl->next;
    CHECK(decl && decl->kind == AST_CONVERTER_DECL && named(decl->as.converter.name, "cv") &&
          decl->as.converter.source_type->kind == AST_SYMBOL &&
          strcmp(decl->as.converter.source_type->as.text.data, "function") == 0 &&
          named(decl->as.converter.target_type, "I"));
    decl = decl->next;
    CHECK(decl && decl->flags & AST_FLAG_INLINE &&
          decl->as.declaration.body->as.routine.body->kind == AST_CODE &&
          decl->as.declaration.body->as.routine.body->as.list.items->next);
    CHECK(module->as.type_form.initial && module->as.type_form.final &&
          named(module->as.type_form.initial->as.single.value->end_name, "startup") &&
          named(module->as.type_form.final->as.single.value->end_name, "cleanup"));
    AstNode *invariant = module->as.type_form.invariant;
    CHECK(invariant && invariant->kind == AST_INVARIANT &&
          invariant->as.assertion.abstraction->kind == AST_FUNCTION_DECL &&
          named(invariant->as.assertion.abstraction->as.declaration.names, "abs") &&
          named(invariant->as.assertion.condition, "true"));
    CHECK(invariant->first_token > invariant->as.assertion.abstraction->first_token &&
          invariant->span.start.byte_offset >= invariant->as.assertion.abstraction->span.end.byte_offset);
cleanup:
    ast_context_destroy(&context);
}

static void statement_structure_test(void)
{
    AstContext context;
    ast_context_init(&context, stderr);
    AstNode *root = parse(&context,
        "type M = module procedure p = begin checked "
        "begin not checked var x: I x := 1 end "
        "loop exit when done end loop "
        "case readonly ref bound to object of "
        "1 .. 3 => f(ref) end (1 .. 3) otherwise => return end case "
        "return (f(x)) when done end p end M");
    CHECK(root);
    AstNode *scope = root->as.program.declarations->as.declaration.type->
        as.type_form.members->as.declaration.body->as.routine.body->as.single.value;
    CHECK(scope && scope->flags & AST_FLAG_CHECKED);
    AstNode *block = scope->as.scope.statements;
    CHECK(block && block->kind == AST_BLOCK &&
          block->as.single.value->flags & AST_FLAG_UNCHECKED &&
          block->as.single.value->as.scope.declarations->kind == AST_VAR_DECL &&
          block->as.single.value->as.scope.statements->kind == AST_ASSIGN);
    AstNode *loop = block->next;
    CHECK(loop && loop->kind == AST_LOOP &&
          loop->as.single.value->as.scope.statements->kind == AST_EXIT &&
          named(loop->as.single.value->as.scope.statements->as.transfer.guard, "done"));
    AstNode *selection = loop->next;
    CHECK(selection && selection->kind == AST_CASE);
    AstNode *selector = selection->as.case_stmt.selector;
    CHECK(selector && selector->kind == AST_DISCRIMINANT &&
          selector->flags & AST_FLAG_READONLY && selector->flags & AST_FLAG_BOUND &&
          named(selector->as.binding.name, "ref") && named(selector->as.binding.value, "object"));
    AstNode *arm = selection->as.case_stmt.arms;
    CHECK(arm && arm->as.arm.labels->as.list.items->kind == AST_RANGE &&
          arm->as.arm.end_label->kind == AST_RANGE &&
          arm->as.arm.body->as.scope.statements->kind == AST_CALL_STATEMENT);
    CHECK(arm->next && arm->next->flags & AST_FLAG_OTHERWISE &&
          arm->next->as.arm.body->as.scope.statements->kind == AST_RETURN &&
          !arm->next->as.arm.body->as.scope.statements->as.transfer.value);
    AstNode *ret = selection->next;
    CHECK(ret && ret->kind == AST_RETURN &&
          ret->as.transfer.value->kind == AST_APPLY &&
          named(ret->as.transfer.guard, "done"));
cleanup:
    ast_context_destroy(&context);
}

static void separator_boundary_test(void)
{
    AstContext context;
    ast_context_init(&context, stderr);
    AstNode *root = parse(&context,
        "type M = module procedure p = code 1; -2 end p end M");
    CHECK(root);
    AstNode *code = root->as.program.declarations->as.declaration.type->
        as.type_form.members->as.declaration.body->as.routine.body;
    CHECK(code && code->kind == AST_CODE && code->as.list.items->kind == AST_LITERAL &&
          code->as.list.items->next && code->as.list.items->next->kind == AST_UNARY);
    root = parse(&context, "type M = module procedure p = code 1 -2 end p end M");
    CHECK(root);
    code = root->as.program.declarations->as.declaration.type->
        as.type_form.members->as.declaration.body->as.routine.body;
    CHECK(code && code->as.list.items->kind == AST_BINARY &&
          code->as.list.items->as.binary.op == AST_SUBTRACT && !code->as.list.items->next);
cleanup:
    ast_context_destroy(&context);
}

static void diagnostic_test(const char *source, size_t line_number,
                             size_t column, const char *message)
{
    const char *path = "../project with spaces/input.euc";
    FILE *stream = tmpfile();
    TokenBuffer tokens = {0};
    AstContext context;
    ast_context_init(&context, stream);
    CHECK(stream);
    bool ok = lexer_scan(path, source, strlen(source), &tokens, stream);
    AstNode *root = ok ? ast_parse_program(&context, &tokens) : NULL;
    CHECK(!root);
    rewind(stream);
    char output[1024], prefix[512];
    CHECK(fgets(output, sizeof(output), stream));
    snprintf(prefix, sizeof(prefix), "%s:%zu:%zu: error: ", path,
             line_number, column);
    CHECK(strncmp(output, prefix, strlen(prefix)) == 0 && strstr(output, message));
    if (strcmp(message, "\\n") == 0) CHECK(!fgets(output, sizeof(output), stream));
    if (strstr(message, "expected )")) {
        CHECK(fgets(output, sizeof(output), stream));
        CHECK(strstr(output, "../project with spaces/input.euc:2:14: note: "));
        CHECK(strstr(output, "opening '(' is here"));
    }
cleanup:
    if (stream) fclose(stream);
    token_buffer_free(&tokens);
    ast_context_destroy(&context);
}

int main(void)
{
    structure_test();
    fixture_test("parser/complete.euc");
    fixture_test("parser/optional-semicolons.euc");
    grouping_test();
    type_structure_test();
    module_structure_test();
    statement_structure_test();
    separator_boundary_test();
    diagnostic_test("type T = module\n  var x SignedInt\nend T\n", 2, 9, "expected :");
    diagnostic_test("type T = module\n const c := @\nend T", 2, 13,
                    "unexpected source character");
    diagnostic_test("type T = module\n const c := F(1\nend T", 3, 1, "expected )");
    diagnostic_test("type T = module\n procedure p() = forward\nend T", 2, 14,
                    "nonempty parameter list");
    diagnostic_test("type T =", 1, 9, "end of file");
    diagnostic_test("type T = module\n var x 'bad\ntext'\nend T", 2, 12,
                    "newline in string literal requires $N");
    printf("14 program AST and diagnostic tests, %zu failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
