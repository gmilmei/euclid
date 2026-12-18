#include "parser.h"
#include "worklist.h"
#include <string.h>

typedef struct DesignatorShape {
    bool value, variable, base, procedure, type_name;
} DesignatorShape;

typedef struct ArgumentShape {
    bool expression, element, actual, all;
} ArgumentShape;

/* Each grammar rule retains its logical call and return order. The dispatcher
 * stores suspended calls on the heap instead of the C stack. Negative event
 * entries are helpers which do not introduce an AST construction frame. */
#define PARSER_RULES(X) \
    X(expression, PARSE_EXPRESSION) X(disjunction, -1) \
    X(conjunction, -1) X(negation, -1) X(relation, -1) \
    X(sum, -1) X(sum_form, -1) X(term, -1) X(factor, PARSE_FACTOR) \
    X(designator, PARSE_DESIGNATOR) X(argument, PARSE_ARGUMENT) \
    X(simple_type, PARSE_TYPE) X(type, PARSE_TYPE) \
    X(assertion, -1) X(pre_post, -1) \
    X(export_list, PARSE_EXPORTS) X(export_item, PARSE_EXPORT_ITEM) \
    X(declarations, -1) X(declaration, PARSE_DECLARATION) \
    X(label, PARSE_LABEL) X(labels, PARSE_LABELS) X(label_end, PARSE_END_LABEL) \
    X(record_fields, -1) X(variant_arm, PARSE_VARIANT_ARM) X(variant, PARSE_VARIANT) \
    X(address, PARSE_ADDRESS) X(bits, PARSE_BITS) X(initialization, -1) \
    X(machine_field, PARSE_DECLARATION) X(record_type, PARSE_RECORD) \
    X(module_type, PARSE_MODULE) X(initial_action, PARSE_INITIAL_ACTION) \
    X(final_action, PARSE_FINAL_ACTION) X(invariant, PARSE_INVARIANT) \
    X(formal_section, PARSE_PARAMETER) X(formals, -1) \
    X(binding, PARSE_BINDING) X(block, PARSE_BLOCK) X(routine, PARSE_ROUTINE) \
    X(code, PARSE_CODE) X(result, PARSE_RESULT) \
    X(structured_constant, PARSE_STRUCTURED_CONSTANT) \
    X(branch, PARSE_BRANCH) X(case_object, PARSE_CASE_OBJECT) \
    X(case_arm, PARSE_CASE_ARM) X(guard, -1) \
    X(statement, PARSE_STATEMENT) X(scope, PARSE_SCOPE) X(program, PARSE_PROGRAM)

#define RULE_ENUM(name, event) RULE_##name,
typedef enum ParserRule { PARSER_RULES(RULE_ENUM) } ParserRule;
#undef RULE_ENUM

typedef struct ParserFrame {
    ParserRule rule;
    unsigned state;
    int event;
    size_t start, op, end, before, errors, count;
    bool option, flag, other, expressions, elements, actuals, final_name, bare_name;
    DesignatorShape shape;
    ArgumentShape argument;
} ParserFrame;

typedef struct Parser {
    const TokenBuffer *input;
    size_t at, errors;
    FILE *diagnostics;
    ParseEvents *events;
    DesignatorShape shape;
    ArgumentShape argument;
    bool value, type_name, sum_shape, result, fatal;
    ParserFrame *frames;
    size_t count, capacity;
} Parser;

typedef enum ParserStep { STEP_FAILURE, STEP_SUCCESS, STEP_WAIT } ParserStep;
static bool run_parser(Parser *p, ParserRule rule, bool option);
static const Token *current(Parser *p) { return &p->input->tokens[p->at]; }

static bool is(Parser *p, const char *word)
{
    return token_is(current(p), word);
}

static bool next_is(Parser *p, const char *word)
{
    return p->at + 1 < p->input->count &&
        token_is(&p->input->tokens[p->at + 1], word);
}

static bool take(Parser *p, const char *word)
{
    if (!is(p, word)) return false;
    p->at++;
    return true;
}

static void print_found_token(FILE *stream, const Token *token)
{
    size_t length = token->length < 80 ? token->length : 80;
    while (length && length < token->length &&
           ((unsigned char)token->text[length] & 0xc0) == 0x80) length--;
    fputc('\'', stream);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)token->text[i];
        if (c == '\n') fputs("\\n", stream);
        else if (c == '\r') fputs("\\r", stream);
        else if (c == '\t') fputs("\\t", stream);
        else if (c == '\\' || c == '\'') {
            fputc('\\', stream);
            fputc(c, stream);
        } else if (c < 32 || c == 127) fprintf(stream, "\\x%02x", c);
        else fputc(c, stream);
    }
    if (length < token->length) fputs("...", stream);
    fputs("'\n", stream);
}

static bool fail(Parser *p, const char *expected)
{
    const Token *t = current(p);
    p->errors++;
    if (p->diagnostics) {
        fprintf(p->diagnostics, "%s:%zu:%zu: error: expected %s, found ",
                t->span.file_name, t->span.start.line,
                t->span.start.column, expected);
        if (t->kind == TOKEN_EOF) fputs("end of file\n", p->diagnostics);
        else print_found_token(p->diagnostics, t);
    }
    return false;
}

static bool expect(Parser *p, const char *word)
{
    if (take(p, word)) return true;
    fail(p, word);
    if (p->diagnostics && strcmp(word, ")") == 0) {
        size_t depth = 0;
        for (size_t i = p->at; i > 0;) {
            const Token *t = &p->input->tokens[--i];
            if (token_is(t, ")")) depth++;
            else if (token_is(t, "(")) {
                if (depth) depth--;
                else {
                    fprintf(p->diagnostics,
                            "%s:%zu:%zu: note: opening '(' is here\n",
                            t->span.file_name, t->span.start.line,
                            t->span.start.column);
                    break;
                }
            }
        }
    }
    return false;
}

static bool separator(Parser *p)
{
    take(p, ";");
    return true;
}

static bool identifier(Parser *p)
{
    if (current(p)->kind != TOKEN_IDENTIFIER) return fail(p, "identifier");
    p->at++;
    return true;
}

static bool enter(Parser *p, ParseConstruct kind)
{
    if (p->events && p->events->construct) {
        SourceSpan span = current(p)->span;
        span.end = span.start;
        ParseEvent event = {kind, true, false, p->at, p->at, span};
        p->events->construct(p->events->context, &event);
    }
    return true;
}

static bool leave(Parser *p, ParseConstruct kind, size_t start, bool ok)
{
    if (p->events && p->events->construct) {
        SourceSpan span = p->input->tokens[start].span;
        span.end = span.start;
        if (p->at > start) span.end = p->input->tokens[p->at - 1].span.end;
        ParseEvent event = {kind, false, ok, start, p->at, span};
        p->events->construct(p->events->context, &event);
    }
    return ok;
}

static bool identifiers(Parser *p)
{
    if (!identifier(p)) return false;
    while (take(p, ",")) if (!identifier(p)) return false;
    return true;
}

static void operation(Parser *p, size_t start, size_t end, unsigned operands)
{
    if (!p->events || !p->events->operation) return;
    SourceSpan span = p->input->tokens[start].span;
    span.end = p->input->tokens[end - 1].span.end;
    ParseOperation op = {start, end, operands, span};
    p->events->operation(p->events->context, &op);
}

static void condition(Parser *p)
{
    if (!take(p, "const") && !take(p, "readonly")) take(p, "var");
}

static bool checked(Parser *p)
{
    if (take(p, "checked")) return true;
    if (is(p, "not") && next_is(p, "checked")) p->at += 2;
    return true;
}

static bool literal(Parser *p)
{
    TokenKind k = current(p)->kind;
    if (k != TOKEN_NUMBER && k != TOKEN_REAL && k != TOKEN_STRING && k != TOKEN_CHARACTER)
        return fail(p, "literal");
    p->at++;
    return true;
}

static bool enumeration_start(Parser *p)
{
    if (!is(p, "(")) return false;
    size_t i = p->at + 1;
    if (p->input->tokens[i].kind != TOKEN_IDENTIFIER) return false;
    i++;
    if (!token_is(&p->input->tokens[i], ",")) return false;
    while (i < p->input->count && token_is(&p->input->tokens[i], ",")) {
        i++;
        if (i >= p->input->count ||
            p->input->tokens[i].kind != TOKEN_IDENTIFIER) return false;
        i++;
    }
    return i < p->input->count && token_is(&p->input->tokens[i], ")");
}

static bool imports(Parser *p)
{
    while (is(p, "imports")) {
        size_t start = p->at;
        if (!enter(p, PARSE_IMPORT)) return false;
        p->at++;
        bool ok = true;
        for (int part = 0; part < 2 && ok; part++) {
            ok = expect(p, "(");
            if (ok && !take(p, ")")) {
                do {
                    take(p, "forward");
                    take(p, "pervasive");
                    condition(p);
                    ok = identifier(p);
                } while (ok && take(p, ","));
                ok = ok && expect(p, ")");
            }
            if (!ok || !take(p, "thus")) break;
            if (part == 1) ok = fail(p, "end of import clause");
        }
        if (ok) separator(p);
        ok = leave(p, PARSE_IMPORT, start, ok);
        if (!ok) return false;
        if (is(p, ";") && next_is(p, "imports")) p->at++;
    }
    return true;
}

static bool declaration_start(Parser *p)
{
    return is(p, "pervasive") || is(p, "const") || is(p, "var") ||
        is(p, "bind") || is(p, "type") || is(p, "procedure") ||
        is(p, "function") || is(p, "inline") || is(p, "converter") ||
        is(p, "assert");
}

static bool end_named(Parser *p, const char *kind)
{
    return expect(p, "end") && (take(p, kind) || identifier(p));
}

static bool stop_scope(Parser *p)
{
    return is(p, "end") || is(p, "else") || is(p, "elseif") ||
        is(p, "otherwise") || current(p)->kind == TOKEN_EOF;
}

static bool include_item(Parser *p)
{
    size_t start = p->at;
    if (!enter(p, PARSE_INCLUDE)) return false;
    bool ok = true;
    if (current(p)->kind == TOKEN_IDENTIFIER)
        ok = identifiers(p) && expect(p, "from");
    if (ok && current(p)->kind != TOKEN_STRING) ok = fail(p, "file name string");
    if (ok) p->at++;
    return leave(p, PARSE_INCLUDE, start, ok);
}

static ParserStep schedule(Parser *p, ParserRule rule, bool option)
{
    ParserFrame *frames = worklist_reserve(p->frames, &p->capacity,
        p->count, 1, sizeof(*frames));
    if (!frames) {
        const Token *token = current(p);
        p->errors++; p->fatal = true;
        if (p->diagnostics)
            fprintf(p->diagnostics, "%s:%zu:%zu: error: out of memory while growing parser frames\n",
                token->span.file_name, token->span.start.line, token->span.start.column);
        return STEP_FAILURE;
    }
    p->frames = frames;
#define RULE_EVENT(name, event) [RULE_##name] = event,
    static const int events[] = {PARSER_RULES(RULE_EVENT)};
#undef RULE_EVENT
    int event = events[rule];
    if (rule == RULE_pre_post && is(p, option ? "pre" : "post"))
        event = option ? PARSE_PRECONDITION : PARSE_POSTCONDITION;
    if (rule == RULE_formals && is(p, "(")) event = PARSE_PARAMETERS;
    if (rule == RULE_guard && is(p, "when")) event = PARSE_GUARD;
    if (rule == RULE_initialization && is(p, ":=")) event = PARSE_INITIALIZATION;
    p->frames[p->count++] = (ParserFrame){.rule = rule, .option = option,
        .start = p->at, .event = event};
    if (event >= 0) enter(p, (ParseConstruct)event);
    return STEP_WAIT;
}

/* A suspension saves its continuation before schedule can relocate frames.
 * Only frame fields may hold values across AWAIT/CALL. Each call occupies its
 * own source line, which identifies the continuation within that rule. */
#define BEGIN_RULE switch (f->state) { case 0:
#define END_RULE } return STEP_FAILURE
#define FINISH(ok) return (ok) ? STEP_SUCCESS : STEP_FAILURE
#define REQUIRE(ok) do { if (!(ok)) { FINISH(false); } } while (0)
#define AWAIT_OPTION(rule, option) do { \
    f->state = __LINE__; return schedule(p, RULE_##rule, option); \
    case __LINE__:; \
} while (0)
#define AWAIT(rule) AWAIT_OPTION(rule, false)
#define CALL_OPTION(rule, option) do { AWAIT_OPTION(rule, option); REQUIRE(p->result); } while (0)
#define CALL(rule) CALL_OPTION(rule, false)

static bool trial_expression(Parser *p, bool require_boundary)
{
    /* Expressions cannot introduce declarations or structured constants, so
     * a probe never starts another probe. Its token buffer remains borrowed. */
    Parser trial = *p;
    trial.diagnostics = NULL; trial.events = NULL;
    trial.frames = NULL; trial.count = trial.capacity = 0;
    bool ok = run_parser(&trial, RULE_expression, false);
    if (trial.fatal) {
        const Token *token = current(p);
        p->errors++; p->fatal = true;
        if (p->diagnostics)
            fprintf(p->diagnostics, "%s:%zu:%zu: error: out of memory while probing a constant expression\n",
                token->span.file_name, token->span.start.line, token->span.start.column);
    }
    return ok && (!require_boundary || is(&trial, ",") || is(&trial, ")"));
}

static ParserStep parse_argument(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "all")) {
        f->argument.element = f->argument.all = true;
        FINISH(true);
    }
    if (take(p, "any") || take(p, "unknown") || take(p, "parameter")) {
        f->argument.actual = true;
        FINISH(true);
    }
    if (enumeration_start(p)) {
        f->argument.element = true;
        CALL(simple_type);
        FINISH(true);
    }
    CALL_OPTION(expression, true);
    f->argument.expression = f->argument.actual = p->value;
    f->argument.element = p->value || p->type_name;
    if (take(p, "..")) {
        REQUIRE((p->value && p->sum_shape) || fail(p, "sum before '..'"));
        AWAIT(sum);
        REQUIRE((p->result && p->value) || fail(p, "sum after '..'"));
        f->argument = (ArgumentShape){.element = true};
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_designator(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(identifier(p));
    f->shape = (DesignatorShape){true, true, true, true, true};
    f->bare_name = f->final_name = true;
    for (;;) {
        if (take(p, ".")) {
            REQUIRE(f->shape.base || fail(p, "variable or function before '.'"));
            REQUIRE(identifier(p));
            f->shape = (DesignatorShape){true, true, true, true, true};
            f->final_name = true; f->bare_name = false;
        } else if (take(p, "^")) {
            REQUIRE(f->shape.base || fail(p, "pointer designator before '^'"));
            f->shape = (DesignatorShape){true, true, true, false, false};
            f->final_name = f->bare_name = false;
        } else if (take(p, "(")) {
            f->expressions = f->elements = f->actuals = true;
            f->count = 0;
            if (!take(p, ")")) {
                do {
                    CALL(argument);
                    f->count++;
                    f->expressions &= p->argument.expression;
                    f->elements &= p->argument.element;
                    f->actuals &= p->argument.actual;
                } while (take(p, ","));
                REQUIRE(expect(p, ")"));
            }
            bool function = f->final_name && f->count && f->expressions;
            bool variable = f->shape.base && f->count == 1 && f->expressions;
            bool set = f->bare_name && f->elements;
            bool application = f->final_name && f->count && f->actuals;
            f->shape = (DesignatorShape){function || variable || set,
                variable, function || variable, function, application};
            REQUIRE(f->shape.value || f->shape.type_name || fail(p, "valid call, index, set or type application"));
            f->final_name = f->bare_name = false;
        } else {
            p->shape = f->shape;
            FINISH(true);
        }
    }
    END_RULE;
}

static ParserStep parse_factor(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "-")) {
        AWAIT(factor);
        f->flag = p->result;
        if (f->flag && !p->value) f->flag = fail(p, "value after unary '-'");
        p->type_name = false;
        if (f->flag) operation(p, f->start, f->start + 1, 1);
    } else if (take(p, "(")) {
        AWAIT(expression);
        f->flag = p->result && expect(p, ")");
        p->type_name = false;
    } else if (current(p)->kind == TOKEN_IDENTIFIER) {
        AWAIT(designator);
        f->flag = p->result;
        p->value = p->shape.value; p->type_name = p->shape.type_name;
    } else {
        TokenKind kind = current(p)->kind;
        f->flag = kind == TOKEN_NUMBER || kind == TOKEN_REAL || kind == TOKEN_STRING || kind == TOKEN_CHARACTER;
        if (f->flag) p->at++;
        else fail(p, "expression operand (identifier, literal, '(' or '-')");
        p->value = f->flag; p->type_name = false;
    }
    FINISH(f->flag);
    END_RULE;
}

static ParserStep parse_term(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(factor);
    while (is(p, "*") || is(p, "/") || is(p, "div") || is(p, "mod")) {
        REQUIRE(p->value || fail(p, "value before multiplying operator"));
        f->op = p->at++;
        CALL(factor);
        REQUIRE(p->value || fail(p, "value after multiplying operator"));
        p->type_name = false;
        operation(p, f->op, f->op + 1, 2);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_sum_form(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(term);
    while (is(p, "+") || is(p, "-") || is(p, "xor")) {
        REQUIRE(p->value || fail(p, "value before adding operator"));
        f->op = p->at++;
        CALL(term);
        REQUIRE(p->value || fail(p, "value after adding operator"));
        p->type_name = false;
        operation(p, f->op, f->op + 1, 2);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_sum(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(sum_form);
    FINISH(p->value || fail(p, "sum expression"));
    END_RULE;
}

static ParserStep parse_relation(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(sum_form);
    f->flag = p->value;
    p->sum_shape = true;
    f->op = p->at;
    if (take(p, "=") || take(p, "<") || take(p, "<=") || take(p, ">") || take(p, ">=")) {
        /* The right operand is a sum. */
    } else if (take(p, "not")) {
        if (!take(p, "=")) { REQUIRE(expect(p, "in")); f->other = true; }
    } else if (take(p, "in")) f->other = true;
    else { FINISH(true); }
    REQUIRE(f->flag || fail(p, "value before relational operator"));
    f->end = p->at;
    if (f->other) {
        AWAIT_OPTION(simple_type, true);
    } else {
        AWAIT(sum);
    }
    f->flag = p->result;
    if (f->flag && !f->other && !p->value) f->flag = fail(p, "relational operand");
    p->value = f->flag; p->type_name = p->sum_shape = false;
    if (f->flag) operation(p, f->op, f->end, 2);
    FINISH(f->flag);
    END_RULE;
}

static ParserStep parse_negation(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    f->op = p->at; f->flag = take(p, "not");
    AWAIT(relation);
    f->other = p->result;
    if (f->other && f->flag && !p->value) f->other = fail(p, "value after 'not'");
    if (f->flag) p->type_name = p->sum_shape = false;
    if (f->other && f->flag) operation(p, f->op, f->op + 1, 1);
    FINISH(f->other);
    END_RULE;
}

static ParserStep parse_conjunction(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(negation);
    while (is(p, "and")) {
        REQUIRE(p->value || fail(p, "value before 'and'"));
        f->op = p->at++;
        CALL(negation);
        REQUIRE(p->value || fail(p, "value after 'and'"));
        p->type_name = p->sum_shape = false;
        operation(p, f->op, f->op + 1, 2);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_disjunction(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(conjunction);
    while (is(p, "or")) {
        REQUIRE(p->value || fail(p, "value before 'or'"));
        f->op = p->at++;
        CALL(conjunction);
        REQUIRE(p->value || fail(p, "value after 'or'"));
        p->type_name = p->sum_shape = false;
        operation(p, f->op, f->op + 1, 2);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_expression(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    AWAIT(disjunction);
    f->flag = p->result;
    if (f->flag && is(p, "->")) {
        REQUIRE(p->value || fail(p, "value before '->'"));
        f->op = p->at++;
        AWAIT(disjunction);
        f->flag = p->result;
        if (f->flag && !p->value) f->flag = fail(p, "value after '->'");
        p->type_name = p->sum_shape = false;
        if (f->flag) operation(p, f->op, f->op + 1, 2);
    }
    if (f->flag && !p->value && !(f->option && p->type_name)) f->flag = fail(p, "expression");
    FINISH(f->flag);
    END_RULE;
}

static ParserStep parse_simple_type(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (current(p)->kind != TOKEN_IDENTIFIER && current(p)->kind != TOKEN_NUMBER && current(p)->kind != TOKEN_REAL &&
        current(p)->kind != TOKEN_STRING && current(p)->kind != TOKEN_CHARACTER &&
        !is(p, "(") && !is(p, "-")) { FINISH(fail(p, "simple type")); }
    if (enumeration_start(p)) {
        p->at++; f->flag = identifiers(p) && expect(p, ")");
        p->value = false; p->type_name = true;
        FINISH(f->flag);
    }
    CALL(sum_form);
    if (take(p, "..")) {
        REQUIRE(p->value || fail(p, "sum before '..'"));
        CALL(sum);
        FINISH(p->value || fail(p, "sum after '..'"));
    }
    if (p->at == f->start + 3 && token_is(&p->input->tokens[f->start], "(") &&
        p->input->tokens[f->start + 1].kind == TOKEN_IDENTIFIER &&
        token_is(&p->input->tokens[f->start + 2], ")")) {
        p->value = false; p->type_name = true;
        FINISH(true);
    }
    FINISH(p->type_name || (f->option && p->value) || fail(p, "type name or type application"));
    END_RULE;
}

static ParserStep parse_assertion(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (!take(p, "(")) { FINISH(true); }
    CALL(expression);
    FINISH(expect(p, ")"));
    END_RULE;
}

static ParserStep parse_pre_post(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->event < 0) { FINISH(true); }
    p->at++;
    CALL(assertion);
    FINISH(separator(p));
    END_RULE;
}

static ParserStep parse_export_list(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "("));
    do {
        CALL(export_item);
    } while (take(p, ","));
    FINISH(expect(p, ")"));
    END_RULE;
}

static ParserStep parse_export_item(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    f->flag = is(p, "const") || is(p, "readonly") || is(p, "var");
    condition(p);
    if (f->flag) {
        REQUIRE(identifier(p));
        if (take(p, "with")) {
            CALL(export_list);
        }
    } else if (take(p, ":=") || take(p, "=") || take(p, "^")) {
        FINISH(true);
    } else {
        f->before = p->at;
        CALL(sum);
        if (take(p, "..")) {
            CALL(sum);
        } else {
            REQUIRE((p->at == f->before + 1 && p->input->tokens[f->before].kind == TOKEN_IDENTIFIER) ||
                fail(p, "exported identifier or subrange"));
            if (take(p, "with")) {
                CALL(export_list);
            }
        }
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_declarations(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    while (declaration_start(p)) {
        CALL(declaration);
        separator(p);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_label(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    CALL(expression);
    if (take(p, "..")) {
        REQUIRE(p->sum_shape || fail(p, "sum before case-label '..'"));
        CALL(sum);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_labels(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    do {
        CALL(label);
    } while (take(p, ","));
    FINISH(true);
    END_RULE;
}

static ParserStep parse_label_end(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "(")) {
        CALL(label);
        FINISH(expect(p, ")"));
    }
    if (current(p)->kind == TOKEN_IDENTIFIER) { FINISH(identifier(p)); }
    if (current(p)->kind == TOKEN_NUMBER || current(p)->kind == TOKEN_REAL || current(p)->kind == TOKEN_STRING ||
        current(p)->kind == TOKEN_CHARACTER) { FINISH(literal(p)); }
    FINISH(fail(p, "case end label (parenthesize an expression or range)"));
    END_RULE;
}

static ParserStep parse_record_fields(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(is(p, "const") || is(p, "var") || fail(p, "record declaration"));
    do {
        CALL(declaration);
        separator(p);
    } while (is(p, "const") || is(p, "var"));
    FINISH(true);
    END_RULE;
}

static ParserStep parse_variant_arm(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->option) { REQUIRE(expect(p, "otherwise")); }
    else {
        CALL(labels);
    }
    REQUIRE(expect(p, "=>"));
    CALL(record_fields);
    if (!f->option) {
        REQUIRE(expect(p, "end"));
        CALL(label_end);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_variant(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "case") && identifier(p));
    if (take(p, "default")) {
        CALL(expression);
    }
    REQUIRE(expect(p, "of"));
    while (!is(p, "end") && !is(p, "otherwise") && current(p)->kind != TOKEN_EOF) {
        if (take(p, ";")) continue;
        CALL(variant_arm);
        separator(p);
    }
    if (is(p, "otherwise")) {
        CALL_OPTION(variant_arm, true);
    }
    FINISH(expect(p, "end") && expect(p, "case"));
    END_RULE;
}

static ParserStep parse_address(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "(") && expect(p, "at"));
    CALL(expression);
    if (f->option && is(p, "bits")) {
        CALL(bits);
    }
    FINISH(expect(p, ")"));
    END_RULE;
}

static ParserStep parse_bits(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    p->at++;
    CALL(sum);
    REQUIRE(expect(p, ".."));
    CALL(sum);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_initialization(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->event < 0) { FINISH(true); }
    p->at++;
    CALL(expression);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_machine_field(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "var") && identifier(p));
    CALL_OPTION(address, true);
    REQUIRE(expect(p, ":"));
    if (!take(p, "forward")) {
        CALL(type);
    }
    CALL(initialization);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_record_type(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "record"));
    if (f->option) {
        if (take(p, "aligned")) {
            REQUIRE(expect(p, "mod"));
            CALL(expression);
        }
        f->flag = false;
        while (is(p, "const") || is(p, "var")) {
            f->flag = true;
            if (is(p, "const")) {
                CALL(declaration);
            } else {
                CALL(machine_field);
            }
            separator(p);
        }
        if (!f->flag) separator(p);
    } else {
        if (is(p, "const") || is(p, "var")) {
            CALL(record_fields);
        }
        if (is(p, "case")) {
            CALL(variant);
        }
        separator(p);
    }
    FINISH(end_named(p, "record"));
    END_RULE;
}

static ParserStep parse_module_type(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "module"));
    if (current(p)->kind == TOKEN_IDENTIFIER) p->at++;
    REQUIRE(imports(p));
    if (take(p, "exports")) {
        CALL(export_list);
        separator(p);
    }
    checked(p);
    if (declaration_start(p)) {
        CALL(declarations);
    } else separator(p);
    if (is(p, "initially")) {
        CALL(initial_action);
    }
    if (is(p, "abstraction") || is(p, "invariant")) {
        CALL(invariant);
    }
    if (is(p, "finally")) {
        CALL(final_action);
    }
    FINISH(end_named(p, "module"));
    END_RULE;
}

static ParserStep parse_initial_action(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    p->at++;
    CALL(routine);
    FINISH(separator(p));
    END_RULE;
}

static ParserStep parse_final_action(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    p->at++;
    CALL(routine);
    FINISH(separator(p));
    END_RULE;
}

static ParserStep parse_invariant(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "abstraction")) {
        REQUIRE(is(p, "function") || (is(p, "inline") && next_is(p, "function")) ||
            fail(p, "function after abstraction"));
        CALL(declaration);
        separator(p);
    }
    REQUIRE(expect(p, "invariant"));
    CALL(assertion);
    FINISH(separator(p));
    END_RULE;
}

static ParserStep parse_type(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    f->flag = take(p, "packed");
    if (take(p, "array")) {
        CALL(simple_type);
        REQUIRE(expect(p, "of"));
        CALL(type);
        FINISH(true);
    }
    if (is(p, "record")) {
        CALL(record_type);
        FINISH(true);
    }
    if (is(p, "module")) {
        CALL(module_type);
        FINISH(true);
    }
    if (take(p, "machine")) {
        REQUIRE(expect(p, "dependent"));
        if (is(p, "record")) {
            CALL_OPTION(record_type, true);
        } else {
            CALL(module_type);
        }
        FINISH(true);
    }
    if (take(p, "set")) {
        REQUIRE(expect(p, "of"));
        CALL(simple_type);
        FINISH(true);
    }
    f->other = take(p, "counted");
    f->elements = !f->other && take(p, "checkable");
    if (f->other && !is(p, "collection")) {
        CALL(expression);
    }
    if (f->other || f->elements || is(p, "collection")) {
        REQUIRE(expect(p, "collection") && expect(p, "of"));
        CALL(type);
        FINISH(!take(p, "in") || identifier(p));
    }
    if (take(p, "^")) {
        CALL(designator);
        FINISH(p->shape.base || fail(p, "collection variable"));
    }
    REQUIRE(!f->flag || fail(p, "structured type after packed"));
    if (current(p)->kind != TOKEN_IDENTIFIER && current(p)->kind != TOKEN_NUMBER && current(p)->kind != TOKEN_REAL &&
        current(p)->kind != TOKEN_STRING && current(p)->kind != TOKEN_CHARACTER &&
        !is(p, "(") && !is(p, "-")) { FINISH(fail(p, "type definition")); }
    CALL(simple_type);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_formal_section(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (!f->option) { take(p, "pervasive"); condition(p); }
    REQUIRE(identifiers(p) && expect(p, ":"));
    if (f->option) {
        CALL(simple_type);
    } else {
        CALL(type);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_formals(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->event < 0) { FINISH(true); }
    REQUIRE(expect(p, "("));
    REQUIRE(!is(p, ")") || fail(p, "nonempty parameter list (omit parentheses for no parameters)"));
    do {
        CALL_OPTION(formal_section, f->option);
    } while (take(p, ","));
    FINISH(expect(p, ")"));
    END_RULE;
}

static ParserStep parse_binding(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (!take(p, "readonly")) take(p, "var");
    REQUIRE(identifier(p) && expect(p, "to"));
    CALL(designator);
    FINISH(p->shape.variable || fail(p, "variable binding target"));
    END_RULE;
}

static ParserStep parse_block(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "begin"));
    CALL(scope);
    FINISH(expect(p, "end"));
    END_RULE;
}

static ParserStep parse_routine(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(imports(p));
    CALL_OPTION(pre_post, true);
    CALL(pre_post);
    if (take(p, "forward")) { FINISH(true); }
    if (is(p, "code")) {
        CALL(code);
    } else {
        CALL(block);
    }
    FINISH(identifier(p));
    END_RULE;
}

static ParserStep parse_code(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    p->at++;
    CALL(expression);
    while (!is(p, "end") && current(p)->kind != TOKEN_EOF) {
        separator(p);
        CALL(expression);
    }
    FINISH(expect(p, "end"));
    END_RULE;
}

static ParserStep parse_structured_constant(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    REQUIRE(expect(p, "("));
    if (!take(p, ")")) {
        do {
            /* Resolve grouping versus nested constants without AST effects. */
            f->flag = trial_expression(p, true);
            if (!f->flag && is(p, "(")) {
                CALL(structured_constant);
            } else {
                CALL(expression);
            }
        } while (take(p, ","));
        REQUIRE(expect(p, ")"));
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_result(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    p->at++;
    REQUIRE(identifier(p) && expect(p, ":"));
    CALL(type);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_declaration(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    take(p, "pervasive");
    if (take(p, "type")) {
        REQUIRE(identifier(p));
        CALL_OPTION(formals, true);
        REQUIRE(expect(p, "="));
        CALL_OPTION(pre_post, true);
        if (!take(p, "forward")) {
            CALL(type);
        }
        FINISH(true);
    }
    if (take(p, "const")) {
        REQUIRE(identifiers(p));
        f->flag = take(p, ":");
        if (f->flag) {
            CALL(type);
        }
        REQUIRE(expect(p, ":="));
        if (f->flag && is(p, "(") && !trial_expression(p, false)) {
            CALL(structured_constant);
        } else {
            CALL(expression);
        }
        FINISH(true);
    }
    if (take(p, "var")) {
        REQUIRE(identifiers(p));
        if (is(p, "(")) {
            CALL(address);
        }
        REQUIRE(expect(p, ":"));
        CALL(type);
        CALL(initialization);
        FINISH(true);
    }
    if (take(p, "bind")) {
        if (!take(p, "(")) {
            CALL(binding);
            FINISH(true);
        }
        do {
            CALL(binding);
        } while (take(p, ","));
        FINISH(expect(p, ")"));
    }
    if (take(p, "converter")) {
        REQUIRE(identifier(p) && expect(p, "("));
        REQUIRE(take(p, "procedure") || take(p, "function") || identifier(p));
        FINISH(expect(p, ")") && expect(p, "returns") && identifier(p));
    }
    if (take(p, "assert")) {
        CALL(assertion);
        FINISH(true);
    }
    take(p, "inline");
    f->flag = take(p, "function");
    REQUIRE(f->flag || expect(p, "procedure"));
    REQUIRE(identifier(p));
    CALL(formals);
    if (f->flag && is(p, "returns")) {
        CALL(result);
    }
    REQUIRE(expect(p, "="));
    CALL(routine);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_branch(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (!take(p, "else")) {
        REQUIRE(take(p, "if") || take(p, "elseif") || fail(p, "if branch"));
        CALL(expression);
        REQUIRE(expect(p, "then"));
    }
    CALL(scope);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_case_object(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "const")) {
        REQUIRE(identifier(p) && expect(p, ":="));
        CALL(expression);
    } else if (is(p, "var") || is(p, "readonly") ||
        (current(p)->kind == TOKEN_IDENTIFIER && (next_is(p, "bound") || next_is(p, ":=")))) {
        f->flag = is(p, "readonly") || is(p, "var");
        if (!take(p, "readonly")) take(p, "var");
        REQUIRE(identifier(p));
        if (!f->flag && take(p, ":=")) {
            CALL(expression);
        } else {
            REQUIRE(expect(p, "bound") && expect(p, "to"));
            CALL(designator);
            REQUIRE(p->shape.variable || fail(p, "variable discrimination target"));
        }
    } else {
        CALL(expression);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_case_arm(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->option) { REQUIRE(expect(p, "otherwise")); }
    else {
        CALL(labels);
    }
    REQUIRE(expect(p, "=>"));
    CALL(scope);
    if (!f->option) {
        REQUIRE(expect(p, "end"));
        CALL(label_end);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_guard(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (f->event < 0) { FINISH(true); }
    p->at++;
    CALL(expression);
    FINISH(true);
    END_RULE;
}

static ParserStep parse_statement(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (is(p, "begin")) {
        CALL(block);
        FINISH(true);
    }
    if (is(p, "if")) {
        CALL(branch);
        while (is(p, "elseif")) {
            CALL(branch);
        }
        if (is(p, "else")) {
            CALL(branch);
        }
        FINISH(expect(p, "end") && expect(p, "if"));
    }
    if (take(p, "loop")) {
        CALL(scope);
        FINISH(expect(p, "end") && expect(p, "loop"));
    }
    if (take(p, "for")) {
        REQUIRE(identifier(p));
        f->flag = take(p, "decreasing");
        REQUIRE(expect(p, "in"));
        if (f->flag) {
            CALL(simple_type);
        } else {
            CALL(argument);
            REQUIRE((p->argument.element && !p->argument.all) || fail(p, "for generator"));
        }
        separator(p);
        REQUIRE(expect(p, "loop"));
        CALL(scope);
        FINISH(expect(p, "end") && expect(p, "loop"));
    }
    if (take(p, "case")) {
        CALL(case_object);
        REQUIRE(expect(p, "of"));
        while (!is(p, "end") && !is(p, "otherwise") && current(p)->kind != TOKEN_EOF) {
            if (take(p, ";")) continue;
            CALL(case_arm);
            separator(p);
        }
        if (is(p, "otherwise")) {
            CALL_OPTION(case_arm, true);
        }
        FINISH(expect(p, "end") && expect(p, "case"));
    }
    if (is(p, "exit") || is(p, "return")) {
        f->flag = take(p, "return");
        if (!f->flag) p->at++;
        if (f->flag && take(p, "(")) {
            CALL(expression);
            REQUIRE(expect(p, ")"));
        }
        CALL(guard);
        FINISH(true);
    }
    if (take(p, "assert")) {
        CALL(assertion);
        FINISH(true);
    }
    CALL(designator);
    if (take(p, ":=")) {
        REQUIRE(p->shape.variable || fail(p, "assignment variable"));
        CALL(expression);
        FINISH(true);
    }
    FINISH(p->shape.procedure || fail(p, "procedure statement"));
    END_RULE;
}

static ParserStep parse_scope(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    checked(p);
    while (declaration_start(p)) {
        CALL(declaration);
        separator(p);
    }
    while (!stop_scope(p)) {
        if (take(p, ";")) continue;
        f->before = p->at;
        CALL(statement);
        REQUIRE(p->at != f->before || fail(p, "statement"));
        separator(p);
    }
    FINISH(true);
    END_RULE;
}

static ParserStep parse_program(Parser *p, ParserFrame *f)
{
    BEGIN_RULE;
    if (take(p, "include")) {
        REQUIRE(include_item(p) && separator(p));
        while (current(p)->kind == TOKEN_IDENTIFIER || current(p)->kind == TOKEN_STRING)
            REQUIRE(include_item(p) && separator(p));
    }
    while (current(p)->kind != TOKEN_EOF) {
        f->before = p->at; f->errors = p->errors;
        if (!is(p, "type")) f->other = fail(p, "type declaration");
        else {
            f->flag = true;
            AWAIT(declaration);
            f->other = p->result;
        }
        if (f->other && current(p)->kind != TOKEN_EOF) f->other = separator(p);
        if (!f->other) {
            if (p->errors == f->errors) fail(p, "type declaration");
            /* Recover at the next top-level declaration, always advancing. */
            if (p->at == f->before && current(p)->kind != TOKEN_EOF) p->at++;
            while (current(p)->kind != TOKEN_EOF && !is(p, "type")) p->at++;
        }
    }
    if (!f->flag) fail(p, "at least one type declaration");
    FINISH(p->errors == 0);
    END_RULE;
}

#undef BEGIN_RULE
#undef END_RULE
#undef FINISH
#undef REQUIRE
#undef AWAIT_OPTION
#undef AWAIT
#undef CALL_OPTION
#undef CALL

static bool run_parser(Parser *p, ParserRule rule, bool option)
{
#define RULE_STEP(name, event) [RULE_##name] = parse_##name,
    static ParserStep (*const steps[])(Parser *, ParserFrame *) = {PARSER_RULES(RULE_STEP)};
#undef RULE_STEP
    schedule(p, rule, option);
    while (p->count) {
        ParserFrame *frame = &p->frames[p->count - 1];
        ParserStep result = p->fatal ? STEP_FAILURE : steps[frame->rule](p, frame);
        if (result == STEP_WAIT) continue;
        /* Scheduling may grow the frame buffer. Always reacquire after a step. */
        frame = &p->frames[--p->count];
        p->result = result == STEP_SUCCESS;
        if (frame->rule == RULE_argument) p->argument = frame->argument;
        if (frame->event >= 0)
            leave(p, (ParseConstruct)frame->event, frame->start, p->result);
    }
    free(p->frames);
    p->frames = NULL; p->capacity = 0;
    return !p->fatal && p->result;
}

bool parser_expression(const TokenBuffer *tokens, ParseEvents *events, FILE *diagnostics)
{
    if (!tokens->count || tokens->errors) return false;
    Parser p = {.input = tokens, .diagnostics = diagnostics, .events = events};
    if (!run_parser(&p, RULE_expression, false)) return false;
    return current(&p)->kind == TOKEN_EOF || fail(&p, "end of expression");
}

bool parser_program(const TokenBuffer *tokens, ParseEvents *events, FILE *diagnostics)
{
    if (!tokens->count || tokens->errors) return false;
    Parser p = {.input = tokens, .diagnostics = diagnostics, .events = events};
    return run_parser(&p, RULE_program, false);
}
