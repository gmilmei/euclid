#include "semantic.h"
#include "scalar_standard.h"
#include "ast_nodes.h"
#include "type_access.h"
#include <stdlib.h>
#include <string.h>

typedef SemanticTypeView View;

typedef struct MemberPass {
    SemanticContext *context;
    AstNode **nodes;
    size_t count, capacity, symbols;
    bool failed, final;
} MemberPass;

static bool predefined_view(MemberPass *p, View view)
{
    if (view.identity && view.identity->standard != STANDARD_NONE) return true;
    for (Scope *scope = view.shape ? view.shape->scope : NULL; scope; scope = scope->parent)
        if (scope == p->context->predefined) return true;
    return false;
}

static DiagnosticReportSection export_report_section(MemberPass *p, View view)
{
    return view.shape && !predefined_view(p, view) ? REPORT_MODULE_EXPORTING : REPORT_NONE;
}

static bool within(Scope *scope, Scope *outer)
{
    for (; scope; scope = scope->parent) if (scope == outer) return true;
    return false;
}

static AstNode *export_item(AstNode *list, const char *name, size_t length)
{
    if (!list) return NULL;
    for (AstNode *item = list->as.list.items; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if ((target->kind == AST_NAME || target->kind == AST_SYMBOL) && target->as.text.length == length &&
            memcmp(target->as.text.data, name, length) == 0) return item;
    }
    return NULL;
}

static bool export_ranges(AstNode *list)
{
    if (!list) return false;
    for (AstNode *item = list->as.list.items; item; item = item->next)
        if (item->as.export.target->kind == AST_RANGE) return true;
    return false;
}

bool semantic_member_exported(MemberPolicy *policy, const char *name, size_t length)
{
    for (; policy; policy = policy->next)
        if (!export_item(policy->exports, name, length)) return false;
    return true;
}

static MemberPolicy *policy(MemberPass *p, MemberPolicy *previous, AstNode *exports,
                             SourceSpan span)
{
    for (MemberPolicy *entry = previous; entry; entry = entry->next)
        if (entry->exports == exports) return previous;
    MemberPolicy *entry = malloc(sizeof(*entry));
    if (!entry) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while tracking exported type visibility");
        p->failed = true;
        return previous;
    }
    *entry = (MemberPolicy){exports, previous, p->context->member_policies};
    p->context->member_policies = entry;
    return entry;
}

typedef enum DescribeContinuation {
    DESCRIBE_APPLICATION, DESCRIBE_POINTER, DESCRIBE_COLLECTION, DESCRIBE_DISCRIMINANT
} DescribeContinuation;

typedef struct DescribeFrame {
    struct DescribeFrame *parent;
    AstNode *node;
    View view;
    size_t steps;
    bool mode_set;
    DescribeContinuation continuation;
} DescribeFrame;

static View describe(MemberPass *p, AstNode *node)
{
    DescribeFrame *stack = NULL;
    View view = {0}, result = {0};
    bool mode_set = false;
    size_t steps = 0;
    AstNode *child = NULL;
    DescribeContinuation continuation = DESCRIBE_APPLICATION;
resume_walk:
    while (node && !p->failed) {
        AstNode *domain = scalar_standard_domain_receiver(node);
        if (domain) {
            if (!mode_set) { view.denotes_type = false; mode_set = true; }
            node = domain;
            continue;
        }
        AstNode *enumeration = semantic_enum_value_type_syntax(p->context, node);
        if (enumeration) {
            if (!mode_set) { view.denotes_type = false; mode_set = true; }
            node = enumeration;
            continue;
        }
        if (node->kind == AST_NAME || node->kind == AST_SELECT) {
            Symbol *symbol = node->symbol;
            if (!symbol) {
                view.pending = node->kind == AST_SELECT && !node->member_checked;
                result = view;
                goto complete;
            }
            if (++steps > p->symbols + 1) {
                view.cycle = true;
                result = view;
                goto complete;
            }
            if (!mode_set) { view.denotes_type = symbol->kind == SYMBOL_TYPE; mode_set = true; }
            if (node->kind == AST_SELECT) {
                for (MemberPolicy *entry = node->member_policy; entry; entry = entry->next)
                    view.policy = policy(p, view.policy, entry->exports, node->span);
                if (node->interface_scope) view.interface_scope = node->interface_scope;
            }
            AstNode *decl = symbol->definition ? symbol->definition : symbol->declaration;
            if (symbol->kind == SYMBOL_TYPE) {
                if (!view.identity) view.identity = symbol;
                if (view.interface_scope && symbol->scope == view.interface_scope &&
                    view.expanded_scope != view.interface_scope) {
                    AstNode *module = view.interface_scope->owner;
                    AstNode *item = export_item(module->as.type_form.exports,
                                                symbol->name, symbol->length);
                    view.policy = policy(p, view.policy,
                        item ? item->as.export.with : NULL, node->span);
                    /* Keep the public interface for member links, while
                     * expanding implementation aliases in their defining scope. */
                    view.expanded_scope = view.interface_scope;
                }
                if (!decl) {
                    view.shape = node; /* Predefined scalar type. */
                    result = view;
                    goto complete;
                }
                node = node->type_instance ? node->type_instance : decl->as.declaration.type;
            } else if (!decl) { result = view; goto complete; }
            else if (decl->kind == AST_MODULE_TYPE) node = decl; /* Module self. */
            else if (decl->kind == AST_CONVERTER_DECL) node = decl->as.converter.target_type;
            else if (decl->kind == AST_FUNCTION_DECL) {
                AstNode *signature = symbol->declaration;
                AstNode *result = signature->as.declaration.result;
                node = result ? result->as.declaration.type : NULL;
            } else if (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL ||
                       decl->kind == AST_PARAMETER || decl->kind == AST_RESULT)
                node = decl->as.declaration.type ? decl->as.declaration.type :
                    decl->as.declaration.value;
            else if (decl->kind == AST_DISCRIMINANT && decl->as.binding.arm) {
                child = decl->as.binding.value;
                continuation = DESCRIBE_DISCRIMINANT;
                goto descend;
resume_discriminant:;
                View source = result;
                if (source.pending || source.cycle) { result = source; goto complete; }
                AstNode *binding = node->symbol->definition ? node->symbol->definition : node->symbol->declaration;
                node = semantic_discriminant_type(p->context, binding);
                if (!node) { result = (View){.pending = true}; goto complete; }
                /* Narrowing changes the shape, never the public interface. */
                for (MemberPolicy *entry = source.policy; entry; entry = entry->next)
                    view.policy = policy(p, view.policy, entry->exports, node->span);
                if (!view.identity) view.identity = source.identity;
                if (!view.interface_scope) view.interface_scope = source.interface_scope;
                if (!view.expanded_scope) view.expanded_scope = source.expanded_scope;
            } else if (decl->kind == AST_BINDING || decl->kind == AST_DISCRIMINANT)
                node = decl->as.binding.value;
            else { result = view; goto complete; }
            continue;
        }
        if (node->kind == AST_APPLY) {
            child = node->as.apply.callee;
            continuation = DESCRIBE_APPLICATION;
            goto descend;
resume_application:;
            View callee = result;
            for (MemberPolicy *entry = view.policy; entry; entry = entry->next)
                callee.policy = policy(p, callee.policy, entry->exports, node->span);
            if (!callee.interface_scope) {
                callee.interface_scope = view.interface_scope;
                callee.expanded_scope = view.expanded_scope;
            }
            if (view.interface_scope && callee.identity &&
                callee.identity->scope == view.interface_scope &&
                view.expanded_scope != view.interface_scope) {
                AstNode *item = export_item(view.interface_scope->owner->as.type_form.exports,
                    callee.identity->name, callee.identity->length);
                callee.policy = policy(p, callee.policy,
                    item ? item->as.export.with : NULL, node->span);
            }
            if (!callee.shape) { result = callee; goto complete; }
            AstNode *called = node->as.apply.callee;
            if (called->symbol && (called->symbol->kind == SYMBOL_FUNCTION || called->symbol->kind == SYMBOL_CONVERTER)) { result = callee; goto complete; }
            if (callee.denotes_type) {
                /* String has predefined members tied to its generic shape. */
                if ((callee.shape->kind == AST_ARRAY_TYPE &&
                     !semantic_string_member(p->context, callee.shape, "length")) ||
                    callee.shape->kind == AST_RECORD_TYPE || callee.shape->kind == AST_MODULE_TYPE ||
                    ((callee.shape->kind == AST_SET_TYPE || callee.shape->kind == AST_COLLECTION_TYPE) && called->symbol &&
                     called->symbol->kind == SYMBOL_TYPE && called->symbol->declaration &&
                     called->symbol->declaration->as.declaration.parameters)) {
                    AstNode *instance = semantic_instantiate_application(p->context, node);
                    if (instance) callee.shape = instance;
                    else if (!node->type_instance_checked) { result = (View){.pending = true}; goto complete; }
                }
                if (callee.shape->kind == AST_SET_TYPE && !node->type_instance) callee.denotes_type = false;
                if (mode_set) callee.denotes_type = view.denotes_type;
                result = callee;
                goto complete; /* Prototype applications retain their shape. */
            }
            if (callee.shape->kind == AST_ARRAY_TYPE ||
                callee.shape->kind == AST_COLLECTION_TYPE) {
                MemberPolicy *component = NULL;
                for (MemberPolicy *entry = callee.policy; entry; entry = entry->next) {
                    if (!export_item(entry->exports, "IndexType", 9)) { result = (View){0}; goto complete; }
                    AstNode *item = export_item(entry->exports, "ComponentType", 13);
                    component = policy(p, component, item ? item->as.export.with : NULL, node->span);
                }
                node = callee.shape->as.type_form.element;
                view.policy = component;
                view.interface_scope = NULL; /* ComponentType supplies the element interface. */
                mode_set = true;
                continue;
            }
            result = callee;
            goto complete; /* A function designator already describes its result. */
        }
        if (node->kind == AST_DEREFERENCE) {
            child = node->as.dereference.operand;
            continuation = DESCRIBE_POINTER;
            goto descend;
resume_pointer:;
            View pointer = result;
            if (!pointer.shape) { result = pointer; goto complete; }
            for (MemberPolicy *entry = pointer.policy; entry; entry = entry->next)
                if (!export_item(entry->exports, "^", 1)) {
                    diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                        export_report_section(p, pointer),
                        "pointer dereference is not exported through this type");
                    result = (View){0};
                    goto complete;
                }
            if (pointer.shape->kind != AST_POINTER_TYPE) { result = (View){0}; goto complete; }
            child = pointer.shape->as.type_form.element;
            continuation = DESCRIBE_COLLECTION;
            goto descend;
resume_collection:;
            View collection = result;
            if (!collection.shape || collection.shape->kind != AST_COLLECTION_TYPE) {
                result = collection.shape ? (View){0} : collection;
                goto complete;
            }
            node = collection.shape->as.type_form.element;
            view.policy = collection.policy;
            view.interface_scope = collection.interface_scope;
            mode_set = true;
            continue;
        }
        if (node->kind == AST_RECORD_TYPE || node->kind == AST_MODULE_TYPE ||
            node->kind == AST_ENUMERATION || node->kind == AST_ARRAY_TYPE ||
            node->kind == AST_COLLECTION_TYPE || node->kind == AST_POINTER_TYPE ||
            node->kind == AST_SET_TYPE || node->kind == AST_RANGE || node->kind == AST_SYMBOL) {
            view.shape = node;
            result = view;
            goto complete;
        }
        if (node->kind == AST_LITERAL && node->as.literal.kind == TOKEN_STRING) {
            Symbol *string = (Symbol *)scope_find_local(p->context->predefined, "String", 6);
            if (string) {
                view.identity = string;
                view.shape = string->definition->as.declaration.type;
            }
            result = view;
            goto complete;
        }
        result = view;
        goto complete;
    }
    result = view;
    goto complete;
complete:
    if (!stack) return result;
    DescribeFrame *frame = stack;
    stack = frame->parent;
    node = frame->node;
    view = frame->view;
    steps = frame->steps;
    mode_set = frame->mode_set;
    continuation = frame->continuation;
    free(frame);
    switch (continuation) {
    case DESCRIBE_APPLICATION: goto resume_application;
    case DESCRIBE_POINTER: goto resume_pointer;
    case DESCRIBE_COLLECTION: goto resume_collection;
    case DESCRIBE_DISCRIMINANT: goto resume_discriminant;
    }

descend:
    /* Only ancestors are active: shared sibling type syntax is legal. */
    for (frame = stack; frame; frame = frame->parent)
        if (frame->node == child) {
            result = (View){.cycle = true};
            goto complete;
        }
    if (child == node) {
        result = (View){.cycle = true};
        goto complete;
    }
    frame = malloc(sizeof(*frame));
    if (!frame) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
            "out of memory while resolving a member view");
        p->failed = true;
        while (stack) {
            frame = stack;
            stack = frame->parent;
            free(frame);
        }
        return (View){0};
    }
    *frame = (DescribeFrame){stack, node, view, steps, mode_set, continuation};
    stack = frame;
    node = child;
    view = (View){0};
    steps = 0;
    mode_set = false;
    goto resume_walk;
}

static Symbol *find_member(MemberPass *p, View view, const char *name, size_t length,
                            bool *ambiguous)
{
    AstNode *shape = view.shape;
    if ((shape->kind == AST_NAME || shape->kind == AST_SYMBOL) &&
        semantic_expression_type(p->context, shape).kind == TYPE_BOOLEAN &&
        (!strcmp(name, "false") || !strcmp(name, "true")))
        return (Symbol *)scope_find_local(p->context->predefined, name, length);
    Symbol *standard = semantic_string_member(p->context, shape, name);
    if (standard) return standard;
    if (shape->kind == AST_ENUMERATION) {
        for (AstNode *value = shape->as.enumeration.values; value; value = value->next)
            if (value->as.text.length == length &&
                memcmp(value->as.text.data, name, length) == 0) return value->symbol;
        return semantic_scalar_member(p->context, shape, name);
    }
    if (shape->kind == AST_RANGE) return semantic_scalar_member(p->context, shape, name);
    if (shape->kind != AST_MODULE_TYPE && shape->kind != AST_RECORD_TYPE) return NULL;
    Symbol *symbol = (Symbol *)scope_find_local(shape->scope, name, length);
    if (symbol) return symbol;
    if (shape->type_arguments && shape->scope->parent)
        for (Symbol *parameter = shape->scope->parent->symbols; parameter; parameter = parameter->next) {
            AstNode *decl = parameter->declaration;
            if (parameter->length != length || memcmp(parameter->name, name, length) ||
                !decl || decl->kind != AST_CONST_DECL || !decl->as.declaration.names) continue;
            AstNode *actual = semantic_actual_marker(decl->as.declaration.value);
            if (actual && actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "any")) return NULL;
            return parameter;
        }
    if (shape->kind == AST_MODULE_TYPE) return NULL;
    for (AstNode *member = shape->as.type_form.members; member; member = member->next) {
        if (member->kind != AST_VARIANT) continue;
        ConstantValue tag;
        AstNode *arm = semantic_known_variant_arm(p->context, member, &tag);
        Symbol *tag_symbol = member->as.variant.tag->symbol;
        AstNode *actual = tag_symbol && tag_symbol->declaration && tag_symbol->declaration->kind == AST_CONST_DECL ?
            semantic_actual_marker(tag_symbol->declaration->as.declaration.value) : NULL;
        if (!member->as.variant.selected && actual && actual->kind == AST_ACTUAL &&
            (!strcmp(actual->as.text.data, "any") || !strcmp(actual->as.text.data, "parameter") || !strcmp(actual->as.text.data, "unknown")))
            return !strcmp(name, "itsTag") ? tag_symbol : NULL;
        if (!strcmp(name, "itsTag") && semantic_parameter_tag(p->context, member->as.variant.tag))
            return tag_symbol;
        if (arm || (tag.kind != CONSTANT_UNKNOWN && tag.kind != CONSTANT_ERROR)) {
            if (!strcmp(name, "itsTag")) return member->as.variant.tag->symbol;
            return arm ? (Symbol *)scope_find_local(arm->scope, name, length) : NULL;
        }
    }
    /* Variant alternatives can carry distinct fields with the same spelling.
     * Selecting between them requires the later variant/type analysis.
     */
    for (Scope *scope = p->context->scopes; scope; scope = scope->next_allocated) {
        if (scope->kind != SCOPE_VARIANT) continue;
        Scope *record = scope->parent;
        while (record && record->kind == SCOPE_VARIANT) record = record->parent;
        if (record != shape->scope) continue;
        Symbol *field = (Symbol *)scope_find_local(scope, name, length);
        if (field && symbol && field != symbol) { *ambiguous = true; return NULL; }
        if (field) symbol = field;
    }
    return symbol;
}

static bool standard_member(const char *name)
{
    static const char *const names[] = {
        "size", "alignment", "ItsType", "first", "last", "Succ", "Pred",
        "Ord", "Val", "Min", "Max", "IndexType", "ComponentType", "BaseType", "ObjectType", "itsTag", "New", "Free", "nil", "zone", "Index", "refCount"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (strcmp(name, names[i]) == 0) return true;
    return false;
}

static bool standard_string_shape(MemberPass *p, AstNode *shape)
{
    Symbol *string = (Symbol *)scope_find_local(p->context->predefined, "String", 6);
    Symbol *index = (Symbol *)scope_find_local(p->context->predefined, "StringIndex", 11);
    return (string && shape == string->definition->as.declaration.type) ||
        (index && shape == index->definition->as.declaration.type);
}

static DiagnosticReportSection field_report_section(MemberPass *p, View view)
{
    if (predefined_view(p, view)) return REPORT_NONE;
    return view.shape && (view.shape->kind == AST_MODULE_TYPE || view.shape->kind == AST_RECORD_TYPE) ?
        REPORT_FIELD_DESIGNATORS : REPORT_NONE;
}

static DiagnosticReportSection value_component_report_section(MemberPass *p, View view,
    AstNode *receiver, DiagnosticReportSection section)
{
    TypeKind kind = semantic_expression_type(p->context, receiver).kind;
    if (kind == TYPE_REAL || kind == TYPE_UNKNOWN || kind == TYPE_ERROR) return REPORT_NONE;
    if (view.shape && view.shape->kind == AST_MODULE_TYPE && field_report_section(p, view) == REPORT_NONE)
        return REPORT_NONE;
    return section;
}

static void member_note(MemberPass *p, View view)
{
    if (view.identity)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, view.identity->span,
                        "type '%s' is declared here", view.identity->name);
    else if (view.shape)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, view.shape->span,
                        "component type is defined here");
}

/* Component and indexed designators keep the identity of their named root.
 * A dereference denotes a variable in its collection, regardless of how the
 * pointer was obtained. Routine results must first be bound to a constant. */
static bool named_type_receiver(AstNode *node)
{
    while (node) {
        if (node->kind == AST_DEREFERENCE) return true;
        if (node->symbol && (node->symbol->kind == SYMBOL_FUNCTION ||
            node->symbol->kind == SYMBOL_PROCEDURE ||
            node->symbol->kind == SYMBOL_CONVERTER)) return false;
        if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_APPLY) {
            AstNode *callee = node->as.apply.callee;
            if (callee->symbol && callee->symbol->kind == SYMBOL_TYPE) return false;
            node = callee;
        }
        else return (node->kind == AST_NAME || node->kind == AST_SYMBOL) && node->symbol;
    }
    return false;
}

/* Return true on a new binding or a conclusive error; false means deferred. */
static bool selection(MemberPass *p, AstNode *node)
{
    View view = describe(p, node->as.select.base);
    if (view.cycle) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.select.field_span,
                        "cyclic type alias while resolving component '%s'",
                        node->as.select.field);
        node->member_checked = true;
        return true;
    }
    /* An unresolved view can still reveal implicit members such as ItsType. */
    if (view.pending) return false;
    const char *name = node->as.select.field;
    size_t length = node->as.select.length;
    AstNode *inferred_shape = NULL;
    if (!view.shape && !view.denotes_type && strcmp(name, "ItsType")) {
        ExpressionType value = semantic_expression_type(p->context, node->as.select.base);
        if (value.kind == TYPE_INTEGER || value.kind == TYPE_BOOLEAN || value.kind == TYPE_CHAR ||
            value.kind == TYPE_STORAGE_UNIT || value.kind == TYPE_ENUM) {
            Symbol *type = semantic_value_type(p->context, node, value.range ? value.range : value.identity);
            if (type) view.shape = inferred_shape = type->declaration->as.declaration.type;
        }
    }
    bool intrinsic_domain = view.shape && (view.shape->kind == AST_ENUMERATION ||
        view.shape->kind == AST_SYMBOL || (view.shape->kind == AST_NAME && view.shape->symbol &&
        view.shape->symbol->kind == SYMBOL_TYPE && view.shape->symbol->scope == p->context->predefined));
    bool canonical_domain = !view.policy && (inferred_shape || (intrinsic_domain && !view.denotes_type));
    if (!strcmp(name, "ItsType") && !view.denotes_type &&
        !named_type_receiver(node->as.select.base)) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR,
            node->as.select.field_span, "ItsType requires a named variable or constant");
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE,
            node->as.select.base->span,
            "bind this value to a constant before selecting ItsType");
        node->member_checked = true;
        return true;
    }
    ExpressionType value_type = !strcmp(name, "ItsType") ?
        semantic_expression_type(p->context, node->as.select.base) : (ExpressionType){0};
    bool simple_value = value_type.kind == TYPE_INTEGER || value_type.kind == TYPE_BOOLEAN ||
        value_type.kind == TYPE_CHAR || value_type.kind == TYPE_STORAGE_UNIT || value_type.kind == TYPE_ENUM;
    if (!strcmp(name, "ItsType") && (simple_value || (view.shape &&
        (view.shape->kind == AST_MODULE_TYPE || view.shape->kind == AST_ARRAY_TYPE ||
         view.shape->kind == AST_RECORD_TYPE || view.shape->kind == AST_SET_TYPE || view.shape->kind == AST_POINTER_TYPE ||
         view.shape->kind == AST_RANGE || view.shape->kind == AST_ENUMERATION)))) {
        if (view.denotes_type) {
            DiagnosticReportSection section = value_type.kind == TYPE_REAL || value_type.kind == TYPE_ERROR ||
                value_type.kind == TYPE_UNKNOWN ? REPORT_NONE : REPORT_TYPES;
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                node->as.select.field_span, section, "ItsType requires a value, found a type");
        } else {
            AstNode *shape = simple_value ? (value_type.range ? value_type.range : value_type.identity) : view.shape;
            node->symbol = semantic_value_type(p->context, node, shape);
            node->member_policy = view.policy;
            node->interface_scope = view.interface_scope;
            if (node->symbol) p->context->bound_members++;
        }
        node->member_checked = true;
        return true;
    }
    bool denied = false;
    bool uncertain = false;
    for (MemberPolicy *entry = view.policy; entry; entry = entry->next) {
        if (!export_item(entry->exports, name, length)) {
            if (export_ranges(entry->exports)) uncertain = true;
            else denied = true;
        }
    }
    if (uncertain && !denied) return false;
    bool type_measure = !strcmp(name, "size") || !strcmp(name, "alignment");
    ExpressionType measured = type_measure && !denied ?
        semantic_expression_type(p->context, node->as.select.base) : (ExpressionType){0};
    if (measured.kind == TYPE_INTEGER && !measured.range) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
            REPORT_STANDARD_SIMPLE_TYPES,
            "Integer has no component '%s'", name);
        node->member_checked = true;
        return true;
    }
    if (!view.shape && !denied) return false;
    bool ambiguous = false;
    Symbol *symbol = view.shape ? find_member(p, view, name, length, &ambiguous) : NULL;
    size_t errors = p->context->diagnostics.errors;
    if (!denied && !symbol && !strcmp(name, "address")) {
        ExpressionType type = semantic_expression_type(p->context, node->as.select.base);
        if (type.kind == TYPE_STORAGE_UNIT && !type.denotes_type)
            symbol = semantic_storage_address(p->context, node);
        else if (type.kind != TYPE_UNKNOWN && type.kind != TYPE_ERROR) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
                value_component_report_section(p, view, node->as.select.base, REPORT_STANDARD_SIMPLE_TYPES),
                "address component requires a StorageUnit variable");
            node->member_checked = true;
            return true;
        }
    }
    if (!denied && !symbol && view.shape && view.shape->kind == AST_COLLECTION_TYPE && view.denotes_type)
        symbol = semantic_project_type_parameter(p->context, node);
    if (!denied && !symbol && view.shape && view.shape->kind == AST_COLLECTION_TYPE && view.denotes_type) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
            REPORT_POINTER_COLLECTION_TYPES,
            "collection components require a collection variable");
        member_note(p, view); node->member_checked = true; return true;
    }
    if (!symbol && !strcmp(name, "refCount")) {
        symbol = semantic_collection_ref_count(p->context, node);
        if (symbol) denied = false; /* Object metadata is outside payload exports. */
    }
    if (!denied && !symbol && view.shape && view.shape->kind == AST_COLLECTION_TYPE)
        symbol = semantic_collection_member(p->context, node, view.shape);
    if (!denied && !symbol && view.shape && view.shape->kind == AST_COLLECTION_TYPE &&
        (!strcmp(name, "size") || !strcmp(name, "alignment"))) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
            REPORT_POINTER_COLLECTION_TYPES, "collection variable has no component '%s'", name);
        member_note(p, view); node->member_checked = true; return true;
    }
    if (!denied && !symbol && view.shape && view.shape->kind == AST_SET_TYPE &&
        !strcmp(name, "BaseType"))
        symbol = semantic_value_type(p->context, node, view.shape->as.type_form.element);
    if (!denied && !symbol && view.shape && view.shape->kind == AST_ARRAY_TYPE &&
        strcmp(name, "IndexType") == 0)
        symbol = semantic_array_index(p->context, node, view.shape);
    if (!denied && !symbol && view.shape && type_measure) {
        if (view.shape->kind == AST_MODULE_TYPE)
            symbol = semantic_module_measure(p->context, view.shape->scope, name, node->as.select.field_span);
        if (!symbol && (view.shape->kind == AST_ARRAY_TYPE || view.shape->kind == AST_RECORD_TYPE ||
            scalar_storage_size(measured) || measured.kind == TYPE_SET || measured.kind == TYPE_POINTER))
            symbol = semantic_type_measure(p->context, node);
        if (symbol && canonical_domain)
            symbol->standard_receiver = view.shape;
    }
    if (!denied && !symbol && view.shape && view.shape->kind == AST_ARRAY_TYPE && !strcmp(name, "ComponentType"))
        symbol = semantic_project_array_component(p->context, node);
    if (!denied && !symbol && view.shape)
        symbol = semantic_project_type_parameter(p->context, node);
    if (!denied && !symbol) {
        symbol = semantic_scalar_standard_member(p->context, node);
        if (symbol && canonical_domain)
            symbol->standard_receiver = view.shape;
    }
    /* Even a synthetic non-generic shape can capture an enclosing formal,
     * for example type Bounds(n: Integer) = Vector(n).IndexType.
     * Project from this receiver instead of reusing the shape's endpoints.
     */
    if (!denied && (!symbol || symbol->standard == STANDARD_COMPONENT) && view.shape &&
        (view.shape->kind == AST_RANGE || view.shape->kind == AST_ENUMERATION) &&
        (!strcmp(name, "first") || !strcmp(name, "last")))
        symbol = semantic_project_scalar_member(p->context, node);
    if (p->context->diagnostics.errors != errors) {
        node->member_checked = true;
        return true;
    }
    if (ambiguous) return false;
    AstNode *module_export = NULL;
    bool external = view.shape && view.shape->kind == AST_MODULE_TYPE &&
        !within(node->scope, view.shape->scope);
    if (external && !(symbol && symbol->standard == STANDARD_COLLECTION_REF_COUNT)) {
        module_export = export_item(view.shape->as.type_form.exports, name, length);
        if (!module_export && !(symbol && symbol->type_formal) &&
            (symbol || !standard_member(name))) denied = true;
    }
    bool record_measure = view.shape && view.shape->kind == AST_RECORD_TYPE &&
        (!strcmp(name, "size") || !strcmp(name, "alignment"));
    bool array_component_on_record = view.shape && view.shape->kind == AST_RECORD_TYPE &&
        (!strcmp(name, "ComponentType") || !strcmp(name, "IndexType"));
    bool wrong_set_base = !strcmp(name, "BaseType") && view.shape && view.shape->kind != AST_SET_TYPE;
    /* Earlier passes may still bind the receiver's prototype arguments. */
    bool missing_array_member = p->final && view.shape &&
        view.shape->kind == AST_ARRAY_TYPE && !standard_member(name);
    if (p->final && !symbol && !strcmp(name, "refCount") &&
        !semantic_dynamic_variable(p->context, node->as.select.base)) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
            value_component_report_section(p, view, node->as.select.base, REPORT_POINTER_COLLECTION_TYPES),
            "refCount requires an entire dynamic variable in a counted or checkable collection");
        node->member_checked = true;
        return true;
    }
    if (!denied && !symbol && !wrong_set_base && !missing_array_member && ((standard_member(name) && !record_measure && !array_component_on_record) ||
        (!standard_string_shape(p, view.shape) &&
         view.shape->kind != AST_MODULE_TYPE && view.shape->kind != AST_RECORD_TYPE &&
         view.shape->kind != AST_ENUMERATION))) return false;
    DiagnosticReportSection section = field_report_section(p, view);
    if (denied) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.select.field_span, section == REPORT_NONE ? REPORT_NONE : REPORT_MODULE_EXPORTING,
                        "component '%s' is not exported through this type", name);
        member_note(p, view);
    } else if (!symbol) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.select.field_span, section,
                        "unknown component '%s'", name);
        member_note(p, view);
    } else if (view.shape->kind == AST_MODULE_TYPE && within(node->scope, view.shape->scope) &&
               symbol->span.start.byte_offset > node->as.select.field_span.start.byte_offset) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.select.field_span, section == REPORT_NONE ? REPORT_NONE : REPORT_TYPES,
                        "component '%s' is used before its declaration", name);
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, symbol->span,
                        "component '%s' is declared here", name);
    } else if (view.denotes_type &&
               (symbol->kind == SYMBOL_VARIABLE || symbol->kind == SYMBOL_FIELD)) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                        node->as.select.field_span, section,
                        "variable component '%s' requires a value of the type", name);
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, symbol->span,
                        "variable component '%s' is declared here", name);
    } else {
        node->symbol = symbol;
        p->context->bound_members++;
        node->interface_scope = external ? view.shape->scope : view.interface_scope;
        if (symbol->kind == SYMBOL_VARIABLE || symbol->kind == SYMBOL_FIELD) {
            if (external && !(module_export->flags & AST_FLAG_VAR))
                node->binding_restriction = module_export->as.export.target;
            for (MemberPolicy *entry = view.policy; entry; entry = entry->next) {
                AstNode *item = export_item(entry->exports, name, length);
                if (!(item->flags & AST_FLAG_VAR))
                    node->binding_restriction = item->as.export.target;
            }
        }
        if (symbol->kind == SYMBOL_TYPE) {
            if (external)
                node->member_policy = policy(p, node->member_policy,
                    module_export->as.export.with, node->span);
            for (MemberPolicy *entry = view.policy; entry; entry = entry->next) {
                AstNode *item = export_item(entry->exports, name, length);
                node->member_policy = policy(p, node->member_policy,
                    item->as.export.with, node->span);
            }
        }
    }
    node->member_checked = true;
    return true;
}

/* Both export passes walk the same nested list structure. Keep each view
 * and synthetic type name alive until all of that list's children finish. */
typedef struct ExportFrame {
    struct ExportFrame *parent;
    AstNode *list, *item, **link;
    Symbol *symbol;
    AstNode name;
    View view;
    ExpressionType declared_type;
} ExportFrame;

static void export_pop(ExportFrame **stack)
{
    ExportFrame *frame = *stack;
    *stack = frame->parent;
    free(frame);
}

static bool export_push(MemberPass *p, ExportFrame **stack, AstNode *list,
    Symbol *symbol, MemberPolicy *restriction, bool validation)
{
    if (!list || p->failed) return !p->failed;
    for (ExportFrame *at = *stack; at; at = at->parent)
        if (at->list == list && at->symbol == symbol) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, list->span,
                "cyclic export with list");
            p->failed = true;
            return false;
        }
    ExportFrame *frame = calloc(1, sizeof(*frame));
    if (!frame) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, list->span,
            "out of memory while traversing export with lists");
        p->failed = true;
        return false;
    }
    frame->list = list;
    frame->symbol = symbol;
    frame->name = (AstNode){.kind = AST_NAME, .symbol = symbol,
        .span = symbol ? symbol->span : list->span};
    frame->view = symbol ? describe(p, &frame->name) : (View){0};
    for (; restriction; restriction = restriction->next)
        frame->view.policy = policy(p, frame->view.policy, restriction->exports, list->span);
    if (symbol && !frame->view.shape) {
        if (validation) p->context->deferred_members++;
        free(frame);
        return !p->failed;
    }
    if (!validation && symbol)
        frame->declared_type = semantic_expression_type(p->context, &frame->name);
    frame->parent = *stack;
    frame->item = list->as.list.items;
    frame->link = &list->as.list.items;
    *stack = frame;
    return !p->failed;
}

static void check_with(MemberPass *p, AstNode *list, Symbol *type,
                        MemberPolicy *restriction)
{
    ExportFrame *stack = NULL;
    (void)export_push(p, &stack, list, type, restriction, true);
    while (stack && !p->failed) {
        ExportFrame *frame = stack;
        if (!frame->item) { export_pop(&stack); continue; }
        AstNode *item = frame->item;
        frame->item = item->next;
        list = frame->list;
        type = frame->symbol;
        View view = frame->view;
        AstNode *target = item->as.export.target;
        if (target->kind != AST_NAME) {
            if (target->kind == AST_RANGE) p->context->deferred_members++;
            continue;
        }
        bool ambiguous = false;
        Symbol *symbol = find_member(p, view, target->as.text.data,
                                     target->as.text.length, &ambiguous);
        /* An unapplied prototype has no actuals to project, but its formal
         * constants are valid components in its exported interface. */
        AstNode *parameters = type->declaration && type->declaration->kind == AST_TYPE_DECL ?
            type->declaration->as.declaration.parameters : NULL;
        for (AstNode *group = !symbol && parameters ? parameters->as.list.items : NULL; group && !symbol; group = group->next)
            for (AstNode *formal = group->as.declaration.names; formal; formal = formal->next)
                if (!strcmp(formal->as.text.data, target->as.text.data)) { symbol = formal->symbol; break; }
        bool denied = false;
        bool uncertain = false;
        MemberPolicy *next = NULL;
        for (MemberPolicy *entry = view.policy; entry; entry = entry->next) {
            AstNode *allowed = export_item(entry->exports,
                target->as.text.data, target->as.text.length);
            if (!allowed) {
                if (export_ranges(entry->exports)) uncertain = true;
                else denied = true;
            }
            else next = policy(p, next, allowed->as.export.with, target->span);
            if (allowed && !(allowed->flags & AST_FLAG_VAR))
                target->binding_restriction = allowed->as.export.target;
        }
        if (view.shape->kind == AST_MODULE_TYPE &&
            !within(list->scope, view.shape->scope)) {
            AstNode *allowed = export_item(view.shape->as.type_form.exports,
                target->as.text.data, target->as.text.length);
            if (!allowed && !(symbol && symbol->type_formal) &&
                (symbol || !standard_member(target->as.text.data)))
                denied = true;
            else if (allowed)
                next = policy(p, next, allowed->as.export.with, target->span);
            if (allowed && !(allowed->flags & AST_FLAG_VAR))
                target->binding_restriction = allowed->as.export.target;
        }
        if (denied) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, target->span,
                            export_report_section(p, view),
                            "component '%s' is not visible for re-export",
                            target->as.text.data);
            member_note(p, view);
            continue;
        }
        if (uncertain) { p->context->deferred_members++; continue; }
        if (ambiguous || (!symbol && standard_member(target->as.text.data))) {
            p->context->deferred_members++;
            continue;
        }
        if (!symbol)
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, target->span,
                            export_report_section(p, view),
                            "unknown component '%s' in export with list",
                            target->as.text.data);
        else {
            target->symbol = symbol;
            if (item->as.export.with) {
                if (symbol->kind == SYMBOL_TYPE)
                    (void)export_push(p, &stack, item->as.export.with, symbol, next, true);
                else diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                    target->span, export_report_section(p, view), "export with list requires a type component, found '%s'",
                    symbol->name);
            }
        }
    }
    while (stack) export_pop(&stack);
}

static bool collect(MemberPass *p, AstNode *node)
{
    if (node->member_collected) return true;
    if (p->count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 64;
        AstNode **nodes = capacity < p->capacity ||
            capacity > (size_t)-1 / sizeof(*nodes) ? NULL :
            realloc(p->nodes, capacity * sizeof(*nodes));
        if (!nodes) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                            "out of memory while resolving components");
            p->failed = true;
            return false;
        }
        p->nodes = nodes;
        p->capacity = capacity;
    }
    p->nodes[p->count++] = node;
    node->member_collected = true;
    return true;
}

static AstNode *export_node(MemberPass *p, AstKind kind, SourceSpan span, Scope *scope)
{
    AstNode *node = calloc(1, sizeof(*node));
    if (!node) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, span,
            "out of memory while expanding enumeration exports");
        p->failed = true; return NULL;
    }
    node->kind = kind; node->span = span; node->scope = scope;
    node->next_allocated = p->context->ast.nodes; p->context->ast.nodes = node;
    return node;
}

static Symbol *enum_value(MemberPass *p, ExpressionType type, size_t ordinal)
{
    if (type.kind == TYPE_BOOLEAN) {
        const char *name = ordinal ? "true" : "false";
        return (Symbol *)scope_find_local(p->context->predefined, name, strlen(name));
    }
    if (type.kind != TYPE_ENUM || !type.identity) return NULL;
    AstNode *value = type.identity->as.enumeration.values;
    while (value && ordinal--) value = value->next;
    return value ? value->symbol : NULL;
}

static bool export_bound(MemberPass *p, AstNode *bound, Scope *scope, ExpressionType type)
{
    AstNodes nodes = {0};
    if (!ast_nodes_push(&nodes, bound)) goto no_memory;
    while (nodes.count && !p->failed) {
        AstNode *node = nodes.items[--nodes.count];
        if (!collect(p, node)) break;
        if (node->kind == AST_NAME && !node->symbol) {
            for (size_t i = 0;; i++) {
                Symbol *value = enum_value(p, type, i);
                if (!value) break;
                if (value->length == node->as.text.length && !memcmp(value->name, node->as.text.data, value->length)) {
                    node->symbol = value; break;
                }
                if (type.kind == TYPE_BOOLEAN && i == 1) break;
            }
            if (!node->symbol) node->symbol = semantic_export_name(p->context, scope, node->as.text.data, node->as.text.length);
        }
        node->constant_state = node->constant_class_state = node->expression_type_state = 0;
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t i = 0; i < count; i++) if (!ast_nodes_push(&nodes, children[i])) goto no_memory;
        if (node->next && !ast_nodes_push(&nodes, node->next)) goto no_memory;
    }
    ast_nodes_dispose(&nodes);
    return !p->failed;
no_memory:
    ast_nodes_dispose(&nodes);
    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, bound->span,
        "out of memory while binding enumeration export bounds");
    p->failed = true; return false;
}

static bool expand_with(MemberPass *p, AstNode *list, Symbol *symbol, bool final)
{
    ExportFrame *stack = NULL;
    bool changed = false;
    (void)export_push(p, &stack, list, symbol, NULL, false);
    while (stack && !p->failed) {
        ExportFrame *frame = stack;
        if (!*frame->link) { export_pop(&stack); continue; }
        list = frame->list;
        symbol = frame->symbol;
        View view = frame->view;
        AstNode *item = *frame->link, *range = item->as.export.target;
        if (range->kind != AST_RANGE) {
            if (item->as.export.with && range->kind == AST_NAME) {
                bool ambiguous = false;
                Symbol *nested = symbol ? find_member(p, view, range->as.text.data, range->as.text.length, &ambiguous) : range->symbol;
                frame->link = &item->next;
                if (nested && nested->kind == SYMBOL_TYPE && !ambiguous)
                    (void)export_push(p, &stack, item->as.export.with, nested, NULL, false);
                continue;
            }
            frame->link = &item->next; continue;
        }
        const char *error = NULL;
        ExpressionType type = frame->declared_type;
        DiagnosticReportSection section = symbol ? export_report_section(p, view) : REPORT_MODULE_EXPORTING;
        if (symbol && type.kind != TYPE_ENUM && type.kind != TYPE_BOOLEAN)
            error = "export ranges require an enumerated type";
        else if (item->as.export.with) error = "an enumeration export range cannot have a with list";
        ConstantValue low = {0}, high = {0};
        if (!error) {
            if (!export_bound(p, range->as.range.lower, list->scope, type) ||
                !export_bound(p, range->as.range.upper, list->scope, type)) goto next_list;
            low = constant_evaluate(range->as.range.lower, &p->context->diagnostics);
            high = constant_evaluate(range->as.range.upper, &p->context->diagnostics);
            if (!symbol) type = low.kind == CONSTANT_ENUM ? (ExpressionType){.kind = TYPE_ENUM, .identity = low.enum_type} :
                (ExpressionType){.kind = low.kind == CONSTANT_BOOLEAN ? TYPE_BOOLEAN : TYPE_UNKNOWN};
            if (low.kind == CONSTANT_ERROR || high.kind == CONSTANT_ERROR) goto next_list;
            ConstantClass a = constant_classify(range->as.range.lower, &p->context->diagnostics);
            ConstantClass b = constant_classify(range->as.range.upper, &p->context->diagnostics);
            if (a != CONSTANT_CLASS_MANIFEST || b != CONSTANT_CLASS_MANIFEST)
                error = "enumeration export bounds must be manifest constants";
            else if ((type.kind != TYPE_ENUM && type.kind != TYPE_BOOLEAN) || (type.kind == TYPE_ENUM && (low.kind != CONSTANT_ENUM || high.kind != CONSTANT_ENUM ||
                     !semantic_enum_equal(low.enum_type, type.identity) || !semantic_enum_equal(high.enum_type, type.identity))) ||
                     (type.kind == TYPE_BOOLEAN && (low.kind != CONSTANT_BOOLEAN || high.kind != CONSTANT_BOOLEAN)))
                error = "enumeration export bounds must belong to the exported enumeration";
        }
        if (low.kind == CONSTANT_REAL || high.kind == CONSTANT_REAL) section = REPORT_NONE;
        if (error) {
            if (final) diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, range->span, section, "%s", error);
            frame->link = &item->next; continue;
        }
        AstNode *first = NULL, **tail = &first;
        uint64_t lower = type.kind == TYPE_BOOLEAN ? low.boolean : low.magnitude;
        uint64_t upper = type.kind == TYPE_BOOLEAN ? high.boolean : high.magnitude;
        for (uint64_t i = lower; i <= upper && !p->failed; i++) {
            Symbol *value = enum_value(p, type, (size_t)i);
            if (!value || (!symbol && value->scope != list->scope)) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, range->span,
                    value ? section : REPORT_NONE,
                    "enumeration export range must name local module components");
                p->failed = true; break;
            }
            AstNode *entry = export_node(p, AST_EXPORT_ITEM, item->span, list->scope);
            AstNode *target = export_node(p, AST_NAME, range->span, list->scope);
            if (!entry || !target) break;
            target->as.text.data = malloc(value->length + 1);
            if (!target->as.text.data) { p->failed = true; break; }
            memcpy(target->as.text.data, value->name, value->length + 1);
            target->as.text.length = value->length; target->symbol = value;
            entry->flags = item->flags; entry->as.export.target = target;
            *tail = entry; tail = &entry->next;
        }
        if (p->failed) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, range->span,
                "cannot expand enumeration export range"); goto next_list;
        }
        if (first) { *tail = item->next; *frame->link = first; frame->link = tail; }
        else *frame->link = item->next;
        p->context->bound_members++; changed = true;
        continue;
next_list:
        export_pop(&stack);
    }
    while (stack) export_pop(&stack);
    return changed;
}

/* A parameterless array function is already a function designator. Its
 * following argument list indexes the result rather than calling it again.
 * Normalize once so all later passes use the ordinary call/index paths.
 */
static bool array_result_index(MemberPass *p, AstNode *node)
{
    AstNode *callee = node->as.apply.callee;
    Symbol *routine = callee->symbol;
    if (!node->as.apply.arguments || !routine || routine->kind != SYMBOL_FUNCTION ||
        !routine->declaration || routine->declaration->as.declaration.parameters) return false;
    View result = describe(p, callee);
    if (result.denotes_type || !result.shape || result.shape->kind != AST_ARRAY_TYPE) return false;
    AstNode *call = calloc(1, sizeof(*call));
    if (!call) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, callee->span,
            "out of memory while resolving an array function result index");
        p->failed = true; return false;
    }
    *call = (AstNode){.kind = AST_APPLY, .span = callee->span, .scope = callee->scope,
        .first_token = callee->first_token, .next_token = callee->next_token,
        .next_allocated = p->context->ast.nodes};
    p->context->ast.nodes = call;
    call->as.apply.callee = callee;
    node->as.apply.callee = call;
    node->expression_type_state = node->constant_state = 0;
    (void)collect(p, call);
    return true;
}

static bool bind_members(SemanticContext *context, AstNode *root, bool final)
{
    MemberPass p = {.context = context, .final = final};
    for (Scope *scope = context->scopes; scope; scope = scope->next_allocated)
        for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next) p.symbols++;
    if (!collect(&p, root)) return false;
    /* Collect reachable nodes iteratively. Imports/closing names are metadata;
     * nested export lists are validated separately against their exported type.
     */
    for (size_t i = 0; i < p.count && !p.failed; i++) {
        AstNode *node = p.nodes[i];
        if (node->next && !collect(&p, node->next)) break;
        if (node->type_instance && !collect(&p, node->type_instance)) break;
        if (node->type_definition && !collect(&p, node->type_definition)) break;
        /* Projected constants and types keep their definitions behind symbols.
         * Type components can contain executable projected module bodies. */
        if ((node->kind == AST_NAME || node->kind == AST_SELECT) && node->symbol &&
            (node->symbol->standard == STANDARD_COMPONENT || standard_file_type(node->symbol->standard) ||
                node->symbol->standard == STANDARD_IO_STATUS_TYPE) && node->symbol->declaration &&
            (node->symbol->declaration->kind == AST_CONST_DECL ||
             node->symbol->declaration->kind == AST_TYPE_DECL) &&
            !collect(&p, node->symbol->declaration)) break;
        if (node->kind == AST_IMPORT || node->kind == AST_INCLUDE ||
            node->kind == AST_EXPORTS) continue;
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t j = 0; j < count; j++)
            if (!collect(&p, children[j])) break;
    }
    bool changed;
    do {
        changed = false;
        for (size_t i = 0; i < p.count && !p.failed; i++) {
            AstNode *node = p.nodes[i];
            if (node->kind == AST_EXPORTS)
                changed |= expand_with(&p, node, NULL, false);
        }
        for (size_t i = p.count; i > 0 && !p.failed;) {
            AstNode *node = p.nodes[--i];
            if (node->kind == AST_APPLY) changed |= array_result_index(&p, node);
            if (node->kind == AST_SELECT && !node->member_checked)
                changed |= selection(&p, node);
        }
        /* Newly bound endpoints can complete a dependent scalar domain.
         * Retry unknown types before resolving operations on that domain. */
        if (changed)
            for (size_t i = 0; i < p.count; i++) {
                AstNode *node = p.nodes[i];
                if (node->kind != AST_LITERAL && !(node->flags & AST_FLAG_ANNOTATION) &&
                    node->expression_type_state == 2 && node->expression_type.kind == TYPE_UNKNOWN)
                    node->expression_type_state = 0;
            }
    } while (changed && !p.failed);
    for (size_t i = 0; final && i < p.count && !p.failed; i++) {
        AstNode *node = p.nodes[i];
        if (node->kind == AST_SELECT && !node->member_checked) context->deferred_members++;
        if (node->kind == AST_APPLY) {
            View view = describe(&p, node->as.apply.callee);
            Symbol *callee = node->as.apply.callee->symbol;
            bool routine = callee && (callee->kind == SYMBOL_FUNCTION || callee->kind == SYMBOL_CONVERTER);
            if (!routine && !view.denotes_type && view.shape && view.shape->kind == AST_ARRAY_TYPE)
                for (MemberPolicy *entry = view.policy; entry; entry = entry->next)
                    if (!export_item(entry->exports, "IndexType", 9)) {
                        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->as.apply.callee->span,
                            export_report_section(&p, view),
                            "array type does not export IndexType required for subscripting");
                        member_note(&p, view);
                        break;
                    }
        }
        if (node->kind == AST_EXPORTS) (void)expand_with(&p, node, NULL, true);
        if (node->kind == AST_EXPORTS)
            for (AstNode *item = node->as.list.items; item; item = item->next)
                if (item->as.export.with && item->as.export.target->symbol) {
                    Symbol *symbol = item->as.export.target->symbol;
                    if (symbol->kind == SYMBOL_TYPE) {
                        (void)expand_with(&p, item->as.export.with, symbol, true);
                        check_with(&p, item->as.export.with, symbol, NULL);
                    }
                    else diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR,
                        item->as.export.target->span, symbol->standard == STANDARD_NONE ? REPORT_MODULE_EXPORTING : REPORT_NONE,
                        "export with list requires a type component, found '%s'", symbol->name);
                }
    }
    for (size_t i = 0; i < p.count; i++) {
        AstNode *node = p.nodes[i];
        node->member_collected = false;
    }
    free(p.nodes);
    return !p.failed && context->diagnostics.errors == 0;
}

bool semantic_bind_members(SemanticContext *context, bool final)
{
    return bind_members(context, context->program, final);
}

bool semantic_bind_type_members(SemanticContext *context, AstNode *root)
{
    return bind_members(context, root, false);
}

bool semantic_resolve_members(SemanticContext *context)
{
    context->deferred_members = 0;
    return semantic_bind_members(context, true);
}

SemanticTypeView semantic_type_view(SemanticContext *context, AstNode *expression)
{
    MemberPass p = {.context = context};
    for (Scope *scope = context->scopes; scope; scope = scope->next_allocated)
        for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next) p.symbols++;
    return describe(&p, expression);
}

AstNode *semantic_component_shape(SemanticContext *context, AstNode *expression)
{
    return semantic_type_view(context, expression).shape;
}
