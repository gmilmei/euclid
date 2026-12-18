#include "type_access.h"
#include "node_chain.h"
#include "semantic.h"
#include "scalar_standard.h"
#include "ast_nodes.h"
#include "utf8.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef struct Binding {
    Symbol *formal, *replacement;
    struct Binding *next, *next_allocated;
} Binding;

typedef struct Copy {
    AstNode *source, *result;
    Binding *environment, *children;
    bool finished;
    struct Copy *next;
} Copy;

typedef struct Path {
    Symbol *symbol;
    struct Path *next;
} Path;

typedef struct ScopeCopy {
    Scope *source, *result;
    struct ScopeCopy *next;
} ScopeCopy;

typedef struct Projection {
    SemanticContext *context;
    Scope *scope;
    Binding *bindings;
    Binding *allocated_bindings;
    Copy *copies, *last;
    ScopeCopy *scopes;
    Path *path;
    AstNode *arguments;
    AstNode *allocation, *allocation_arguments;
    Scope *shared_constants;
    bool failed, deferred, preserve_enums, preserve_arguments, component_arguments;
} Projection;

static Binding *binding(Projection *p, Symbol *formal, Symbol *replacement,
                        Binding *environment)
{
    Binding *entry = malloc(sizeof(*entry));
    if (!entry) {
        if (!p->failed)
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, formal->span,
                            "out of memory while instantiating type bindings");
        p->failed = true;
        return environment;
    }
    *entry = (Binding){formal, replacement, environment, p->allocated_bindings};
    p->allocated_bindings = entry;
    return entry;
}

static void memory_error(Projection *p, SourceSpan span)
{
    if (!p->failed)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while projecting a type component");
    p->failed = true;
}

static AstNode *owned(Projection *p, AstKind kind, SourceSpan span)
{
    if (p->failed) return NULL;
    AstNode *result = calloc(1, sizeof(*result));
    if (!result) { memory_error(p, span); return NULL; }
    result->kind = kind;
    result->span = span;
    result->scope = p->scope;
    result->next_allocated = p->context->ast.nodes;
    p->context->ast.nodes = result;
    return result;
}

static char *text(Projection *p, const char *source, size_t length, SourceSpan span)
{
    char *result = malloc(length + 1);
    if (!result) { memory_error(p, span); return NULL; }
    if (length) memcpy(result, source, length);
    result[length] = '\0';
    return result;
}

static Symbol *proxy(Projection *p, Symbol *original, AstNode *value)
{
    AstNode *decl = owned(p, AST_CONST_DECL, original->span);
    Symbol *result = p->failed ? NULL : calloc(1, sizeof(*result));
    if (!result) { memory_error(p, original->span); return NULL; }
    char *name = text(p, original->name, original->length, original->span);
    if (!name) { free(result); return NULL; }
    *result = *original;
    if (original->kind == SYMBOL_PARAMETER && original->scope->kind == SCOPE_PROTOTYPE)
        result->type_formal = original;
    result->name = name;
    if (original->kind == SYMBOL_CONSTANT && original->standard != STANDARD_COMPONENT)
        result->constant_origin = original->constant_origin ? original->constant_origin : original;
    result->kind = SYMBOL_CONSTANT;
    /* Built-in queries retain their copied receiver or length argument;
     * they are not ordinary constants with initializer expressions. */
    result->standard = original->standard == STANDARD_STRING_LENGTH || original->standard == STANDARD_TYPE_SIZE ||
        original->standard == STANDARD_TYPE_ALIGNMENT ? original->standard : STANDARD_COMPONENT;
    result->scope = p->scope;
    result->declaration = result->definition = decl;
    result->next = p->scope->symbols;
    p->scope->symbols = result;
    decl->as.declaration.value = value;
    if (original->kind == SYMBOL_PARAMETER && original->scope->kind == SCOPE_PROTOTYPE)
        for (AstNode *name = original->declaration->as.declaration.names; name; name = name->next)
            if (name->symbol == original) { decl->as.declaration.names = name; break; }
    /* Further projections retain the formal identity used to recover their
     * actual value and frozen record environment. */
    if (original->type_formal && original->declaration && original->declaration->kind == AST_CONST_DECL)
        decl->as.declaration.names = original->declaration->as.declaration.names;
    if (original->declaration)
        decl->as.declaration.type = original->declaration->as.declaration.type;
    return result;
}

static AstNode *copy(Projection *p, AstNode *source, Binding *environment);
static bool closed_module_domain(SemanticContext *context, AstNode *syntax, Binding *environment);

static NameDependency *copy_dependencies(Projection *p, NameDependency *source,
                                          Binding *environment)
{
    NameDependency *result = NULL;
    for (; source && !p->failed; source = source->next) {
        NameDependency *entry = malloc(sizeof(*entry));
        if (!entry) { memory_error(p, source->span); break; }
        *entry = *source;
        for (Binding *b = environment; b; b = b->next)
            if (b->formal == entry->symbol) { entry->symbol = b->replacement; break; }
        entry->next = result;
        entry->next_allocated = p->context->dependencies;
        p->context->dependencies = entry;
        result = entry;
    }
    return result;
}

static Binding *copy_scope(Projection *p, AstNode *source, AstNode *result,
                           Binding *environment)
{
    Scope *outer = p->context->current;
    Scope *scope = semantic_push_scope(p->context, source->scope->kind, source->span);
    p->context->current = outer;
    if (!scope) { p->failed = true; return environment; }
    scope->parent = p->scope;
    for (Binding *b = environment; b; b = b->next)
        if (b->formal->scope == source->scope->parent) {
            scope->parent = b->replacement->scope;
            break;
        }
    scope->owner = result;
    result->scope = scope;
    ScopeCopy *entry = malloc(sizeof(*entry));
    if (!entry) { memory_error(p, source->span); return environment; }
    *entry = (ScopeCopy){source->scope, scope, p->scopes};
    p->scopes = entry;
    for (ScopeCopy *parent = entry->next; parent; parent = parent->next)
        if (parent->source == source->scope->parent) { scope->parent = parent->result; break; }
    for (Symbol *symbol = source->scope->symbols; symbol; symbol = symbol->next) {
        Symbol *clone = calloc(1, sizeof(*clone));
        if (!clone) { memory_error(p, symbol->span); break; }
        *clone = *symbol;
        clone->projection_origin = symbol->projection_origin ? symbol->projection_origin : symbol;
        clone->name = text(p, symbol->name, symbol->length, symbol->span);
        clone->scope = scope;
        if (symbol->standard_receiver == source &&
            (symbol->standard == STANDARD_TYPE_SIZE || symbol->standard == STANDARD_TYPE_ALIGNMENT))
            clone->standard_receiver = result;
        if (source->scope == p->shared_constants && symbol->kind == SYMBOL_CONSTANT)
            clone->constant_origin = symbol;
        clone->declaration = clone->definition = NULL;
        clone->next = scope->symbols;
        scope->symbols = clone;
        environment = binding(p, symbol, clone, environment);
        if (p->failed) break;
    }
    for (Binding *b = environment; b && b->replacement->scope == scope && !p->failed; b = b->next) {
        b->replacement->dependencies = copy_dependencies(p, b->formal->dependencies, environment);
        b->replacement->declaration = b->formal->declaration == source ? result :
            copy(p, b->formal->declaration, environment);
        b->replacement->definition = b->formal->definition == source ? result :
            copy(p, b->formal->definition, environment);
    }
    scope->dependencies = copy_dependencies(p, source->scope->dependencies, environment);
    for (ScopeImport *import = source->scope->imports; import && !p->failed; import = import->next) {
        ScopeImport *clone = malloc(sizeof(*clone));
        if (!clone) { memory_error(p, import->span); break; }
        *clone = *import;
        for (Binding *b = environment; b; b = b->next)
            if (b->formal == clone->symbol) { clone->symbol = b->replacement; break; }
        clone->next = scope->imports;
        scope->imports = clone;
    }
    return environment;
}

static AstNode *copy(Projection *p, AstNode *source, Binding *environment)
{
    if (!source || p->failed) return NULL;
    if (source->flags & AST_FLAG_ANNOTATION) return source;
    if (p->preserve_enums && source->kind == AST_ENUMERATION) return source;
    /* Variant views retain already bound, independent module domains,
     * including domains nested inside arrays or anonymous records. */
    if (p->shared_constants && source->kind == AST_APPLY && source->as.apply.callee->symbol &&
        source->as.apply.callee->symbol->kind == SYMBOL_TYPE &&
        closed_module_domain(p->context, source, environment)) return source;
    for (Copy *c = p->copies; c; c = c->next)
        if (c->source == source && c->environment == environment) return c->result;
    Copy *entry = calloc(1, sizeof(*entry));
    AstNode *result = owned(p, source->kind, source->span);
    if (!entry || !result) { free(entry); memory_error(p, source->span); return NULL; }
    AstNode *allocated = result->next_allocated;
    *result = *source;
    result->next_allocated = allocated;
    result->next = result->standard_argument = NULL;
    result->component_scope = NULL;
    result->allocation_type = NULL;
    result->type_instance = result->type_definition = result->type_arguments = result->type_preconditions = NULL;
    result->type_instance_checked = result->type_arguments_checked = false;
    result->type_instance_lazy = result->member_collected = false;
    if (source->kind == AST_APPLY && p->preserve_arguments) result->projected_receiver = true;
    result->constant_state = result->constant_class_state = 0;
    result->expression_type_state = 0;
    result->expression_type = (ExpressionType){0};
    result->constant = (ConstantValue){0};
    result->set_constants = NULL;
    result->constant_class = CONSTANT_CLASS_UNKNOWN;
    /* Synthetic literals have no source spelling to evaluate again. Their
     * value is part of the node, including nil's resolved collection type. */
    if (source->kind == AST_LITERAL && !source->as.literal.length && source->constant_state == 2) {
        result->constant = source->constant;
        result->constant_state = 2;
        result->constant_class = source->constant_class;
        result->constant_class_state = source->constant_class_state;
        result->expression_type = source->expression_type;
        result->expression_type_state = source->expression_type_state;
        if (result->constant.pointer_type) {
            result->constant.pointer_type = copy(p, result->constant.pointer_type, environment);
            if (result->expression_type.kind == TYPE_POINTER)
                result->expression_type.identity = result->constant.pointer_type;
        }
    }
    for (ScopeCopy *scope = p->scopes; scope; scope = scope->next)
        if (scope->source == source->scope) { result->scope = scope->result; break; }
    for (Binding *b = environment; b; b = b->next)
        if (b->formal->scope == source->scope) {
            result->scope = b->replacement->scope;
            break;
        }
    if (source->kind == AST_NAME || source->kind == AST_ACTUAL || source->kind == AST_SYMBOL)
        result->as.text.data = text(p, source->as.text.data, source->as.text.length, source->span);
    else if (source->kind == AST_LITERAL)
        result->as.literal.text = text(p, source->as.literal.text, source->as.literal.length, source->span);
    else if (source->kind == AST_SELECT)
        result->as.select.field = text(p, source->as.select.field, source->as.select.length, source->span);
    *entry = (Copy){.source = source, .result = result,
        .environment = environment, .children = environment};
    if (p->last) p->last->next = entry;
    else p->copies = entry;
    p->last = entry;
    if (source->kind == AST_RECORD_TYPE || source->kind == AST_MODULE_TYPE ||
        source->kind == AST_VARIANT_ARM ||
        (source->scope && source->scope->owner == source &&
         source->kind != AST_CONST_DECL)) {
        if (source->kind == AST_RECORD_TYPE || source->kind == AST_MODULE_TYPE)
            result->type_template = source->type_template ? source->type_template : source;
        entry->children = copy_scope(p, source, result, environment);
    }
    return p->failed ? NULL : result;
}

static Symbol *copied_symbol(Projection *p, Symbol *symbol)
{
    for (Binding *b = p->allocated_bindings; b; b = b->next_allocated)
        if (b->formal == symbol) return b->replacement;
    return symbol;
}

static void rebind_dependencies(Projection *p, NameDependency *dependencies)
{
    for (NameDependency *d = dependencies; d; d = d->next)
        d->symbol = copied_symbol(p, d->symbol);
}

/* Bound arguments in executable scopes already have a snapshot. Copying their
 * defining expressions would evaluate an actual again in nested applications. */
static bool fixed_argument(Symbol *symbol)
{
    if (!symbol || !symbol->declaration || !symbol->declaration->argument_scope) return false;
    for (Scope *scope = symbol->scope; scope; scope = scope->parent)
        if (scope->kind == SCOPE_PROTOTYPE) return false;
    return true;
}

/* Fixed scalar namespaces do not acquire a different receiver when an
 * unrelated executable scope is copied. Preserve their already bound members. */
static bool fixed_scalar_member(Projection *p, AstNode *selection)
{
    Symbol *symbol = selection->symbol;
    if (!symbol || (!scalar_standard_symbol(symbol) && symbol->kind != SYMBOL_ENUM_VALUE)) return false;
    AstNode *base = selection->as.select.base;
    if (base->kind != AST_NAME || !base->symbol || base->symbol->kind != SYMBOL_TYPE ||
        copied_symbol(p, base->symbol) != base->symbol) return false;
    return scalar_standard_symbol(symbol) ?
        scalar_standard_class(selection, &p->context->diagnostics) == CONSTANT_CLASS_MANIFEST :
        constant_classify(selection, &p->context->diagnostics) == CONSTANT_CLASS_MANIFEST;
}

static void finish_copies(Projection *p)
{
    for (Copy *c = p->copies; c && !p->failed; c = c->next) {
        if (c->finished) continue;
        c->finished = true;
        AstNode *n = c->result;
        /* A later member pass may still bind a selected bound expression.
         * Do not retain an unresolved snapshot in a successful projection.
         */
        if ((n->kind == AST_NAME || n->kind == AST_SELECT) && !n->symbol)
            p->deferred = true;
        Binding *found = NULL;
        if (n->kind != AST_SELECT)
            for (found = c->children; found; found = found->next)
                if (found->formal == n->symbol) break;
        if (found) n->symbol = found->replacement;
        else if ((n->kind == AST_NAME || n->kind == AST_SELECT) && n->symbol &&
                 n->symbol->kind == SYMBOL_CONSTANT && n->symbol->declaration &&
                 n->symbol->declaration->kind == AST_CONST_DECL && n->symbol->standard != STANDARD_COLLECTION_INPUT && !(p->preserve_arguments && fixed_argument(n->symbol))) {
            AstNode *value = copy(p, n->symbol->declaration->as.declaration.value, c->children);
            n->symbol = proxy(p, n->symbol, value);
        } else if (n->kind == AST_NAME && n->symbol && n->symbol->kind == SYMBOL_PARAMETER &&
                   n->symbol->scope->kind == SCOPE_PROTOTYPE) {
            n->constant_class_state = 2; /* An enclosing application is still unknown. */
        }
        if (c->source->symbol && c->source->symbol->standard == STANDARD_COLLECTION_INPUT)
            n->standard_argument = copy(p, c->source->standard_argument, c->children);
        AstNode **slots[AST_MAX_CHILDREN];
        size_t count = ast_child_slots(n, slots);
        for (size_t i = 0; i < count; i++) *slots[i] = copy(p, *slots[i], c->children);
        if (n->kind == AST_TYPE_DECL) n->type_preconditions = copy(p, c->source->type_preconditions, c->children);
        switch (n->kind) {
        case AST_RANGE: case AST_ENUMERATION: case AST_SET_TYPE: n->scope = p->scope; break;
        case AST_VARIANT:
            n->as.variant.selected = copy(p, n->as.variant.selected, c->children);
            break;
        case AST_SELECT:
            if (n->symbol && n->symbol->standard == STANDARD_STRING_LENGTH) {
                bool literal;
                AstNode *argument = c->source->standard_argument;
                if (!argument)
                    argument = semantic_string_length(c->source->as.select.base, &literal, NULL);
                n->standard_argument = copy(p, argument, c->children);
            }
            if (fixed_scalar_member(p, c->source)) break;
            for (Binding *b = c->children; b; b = b->next)
                if (b->formal->scope->kind == SCOPE_RECORD || b->formal->scope->kind == SCOPE_MODULE ||
                    b->formal->scope->kind == SCOPE_VARIANT || b->formal->scope->kind == SCOPE_ROUTINE ||
                    b->formal->scope->kind == SCOPE_BLOCK) {
                    /* A selected field belongs to its instantiated receiver,
                     * including receivers declared in a copied executable scope. */
                    n->symbol = NULL;
                    n->member_checked = false;
                    break;
                }
            break;
        default: break;
        }
        n->next = copy(p, c->source->next, c->environment);
    }
    /* Implicit imports and alias dependencies can name nested components
     * whose scopes were copied later. Rebind them after the whole graph exists. */
    for (ScopeCopy *s = p->scopes; s && !p->failed; s = s->next) {
        for (ScopeImport *i = s->result->imports; i; i = i->next)
            i->symbol = copied_symbol(p, i->symbol);
        for (Symbol *symbol = s->result->symbols; symbol; symbol = symbol->next)
            rebind_dependencies(p, symbol->dependencies);
        rebind_dependencies(p, s->result->dependencies);
    }
}

static Symbol *variant_formal(Symbol *symbol)
{
    if (!symbol) return NULL;
    if (symbol->kind == SYMBOL_PARAMETER && symbol->scope->kind == SCOPE_PROTOTYPE) return symbol;
    AstNode *decl = symbol->declaration;
    Symbol *formal = decl && decl->kind == AST_CONST_DECL && decl->as.declaration.names ?
        decl->as.declaration.names->symbol : NULL;
    return formal && formal->kind == SYMBOL_PARAMETER && formal->scope->kind == SCOPE_PROTOTYPE ? formal : NULL;
}

/* Derive a concrete arm while keeping the other actual parameters bound to
 * the original instance. The copy owns its scopes; the source is immutable. */
static AstNode *refine_record_variant(SemanticContext *context, AstNode *source,
                                       ConstantValue tag, AstNode *selected)
{
    if (!source || source->kind != AST_RECORD_TYPE || !source->scope) return NULL;
    AstNode *variant = source->as.type_form.members;
    while (variant && variant->kind != AST_VARIANT) variant = variant->next;
    if (!variant || !variant->as.variant.tag->symbol) return NULL;
    Symbol *parameter = variant->as.variant.tag->symbol;
    Symbol *tag_formal = variant_formal(parameter);
    if (!tag_formal) return source;
    Scope *outer = context->current;
    Projection p = {.context = context, .preserve_enums = true,
        .shared_constants = source->scope};
    p.scope = semantic_push_scope(context, SCOPE_BLOCK, source->span);
    if (!p.scope) return NULL;
    p.scope->parent = source->scope->parent;
    AstNode *value = NULL;
    Symbol *tag_symbol = variant->as.variant.tag->symbol;
    if (selected) {
        value = owned(&p, AST_NAME, variant->span);
        if (value) {
            value->symbol = tag_symbol;
            value->as.text.data = text(&p, tag_symbol->name, tag_symbol->length, variant->span);
            value->as.text.length = tag_symbol->length;
        }
    } else if (tag.kind == CONSTANT_BOOLEAN || tag.kind == CONSTANT_ENUM) {
        Symbol *symbol = NULL;
        if (tag.kind == CONSTANT_BOOLEAN) {
            const char *name = tag.boolean ? "true" : "false";
            symbol = (Symbol *)scope_find_local(context->predefined, name, strlen(name));
        } else if (tag.enum_type) {
            for (AstNode *item = tag.enum_type->as.enumeration.values; item; item = item->next) {
                ConstantValue ordinal = constant_evaluate(item, &context->diagnostics);
                int order;
                if (constant_compare(tag, ordinal, &order) && !order) { symbol = item->symbol; break; }
            }
        }
        if (symbol) {
            value = owned(&p, AST_NAME, variant->span);
            if (value) {
                value->symbol = symbol;
                value->as.text.data = text(&p, symbol->name, symbol->length, variant->span);
                value->as.text.length = symbol->length;
            }
        }
    } else if (tag.kind == CONSTANT_INTEGER || tag.kind == CONSTANT_CHAR) {
        value = owned(&p, AST_LITERAL, variant->span);
        if (value) {
            char spelling[32];
            size_t length;
            if (tag.kind == CONSTANT_CHAR) {
                spelling[0] = '$';
                if (tag.magnitude == '$') { spelling[1] = spelling[2] = '$'; length = 3; }
                else length = 1 + euc_utf8_encode((uint32_t)tag.magnitude, (unsigned char *)spelling + 1);
                value->as.literal.kind = TOKEN_CHARACTER;
            } else {
                length = (size_t)snprintf(spelling, sizeof spelling, "%" PRIu64, tag.magnitude);
                value->as.literal.kind = TOKEN_NUMBER;
            }
            value->as.literal.text = text(&p, spelling, length, variant->span);
            value->as.literal.length = length;
            if (tag.kind == CONSTANT_INTEGER && tag.negative) {
                AstNode *negative = owned(&p, AST_UNARY, variant->span);
                if (negative) {
                    negative->as.unary.op = AST_NEGATE;
                    negative->as.unary.operand = value;
                }
                value = negative;
            }
        }
    }
    AstNode *arguments = NULL, **tail = &arguments;
    if (!value) p.failed = true;
    /* An anonymous nested record has no immediate argument scope. Walk
     * outward to its tag binding and retain the enclosing prototype inputs. */
    for (Scope *scope = source->scope->parent; scope && !p.failed; scope = scope->parent) {
        for (Symbol *original = scope->symbols; original && !p.failed; original = original->next) {
            Symbol *formal = variant_formal(original);
            if (!formal) continue;
            bool seen = false;
            for (AstNode *argument = arguments; argument; argument = argument->next)
                seen |= argument->as.declaration.names->symbol == formal;
            if (seen) continue;
            AstNode *actual = value;
            if (formal != tag_formal) {
                actual = owned(&p, AST_NAME, original->span);
                if (actual) {
                    actual->symbol = original;
                    actual->as.text.data = text(&p, original->name, original->length, original->span);
                    actual->as.text.length = original->length;
                }
            }
            Symbol *replacement = proxy(&p, original, actual);
            if (!replacement) break;
            p.bindings = binding(&p, original, replacement, p.bindings);
            if (replacement->declaration->as.declaration.names) {
                *tail = replacement->declaration;
                tail = &replacement->declaration->next;
            }
        }
        if (scope == tag_symbol->scope) break;
    }
    AstNode *result = p.failed ? NULL : copy(&p, source, p.bindings);
    if (result) finish_copies(&p);
    if (p.failed || p.deferred) result = NULL;
    if (result) {
        result->type_arguments = arguments;
        if (selected) {
            AstNode *copy_variant = result->as.type_form.members;
            while (copy_variant && copy_variant->kind != AST_VARIANT) copy_variant = copy_variant->next;
            AstNode *arm = variant->as.variant.arms, *copy_arm = copy_variant->as.variant.arms;
            while (arm && arm != selected) { arm = arm->next; copy_arm = copy_arm->next; }
            copy_variant->as.variant.selected = copy_arm;
        }
    }
    while (p.allocated_bindings) {
        Binding *next = p.allocated_bindings->next_allocated;
        free(p.allocated_bindings); p.allocated_bindings = next;
    }
    while (p.scopes) { ScopeCopy *next = p.scopes->next; free(p.scopes); p.scopes = next; }
    while (p.copies) { Copy *next = p.copies->next; free(p.copies); p.copies = next; }
    context->current = outer;
    return result;
}

AstNode *semantic_refine_record_variant(SemanticContext *context, AstNode *source, ConstantValue tag)
{
    return refine_record_variant(context, source, tag, NULL);
}

AstNode *semantic_refine_parameter_variant(SemanticContext *context, AstNode *source, AstNode *arm)
{
    return refine_record_variant(context, source, (ConstantValue){0}, arm);
}

/* A module input independent of prototype formals has one definition in
 * its declaring scope, just like a previously named module application. */
static bool closed_module_arguments(AstNode *syntax, Binding *environment)
{
    AstNodes nodes = {0};
    bool closed = ast_nodes_push(&nodes, syntax);
    while (nodes.count && closed) {
        AstNode *node = nodes.items[--nodes.count];
        for (Binding *b = environment; b; b = b->next)
            if (node->symbol == b->formal) { closed = false; break; }
        if (!closed) break;
        if (node->kind == AST_ACTUAL || (node->symbol && node->symbol->kind == SYMBOL_PARAMETER &&
            node->symbol->scope->kind == SCOPE_PROTOTYPE)) { closed = false; break; }
        if (node->kind == AST_NAME && node->symbol && node->symbol->type_formal &&
            node->symbol->declaration && node->symbol->declaration->kind == AST_CONST_DECL &&
            !fixed_argument(node->symbol)) {
            closed = ast_nodes_push(&nodes, node->next) &&
                ast_nodes_push(&nodes, node->symbol->declaration->as.declaration.value);
            continue;
        }
        closed = ast_nodes_push(&nodes, node->next) && ast_nodes_push_compilation_children(&nodes, node);
    }
    ast_nodes_dispose(&nodes);
    return closed;
}

static bool closed_module_domain(SemanticContext *context, AstNode *syntax, Binding *environment)
{
    if (!syntax || syntax->kind != AST_APPLY || !closed_module_arguments(syntax, environment)) return false;
    AstNode *shape = semantic_component_shape(context, syntax);
    return shape && shape->kind == AST_MODULE_TYPE;
}

bool semantic_closed_module_domain(SemanticContext *context, AstNode *syntax)
{
    return closed_module_domain(context, syntax, NULL);
}

static bool bind(Projection *p, AstNode *application, Symbol *symbol)
{
    DiagnosticReportSection section = semantic_prototype_report_section(symbol);
    AstNode *parameters = symbol->declaration->as.declaration.parameters;
    AstNode *actual = application->as.apply.arguments;
    Binding *caller = p->bindings;
    for (AstNode *group = parameters->as.list.items; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            if (!actual) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, application->span, section,
                                "too few actual parameters for prototype '%s'", symbol->name);
                diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                                "parameter '%s' requires an actual value", name->as.text.data);
                return false;
            }
            AstNode *supplied = actual;
            if (p->allocation && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "unknown")) {
                supplied = p->allocation_arguments;
                if (!supplied) {
                    diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, p->allocation->span, REPORT_POINTER_COLLECTION_TYPES,
                        "New requires a value for unknown prototype parameter '%s'", name->as.text.data);
                    return false;
                }
                p->allocation_arguments = supplied->next;
            }
            AstNode *value = copy(p, supplied, caller);
            if (symbol->standard == STANDARD_STRING) {
                /* Keep profile validation lazy, just like String.length. */
                AstNode *length = owned(p, AST_SELECT, actual->span);
                if (!length) return false;
                length->as.select.base = application;
                length->as.select.field = text(p, "length", 6, actual->span);
                length->as.select.length = 6;
                length->as.select.field_span = actual->span;
                length->symbol = name->symbol;
                length->standard_argument = value;
                value = length;
            }
            Symbol *replacement = proxy(p, name->symbol, value);
            if (replacement && (p->preserve_enums || p->component_arguments)) {
                AstNode *argument = replacement->declaration;
                argument->argument_scope = supplied->scope;
                argument->allocation_argument = p->allocation && supplied != actual;
                argument->as.declaration.type = closed_module_domain(p->context, group->as.declaration.type, p->bindings) ?
                    group->as.declaration.type : copy(p, group->as.declaration.type, p->bindings);
                argument->as.declaration.names = name; /* Borrowed diagnostic identity. */
                argument->next = p->arguments;
                p->arguments = argument;
            }
            p->bindings = binding(p, name->symbol, replacement, p->bindings);
            if (p->failed) return false;
            actual = actual->next;
        }
    if (actual) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, actual->span, section,
                        "too many actual parameters for prototype '%s'", symbol->name);
        return false;
    }
    return true;
}

static Symbol *project(SemanticContext *context, AstNode *selection, bool array_index, bool parameter, bool component)
{
    Scope *outer = context->current;
    Projection p = {.context = context, .component_arguments = component,
        .preserve_arguments = component};
    p.scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!p.scope) return NULL;
    p.scope->parent = component ? selection->scope : context->predefined;
    AstNode *type = selection->as.select.base;
    AstNode *index = NULL;
    Symbol *result = NULL;
    size_t selections = 0;
    AstNodes applications = {0};
    while (type && !p.failed) {
        AstNode *domain = scalar_standard_domain_receiver(type);
        if (domain) { type = domain; continue; }
        AstNode *enumeration = semantic_enum_value_type_syntax(context, type);
        if (enumeration) { type = enumeration; continue; }
        if (parameter && type->kind == AST_SELECT && !strcmp(type->as.select.field, "ItsType")) {
            type = type->as.select.base;
            continue;
        }
        if (type->kind == AST_DEREFERENCE || (type->kind == AST_APPLY &&
            semantic_expression_type(context, type->as.apply.callee).kind == TYPE_COLLECTION &&
            !semantic_expression_type(context, type->as.apply.callee).denotes_type)) {
            AstNode *collection = type->kind == AST_DEREFERENCE ?
                semantic_pointer_collection(semantic_expression_type(context, type->as.dereference.operand)) : type->as.apply.callee;
            AstNode *shape = semantic_component_shape(context, collection);
            if (parameter) p.preserve_enums = true;
            type = shape && shape->kind == AST_COLLECTION_TYPE ? shape->as.type_form.element : NULL;
            continue;
        }

        if (component && !p.arguments && type->kind == AST_SELECT &&
            type->symbol && type->symbol->standard == STANDARD_COMPONENT)
            p.arguments = type->type_arguments;
        if (type->kind == AST_APPLY) {
            Symbol *callee = type->as.apply.callee->symbol;
            if (callee && callee->kind == SYMBOL_CONVERTER) {
                type = callee->declaration->as.converter.target_type;
                continue;
            }
            if (!callee || (callee->kind != SYMBOL_TYPE && callee->kind != SYMBOL_FUNCTION)) {
                selections++;
                type = type->as.apply.callee;
                continue;
            }
            if (callee->kind == SYMBOL_FUNCTION) {
                AstNode *result_type = callee->declaration->as.declaration.result;
                type = result_type ? result_type->as.declaration.type : NULL;
                continue;
            }
        }
        if (type->kind == AST_ARRAY_TYPE && selections) {
            selections--;
            type = type->as.type_form.element;
            continue;
        }
        if ((array_index || component) && type->kind == AST_ARRAY_TYPE) {
            if (component && !p.arguments) p.arguments = type->type_arguments;
            index = copy(&p, component ? type->as.type_form.element : type->as.type_form.index, p.bindings);
            break;
        }
        if (!array_index && !parameter && !component && (type->kind == AST_RANGE || type->kind == AST_ENUMERATION)) {
            AstNode *bound;
            bool first = !strcmp(selection->as.select.field, "first");
            if (type->kind == AST_RANGE)
                bound = first ? type->as.range.lower : type->as.range.upper;
            else {
                bound = type->as.enumeration.values;
                if (!first) while (bound && bound->next) bound = bound->next;
            }
            index = copy(&p, bound, p.bindings);
            break;
        }
        AstNode *application = type->kind == AST_APPLY ? type : NULL;
        AstNode *name = application ? type->as.apply.callee : type;
        Symbol *symbol = (name->kind == AST_NAME || name->kind == AST_SELECT) ? name->symbol : NULL;
        if (!symbol) break;
        AstNode *decl = symbol->definition ? symbol->definition : symbol->declaration;
        if (!decl) break;
        if (symbol->kind == SYMBOL_TYPE) {
            bool cycle = false;
            for (Path *path = p.path; path; path = path->next)
                if (path->symbol == symbol) cycle = true;
            if (cycle) break;
            Path *path = malloc(sizeof(*path));
            if (!path) { memory_error(&p, type->span); break; }
            *path = (Path){symbol, p.path};
            p.path = path;
            if (symbol->declaration->as.declaration.parameters) {
                if (!application) break;
                if (parameter) {
                    /* Missing members must not create fresh proxy ASTs on
                     * every instantiation pass. Bind only after finding the
                     * requested formal, retaining outer alias applications. */
                    if (!ast_nodes_push(&applications, application)) {
                        memory_error(&p, application->span); break;
                    }
                    bool found = false;
                    for (AstNode *group = symbol->declaration->as.declaration.parameters->as.list.items;
                         group && !found; group = group->next)
                        for (AstNode *name = group->as.declaration.names; name; name = name->next)
                            if (!strcmp(name->as.text.data, selection->as.select.field)) found = true;
                    if (!found) { type = decl->as.declaration.type; continue; }
                    bool bound = true;
                    for (size_t i = 0; i < applications.count && bound; i++) {
                        AstNode *call = applications.items[i];
                        bound = bind(&p, call, call->as.apply.callee->symbol);
                    }
                    if (!bound) break;
                    for (Binding *entry = p.bindings; entry; entry = entry->next)
                        if (!strcmp(entry->formal->name, selection->as.select.field)) { result = entry->replacement; break; }
                    if (result) {
                        AstNode *actual = result->declaration->as.declaration.value;
                        if (actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "any")) result = NULL;
                        else finish_copies(&p);
                        break;
                    }
                } else if (!bind(&p, application, symbol)) break;
            } else if (application) break;
            type = decl->as.declaration.type;
        } else if (!application && symbol->kind == SYMBOL_FUNCTION && decl->kind == AST_FUNCTION_DECL) {
            AstNode *result_type = symbol->declaration->as.declaration.result;
            type = result_type ? result_type->as.declaration.type : NULL;
        } else if (!application && (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL ||
                                    decl->kind == AST_PARAMETER || decl->kind == AST_RESULT))
            type = decl->as.declaration.type ? decl->as.declaration.type : decl->as.declaration.value;
        else if (!application && (decl->kind == AST_BINDING || decl->kind == AST_DISCRIMINANT))
            type = decl->type_instance ? decl->type_instance : decl->as.binding.value;
        else break;
    }
    if (index && !p.failed) {
        finish_copies(&p);
        if (!p.failed && !p.deferred) {
            /* A copied endpoint can already define first or last. Keep the
             * exposed scalar member separate from its receiver's bindings. */
            if (!array_index && !component) {
                Scope *receiver = p.scope;
                Scope *wrapper = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
                if (!wrapper) p.failed = true;
                else { wrapper->parent = receiver; p.scope = wrapper; }
            }
            AstNode *decl = owned(&p, (array_index || component) ? AST_TYPE_DECL : AST_CONST_DECL, selection->span);
            const char *name = component ? "@ComponentType" : array_index ? "@IndexType" : selection->as.select.field;
            Token token = {.kind = TOKEN_IDENTIFIER, .text = name, .length = strlen(name), .span = selection->span};
            AstNode *identifier = decl ? owned(&p, AST_NAME, selection->span) : NULL;
            result = identifier ? semantic_declare(context, &token,
                (array_index || component) ? SYMBOL_TYPE : SYMBOL_CONSTANT) : NULL;
            if (result) {
                identifier->as.text.data = text(&p, name, strlen(name), selection->span);
                identifier->as.text.length = strlen(name);
                identifier->symbol = result;
                decl->as.declaration.names = identifier;
                result->standard = STANDARD_COMPONENT;
                result->declaration = result->definition = decl;
                if (array_index || component) decl->as.declaration.type = index;
                else decl->as.declaration.value = index;
                if (component) selection->type_arguments = p.arguments;
                decl->symbol = result;
                p.scope->owner = decl;
            }
        }
    }
    while (p.allocated_bindings) {
        Binding *next = p.allocated_bindings->next_allocated;
        free(p.allocated_bindings); p.allocated_bindings = next;
    }
    while (p.scopes) { ScopeCopy *next = p.scopes->next; free(p.scopes); p.scopes = next; }
    while (p.copies) { Copy *next = p.copies->next; free(p.copies); p.copies = next; }
    while (p.path) { Path *next = p.path->next; free(p.path); p.path = next; }
    ast_nodes_dispose(&applications);
    context->current = outer;
    return result;
}

static bool manifest_arguments(Projection *p)
{
    for (AstNode *a = p->arguments; a; a = a->next) {
        AstNode *value = a->as.declaration.value;
        if (constant_classify(value, &p->context->diagnostics) != CONSTANT_CLASS_MANIFEST) return false;
        ConstantValue fixed = constant_evaluate(value, &p->context->diagnostics);
        if (fixed.kind == CONSTANT_UNKNOWN || fixed.kind == CONSTANT_ERROR) return false;
    }
    return true;
}

static bool same_arguments(Projection *p, AstNode *a, AstNode *b)
{
    for (; a && b; a = a->next, b = b->next) {
        int order;
        if (a->as.declaration.names->symbol != b->as.declaration.names->symbol ||
            !constant_compare(constant_evaluate(a->as.declaration.value, &p->context->diagnostics),
                constant_evaluate(b->as.declaration.value, &p->context->diagnostics), &order) || order) return false;
    }
    return !a && !b;
}

/* A fixed binding is reusable within one lexical application scope. Equal
 * runtime values of different bindings do not establish the same context. */
static bool same_module_argument(Projection *p, AstNode *a, AstNode *b)
{
    Symbol *left = a->kind == AST_NAME ? a->symbol : NULL;
    Symbol *right = b->kind == AST_NAME ? b->symbol : NULL;
    while (left && left->constant_origin) left = left->constant_origin;
    while (right && right->constant_origin) right = right->constant_origin;
    if (left && left == right && (left->kind == SYMBOL_CONSTANT ||
        (left->kind == SYMBOL_PARAMETER && !semantic_symbol_is_variable(left)))) return true;
    int order;
    return constant_classify(a, &p->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
        constant_classify(b, &p->context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
        constant_compare(constant_evaluate(a, &p->context->diagnostics),
            constant_evaluate(b, &p->context->diagnostics), &order) && !order;
}

static bool same_module_arguments(Projection *p, AstNode *a, AstNode *b)
{
    for (; a && b; a = a->next, b = b->next)
        if (a->as.declaration.names->symbol != b->as.declaration.names->symbol ||
            !same_module_argument(p, a->as.declaration.value, b->as.declaration.value)) return false;
    return !a && !b;
}

static Scope *module_application_scope(AstNode *application)
{
    Scope *scope = application->scope;
    if (scope && scope->kind == SCOPE_PROTOTYPE && closed_module_arguments(application, NULL))
        scope = scope->parent;
    return scope;
}

static Scope *module_expansion_scope(Projection *p, AstNode *source, AstNode *application)
{
    Scope *prototype = source->scope ? source->scope->parent : NULL;
    Scope *definition = prototype ? prototype->parent : NULL;
    if (definition && (definition->kind == SCOPE_GLOBAL || definition->kind == SCOPE_UNIT) &&
        manifest_arguments(p)) return NULL;
    return module_application_scope(application);
}

/* Sharing an executable namespace must not share definition-time effects or
 * an instance-selected environment. Fixed arguments share only within their
 * lexical scope; each execution still constructs its own saved context. */
static bool shareable_module(Projection *p, AstNode *source, AstNode *result,
                             AstNode *application, bool selected)
{
    Scope *prototype = source->scope ? source->scope->parent : NULL;
    if (selected || !prototype || prototype->kind != SCOPE_PROTOTYPE ||
        semantic_checking_enabled(application->scope) != semantic_checking_enabled(prototype)) return false;
    for (AstNode *a = p->arguments; a; a = a->next)
        if (!same_module_argument(p, a->as.declaration.value, a->as.declaration.value)) return false;
    for (Scope *scope = module_application_scope(application); scope; scope = scope->parent)
        if (scope->kind == SCOPE_PROTOTYPE) return false;
    for (AstNode *pre = result->type_preconditions; pre; pre = pre->next) {
        if (!pre->as.assertion.condition) continue;
        ConstantValue value = constant_evaluate(pre->as.assertion.condition, &p->context->diagnostics);
        if (value.kind != CONSTANT_BOOLEAN || !value.boolean) return false;
    }
    AstNodes nodes = {0};
    if (!ast_nodes_push(&nodes, result)) { memory_error(p, result->span); return false; }
    bool shareable = true;
    while (nodes.count && shareable && !p->failed) {
        AstNode *n = nodes.items[--nodes.count];
        if (!ast_nodes_push(&nodes, n->next)) { memory_error(p, n->span); break; }
        if (n->kind == AST_PROCEDURE_DECL || n->kind == AST_FUNCTION_DECL ||
            n->kind == AST_CONVERTER_DECL || n->kind == AST_INITIAL_ACTION ||
            n->kind == AST_FINAL_ACTION || n->kind == AST_INVARIANT) continue;
        if ((n->kind == AST_TYPE_DECL && n->as.declaration.parameters) || n->kind == AST_APPLY) {
            shareable = false; break;
        }
        if (n->kind == AST_CONST_DECL) {
            AstNode *value = n->as.declaration.value;
            ConstantValue fixed = constant_evaluate(value, &p->context->diagnostics);
            if (constant_classify(value, &p->context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
                fixed.kind == CONSTANT_UNKNOWN || fixed.kind == CONSTANT_ERROR) { shareable = false; break; }
        }
        /* Variable initialization belongs to each instance. Only its type
         * contributes to the namespace whose representation is shared. */
        if (n->kind == AST_VAR_DECL) {
            if (!ast_nodes_push(&nodes, n->as.declaration.type)) memory_error(p, n->span);
        } else if (!ast_nodes_push_compilation_children(&nodes, n)) memory_error(p, n->span);
    }
    ast_nodes_dispose(&nodes);
    return shareable && !p->failed;
}

/* A selected alias may invoke a routine through a parameterized module type.
 * Such a receiver needs its own application scope rather than the template's. */
static bool applied_type_receiver(AstNode *node)
{
    while (node) {
        if (node->kind == AST_APPLY) {
            if (node->as.apply.callee->symbol && node->as.apply.callee->symbol->kind == SYMBOL_TYPE) return true;
            node = node->as.apply.callee;
        } else if (node->kind == AST_SELECT) node = node->as.select.base;
        else break;
    }
    return false;
}

/* Factory results must expose members of the rebound routine's result,
 * including calls through stored type components and selected namespaces. */
static bool function_receiver(Projection *p, AstNode *node)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node)) {
        if (node->symbol && node->symbol->kind == SYMBOL_FUNCTION) {
            if (p->preserve_arguments && node->kind == AST_NAME) return true;
            if (node->kind == AST_SELECT && semantic_expression_type(p->context, node->as.select.base).denotes_type) {
                AstNode *owner = semantic_component_shape(p->context, node->as.select.base);
                if (owner && owner->kind == AST_MODULE_TYPE && owner->type_template) return true;
            }
        }
        if (node->kind == AST_APPLY) node = node->as.apply.callee;
        else if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_NAME && node->symbol && node->symbol->kind == SYMBOL_CONSTANT &&
            node->symbol->declaration && node->symbol->declaration->kind == AST_CONST_DECL &&
            !node->symbol->declaration->as.declaration.type)
            node = node->symbol->declaration->as.declaration.value;
        else break;
    }
    return false;
}

static AstNode *instance_application(SemanticContext *context, AstNode *n, bool eager);

/* Rebind a copied namespace path from its outermost qualifier inward.
 * Each application must see the member of its newly bound parent namespace. */
static bool bind_namespace_path(Projection *p, AstNode *member)
{
    AstNodes path = {0};
    for (AstNode *node = member; node && (node->kind == AST_SELECT || node->kind == AST_APPLY);) {
        if (!ast_nodes_push(&path, node)) { memory_error(p, node->span); break; }
        node = node->kind == AST_SELECT ? node->as.select.base : node->as.apply.callee;
    }
    bool bound = !p->failed;
    while (path.count && bound) {
        AstNode *node = path.items[--path.count];
        if (node->kind == AST_APPLY) {
            node->projected_receiver = true;
            /* Keep a module's scope stable while its dynamic members bind. */
            (void)instance_application(p->context, node, true);
            continue;
        }
        AstNode *owner = semantic_component_shape(p->context, node->as.select.base);
        Symbol *symbol = owner && owner->kind == AST_MODULE_TYPE ?
            (Symbol *)scope_find_local(owner->scope, node->as.select.field, node->as.select.length) : NULL;
        if (owner && owner->kind == AST_ARRAY_TYPE && !strcmp(node->as.select.field, "ComponentType")) {
            /* Reuse the bound result element, not the template component's
             * copied namespace or its original argument recipes. */
            symbol = semantic_project_array_component(p->context, node);
        }
        if (!symbol) { bound = false; break; }
        node->symbol = symbol;
        node->member_checked = true;
    }
    ast_nodes_dispose(&path);
    return bound;
}

static AstNode *bound_namespace_type(Projection *p, AstNode *type)
{
    AstNode *projected = copy(p, type, p->bindings);
    finish_copies(p);
    AstNode *member = projected && projected->kind == AST_APPLY ? projected->as.apply.callee : projected;
    if (!member || !bind_namespace_path(p, member)) return type;
    if (projected->kind == AST_APPLY || projected->kind == AST_SELECT) projected->projected_receiver = true;
    p->preserve_arguments = true;
    return projected;
}

static AstNode *instantiate(SemanticContext *context, AstNode *application,
                             bool eager, bool *deferred, bool *lazy, AstNode *allocation)
{
    /* Do not allocate a failed projection while an alias still waits for a
     * selected component. The member pass will make it retryable. */
    AstNode *pending = application;
    NodeChain pending_chain = {0};
    while (node_chain_visit(&pending_chain, pending)) {
        AstNode *name = pending->kind == AST_APPLY ? pending->as.apply.callee : pending;
        if (name->kind != AST_NAME && name->kind != AST_SELECT) break;
        if (!name->symbol) { *deferred = true; return NULL; }
        Symbol *symbol = name->symbol;
        if (symbol->kind != SYMBOL_TYPE) break;
        AstNode *decl = symbol->definition ? symbol->definition : symbol->declaration;
        pending = decl && decl->kind == AST_TYPE_DECL ? decl->as.declaration.type : NULL;
    }
    Scope *outer = context->current;
    Projection p = {.context = context, .preserve_enums = true,
        .preserve_arguments = application->projected_receiver};
    p.allocation = allocation;
    p.allocation_arguments = allocation && allocation->as.apply.arguments ? allocation->as.apply.arguments->next : NULL;
    p.scope = semantic_push_scope(context, SCOPE_BLOCK, application->span);
    if (!p.scope) return NULL;
    p.scope->parent = allocation ? allocation->scope : application->scope;
    AstNode *type = application, *result = NULL;
    AstNode *definition = application->kind == AST_SELECT ? application : NULL;
    AstNode *callee = application->kind == AST_APPLY ? application->as.apply.callee : application;
    if (!application->projected_receiver && callee->kind == AST_SELECT && function_receiver(&p, callee->as.select.base))
        type = bound_namespace_type(&p, type);
    AstNodes preconditions = {0};
    bool cache_record = false, shared = false, selected = false;
    while (type && !p.failed) {
        bool primitive = (type->kind == AST_SYMBOL && type->scope == context->predefined) ||
            (type->kind == AST_NAME && type->symbol && type->symbol->scope == context->predefined &&
             type->symbol->kind == SYMBOL_TYPE && !type->symbol->declaration);
        if (type->kind == AST_ARRAY_TYPE || type->kind == AST_RANGE || type->kind == AST_ENUMERATION ||
            type->kind == AST_RECORD_TYPE || type->kind == AST_MODULE_TYPE || type->kind == AST_SET_TYPE ||
            type->kind == AST_POINTER_TYPE || type->kind == AST_COLLECTION_TYPE || primitive) {
            /* Recursive prototype graphs remain lazy until their storage or
             * selected components are needed. Do not expand them forever. */
            bool recursive = false;
            if (type->kind == AST_RECORD_TYPE || type->kind == AST_MODULE_TYPE)
                for (Scope *scope = application->scope; scope; scope = scope->parent)
                    if (scope->owner == type ||
                        (scope->owner && scope->owner->type_template == type)) recursive = true;
            if (recursive) break;
            if (type->kind == AST_RECORD_TYPE) {
                finish_copies(&p);
                if (p.failed || p.deferred) break;
                cache_record = !allocation && manifest_arguments(&p);
                bool projected = false;
                for (Scope *scope = application->scope; scope; scope = scope->parent)
                    if (scope->owner && scope->owner->type_template) projected = true;
                if (eager && !cache_record && projected) { *lazy = true; break; }
                if (cache_record)
                    for (TypeExpansion *r = context->record_expansions; r; r = r->next)
                        if (r->source == type && same_arguments(&p, r->arguments, p.arguments)) {
                            result = r->instance; shared = true; break;
                        }
                if (shared) break;
            }
            result = copy(&p, type, p.bindings);
            if (result && result->kind == AST_SYMBOL) result->scope = context->predefined;
            break;
        }
        AstNode *applied = type->kind == AST_APPLY ? type : NULL;
        AstNode *name = applied ? applied->as.apply.callee : type;
        selected |= name->kind == AST_SELECT;
        Symbol *symbol = (name->kind == AST_NAME || name->kind == AST_SELECT) ? name->symbol : NULL;
        if (!symbol || symbol->kind != SYMBOL_TYPE) break;
        AstNode *decl = symbol->definition ? symbol->definition : symbol->declaration;
        if (!decl || decl->kind != AST_TYPE_DECL) break;
        bool cycle = false;
        for (Path *path = p.path; path; path = path->next)
            if (path->symbol == symbol) cycle = true;
        if (cycle) break;
        Path *path = malloc(sizeof(*path));
        if (!path) { memory_error(&p, type->span); break; }
        *path = (Path){symbol, p.path};
        p.path = path;
        if (symbol->declaration->as.declaration.parameters) {
            if (!applied || !bind(&p, applied, symbol)) break;
        } else if (applied) break;
        for (AstNode *condition = decl->type_preconditions; condition; condition = condition->next) {
            AstNode *pre = copy(&p, condition, p.bindings);
            if (pre) { pre->next = NULL; pre->argument_scope = condition->scope; }
            if (pre && !ast_nodes_push(&preconditions, pre)) memory_error(&p, pre->span);
        }
        type = decl->as.declaration.type;
        AstNode *selected_name = type && type->kind == AST_APPLY ? type->as.apply.callee : type;
        if (!definition && selected_name && selected_name->kind == AST_SELECT &&
            (applied_type_receiver(selected_name->as.select.base) ||
             (semantic_expression_type(context, selected_name->as.select.base).denotes_type &&
              function_receiver(&p, selected_name->as.select.base))))
            definition = copy(&p, selected_name, p.bindings);
        /* Bind the inner prototype in its substituted type namespace. Using
         * the template's body would retain another application's constants. */
        if (selected_name && selected_name->kind == AST_SELECT &&
            ((applied_type_receiver(selected_name->as.select.base) &&
              semantic_expression_type(context, selected_name->as.select.base).denotes_type) ||
             function_receiver(&p, selected_name->as.select.base))) {
            type = bound_namespace_type(&p, type);
        }
    }
    if (allocation && p.allocation_arguments && !p.failed) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, p.allocation_arguments->span, REPORT_POINTER_COLLECTION_TYPES,
            "New has too many actual parameters for the collection object type");
        p.failed = true;
    }
    if (result && result->kind == AST_MODULE_TYPE) result->type_definition = definition;
    if (result && !p.failed) finish_copies(&p);
    /* Rebind the copied path after its type applications have been expanded. */
    for (AstNode *node = definition; node;) {
        if (node->kind == AST_SELECT) {
            node->symbol = NULL; node->member_checked = false;
            node = node->as.select.base;
        } else if (node->kind == AST_APPLY) {
            node->projected_receiver = true;
            node = node->as.apply.callee;
        } else break;
    }
    /* Expose copied module scopes to the member pass, including allocation
     * scopes. Discarding their pending bodies would recreate the same
     * unresolved selections on every instantiation pass. */
    bool pending_body = (eager || allocation) && result && result->kind == AST_MODULE_TYPE;
    if (p.failed || (p.deferred && !pending_body)) result = NULL;
    *deferred = p.deferred && !result;
    if (result) {
        if (!allocation) application->type_arguments = p.arguments;
        else allocation->type_arguments = p.arguments;
        bool unknown_arguments = false;
        for (AstNode *argument = p.arguments; argument; argument = argument->next)
            unknown_arguments |= argument->as.declaration.value->kind == AST_ACTUAL &&
                !strcmp(argument->as.declaration.value->as.text.data, "unknown");
        if ((allocation || unknown_arguments) && result->kind != AST_ENUMERATION)
            result->type_arguments = p.arguments;
        if (result->kind == AST_MODULE_TYPE || result->kind == AST_POINTER_TYPE || result->kind == AST_COLLECTION_TYPE) {
            result->type_arguments = p.arguments;
        }
        /* Record shapes may be shared by manifest applications. Checks
         * belong to the written application, never to that shared shape. */
        AstNode **tail = allocation || result->kind == AST_MODULE_TYPE ?
            &result->type_preconditions : &application->type_preconditions;
        for (size_t i = 0; i < preconditions.count; i++) {
            *tail = preconditions.items[i];
            tail = &(*tail)->next;
        }
        if (result->kind != AST_MODULE_TYPE)
            for (size_t i = 0; i < preconditions.count && !p.failed; i++) {
                AstNode *pre = preconditions.items[i];
                if (!pre->as.assertion.condition ||
                    constant_classify(pre->as.assertion.condition, &context->diagnostics) != CONSTANT_CLASS_MANIFEST) continue;
                ConstantValue value = constant_evaluate(pre->as.assertion.condition, &context->diagnostics);
                if (value.kind == CONSTANT_BOOLEAN && !value.boolean) {
                    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, pre->span,
                        "type precondition is false");
                    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, allocation ? allocation->span : application->span,
                        "while checking this prototype application");
                    p.failed = true;
                }
            }
    }
    if (result && cache_record && !shared) {
        TypeExpansion *entry = malloc(sizeof(*entry));
        if (!entry) { memory_error(&p, application->span); result = NULL; }
        else {
            *entry = (TypeExpansion){.source = type, .arguments = p.arguments,
                .instance = result, .next = context->record_expansions};
            context->record_expansions = entry;
        }
    }
    if (result && !allocation && !p.failed && result->kind == AST_MODULE_TYPE &&
        shareable_module(&p, type, result, application, selected)) {
        Scope *application_scope = module_expansion_scope(&p, type, application);
        TypeExpansion *entry = context->module_expansions;
        while (entry && (entry->source != type || entry->application_scope != application_scope ||
            !same_module_arguments(&p, entry->arguments, p.arguments))) entry = entry->next;
        if (entry) result = entry->instance;
        else {
            entry = malloc(sizeof(*entry));
            if (!entry) { memory_error(&p, application->span); result = NULL; }
            else {
                *entry = (TypeExpansion){.source = type, .arguments = p.arguments,
                    .instance = result, .next = context->module_expansions,
                    .application_scope = application_scope};
                context->module_expansions = entry;
            }
        }
    }
    if (p.failed) result = NULL;
    ast_nodes_dispose(&preconditions);
    while (p.allocated_bindings) {
        Binding *next = p.allocated_bindings->next_allocated;
        free(p.allocated_bindings); p.allocated_bindings = next;
    }
    while (p.scopes) { ScopeCopy *next = p.scopes->next; free(p.scopes); p.scopes = next; }
    while (p.copies) { Copy *next = p.copies->next; free(p.copies); p.copies = next; }
    while (p.path) { Path *next = p.path->next; free(p.path); p.path = next; }
    context->current = outer;
    return result;
}

static AstNode *instance_application(SemanticContext *context, AstNode *n, bool eager)
{
    if (n->flags & AST_FLAG_ANNOTATION) return NULL;
    if ((n->kind != AST_APPLY && n->kind != AST_SELECT) || n->type_instance_checked) return n->type_instance;
    if (eager && n->type_instance_lazy) return NULL;
    Symbol *symbol = n->kind == AST_APPLY ? n->as.apply.callee->symbol : n->symbol;
    if (n->kind == AST_SELECT) {
        if (n->projected_receiver || !symbol || symbol->kind != SYMBOL_TYPE || !symbol->declaration ||
            symbol->declaration->as.declaration.parameters ||
            !semantic_receiver_requires_snapshot(context, n->as.select.base)) return NULL;
        AstNode *shape = semantic_component_shape(context, symbol->declaration->as.declaration.type);
        if (!shape || shape->kind != AST_MODULE_TYPE) return NULL;
    }
    if (!symbol || symbol->kind != SYMBOL_TYPE) return NULL;
    if (symbol->standard == STANDARD_STRING &&
        (!n->as.apply.arguments || n->as.apply.arguments->next)) return NULL;
    n->type_instance_checked = true;
    bool deferred = false, lazy = false;
    n->type_instance = instantiate(context, n, eager, &deferred, &lazy, NULL);
    n->type_instance_lazy = lazy;
    if ((deferred || lazy) && !context->diagnostics.errors) n->type_instance_checked = false;
    n->expression_type_state = 0;
    return n->type_instance;
}

AstNode *semantic_instantiate_application(SemanticContext *context, AstNode *n)
{
    return instance_application(context, n, false);
}

static void instantiate_application(SemanticContext *context, AstNode *n)
{
    if (n->flags & AST_FLAG_ANNOTATION) return;
    (void)instance_application(context, n, true);
    if (n->kind != AST_APPLY || n->allocation_type || !n->as.apply.callee->symbol ||
        n->as.apply.callee->symbol->standard != STANDARD_COLLECTION_NEW) return;
    AstNode *collection = semantic_component_shape(context, n->as.apply.callee->standard_argument);
    AstNode *syntax = collection && collection->kind == AST_COLLECTION_TYPE ? collection->as.type_form.element : NULL;
    if (!syntax || syntax->kind != AST_APPLY) return;
    bool unknown = false;
    for (AstNode *arg = syntax->as.apply.arguments; arg; arg = arg->next)
        unknown |= arg->kind == AST_ACTUAL && !strcmp(arg->as.text.data, "unknown");
    if (!unknown) return;
    bool deferred = false, lazy = false;
    n->allocation_type = instantiate(context, syntax, false, &deferred, &lazy, n);
}

/* Types may have been queried before member binding and instantiation finish.
 * Refresh every cached dependent, including ranges and compound expressions;
 * refreshing only names leaves their enclosing expression types stale. */
static bool refresh_type_cache(AstNode *node, AstNodes *refresh)
{
    /* Literal values are intrinsic, not derived caches. In particular, a
     * synthetic nil literal has no source spelling to evaluate again. */
    if ((node->flags & AST_FLAG_ANNOTATION) || node->kind == AST_LITERAL) return true;
    if (node->expression_type_state == 2 && !ast_nodes_push(refresh, node)) return false;
    node->expression_type_state = 0;
    node->constant_state = node->constant_class_state = 0;
    return true;
}

/* Reachable projections include metadata kept behind substituted symbols.
 * The allocation list also contains abandoned attempts; it owns memory, not
 * executable work. Collect without semantic queries so the temporary visited
 * marks cannot be changed by a nested member-binding pass. */
static bool expansion_node(AstNodes *nodes, AstNode *node)
{
    if (!node || node->member_collected) return true;
    if (!ast_nodes_push(nodes, node)) return false;
    node->member_collected = true;
    return true;
}

static bool expansion_nodes(AstNode *program, AstNodes *nodes)
{
    nodes->count = 0;
    bool ok = expansion_node(nodes, program);
    for (size_t i = 0; ok && i < nodes->count; i++) {
        AstNode *node = nodes->items[i];
        ok = expansion_node(nodes, node->next) &&
            expansion_node(nodes, node->type_instance) &&
            expansion_node(nodes, node->type_definition) &&
            expansion_node(nodes, node->type_arguments) &&
            expansion_node(nodes, node->type_preconditions) &&
            expansion_node(nodes, node->standard_argument) &&
            expansion_node(nodes, node->allocation_type);
        if (ok && node->symbol && (node->symbol->standard == STANDARD_COMPONENT || standard_file_type(node->symbol->standard) ||
                node->symbol->standard == STANDARD_IO_STATUS_TYPE) &&
            node->symbol->declaration &&
            (node->symbol->declaration->kind == AST_CONST_DECL || node->symbol->declaration->kind == AST_TYPE_DECL))
            ok = expansion_node(nodes, node->symbol->declaration);
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t j = 0; ok && j < count; j++) ok = expansion_node(nodes, children[j]);
    }
    for (size_t i = 0; i < nodes->count; i++) nodes->items[i]->member_collected = false;
    return ok;
}

bool semantic_instantiate_types(SemanticContext *context)
{
    AstNodes nodes = {0}, refresh = {0};
    size_t members;
    bool changed;
    do {
        members = context->bound_members;
        changed = false;
        if (!semantic_bind_members(context, false)) break;
        if (!expansion_nodes(context->program, &nodes)) goto memory_error;
        for (size_t i = 0; i < nodes.count && !context->diagnostics.errors; i++) {
            AstNode *node = nodes.items[i];
            AstNode *instance = node->type_instance, *allocation = node->allocation_type;
            instantiate_application(context, node);
            changed |= instance != node->type_instance || allocation != node->allocation_type;
        }
    } while (!context->diagnostics.errors && (changed || members != context->bound_members));
    if (!context->diagnostics.errors) {
        if (!expansion_nodes(context->program, &nodes)) goto memory_error;
        for (size_t i = 0; i < nodes.count; i++)
            if (!refresh_type_cache(nodes.items[i], &refresh)) goto memory_error;
        for (size_t i = 0; i < refresh.count && !context->diagnostics.errors; i++)
            (void)semantic_expression_type(context, refresh.items[i]);
    }
    ast_nodes_dispose(&refresh);
    ast_nodes_dispose(&nodes);
    return context->diagnostics.errors == 0 && semantic_bind_members(context, false);
memory_error:
    ast_nodes_dispose(&refresh);
    ast_nodes_dispose(&nodes);
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, context->program->span,
                    "out of memory while instantiating type applications");
    return false;
}

Symbol *semantic_project_array_index(SemanticContext *context, AstNode *selection)
{
    return project(context, selection, true, false, false);
}

Symbol *semantic_project_scalar_member(SemanticContext *context, AstNode *selection)
{
    return project(context, selection, false, false, false);
}

Symbol *semantic_project_type_parameter(SemanticContext *context, AstNode *selection)
{
    return project(context, selection, false, true, false);
}

/* Value-derived component types retain their executable definition. Pure
 * type applications still need ordinary prototype substitution. */
static bool component_value_source(SemanticContext *context, AstNode *node)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node)) {
        ExpressionType type = semantic_expression_type(context, node);
        if (type.kind == TYPE_ARRAY && !type.denotes_type) return true;
        if (node->kind == AST_SELECT && (!strcmp(node->as.select.field, "ComponentType") ||
                                        !strcmp(node->as.select.field, "ItsType")))
            node = node->as.select.base;
        else if (node->kind == AST_APPLY && type.denotes_type) {
            AstNode *definition = node->type_instance ? node->type_instance->type_definition : NULL;
            node = definition ? definition : node->as.apply.callee;
        } else if ((node->kind == AST_NAME || node->kind == AST_SELECT) &&
                   node->symbol && node->symbol->kind == SYMBOL_TYPE) {
            AstNode *d = node->symbol->definition ? node->symbol->definition : node->symbol->declaration;
            node = d && d->kind == AST_TYPE_DECL ? d->as.declaration.type : NULL;
        } else break;
    }
    return false;
}

Symbol *semantic_project_array_component(SemanticContext *context, AstNode *selection)
{
    AstNode *array = semantic_component_shape(context, selection->as.select.base);
    AstNode *element = array && array->kind == AST_ARRAY_TYPE ?
        semantic_component_shape(context, array->as.type_form.element) : NULL;
    if (element && (element->kind == AST_MODULE_TYPE ||
                    ((element->kind == AST_ARRAY_TYPE || element->kind == AST_RECORD_TYPE) &&
                     component_value_source(context, selection->as.select.base))))
        return semantic_value_type(context, selection, array->as.type_form.element);
    return project(context, selection, false, false, true);
}
