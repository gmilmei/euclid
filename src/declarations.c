#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef struct Visit {
    AstNode *node;
    Scope *scope;
    bool share_scope;
    AstNode *type_name;
    bool annotation;
} Visit;

typedef struct DeclarationPass {
    SemanticContext *context;
    Visit *pending;
    size_t count, capacity;
    bool failed;
} DeclarationPass;

static void enqueue(DeclarationPass *pass, AstNode *node, Scope *scope,
                    bool share_scope)
{
    if (!node || pass->failed) return;
    if (pass->count == pass->capacity) {
        size_t capacity = pass->capacity ? pass->capacity * 2 : 32;
        Visit *pending = capacity < pass->capacity ||
            capacity > (size_t)-1 / sizeof(*pending) ? NULL :
            realloc(pass->pending, capacity * sizeof(*pending));
        if (!pending) {
            diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_ERROR,
                            node->span, "out of memory while checking declarations");
            pass->failed = true;
            return;
        }
        pass->pending = pending;
        pass->capacity = capacity;
    }
    pass->pending[pass->count++] = (Visit){.node = node, .scope = scope, .share_scope = share_scope};
}

static void enqueue_annotation(DeclarationPass *pass, AstNode *node, Scope *scope)
{
    enqueue(pass, node, scope, false);
    if (node && !pass->failed) pass->pending[pass->count - 1].annotation = true;
}

static void enqueue_definition(DeclarationPass *pass, AstNode *type,
                                Scope *scope, AstNode *name)
{
    enqueue(pass, type, scope, false);
    if (type && !pass->failed) pass->pending[pass->count - 1].type_name = name;
}

static DiagnosticReportSection end_section(const AstNode *body)
{
    if (body->kind == AST_MODULE_TYPE) return REPORT_MODULE_TYPES;
    if (body->kind == AST_RECORD_TYPE)
        return body->flags & AST_FLAG_MACHINE ? REPORT_NONE : REPORT_RECORD_TYPES;
    if (body->kind == AST_ROUTINE_BODY) return REPORT_ROUTINE_DECLARATIONS;
    return REPORT_NONE;
}

static DiagnosticReportSection forward_section(const Symbol *symbol)
{
    return symbol->kind == SYMBOL_TYPE ? REPORT_TYPES : REPORT_ROUTINE_DECLARATIONS;
}

static void check_named_end(DeclarationPass *pass, AstNode *body,
                             AstNode *name, const char *kind)
{
    AstNode *end = body->end_name;
    if (!end || (end->as.text.length == name->as.text.length &&
        memcmp(end->as.text.data, name->as.text.data, name->as.text.length) == 0))
        return;
    diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR, end->span, end_section(body),
                    "closing name '%s' does not match %s '%s'",
                    end->as.text.data, kind, name->as.text.data);
    diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                    "%s '%s' is declared here", kind, name->as.text.data);
}

static void check_type_end(DeclarationPass *pass, AstNode *type, AstNode *name)
{
    const char *kind = type->kind == AST_RECORD_TYPE ? "record" : "module";
    if (name) {
        if (type->end_name) check_named_end(pass, type, name, "type");
        else {
            diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR,
                            type->end_span, end_section(type),
                            "type '%s' must end with 'end %s', found 'end %s'",
                            name->as.text.data, name->as.text.data, kind);
            diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE,
                            name->span, "type '%s' is declared here",
                            name->as.text.data);
        }
    } else if (type->end_name) {
        diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR,
                        type->end_name->span, end_section(type),
                        "anonymous %s type must end with 'end %s', found closing name '%s'",
                        kind, kind, type->end_name->as.text.data);
        diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE,
                        type->span, "anonymous %s type starts here", kind);
    }
}

static Scope *introduce(DeclarationPass *pass, AstNode *node, ScopeKind kind)
{
    Scope *scope = semantic_push_scope(pass->context, kind, node->span);
    if (!scope) pass->failed = true;
    else { scope->owner = node; node->scope = scope; }
    return scope;
}

static void declare_names(DeclarationPass *pass, AstNode *owner,
                           AstNode *names, SymbolKind kind)
{
    for (AstNode *name = names; name; name = name->next) {
        Token token = {.kind = TOKEN_IDENTIFIER, .text = name->as.text.data,
                       .length = name->as.text.length, .span = name->span};
        name->scope = pass->context->current;
        name->symbol = semantic_declare(pass->context, &token, kind);
        if (name->symbol) name->symbol->declaration = owner;
        if (name->symbol) name->symbol->definition = owner;
        if (name == names) owner->symbol = name->symbol;
    }
}

static bool is_forward(const AstNode *declaration)
{
    if (!declaration) return false;
    if (declaration->kind == AST_TYPE_DECL)
        return declaration->as.declaration.type->kind == AST_FORWARD;
    if (declaration->kind == AST_PROCEDURE_DECL ||
        declaration->kind == AST_FUNCTION_DECL)
        return declaration->as.declaration.body->as.routine.body->kind == AST_FORWARD;
    return false;
}

/* Open scopes may see a forward from their enclosing closed scope.
 * A routine or module boundary must never be crossed while completing it.
 */
static Symbol *find_forward(Scope *scope, const AstNode *name)
{
    for (; scope; scope = scope->parent) {
        Symbol *symbol = (Symbol *)scope_find_local(scope, name->as.text.data,
                                                   name->as.text.length);
        if (symbol) return is_forward(symbol->declaration) ? symbol : NULL;
        if (scope->kind == SCOPE_MODULE || scope->kind == SCOPE_ROUTINE)
            break;
    }
    return NULL;
}

static void forward_error(DeclarationPass *pass, AstNode *where,
                           Symbol *symbol, const char *message)
{
    diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR,
                    where->span, forward_section(symbol), message, symbol->name);
    diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE,
                    symbol->span, "forward declaration of '%s' is here",
                    symbol->name);
}

static bool complete_header(DeclarationPass *pass, AstNode *node, Symbol *symbol)
{
    bool ok = true;
    if (node->as.declaration.parameters) {
        forward_error(pass, node->as.declaration.parameters, symbol,
                      "parameters for '%s' must appear in the forward declaration");
        ok = false;
    }
    if (node->kind == AST_TYPE_DECL) return ok;
    if (node->as.declaration.result) {
        forward_error(pass, node->as.declaration.result, symbol,
                      "the result for '%s' must appear in the forward declaration");
        ok = false;
    }
    if (node->flags & (AST_FLAG_INLINE | AST_FLAG_PERVASIVE)) {
        forward_error(pass, node, symbol,
                      "modifiers for '%s' must appear in the forward declaration");
        ok = false;
    }
    AstNode *routine = node->as.declaration.body;
    for (AstNode *import = routine->as.routine.imports; import; import = import->next) {
        if (import->as.import.items) {
            forward_error(pass, import, symbol,
                          "imports for '%s' must appear in the forward declaration");
            ok = false;
        }
    }
    if (routine->as.routine.pre || routine->as.routine.post) {
        forward_error(pass, routine->as.routine.pre ?
            routine->as.routine.pre : routine->as.routine.post, symbol,
            "assertions for '%s' must appear in the forward declaration");
        ok = false;
    }
    return ok;
}

static Symbol *declare_forwardable(DeclarationPass *pass, AstNode *node,
                                    SymbolKind kind, bool *completion)
{
    AstNode *name = node->as.declaration.names;
    Symbol *previous = find_forward(pass->context->current, name);
    *completion = false;
    if (!previous) {
        declare_names(pass, node, name, kind);
        if (node->symbol && is_forward(node)) node->symbol->definition = NULL;
        return node->symbol;
    }
    name->scope = pass->context->current;
    if (previous->kind != kind) {
        forward_error(pass, name, previous,
                      "definition of '%s' has a different kind from its forward declaration");
        return NULL;
    }
    if (is_forward(node)) {
        forward_error(pass, name, previous, "duplicate forward declaration of '%s'");
        return NULL;
    }
    if (previous->definition) {
        diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                        REPORT_DECLARING_IDENTIFIERS,
                        "duplicate definition of '%s'", previous->name);
        diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE,
                        previous->definition->as.declaration.names->span,
                        "previous definition of '%s' is here", previous->name);
        return NULL;
    }
    /* Even an invalid completion consumes this definition slot; the failed
     * pass is discarded, and a missing-definition error would be misleading.
     */
    name->symbol = node->symbol = previous;
    previous->definition = node;
    *completion = true;
    complete_header(pass, node, previous);
    return previous;
}

/* Push work in reverse source order. Scope travels with each visit, so
 * neither recursion nor error-path scope unwinding is needed.
 */
static void visit(DeclarationPass *pass, Visit task)
{
    AstNode *node = task.node;
    Scope *scope = task.scope;
    pass->context->current = scope;
    node->scope = scope;
    if (task.annotation) {
        node->flags |= AST_FLAG_ANNOTATION;
        enqueue_annotation(pass, node->next, scope);
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(node, children);
        for (size_t i = 0; i < count; i++) enqueue_annotation(pass, children[i], scope);
        return;
    }
    enqueue(pass, node->next, scope, task.share_scope);
#define CHILD(child) enqueue(pass, (child), scope, false)
#define SHARED(child) enqueue(pass, (child), scope, true)
    switch (node->kind) {
    case AST_PROGRAM:
        scope->span = node->span;
        scope->owner = node;
        CHILD(node->as.program.declarations);
        CHILD(node->as.program.includes);
        break;
    case AST_UNIT:
        scope = introduce(pass, node, SCOPE_UNIT);
        if (scope) CHILD(node->as.single.value);
        break;
    case AST_TYPE_DECL: {
        if (node->as.declaration.pre) pass->context->has_type_preconditions = true;
        node->type_preconditions = node->as.declaration.pre;
        if (node->as.declaration.pre) node->as.declaration.pre->precondition_declaration = node;
        bool completion;
        Symbol *symbol = declare_forwardable(pass, node, SYMBOL_TYPE, &completion);
        if (completion && symbol->declaration->as.declaration.parameters) {
            scope = symbol->declaration->scope;
            node->scope = scope;
        } else if (!completion && node->as.declaration.parameters) {
            scope = introduce(pass, node, SCOPE_PROTOTYPE);
            if (!scope) break;
        }
        enqueue_definition(pass, node->as.declaration.type, scope,
                           node->as.declaration.names);
        CHILD(node->as.declaration.pre);
        if (!completion) CHILD(node->as.declaration.parameters);
        break;
    }
    case AST_PROCEDURE_DECL: case AST_FUNCTION_DECL: {
        bool completion;
        Symbol *symbol = declare_forwardable(pass, node,
            node->kind == AST_FUNCTION_DECL ? SYMBOL_FUNCTION : SYMBOL_PROCEDURE,
            &completion);
        if (completion) {
            scope = symbol->declaration->scope;
            node->scope = scope;
        } else scope = introduce(pass, node, SCOPE_ROUTINE);
        if (!scope) break;
        if (!is_forward(node))
            check_named_end(pass, node->as.declaration.body,
                            node->as.declaration.names,
                            node->kind == AST_FUNCTION_DECL ? "function" : "procedure");
        SHARED(node->as.declaration.body);
        if (!completion) {
            CHILD(node->as.declaration.result);
            CHILD(node->as.declaration.parameters);
        }
        break;
    }
    case AST_CONST_DECL: case AST_VAR_DECL: case AST_PARAMETER: case AST_RESULT: {
        if (node->kind == AST_VAR_DECL && node->as.declaration.address &&
            !(scope->kind == SCOPE_RECORD && scope->owner && (scope->owner->flags & AST_FLAG_MACHINE)))
            pass->context->has_fixed_addresses = true;
        SymbolKind kind = SYMBOL_CONSTANT;
        if (node->kind == AST_PARAMETER) kind = SYMBOL_PARAMETER;
        else if (node->kind == AST_RESULT) kind = SYMBOL_RESULT;
        else if (node->kind == AST_VAR_DECL)
            kind = scope->kind == SCOPE_RECORD || scope->kind == SCOPE_VARIANT ?
                SYMBOL_FIELD : SYMBOL_VARIABLE;
        declare_names(pass, node, node->as.declaration.names, kind);
        CHILD(node->as.declaration.value);
        CHILD(node->as.declaration.type);
        CHILD(node->as.declaration.address);
        break;
    }
    case AST_CONVERTER_DECL:
        declare_names(pass, node, node->as.converter.name, SYMBOL_CONVERTER);
        CHILD(node->as.converter.target_type);
        CHILD(node->as.converter.source_type);
        break;
    case AST_BINDING: case AST_DISCRIMINANT:
        declare_names(pass, node, node->as.binding.name, SYMBOL_VARIABLE);
        if (node->kind == AST_DISCRIMINANT && !node->as.binding.arm && scope->owner && scope->owner->kind == AST_CASE)
            enqueue(pass, node->as.binding.value, scope->parent, false);
        else CHILD(node->as.binding.value);
        break;
    case AST_ENUMERATION:
        declare_names(pass, node, node->as.enumeration.values, SYMBOL_ENUM_VALUE);
        break;
    case AST_MODULE_TYPE: case AST_RECORD_TYPE:
        check_type_end(pass, node, task.type_name);
        scope = introduce(pass, node,
            node->kind == AST_MODULE_TYPE ? SCOPE_MODULE : SCOPE_RECORD);
        if (!scope) break;
        if (node->kind == AST_MODULE_TYPE && node->as.type_form.name)
            declare_names(pass, node, node->as.type_form.name, SYMBOL_VARIABLE);
        CHILD(node->as.type_form.final);
        CHILD(node->as.type_form.invariant);
        CHILD(node->as.type_form.initial);
        CHILD(node->as.type_form.members);
        CHILD(node->as.type_form.exports);
        CHILD(node->as.type_form.imports);
        CHILD(node->as.type_form.alignment);
        CHILD(node->as.type_form.name);
        break;
    case AST_ROUTINE_BODY:
        if (!task.share_scope) {
            scope = introduce(pass, node, SCOPE_ROUTINE);
            if (!scope) break;
        }
        SHARED(node->as.routine.body);
        CHILD(node->as.routine.post);
        CHILD(node->as.routine.pre);
        CHILD(node->as.routine.imports);
        break;
    case AST_BLOCK:
        if (!task.share_scope) {
            scope = introduce(pass, node, SCOPE_BLOCK);
            if (!scope) break;
        }
        SHARED(node->as.single.value);
        break;
    case AST_SCOPE:
        if (!task.share_scope) {
            scope = introduce(pass, node, SCOPE_BLOCK);
            if (!scope) break;
        }
        CHILD(node->as.scope.statements);
        CHILD(node->as.scope.declarations);
        break;
    case AST_VARIANT_ARM:
        scope = introduce(pass, node, SCOPE_VARIANT);
        if (!scope) break;
        CHILD(node->as.arm.end_label);
        CHILD(node->as.arm.body);
        CHILD(node->as.arm.labels);
        break;
    case AST_FOR:
        scope = introduce(pass, node, SCOPE_BLOCK);
        if (!scope) break;
        declare_names(pass, node, node->as.for_stmt.name, SYMBOL_PARAMETER);
        CHILD(node->as.for_stmt.body);
        CHILD(node->as.for_stmt.generator);
        break;
    case AST_CASE:
        if (node->as.case_stmt.selector->kind == AST_DISCRIMINANT) {
            scope = introduce(pass, node, SCOPE_BLOCK);
            if (!scope) break;
        }
        CHILD(node->as.case_stmt.arms);
        CHILD(node->as.case_stmt.selector);
        break;
    case AST_ARRAY_TYPE: case AST_SET_TYPE: case AST_POINTER_TYPE:
    case AST_COLLECTION_TYPE:
        CHILD(node->as.type_form.zone);
        CHILD(node->as.type_form.element);
        CHILD(node->as.type_form.count);
        CHILD(node->as.type_form.index);
        break;
    case AST_VARIANT:
        CHILD(node->as.variant.arms);
        CHILD(node->as.variant.default_value);
        CHILD(node->as.variant.tag);
        break;
    case AST_CASE_ARM:
        if (scope->owner && scope->owner->kind == AST_CASE &&
            scope->owner->as.case_stmt.selector->kind == AST_DISCRIMINANT) {
            AstNode *source = scope->owner->as.case_stmt.selector;
            scope = introduce(pass, node, SCOPE_BLOCK);
            if (!scope) break;
            AstNode *binding = calloc(1, sizeof(*binding)), *name = calloc(1, sizeof(*name));
            char *spelling = malloc(source->as.binding.name->as.text.length + 1);
            if (!binding || !name || !spelling) {
                free(binding); free(name); free(spelling);
                diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_ERROR, source->span,
                    "out of memory while declaring a case arm discriminant");
                pass->failed = true; break;
            }
            *name = *source->as.binding.name;
            memcpy(spelling, name->as.text.data, name->as.text.length + 1);
            name->as.text.data = spelling; name->scope = scope; name->symbol = NULL;
            name->next_allocated = pass->context->ast.nodes; pass->context->ast.nodes = name;
            *binding = (AstNode){.kind = AST_DISCRIMINANT, .span = source->span,
                .flags = source->flags, .scope = scope, .next_allocated = pass->context->ast.nodes};
            pass->context->ast.nodes = binding;
            binding->as.binding.name = name;
            binding->as.binding.value = source->as.binding.value;
            binding->as.binding.arm = node;
            node->as.arm.discriminant = binding;
            declare_names(pass, binding, name, SYMBOL_VARIABLE);
        }
        CHILD(node->as.arm.end_label);
        CHILD(node->as.arm.body);
        CHILD(node->as.arm.labels);
        break;
    case AST_BRANCH:
        CHILD(node->as.branch.body);
        CHILD(node->as.branch.condition);
        break;
    case AST_ASSERT: case AST_PRECONDITION: case AST_POSTCONDITION:
    case AST_INVARIANT:
        CHILD(node->as.assertion.condition);
        enqueue_annotation(pass, node->as.assertion.abstraction, scope);
        break;
    case AST_BIND_DECL:
        for (AstNode *binding = node->as.list.items; binding; binding = binding->next)
            binding->as.binding.group = node;
        CHILD(node->as.list.items);
        break;
    case AST_PARAMETERS: case AST_EXPORTS: case AST_IF:
    case AST_LABELS: case AST_STRUCTURED_CONSTANT: case AST_CODE:
        CHILD(node->as.list.items);
        break;
    case AST_INITIAL_ACTION: case AST_FINAL_ACTION: case AST_LOOP:
    case AST_CALL_STATEMENT: case AST_BITS: case AST_INITIALIZER: case AST_GUARD:
        CHILD(node->as.single.value);
        break;
    case AST_UNARY: CHILD(node->as.unary.operand); break;
    case AST_BINARY:
        CHILD(node->as.binary.right);
        CHILD(node->as.binary.left);
        break;
    case AST_APPLY:
        CHILD(node->as.apply.arguments);
        CHILD(node->as.apply.callee);
        break;
    case AST_SELECT: CHILD(node->as.select.base); break;
    case AST_DEREFERENCE: CHILD(node->as.dereference.operand); break;
    case AST_RANGE:
        CHILD(node->as.range.upper);
        CHILD(node->as.range.lower);
        break;
    case AST_INCLUDE:
        CHILD(node->as.include.path);
        CHILD(node->as.include.names);
        break;
    case AST_IMPORT:
        CHILD(node->as.import.thus);
        CHILD(node->as.import.items);
        break;
    case AST_EXPORT_ITEM:
        CHILD(node->as.export.with);
        CHILD(node->as.export.target);
        break;
    case AST_ADDRESS:
        CHILD(node->as.address.bits);
        CHILD(node->as.address.value);
        break;
    case AST_ASSIGN:
        CHILD(node->as.assignment.value);
        CHILD(node->as.assignment.target);
        break;
    case AST_RETURN: case AST_EXIT:
        CHILD(node->as.transfer.guard);
        CHILD(node->as.transfer.value);
        break;
    case AST_NAME: case AST_LITERAL: case AST_ALL: case AST_ACTUAL:
    case AST_FORWARD: case AST_SYMBOL:
        break;
    }
    if (node->end_name) node->end_name->scope = scope;
#undef CHILD
#undef SHARED
}

bool semantic_declare_builtins(SemanticContext *context, AstNode *program)
{
    Scope *scope = context->current;
    DeclarationPass pass = {.context = context};
    enqueue(&pass, program, scope, false);
    while (pass.count && !pass.failed) visit(&pass, pass.pending[--pass.count]);
    free(pass.pending);
    context->current = scope;
    return !pass.failed && !context->diagnostics.errors;
}

bool semantic_check_ast(SemanticContext *context, AstNode *program)
{
    if (!program || program->kind != AST_PROGRAM || context->program ||
        !context->current || context->current->kind != SCOPE_GLOBAL ||
        context->current->symbols || program->scope) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR,
                        program ? program->span : (SourceSpan){0},
                        "declaration checking requires a fresh context and program AST");
        return false;
    }
    context->program = program;
    Scope *global = context->current;
    DeclarationPass pass = {.context = context};
    enqueue(&pass, program, global, false);
    while (pass.count && !pass.failed) visit(&pass, pass.pending[--pass.count]);
    free(pass.pending);
    context->current = global;
    if (!pass.failed) {
        for (Scope *scope = context->scopes; scope; scope = scope->next_allocated)
            for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next) {
                if (is_forward(symbol->declaration) && !symbol->definition)
                    diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR,
                                    symbol->span, forward_section(symbol),
                                    "forward declaration of '%s' has no definition",
                                    symbol->name);
                if (symbol->kind == SYMBOL_TYPE && is_forward(symbol->declaration) && symbol->definition &&
                    symbol->definition != symbol->declaration && symbol->declaration->as.declaration.pre) {
                    AstNode *pre = malloc(sizeof(*pre));
                    if (!pre) {
                        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, symbol->span,
                            "out of memory while retaining a forward type precondition");
                        pass.failed = true;
                        break;
                    }
                    *pre = *symbol->declaration->as.declaration.pre;
                    pre->next = symbol->definition->as.declaration.pre;
                    pre->next_allocated = context->ast.nodes; context->ast.nodes = pre;
                    symbol->definition->type_preconditions = pre;
                }
            }
    }
    return !pass.failed && context->diagnostics.errors == 0;
}

bool semantic_check_declarations(SemanticContext *context,
                                  const TokenBuffer *tokens)
{
    AstNode *program = ast_parse_program(&context->ast, tokens);
    return program && semantic_check_ast(context, program);
}
