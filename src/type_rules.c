#include "semantic.h"
#include "node_chain.h"
#include "ast_pairs.h"
#include "worklist.h"
#include "real_math.h"
#include "type_access.h"
#include <stdlib.h>
#include <string.h>

typedef struct TypeTask {
    AstNode *node, *definition, *module;
    unsigned markers;
    bool variables_allowed, declaration_name, callee, routine_value, type_namespace;
} TypeTask;
typedef struct TypePass {
    SemanticContext *context;
    TypeTask *pending;
    size_t count, capacity;
    bool failed;
} TypePass;

enum { TYPE_UNKNOWN_ARGUMENT = 1, TYPE_PARAMETER_ARGUMENT = 2 };

/* Follow direct forwarding to other prototypes, keeping each formal's
 * identity. A marker is not a value: arithmetic, initializers and assertions
 * involving that formal are therefore not tag-only uses. */
static bool prototype_tag_only(SemanticContext *context, Symbol *prototype, AstNode *formal)
{
    AstPairs pending = {0}, visited = {0};
    bool tag = false, valid = true, memory = false;
    if (!ast_pairs_push(&pending, prototype->declaration, formal) ||
        !ast_pairs_push(&pending, prototype->definition, formal)) goto allocation;
    while (pending.count && valid) {
        AstPair task = pending.items[--pending.count];
        AstNode *node = task.left, *parameter = task.right;
        if (!node) continue;
        bool seen = false;
        for (size_t i = 0; i < visited.count; i++)
            if (visited.items[i].left == node && visited.items[i].right == parameter) { seen = true; break; }
        if (seen) continue;
        if (!ast_pairs_push(&visited, node, parameter)) goto allocation;
        if (node->kind == AST_IMPORT || node->kind == AST_EXPORTS) continue;
        if (node->kind == AST_NAME && node->symbol == parameter->symbol) { valid = false; break; }
        if ((node->kind == AST_NAME || node->kind == AST_SELECT) && node->symbol &&
            node->symbol->kind == SYMBOL_TYPE) {
            AstNode *definition = node->symbol->definition ? node->symbol->definition : node->symbol->declaration;
            if (!ast_pairs_push(&pending, definition, parameter)) goto allocation;
        }
        if (node->kind == AST_APPLY) {
            Symbol *callee = node->as.apply.callee->symbol;
            AstNode *declaration = callee && callee->kind == SYMBOL_TYPE ? callee->declaration : NULL;
            AstNode *groups = declaration && declaration->kind == AST_TYPE_DECL ? declaration->as.declaration.parameters : NULL;
            AstNode *group = groups ? groups->as.list.items : NULL;
            AstNode *name = group ? group->as.declaration.names : NULL;
            for (AstNode *actual = node->as.apply.arguments; actual; actual = actual->next) {
                if (name && actual->kind == AST_NAME && actual->symbol == parameter->symbol) {
                    if (!ast_pairs_push(&pending, declaration, name) ||
                        !ast_pairs_push(&pending, callee->definition, name)) goto allocation;
                } else if (!ast_pairs_push(&pending, actual, parameter)) goto allocation;
                if (name) name = name->next;
                if (!name && group) { group = group->next; name = group ? group->as.declaration.names : NULL; }
            }
            if (!ast_pairs_push(&pending, node->as.apply.callee, parameter)) goto allocation;
            continue;
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t i = 0; i < count; i++) {
            AstNode *child = children[i];
            if ((node->kind == AST_TYPE_DECL || node->kind == AST_PARAMETER ||
                 node->kind == AST_VAR_DECL || node->kind == AST_CONST_DECL ||
                 node->kind == AST_FUNCTION_DECL || node->kind == AST_PROCEDURE_DECL ||
                 node->kind == AST_RESULT) && child == node->as.declaration.names) continue;
            if (node->kind == AST_VARIANT && child == node->as.variant.tag &&
                child->kind == AST_NAME && child->symbol == parameter->symbol) { tag = true; continue; }
            for (; child; child = child->next)
                if (!ast_pairs_push(&pending, child, parameter)) goto allocation;
        }
    }
    goto done;
allocation:
    memory = true;
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, formal->span,
        "out of memory while checking prototype tag uses");
done:
    ast_pairs_dispose(&pending); ast_pairs_dispose(&visited);
    return !memory && valid && tag;
}

static bool prototype_parameter_marker(AstNode *node)
{
    if (node->kind != AST_ACTUAL || strcmp(node->as.text.data, "parameter")) return false;
    for (Scope *scope = node->scope; scope; scope = scope->parent) {
        if (scope->kind == SCOPE_ROUTINE) return false;
        if (scope->kind == SCOPE_PROTOTYPE) return true;
    }
    return false;
}


static void prototype_arguments(TypePass *pass, TypeTask task)
{
    AstNode *node = task.node;
    Symbol *symbol = node->symbol;
    if (!task.callee && !task.declaration_name && (node->kind == AST_NAME || node->kind == AST_SELECT) &&
        symbol && symbol->kind == SYMBOL_TYPE && symbol->declaration &&
        symbol->declaration->kind == AST_TYPE_DECL && symbol->declaration->as.declaration.parameters) {
        if (symbol->standard == STANDARD_STRING)
            diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR, node->span, REPORT_ARRAY_TYPES,
                "String prototype requires one length argument");
        else diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
            REPORT_PROTOTYPES,
            "prototype '%s' requires actual parameters", symbol->name);
    }
    const RealMathOperation *real = real_math_operation(symbol);
    if (real && !task.callee && !task.declaration_name &&
        (node->kind == AST_NAME || node->kind == AST_SELECT))
        diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_ERROR, node->span,
            "RealMath.%s requires %u argument%s", real->name, real->arguments,
            real->arguments == 1 ? "" : "s");
    if (node->kind != AST_APPLY) return;
    Symbol *callee = node->as.apply.callee->symbol;
    AstNode *declaration = callee && callee->kind == SYMBOL_TYPE ? callee->declaration : NULL;
    AstNode *parameters = declaration && declaration->kind == AST_TYPE_DECL ? declaration->as.declaration.parameters : NULL;
    AstNode *actual = node->as.apply.arguments;
    for (AstNode *group = parameters ? parameters->as.list.items : NULL; group; group = group->next)
        for (AstNode *name = group->as.declaration.names; name && actual; name = name->next, actual = actual->next) {
            if (actual->kind != AST_ACTUAL) continue;
            const char *marker = actual->as.text.data, *error = NULL;
            DiagnosticReportSection section = REPORT_PROTOTYPES;
            if (!strcmp(marker, "unknown") && !(task.markers & TYPE_UNKNOWN_ARGUMENT))
                error = "'unknown' requires a collection object type";
            else if (!strcmp(marker, "parameter") && !(task.markers & TYPE_PARAMETER_ARGUMENT) &&
                !prototype_parameter_marker(actual)) {
                error = "'parameter' requires a routine parameter type";
                section = REPORT_ROUTINE_DECLARATIONS;
            }
            else if (!strcmp(marker, "any") && !prototype_tag_only(pass->context, callee, name))
                error = "'any' requires a prototype parameter used only as a variant tag";
            if (error) {
                diagnostic_emit_report(&pass->context->diagnostics, DIAGNOSTIC_ERROR, actual->span, section, "%s", error);
                diagnostic_emit(&pass->context->diagnostics, DIAGNOSTIC_NOTE, name->span,
                    "prototype parameter '%s' is declared here", name->as.text.data);
            }
        }
}

static bool local_to(Symbol *symbol, AstNode *definition)
{
    return source_same_file(symbol->span, definition->span) &&
        symbol->span.start.byte_offset >= definition->span.start.byte_offset &&
        symbol->span.start.byte_offset < definition->span.end.byte_offset;
}

static bool typed_declaration(AstNode *node)
{
    return node->kind == AST_TYPE_DECL || node->kind == AST_VAR_DECL ||
        node->kind == AST_CONST_DECL || node->kind == AST_PARAMETER || node->kind == AST_RESULT;
}


static void function_call(TypePass *p, AstNode *node, Symbol *symbol)
{
    if (!symbol || symbol->kind != SYMBOL_FUNCTION || !symbol->declaration) return;
    if (standard_io_query(symbol->standard)) {
        SourceSpan where = node->kind == AST_SELECT ? node->as.select.field_span : node->span;
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, where,
                        "type definition must not call IO.%s because it depends on standard input",
                        symbol->name);
        return;
    }
    for (ScopeImport *entry = symbol->declaration->scope->imports; entry; entry = entry->next) {
        if (!semantic_symbol_is_variable(entry->symbol)) continue;
        SourceSpan where = node->kind == AST_SELECT ? node->as.select.field_span : node->span;
        diagnostic_emit_report(&p->context->diagnostics, DIAGNOSTIC_ERROR, where,
                        REPORT_TYPES,
                        "type definition must not call function '%s' because it imports variable '%s'",
                        symbol->name, entry->symbol->name);
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_NOTE, entry->span,
                        "variable import dependency is established here");
        return;
    }
}

static void push(TypePass *p, TypeTask task)
{
    if (!task.node || p->failed) return;
    TypeTask *pending = worklist_reserve(p->pending, &p->capacity,
        p->count, 1, sizeof(*pending));
    if (!pending) {
        diagnostic_emit(&p->context->diagnostics, DIAGNOSTIC_ERROR, task.node->span,
                        "out of memory while checking type-definition dependencies");
        p->failed = true;
        return;
    }
    p->pending = pending;
    p->pending[p->count++] = task;
}

typedef enum MachineFieldRepresentation {
    MACHINE_FIELD_UNSPECIFIED, MACHINE_FIELD_SUPPORTED, MACHINE_FIELD_POINTER
} MachineFieldRepresentation;

static MachineFieldRepresentation machine_standard_type(SemanticContext *context, AstNode *type)
{
    NodeChain chain = {0};
    while (node_chain_visit(&chain, type)) {
        if (type->kind == AST_SYMBOL)
            return semantic_expression_type(context, type).kind == TYPE_STORAGE_UNIT ? MACHINE_FIELD_SUPPORTED : MACHINE_FIELD_UNSPECIFIED;
        if (type->kind == AST_NAME || type->kind == AST_SELECT) {
            Symbol *symbol = type->symbol;
            if (!symbol) return MACHINE_FIELD_SUPPORTED; /* Member resolution owns unresolved names. */
            if (symbol->scope == context->predefined &&
                (!strcmp(symbol->name, "Boolean") || !strcmp(symbol->name, "Char"))) return MACHINE_FIELD_SUPPORTED;
            AstNode *declaration = symbol->definition ? symbol->definition : symbol->declaration;
            type = declaration && declaration->kind == AST_TYPE_DECL ? declaration->as.declaration.type : NULL;
        } else if (type->kind == AST_APPLY) {
            AstNode *shape = semantic_instantiate_application(context, type);
            if (!shape) shape = semantic_component_shape(context, type);
            if (shape == type) return MACHINE_FIELD_UNSPECIFIED;
            type = shape;
        } else if (type->kind == AST_POINTER_TYPE) return MACHINE_FIELD_POINTER;
        else if (type->kind == AST_ENUMERATION) return MACHINE_FIELD_SUPPORTED;
        else if (type->kind == AST_RANGE) return
            constant_classify(type->as.range.lower, &context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
            constant_classify(type->as.range.upper, &context->diagnostics) == CONSTANT_CLASS_MANIFEST ?
            MACHINE_FIELD_SUPPORTED : MACHINE_FIELD_UNSPECIFIED;
        else if (type->kind == AST_RECORD_TYPE) return (type->flags & AST_FLAG_MACHINE) ? MACHINE_FIELD_SUPPORTED : MACHINE_FIELD_UNSPECIFIED;
        else if (type->kind == AST_ARRAY_TYPE || type->kind == AST_SET_TYPE) type = type->as.type_form.element;
        else return MACHINE_FIELD_UNSPECIFIED;
    }
    return MACHINE_FIELD_UNSPECIFIED;
}

static ExpressionType converter_type(SemanticContext *context, AstNode *syntax)
{
    AstNode *shape = syntax;
    NodeChain shape_chain = {0};
    while (node_chain_visit(&shape_chain, shape)) {
        if (shape->kind == AST_APPLY) {
            AstNode *instance = semantic_instantiate_application(context, shape);
            if (instance) {
                ExpressionType result = semantic_expression_type(context, instance);
                (void)semantic_expression_type(context, syntax);
                return result;
            }
            break;
        }
        Symbol *symbol = shape->kind == AST_NAME || shape->kind == AST_SELECT ? shape->symbol : NULL;
        AstNode *declaration = symbol && symbol->kind == SYMBOL_TYPE ?
            (symbol->definition ? symbol->definition : symbol->declaration) : NULL;
        if (!declaration || declaration->kind != AST_TYPE_DECL) break;
        shape = declaration->as.declaration.type;
    }
    return semantic_expression_type(context, syntax);
}

static bool converter_dependent_type(SemanticContext *context, AstNode *syntax)
{
    if (syntax->kind == AST_SYMBOL) return true; /* Native routine entry. */
    NodeChain chain = {0};
    while (node_chain_visit(&chain, syntax)) {
        ExpressionType type = converter_type(context, syntax);
        if (type.kind == TYPE_ARRAY || type.kind == TYPE_SET) {
            if (type.kind == TYPE_ARRAY && (type.identity->flags & AST_FLAG_PACKED)) return true;
            syntax = type.identity->as.type_form.element;
            continue;
        }
        if (type.kind == TYPE_STORAGE_UNIT) return true;
        if (type.kind == TYPE_RECORD && type.identity) return !(type.identity->flags & AST_FLAG_MACHINE);
        if (type.kind == TYPE_OTHER) {
            AstNode *shape = semantic_component_shape(context, syntax);
            return shape && shape->kind == AST_MODULE_TYPE;
        }
        if (type.denotes_type && type.kind == TYPE_INTEGER && type.range) {
            ConstantValue lower = constant_evaluate(type.range->as.range.lower, &context->diagnostics);
            return lower.kind != CONSTANT_INTEGER || lower.negative;
        }
        return false;
    }
    return false;
}

static void converter_rules(SemanticContext *context, AstNode *converter)
{
    bool source_dependent = converter_dependent_type(context, converter->as.converter.source_type);
    bool target_dependent = converter_dependent_type(context, converter->as.converter.target_type);
    bool dependent = source_dependent || target_dependent;
    Scope *module = converter->scope;
    while (module && module->kind != SCOPE_MODULE) module = module->parent;
    if (dependent && (!module || !(module->owner->flags & AST_FLAG_MACHINE)))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, converter->span,
            semantic_converter_report_section(context, converter),
            "converter with an implementation-dependent representation requires a machine-dependent enclosing module");
}

static void machine_code_rules(SemanticContext *context, AstNode *code)
{
    Scope *module = code->scope;
    while (module && module->kind != SCOPE_MODULE) module = module->parent;
    if (!module || !(module->owner->flags & AST_FLAG_MACHINE))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, code->span, REPORT_MACHINE_DEPENDENCY,
            "machine code body requires a machine-dependent enclosing module");
    for (AstNode *item = code->as.list.items; item; item = item->next) {
        ConstantValue byte = constant_evaluate(item, &context->diagnostics);
        ConstantClass classification = constant_classify(item, &context->diagnostics);
        if (classification != CONSTANT_CLASS_MANIFEST ||
            byte.kind != CONSTANT_INTEGER || byte.negative || byte.magnitude > 255)
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, item->span,
                classification != CONSTANT_CLASS_MANIFEST || byte.kind != CONSTANT_INTEGER ?
                    semantic_constant_report_section(context, item, byte, REPORT_ROUTINE_DECLARATIONS) : REPORT_NONE,
                "machine code byte requires a manifest Integer in 0 .. 255");
    }
}

static void machine_module_rules(SemanticContext *context, AstNode *module)
{
    Scope *parent = module->scope ? module->scope->parent : NULL;
    while (parent && parent->kind != SCOPE_MODULE) parent = parent->parent;
    if (parent && !(parent->owner->flags & AST_FLAG_MACHINE))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, module->span, REPORT_MACHINE_DEPENDENCY,
            "machine-dependent module declaration requires a machine-dependent enclosing module");
}

static void record_module_rules(SemanticContext *context, AstNode *module)
{
    for (Scope *scope = module->scope ? module->scope->parent : NULL;
         scope; scope = scope->parent) {
        if (scope->kind == SCOPE_MODULE) break;
        if (scope->kind == SCOPE_RECORD) {
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, module->span, REPORT_RECORD_TYPES,
                "module type definition must not appear inside a record definition");
            break;
        }
    }
}

static void machine_record_rules(SemanticContext *context, AstNode *record)
{
    Scope *module = record->scope;
    while (module && module->kind != SCOPE_MODULE) module = module->parent;
    if (!module || !(module->owner->flags & AST_FLAG_MACHINE))
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, record->span, REPORT_MACHINE_DEPENDENCY,
            "machine-dependent record requires a machine-dependent enclosing module");
    if (record->as.type_form.alignment) {
        AstNode *alignment = record->as.type_form.alignment;
        ConstantValue value = constant_evaluate(alignment, &context->diagnostics);
        if (constant_classify(alignment, &context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
            value.kind != CONSTANT_INTEGER || value.negative || !value.magnitude ||
            (value.magnitude & (value.magnitude - 1)))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, alignment->span,
                semantic_constant_report_section(context, alignment, value, REPORT_MACHINE_RECORD_TYPES),
                "machine record alignment requires a positive manifest power of two");
    }
    AstNode *last = NULL;
    for (AstNode *field = record->as.type_form.members; field; field = field->next)
        if (field->kind == AST_VAR_DECL) last = field;
    for (AstNode *field = record->as.type_form.members; field; field = field->next) {
        if (field->kind != AST_VAR_DECL) continue;
        AstNode *address = field->as.declaration.address;
        if (!address) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, field->span,
                "machine record variable fields require an at specification");
            continue;
        }
        ConstantValue at = constant_evaluate(address->as.address.value, &context->diagnostics);
        if (constant_classify(address->as.address.value, &context->diagnostics) != CONSTANT_CLASS_MANIFEST ||
            at.kind != CONSTANT_INTEGER || at.negative)
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, address->span,
                semantic_constant_report_section(context, address->as.address.value, at, REPORT_MACHINE_RECORD_TYPES),
                "machine record field position requires a nonnegative manifest Integer");
        MachineFieldRepresentation representation = machine_standard_type(context, field->as.declaration.type);
        if (representation != MACHINE_FIELD_SUPPORTED)
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, field->as.declaration.names->span,
                representation == MACHINE_FIELD_POINTER ?
                "machine record fields containing pointers are outside the supported machine profile" :
                "machine record field requires a specified standard representation");
        if (address->as.address.bits && field != last) {
            AstNode *bits = address->as.address.bits->as.single.value;
            AstNode *bound = bits->as.range.lower;
            ConstantClass classification = constant_classify(bound, &context->diagnostics);
            if (classification == CONSTANT_CLASS_MANIFEST) {
                bound = bits->as.range.upper;
                classification = constant_classify(bound, &context->diagnostics);
            }
            if (classification != CONSTANT_CLASS_MANIFEST)
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, bits->span,
                    semantic_constant_report_section(context, bound,
                        constant_evaluate(bound, &context->diagnostics), REPORT_MACHINE_RECORD_TYPES),
                    "only the last machine record variable field may have nonmanifest bit bounds");
        }
    }
}

bool semantic_check_type_rules(SemanticContext *context)
{
    TypePass p = {.context = context};
    push(&p, (TypeTask){.node = context->program});
    while (p.count && !p.failed) {
        TypeTask task = p.pending[--p.count];
        AstNode *n = task.node;
        TypeTask sibling = task;
        sibling.node = n->next;
        push(&p, sibling);
        if (n->kind == AST_IMPORT || n->kind == AST_EXPORTS || n->kind == AST_INCLUDE) continue;
        prototype_arguments(&p, task);
        if (n->kind == AST_PARAMETER && n->scope && n->scope->kind == SCOPE_PROTOTYPE &&
            semantic_type_has_final_action(context, n->as.declaration.type))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->as.declaration.type->span, REPORT_PROTOTYPES,
                "prototype parameter type must be assignable; it contains a module final action");
        if (n->kind == AST_ENUMERATION &&
            (!n->as.enumeration.values || !n->as.enumeration.values->next))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span,
                REPORT_ENUMERATED_TYPES,
                "enumerated type requires at least two values");
        if (prototype_parameter_marker(n))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_ROUTINE_DECLARATIONS,
                "'parameter' requires a routine parameter type, not a prototype declaration");
        if (n->kind == AST_CONVERTER_DECL) converter_rules(context, n);
        if (n->kind == AST_CODE) machine_code_rules(context, n);
        if (n->kind == AST_MODULE_TYPE) {
            record_module_rules(context, n);
            if (n->flags & AST_FLAG_MACHINE) machine_module_rules(context, n);
        }
        semantic_fixed_address_rules(context, n);
        if (n->kind == AST_RECORD_TYPE && (n->flags & AST_FLAG_MACHINE)) machine_record_rules(context, n);
        if (n->kind == AST_TYPE_DECL && n->as.declaration.parameters && n->as.declaration.type &&
            n->as.declaration.type->kind == AST_RECORD_TYPE && (n->as.declaration.type->flags & AST_FLAG_MACHINE))
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_MACHINE_RECORD_TYPES,
                "machine-dependent record must not define a prototype");
        if (task.module && n->kind == AST_NAME && !task.declaration_name &&
            !task.variables_allowed && semantic_symbol_is_variable(n->symbol) &&
            !local_to(n->symbol, task.module)) {
            diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span,
                REPORT_MODULE_IMPORTING,
                "imported variable '%s' must not be used directly in a module definition",
                n->symbol->name);
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, n->symbol->span,
                "variable '%s' is declared here", n->symbol->name);
        }
        if (task.definition && !task.declaration_name) {
            if (n->kind == AST_NAME && !task.variables_allowed && !task.type_namespace &&
                semantic_symbol_is_variable(n->symbol) && !local_to(n->symbol, task.definition)) {
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, n->span, REPORT_TYPES,
                                "free variable '%s' must not occur in a type definition",
                                n->symbol->name);
                diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, n->symbol->span,
                                "variable '%s' is declared here", n->symbol->name);
            }
            if (n->kind == AST_APPLY)
                function_call(&p, n->as.apply.callee, n->as.apply.callee->symbol);
            else if ((n->kind == AST_NAME || n->kind == AST_SELECT) &&
                     !task.callee && !task.routine_value)
                function_call(&p, n, n->symbol);
        }
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(n, children);
        for (size_t i = count; i > 0;) {
            AstNode *child = children[--i];
            TypeTask next = {.node = child, .definition = task.definition,
                             .module = task.module,
                             .markers = task.markers,
                             .variables_allowed = task.variables_allowed,
                             .type_namespace = task.type_namespace};
            if (n->kind == AST_MODULE_TYPE || n->kind == AST_ROUTINE_BODY) {
                next.definition = NULL;
                next.module = n->kind == AST_MODULE_TYPE ? n : NULL;
                next.variables_allowed = false;
                next.type_namespace = false;
                next.markers = 0;
            }
            if (typed_declaration(n)) {
                if (child == n->as.declaration.names) next.declaration_name = true;
                if (child == n->as.declaration.type && !next.definition)
                    next.definition = child;
                if (child == n->as.declaration.type)
                    next.markers = n->kind == AST_PARAMETER && n->scope &&
                        n->scope->kind == SCOPE_ROUTINE ? TYPE_PARAMETER_ARGUMENT : 0;
            }
            if (n->kind == AST_COLLECTION_TYPE && child == n->as.type_form.element)
                next.markers |= TYPE_UNKNOWN_ARGUMENT;
            if ((n->kind == AST_POINTER_TYPE && child == n->as.type_form.element) ||
                (n->kind == AST_COLLECTION_TYPE && child == n->as.type_form.zone))
                next.variables_allowed = true;
            /* D-389 permits a local binding to reexport an imported variable. */
            if (n->kind == AST_BINDING && child == n->as.binding.value)
                next.variables_allowed = true;
            if (n->kind == AST_APPLY) {
                next.callee = child == n->as.apply.callee;
                if (!next.callee) next.type_namespace = false;
                if (child == n->as.apply.arguments && n->as.apply.callee->symbol &&
                    n->as.apply.callee->symbol->kind == SYMBOL_CONVERTER)
                    next.routine_value = true;
            }
            /* A type component depends on the containing value's declared
             * type, not on its mutable value (manual chapter 6).
             */
            /* Built-in file/status aliases are static namespaces of IO. */
            if (semantic_static_io_type(n)) next.variables_allowed = true;
            if (n->kind == AST_SELECT &&
                ((n->symbol && n->symbol->kind == SYMBOL_TYPE) ||
                 (n->symbol && n->symbol->standard == STANDARD_STRING_LENGTH) ||
                 (n->symbol && n->symbol->standard == STANDARD_COMPONENT) ||
                 (!n->symbol && !n->member_checked)))
                next.type_namespace = true;
            push(&p, next);
        }
    }
    free(p.pending);
    return !p.failed && context->diagnostics.errors == 0;
}
