#include "ast.h"
#include <stdlib.h>

const char *ast_operator_name(AstOperator op)
{
    static const char *const names[] = {
        "negate", "not", "add", "subtract", "multiply", "divide", "modulo",
        "xor", "equal", "not-equal", "less", "less-equal", "greater",
        "greater-equal", "in", "not-in", "and", "or", "implies", "real-divide"
    };
    return names[op];
}

const char *ast_kind_name(AstKind kind)
{
    static const char *const names[] = {
        [AST_NAME] = "name",
        [AST_LITERAL] = "literal",
        [AST_UNARY] = "unary",
        [AST_BINARY] = "binary",
        [AST_APPLY] = "apply",
        [AST_SELECT] = "select",
        [AST_DEREFERENCE] = "dereference",
        [AST_RANGE] = "range",
        [AST_ENUMERATION] = "enumeration",
        [AST_ALL] = "all",
        [AST_ACTUAL] = "actual",
        [AST_PROGRAM] = "program",
        [AST_INCLUDE] = "include",
        [AST_TYPE_DECL] = "type-decl",
        [AST_CONST_DECL] = "const-decl",
        [AST_VAR_DECL] = "var-decl",
        [AST_PROCEDURE_DECL] = "procedure-decl",
        [AST_FUNCTION_DECL] = "function-decl",
        [AST_CONVERTER_DECL] = "converter-decl",
        [AST_BIND_DECL] = "bind-decl",
        [AST_PARAMETERS] = "parameters",
        [AST_PARAMETER] = "parameter",
        [AST_RESULT] = "result",
        [AST_ROUTINE_BODY] = "routine-body",
        [AST_BLOCK] = "block",
        [AST_SCOPE] = "scope",
        [AST_ASSERT] = "assert",
        [AST_PRECONDITION] = "precondition",
        [AST_POSTCONDITION] = "postcondition",
        [AST_INVARIANT] = "invariant",
        [AST_INITIAL_ACTION] = "initial-action",
        [AST_FINAL_ACTION] = "final-action",
        [AST_FORWARD] = "forward",
        [AST_CODE] = "code",
        [AST_STRUCTURED_CONSTANT] = "structured-constant",
        [AST_ARRAY_TYPE] = "array-type",
        [AST_SET_TYPE] = "set-type",
        [AST_POINTER_TYPE] = "pointer-type",
        [AST_COLLECTION_TYPE] = "collection-type",
        [AST_RECORD_TYPE] = "record-type",
        [AST_MODULE_TYPE] = "module-type",
        [AST_VARIANT] = "variant",
        [AST_VARIANT_ARM] = "variant-arm",
        [AST_IMPORT] = "import",
        [AST_EXPORTS] = "exports",
        [AST_EXPORT_ITEM] = "export-item",
        [AST_BINDING] = "binding",
        [AST_ADDRESS] = "address",
        [AST_BITS] = "bits",
        [AST_INITIALIZER] = "initializer",
        [AST_ASSIGN] = "assign",
        [AST_CALL_STATEMENT] = "call-statement",
        [AST_IF] = "if",
        [AST_BRANCH] = "branch",
        [AST_LOOP] = "loop",
        [AST_FOR] = "for",
        [AST_CASE] = "case",
        [AST_CASE_ARM] = "case-arm",
        [AST_LABELS] = "labels",
        [AST_RETURN] = "return",
        [AST_EXIT] = "exit",
        [AST_GUARD] = "guard",
        [AST_DISCRIMINANT] = "discriminant",
        [AST_SYMBOL] = "symbol",
        [AST_UNIT] = "unit",
    };
    return names[kind];
}

typedef enum DumpKind {
    DUMP_NODE, DUMP_LIST, DUMP_TEXT, DUMP_QUOTED, DUMP_FIELD, DUMP_FIELD_LIST
} DumpKind;

typedef struct DumpTask {
    DumpKind kind;
    const AstNode *node;
    const char *text;
    size_t length;
} DumpTask;

typedef struct DumpStack {
    DumpTask *tasks;
    size_t count, capacity;
} DumpStack;

static bool push(DumpStack *stack, DumpTask task)
{
    if (stack->count == stack->capacity) {
        size_t capacity = stack->capacity ? stack->capacity * 2 : 64;
        if (capacity < stack->capacity ||
            capacity > (size_t)-1 / sizeof(*stack->tasks)) return false;
        DumpTask *tasks = realloc(stack->tasks, capacity * sizeof(*tasks));
        if (!tasks) return false;
        stack->tasks = tasks;
        stack->capacity = capacity;
    }
    stack->tasks[stack->count++] = task;
    return true;
}

static bool text(DumpStack *stack, const char *value)
{
    return push(stack, (DumpTask){DUMP_TEXT, NULL, value, 0});
}

static bool node(DumpStack *stack, const AstNode *value)
{
    return push(stack, (DumpTask){DUMP_NODE, value, NULL, 0});
}

static void quoted(FILE *stream, const char *data, size_t length)
{
    fputc('"', stream);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c == '"' || c == '\\') { fputc('\\', stream); fputc(c, stream); }
        else if (c < 32 || c == 127) fprintf(stream, "\\x%02x", c);
        else fputc(c, stream);
    }
    fputc('"', stream);
}

static bool field(DumpStack *stack, const char *name,
                  const AstNode *value, bool list)
{
    if (!value) return true;
    return push(stack, (DumpTask){list ? DUMP_FIELD_LIST : DUMP_FIELD, value, name, 0});
}

static bool construct_fields(DumpStack *stack, const AstNode *n)
{
    if (!field(stack, "end-name", n->end_name, false)) return false;
    switch (n->kind) {
    case AST_PROGRAM:
        return field(stack, "declarations", n->as.program.declarations, true) &&
            field(stack, "includes", n->as.program.includes, true);
    case AST_INCLUDE:
        return field(stack, "path", n->as.include.path, false) &&
            field(stack, "names", n->as.include.names, true);
    case AST_TYPE_DECL: case AST_CONST_DECL: case AST_VAR_DECL:
    case AST_PROCEDURE_DECL: case AST_FUNCTION_DECL: case AST_PARAMETER:
    case AST_RESULT:
        return field(stack, "body", n->as.declaration.body, false) &&
            field(stack, "pre", n->as.declaration.pre, false) &&
            field(stack, "result", n->as.declaration.result, false) &&
            field(stack, "parameters", n->as.declaration.parameters, false) &&
            field(stack, "value", n->as.declaration.value, false) &&
            field(stack, "address", n->as.declaration.address, false) &&
            field(stack, "type", n->as.declaration.type, false) &&
            field(stack, "names", n->as.declaration.names, true);
    case AST_CONVERTER_DECL:
        return field(stack, "target-type", n->as.converter.target_type, false) &&
            field(stack, "source-type", n->as.converter.source_type, false) &&
            field(stack, "name", n->as.converter.name, false);
    case AST_ROUTINE_BODY:
        return field(stack, "body", n->as.routine.body, false) &&
            field(stack, "post", n->as.routine.post, false) &&
            field(stack, "pre", n->as.routine.pre, false) &&
            field(stack, "imports", n->as.routine.imports, true);
    case AST_SCOPE:
        return field(stack, "statements", n->as.scope.statements, true) &&
            field(stack, "declarations", n->as.scope.declarations, true);
    case AST_MODULE_TYPE: case AST_RECORD_TYPE: case AST_ARRAY_TYPE:
    case AST_SET_TYPE: case AST_POINTER_TYPE: case AST_COLLECTION_TYPE:
        return field(stack, "final", n->as.type_form.final, false) &&
            field(stack, "invariant", n->as.type_form.invariant, false) &&
            field(stack, "initial", n->as.type_form.initial, false) &&
            field(stack, "members", n->as.type_form.members, true) &&
            field(stack, "exports", n->as.type_form.exports, false) &&
            field(stack, "imports", n->as.type_form.imports, true) &&
            field(stack, "alignment", n->as.type_form.alignment, false) &&
            field(stack, "zone", n->as.type_form.zone, false) &&
            field(stack, "element", n->as.type_form.element, false) &&
            field(stack, "index", n->as.type_form.index, false) &&
            field(stack, "count", n->as.type_form.count, false) &&
            field(stack, "name", n->as.type_form.name, false);
    case AST_VARIANT:
        return field(stack, "arms", n->as.variant.arms, true) &&
            field(stack, "default", n->as.variant.default_value, false) &&
            field(stack, "tag", n->as.variant.tag, false);
    case AST_VARIANT_ARM: case AST_CASE_ARM:
        return field(stack, "end-label", n->as.arm.end_label, false) &&
            field(stack, "body", n->as.arm.body, n->kind == AST_VARIANT_ARM) &&
            field(stack, "labels", n->as.arm.labels, false);
    case AST_IMPORT:
        return field(stack, "thus", n->as.import.thus, true) &&
            field(stack, "items", n->as.import.items, true);
    case AST_EXPORT_ITEM:
        return field(stack, "with", n->as.export.with, false) &&
            field(stack, "target", n->as.export.target, false);
    case AST_BINDING: case AST_DISCRIMINANT:
        return field(stack, "value", n->as.binding.value, false) &&
            field(stack, "name", n->as.binding.name, false);
    case AST_ADDRESS:
        return field(stack, "bits", n->as.address.bits, false) &&
            field(stack, "value", n->as.address.value, false);
    case AST_ASSIGN:
        return field(stack, "value", n->as.assignment.value, false) &&
            field(stack, "target", n->as.assignment.target, false);
    case AST_BRANCH:
        return field(stack, "body", n->as.branch.body, false) &&
            field(stack, "condition", n->as.branch.condition, false);
    case AST_FOR:
        return field(stack, "body", n->as.for_stmt.body, false) &&
            field(stack, "generator", n->as.for_stmt.generator, false) &&
            field(stack, "name", n->as.for_stmt.name, false);
    case AST_CASE:
        return field(stack, "arms", n->as.case_stmt.arms, true) &&
            field(stack, "selector", n->as.case_stmt.selector, false);
    case AST_RETURN: case AST_EXIT:
        return field(stack, "when", n->as.transfer.guard, false) &&
            field(stack, "value", n->as.transfer.value, false);
    case AST_ASSERT: case AST_PRECONDITION: case AST_POSTCONDITION:
    case AST_INVARIANT:
        return field(stack, "condition", n->as.assertion.condition, false) &&
            field(stack, "abstraction", n->as.assertion.abstraction, false);
    case AST_PARAMETERS: case AST_BIND_DECL: case AST_STRUCTURED_CONSTANT:
    case AST_CODE: case AST_EXPORTS: case AST_IF: case AST_LABELS:
        return push(stack, (DumpTask){DUMP_LIST, n->as.list.items, NULL, 0});
    case AST_FORWARD: return true;
    default: return field(stack, "value", n->as.single.value, false);
    }
}

static void dump_flags(FILE *stream, unsigned flags)
{
    static const struct { unsigned flag; const char *name; } values[] = {
        {AST_FLAG_PERVASIVE, "pervasive"}, {AST_FLAG_INLINE, "inline"},
        {AST_FLAG_CONST, "const"}, {AST_FLAG_READONLY, "readonly"},
        {AST_FLAG_VAR, "var"}, {AST_FLAG_PACKED, "packed"},
        {AST_FLAG_MACHINE, "machine-dependent"}, {AST_FLAG_COUNTED, "counted"},
        {AST_FLAG_CHECKABLE, "checkable"}, {AST_FLAG_CHECKED, "checked"},
        {AST_FLAG_UNCHECKED, "not-checked"}, {AST_FLAG_DECREASING, "decreasing"},
        {AST_FLAG_OTHERWISE, "otherwise"}, {AST_FLAG_BOUND, "bound"},
        {AST_FLAG_FORWARD, "forward"}, {AST_FLAG_THUS, "thus"}
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(*values); i++)
        if (flags & values[i].flag) fprintf(stream, " %s", values[i].name);
}

static void annotations(FILE *stream, const AstNode *node)
{
    dump_flags(stream, node->flags);
    if (node->parentheses) fprintf(stream, " grouped=%u", node->parentheses);
}

bool ast_dump(FILE *stream, const AstNode *root)
{
    if (!root) return false;
    DumpStack stack = {0};
    bool ok = node(&stack, root);
    while (ok && stack.count) {
        DumpTask task = stack.tasks[--stack.count];
        const AstNode *n = task.node;
        if (task.kind == DUMP_FIELD || task.kind == DUMP_FIELD_LIST) {
            fprintf(stream, " (%s", task.text);
            ok = text(&stack, ")");
            if (task.kind == DUMP_FIELD_LIST)
                ok = ok && push(&stack, (DumpTask){DUMP_LIST, n, NULL, 0});
            else ok = ok && node(&stack, n) && text(&stack, " ");
            continue;
        }
        if (task.kind == DUMP_TEXT) { fputs(task.text, stream); continue; }
        if (task.kind == DUMP_QUOTED) {
            quoted(stream, task.text, task.length);
            continue;
        }
        if (task.kind == DUMP_LIST) {
            if (n) ok = push(&stack, (DumpTask){DUMP_LIST, n->next, NULL, 0}) &&
                node(&stack, n) && text(&stack, " ");
            continue;
        }
        if (!n) { ok = false; break; }
        switch (n->kind) {
        case AST_NAME: case AST_ACTUAL: case AST_SYMBOL:
            fprintf(stream, "(%s ", ast_kind_name(n->kind));
            quoted(stream, n->as.text.data, n->as.text.length);
            annotations(stream, n);
            fputc(')', stream);
            break;
        case AST_LITERAL:
            fprintf(stream, "(%s ", token_kind_name(n->as.literal.kind));
            quoted(stream, n->as.literal.text, n->as.literal.length);
            annotations(stream, n);
            fputc(')', stream);
            break;
        case AST_ALL: fputs("(all)", stream); break;
        case AST_UNARY:
            fprintf(stream, "(%s", ast_operator_name(n->as.unary.op));
            annotations(stream, n);
            ok = text(&stack, ")") && node(&stack, n->as.unary.operand) &&
                text(&stack, " ");
            break;
        case AST_BINARY:
            fprintf(stream, "(%s", ast_operator_name(n->as.binary.op));
            annotations(stream, n);
            ok = text(&stack, ")") && node(&stack, n->as.binary.right) &&
                text(&stack, " ") && node(&stack, n->as.binary.left) &&
                text(&stack, " ");
            break;
        case AST_APPLY:
            fputs("(apply", stream);
            annotations(stream, n);
            ok = text(&stack, ")") && push(&stack, (DumpTask){
                DUMP_LIST, n->as.apply.arguments, NULL, 0}) &&
                node(&stack, n->as.apply.callee) && text(&stack, " ");
            break;
        case AST_SELECT:
            fputs("(select", stream);
            annotations(stream, n);
            ok = text(&stack, ")") && push(&stack, (DumpTask){
                DUMP_QUOTED, NULL, n->as.select.field, n->as.select.length}) &&
                text(&stack, " ") && node(&stack, n->as.select.base) &&
                text(&stack, " ");
            break;
        case AST_DEREFERENCE:
            fputs("(dereference", stream);
            annotations(stream, n);
            ok = text(&stack, ")") && node(&stack, n->as.dereference.operand) &&
                text(&stack, " ");
            break;
        case AST_RANGE:
            fputs("(range", stream);
            ok = text(&stack, ")") && node(&stack, n->as.range.upper) &&
                text(&stack, " ") && node(&stack, n->as.range.lower) &&
                text(&stack, " ");
            break;
        case AST_ENUMERATION:
            fputs("(enumeration", stream);
            ok = text(&stack, ")") && push(&stack, (DumpTask){
                DUMP_LIST, n->as.enumeration.values, NULL, 0});
            break;
        default:
            fprintf(stream, "(%s", ast_kind_name(n->kind));
            annotations(stream, n);
            ok = text(&stack, ")") && construct_fields(&stack, n);
            break;
        }
    }
    if (ok) fputc('\n', stream);
    free(stack.tasks);
    return ok && !ferror(stream);
}
