#include "semantic.h"
#include "node_chain.h"
#include "scalar_standard.h"
#include "ast_nodes.h"
#include <stdlib.h>

typedef enum AccessKind { WRITABLE, READONLY, CONSTANT, NONVARIABLE, UNKNOWN, INACCESSIBLE } AccessKind;
typedef struct Access { AccessKind kind; SourceSpan reason; } Access;
typedef struct BindingPass {
    SemanticContext *context;
    AstNode **pending;
    size_t count, capacity;
    bool failed;
} BindingPass;

const char *semantic_binding_deferral_name(BindingDeferral reason)
{
    static const char *const names[BINDING_DEFER_COUNT] = {
        "variable access", "binding mode", "call effects", "argument overlap",
        "import receiver", "import overlap", "import pairs", "export pairs",
        "call target", "assignment access"
    };
    return (unsigned)reason < BINDING_DEFER_COUNT ? names[reason] : "unknown reason";
}

static void defer(BindingPass *pass, BindingDeferral reason)
{
    pass->context->deferred_bindings++;
    pass->context->binding_deferrals[reason]++;
}

static bool variable(Access a)
{
    return a.kind == WRITABLE || a.kind == READONLY || a.kind == INACCESSIBLE;
}

static Access declared(Symbol *symbol)
{
    if (!symbol) return (Access){UNKNOWN, {0}};
    AstNode *decl = symbol->declaration;
    Access a = {NONVARIABLE, symbol->span};
    switch (symbol->kind) {
    case SYMBOL_VARIABLE: case SYMBOL_FIELD: case SYMBOL_RESULT:
        a.kind = WRITABLE;
        if (decl && (decl->kind == AST_BINDING || decl->kind == AST_DISCRIMINANT)) {
            if (decl->flags & AST_FLAG_CONST) a.kind = CONSTANT;
            else if (!(decl->flags & AST_FLAG_VAR)) a.kind = READONLY;
        }
        break;
    case SYMBOL_PARAMETER:
        a.kind = CONSTANT;
        if (decl && decl->kind == AST_PARAMETER) {
            if (decl->flags & AST_FLAG_VAR) a.kind = WRITABLE;
            else if (decl->flags & AST_FLAG_READONLY) a.kind = READONLY;
        }
        break;
    case SYMBOL_CONSTANT: case SYMBOL_ENUM_VALUE: a.kind = CONSTANT; break;
    default: break;
    }
    return a;
}

static Access in_scope(Symbol *symbol, Scope *scope)
{
    Access a = declared(symbol);
    if (!variable(a)) return a;
    bool restricted = false;
    for (; scope; scope = scope->parent) {
        if (scope == symbol->scope && !restricted) return a;
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
            if (entry->symbol == symbol && !entry->implicit &&
                (!restricted || (entry->flags & AST_FLAG_PERVASIVE))) {
                if (!(entry->flags & AST_FLAG_VAR)) return (Access){READONLY, entry->span};
                return a;
            }
        if (scope->kind == SCOPE_ROUTINE || scope->kind == SCOPE_MODULE) restricted = true;
    }
    if (!restricted && (symbol->standard == STANDARD_IO || symbol->standard == STANDARD_SYSTEM_ZONE) && symbol->scope &&
        symbol->scope->kind == SCOPE_GLOBAL && !symbol->scope->parent) return a;
    return (Access){INACCESSIBLE, symbol->span};
}

typedef struct AccessFrame {
    struct AccessFrame *parent;
    Access field;
    AstNode *restriction, *collection, *root;
    /* Collection qualification can return either of these generated nodes.
     * Their addresses must survive until the entire access has unwound. */
    AstNode selected, projection;
    bool selection;
} AccessFrame;

static Access access(BindingPass *p, AstNode *node, Scope *scope)
{
    Access result = {UNKNOWN, {0}};
    AccessFrame *stack = NULL;
    NodeChain path = {0};
    while (node && !p->failed) {
        if (!node_chain_visit(&path, node)) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                "cyclic variable access");
            p->failed = true;
            break;
        }
        if (!scope) scope = node->scope;
        if (node->kind == AST_NAME) { result = in_scope(node->symbol, scope); break; }
        if (node->kind == AST_APPLY) {
            AstNode *callee = node->as.apply.callee;
            if (callee->symbol && (callee->symbol->kind == SYMBOL_FUNCTION ||
                                   callee->symbol->kind == SYMBOL_CONVERTER)) {
                result = (Access){CONSTANT, callee->symbol->span};
                break;
            }
            if (callee->symbol && callee->symbol->kind == SYMBOL_TYPE) {
                result = (Access){NONVARIABLE, callee->symbol->span};
                break;
            }
            AstNode *shape = semantic_component_shape(p->context, callee);
            if (!shape || (shape->kind != AST_ARRAY_TYPE && shape->kind != AST_COLLECTION_TYPE)) break;
            node = callee;
            continue;
        }
        Access field = {UNKNOWN, {0}};
        if (node->kind == AST_SELECT) {
            field = declared(node->symbol);
            if (!variable(field)) { result = field; break; }
        } else if (node->kind == AST_DEREFERENCE) {
            AstNode *shape = semantic_component_shape(p->context, node->as.dereference.operand);
            if (!shape || shape->kind != AST_POINTER_TYPE) break;
        } else { result = (Access){CONSTANT, node->span}; break; }

        AccessFrame *frame = calloc(1, sizeof(*frame));
        if (!frame) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                "out of memory while checking variable access");
            p->failed = true;
            break;
        }
        frame->parent = stack;
        stack = frame;
        if (node->kind == AST_SELECT) {
            frame->selection = true;
            frame->field = field;
            frame->restriction = node->binding_restriction;
            node = node->as.select.base;
            continue;
        }
        /* The collection, rather than the pointer, is the main variable. */
        AstNode *pointer = node->as.dereference.operand;
        AstNode *collection = semantic_pointer_collection_site(
            semantic_expression_type(p->context, pointer), pointer, &frame->selected);
        AstNode *root = collection;
        NodeChain roots = {0};
        while (node_chain_visit(&roots, root) &&
               (root->kind == AST_SELECT || root->kind == AST_APPLY))
            root = root->kind == AST_SELECT ? root->as.select.base : root->as.apply.callee;
        if (root && root != collection && root->kind == AST_NAME) {
            AstNode *owner = semantic_pointer_collection_site(
                (ExpressionType){.kind = TYPE_POINTER, .collection = root}, pointer, &frame->projection);
            if (owner == &frame->projection) {
                frame->collection = collection;
                frame->root = root;
                node = owner;
                continue;
            }
        }
        node = collection;
    }
    while (stack) {
        AccessFrame *frame = stack;
        if (result.kind == WRITABLE) {
            if (frame->selection)
                result = frame->restriction ? (Access){READONLY, frame->restriction->span} : frame->field;
            else if (frame->root) {
                /* Preserve the original outer-to-inner collection restriction
                 * order after resolving the qualified main variable. */
                for (AstNode *part = frame->collection;
                     result.kind == WRITABLE && part != frame->root; ) {
                    if (part->kind == AST_SELECT) {
                        result = declared(part->symbol);
                        if (result.kind == WRITABLE && part->binding_restriction)
                            result = (Access){READONLY, part->binding_restriction->span};
                        part = part->as.select.base;
                    } else part = part->as.apply.callee;
                }
            }
        }
        stack = frame->parent;
        free(frame);
    }
    return result;
}

static SourceSpan position(AstNode *node)
{
    return node->kind == AST_SELECT ? node->as.select.field_span : node->span;
}

static void access_note(BindingPass *p, Access a)
{
    if (!a.reason.file_name) return;
    const char *message = a.kind == READONLY ? "readonly access is established here" :
        a.kind == INACCESSIBLE ? "the variable must be explicitly accessible here" :
        "the declaration or value is here";
    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, a.reason, "%s", message);
}

static bool require_variable(BindingPass *p, AstNode *node, bool writable,
                              const char *purpose, DiagnosticReportSection section)
{
    Access a = access(p, node, NULL);
    if (a.kind == UNKNOWN) { defer(p, BINDING_DEFER_VARIABLE_ACCESS); return true; }
    if ((!writable && (a.kind == WRITABLE || a.kind == READONLY)) ||
        (writable && a.kind == WRITABLE)) return true;
    diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(node), section,
                    "%s requires %s", purpose, writable ? "a writable variable" : "a variable");
    access_note(p, a);
    return false;
}

static void named_variable_report(BindingPass *p, AstNode *node, bool writable,
                                   const char *purpose, DiagnosticReportSection section)
{
    if (!require_variable(p, node, writable, purpose, section)) return;
    AstNode *part = node;
    while (part->kind == AST_SELECT || part->kind == AST_APPLY) {
        AstNode *base = part->kind == AST_SELECT ? part->as.select.base : part->as.apply.callee;
        AstNode *shape = semantic_component_shape(p->context, base);
        if (shape && ((shape->flags & AST_FLAG_PACKED) ||
            (shape->kind == AST_RECORD_TYPE && (shape->flags & AST_FLAG_MACHINE)))) {
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(node), section,
                            "%s cannot name a component of a packed structure or machine-dependent record",
                            purpose);
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, shape->span,
                            "component layout is defined here");
            return;
        }
        /* A referenced object has its own storage. Its pointer or collection
         * descriptor is not an enclosing packed payload. */
        if (shape && shape->kind == AST_COLLECTION_TYPE) break;
        part = base;
    }
}

static void named_variable(BindingPass *p, AstNode *node, bool writable,
                            const char *purpose)
{
    named_variable_report(p, node, writable, purpose, REPORT_NONE);
}

/* A bound identifier is a new entire-variable name. Keep its logical root
 * here; following its older binding would also hide independent sibling names. */
static Symbol *binding_main(BindingPass *p, AstNode *node)
{
    NodeChain chain = {0};
    AstNode selected = {0};
    while (node_chain_visit(&chain, node)) {
        if (node->kind == AST_NAME) return node->symbol;
        if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_APPLY) {
            ExpressionType type = semantic_expression_type(p->context, node->as.apply.callee);
            if (type.kind != TYPE_ARRAY && type.kind != TYPE_COLLECTION) return NULL;
            node = node->as.apply.callee;
        } else if (node->kind == AST_DEREFERENCE) {
            AstNode *pointer = node->as.dereference.operand;
            node = semantic_pointer_collection_site(semantic_expression_type(p->context, pointer), pointer, &selected);
            /* Each lookup reuses selected. Visit the real receiver instead of
             * treating a second synthetic selection as an AST cycle. */
            if (node == &selected) node = selected.as.select.base;
        } else return NULL;
    }
    return NULL;
}

static bool binding_known(Symbol *symbol, Scope *scope)
{
    bool restricted = false;
    for (; scope; scope = scope->parent) {
        if (scope == symbol->scope && !restricted) return true;
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
            if (entry->symbol == symbol && (!restricted || (entry->flags & AST_FLAG_PERVASIVE))) return true;
        if (scope->kind == SCOPE_ROUTINE || scope->kind == SCOPE_MODULE) restricted = true;
    }
    return false;
}

static AstNode *renaming(BindingPass *p, Symbol *alias, Symbol *root, Scope *scope, SourceSpan use)
{
    AstNode *binding = alias->declaration;
    if (!binding || (binding->kind != AST_BINDING &&
        !(binding->kind == AST_DISCRIMINANT && (binding->flags & AST_FLAG_BOUND))) ||
        !binding_known(alias, scope)) return NULL;
    AstNode *group = binding->as.binding.group ? binding->as.binding.group : binding;
    if (source_same_file(group->span, use) && use.start.byte_offset < group->span.end.byte_offset) return NULL;
    return binding_main(p, binding->as.binding.value) == root ? binding : NULL;
}

static bool named_access(BindingPass *p, Symbol *root, Scope *scope, SourceSpan use)
{
    if (!root || !semantic_symbol_is_variable(root)) return true;
    for (Scope *at = scope; at; at = at->parent) {
        AstNode *binding = NULL;
        for (Symbol *alias = at->symbols; alias && !binding; alias = alias->next)
            binding = renaming(p, alias, root, scope, use);
        for (ScopeImport *entry = at->imports; entry && !binding; entry = entry->next)
            binding = renaming(p, entry->symbol, root, scope, use);
        if (!binding) continue;
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, use, REPORT_BINDING,
            "variable '%s' is unavailable after it is renamed by '%s'", root->name,
            binding->as.binding.name->as.text.data);
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, binding->span,
            "binding is established here");
        return false;
    }
    return true;
}

static AstNode *containing_variable(BindingPass *p, AstNode *node)
{
    if (node->kind == AST_SELECT) return node->as.select.base;
    if (node->kind == AST_APPLY) {
        ExpressionType type = semantic_expression_type(p->context, node->as.apply.callee);
        if (type.kind == TYPE_ARRAY || type.kind == TYPE_COLLECTION) return node->as.apply.callee;
    }
    return NULL;
}

/* A written name or nested dereference will check the same main variable
 * when visited. Report that use once, retaining checks of implicit collections. */
static bool nested_main_access(BindingPass *p, AstNode *node, Symbol *root)
{
    NodeChain chain = {0};
    for (AstNode *part = node->as.dereference.operand; node_chain_visit(&chain, part); ) {
        if (part->kind == AST_NAME) return part->symbol == root;
        if (part->kind == AST_DEREFERENCE) {
            if (binding_main(p, part) == root) return true;
            part = part->as.dereference.operand;
        } else part = containing_variable(p, part);
    }
    return false;
}

static bool known_overlap(BindingPass *p, AstNode *a, AstNode *b)
{
    NodeChain chain = {0};
    for (AstNode *part = a; node_chain_visit(&chain, part); part = containing_variable(p, part))
        if (semantic_variable_identity_equality(part, b) == SCALAR_TYPES_EQUAL) return true;
    chain = (NodeChain){0};
    for (AstNode *part = b; node_chain_visit(&chain, part); part = containing_variable(p, part))
        if (semantic_variable_identity_equality(part, a) == SCALAR_TYPES_EQUAL) return true;
    return false;
}

static void binding_pairs(BindingPass *p, AstNode *bindings)
{
    for (AstNode *current = bindings; current; current = current->next)
        for (AstNode *prior = bindings; prior != current; prior = prior->next) {
            if (!known_overlap(p, current->as.binding.value, prior->as.binding.value)) continue;
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR,
                position(current->as.binding.value), REPORT_BINDING,
                "bound variables overlap");
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, prior->span,
                "previous overlapping binding is here");
            break;
        }
}

static Scope *routine_scope(Scope *scope)
{
    while (scope && scope->kind != SCOPE_ROUTINE && scope->kind != SCOPE_MODULE) scope = scope->parent;
    return scope;
}

static void counted_assignment_zone(BindingPass *pass, AstNode *node)
{
    AstNode *target = node->as.assignment.target;
    AstNode *main = target;
    NodeChain main_chain = {0};
    while (node_chain_visit(&main_chain, main)) {
        if (main->symbol && main->symbol->declaration && main->symbol->declaration->kind == AST_BINDING)
            main = main->symbol->declaration->as.binding.value;
        else if (main->kind == AST_SELECT) main = main->as.select.base;
        else if (main->kind == AST_APPLY) main = main->as.apply.callee;
        else if (main->kind == AST_DEREFERENCE)
            main = semantic_pointer_collection(semantic_expression_type(pass->context, main->as.dereference.operand));
        else break;
    }
    if (main && main->symbol && main->symbol->kind != SYMBOL_PARAMETER &&
        routine_scope(main->symbol->scope) == routine_scope(node->scope)) return;
    AstNodes pending = {0}, seen = {0};
    if (!ast_nodes_push(&pending, target)) goto memory;
    while (pending.count) {
        AstNode *node = pending.items[--pending.count];
        ExpressionType type = semantic_expression_type(pass->context, node);
        if (type.kind == TYPE_POINTER) {
            AstNode *collection = semantic_pointer_collection(type);
            AstNode *shape = collection ? semantic_component_shape(pass->context, collection) : NULL;
            if (!shape || !(shape->flags & AST_FLAG_COUNTED)) continue;
            Symbol *zone = shape->as.type_form.zone ? shape->as.type_form.zone->symbol :
                (Symbol *)scope_find_local(pass->context->predefined, "systemZone", 10);
            AstNode name = {.kind = AST_NAME, .symbol = zone, .scope = target->scope, .span = target->span};
            named_variable(pass, &name, true, "non-local counted pointer assignment zone");
            continue;
        }
        AstNode *shape = node->kind == AST_VARIANT ? node : semantic_component_shape(pass->context, node);
        bool visited = !shape;
        for (size_t i = 0; i < seen.count; i++) if (seen.items[i] == shape) visited = true;
        if (visited) continue;
        if (!ast_nodes_push(&seen, shape)) goto memory;
        if (shape->kind == AST_ARRAY_TYPE) {
            if (!ast_nodes_push(&pending, shape->as.type_form.element)) goto memory;
        } else if (shape->kind == AST_RECORD_TYPE || shape->kind == AST_MODULE_TYPE || shape->kind == AST_VARIANT) {
            AstNode *arm = shape->kind == AST_VARIANT ? shape->as.variant.arms : NULL;
            AstNode *member = arm ? arm->as.arm.body : shape->as.type_form.members;
            for (;;) {
                for (AstNode *field = member; field; field = field->next) {
                    AstNode *child = field->kind == AST_VARIANT ? field :
                        (field->kind == AST_VAR_DECL || (field->kind == AST_CONST_DECL &&
                            shape->kind != AST_MODULE_TYPE)) ? field->as.declaration.type : NULL;
                    if (child && !ast_nodes_push(&pending, child)) goto memory;
                }
                if (!arm || !(arm = arm->next)) break;
                member = arm->as.arm.body;
            }
        }
    }
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
    return;
memory:
    ast_nodes_dispose(&pending); ast_nodes_dispose(&seen);
    diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_ERROR, target->span,
        "out of memory while checking counted assignment zones");
    pass->failed = true;
}

static void binding_mode(BindingPass *p, AstNode *target, unsigned flags,
                          Access source, const char *purpose, DiagnosticReportSection section)
{
    bool bad = false;
    if (variable(source)) {
        if (flags & AST_FLAG_CONST) bad = true;
        if ((flags & AST_FLAG_VAR) && source.kind != WRITABLE) bad = true;
    } else if (source.kind != UNKNOWN && (flags & (AST_FLAG_VAR | AST_FLAG_READONLY)))
        bad = true;
    if (source.kind == UNKNOWN) { defer(p, BINDING_DEFER_BINDING_MODE); return; }
    if (bad) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, target->span, section,
                        "invalid %s binding condition for '%s'", purpose,
                        target->as.text.data);
        access_note(p, source);
    }
}

static void collection_reference_pairs(BindingPass *p, AstNode *owner,
    ScopeImport *bindings, bool exported);
static void collection_export_pairs(BindingPass *p, AstNode *owner);

static void imports(BindingPass *p, AstNode *owner, AstNode *clauses)
{
    Scope *scope = owner->scope;
    for (AstNode *clause = clauses; clause; clause = clause->next)
        for (AstNode *name = clause->as.import.items; name; name = name->next) {
            (void)named_access(p, name->symbol, scope->parent, name->span);
            Access a = in_scope(name->symbol, scope->parent);
            binding_mode(p, name, name->flags, a, "import", REPORT_EXPLICIT_IMPORTING);
            if ((name->flags & AST_FLAG_VAR) && scope->owner &&
                scope->owner->kind == AST_FUNCTION_DECL)
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                                REPORT_FUNCTION_DECLARATIONS,
                                "a function must not import '%s' as var", name->as.text.data);
            if (variable(a)) {
                for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
                    if (entry->symbol == name->symbol && !entry->implicit &&
                        entry->span.start.byte_offset != name->span.start.byte_offset) {
                        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                                        REPORT_DECLARING_IDENTIFIERS,
                                        "duplicate explicit import of '%s'", name->as.text.data);
                        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, entry->span,
                                        "previous import of '%s' is here", name->as.text.data);
                        break;
                    }
            }
        }
    collection_reference_pairs(p, owner, scope->imports, false);
}

static bool module_member_scope(Scope *member, Scope *owner)
{
    if (member == owner) return true;
    if (!member || !owner || member->kind != SCOPE_MODULE || owner->kind != SCOPE_MODULE) return false;
    AstNode *a = member->owner, *b = owner->owner;
    while (a && a->type_template) a = a->type_template;
    while (b && b->type_template) b = b->type_template;
    return a && a == b;
}

/* Resolve imports through the receiver chain, following pointers through
 * their collection. Independent lexical imports keep their own rights. */
static Access call_import_access(BindingPass *p, AstNode *callee, Symbol *symbol, AstNode **owner)
{
    if (owner) *owner = NULL;
    Access a = in_scope(symbol, callee->scope);
    if (callee->kind != AST_SELECT) return a;
    AstNode selected = {0};
    AstNode *receiver = callee->as.select.base;
    NodeChain receiver_chain = {0};
    while (node_chain_visit(&receiver_chain, receiver)) {
        AstNode *shape = semantic_component_shape(p->context, receiver);
        if (shape && shape->kind == AST_MODULE_TYPE && module_member_scope(symbol->scope, shape->scope)) {
            a = access(p, receiver, callee->scope);
            if (owner) *owner = receiver;
            break;
        }
        if (receiver->kind == AST_SELECT) receiver = receiver->as.select.base;
        else if (receiver->kind == AST_APPLY) receiver = receiver->as.apply.callee;
        else if (receiver->kind == AST_DEREFERENCE) {
            AstNode *pointer = receiver->as.dereference.operand;
            receiver = semantic_pointer_collection_site(
                semantic_expression_type(p->context, pointer), pointer, &selected);
        } else if (receiver->kind == AST_NAME && receiver->symbol && receiver->symbol->declaration &&
            (receiver->symbol->declaration->kind == AST_BINDING ||
             (receiver->symbol->declaration->kind == AST_DISCRIMINANT &&
              (receiver->symbol->declaration->flags & AST_FLAG_BOUND))))
            receiver = receiver->symbol->declaration->as.binding.value;
        else break;
    }
    return a.kind == INACCESSIBLE ? (Access){UNKNOWN, {0}} : a;
}

static void call_effects(BindingPass *p, AstNode *callee, Symbol *routine)
{
    Scope *scope = routine->declaration->scope;
    for (ScopeImport *entry = scope->imports; entry; entry = entry->next) {
        if (entry->implicit || !variable(declared(entry->symbol))) continue;
        if (!named_access(p, entry->symbol, callee->scope, position(callee))) continue;
        if (!(entry->flags & AST_FLAG_VAR)) continue;
        Access a = call_import_access(p, callee, entry->symbol, NULL);
        if (a.kind == UNKNOWN) { defer(p, BINDING_DEFER_CALL_EFFECT); continue; }
        if (a.kind != WRITABLE) {
            if (standard_io_procedure(routine->standard) || routine->standard == STANDARD_IO_FLUSH ||
                routine->standard == STANDARD_IO_READ_LINE || routine->standard == STANDARD_IO_WRITE_FIELD ||
                routine->standard == STANDARD_IO_WRITE_TEXT) {
                diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                                "IO %s requires writable access; import var IO in this scope",
                                routine->standard == STANDARD_READ || routine->standard == STANDARD_READ_LN ||
                                routine->standard == STANDARD_IO_READ_LINE ?
                                "input" : "output");
                access_note(p, a);
                continue;
            }
            if (standard_file_operation(routine->standard)) {
                diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                    "file operation '%s' requires writable access to its receiver", routine->name);
                access_note(p, a);
                continue;
            }
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                            semantic_call_report_section(routine) == REPORT_NONE ? REPORT_NONE : REPORT_CONSTANTS_VARIABLES,
                            "call of '%s' requires writable access to imported variable '%s'",
                            routine->name, entry->symbol->name);
            access_note(p, a);
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, entry->span,
                            "var import of '%s' is here", entry->symbol->name);
        }
    }
}

/* Only containment in a whole collection is decided here. Two objects in
 * that collection still require their evaluated pointer identities. */
static AstNode *main_collection(BindingPass *p, AstNode *node, AstNode *selection)
{
    NodeChain node_chain = {0};
    while (node_chain_visit(&node_chain, node)) {
        if (semantic_expression_type(p->context, node).kind == TYPE_COLLECTION) return node;
        if (node->kind == AST_DEREFERENCE) {
            AstNode *pointer = node->as.dereference.operand;
            return semantic_pointer_collection_site(
                semantic_expression_type(p->context, pointer), pointer, selection);
        }
        if (node->kind == AST_SELECT) node = node->as.select.base;
        else if (node->kind == AST_APPLY) node = node->as.apply.callee;
        else if (node->kind == AST_NAME && node->symbol && node->symbol->declaration &&
                 node->symbol->declaration->kind == AST_BINDING)
            node = node->symbol->declaration->as.binding.value;
        else break;
    }
    return NULL;
}

static bool owns_collection(BindingPass *p, AstNode *value)
{
    TypeKind kind = semantic_expression_type(p->context, value).kind;
    return kind == TYPE_COLLECTION || ((kind == TYPE_ARRAY || kind == TYPE_RECORD || kind == TYPE_OTHER) &&
        semantic_type_has_collection_state(p->context, value));
}

static ScalarTypeEquality collection_reference_relation(BindingPass *p, AstNode *a, AstNode *b)
{
    AstNode selected_a = {0}, selected_b = {0};
    AstNode *ca = main_collection(p, a, &selected_a), *cb = main_collection(p, b, &selected_b);
    ScalarTypeEquality relation = SCALAR_TYPES_DIFFERENT;
    if (cb && owns_collection(p, a))
        relation = semantic_collection_part_relation(p->context, cb, a);
    if (relation == SCALAR_TYPES_EQUAL) return relation;
    if (ca && owns_collection(p, b)) {
        ScalarTypeEquality reverse = semantic_collection_part_relation(p->context, ca, b);
        if (reverse == SCALAR_TYPES_EQUAL || relation == SCALAR_TYPES_DIFFERENT) relation = reverse;
    }
    return relation;
}

typedef struct ReferenceArgument {
    AstNode *actual;
} ReferenceArgument;

static bool collection_argument_overlap(BindingPass *p, AstNode *actual,
    ReferenceArgument *previous, size_t count, DiagnosticReportSection section)
{
    for (size_t i = 0; i < count; i++) {
        AstNode *prior = previous[i].actual;
        ScalarTypeEquality same = collection_reference_relation(p, actual, prior);
        if (same == SCALAR_TYPES_UNKNOWN) { defer(p, BINDING_DEFER_ARGUMENT_OVERLAP); continue; }
        if (same != SCALAR_TYPES_EQUAL) continue;
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(actual), section,
            "reference arguments overlap through a collection");
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, position(prior),
            "previous overlapping argument is here");
        return false;
    }
    return true;
}

static void collection_import_overlap(BindingPass *p, AstNode *callee, AstNode *actual, Symbol *routine)
{
    for (ScopeImport *entry = routine->declaration->scope->imports; entry; entry = entry->next) {
        if (!semantic_symbol_is_variable(entry->symbol)) continue;
        AstNode imported = {.kind = AST_NAME, .symbol = entry->symbol,
            .scope = actual->scope, .span = entry->span};
        if (!owns_collection(p, &imported) && !owns_collection(p, actual)) continue;
        if (callee->kind == AST_SELECT) {
            AstNode *owner = NULL;
            (void)call_import_access(p, callee, entry->symbol, &owner);
            if (!owner) { defer(p, BINDING_DEFER_IMPORT_RECEIVER); continue; }
            imported = (AstNode){.kind = AST_SELECT, .symbol = entry->symbol,
                .scope = actual->scope, .span = entry->span,
                .as.select = {.base = owner, .field = entry->symbol->name, .length = entry->symbol->length}};
        }
        ScalarTypeEquality same = collection_reference_relation(p, actual, &imported);
        if (same == SCALAR_TYPES_UNKNOWN) { defer(p, BINDING_DEFER_IMPORT_OVERLAP); continue; }
        if (same != SCALAR_TYPES_EQUAL) continue;
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(actual),
            semantic_call_report_section(routine) == REPORT_NONE ? REPORT_NONE : REPORT_BINDING,
            "reference argument overlaps an imported variable through a collection");
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, entry->span,
            "imported variable '%s' is here", entry->symbol->name);
        return;
    }
}

/* Imports and exports use the same collection containment relation. */
static void collection_reference_pairs(BindingPass *p, AstNode *owner,
    ScopeImport *bindings, bool exported)
{
    Scope *scope = owner->scope;
    for (ScopeImport *i = bindings; i; i = i->next) {
        if (!semantic_symbol_is_variable(i->symbol)) continue;
        AstNode current = {.kind = AST_NAME, .symbol = i->symbol, .scope = scope, .span = i->span};
        for (ScopeImport *prior = bindings; prior != i; prior = prior->next) {
            if (!semantic_symbol_is_variable(prior->symbol)) continue;
            AstNode previous = {.kind = AST_NAME, .symbol = prior->symbol,
                .scope = scope, .span = prior->span};
            if (!owns_collection(p, &current) && !owns_collection(p, &previous)) continue;
            ScalarTypeEquality relation = collection_reference_relation(p, &current, &previous);
            if (relation == SCALAR_TYPES_UNKNOWN) {
                defer(p, exported ? BINDING_DEFER_EXPORT_PAIRS : BINDING_DEFER_IMPORT_PAIRS);
                continue;
            }
            if (relation != SCALAR_TYPES_EQUAL) continue;
            ScopeImport *later = i, *earlier = prior;
            if (i->span.file_name == prior->span.file_name &&
                i->span.start.byte_offset < prior->span.start.byte_offset) {
                later = prior; earlier = i;
            }
            diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, later->span, REPORT_BINDING,
                exported ? "exported variables overlap through a collection" :
                "imported variables overlap through a collection");
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, earlier->span,
                exported ? "previous overlapping export '%s' is here" :
                "previous overlapping import '%s' is here", earlier->symbol->name);
            return;
        }
    }
}

static void collection_export_pairs(BindingPass *p, AstNode *owner)
{
    AstNode *exports = owner->as.type_form.exports;
    size_t count = 0;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next)
        if (semantic_symbol_is_variable(item->as.export.target->symbol)) count++;
    if (count < 2) return;
    ScopeImport *bindings = calloc(count, sizeof(*bindings));
    if (!bindings) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, owner->span,
            "out of memory while checking exported references");
        p->failed = true;
        return;
    }
    size_t n = 0;
    for (AstNode *item = exports->as.list.items; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (!semantic_symbol_is_variable(target->symbol)) continue;
        bindings[n] = (ScopeImport){.symbol = target->symbol, .span = target->span,
            .flags = item->flags, .next = n + 1 < count ? &bindings[n + 1] : NULL};
        n++;
    }
    collection_reference_pairs(p, owner, bindings, true);
    free(bindings);
}

static void call(BindingPass *p, AstNode *callee, AstNode *arguments)
{
    Symbol *routine = callee->symbol;
    if (scalar_standard_symbol(routine)) return;
    if (!routine) {
        if (callee->kind == AST_NAME || callee->kind == AST_SELECT) defer(p, BINDING_DEFER_CALL_TARGET);
        return;
    }
    if (routine->kind != SYMBOL_PROCEDURE && routine->kind != SYMBOL_FUNCTION) return;
    if (routine->standard >= STANDARD_COLLECTION_INDEX && routine->standard <= STANDARD_COLLECTION_FREE) {
        if (routine->standard != STANDARD_COLLECTION_INDEX && callee->kind == AST_SELECT) {
            named_variable(p, callee->as.select.base, true, "collection operation");
            if (arguments) named_variable(p, arguments, true, "collection pointer argument");
            AstNode *shape = semantic_component_shape(p->context, callee->as.select.base);
            Symbol *zone = shape && shape->as.type_form.zone ? shape->as.type_form.zone->symbol :
                (Symbol *)scope_find_local(p->context->predefined, "systemZone", 10);
            AstNode name = {.kind = AST_NAME, .symbol = zone, .scope = callee->scope, .span = callee->span};
            named_variable(p, &name, true, "collection zone");
        }
        return;
    }
    if ((standard_io_query(routine->standard) || routine->standard == STANDARD_IO_FLUSH) && callee->kind != AST_SELECT)
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                        "standard I/O operations must be called through IO");
    if (standard_io_procedure(routine->standard)) {
        if (callee->kind != AST_SELECT)
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                            "standard I/O operations must be called through IO");
        else call_effects(p, callee, routine);
        if (routine->standard == STANDARD_READ || routine->standard == STANDARD_READ_LN)
            for (AstNode *a = arguments; a; a = a->next)
                named_variable(p, a, true, "input argument");
        return;
    }
    /* A type namespace supplies no instance for its own variable imports.
     * Saved outer receivers are resolved later by capture preparation. */
    if (callee->kind == AST_SELECT && semantic_expression_type(p->context, callee->as.select.base).denotes_type) {
        Scope *module = routine->declaration->scope->parent;
        for (ScopeImport *entry = routine->declaration->scope->imports; entry; entry = entry->next)
            if (semantic_symbol_is_variable(entry->symbol) && module_member_scope(entry->symbol->scope, module)) {
                diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                    routine->standard == STANDARD_NONE ? REPORT_MODULE_IMPORTING : REPORT_NONE,
                    "module state requires a module instance");
                diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, routine->span,
                    "routine '%s' requires an instance of its declaring module", routine->name);
                return;
            }
    }
    const FileDataOperation *file = semantic_file_data_operation(routine->standard);
    if (file) {
        if (callee->kind != AST_SELECT) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                "file operations must be called through an instance");
            return;
        }
        size_t count = 0, reference_count = 0;
        ReferenceArgument references[4];
        for (AstNode *arg = arguments; arg; arg = arg->next, count++) {
            if (count >= file->arguments || !(file->writable_arguments & (1u << count))) continue;
            size_t errors = p->context->diagnostics.errors;
            named_variable(p, arg, true, "file output parameter");
            if (p->context->diagnostics.errors != errors) continue;
            if (collection_argument_overlap(p, arg, references, reference_count, REPORT_NONE))
                collection_import_overlap(p, callee, arg, routine);
            references[reference_count++] = (ReferenceArgument){arg};
        }
        if (count != file->arguments)
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                "file operation '%s' expects %zu arguments, found %zu", file->name, file->arguments, count);
        call_effects(p, callee, routine);
        return;
    }
    AstNode *params = routine->declaration->as.declaration.parameters;
    AstNode *actual = arguments;
    size_t expected = 0, given = 0, reference_count = 0;
    bool collection_arguments = false;
    for (AstNode *arg = actual; arg; arg = arg->next) {
        given++;
        collection_arguments |= owns_collection(p, arg);
    }
    ReferenceArgument *references = collection_arguments ? calloc(given, sizeof(*references)) : NULL;
    if (collection_arguments && !references) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
            "out of memory while checking collection reference arguments");
        p->failed = true;
        return;
    }
    for (AstNode *group = params ? params->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name; name = name->next) {
            expected++;
            if (!actual) continue;
            if (group->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)) {
                size_t errors = p->context->diagnostics.errors;
                named_variable_report(p, actual, (group->flags & AST_FLAG_VAR) != 0,
                               group->flags & AST_FLAG_VAR ? "var argument" : "readonly argument",
                               REPORT_BINDING);
                if (p->context->diagnostics.errors != errors)
                    diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                                    "parameter '%s' of '%s' is declared here",
                                    name->as.text.data, routine->name);
                else {
                    if (!references || collection_argument_overlap(p, actual, references, reference_count,
                        semantic_call_report_section(routine) == REPORT_NONE ? REPORT_NONE : REPORT_BINDING))
                        collection_import_overlap(p, callee, actual, routine);
                    if (references) references[reference_count++] = (ReferenceArgument){actual};
                }
            }
            actual = actual->next;
        }
    if (expected != given) {
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, position(callee),
                        semantic_call_report_section(routine),
                        "routine '%s' expects %zu argument%s, found %zu",
                        routine->name, expected, expected == 1 ? "" : "s", given);
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, routine->span,
                        "routine '%s' is declared here", routine->name);
    }
    free(references);
    call_effects(p, callee, routine);
}

static void push(BindingPass *p, AstNode *node)
{
    if (!node || p->failed) return;
    if (p->count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 64;
        AstNode **pending = capacity < p->capacity ||
            capacity > (size_t)-1 / sizeof(*pending) ? NULL :
            realloc(p->pending, capacity * sizeof(*pending));
        if (!pending) {
            diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                            "out of memory while checking variable bindings");
            p->failed = true;
            return;
        }
        p->pending = pending;
        p->capacity = capacity;
    }
    p->pending[p->count++] = node;
}

bool semantic_check_bindings(SemanticContext *context)
{
    context->deferred_bindings = 0;
    for (size_t i = 0; i < BINDING_DEFER_COUNT; i++) context->binding_deferrals[i] = 0;
    BindingPass p = {.context = context};
    push(&p, context->program);
    while (p.count && !p.failed) {
        AstNode *node = p.pending[--p.count];
        push(&p, node->next);
        if (node->kind == AST_IMPORT || node->kind == AST_INCLUDE) continue;
        if (node->kind == AST_NAME && node->symbol &&
            !(source_same_file(node->span, node->symbol->span) &&
              node->span.start.byte_offset == node->symbol->span.start.byte_offset))
            (void)named_access(&p, node->symbol, node->scope, node->span);
        else if (node->kind == AST_DEREFERENCE) {
            Symbol *root = binding_main(&p, node);
            if (root && !nested_main_access(&p, node, root))
                (void)named_access(&p, root, node->scope, node->span);
        }
        if (node->kind == AST_SELECT && node->symbol && node->symbol->standard == STANDARD_STORAGE_ADDRESS) {
            Scope *module = node->scope;
            while (module && module->kind != SCOPE_MODULE) module = module->parent;
            if (!module || !(module->owner->flags & AST_FLAG_MACHINE))
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->as.select.field_span,
                    REPORT_MACHINE_DEPENDENCY,
                    "StorageUnit address requires a machine-dependent enclosing module");
            else require_variable(&p, node->as.select.base, false, "StorageUnit address", REPORT_NONE);
        }
        if (node->kind == AST_BIND_DECL) binding_pairs(&p, node->as.list.items);
        if (node->kind == AST_ASSIGN) {
            Access a = access(&p, node->as.assignment.target, NULL);
            if (a.kind == WRITABLE) counted_assignment_zone(&p, node);
            if (a.kind == UNKNOWN) defer(&p, BINDING_DEFER_ASSIGNMENT_ACCESS);
            else if (a.kind != WRITABLE) {
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR,
                    position(node->as.assignment.target), REPORT_ASSIGNMENT_STATEMENTS,
                    a.kind == READONLY ? "assignment target is readonly" :
                    a.kind == CONSTANT ? "assignment target is a constant" :
                    "assignment target is not a writable variable");
                access_note(&p, a);
            }
        } else if (node->kind == AST_BINDING ||
                   (node->kind == AST_DISCRIMINANT && (node->flags & AST_FLAG_BOUND))) {
            named_variable_report(&p, node->as.binding.value, (node->flags & AST_FLAG_VAR) != 0,
                           node->flags & AST_FLAG_VAR ? "var binding" : "readonly binding", REPORT_BINDING);
        } else if (node->kind == AST_APPLY)
            call(&p, node->as.apply.callee, node->as.apply.arguments);
        else if (node->kind == AST_CALL_STATEMENT &&
                 node->as.single.value->kind != AST_APPLY)
            call(&p, node->as.single.value, NULL);
        else if (node->kind == AST_MODULE_TYPE) {
            imports(&p, node, node->as.type_form.imports);
            collection_export_pairs(&p, node);
        }
        else if (node->kind == AST_ROUTINE_BODY)
            imports(&p, node, node->as.routine.imports);
        else if (node->kind == AST_EXPORT_ITEM && node->as.export.target->kind == AST_NAME) {
            AstNode *target = node->as.export.target;
            Access a = declared(target->symbol);
            if (target->binding_restriction && variable(a))
                a = (Access){READONLY, target->binding_restriction->span};
            if (target->symbol && semantic_symbol_is_variable(target->symbol) &&
                target->symbol->scope->kind == SCOPE_RECORD &&
                (target->symbol->scope->owner->flags & AST_FLAG_MACHINE))
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, target->span,
                    REPORT_MACHINE_RECORD_TYPES,
                    "machine record variable fields cannot be exported");
            binding_mode(&p, target, node->flags, a, "export", REPORT_MODULE_EXPORTING);
        } else if (node->kind == AST_PARAMETER && node->scope->owner &&
                   node->scope->owner->kind == AST_FUNCTION_DECL &&
                   (node->flags & (AST_FLAG_VAR | AST_FLAG_READONLY)))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, node->span,
                            REPORT_FUNCTION_DECLARATIONS,
                            "a function must not have var or readonly parameters");
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t i = count; i > 0;) push(&p, children[--i]);
    }
    free(p.pending);
    return !p.failed && context->diagnostics.errors == 0;
}
