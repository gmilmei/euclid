#include "cgen_bound_objects.h"
#include "cgen_expressions.h"
#include "cgen_integer.h"
#include "cgen_types.h"
#include "type_access.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_routines.h"
#include "cgen_definitions.h"
#include "cgen_collections.h"
#include "cgen_machine.h"
#include "utf8.h"
#include "scalar_standard.h"
#include "real_math.h"
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct SetIndex { size_t position, inside; } SetIndex;

typedef struct OutputArgument {
    size_t value;
    TypeKind kind;
    bool is_unsigned;
    StringData *string;
    AggregateStorage *array;
} OutputArgument;

static void scalar_word_literal(Generator *g, ConstantValue value)
{
    fprintf(g->out, "(EucScalarWord){UINT64_C(%" PRIu64 "), %s}",
        value.kind == CONSTANT_BOOLEAN ? (uint64_t)value.boolean : value.magnitude, value.negative ? "true" : "false");
}

static size_t scalar_standard_value(Generator *g, AstNode *node, size_t first,
    bool first_unsigned, size_t second, bool second_unsigned, Variable *receiver)
{
    AstNode *callee = scalar_standard_callee(node);
    Symbol *symbol = callee->symbol;
    EucScalarOperation op = scalar_standard_operation(symbol);
    ExpressionType type = scalar_standard_type(g->context, node, false);
    ExpressionType domain = symbol->standard_receiver ? semantic_expression_type(g->context, symbol->standard_receiver) :
        (ExpressionType){.kind = op == EUC_SCALAR_CHR ? TYPE_CHAR : TYPE_INTEGER};
    bool is_unsigned = cgen_scalar_standard_unsigned(g, node);
    ScalarBounds dynamic = {0};
    ConstantValue lo = {0}, hi = {0};
    if (op > EUC_SCALAR_ODD && !scalar_standard_bounds(callee, &lo, &hi, &g->context->diagnostics)) {
        if (!domain.range) { cgen_error(g, node, "cannot locate the scalar standard type bounds"); return 0; }
        if (receiver && receiver->binding_bounds) {
            dynamic.range = domain.range;
            dynamic.lower = cgen_storage_range_bound(g, receiver, node, false);
            dynamic.lower_unsigned = g->last_unsigned;
            dynamic.upper = cgen_storage_range_bound(g, receiver, node, true);
            dynamic.upper_unsigned = g->last_unsigned;
        } else dynamic = cgen_scalar_range_bounds(g, domain, true);
    }
    if (g->failed) return 0;
    size_t id = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = %s(euc_scalar_call((EucScalarOperation)%d, ",
        cgen_native_ctype(g, type, is_unsigned), id,
        type.kind == TYPE_INTEGER && !is_unsigned ? "euc_scalar_signed" : "euc_scalar_raw", (int)op);
    fprintf(g->out, "euc_scalar_word((uint64_t)euc_t_%zu, %s), ", first, first_unsigned ? "true" : "false");
    fprintf(g->out, "euc_scalar_word((uint64_t)euc_t_%zu, %s), ", second, second_unsigned ? "true" : "false");
    if (dynamic.range) {
        fprintf(g->out, "euc_scalar_word((uint64_t)euc_t_%zu, %s), euc_scalar_word((uint64_t)euc_t_%zu, %s)",
            dynamic.lower, dynamic.lower_unsigned ? "true" : "false", dynamic.upper, dynamic.upper_unsigned ? "true" : "false");
    } else { scalar_word_literal(g, lo); fputs(", ", g->out); scalar_word_literal(g, hi); }
    fprintf(g->out, ", %s, ", domain.kind == TYPE_CHAR ? "true" : "false");
    cgen_quoted(g->out, symbol->name); fputs(", ", g->out); cgen_checking_location(g, node, node->span); fputs("));\n", g->out);
    g->last_unsigned = is_unsigned;
    return id;
}

static Variable *scalar_result_profile(Generator *g, Variable *source, size_t value, AstNode *site)
{
    if (!source || source->symbol || !source->binding_bounds) return source;
    Variable *view = malloc(sizeof(*view));
    if (!view) { cgen_error(g, site, "out of memory while forwarding a scalar type profile"); return NULL; }
    *view = *source; view->id = value; view->next = g->variables; g->variables = view;
    for (ValueCleanup *entry = g->value_cleanups; entry; entry = entry->allocated_next)
        if (entry->ephemeral && !entry->consumed && entry->kind == CLEANUP_CONTEXT_HOLD && entry->temporary == source->id)
            entry->temporary = value;
    return view;
}

static size_t converter_value(Generator *g, AstNode *call, size_t value, bool value_unsigned, bool pointers);

void cgen_literal(Generator *g, ConstantValue value)
{
    if (value.kind == CONSTANT_REAL) {
        if (isnan(value.real)) fputs("NAN", g->out);
        else if (isinf(value.real)) fputs(signbit(value.real) ? "(-INFINITY)" : "INFINITY", g->out);
        else fprintf(g->out, "%a", value.real);
        return;
    }
    if (value.kind == CONSTANT_NIL) { fputs("NULL", g->out); return; }
    if (value.kind == CONSTANT_SET) {
        SetLayout *set = cgen_set_layout(g, (ExpressionType){.kind = TYPE_SET, .identity = value.set->type});
        if (!set) return;
        fprintf(g->out, "(%s){{", set->native_name);
        for (size_t i = 0; i < set->domain.words; i++)
            fprintf(g->out, "%sUINT64_C(%" PRIu64 ")", i ? ", " : "", value.set->words[i]);
        if (!set->domain.words) fputc('0', g->out);
        fputs("}}", g->out);
    }
    else if (value.kind == CONSTANT_BOOLEAN) fputs(value.boolean ? "true" : "false", g->out);
    else if (value.kind == CONSTANT_CHAR) fprintf(g->out, "UINT32_C(%" PRIu64 ")", value.magnitude);
    else if (value.negative && value.magnitude == UINT64_C(9223372036854775808))
        fputs("INT64_MIN", g->out);
    else fprintf(g->out, "%s%s(%" PRIu64 ")", value.negative ? "-" : "",
                 cgen_unsigned_constant(value) ? "UINT64_C" : "INT64_C", value.magnitude);
}

static size_t leaf(Generator *g, AstNode *n, ExpressionType t)
{
    AstNode *constant = n->kind == AST_NAME ? cgen_definition_constant(g, n->symbol) : NULL;
    bool nil_name = n->kind == AST_NAME && n->symbol && n->symbol->kind == SYMBOL_CONSTANT &&
        constant_evaluate(n, &g->context->diagnostics).kind == CONSTANT_NIL;
    Variable *v = constant || nil_name ? NULL : cgen_selected_variable(g, n);
    if (constant) n = constant;
    if (g->failed) return 0;
    if (v && g->type_site && v->captured && !v->global && !v->module &&
        v->owner != g->current && constant_evaluate(n, &g->context->diagnostics).kind == CONSTANT_UNKNOWN) {
        Capture *capture = g->current ? g->current->captures : NULL;
        while (capture && capture->symbol != v->symbol) capture = capture->next;
        if (!capture) {
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_ERROR, n->span,
                "C generation cannot access the saved module type environment for '%s' in this routine", n->symbol->name);
            diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, g->type_site->span,
                "module type receiver is required here");
            g->failed = true;
            return 0;
        }
    }
    if (v && !v->global && v->owner != g->current && n->symbol->kind == SYMBOL_CONSTANT &&
        constant_evaluate(n, &g->context->diagnostics).kind != CONSTANT_UNKNOWN)
        v = NULL; /* Manifest constants need no capture, regardless of emission order. */
    size_t id = ++g->serial;
    AstNode *callee = n->kind == AST_APPLY ? n->as.apply.callee : n;
    if (callee->symbol && standard_io_query(callee->symbol->standard)) {
        if (callee->kind != AST_SELECT) {
            cgen_error(g, n, "standard I/O operations must be called through IO");
            return 0;
        }
        fprintf(g->out, "const bool euc_t_%zu = euc_input_%s(", id,
                callee->symbol->standard == STANDARD_EOF ? "eof" : "eoln");
        cgen_location(g, n->span);
        fputs(");\n", g->out);
        g->last_unsigned = false;
        return id;
    }
    if (v && (n->kind == AST_NAME || n->kind == AST_SELECT)) {
        return cgen_read_storage(g, v, n, t, id);
    }
    if (!v && n->symbol && semantic_symbol_is_variable(n->symbol) &&
        n->symbol->scope->kind == SCOPE_MODULE && n->symbol->scope->owner != g->entry_module) {
        cgen_error_report(g, n, cgen_module_instance_report_section(g, n, REPORT_FIELD_DESIGNATORS),
            "module state requires a module instance");
        return 0;
    }
    bool folded = n->constant_state == 2 && n->constant.kind != CONSTANT_UNKNOWN &&
        n->constant.kind != CONSTANT_ERROR;
    if (!folded && n->kind != AST_LITERAL && !((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol &&
        (n->symbol->kind == SYMBOL_ENUM_VALUE || n->symbol->kind == SYMBOL_CONSTANT ||
         n->symbol->standard == STANDARD_STRING_LENGTH))) {
        cgen_error(g, n, "C generation does not yet support this value or call");
        return 0;
    }
    ConstantValue value = constant_evaluate(n, &g->context->diagnostics);
    if (value.kind != CONSTANT_INTEGER && value.kind != CONSTANT_BOOLEAN &&
        value.kind != CONSTANT_REAL && value.kind != CONSTANT_CHAR && value.kind != CONSTANT_ENUM && value.kind != CONSTANT_SET && value.kind != CONSTANT_NIL) {
        cgen_error(g, n, "C generation requires a known scalar constant here");
        return 0;
    }
    g->last_unsigned = cgen_unsigned_constant(value);
    fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, t, g->last_unsigned), id);
    cgen_literal(g, value);
    fputs(";\n", g->out);
    return id;
}

static SetIndex set_index(Generator *g, SetLayout *set, size_t value, bool is_unsigned,
                           AstNode *site, bool require)
{
    SetIndex index = {++g->serial, ++g->serial};
    fprintf(g->out, "const bool euc_t_%zu = %s", index.inside, set->domain.bits ? "" : "false && ");
    fprintf(g->out, "euc_compare_%s(euc_t_%zu, ", cgen_comparison(is_unsigned, cgen_unsigned_constant(set->domain.first)), value);
    cgen_literal(g, set->domain.first);
    fprintf(g->out, ") >= 0 && euc_compare_%s(euc_t_%zu, ", cgen_comparison(is_unsigned, cgen_unsigned_constant(set->domain.last)), value);
    cgen_literal(g, set->domain.last); fputs(") <= 0;\n", g->out);
    if (require && cgen_checks_enabled(g, site)) {
        fprintf(g->out, "if (EUC_CHECKS) if (!euc_t_%zu) euc_check_fail(", index.inside);
        cgen_location(g, site->span); fputs(", \"set element is outside the base type range\");\n", g->out);
    }
    fprintf(g->out, "const size_t euc_t_%zu = (size_t)((uint64_t)euc_t_%zu", index.position, value);
    if (set->domain.first.kind == CONSTANT_CHAR)
        fprintf(g->out, " - (euc_t_%zu >= UINT32_C(0xe000) ? UINT64_C(0x800) : UINT64_C(0))", value);
    fprintf(g->out, " - UINT64_C(%" PRIu64 "));\n", set_ordinal(set->domain.first));
    return index;
}

static bool set_element_runtime_domain(Generator *g, AstNode *item)
{
    if (item->kind == AST_ALL) return false;
    ExpressionType type = semantic_expression_type(g->context, item);
    if (type.denotes_type && type.range && !semantic_type_identity(item, item->scope))
        return cgen_scalar_domain_runtime_arguments(g, type.range->as.range.lower) ||
            cgen_scalar_domain_runtime_arguments(g, type.range->as.range.upper);
    return cgen_scalar_domain_runtime_arguments(g, item);
}

static size_t set_constructor_value(Generator *g, AstNode *node, bool conditional)
{
    ExpressionType type = semantic_expression_type(g->context, node);
    ConstantValue folded = conditional ? node->constant : constant_evaluate(node, &g->context->diagnostics);
    bool domains = false;
    for (AstNode *item = node->as.apply.arguments; item; item = item->next)
        domains |= set_element_runtime_domain(g, item);
    if (folded.kind == CONSTANT_SET && !domains) return leaf(g, node, type);
    SetLayout *set = cgen_set_layout(g, type);
    if (!set) return 0;
    size_t id = ++g->serial;
    fprintf(g->out, "%s euc_t_%zu = {0};\n", set->native_name, id);
    for (AstNode *item = node->as.apply.arguments; item && !g->failed; item = item->next) {
        if (item->kind == AST_ALL) {
            fprintf(g->out, "euc_set_fill(euc_t_%zu.words, (size_t)%zu);\n", id, set->domain.bits);
            continue;
        }
        ExpressionType element = semantic_expression_type(g->context, item);
        if (element.denotes_type) {
            ScalarBounds bounds = cgen_scalar_domain_bounds(g, item);
            size_t lower = bounds.lower, upper = bounds.upper;
            bool low_unsigned = bounds.lower_unsigned, high_unsigned = bounds.upper_unsigned;
            if (g->failed) break;
            if (bounds.range) {
                if (semantic_type_identity(item, item->scope))
                    cgen_check_scalar_type_arguments(g, type.identity->as.type_form.element, item, NULL, NULL, item);
                else {
                    cgen_check_scalar_type_arguments(g, type.identity->as.type_form.element,
                        element.range->as.range.lower, NULL, bounds.lower_profile, item);
                    cgen_check_scalar_type_arguments(g, type.identity->as.type_form.element,
                        element.range->as.range.upper, NULL, bounds.upper_profile, item);
                }
            }
            fprintf(g->out, "if (euc_compare_%s(euc_t_%zu, euc_t_%zu) <= 0) {\n",
                cgen_comparison(low_unsigned, high_unsigned), lower, upper);
            SetIndex a = set_index(g, set, lower, low_unsigned, item, true);
            SetIndex b = set_index(g, set, upper, high_unsigned, item, true);
            fprintf(g->out, "if (euc_t_%zu && euc_t_%zu) (void)euc_set_include_range(euc_t_%zu.words, (size_t)%zu, euc_t_%zu, euc_t_%zu);\n}\n",
                a.inside, b.inside, id, set->domain.bits, a.position, b.position);
        } else {
            ScalarResult element_value = cgen_expression_value(g, item);
            size_t value = element_value.value;
            cgen_check_scalar_type_arguments(g, type.identity->as.type_form.element, item, NULL, element_value.source, item);
            cgen_release_scalar_profile(g, element_value.source, item->span);
            SetIndex index = set_index(g, set, value, g->last_unsigned, item, true);
            fprintf(g->out, "if (euc_t_%zu) (void)euc_set_include(euc_t_%zu.words, (size_t)%zu, euc_t_%zu);\n",
                index.inside, id, set->domain.bits, index.position);
        }
    }
    g->last_unsigned = false;
    return id;
}

static size_t set_binary_value(Generator *g, AstNode *node, size_t left, bool left_unsigned, size_t right)
{
    ExpressionType a = semantic_expression_type(g->context, node->as.binary.left);
    ExpressionType b = semantic_expression_type(g->context, node->as.binary.right);
    SetLayout *set = cgen_set_layout(g, b.kind == TYPE_SET ? b : a);
    if (!set) return 0;
    size_t id = ++g->serial;
    AstOperator op = node->as.binary.op;
    if (op == AST_IN || op == AST_NOT_IN) {
        SetIndex index = set_index(g, set, left, left_unsigned, node->as.binary.left, false);
        fprintf(g->out, "const bool euc_t_%zu = %s(euc_t_%zu && euc_set_contains(euc_t_%zu.words, (size_t)%zu, euc_t_%zu));\n",
            id, op == AST_NOT_IN ? "!" : "", index.inside, right, set->domain.bits, index.position);
    } else if (op == AST_EQUAL || op == AST_NOT_EQUAL || op == AST_LESS_EQUAL || op == AST_GREATER_EQUAL) {
        bool equality = op == AST_EQUAL || op == AST_NOT_EQUAL;
        fprintf(g->out, "const bool euc_t_%zu = %seuc_set_%s(euc_t_%zu.words, euc_t_%zu.words, (size_t)%zu);\n",
            id, op == AST_NOT_EQUAL ? "!" : "", equality ? "equal" : "subset",
            op == AST_GREATER_EQUAL ? right : left, op == AST_GREATER_EQUAL ? left : right, set->domain.bits);
    } else {
        const char *operation = op == AST_ADD ? "EUC_SET_UNION" : op == AST_SUBTRACT ? "EUC_SET_DIFFERENCE" :
            op == AST_MULTIPLY ? "EUC_SET_INTERSECTION" : "EUC_SET_XOR";
        fprintf(g->out, "%s euc_t_%zu = {0};\neuc_set_combine(euc_t_%zu.words, euc_t_%zu.words, euc_t_%zu.words, (size_t)%zu, %s);\n",
            set->native_name, id, id, left, right, set->domain.bits, operation);
    }
    g->last_unsigned = false;
    return id;
}

static size_t scalar_profile_bound(Generator *g, AstNode *node, bool *handled)
{
    if (node->kind != AST_SELECT || (strcmp(node->as.select.field, "first") && strcmp(node->as.select.field, "last"))) return 0;
    AstNode *base = node->as.select.base;
    AstNode *receiver = cgen_type_component_receiver(base, "ItsType");
    if (receiver) base = receiver;
    ExpressionType type = semantic_expression_type(g->context, base);
    if (!type.range || type.denotes_type || !cgen_ctype(type)) return 0;
    Variable *source = cgen_scalar_target(g, base);
    if (!source) {
        AstNode *callee = base->kind == AST_APPLY ? base->as.apply.callee : base;
        Routine *routine = callee->symbol ? cgen_routine(g, callee->symbol) : NULL;
        if (!routine || !routine->result || !routine->result->binding_bounds) return 0;
        ScalarResult result = cgen_expression_value(g, base);
        fprintf(g->out, "(void)euc_t_%zu;\n", result.value);
        source = result.source;
    }
    if (!source || !source->binding_bounds || !source->binding_bounds->value_profile) return 0;
    *handled = true;
    size_t value = cgen_storage_range_bound(g, source, node, !strcmp(node->as.select.field, "last"));
    g->last_read = (ScalarResult){.value = value, .source = scalar_result_profile(g, source, value, node)};
    return value;
}

/* These operations consume evaluated operands. Stack scheduling, short-circuit
 * boundaries and final temporary cleanup remain in cgen_expression_mode. */
static const char *binary_relation(AstOperator op)
{
    static const char *const relations[] = {"==", "!=", "<", "<=", ">", ">="};
    return relations[op - AST_EQUAL];
}

static size_t real_math_value(Generator *g, ExprFrame *f,
    const RealMathOperation *operation, size_t right)
{
    AstNode *n = f->node;
    size_t last = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = ",
        cgen_native_ctype(g, f->type, operation->is_unsigned), last);
    if (!*operation->native) fprintf(g->out, "(double)euc_t_%zu", f->left);
    else {
        fprintf(g->out, "%s(euc_t_%zu", operation->native, f->left);
        if (operation->arguments == 2) fprintf(g->out, ", euc_t_%zu", right);
        if (operation->location) { fputs(", ", g->out); cgen_location(g, n->span); }
        fputc(')', g->out);
    }
    fputs(";\n", g->out);
    return last;
}

static Variable *scalar_operation_receiver(Generator *g, ExprFrame *f,
    size_t last, ScalarResult last_read)
{
    AstNode *n = f->node;
    Symbol *standard = scalar_standard_callee(n)->symbol;
    bool domain_input = scalar_standard_uses_domain(standard->standard);
    AstNode *receiver = standard->standard_receiver;
    bool type_receiver = receiver && semantic_expression_type(g->context, receiver).denotes_type;
    Variable *receiver_value = f->scalar_receiver ? f->scalar_receiver :
        receiver && !type_receiver ? cgen_scalar_target(g, receiver) : NULL;
    AstNode *stored_receiver = type_receiver ? cgen_type_component_receiver(receiver, "ItsType") : NULL;
    if (stored_receiver) receiver_value = cgen_scalar_target(g, stored_receiver);
    if (domain_input) {
        AstNode *argument = f->stage == EXPR_SCALAR_FIRST ? f->actual : f->actual->next;
        cgen_check_scalar_type_arguments(g, receiver,
            argument, receiver_value,
            last_read.value == last ? last_read.source : NULL, argument);
    }
    return receiver_value;
}

static size_t converter_expression_value(Generator *g, ExprFrame *f,
    size_t last, bool last_unsigned, ScalarResult last_read)
{
    AstNode *n = f->node;
    DefinitionContext saved = g->definition;
    ModuleInstance *receiver = cgen_call_environment(g, NULL, n->as.apply.callee);
    if (receiver) g->definition = (DefinitionContext){receiver, receiver};
    cgen_check_actual_type_arguments(g, n->as.apply.callee->symbol->declaration->as.converter.source_type,
        n->as.apply.arguments, last, last_read.value == last ? last_read.source : NULL);
    g->definition = saved;
    return converter_value(g, n, last, last_unsigned, f->converter_pointers);
}

static void prepare_scalar_argument(Generator *g, ExprFrame *f,
    size_t last, bool last_unsigned, ScalarResult last_read)
{
    Variable *formal = f->parameter->variable;
    Variable *source = last_read.value == last ? last_read.source : NULL;
    size_t value = cgen_tracked_pointer(g, formal->type) ?
        cgen_secure_pointer_projection(g, last, f->argument_pointers, f->actual) : last;
    bool argument_unsigned = cgen_integer_parameter(f->parameter) ? last_unsigned : formal->is_unsigned;
    if (cgen_wide(formal->type)) value = cgen_convert(g, value, last_unsigned, argument_unsigned, f->actual);
    cgen_check_pointer_value_types(g, formal->type, f->parameter->name,
        semantic_expression_type(g->context, f->actual), f->actual, f, 0,
        last_read.value == last ? last_read.pointer_identity : 0);
    size_t pointer_identity = cgen_pointer_argument_identity(g, f->parameter, f->actual, source,
        last_read.value == last ? last_read.pointer_identity : 0);
    CallBinding *bindings = g->call_bindings;
    cgen_bind_call_actuals(g, f);
    TypeValue *types = cgen_scalar_implicit_actuals(g, f->parameter, source, f->actual);
    cgen_bind_type_values(g, types);
    ModuleInstance *environment = g->definition.environment, *owner = g->definition.owner;
    AstNode *callee = f->node->kind == AST_APPLY ? f->node->as.apply.callee : f->node;
    g->definition = (DefinitionContext){cgen_call_environment(g, f->callee, callee), cgen_call_environment(g, f->callee, callee)};
    Routine *range_callee = g->range_callee;
    g->range_callee = f->callee;
    cgen_check_scalar_type_arguments(g, f->parameter->type_syntax,
        f->actual, NULL, source, f->actual);
    cgen_check_range(g, formal->type, value, argument_unsigned, f->actual);
    g->range_callee = range_callee;
    g->definition = (DefinitionContext){environment, owner};
    cgen_restore_call_bindings(g, bindings);
    if (cgen_tracked_pointer(g, formal->type)) {
        ValueCleanup *owned = cgen_owned_temporary(g, value);
        if (!owned) {
            size_t copy = ++g->serial;
            fprintf(g->out, "EucPointer euc_t_%zu = euc_t_%zu; euc_collection_retain_checked(euc_t_%zu, ", copy, value, copy);
            cgen_reference_checking(g, f->actual); fputs(", ", g->out);
            cgen_location(g, f->actual->span); fputs(");\n", g->out);
            cgen_pointer_cleanup(g, NULL, copy, true); value = copy;
        }
    }
    f->arguments[f->argument_index++] = (Argument){.value = value, .types = types,
        .pointer_identity = pointer_identity, .site = f->actual, .is_unsigned = argument_unsigned};
}

static size_t unary_value(Generator *g, AstNode *n, size_t operand, bool is_unsigned)
{
    size_t last = ++g->serial;
    if (n->as.unary.op == AST_NOT)
        fprintf(g->out, "const bool euc_t_%zu = !euc_t_%zu;\n", last, operand);
    else if (semantic_expression_type(g->context, n).kind == TYPE_REAL)
        fprintf(g->out, "const double euc_t_%zu = -euc_t_%zu;\n", last, operand);
    else {
        fprintf(g->out, "const int64_t euc_t_%zu = euc_negate_%s(euc_t_%zu, ",
                last, is_unsigned ? "unsigned" : "signed", operand);
        cgen_checking_location(g, n, n->operator_span);
        fputs(");\n", g->out);
    }
    return last;
}

static size_t real_binary_value(Generator *g, AstNode *n, size_t left, size_t right)
{
    AstOperator op = n->as.binary.op;
    const char *operation = op >= AST_EQUAL && op <= AST_GREATER_EQUAL ?
        binary_relation(op) : op == AST_ADD ? "+" :
        op == AST_SUBTRACT ? "-" : op == AST_MULTIPLY ? "*" :
        op == AST_REAL_DIVIDE ? "/" : NULL;
    if (!operation) { cgen_error(g, n, "invalid Real operator"); return 0; }
    size_t last = ++g->serial;
    fprintf(g->out, "const %s euc_t_%zu = euc_t_%zu %s euc_t_%zu;\n",
        op >= AST_EQUAL && op <= AST_GREATER_EQUAL ? "bool" : "double",
        last, left, operation, right);
    return last;
}

static size_t scalar_binary_value(Generator *g, ExprFrame *f, size_t right,
    bool *is_unsigned)
{
    AstNode *n = f->node;
    AstOperator op = n->as.binary.op;
    size_t last = right;
    bool last_unsigned = *is_unsigned;
    if (op >= AST_EQUAL && op <= AST_GREATER_EQUAL) {
        last = ++g->serial;
        fprintf(g->out, "const bool euc_t_%zu = ", last);
        const char *relation = binary_relation(op);
        if (cgen_wide(n->as.binary.left->expression_type))
            fprintf(g->out, "euc_compare_%s(euc_t_%zu, euc_t_%zu) %s 0",
                    cgen_comparison(f->left_unsigned, last_unsigned), f->left, right, relation);
        else if (f->left == right)
            fputs(op == AST_EQUAL || op == AST_LESS_EQUAL || op == AST_GREATER_EQUAL ? "true" : "false", g->out);
        else fprintf(g->out, "euc_t_%zu %s euc_t_%zu", f->left, relation, right);
        last_unsigned = false;
    } else {
        static const char *const operations[] = {
            [AST_ADD] = "add", [AST_SUBTRACT] = "subtract",
            [AST_MULTIPLY] = "multiply", [AST_DIVIDE] = "divide",
            [AST_MODULO] = "modulo"
        };
        const char *operation = op >= AST_ADD && op <= AST_MODULO ? operations[op] : NULL;
        if (!operation) { cgen_error(g, n, "C generation does not yet support this operator"); return 0; }
        bool result_unsigned = cgen_integer_result_unsigned(g, n, f->left_unsigned, last_unsigned);
        bool mixed = f->left_unsigned != last_unsigned &&
            ((result_unsigned && (op == AST_ADD || op == AST_SUBTRACT)) ||
             op == AST_MODULO || (!result_unsigned && op >= AST_MULTIPLY));
        const char *domain = mixed ? cgen_comparison(f->left_unsigned, last_unsigned) :
            result_unsigned ? "unsigned" : "signed";
        size_t left = mixed ? f->left : cgen_convert(g, f->left, f->left_unsigned, result_unsigned, n);
        if (!mixed) right = cgen_convert(g, right, last_unsigned, result_unsigned, n);
        last = ++g->serial;
        fprintf(g->out, "const %s euc_t_%zu = euc_%s_%s(euc_t_%zu, euc_t_%zu, ",
                result_unsigned ? "uint64_t" : "int64_t", last,
                operation, domain, left, right);
        cgen_checking_location(g, n, n->operator_span);
        fputc(')', g->out);
        last_unsigned = result_unsigned;
    }
    fputs(";\n", g->out);
    *is_unsigned = last_unsigned;
    return last;
}

static size_t domain_membership_value(Generator *g, ExprFrame *f)
{
    AstNode *n = f->node;
    AstOperator op = n->as.binary.op;
    AstNode *domain = n->as.binary.right;
    ScalarBounds bounds = cgen_scalar_domain_bounds(g, domain);
    if (bounds.range && !semantic_type_identity(domain, n->scope)) {
        cgen_check_scalar_type_arguments(g, n->as.binary.left,
            bounds.range->as.range.lower, f->left_source, bounds.lower_profile, n);
        cgen_check_scalar_type_arguments(g, n->as.binary.left,
            bounds.range->as.range.upper, f->left_source, bounds.upper_profile, n);
    } else cgen_check_scalar_type_arguments(g, domain, n->as.binary.left, NULL, f->left_source, n);
    if (g->failed) return 0;
    size_t last = ++g->serial;
    fprintf(g->out, "const bool euc_t_%zu = %s(euc_compare_%s(euc_t_%zu, euc_t_%zu) >= 0 && "
        "euc_compare_%s(euc_t_%zu, euc_t_%zu) <= 0);\n", last, op == AST_NOT_IN ? "!" : "",
        cgen_comparison(f->left_unsigned, bounds.lower_unsigned), f->left, bounds.lower,
        cgen_comparison(f->left_unsigned, bounds.upper_unsigned), f->left, bounds.upper);
    return last;
}

/* Call completion data borrows compiler-owned objects and stores no helper locals. */
typedef struct CallResult {
    size_t value, routine_id;
    Variable *scalar;
    ModuleInstance *environment;
    bool is_unsigned, pointer_profile;
} CallResult;

static bool prepare_call_result(Generator *g, ExprFrame *f, CallResult *result)
{
    AstNode *n = f->node;
    size_t last = f->callee->module_result ? cgen_module_result_buffer(g, f->callee, n) :
        f->callee->array_result ? cgen_result_buffer(g, f->callee->array_result, n, f) :
        f->callee->result ? ++g->serial : 0;
    if (g->failed) { result->value = last; return false; }
    CallBinding *result_bindings = g->call_bindings;
    cgen_bind_call_actuals(g, f);
    Variable *scalar_result = cgen_scalar_result_buffer(g, f->callee, n, last);
    bool result_unsigned = scalar_result ? scalar_result->is_unsigned : f->callee->result_unsigned;
    cgen_restore_call_bindings(g, result_bindings);
    bool pointer_profile = cgen_pointer_result_context(g, f->callee);
    if (pointer_profile) fprintf(g->out, "const EucCollection *euc_pointer_collection_%zu = NULL;\nEucSharedBinding *euc_binding_%zu = NULL;\n", last, last);
    ModuleInstance *environment = cgen_call_environment(g, f->callee, n->kind == AST_APPLY ? n->as.apply.callee : n);
    for (Capture *c = f->callee->captures; c && !g->failed; c = c->next)
        if (!environment || !cgen_environment_capture(cgen_module_place(g, environment).module, c->symbol))
            cgen_prepare_initializer_capture(g, cgen_aggregate_storage(g, c->symbol),
                c->place.kind == VALUE_AGGREGATE ? c->place.storage.aggregate : NULL, n);
    if (g->failed) { result->value = last; return false; }
    if (last && !f->callee->array_result && !f->callee->module_result)
        fprintf(g->out, "%s%s euc_t_%zu = ",
            cgen_tracked_pointer(g, f->callee->result_type) ? "" : "const ",
            cgen_native_ctype(g, f->callee->result_type, result_unsigned), last);
    size_t called_id = cgen_routine_call_variant(g, f->callee, f->arguments, n, environment,
        f->callee->array_result ? cgen_aggregate_by_id(g, last) : NULL);
    if (g->failed) { result->value = last; return false; }
    cgen_scalar_result_views(g, f->callee, scalar_result, called_id);
    if (f->callee->module_result) {
        RoutineVariant *saved = g->current_variant;
        g->current_variant = NULL;
        for (RoutineVariant *v = g->variants; v; v = v->next)
            if (v->id == called_id) { g->current_variant = v; break; }
        ModuleInstance *module_result = cgen_module_by_id(g, last);
        module_result->context = cgen_prepare_reference_context(g, module_result, n->span);
        g->current_variant = saved;
    }
    *result = (CallResult){.value = last, .routine_id = called_id,
        .scalar = scalar_result, .is_unsigned = result_unsigned,
        .pointer_profile = pointer_profile, .environment = environment};
    return true;
}

static void emit_routine_call(Generator *g, ExprFrame *f, const CallResult *result)
{
    AstNode *n = f->node;
    size_t last = result->value, called_id = result->routine_id;
    Variable *scalar_result = result->scalar;
    bool pointer_profile = result->pointer_profile;
    ModuleInstance *environment = result->environment;
    Variable pointer_result = {.id = last, .binding_bounds = scalar_result ? scalar_result->binding_bounds : NULL};
    fprintf(g->out, "euc_r_%zu(", called_id);
    bool comma = f->callee->array_result != NULL || f->callee->module_result != NULL || scalar_result != NULL || pointer_profile;
    if (comma)
        cgen_emit_result_interface(g, f->callee, cgen_aggregate_by_id(g, last), cgen_module_by_id(g, last),
            pointer_profile ? &pointer_result : scalar_result, INTERFACE_ARGUMENT);
    if (f->callee->module) {
        if (comma) fputs(", ", g->out);
        cgen_module_call_receiver(g, f->callee, n->kind == AST_APPLY ? n->as.apply.callee : n, environment);
        comma = true;
    }
    Parameter *parameter = f->callee->parameters;
    for (size_t i = 0; i < f->argument_index; i++, parameter = parameter->next) {
        if (comma) fputs(", ", g->out);
        comma = true;
        cgen_emit_parameter_interface(g, parameter, &f->arguments[i], INTERFACE_ARGUMENT);
    }
    for (Capture *c = f->callee->captures; c; c = c->next) {
        AggregateStorage *a = cgen_aggregate_storage(g, c->symbol);
        Variable *v = cgen_variable(g, c->symbol);
        if (!a && !v) { cgen_error(g, n, "C generation cannot locate captured storage"); break; }
        if (comma) fputs(", ", g->out);
        ModuleInstance *source = environment && cgen_module_environment_supplies(g, cgen_module_place(g, environment).module, c->symbol) ? environment : NULL;
        if (!source && f->callee->module) source = cgen_module_capture_source(g, f->callee->module, c->symbol);
        cgen_emit_capture_interface(g, c, source ? c->place : a ? cgen_aggregate_place(g, a) : cgen_native_place(g, v),
            INTERFACE_ARGUMENT, source);
        comma = true;
    }
    for (ModuleCapture *c = f->callee->module_captures; c; c = c->next) {
        if (comma) fputs(", ", g->out);
        cgen_emit_module_capture_interface(g, c->instance, INTERFACE_ARGUMENT, environment);
        comma = true;
    }
    if (standard_file_operation(f->callee->symbol->standard) ||
        (f->callee->invariant_module && !cgen_routine_copied_import(g, f->callee, n))) {
        if (comma) fputs(", ", g->out);
        cgen_location(g, n->span);
    }
    fputs(");\n", g->out);
}

static void complete_aggregate_call_result(Generator *g, ExprFrame *f, size_t last)
{
    AstNode *n = f->node;
    if (f->callee->result_passing == RESULT_DESCRIBED_AGGREGATE) {
        AggregateStorage *result = cgen_aggregate_by_id(g, last);
        fprintf(g->out, "euc_type_%zu = euc_result_%zu.type", last, last);
        if (result->layout.index.kind != TYPE_UNKNOWN)
            for (ArrayLayout *a = &result->layout; a; a = a->child) fputs("->element", g->out);
        const char *element = cgen_storage_element_ctype(g, result);
        const char *qualifier = cgen_array_module_namespace(g, cgen_array_element_type(g, &result->layout)) ? "" : "const ";
        fprintf(g->out, ";\n%s%s *euc_arg_%zu = euc_result_%zu.data;\n"
            "%s%s *euc_a_%zu = euc_arg_%zu;\n"
            "(void)euc_a_%zu; (void)euc_arg_%zu; (void)euc_type_%zu;\n",
            qualifier, element, last, last, qualifier, element, last, last, last, last, last);
        if (result->runtime_value) fprintf(g->out, "EucRecordValue euc_field_%zu = euc_result_%zu; (void)euc_field_%zu;\n",
            result->runtime_value, last, result->runtime_value);
        if (result->layout.index.kind != TYPE_UNKNOWN) {
            size_t type = ++g->serial;
            fprintf(g->out, "const EucRecordType *euc_component_%zu = euc_result_%zu.type;\n", type, last);
            cgen_record_constant_dimensions(g, &result->layout, type, false);
        }
    }
    if (f->callee->array_result)
        cgen_complete_result_type(g, f->callee, last, n);
    if (f->callee->array_result && (cgen_aggregate_needs_cleanup(g, f->callee->array_result) ||
        cgen_module_array_tracks_pointers(g, f->callee->array_result))) {
        AggregateStorage *result = cgen_aggregate_by_id(g, last);
        if (cgen_aggregate_has_contexts(g, f->callee->array_result)) {
            result->context_hold = last;
            fprintf(g->out, "EucSharedBindingHold *euc_context_%zu = ", last);
            if (f->callee->result_passing == RESULT_DESCRIBED_AGGREGATE)
                fprintf(g->out, "euc_result_%zu.type->result_context;\n", last);
            else fprintf(g->out, "euc_type_%zu->result_context;\n", last);
        } else if (cgen_aggregate_has_contexts(g, result))
            result->context_hold = cgen_retain_aggregate_context(g, result, n);
        (void)cgen_register_aggregate_value(g, result, n, false, true);
    }
    if (f->callee->array_result) {
        AggregateStorage *result = cgen_aggregate_by_id(g, last);
        for (TypeValue *value = result->types; value; value = value->next)
            cgen_release_type_binding(g, value);
    }
}

static void complete_call_result(Generator *g, ExprFrame *f, const CallResult *result)
{
    AstNode *n = f->node;
    size_t last = result->value;
    Variable *scalar_result = result->scalar;
    bool pointer_profile = result->pointer_profile;
    ModuleInstance *environment = result->environment;
    if (scalar_result)
        for (TypeValue *t = scalar_result->binding_bounds->types; t; t = t->next)
            if (t->profile_binding) fprintf(g->out, "euc_binding_%zu = euc_context_%zu->binding; (void)euc_binding_%zu;\n",
                t->implicit->id, t->implicit->id, t->implicit->id);
    if (cgen_tracked_pointer(g, f->callee->result_type)) cgen_pointer_cleanup(g, NULL, last, true);
    if (pointer_profile) {
        ValueCleanup *cleanup = cgen_register_value_cleanup(g, CLEANUP_POINTER_CONTEXT, last, true);
        if (cleanup) cleanup->shared_binding = last;
    }
    Parameter *parameter = f->callee->parameters;
    for (size_t i = 0; i < f->argument_index; i++, parameter = parameter->next)
        if (parameter->variable && !parameter->variable->reference && cgen_tracked_pointer(g, parameter->variable->type)) {
            size_t id = f->arguments[i].value;
            fprintf(g->out, "euc_t_%zu = NULL;\n", id);
            ValueCleanup *owned = cgen_owned_temporary(g, id);
            if (owned) owned->consumed = true;
        }
    if (f->callee->module_result) fprintf(g->out, "euc_result_live_%zu = true;\n", last);
    if (f->callee->module_result && cgen_contains_tracked_pointers(g, cgen_module_place(g, f->callee->module_result).module->type)) {
        fprintf(g->out, "euc_result_owned_%zu = true;\n", last);
        ValueCleanup *owned = cgen_register_value_cleanup(g, CLEANUP_MODULE, last, true);
        if (owned) owned->module = cgen_module_by_id(g, last);
    }
    cgen_module_call_owner_check(g, f->callee, environment, n);
    complete_aggregate_call_result(g, f, last);
}

static void release_call_arguments(Generator *g, ExprFrame *f)
{
    AstNode *n = f->node;
    for (size_t i = f->argument_index; i > 0; i--) {
        Argument *argument = &f->arguments[i - 1];
        cgen_release_context(g, argument->context_hold, 0, n->span);
        if (argument->memory_scope)
            fprintf(g->out, "euc_memory_restore(&euc_memory_%zu, euc_checkpoint_%zu);\n",
                    argument->memory_scope, argument->value);
    }
}

static void publish_call_result(Generator *g, const CallResult *result)
{
    size_t last = result->value;
    Variable *scalar_result = result->scalar;
    bool pointer_profile = result->pointer_profile;
    if (scalar_result) g->last_read = (ScalarResult){.value = last, .source = scalar_result};
    if (pointer_profile) {
        fprintf(g->out, "const uint64_t euc_pointer_type_%zu = euc_pointer_collection_%zu->identity;\n"
            "(void)euc_pointer_type_%zu;\n", last, last, last);
        g->last_read = (ScalarResult){.value = last, .source = scalar_result,
            .pointer_identity = last, .pointer_collection = last};
    }
}

/* Prepared values bypass operand scheduling. Errors keep the caller's last
 * completed value unless the original read already replaced it. */
typedef enum ExpressionResolution {
    EXPRESSION_UNRESOLVED,
    EXPRESSION_RESOLVED,
    EXPRESSION_REDIRECTED,
    EXPRESSION_ERROR
} ExpressionResolution;

static ExpressionResolution resolve_identity_value(Generator *g, AstNode *node,
    size_t *value, bool *is_unsigned)
{
    Variable *type_parameter = cgen_scalar_type_parameter(g, node);
    if (type_parameter && cgen_ctype(semantic_expression_type(g->context, node))) {
        *value = cgen_read_storage(g, type_parameter, node, type_parameter->type, ++g->serial);
        *is_unsigned = type_parameter->is_unsigned;
        return EXPRESSION_RESOLVED;
    }
    /* Internal declaration identities use their prepared native cell;
     * their synthetic symbol can still name a module declaration. */
    Variable *identity = node->kind == AST_NAME ? cgen_variable(g, node->symbol) : NULL;
    if (identity && !identity->definition_identity && identity->type.kind == TYPE_INTEGER &&
        semantic_expression_type(g->context, node).kind == TYPE_OTHER)
        for (DefinitionKey *key = g->definition_keys; key; key = key->next)
            if (identity->symbol == &key->capture) { identity->definition_identity = true; break; }
    if (identity && identity->definition_identity) {
        identity = cgen_selected_variable(g, node);
        if (!identity || g->failed) return EXPRESSION_ERROR;
        *value = cgen_read_storage(g, identity, node, identity->type, ++g->serial);
        *is_unsigned = identity->is_unsigned;
        cgen_collection_capture_value(g, node, *value);
        return EXPRESSION_RESOLVED;
    }
    return EXPRESSION_UNRESOLVED;
}

static ExpressionResolution resolve_stored_value(Generator *g, AstNode *node,
    size_t *value, bool *is_unsigned)
{
    if (g->initializer_context && cgen_ctype(semantic_expression_type(g->context, node)) &&
        node->constant_state == 2 && node->constant.kind != CONSTANT_UNKNOWN &&
        node->constant.kind != CONSTANT_ERROR &&
        constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
        *value = leaf(g, node, semantic_expression_type(g->context, node));
        cgen_collection_capture_value(g, node, *value);
        *is_unsigned = g->last_unsigned;
        return EXPRESSION_RESOLVED;
    }
    bool scalar_bound = false;
    size_t bound = scalar_profile_bound(g, node, &scalar_bound);
    if (scalar_bound) {
        *value = bound; *is_unsigned = g->last_unsigned;
        cgen_collection_capture_value(g, node, *value);
        return EXPRESSION_RESOLVED;
    }
    if (node->kind == AST_SELECT && cgen_ctype(semantic_expression_type(g->context, node)) &&
        (cgen_runtime_record_constant(g, node) || record_model_actual(node->symbol) ||
         !strcmp(node->as.select.field, "itsTag"))) {
        bool handled = false;
        size_t constant_value = cgen_aggregate_type_constant(g, node, &handled);
        if (handled) {
            *value = constant_value; *is_unsigned = g->last_unsigned;
            cgen_collection_capture_value(g, node, *value);
            return EXPRESSION_RESOLVED;
        }
    }
    if (node->kind == AST_SELECT && node->symbol && record_model_actual(node->symbol) &&
        (semantic_expression_type(g->context, node->as.select.base).kind == TYPE_ARRAY ||
         cgen_collection_access_node(g, node->as.select.base)) &&
        (semantic_expression_type(g->context, node).kind == TYPE_ARRAY ||
         semantic_expression_type(g->context, node).kind == TYPE_RECORD)) {
        AggregateStorage *constant = cgen_aggregate_value(g, node);
        if (!constant) return EXPRESSION_ERROR;
        *value = constant->id;
        *is_unsigned = false;
        return EXPRESSION_RESOLVED;
    }
    if (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_CONSTANT &&
        (semantic_expression_type(g->context, node).kind == TYPE_ARRAY ||
         semantic_expression_type(g->context, node).kind == TYPE_RECORD) &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD) {
        AggregateStorage *constant = cgen_record_constant_value(g, node);
        if (!constant) return EXPRESSION_ERROR;
        *value = constant->id;
        *is_unsigned = false;
        return EXPRESSION_RESOLVED;
    }
    if (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_FIELD &&
        semantic_expression_type(g->context, node).kind == TYPE_ARRAY &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD) {
        AggregateStorage *array = cgen_record_array_field(g, node);
        if (!array) return EXPRESSION_ERROR;
        *value = array->id;
        *is_unsigned = false;
        return EXPRESSION_RESOLVED;
    }
    if (node->kind == AST_SELECT && node->symbol && node->symbol->kind == SYMBOL_FIELD &&
        semantic_expression_type(g->context, node->as.select.base).kind == TYPE_RECORD &&
        semantic_expression_type(g->context, node).kind != TYPE_RECORD) {
        Variable *field = cgen_record_field(g, node);
        if (!field) return EXPRESSION_ERROR;
        *value = cgen_read_storage(g, field, node, field->type, ++g->serial);
        *is_unsigned = field->is_unsigned;
        cgen_collection_capture_value(g, node, *value);
        return EXPRESSION_RESOLVED;
    }
    return EXPRESSION_UNRESOLVED;
}

static bool emit_record_measure(Generator *g, AstNode *node, AstNode *base,
    ExpressionType type, size_t *result)
{
    bool alignment = node->symbol->standard == STANDARD_TYPE_ALIGNMENT;
    cgen_prepare_record_measure(g, type, base);
    size_t descriptor;
    bool pointer = !type.denotes_type;
    RecordEmission emission = cgen_record_emission_begin(g, false);
    if (type.denotes_type) {
        AggregateStorage saved;
        AggregateStorage *source = cgen_stored_record_source(g, base, &saved);
        if (source) {
            AggregateStorage view = cgen_record_typed_view(g, source, base);
            descriptor = cgen_aggregate_payload_type(&view);
            pointer = true;
        } else descriptor = g->failed ? 0 :
            cgen_record_component_type(g, type, false, NULL, base, &emission.types, 0);
    } else {
        AggregateStorage *value = cgen_aggregate_value(g, base);
        if (!value) { cgen_record_emission_end(g, &emission); return false; }
        AggregateStorage view = cgen_record_typed_view(g, value, base);
        descriptor = cgen_aggregate_payload_type(&view);
    }
    if (descriptor && !g->failed) {
        *result = ++g->serial;
        fprintf(g->out, "NativeStorage euc_measure_%zu = euc_record_storage_measure(%s%s_%zu, false, 0, ",
            *result, pointer ? "" : "&", pointer ? "euc_type" : "euc_rt", descriptor);
        cgen_location(g, node->span); fputs(");\n", g->out);
        fprintf(g->out, "const int64_t euc_t_%zu = (int64_t)euc_measure_%zu.%s;\n",
            *result, *result, alignment ? "alignment" : "size");
    }
    cgen_record_emission_end(g, &emission);
    if (!descriptor && !g->failed)
        cgen_error(g, node, "record type measure requires a resolved storage descriptor");
    if (!descriptor || g->failed) return false;
    return true;
}

static bool emit_array_measure(Generator *g, AstNode *node, AstNode *base,
    ExpressionType type, size_t *result)
{
    ArrayLayout layout = {0};
    AggregateStorage storage = {0};
    if (type.denotes_type) {
        if (!cgen_array_layout(g, type, base, &layout)) return false;
        if (layout.dynamic) cgen_runtime_array_bounds(g, &layout, base);
        storage.layout = layout;
        if (cgen_runtime_record_array(g, &storage)) storage = cgen_record_typed_view(g, &storage, base);
    } else {
        AggregateStorage *array = cgen_aggregate_value(g, base);
        if (!array) return false;
        layout = array->layout;
        storage = *array;
    }
    ExpressionType element = cgen_array_element_type(g, &layout);
    ModuleMachineLayout *module_layout = cgen_module_type_value(element) ?
        cgen_machine_module_layout(g, element, base) : NULL;
    size_t module_measure = 0;
    size_t record_measure = 0;
    if (module_layout && !module_layout->known) {
        ModuleInstance *stored = !type.denotes_type ? cgen_module_stored_type_source(g, &storage, base) : NULL;
        element.denotes_type = true;
        module_measure = cgen_machine_module_measure(g, element, base, stored,
            node->symbol->standard == STANDARD_TYPE_ALIGNMENT);
        if (!module_measure || g->failed) return false;
    }
    if (!module_layout && cgen_runtime_record_array(g, &storage)) {
        cgen_prepare_record_measure(g, element, base);
        record_measure = ++g->serial;
        fprintf(g->out, "NativeStorage euc_measure_%zu = euc_record_storage_measure(euc_type_%zu, false, 0, ",
            record_measure, cgen_aggregate_payload_type(&storage));
        cgen_location(g, node->span); fputs(");\n", g->out);
    }
    *result = ++g->serial;
    fprintf(g->out, "const int64_t euc_t_%zu = (int64_t)(", *result);
    if (node->symbol->standard == STANDARD_TYPE_ALIGNMENT) {
        if (module_measure) fprintf(g->out, "euc_t_%zu", module_measure);
        else if (module_layout) fprintf(g->out, "%zu", module_layout->alignment);
        else if (record_measure) fprintf(g->out, "euc_measure_%zu.alignment", record_measure);
        else if (cgen_runtime_record_array(g, &storage))
            fprintf(g->out, "euc_type_%zu->alignment", cgen_aggregate_payload_type(&storage));
        else fprintf(g->out, "_Alignof(%s)", cgen_native_ctype(g, cgen_array_element_type(g, &layout), layout.is_unsigned));
    } else {
        cgen_array_count(g, &layout);
        fputs(" * ", g->out);
        if (module_measure) fprintf(g->out, "euc_t_%zu", module_measure);
        else if (module_layout) fprintf(g->out, "%zu", module_layout->size);
        else if (record_measure) {
            /* Array storage repeats aligned element slots, even
             * when a machine record's extent has no tail padding. */
            fprintf(g->out, "euc_record_align(euc_measure_%zu.size, euc_measure_%zu.alignment, ",
                record_measure, record_measure);
            cgen_location(g, node->span); fputc(')', g->out);
        }
        else cgen_storage_element_size(g, &storage);
    }
    fputs(");\n", g->out);
    return true;
}

static ExpressionResolution resolve_type_measure(Generator *g, AstNode *node,
    size_t *value, bool *is_unsigned)
{
    if (!constant_measure_receiver(node) ||
        constant_evaluate(node, &g->context->diagnostics).kind != CONSTANT_UNKNOWN)
        return EXPRESSION_UNRESOLVED;
    AstNode *base = constant_measure_receiver(node);
    ExpressionType type = cgen_prototype_value_type(g, base);
    if (cgen_module_type_value(type)) {
        *value = cgen_machine_module_measure(g, type, base, NULL,
            node->symbol->standard == STANDARD_TYPE_ALIGNMENT);
        if (!*value || g->failed) return EXPRESSION_ERROR;
    } else if (type.kind != TYPE_ARRAY && type.kind != TYPE_RECORD) {
        bool alignment = node->symbol->standard == STANDARD_TYPE_ALIGNMENT;
        size_t measure = alignment ? scalar_storage_alignment(type) : scalar_storage_size(type);
        if (!measure) {
            cgen_error(g, node, "type measure has no resolved native storage layout");
            return EXPRESSION_ERROR;
        }
        *value = ++g->serial;
        fprintf(g->out, "const int64_t euc_t_%zu = INT64_C(%zu);\n", *value, measure);
    } else if (type.kind == TYPE_RECORD) {
        if (!emit_record_measure(g, node, base, type, value)) return EXPRESSION_ERROR;
    } else if (!emit_array_measure(g, node, base, type, value)) return EXPRESSION_ERROR;
    *is_unsigned = false;
    cgen_collection_capture_value(g, node, *value);
    return EXPRESSION_RESOLVED;
}

static ExpressionResolution resolve_array_bound(Generator *g, AstNode *node,
    size_t *value, bool *is_unsigned)
{
    if (node->kind == AST_SELECT && (!strcmp(node->as.select.field, "first") || !strcmp(node->as.select.field, "last")) &&
        constant_evaluate(node, &g->context->diagnostics).kind == CONSTANT_UNKNOWN) {
        AstNode *receiver = cgen_array_index_receiver(node->as.select.base);
        if (receiver && !semantic_expression_type(g->context, receiver).denotes_type) {
            AggregateStorage *array = cgen_aggregate_value(g, receiver);
            if (!array) return EXPRESSION_ERROR;
            bool upper = !strcmp(node->as.select.field, "last");
            *value = ++g->serial;
            *is_unsigned = cgen_array_bound_unsigned(&array->layout, upper);
            fprintf(g->out, "const %s euc_t_%zu = ", cgen_native_ctype(g, array->layout.index, *is_unsigned), *value);
            cgen_array_bound(g, &array->layout, upper);
            fputs(";\n", g->out);
            cgen_collection_capture_value(g, node, *value);
            return EXPRESSION_RESOLVED;
        }
    }
    return EXPRESSION_UNRESOLVED;
}

/* A String length proxy can redirect evaluation to its saved query. The
 * caller retries capture/module resolution without changing the root. */
static ExpressionResolution resolve_string_length(Generator *g, AstNode **pending,
    size_t *value, bool *is_unsigned)
{
    AstNode *node = *pending;
    /* Projected String bounds retain a lazy length query. A caller
     * may have no saved slot for this proxy; use its copied query,
     * which resolves preceding actual parameters through bindings. */
    if (node->kind == AST_NAME && node->symbol &&
        node->symbol->standard == STANDARD_STRING_LENGTH &&
        !cgen_variable(g, node->symbol) && !cgen_call_binding(g, node->symbol)) {
        AstNode *declaration = node->symbol->declaration;
        if (declaration && declaration->kind == AST_CONST_DECL && declaration->as.declaration.value) {
            *pending = declaration->as.declaration.value;
            return EXPRESSION_REDIRECTED;
        }
    }
    if (cgen_string_length_selection(node)) {
        if (constant_classify(node, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
            constant_evaluate(node, &g->context->diagnostics).kind == CONSTANT_INTEGER) {
            *value = leaf(g, node, semantic_expression_type(g->context, node));
            *is_unsigned = g->last_unsigned;
            cgen_collection_capture_value(g, node, *value);
            return EXPRESSION_RESOLVED;
        }
        AstNode *base = node->as.select.base;
        ExpressionType type = semantic_expression_type(g->context, base);
        if (type.kind == TYPE_ARRAY && !type.denotes_type) {
            AggregateStorage *array = cgen_aggregate_value(g, base);
            if (!array) return EXPRESSION_ERROR;
            *value = ++g->serial;
            fprintf(g->out, "const int64_t euc_t_%zu = (int64_t)", *value);
            if (array->layout.dynamic) fprintf(g->out, "euc_shape_%zu.length", array->layout.runtime_id);
            else fprintf(g->out, "(size_t)%zu", array->layout.length);
            fputs(";\n", g->out);
            *is_unsigned = false;
            cgen_collection_capture_value(g, node, *value);
            return EXPRESSION_RESOLVED;
        }
        bool literal;
        *pending = node->standard_argument ? node->standard_argument :
            semantic_string_length(base, &literal, NULL);
        if (!*pending) { cgen_error(g, base, "C generation cannot locate the String length argument"); return EXPRESSION_ERROR; }
        return EXPRESSION_REDIRECTED;
    }
    return EXPRESSION_UNRESOLVED;
}

static ExpressionResolution resolve_implicit_value(Generator *g, AstNode *node,
    size_t *value, bool *is_unsigned)
{
    Variable *hidden = cgen_implicit_variable(g, node);
    if (hidden) {
        CallBinding *bound = cgen_call_binding(g, hidden->symbol);
        if (bound && bound->value) { *value = bound->value; *is_unsigned = bound->is_unsigned; }
        else { *value = cgen_read_storage(g, hidden, node, hidden->type, ++g->serial); *is_unsigned = hidden->is_unsigned; }
        return EXPRESSION_RESOLVED;
    }
    return EXPRESSION_UNRESOLVED;
}

static bool prepare_expression_frame(Generator *g, AstNode *node,
    ExpressionType t, bool discard, const ExprFrame *parent, ExprFrame *frame)
{
    AstNode *callee = node->kind == AST_APPLY ? node->as.apply.callee : node;
    Routine *called = (callee->kind == AST_NAME || callee->kind == AST_SELECT) && !real_math_member(callee->symbol) ?
        cgen_routine(g, cgen_module_selected_symbol(g, callee)) : NULL;
    bool module_conversion = node->kind == AST_APPLY && callee->symbol &&
        callee->symbol->kind == SYMBOL_CONVERTER && cgen_module_type_value(cgen_prototype_value_type(g, node));
    if (called && !called->result && !called->array_result && !called->module_result && !discard) {
        AstNode *declaration = called->symbol ? called->symbol->declaration : NULL;
        bool no_result = declaration &&
            (declaration->kind == AST_FUNCTION_DECL || declaration->kind == AST_PROCEDURE_DECL) && !declaration->as.declaration.result;
        cgen_error_report(g, node, no_result && semantic_call_report_section(called->symbol) != REPORT_NONE ? REPORT_FUNCTION_DESIGNATORS : REPORT_NONE,
            "routine without a result cannot be used as a value");
        return false;
    }
    if (((!cgen_ctype(t) && t.kind != TYPE_RECORD) || t.denotes_type) && !module_conversion && !(called && (called->module_result || discard)) &&
        !(t.kind == TYPE_ARRAY && !t.denotes_type &&
          ((called && called->array_result) || node->kind == AST_APPLY ||
           node->kind == AST_NAME || node->kind == AST_SELECT || node->kind == AST_DEREFERENCE))) {
        cgen_error(g, node, "C generation requires a supported scalar value");
        return false;
    }
    bool conditional = parent && parent->conditional;
    if (parent && parent->shortcut && parent->stage == EXPR_RIGHT_OPERAND) {
        AstNode *guarded = parent->node;
        ConstantValue guard = guarded->as.binary.left->constant;
        conditional |= guard.kind != CONSTANT_BOOLEAN ||
            (guarded->as.binary.op == AST_OR ? guard.boolean : !guard.boolean);
    }
    *frame = (ExprFrame){.node = node, .type = t, .callee = called, .conditional = conditional};
    return true;
}

/* Temporaries sequence every operand. Conditional blocks preserve lazy RHSs. */
size_t cgen_expression_mode(Generator *g, AstNode *root, bool discard)
{
    /* Open collection definitions retain imports, not values of recipes
     * whose inputs will first be supplied by New. */
    if (cgen_type_input_deferred(g, root)) {
        ExpressionType type = semantic_expression_type(g->context, root);
        if (cgen_ctype(type) && type.kind != TYPE_COLLECTION) {
            size_t value = ++g->serial;
            g->last_unsigned = cgen_storage_unsigned(g, type, root);
            fprintf(g->out, "const %s euc_t_%zu = {0}; (void)euc_t_%zu;\n",
                cgen_native_ctype(g, type, g->last_unsigned), value, value);
            g->expression_result = (ScalarResult){.value = value};
            return value;
        }
    }
    g->expression_depth++;
    ValueCleanup *saved_pointers = g->value_cleanups;
    ExprFrame *stack = NULL;
    size_t count = 0, capacity = 0, last = 0;
    bool last_unsigned = false;
    ScalarResult last_read = {0};
    AstNode *pending = root;
    while ((pending || count) && !g->failed) {
        if (last && g->last_read.value == last) last_read = g->last_read;
        if (pending) {
            /* Replay the completed result before resolving its receiver. */
            size_t captured = cgen_collection_captured_value(g, pending, &last_unsigned);
            if (captured) {
                last = captured; pending = NULL;
                if (!count) break;
                continue;
            }
            if (g->failed) break;
            AstNode *member = pending->kind == AST_APPLY ? pending->as.apply.callee : pending;
            if (!real_math_member(member->symbol) && member->kind == AST_SELECT && semantic_expression_type(g->context, member->as.select.base).denotes_type) {
                AstNode *shape = semantic_component_shape(g->context, member->as.select.base);
                if (shape && shape->kind == AST_MODULE_TYPE) cgen_module_definition(g, shape, member);
            }
            AstNode *resolved = real_math_member(member->symbol) ? pending : cgen_module_expression_node(g, pending);
            if (pending == root) root = resolved;
            pending = resolved;
            if (g->failed) break;
            ExpressionResolution resolution = resolve_identity_value(g, pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_ERROR) break;
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            if (count == capacity) {
                ExprFrame *grown = worklist_reserve(stack, &capacity, count, 1, sizeof(*grown));
                if (!grown) { cgen_error(g, pending, "out of memory while generating an expression"); break; }
                stack = grown;
            }
            resolution = resolve_stored_value(g, pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_ERROR) break;
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            if (pending->symbol && pending->symbol->standard == STANDARD_COLLECTION_INPUT) {
                last = cgen_collection_input(g, pending); last_unsigned = g->last_unsigned;
                pending = NULL;
                if (!count) break;
                continue;
            }
            if (pending->kind == AST_SELECT && pending->symbol && pending->symbol->standard == STANDARD_COLLECTION_REF_COUNT) {
                AstNode *counter = cgen_bound_counter_expression(g, pending);
                if (counter) {
                    last = cgen_expression(g, counter); last_unsigned = true;
                    pending = NULL; if (!count) break; continue;
                }
                AstNode *value = pending->as.select.base;
                AstNode *pointer = value->kind == AST_DEREFERENCE ? value->as.dereference.operand : value->as.apply.arguments;
                AstNode selected = {0};
                AstNode *collection = value->kind == AST_DEREFERENCE ?
                    cgen_pointer_collection_site(g, semantic_expression_type(g->context, pointer), pointer, &selected) : value->as.apply.callee;
                ScalarResult input = cgen_expression_value(g, pointer); last = ++g->serial;
                bool saved_collection = value->kind == AST_DEREFERENCE && input.pointer_collection;
                Variable *storage = saved_collection ? NULL : cgen_collection_storage(g, collection);
                fprintf(g->out, "const uint64_t euc_t_%zu = euc_collection_ref_count_checked(", last);
                if (saved_collection) fprintf(g->out, "euc_pointer_collection_%zu", input.pointer_collection);
                else cgen_collection_address(g, storage);
                fprintf(g->out, ", euc_t_%zu, %s, ", input.value, cgen_checks_enabled(g, pending) ? "true" : "false"); cgen_location(g, pending->span); fputs(");\n", g->out);
                cgen_release_scalar_profile(g, input.source, pointer->span);
                last_unsigned = true; pending = NULL; if (!count) break; continue;
            }
            if (pending->kind == AST_SELECT && pending->symbol &&
                pending->symbol->standard == STANDARD_STORAGE_ADDRESS) {
                /* Locating storage does not read its value or initialization flag. */
                Variable *storage = cgen_scalar_target(g, pending->as.select.base);
                if (!storage || g->failed) {
                    if (!g->failed) cgen_error(g, pending, "cannot locate the StorageUnit variable's storage");
                    break;
                }
                last = ++g->serial;
                fprintf(g->out, "const uint64_t euc_t_%zu = (uint64_t)(uintptr_t)(", last);
                cgen_variable_address(g, storage); fputs(");\n", g->out);
                last_unsigned = true;
                cgen_collection_capture_value(g, pending, last);
                pending = NULL;
                if (!count) break;
                continue;
            }
            resolution = resolve_type_measure(g, pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_ERROR) break;
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            resolution = resolve_array_bound(g, pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_ERROR) break;
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            resolution = resolve_string_length(g, &pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_ERROR) break;
            if (resolution == EXPRESSION_REDIRECTED) continue;
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            resolution = resolve_implicit_value(g, pending, &last, &last_unsigned);
            if (resolution == EXPRESSION_RESOLVED) {
                pending = NULL;
                if (!count) break;
                continue;
            }
            ExpressionType t = semantic_expression_type(g->context, pending);
            if (t.kind == TYPE_ARRAY && constant_evaluate(pending, &g->context->diagnostics).kind == CONSTANT_STRING) {
                AggregateStorage *array = cgen_aggregate_value(g, pending);
                last = array ? array->id : 0;
                last_unsigned = false;
                pending = NULL;
                if (!count) break;
                continue;
            }
            if (!prepare_expression_frame(g, pending, t, discard && pending == root,
                count ? &stack[count - 1] : NULL, &stack[count])) break;
            count++;
            pending = NULL;
        }
        ExprFrame *f = &stack[count - 1];
        AstNode *n = f->node;
        if (f->stage == EXPR_START) {
            if (cgen_collection_access_node(g, n)) {
                if (f->type.kind == TYPE_ARRAY || f->type.kind == TYPE_RECORD) {
                    AggregateStorage *view = cgen_collection_aggregate(g, n); last = view ? view->id : 0;
                } else {
                    Variable *view = cgen_collection_scalar(g, n); last = view ? cgen_read_storage(g, view, n, f->type, ++g->serial) : 0;
                }
                last_unsigned = g->last_unsigned; count--; continue;
            }
            AstNode *standard_callee = n->kind == AST_APPLY ? n->as.apply.callee : n;
            if (real_math_operation(standard_callee->symbol)) {
                f->actual = n->as.apply.arguments;
                f->stage = EXPR_REAL_FIRST; pending = f->actual; continue;
            }
            if (scalar_standard_symbol(standard_callee->symbol)) {
                if (scalar_standard_type(g->context, n, true).kind == TYPE_ERROR) { g->failed = true; break; }
                AstNode *receiver = standard_callee->symbol->standard_receiver;
                if (receiver && !g->metadata_replay) {
                    ExpressionType domain = semantic_expression_type(g->context, receiver);
                    if (domain.denotes_type) cgen_define_scalar_type(g, receiver, domain);
                }
                f->actual = n->as.apply.arguments;
                if (cgen_scalar_receiver_call(g, receiver)) {
                    f->stage = EXPR_SCALAR_RECEIVER; pending = receiver; continue;
                }
                f->stage = EXPR_SCALAR_FIRST; pending = f->actual; continue;
            }
            if (standard_callee->symbol && standard_callee->symbol->standard == STANDARD_COLLECTION_INDEX) {
                last = cgen_collection_index(g, n); last_unsigned = true; count--; continue;
            }
            if (n->kind == AST_BINARY &&
                (semantic_expression_type(g->context, n->as.binary.left).kind == TYPE_SET ||
                 semantic_expression_type(g->context, n->as.binary.right).kind == TYPE_SET)) {
                ConstantValue folded = f->conditional ? n->constant : constant_evaluate(n, &g->context->diagnostics);
                bool membership_domain = (n->as.binary.op == AST_IN || n->as.binary.op == AST_NOT_IN) &&
                    cgen_scalar_domain_runtime_arguments(g, n->as.binary.left);
                if (!membership_domain && (folded.kind == CONSTANT_SET || folded.kind == CONSTANT_BOOLEAN) &&
                    constant_classify(n, &g->context->diagnostics) == CONSTANT_CLASS_MANIFEST) {
                    last = leaf(g, n, f->type); last_unsigned = false; count--; continue;
                }
            }
            if (constant_set_constructor(n)) {
                last = set_constructor_value(g, n, f->conditional); last_unsigned = false;
                cgen_collection_capture_value(g, n, last); count--; continue;
            }
            AstNode *converter = n->kind == AST_APPLY ? n->as.apply.callee : n;
            if (converter->symbol && converter->symbol->kind == SYMBOL_CONVERTER) {
                if (n->kind != AST_APPLY || !n->as.apply.arguments || n->as.apply.arguments->next) {
                    cgen_error_report(g, n, semantic_converter_report_section(g->context, converter->symbol->declaration),
                        "converter call requires exactly one argument"); break;
                }
                if (!cgen_check_converter(g, converter->symbol->declaration, true, &f->converter_pointers)) break;
                ExpressionType input = cgen_converter_source_type(g, converter->symbol->declaration);
                ExpressionType output = cgen_prototype_value_type(g, converter->symbol->declaration->as.converter.target_type);
                if (cgen_module_type_value(output)) {
                    last = cgen_machine_module_decode(g, n, f->converter_pointers);
                    last_unsigned = false;
                    count--;
                    continue;
                }
                if (cgen_module_type_value(input)) {
                    AggregateStorage *encoded = cgen_machine_module_encode(g, n);
                    last = encoded ? converter_value(g, n, encoded->id, false, f->converter_pointers) : 0;
                    last_unsigned = g->last_unsigned;
                    count--;
                    continue;
                }
                if (converter->symbol->declaration->as.converter.source_type->kind == AST_SYMBOL) {
                    size_t address = cgen_converter_routine_address(g, n);
                    last = g->failed ? 0 : converter_value(g, n, address, true, f->converter_pointers);
                    last_unsigned = g->last_unsigned;
                    count--;
                    continue;
                }
                f->stage = EXPR_CONVERTER;
                pending = n->as.apply.arguments;
                continue;
            }
            if (n->kind == AST_BINARY && (n->as.binary.op == AST_EQUAL || n->as.binary.op == AST_NOT_EQUAL)) {
                AstNode *shape = semantic_component_shape(g->context, n->as.binary.left);
                if (shape && shape->kind == AST_MODULE_TYPE) {
                    last = cgen_module_comparison(g, n); last_unsigned = false; count--; continue;
                }
            }
            if (n->kind == AST_BINARY && (n->as.binary.op == AST_EQUAL || n->as.binary.op == AST_NOT_EQUAL) &&
                (semantic_expression_type(g->context, n->as.binary.left).kind == TYPE_ARRAY ||
                 semantic_expression_type(g->context, n->as.binary.left).kind == TYPE_RECORD)) {
                last = cgen_array_comparison(g, n);
                last_unsigned = false;
                count--;
                continue;
            }
            if (!f->callee && (f->type.kind == TYPE_RECORD || f->type.kind == TYPE_ARRAY) &&
                (n->kind == AST_NAME || n->kind == AST_SELECT)) {
                AggregateStorage *aggregate = cgen_aggregate_value(g, n);
                last = aggregate ? aggregate->id : 0;
                last_unsigned = false;
                count--;
                continue;
            }
            CallBinding *binding = (n->kind == AST_NAME || n->kind == AST_SELECT) ? cgen_call_binding(g, n->symbol) : NULL;
            if (binding && binding->value) {
                last = binding->value;
                last_unsigned = binding->is_unsigned;
                if (binding->pointer_identity)
                    g->last_read = (ScalarResult){.value = last, .pointer_identity = binding->pointer_identity,
                        .pointer_collection = binding->pointer_collection};
                count--;
                continue;
            }
            if (!f->callee && (n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol &&
                n->symbol->standard == STANDARD_COMPONENT && !cgen_selected_variable(g, n) &&
                n->symbol->declaration && n->symbol->declaration->kind == AST_CONST_DECL &&
                constant_evaluate(n, &g->context->diagnostics).kind == CONSTANT_UNKNOWN) {
                f->stage = EXPR_SUBSTITUTION;
                pending = n->symbol->declaration->as.declaration.value;
                if (!pending) { cgen_error(g, n, "C generation cannot evaluate this dependent bound"); break; }
                continue;
            }
            if (n->kind == AST_APPLY && cgen_ctype(f->type) && n->constant_state == 2 &&
                n->constant.kind != CONSTANT_UNKNOWN && n->constant.kind != CONSTANT_ERROR) {
                last = leaf(g, n, f->type);
                last_unsigned = g->last_unsigned;
                count--;
                continue;
            }
            if (!f->callee && n->kind == AST_APPLY &&
                semantic_expression_type(g->context, n->as.apply.callee).kind == TYPE_ARRAY &&
                !semantic_expression_type(g->context, n->as.apply.callee).denotes_type) {
                if (!n->as.apply.arguments || n->as.apply.arguments->next) {
                    cgen_error_report(g, n, REPORT_INDEXED_VARIABLES, "array access requires exactly one index"); break;
                }
                AstNode *receiver = n->as.apply.callee;
                if (receiver->kind == AST_SELECT &&
                    semantic_expression_type(g->context, receiver->as.select.base).kind == TYPE_RECORD)
                    f->selected_array = cgen_aggregate_value(g, receiver);
                else {
                    f->selected_array = cgen_aggregate_storage(g, receiver->symbol);
                    if (f->selected_array) f->selected_array = cgen_module_aggregate_value(g, receiver, f->selected_array);
                }
                f->stage = f->selected_array ? EXPR_ARRAY_INDEX : EXPR_ARRAY_RECEIVER;
                pending = f->selected_array ? n->as.apply.arguments : n->as.apply.callee;
                continue;
            } else if (f->callee) {
                if (g->initializer_context && f->callee->array_result && cgen_aggregate_tracks_pointers(g, f->callee->array_result)) {
                    cgen_error(g, n, "C generation does not yet support owned aggregate results in record default initializers"); break;
                }
                if (g->initializer_context && cgen_tracked_pointer(g, f->callee->result_type)) {
                    cgen_error(g, n, "C generation does not yet support owned pointer results in aggregate initializers"); break;
                }
                f->actual = n->kind == AST_APPLY ? n->as.apply.arguments : NULL;
                f->parameter = f->callee->parameters;
                size_t given = 0;
                for (AstNode *a = f->actual; a; a = a->next) given++;
                if (given != f->callee->parameter_count) {
                    diagnostic_emit_report(&g->context->diagnostics, DIAGNOSTIC_ERROR, n->span,
                                    semantic_call_report_section(f->callee->symbol),
                                    "routine '%s' expects %zu argument%s, found %zu",
                                    f->callee->symbol->name, f->callee->parameter_count,
                                    f->callee->parameter_count == 1 ? "" : "s", given);
                    diagnostic_emit(&g->context->diagnostics, DIAGNOSTIC_NOTE, f->callee->symbol->span,
                                    "routine is declared here");
                    g->failed = true;
                    break;
                }
                f->arguments = given > (size_t)-1 / sizeof(*f->arguments) ? NULL :
                    given ? calloc(given, sizeof(*f->arguments)) : NULL;
                if (given && !f->arguments) { cgen_error(g, n, "out of memory while generating a call"); break; }
                f->stage = EXPR_ARGUMENTS;
            } else {
                if ((n->kind != AST_UNARY && n->kind != AST_BINARY) ||
                    (n->constant_state == 2 && n->constant.kind != CONSTANT_UNKNOWN &&
                     n->constant.kind != CONSTANT_ERROR)) {
                    last = leaf(g, n, f->type);
                    last_unsigned = g->last_unsigned;
                    cgen_collection_capture_value(g, n, last);
                    count--;
                    continue;
                }
                f->stage = EXPR_OPERAND;
                pending = n->kind == AST_UNARY ? n->as.unary.operand : n->as.binary.left;
                continue;
            }
        }
        switch (f->stage) {
        case EXPR_REAL_FIRST:
        case EXPR_REAL_SECOND: {
            AstNode *callee = n->as.apply.callee;
            const RealMathOperation *operation = real_math_operation(callee->symbol);
            if (f->stage == EXPR_REAL_FIRST) {
                f->left = last;
                if (operation->arguments == 2) {
                    f->stage = EXPR_REAL_SECOND; pending = f->actual->next; continue;
                }
            }
            last = real_math_value(g, f, operation, last);
            last_unsigned = operation->is_unsigned;
            count--; continue;
        }
        case EXPR_SCALAR_RECEIVER:
            f->scalar_receiver = last_read.value == last ? last_read.source : NULL;
            fprintf(g->out, "(void)euc_t_%zu;\n", last);
            f->stage = EXPR_SCALAR_FIRST; pending = f->actual; continue;
        case EXPR_SCALAR_FIRST:
        case EXPR_SCALAR_SECOND: {
            Symbol *standard = scalar_standard_callee(n)->symbol;
            Variable *receiver_value = scalar_operation_receiver(g, f, last, last_read);
            if (f->stage == EXPR_SCALAR_FIRST) {
                f->left = last; f->left_unsigned = last_unsigned;
                f->left_source = last_read.value == last ? last_read.source : NULL;
                if (f->actual->next) { f->stage = EXPR_SCALAR_SECOND; pending = f->actual->next; continue; }
            }
            last = scalar_standard_value(g, n, f->left, f->left_unsigned, last, last_unsigned, receiver_value);
            last_unsigned = g->last_unsigned;
            cgen_collection_capture_value(g, n, last);
            if (scalar_standard_returns_domain(standard->standard)) {
                Variable *profile = standard->standard == STANDARD_SCALAR_VAL ? receiver_value : f->left_source;
                if (profile) g->last_read = (ScalarResult){.value = last, .source = scalar_result_profile(g, profile, last, n)};
            }
            count--; continue;
        }
        case EXPR_CONVERTER: {
            last = converter_expression_value(g, f, last, last_unsigned, last_read);
            last_unsigned = g->last_unsigned;
            count--;
            continue;
        }
        case EXPR_SUBSTITUTION:
            count--;
            continue;
        case EXPR_ARRAY_RECEIVER: {
            f->selected_array = cgen_aggregate_by_id(g, last);
            if (!f->selected_array) { cgen_error(g, n, "C generation cannot locate an array expression value"); goto expression_done; }
            f->stage = EXPR_ARRAY_INDEX;
            pending = n->as.apply.arguments;
            continue;
        }
        case EXPR_ARRAY_INDEX: {
            if (!f->selected_array->layout.child && cgen_array_element_type(g, &f->selected_array->layout).kind == TYPE_RECORD) {
                last = cgen_indexed_record(g, n, last, last_unsigned, f->selected_array);
                last_unsigned = false;
                count--;
                continue;
            }
            if (f->selected_array->layout.child) {
                last = cgen_indexed_array(g, n, last, last_unsigned, f->selected_array);
                last_unsigned = false;
                count--;
                continue;
            }
            Variable *v = cgen_indexed_storage(g, n, last, last_unsigned, f->selected_array);
            if (!v) goto expression_done;
            last = cgen_read_storage(g, v, n, f->type, ++g->serial);
            last_unsigned = g->last_unsigned;
            cgen_collection_capture_value(g, n, last);
            count--;
            continue;
        }
        case EXPR_ARGUMENT_VALUE: {
            prepare_scalar_argument(g, f, last, last_unsigned, last_read);
            f->parameter = f->parameter->next;
            f->actual = f->actual->next;
            f->stage = EXPR_ARGUMENTS;
        }
        /* fall through */
        case EXPR_ARGUMENTS: {
            if (f->actual) {
                if (f->parameter->module) {
                    f->argument_pointers = g->value_cleanups;
                    cgen_module_argument(g, f);
                    f->argument_index++;
                    f->actual = f->actual->next;
                    f->parameter = f->parameter->next;
                    continue;
                }
                if (f->parameter->array) {
                    f->argument_pointers = g->value_cleanups;
                    cgen_array_argument(g, f);
                    f->argument_index++;
                    f->actual = f->actual->next;
                    f->parameter = f->parameter->next;
                    continue;
                }
                if (f->parameter->variable->reference) {
                    Variable *v = cgen_reference_argument(g, f);
                    size_t pointer_identity = v ? cgen_pointer_argument_identity(g, f->parameter, f->actual, v, 0) : 0;
                    f->arguments[f->argument_index] = (Argument){.passing = ARGUMENT_SCALAR_REFERENCE, .reference = v,
                        .pointer_identity = pointer_identity,
                        .types = f->arguments[f->argument_index].types,
                        .writable = !f->parameter->variable->readonly, .site = f->actual};
                    f->argument_index++;
                    f->actual = f->actual->next;
                    f->parameter = f->parameter->next;
                    continue;
                }
                f->argument_pointers = g->value_cleanups;
                f->stage = EXPR_ARGUMENT_VALUE;
                pending = f->actual;
                continue;
            }
            CallResult result = {0};
            if (!prepare_call_result(g, f, &result)) {
                last = result.value;
                goto expression_done;
            }
            last = result.value;
            emit_routine_call(g, f, &result);
            complete_call_result(g, f, &result);
            release_call_arguments(g, f);
            if (discard && n == root && last)
                fprintf(g->out, "(void)%s_%zu;\n", f->callee->module_result ? "euc_m" : f->callee->array_result ? "euc_arg" : "euc_t", last);
            last_unsigned = result.is_unsigned;
            cgen_collection_capture_value(g, n, last);
            publish_call_result(g, &result);
            free(f->arguments);
            f->arguments = NULL;
            count--;
            continue;
        }
        case EXPR_OPERAND: {
            f->left = last;
            f->left_unsigned = last_unsigned;
            f->left_source = last_read.value == last ? last_read.source : NULL;
            f->left_pointer_identity = last_read.value == last ? last_read.pointer_identity : 0;
            if (n->kind == AST_UNARY) {
                last = unary_value(g, n, f->left, f->left_unsigned);
                count--;
                last_unsigned = false;
                continue;
            }
            AstOperator op = n->as.binary.op;
            if ((op == AST_IN || op == AST_NOT_IN) &&
                semantic_expression_type(g->context, n->as.binary.right).denotes_type) {
                size_t value = domain_membership_value(g, f);
                if (g->failed) break;
                last = value;
                last_unsigned = false; count--; continue;
            }
            f->shortcut = op == AST_AND || op == AST_OR || op == AST_IMPLIES;
            if (f->shortcut) {
                if (g->observer) cgen_observe_scalar(g, n->as.binary.left,
                    semantic_expression_type(g->context, n->as.binary.left), f->left, false, false);
                cgen_observe_control(g, n, CGEN_LOGICAL_BEGIN, f->left, op != AST_OR);
                f->shortcut_pointers = g->value_cleanups;
                f->result = ++g->serial;
                fprintf(g->out, "bool euc_t_%zu = %seuc_t_%zu;\nif (%seuc_t_%zu) {\n",
                    f->result, op == AST_IMPLIES ? "!" : "", f->left,
                    op == AST_OR ? "!" : "", f->left);
            }
            f->stage = EXPR_RIGHT_OPERAND;
            pending = n->as.binary.right;
            continue;
        }
        case EXPR_RIGHT_OPERAND: {
            AstOperator op = n->as.binary.op;
            size_t right = last;
            if (op == AST_EQUAL || op == AST_NOT_EQUAL)
                cgen_check_scalar_type_arguments(g, n->as.binary.left,
                    n->as.binary.right, f->left_source,
                    last_read.value == last ? last_read.source : NULL, n);
            cgen_check_pointer_value_types(g, semantic_expression_type(g->context, n->as.binary.left), n->as.binary.left,
                semantic_expression_type(g->context, n->as.binary.right), n->as.binary.right, NULL,
                f->left_pointer_identity, last_read.value == last ? last_read.pointer_identity : 0);
            if (semantic_expression_type(g->context, n->as.binary.left).kind == TYPE_SET ||
                semantic_expression_type(g->context, n->as.binary.right).kind == TYPE_SET) {
                if (op == AST_IN || op == AST_NOT_IN) {
                    ExpressionType set = semantic_expression_type(g->context, n->as.binary.right);
                    cgen_check_scalar_type_arguments(g, set.identity->as.type_form.element,
                        n->as.binary.left, NULL, f->left_source, n->as.binary.left);
                }
                last = set_binary_value(g, n, f->left, f->left_unsigned, right);
                last_unsigned = false; count--; continue;
            }
            if (semantic_expression_type(g->context, n->as.binary.left).kind == TYPE_REAL) {
                size_t value = real_binary_value(g, n, f->left, right);
                if (!value) goto expression_done;
                last = value;
                last_unsigned = false;
                count--;
                continue;
            }
            if (f->shortcut) {
                fprintf(g->out, "euc_t_%zu = euc_t_%zu;\n", f->result, right);
                cgen_release_value_temporaries(g, f->shortcut_pointers, 0, n->as.binary.right->span);
                fputs("}\n", g->out);
                cgen_observe_control(g, n, CGEN_LOGICAL_END, f->left, op != AST_OR);
                last = f->result;
                last_unsigned = false;
            } else {
                size_t value = scalar_binary_value(g, f, right, &last_unsigned);
                if (!value) goto expression_done;
                last = value;
            }
            cgen_collection_capture_value(g, n, last);
            count--;
            continue;
        }
        default:
            cgen_error(g, n, "internal error: invalid expression state");
            goto expression_done;
        }
    }
expression_done:
    for (size_t i = 0; i < count; i++) free(stack[i].arguments);
    free(stack);
    if (last && g->last_read.value == last) last_read = g->last_read;
    size_t pointer_identity = last_read.value == last ? last_read.pointer_identity : 0;
    size_t pointer_collection = last_read.value == last ? last_read.pointer_collection : 0;
    if (!g->failed && !discard && cgen_tracked_pointer(g, semantic_expression_type(g->context, root)))
        last = cgen_secure_pointer_projection(g, last, saved_pointers, root);
    size_t kept = discard ? 0 : last;
    ExpressionType result_type = semantic_expression_type(g->context, root);
    if (!discard && (result_type.kind == TYPE_ARRAY || result_type.kind == TYPE_RECORD)) {
        AggregateStorage *value = cgen_aggregate_by_id(g, last);
        if (value && value->root) kept = value->root->id;
    }
    cgen_release_value_temporaries(g, saved_pointers, kept, root->span);
    g->last_unsigned = last_unsigned;
    g->expression_result = (ScalarResult){.value = g->failed ? 0 : last,
        .pointer_identity = g->failed ? 0 : pointer_identity,
        .pointer_collection = g->failed ? 0 : pointer_collection,
        .source = !g->failed && last_read.value == last ? last_read.source : NULL};
    cgen_observe_scalar(g, root, result_type, g->expression_result.value, last_unsigned, discard);
    if (g->failed) g->expression_result.value = 0;
    g->expression_depth--;
    return g->expression_result.value;
}

ScalarResult cgen_expression_value(Generator *g, AstNode *root)
{
    cgen_expression_mode(g, root, false);
    return g->expression_result;
}

size_t cgen_expression(Generator *g, AstNode *root)
{
    size_t value = cgen_expression_mode(g, root, false);
    cgen_release_scalar_profile(g, g->expression_result.source, root->span);
    g->expression_result.source = NULL;
    return value;
}

static size_t converter_value(Generator *g, AstNode *call, size_t value, bool value_unsigned, bool pointers)
{
    AstNode *converter = call->as.apply.callee->symbol->declaration;
    ExpressionType source = cgen_converter_source_type(g, converter);
    ExpressionType target = semantic_expression_type(g->context, converter->as.converter.target_type);
    if (pointers) g->uses_pointer_converters = g->uses_collection_runtime = true;
    if (cgen_module_type_value(source) || source.kind == TYPE_RECORD || source.kind == TYPE_ARRAY || source.kind == TYPE_SET || target.kind == TYPE_RECORD ||
        target.kind == TYPE_ARRAY || target.kind == TYPE_SET || (target.kind == TYPE_BOOLEAN && source.kind != TYPE_BOOLEAN))
        return cgen_converter_aggregate_value(g, call, value, value_unsigned, pointers);
    bool from_unsigned = cgen_converter_unsigned(g, source, call), to_unsigned = cgen_converter_unsigned(g, target, call);
    if (cgen_wide(source)) value = cgen_convert(g, value, value_unsigned, from_unsigned, call->as.apply.arguments);
    ModuleInstance *saved = g->definition.environment;
    ModuleInstance *environment = cgen_call_environment(g, NULL, call->as.apply.callee);
    if (environment) g->definition.environment = environment;
    cgen_converter_range_check(g, source, value, from_unsigned, call->as.apply.arguments, true);
    if (source.kind == TYPE_POINTER || target.kind == TYPE_POINTER) {
        g->uses_pointer_converters = g->uses_collection_runtime = true;
        if (source.kind == TYPE_POINTER) {
            size_t address = ++g->serial;
            fprintf(g->out, "uint64_t euc_t_%zu = euc_pointer_to_address(euc_t_%zu);\n", address, value);
            value = address;
        }
    }
    size_t result = ++g->serial;
    if (target.kind == TYPE_POINTER) {
        size_t address = ++g->serial;
        fprintf(g->out, "uint64_t euc_t_%zu; memcpy(&euc_t_%zu, &euc_t_%zu, sizeof euc_t_%zu);\n",
            address, address, value, address);
        AstNode selected = {0};
        AstNode *collection = cgen_pointer_collection_site(g, target, converter->as.converter.target_type, &selected);
        Variable *storage = cgen_collection_storage(g, collection);
        size_t object = cgen_pointer_object_type(g, collection, storage, call);
        fprintf(g->out, "EucPointer euc_t_%zu = euc_pointer_view_from_address(", result);
        cgen_collection_address(g, storage);
        if (object) fprintf(g->out, ", &euc_rt_%zu", object);
        else fputs(", NULL", g->out);
        fprintf(g->out, ", euc_t_%zu, ", address);
        cgen_location(g, call->span); fputs(");\n", g->out);
        if (cgen_tracked_pointer(g, target)) {
            fprintf(g->out, "euc_collection_retain_checked(euc_t_%zu, ", result);
            cgen_reference_checking(g, call); fputs(", ", g->out);
            cgen_location(g, call->span); fputs(");\n", g->out);
            cgen_pointer_cleanup(g, NULL, result, true);
        }
    } else fprintf(g->out, "%s euc_t_%zu;\nmemcpy(&euc_t_%zu, &euc_t_%zu, sizeof(euc_t_%zu));\n",
        cgen_native_ctype(g, target, to_unsigned), result, result, value, result);
    cgen_converter_range_check(g, target, result, to_unsigned, call, false);
    g->definition.environment = saved;
    g->last_unsigned = to_unsigned;
    return result;
}

static StringData *string_data(Generator *g, AstNode *n, ConstantValue value)
{
    for (StringData *s = g->strings; s; s = s->next)
        if (s->value.string_text == value.string_text && s->value.string_length == value.string_length) return s;
    StringData *s = calloc(1, sizeof(*s));
    if (!s) { cgen_error(g, n, "out of memory while encoding a String literal"); return NULL; }
    s->value = value;
    s->id = ++g->serial;
    s->next = g->strings;
    g->strings = s;
    fprintf(g->globals, "static const unsigned char euc_s_%zu[] = {\n", s->id);
    size_t offset = 0;
    uint32_t scalar;
    while (constant_string_next(value, &offset, &scalar)) {
        unsigned char bytes[4];
        size_t length = euc_utf8_encode(scalar, bytes);
        for (size_t i = 0; i < length; i++) {
            fprintf(g->globals, "0x%02x,", bytes[i]);
            if (++s->length % 16 == 0) fputc('\n', g->globals);
        }
    }
    fputs("0\n};\n", g->globals);
    return s;
}

AggregateStorage *cgen_literal_string_array(Generator *g, AstNode *site, ConstantValue value)
{
    AggregateStorage *array = calloc(1, sizeof(*array));
    if (!array) { cgen_error(g, site, "out of memory while generating a String array"); return NULL; }
    AstNode literal = {.kind = AST_LITERAL, .span = site->span, .constant = value, .constant_state = 2};
    literal.as.literal.kind = TOKEN_STRING;
    ExpressionType type = {.kind = TYPE_ARRAY, .identity = semantic_literal_string_type(g->context, &literal)};
    if (!type.identity) { free(array); cgen_error(g, site, "cannot prepare a String literal type"); return NULL; }
    if (!cgen_array_layout(g, type, site, &array->layout)) { free(array); return NULL; }
    *array = (AggregateStorage){.layout = array->layout, .id = ++g->serial, .global = true,
        .readonly = true, .literal = true, .value_parameter = true, .next = g->aggregates};
    g->aggregates = array;
    fprintf(g->globals, "static const uint32_t euc_a_%zu[%zu] = {", array->id, array->layout.count ? array->layout.count : 1);
    size_t offset = 0, count = 0;
    uint32_t scalar;
    while (constant_string_next(value, &offset, &scalar)) fprintf(g->globals, "%sUINT32_C(%u)", count++ ? ", " : "", scalar);
    if (!count) fputc('0', g->globals);
    fputs("};\n", g->globals);
    Symbol *string = (Symbol *)scope_find_local(g->context->predefined, "String", 6);
    TypeValue *length = cgen_new_type_value(g);
    if (!length) return NULL;
    length->formal = string->declaration->as.declaration.parameters->as.list.items->as.declaration.names->symbol;
    length->type = (ExpressionType){.kind = TYPE_INTEGER};
    length->id = ++g->serial;
    array->types = length;
    fprintf(g->globals, "static const int64_t euc_t_%zu = INT64_C(%zu);\n", length->id, count);
    fprintf(g->out, "(void)euc_t_%zu;\n(void)euc_a_%zu;\n", length->id, array->id);
    return array;
}

void cgen_output_call(Generator *g, AstNode *call, Symbol *operation)
{
    AstNode *actual = call->kind == AST_APPLY ? call->as.apply.arguments : NULL;
    size_t count = 0;
    for (AstNode *a = actual; a; a = a->next) count++;
    OutputArgument *arguments = count > (size_t)-1 / sizeof(*arguments) ? NULL :
        count ? calloc(count, sizeof(*arguments)) : NULL;
    if (count && !arguments) { cgen_error(g, call, "out of memory while generating output arguments"); return; }
    size_t i = 0;
    /* Like ordinary calls, evaluate all arguments before performing output. */
    for (AstNode *a = actual; a && !g->failed; a = a->next, i++) {
        ExpressionType t = semantic_expression_type(g->context, a);
        arguments[i].kind = t.kind;
        if (t.kind == TYPE_INTEGER || t.kind == TYPE_BOOLEAN || t.kind == TYPE_CHAR || t.kind == TYPE_REAL) {
            arguments[i].value = cgen_expression(g, a);
            arguments[i].is_unsigned = g->last_unsigned;
        } else {
            ConstantValue value = constant_evaluate(a, &g->context->diagnostics);
            if (value.kind == CONSTANT_STRING) arguments[i].string = string_data(g, a, value);
            else if (t.kind == TYPE_ARRAY) {
                AggregateStorage *array = cgen_aggregate_value(g, a);
                if (array && array->layout.packed && !array->layout.child && cgen_array_element_type(g, &array->layout).kind == TYPE_CHAR) {
                    cgen_array_ready(g, array, a);
                    arguments[i].array = array;
                } else cgen_error(g, a, "IO output requires a packed Char array for String output");
            } else cgen_error(g, a, "C generation requires a String value for output");
        }
    }
    for (i = 0; i < count && !g->failed; i++) {
        OutputArgument *a = &arguments[i];
        if (a->array) {
            if (!a->array->layout.dynamic && !a->array->layout.count) continue;
            size_t index = ++g->serial;
            fprintf(g->out, "for (size_t euc_index_%zu = 0; euc_index_%zu < ", index, index);
            cgen_array_count(g, &a->array->layout);
            fprintf(g->out, "; ++euc_index_%zu) euc_write_char(", index);
            if (a->array->runtime_value) {
                fprintf(g->out, "(uint32_t)euc_record_unsigned_value_checked(euc_record_element_view_at_offset("
                    "euc_field_%zu, euc_index_%zu, ", a->array->runtime_value, index);
                cgen_checking_location(g, call, call->span); fputs("), ", g->out);
                cgen_checking_location(g, call, call->span); fputs("), ", g->out);
            } else fprintf(g->out, "euc_a_%zu[euc_index_%zu], ", a->array->id, index);
        } else if (a->string)
            fprintf(g->out, "euc_write_bytes(euc_s_%zu, (size_t)%zu, ", a->string->id, a->string->length);
        else fprintf(g->out, "euc_write_%s(euc_t_%zu, ",
            a->kind == TYPE_REAL ? "real" : a->kind == TYPE_BOOLEAN ? "boolean" : a->kind == TYPE_CHAR ? "char" :
            a->is_unsigned ? "unsigned" : "signed", a->value);
        cgen_location(g, call->span);
        fputs(");\n", g->out);
    }
    if (!g->failed && operation->standard == STANDARD_WRITE_LN) {
        fputs("euc_write_newline(", g->out);
        cgen_location(g, call->span);
        fputs(");\n", g->out);
    }
    g->uses_output = true;
    free(arguments);
}

void cgen_input_call(Generator *g, AstNode *call, Symbol *operation)
{
    AstNode *actual = call->kind == AST_APPLY ? call->as.apply.arguments : NULL;
    fputs("euc_flush_output(", g->out);
    cgen_location(g, call->span);
    fputs(");\n", g->out);
    for (AstNode *a = actual; a && !g->failed; a = a->next) {
        Variable *v = cgen_scalar_target(g, a);
        if (!v) { cgen_error(g, a, "C generation requires a scalar variable input target"); break; }
        size_t value = ++g->serial;
        fprintf(g->out, "%s euc_t_%zu = euc_input_%s(",
                cgen_native_ctype(g, v->type, v->is_unsigned), value,
                v->type.kind == TYPE_REAL ? "real" : v->type.kind == TYPE_BOOLEAN ? "boolean" : v->type.kind == TYPE_CHAR ? "char" :
                v->is_unsigned ? "unsigned" : "signed");
        cgen_location(g, a->span);
        fputs(");\n", g->out);
        /* Input has not yet been checked against the target's subrange. */
        AstNode site = {.span = a->span, .scope = a->scope};
        cgen_check_storage_range(g, v, value, &site);
        if (!g->failed) {
            cgen_value_copy(g, cgen_native_place(g, v), (ValueOperand){.temporary = value, .site = a});
            cgen_check_written_value(g, cgen_native_place(g, v), a->span);
        }
    }
    if (!g->failed && operation->standard == STANDARD_READ_LN) {
        fprintf(g->out, "euc_input_line(%s, ", actual ? "true" : "false");
        cgen_location(g, call->span);
        fputs(");\n", g->out);
    }
}
