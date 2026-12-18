#include "ast.h"
#include "parser.h"
#include "worklist.h"
#include <stdlib.h>
#include <string.h>

typedef struct AstFrame {
    ParseConstruct kind;
    AstNode *nodes;
} AstFrame;

typedef struct AstBuilder {
    AstContext *context;
    const TokenBuffer *tokens;
    AstFrame *frames;
    size_t depth, capacity;
    AstNode *root;
    bool failed;
} AstBuilder;

void ast_context_init(AstContext *context, FILE *diagnostics)
{
    *context = (AstContext){0};
    diagnostics_init(&context->diagnostics, diagnostics);
}

void ast_release_constant_data(AstNode *node)
{
    while (node->set_constants) {
        ConstantSet *next = node->set_constants->next;
        free(node->set_constants);
        node->set_constants = next;
    }
}

void ast_context_destroy(AstContext *context)
{
    AstNode *node = context->nodes;
    while (node) {
        AstNode *next = node->next_allocated;
        switch (node->kind) {
        case AST_NAME: case AST_ACTUAL: case AST_SYMBOL:
            free(node->as.text.data); break;
        case AST_LITERAL: free(node->as.literal.text); break;
        case AST_SELECT: free(node->as.select.field); break;
        default: break;
        }
        ast_release_constant_data(node);
        free(node);
        node = next;
    }
    *context = (AstContext){0};
}

static void builder_error(AstBuilder *builder, SourceSpan span,
                          const char *message)
{
    if (!builder->failed)
        diagnostic_emit(&builder->context->diagnostics, DIAGNOSTIC_ERROR,
                        span, "%s", message);
    builder->failed = true;
}

static const Token *token(AstBuilder *builder, size_t index)
{
    return &builder->tokens->tokens[index];
}

static void locate(AstBuilder *builder, AstNode *node, size_t first, size_t next)
{
    node->first_token = first;
    node->next_token = next;
    node->span = token(builder, first)->span;
    if (next > first) node->span.end = token(builder, next - 1)->span.end;
    else node->span.end = node->span.start;
}

static AstNode *new_node(AstBuilder *builder, AstKind kind,
                         size_t first, size_t next)
{
    AstNode *node = calloc(1, sizeof(*node));
    if (!node) {
        builder_error(builder, token(builder, first)->span,
                      "out of memory while building AST");
        return NULL;
    }
    node->kind = kind;
    locate(builder, node, first, next);
    node->next_allocated = builder->context->nodes;
    builder->context->nodes = node;
    return node;
}

static char *copy_text(AstBuilder *builder, const Token *source)
{
    char *copy = source->length == (size_t)-1 ? NULL : malloc(source->length + 1);
    if (!copy) {
        builder_error(builder, source->span, "out of memory while copying AST text");
        return NULL;
    }
    memcpy(copy, source->text, source->length);
    copy[source->length] = '\0';
    return copy;
}

static AstNode *text_node(AstBuilder *builder, AstKind kind, size_t index)
{
    AstNode *node = new_node(builder, kind, index, index + 1);
    if (!node) return NULL;
    const Token *source = token(builder, index);
    if (kind == AST_LITERAL) {
        node->as.literal.kind = source->kind;
        node->as.literal.spelling_span = source->span;
        node->as.literal.length = source->length;
        node->as.literal.text = copy_text(builder, source);
    } else {
        node->as.text.length = source->length;
        node->as.text.data = copy_text(builder, source);
    }
    return builder->failed ? NULL : node;
}

static AstNode *pop(AstFrame *frame)
{
    AstNode *node = frame->nodes;
    if (node) { frame->nodes = node->next; node->next = NULL; }
    return node;
}

static AstNode *reverse(AstNode *nodes)
{
    AstNode *result = NULL;
    while (nodes) {
        AstNode *next = nodes->next;
        nodes->next = result;
        result = nodes;
        nodes = next;
    }
    return result;
}

static bool enumeration_shape(AstBuilder *builder, size_t first, size_t next)
{
    if (next < first + 3 || !token_is(token(builder, first), "(") ||
        !token_is(token(builder, next - 1), ")")) return false;
    size_t i = first + 1;
    while (i < next - 1) {
        if (token(builder, i++)->kind != TOKEN_IDENTIFIER) return false;
        if (i == next - 1) return true;
        if (!token_is(token(builder, i++), ",")) return false;
    }
    return false;
}

static bool has_range(AstBuilder *builder, size_t first, size_t next)
{
    unsigned depth = 0;
    for (size_t i = first; i < next; i++) {
        if (token_is(token(builder, i), "(")) depth++;
        else if (token_is(token(builder, i), ")")) depth--;
        else if (!depth && token_is(token(builder, i), "..")) return true;
    }
    return false;
}

static AstNode *designator(AstBuilder *builder, const ParseEvent *event,
                           AstNode *arguments)
{
    size_t i = event->first_token;
    AstNode *node = text_node(builder, AST_NAME, i++);
    while (node && !builder->failed && i < event->next_token) {
        const Token *suffix = token(builder, i++);
        AstNode *parent;
        if (token_is(suffix, ".")) {
            parent = new_node(builder, AST_SELECT, node->first_token, i + 1);
            if (!parent) return NULL;
            parent->as.select.base = node;
            parent->as.select.length = token(builder, i)->length;
            parent->as.select.field_span = token(builder, i)->span;
            parent->as.select.field = copy_text(builder, token(builder, i++));
        } else if (token_is(suffix, "^")) {
            parent = new_node(builder, AST_DEREFERENCE, node->first_token, i);
            if (!parent) return NULL;
            parent->as.dereference.operand = node;
        } else if (token_is(suffix, "(")) {
            unsigned depth = 1;
            size_t close = i;
            while (close < event->next_token && depth) {
                if (token_is(token(builder, close), "(")) depth++;
                if (token_is(token(builder, close), ")")) depth--;
                close++;
            }
            if (depth) return NULL;
            parent = new_node(builder, AST_APPLY, node->first_token, close);
            if (!parent) return NULL;
            parent->as.apply.callee = node;
            AstNode **tail = &parent->as.apply.arguments;
            while (arguments && arguments->first_token < close - 1) {
                AstNode *arg = arguments;
                arguments = arguments->next;
                arg->next = NULL;
                *tail = arg;
                tail = &arg->next;
            }
            i = close;
        } else return NULL;
        node = parent;
    }
    if (arguments) return NULL;
    return builder->failed ? NULL : node;
}

static AstNode *shift(AstNode **nodes)
{
    AstNode *node = *nodes;
    if (node) { *nodes = node->next; node->next = NULL; }
    return node;
}

static bool word_at(AstBuilder *builder, size_t index, const char *word)
{
    return index < builder->tokens->count && token_is(token(builder, index), word);
}

static unsigned modifiers(AstBuilder *builder, size_t *index)
{
    static const struct { const char *text; unsigned flag; } flags[] = {
        {"pervasive", AST_FLAG_PERVASIVE}, {"inline", AST_FLAG_INLINE},
        {"const", AST_FLAG_CONST}, {"readonly", AST_FLAG_READONLY},
        {"var", AST_FLAG_VAR}, {"forward", AST_FLAG_FORWARD}
    };
    unsigned result = 0;
    for (;;) {
        bool found = false;
        for (size_t j = 0; j < sizeof(flags) / sizeof(*flags); j++) {
            if (word_at(builder, *index, flags[j].text)) {
                result |= flags[j].flag;
                (*index)++;
                found = true;
                break;
            }
        }
        if (!found) return result;
    }
}

static AstNode *names(AstBuilder *builder, size_t *index)
{
    AstNode *result = NULL;
    AstNode **tail = &result;
    for (;;) {
        AstNode *name = text_node(builder, AST_NAME, (*index)++);
        if (!name) return NULL;
        *tail = name;
        tail = &name->next;
        if (!word_at(builder, *index, ",")) break;
        (*index)++;
    }
    return result;
}

static AstNode *range_node(AstBuilder *builder, const ParseEvent *event,
                           AstNode *nodes)
{
    if (nodes && !nodes->next && nodes->kind == AST_RANGE) return nodes;
    if (!nodes || !nodes->next || nodes->next->next) return NULL;
    AstNode *result = new_node(builder, AST_RANGE,
                               event->first_token, event->next_token);
    if (!result) return NULL;
    result->as.range.lower = shift(&nodes);
    result->as.range.upper = shift(&nodes);
    return result;
}

static bool is_declaration(const AstNode *node)
{
    return node && (node->flags & AST_FLAG_DECLARATION);
}

static void closing_name(AstBuilder *builder, AstNode *node,
                          const ParseEvent *event)
{
    if (event->next_token > event->first_token) {
        node->end_span = token(builder, event->next_token - 1)->span;
        if (token(builder, event->next_token - 1)->kind == TOKEN_IDENTIFIER)
            node->end_name = text_node(builder, AST_NAME, event->next_token - 1);
    }
}

static AstNode *declaration_node(AstBuilder *builder, const ParseEvent *event,
                                 AstNode *nodes)
{
    size_t i = event->first_token;
    unsigned flags = 0;
    if (word_at(builder, i, "pervasive")) { flags |= AST_FLAG_PERVASIVE; i++; }
    if (word_at(builder, i, "inline")) { flags |= AST_FLAG_INLINE; i++; }
    const Token *keyword = token(builder, i++);
    AstKind kind;
    if (token_is(keyword, "type")) kind = AST_TYPE_DECL;
    else if (token_is(keyword, "const")) kind = AST_CONST_DECL;
    else if (token_is(keyword, "var")) kind = AST_VAR_DECL;
    else if (token_is(keyword, "procedure")) kind = AST_PROCEDURE_DECL;
    else if (token_is(keyword, "function")) kind = AST_FUNCTION_DECL;
    else if (token_is(keyword, "bind")) kind = AST_BIND_DECL;
    else if (token_is(keyword, "converter")) kind = AST_CONVERTER_DECL;
    else kind = AST_ASSERT;
    AstNode *result = new_node(builder, kind, event->first_token, event->next_token);
    if (!result) return NULL;
    result->flags = flags | AST_FLAG_DECLARATION;
    if (kind == AST_ASSERT) { result->as.assertion.condition = nodes; return result; }
    if (kind == AST_BIND_DECL) { result->as.list.items = nodes; return result; }
    if (kind == AST_CONVERTER_DECL) {
        result->as.converter.name = text_node(builder, AST_NAME, i);
        result->as.converter.source_type = text_node(builder,
            token(builder, i + 2)->kind == TOKEN_IDENTIFIER ? AST_NAME : AST_SYMBOL,
            i + 2);
        result->as.converter.target_type =
            text_node(builder, AST_NAME, event->next_token - 1);
        return result;
    }
    result->as.declaration.names = names(builder, &i);
    if (kind == AST_VAR_DECL) {
        if (nodes && nodes->kind == AST_ADDRESS)
            result->as.declaration.address = shift(&nodes);
        size_t type_start = result->as.declaration.address ?
            result->as.declaration.address->next_token + 1 : i + 1;
        if (word_at(builder, type_start, "forward"))
            result->as.declaration.type = new_node(builder, AST_FORWARD,
                                                   type_start, type_start + 1);
        else result->as.declaration.type = shift(&nodes);
        if (nodes && nodes->kind == AST_INITIALIZER) {
            AstNode *init = shift(&nodes);
            result->as.declaration.value = init->as.single.value;
        }
    } else if (kind == AST_CONST_DECL) {
        if (word_at(builder, i, ":")) result->as.declaration.type = shift(&nodes);
        result->as.declaration.value = shift(&nodes);
    } else if (kind == AST_TYPE_DECL) {
        if (nodes && nodes->kind == AST_PARAMETERS)
            result->as.declaration.parameters = shift(&nodes);
        if (nodes && nodes->kind == AST_PRECONDITION)
            result->as.declaration.pre = shift(&nodes);
        result->as.declaration.type = nodes ? shift(&nodes) :
            new_node(builder, AST_FORWARD, event->next_token - 1, event->next_token);
    } else {
        if (nodes && nodes->kind == AST_PARAMETERS)
            result->as.declaration.parameters = shift(&nodes);
        if (nodes && nodes->kind == AST_RESULT)
            result->as.declaration.result = shift(&nodes);
        result->as.declaration.body = shift(&nodes);
    }
    return nodes ? NULL : result;
}

static AstNode *structured_type(AstBuilder *builder, const ParseEvent *event,
                                AstNode *nodes, bool *handled)
{
    size_t i = event->first_token;
    unsigned flags = 0;
    if (word_at(builder, i, "packed")) { flags |= AST_FLAG_PACKED; i++; }
    if (word_at(builder, i, "machine")) { flags |= AST_FLAG_MACHINE; i += 2; }
    AstKind kind;
    if (word_at(builder, i, "array")) kind = AST_ARRAY_TYPE;
    else if (word_at(builder, i, "set")) kind = AST_SET_TYPE;
    else if (word_at(builder, i, "^")) kind = AST_POINTER_TYPE;
    else if (word_at(builder, i, "collection") || word_at(builder, i, "counted") ||
             word_at(builder, i, "checkable")) kind = AST_COLLECTION_TYPE;
    else if (word_at(builder, i, "record")) kind = AST_RECORD_TYPE;
    else if (word_at(builder, i, "module")) kind = AST_MODULE_TYPE;
    else { *handled = false; return NULL; }
    if (nodes && !nodes->next &&
        (kind == AST_RECORD_TYPE || kind == AST_MODULE_TYPE) && nodes->kind == kind) {
        nodes->flags |= flags;
        locate(builder, nodes, event->first_token, event->next_token);
        return nodes;
    }
    AstNode *result = new_node(builder, kind, event->first_token, event->next_token);
    if (!result) return NULL;
    result->flags = flags;
    if (kind == AST_ARRAY_TYPE) result->as.type_form.index = shift(&nodes);
    if (kind == AST_COLLECTION_TYPE) {
        if (word_at(builder, i, "counted")) {
            result->flags |= AST_FLAG_COUNTED;
            if (!word_at(builder, i + 1, "collection"))
                result->as.type_form.count = shift(&nodes);
        }
        if (word_at(builder, i, "checkable")) result->flags |= AST_FLAG_CHECKABLE;
    }
    result->as.type_form.element = shift(&nodes);
    if (kind == AST_COLLECTION_TYPE && event->next_token >= 2 &&
        word_at(builder, event->next_token - 2, "in") &&
        result->as.type_form.element &&
        result->as.type_form.element->next_token <= event->next_token - 2)
        result->as.type_form.zone =
            text_node(builder, AST_NAME, event->next_token - 1);
    return nodes ? NULL : result;
}

static AstNode *import_node(AstBuilder *builder, const ParseEvent *event)
{
    AstNode *result = new_node(builder, AST_IMPORT,
                               event->first_token, event->next_token);
    if (!result) return NULL;
    size_t i = event->first_token + 1;
    AstNode **tail = &result->as.import.items;
    while (i < event->next_token) {
        if (word_at(builder, i, "thus")) {
            result->flags |= AST_FLAG_THUS;
            tail = &result->as.import.thus;
            i++;
        } else if (token(builder, i)->kind == TOKEN_IDENTIFIER ||
                   word_at(builder, i, "forward") || word_at(builder, i, "pervasive") ||
                   word_at(builder, i, "const") || word_at(builder, i, "readonly") ||
                   word_at(builder, i, "var")) {
            unsigned flags = modifiers(builder, &i);
            AstNode *name = text_node(builder, AST_NAME, i++);
            if (!name) return NULL;
            name->flags = flags;
            *tail = name;
            tail = &name->next;
        } else i++;
    }
    return result;
}

static AstNode *finish_construct(AstBuilder *builder, const ParseEvent *event,
                                 AstNode *nodes, bool *handled)
{
    *handled = true;
    AstKind kind;
    switch (event->kind) {
    case PARSE_DECLARATION: return declaration_node(builder, event, nodes);
    case PARSE_TYPE: return structured_type(builder, event, nodes, handled);
    case PARSE_PROGRAM: kind = AST_PROGRAM; break;
    case PARSE_INCLUDE: kind = AST_INCLUDE; break;
    case PARSE_MODULE: kind = AST_MODULE_TYPE; break;
    case PARSE_RECORD: kind = AST_RECORD_TYPE; break;
    case PARSE_VARIANT: kind = AST_VARIANT; break;
    case PARSE_VARIANT_ARM: kind = AST_VARIANT_ARM; break;
    case PARSE_ROUTINE: kind = AST_ROUTINE_BODY; break;
    case PARSE_PARAMETERS: kind = AST_PARAMETERS; break;
    case PARSE_PARAMETER: kind = AST_PARAMETER; break;
    case PARSE_RESULT: kind = AST_RESULT; break;
    case PARSE_BINDING: kind = AST_BINDING; break;
    case PARSE_BLOCK: kind = AST_BLOCK; break;
    case PARSE_SCOPE: kind = AST_SCOPE; break;
    case PARSE_IMPORT: return import_node(builder, event);
    case PARSE_EXPORTS: kind = AST_EXPORTS; break;
    case PARSE_EXPORT_ITEM: kind = AST_EXPORT_ITEM; break;
    case PARSE_STRUCTURED_CONSTANT: kind = AST_STRUCTURED_CONSTANT; break;
    case PARSE_PRECONDITION: kind = AST_PRECONDITION; break;
    case PARSE_POSTCONDITION: kind = AST_POSTCONDITION; break;
    case PARSE_INVARIANT: kind = AST_INVARIANT; break;
    case PARSE_INITIAL_ACTION: kind = AST_INITIAL_ACTION; break;
    case PARSE_FINAL_ACTION: kind = AST_FINAL_ACTION; break;
    case PARSE_ADDRESS: kind = AST_ADDRESS; break;
    case PARSE_BITS: kind = AST_BITS; break;
    case PARSE_INITIALIZATION: kind = AST_INITIALIZER; break;
    case PARSE_CODE: kind = AST_CODE; break;
    case PARSE_BRANCH: kind = AST_BRANCH; break;
    case PARSE_CASE_ARM: kind = AST_CASE_ARM; break;
    case PARSE_LABELS: kind = AST_LABELS; break;
    case PARSE_GUARD: kind = AST_GUARD; break;
    case PARSE_CASE_OBJECT: {
        size_t i = event->first_token;
        modifiers(builder, &i);
        if (word_at(builder, i + 1, ":=") || word_at(builder, i + 1, "bound"))
            kind = AST_DISCRIMINANT;
        else { *handled = false; return NULL; }
        break;
    }
    case PARSE_STATEMENT: {
        size_t i = event->first_token;
        if (word_at(builder, i, "begin")) { *handled = false; return NULL; }
        if (word_at(builder, i, "if")) kind = AST_IF;
        else if (word_at(builder, i, "loop")) kind = AST_LOOP;
        else if (word_at(builder, i, "for")) kind = AST_FOR;
        else if (word_at(builder, i, "case")) kind = AST_CASE;
        else if (word_at(builder, i, "return")) kind = AST_RETURN;
        else if (word_at(builder, i, "exit")) kind = AST_EXIT;
        else if (word_at(builder, i, "assert")) kind = AST_ASSERT;
        else kind = nodes && nodes->next ? AST_ASSIGN : AST_CALL_STATEMENT;
        break;
    }
    default: *handled = false; return NULL;
    }
    AstNode *result = new_node(builder, kind, event->first_token, event->next_token);
    if (!result) return NULL;
    size_t i = event->first_token;
    if (kind == AST_PROGRAM) {
        AstNode **includes = &result->as.program.includes;
        AstNode **declarations = &result->as.program.declarations;
        while (nodes) {
            AstNode *child = shift(&nodes);
            AstNode ***tail = child->kind == AST_INCLUDE ? &includes : &declarations;
            **tail = child;
            *tail = &child->next;
        }
    } else if (kind == AST_INCLUDE) {
        i = event->first_token;
        if (token(builder, i)->kind == TOKEN_IDENTIFIER) {
            result->as.include.names = names(builder, &i);
            i++; /* from */
        }
        result->as.include.path = text_node(builder, AST_LITERAL, i);
    } else if (kind == AST_PARAMETER || kind == AST_RESULT) {
        if (kind == AST_RESULT) i++;
        else {
            result->flags = modifiers(builder, &i);
            if (!(result->flags & (AST_FLAG_CONST | AST_FLAG_VAR | AST_FLAG_READONLY)))
                result->flags |= AST_FLAG_CONST;
        }
        result->as.declaration.names = names(builder, &i);
        result->as.declaration.type = shift(&nodes);
    } else if (kind == AST_SCOPE) {
        if (word_at(builder, i, "checked")) result->flags |= AST_FLAG_CHECKED;
        if (word_at(builder, i, "not")) result->flags |= AST_FLAG_UNCHECKED;
        AstNode **declarations = &result->as.scope.declarations;
        AstNode **statements = &result->as.scope.statements;
        while (nodes) {
            AstNode *child = shift(&nodes);
            AstNode ***tail = is_declaration(child) ? &declarations : &statements;
            **tail = child;
            *tail = &child->next;
        }
    } else if (kind == AST_MODULE_TYPE || kind == AST_RECORD_TYPE) {
        if (kind == AST_MODULE_TYPE &&
            token(builder, i + 1)->kind == TOKEN_IDENTIFIER)
            result->as.type_form.name = text_node(builder, AST_NAME, i + 1);
        if (kind == AST_RECORD_TYPE && word_at(builder, i + 1, "aligned"))
            result->as.type_form.alignment = shift(&nodes);
        size_t header_end = event->next_token;
        AstNode **imports = &result->as.type_form.imports;
        AstNode **members = &result->as.type_form.members;
        while (nodes) {
            AstNode *child = shift(&nodes);
            if (child->kind == AST_IMPORT) {
                *imports = child; imports = &child->next;
            } else if (child->kind == AST_EXPORTS) result->as.type_form.exports = child;
            else {
                if (child->first_token < header_end) header_end = child->first_token;
                if (child->kind == AST_INITIAL_ACTION) result->as.type_form.initial = child;
                else if (child->kind == AST_INVARIANT) result->as.type_form.invariant = child;
                else if (child->kind == AST_FINAL_ACTION) result->as.type_form.final = child;
                else { *members = child; members = &child->next; }
            }
        }
        for (size_t j = i; j < header_end; j++) {
            if (word_at(builder, j, "checked"))
                result->flags |= j > i && word_at(builder, j - 1, "not") ?
                    AST_FLAG_UNCHECKED : AST_FLAG_CHECKED;
        }
        closing_name(builder, result, event);
    } else if (kind == AST_ROUTINE_BODY) {
        AstNode **imports = &result->as.routine.imports;
        while (nodes) {
            AstNode *child = shift(&nodes);
            if (child->kind == AST_IMPORT) { *imports = child; imports = &child->next; }
            else if (child->kind == AST_PRECONDITION) result->as.routine.pre = child;
            else if (child->kind == AST_POSTCONDITION) result->as.routine.post = child;
            else result->as.routine.body = child;
        }
        if (!result->as.routine.body)
            result->as.routine.body = new_node(builder, AST_FORWARD,
                event->next_token - 1, event->next_token);
        else closing_name(builder, result, event);
    } else if (kind == AST_BINDING || kind == AST_DISCRIMINANT) {
        result->flags = modifiers(builder, &i);
        result->as.binding.name = text_node(builder, AST_NAME, i);
        if (word_at(builder, i + 1, "bound")) result->flags |= AST_FLAG_BOUND;
        if (kind == AST_DISCRIMINANT && !(result->flags & AST_FLAG_BOUND))
            result->flags |= AST_FLAG_CONST;
        result->as.binding.value = shift(&nodes);
    } else if (kind == AST_EXPORT_ITEM) {
        result->flags = modifiers(builder, &i);
        AstNode *with = NULL;
        if (nodes && nodes->kind == AST_EXPORTS) with = shift(&nodes);
        else if (nodes && nodes->next && nodes->next->kind == AST_EXPORTS) {
            with = nodes->next;
            nodes->next = NULL;
        }
        result->as.export.with = with;
        if (has_range(builder, i, event->next_token)) {
            result->as.export.target = range_node(builder, event, nodes);
            nodes = NULL;
        } else if (nodes) result->as.export.target = shift(&nodes);
        else result->as.export.target = text_node(builder,
            token(builder, i)->kind == TOKEN_IDENTIFIER ? AST_NAME : AST_SYMBOL, i);
    } else if (kind == AST_VARIANT) {
        result->as.variant.tag = text_node(builder, AST_NAME, i + 1);
        if (word_at(builder, i + 2, "default"))
            result->as.variant.default_value = shift(&nodes);
        result->as.variant.arms = nodes; nodes = NULL;
    } else if (kind == AST_VARIANT_ARM || kind == AST_CASE_ARM) {
        bool otherwise = word_at(builder, i, "otherwise");
        if (otherwise) result->flags |= AST_FLAG_OTHERWISE;
        else result->as.arm.labels = shift(&nodes);
        if (kind == AST_CASE_ARM) {
            result->as.arm.body = shift(&nodes);
            if (!otherwise) result->as.arm.end_label = shift(&nodes);
        } else {
            AstNode **tail = &result->as.arm.body;
            while (nodes && is_declaration(nodes)) {
                AstNode *child = shift(&nodes);
                *tail = child; tail = &child->next;
            }
            if (!otherwise) result->as.arm.end_label = shift(&nodes);
        }
    } else if (kind == AST_BRANCH) {
        if (!word_at(builder, i, "else")) result->as.branch.condition = shift(&nodes);
        else result->flags |= AST_FLAG_OTHERWISE;
        result->as.branch.body = shift(&nodes);
    } else if (kind == AST_FOR) {
        result->as.for_stmt.name = text_node(builder, AST_NAME, i + 1);
        if (word_at(builder, i + 2, "decreasing")) result->flags |= AST_FLAG_DECREASING;
        result->as.for_stmt.generator = shift(&nodes);
        result->as.for_stmt.body = shift(&nodes);
    } else if (kind == AST_CASE) {
        result->as.case_stmt.selector = shift(&nodes);
        result->as.case_stmt.arms = nodes; nodes = NULL;
    } else if (kind == AST_ASSIGN) {
        result->as.assignment.target = shift(&nodes);
        result->as.assignment.value = shift(&nodes);
    } else if (kind == AST_RETURN || kind == AST_EXIT) {
        if (nodes && nodes->kind != AST_GUARD)
            result->as.transfer.value = shift(&nodes);
        if (nodes) {
            AstNode *guard = shift(&nodes);
            result->as.transfer.guard = guard->as.single.value;
        }
    } else if (kind == AST_ASSERT || kind == AST_PRECONDITION ||
               kind == AST_POSTCONDITION || kind == AST_INVARIANT) {
        if (nodes && is_declaration(nodes)) {
            result->as.assertion.abstraction = shift(&nodes);
            /* Diagnostics belong to the executable invariant, not its
             * preceding verification annotation. */
            size_t keyword = result->as.assertion.abstraction->next_token;
            while (keyword < event->next_token && word_at(builder, keyword, ";")) keyword++;
            if (keyword < event->next_token && word_at(builder, keyword, "invariant"))
                locate(builder, result, keyword, event->next_token);
        }
        result->as.assertion.condition = shift(&nodes);
    } else if (kind == AST_ADDRESS) {
        result->as.address.value = shift(&nodes);
        result->as.address.bits = shift(&nodes);
    } else if (kind == AST_BITS) {
        result->as.single.value = range_node(builder, event, nodes);
        nodes = NULL;
    } else if (kind == AST_PARAMETERS || kind == AST_STRUCTURED_CONSTANT ||
               kind == AST_CODE || kind == AST_EXPORTS || kind == AST_IF ||
               kind == AST_LABELS) {
        result->as.list.items = nodes; nodes = NULL;
    } else result->as.single.value = shift(&nodes);
    return nodes || builder->failed ? NULL : result;
}

static AstNode *finish(AstBuilder *builder, const ParseEvent *event,
                       AstNode *nodes)
{
    bool handled;
    AstNode *construct_node = finish_construct(builder, event, nodes, &handled);
    if (handled) return construct_node;
    if (event->kind == PARSE_DESIGNATOR) return designator(builder, event, nodes);
    if (event->kind == PARSE_TYPE &&
        enumeration_shape(builder, event->first_token, event->next_token)) {
        if (nodes && !nodes->next && nodes->kind == AST_ENUMERATION) return nodes;
        AstNode *result = new_node(builder, AST_ENUMERATION,
                                   event->first_token, event->next_token);
        if (!result) return NULL;
        AstNode **tail = &result->as.enumeration.values;
        for (size_t i = event->first_token + 1; i < event->next_token - 1; i += 2) {
            AstNode *value = text_node(builder, AST_NAME, i);
            if (!value) return NULL;
            *tail = value;
            tail = &value->next;
        }
        return result;
    }
    if ((event->kind == PARSE_TYPE || event->kind == PARSE_ARGUMENT ||
         event->kind == PARSE_LABEL) &&
        has_range(builder, event->first_token, event->next_token)) {
        if (nodes && !nodes->next && nodes->kind == AST_RANGE) return nodes;
        if (!nodes || !nodes->next || nodes->next->next) return NULL;
        AstNode *result = new_node(builder, AST_RANGE,
                                   event->first_token, event->next_token);
        if (!result) return NULL;
        result->as.range.lower = nodes;
        result->as.range.upper = nodes->next;
        nodes->next = NULL;
        return result;
    }
    if (!nodes) {
        const Token *first = token(builder, event->first_token);
        if ((event->kind == PARSE_FACTOR || event->kind == PARSE_END_LABEL) &&
            (first->kind == TOKEN_NUMBER || first->kind == TOKEN_REAL || first->kind == TOKEN_STRING ||
             first->kind == TOKEN_CHARACTER))
            return text_node(builder, AST_LITERAL, event->first_token);
        if (event->kind == PARSE_END_LABEL && first->kind == TOKEN_IDENTIFIER)
            return text_node(builder, AST_NAME, event->first_token);
        if (event->kind == PARSE_ARGUMENT) {
            if (token_is(first, "all"))
                return new_node(builder, AST_ALL, event->first_token,
                                event->next_token);
            if (token_is(first, "any") || token_is(first, "unknown") ||
                token_is(first, "parameter"))
                return text_node(builder, AST_ACTUAL, event->first_token);
        }
        return NULL;
    }
    if (nodes->next) return NULL;
    if (event->kind == PARSE_FACTOR &&
        word_at(builder, event->first_token, "(")) nodes->parentheses++;
    locate(builder, nodes, event->first_token, event->next_token);
    return nodes;
}

static void construct(void *context, const ParseEvent *event)
{
    AstBuilder *builder = context;
    if (builder->failed) return;
    if (event->entering) {
        AstFrame *frames = worklist_reserve(builder->frames, &builder->capacity,
            builder->depth, 1, sizeof(*frames));
        if (!frames) {
            builder_error(builder, event->span, "out of memory while growing AST construction frames");
            return;
        }
        builder->frames = frames;
        builder->frames[builder->depth++] = (AstFrame){event->kind, NULL};
        return;
    }
    if (!event->success) { builder->failed = true; return; }
    if (!builder->depth) {
        builder_error(builder, event->span, "unbalanced AST builder events");
        return;
    }
    AstFrame *frame = &builder->frames[--builder->depth];
    if (frame->kind != event->kind) {
        builder_error(builder, event->span, "mismatched AST builder events");
        return;
    }
    AstNode *node = finish(builder, event, reverse(frame->nodes));
    if (!node) {
        char message[128];
        snprintf(message, sizeof(message), "cannot build AST for %s",
                 parse_construct_name(event->kind));
        builder_error(builder, event->span, message);
        return;
    }
    if (builder->depth) {
        AstFrame *parent = &builder->frames[builder->depth - 1];
        node->next = parent->nodes;
        parent->nodes = node;
    } else builder->root = node;
}

static bool operator_kind(AstBuilder *builder, const ParseOperation *operation,
                          AstOperator *result)
{
    const Token *first = token(builder, operation->first_token);
    if (operation->operands == 1) {
        *result = token_is(first, "-") ? AST_NEGATE : AST_NOT;
        return true;
    }
    if (token_is(first, "not")) {
        *result = token_is(token(builder, operation->first_token + 1), "=") ?
            AST_NOT_EQUAL : AST_NOT_IN;
        return true;
    }
    static const struct { const char *text; AstOperator op; } ops[] = {
        {"+", AST_ADD}, {"-", AST_SUBTRACT}, {"*", AST_MULTIPLY},
        {"/", AST_REAL_DIVIDE}, {"div", AST_DIVIDE}, {"mod", AST_MODULO}, {"xor", AST_XOR},
        {"=", AST_EQUAL}, {"<", AST_LESS}, {"<=", AST_LESS_EQUAL},
        {">", AST_GREATER}, {">=", AST_GREATER_EQUAL}, {"in", AST_IN},
        {"and", AST_AND}, {"or", AST_OR}, {"->", AST_IMPLIES}
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); i++) {
        if (token_is(first, ops[i].text)) { *result = ops[i].op; return true; }
    }
    return false;
}

static void operation(void *context, const ParseOperation *operation)
{
    AstBuilder *builder = context;
    if (builder->failed) return;
    AstOperator op;
    if (!builder->depth || !operator_kind(builder, operation, &op)) {
        builder_error(builder, operation->span, "invalid AST operator event");
        return;
    }
    AstFrame *frame = &builder->frames[builder->depth - 1];
    AstNode *right = pop(frame);
    AstNode *left = operation->operands == 2 ? pop(frame) : NULL;
    if (!right || (operation->operands == 2 && !left)) {
        builder_error(builder, operation->span, "missing AST operator operand");
        return;
    }
    AstNode *node = new_node(builder, operation->operands == 1 ?
        AST_UNARY : AST_BINARY, left ? left->first_token : operation->first_token,
        right->next_token);
    if (!node) return;
    node->operator_span = operation->span;
    if (left) {
        node->as.binary.op = op;
        node->as.binary.left = left;
        node->as.binary.right = right;
    } else {
        node->as.unary.op = op;
        node->as.unary.operand = right;
    }
    node->next = frame->nodes;
    frame->nodes = node;
}

AstNode *ast_parse_expression(AstContext *context, const TokenBuffer *tokens)
{
    AstBuilder builder = {0};
    builder.context = context;
    builder.tokens = tokens;
    ParseEvents events = {&builder, construct, operation};
    bool parsed = parser_expression(tokens, &events, context->diagnostics.stream);
    AstNode *root = parsed && !builder.failed && !builder.depth ? builder.root : NULL;
    free(builder.frames);
    return root;
}

AstNode *ast_parse_program(AstContext *context, const TokenBuffer *tokens)
{
    AstBuilder builder = {0};
    builder.context = context;
    builder.tokens = tokens;
    ParseEvents events = {&builder, construct, operation};
    bool parsed = parser_program(tokens, &events, context->diagnostics.stream);
    AstNode *root = parsed && !builder.failed && !builder.depth ? builder.root : NULL;
    free(builder.frames);
    return root;
}
