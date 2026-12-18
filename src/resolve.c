#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef enum Stage { IMPORTS, SIGNATURES, USES, DEPENDENCIES } Stage;
static bool similar_names(const char *a, const char *b);
typedef struct Task {
    AstNode *node;
    Scope *signature;
    bool assertion;
    Symbol *alias;
} Task;
typedef struct Resolver {
    SemanticContext *context;
    Task *tasks;
    size_t count, capacity;
    Stage stage;
    bool failed;
    size_t alias_limit;
    size_t changes;
    bool quiet;
} Resolver;

static bool closed(const Scope *scope)
{
    return scope->kind == SCOPE_MODULE || scope->kind == SCOPE_ROUTINE;
}

static bool inside_scope(const Scope *scope, const Scope *owner)
{
    for (; scope; scope = scope->parent)
        if (scope == owner) return true;
    return false;
}

static bool pervasive(const Symbol *symbol)
{
    return !symbol->declaration ||
        (symbol->declaration->flags & AST_FLAG_PERVASIVE);
}

static bool own_formal_type(const Symbol *symbol, SourceSpan use)
{
    AstNode *declaration = symbol->declaration;
    AstNode *type = declaration && declaration->kind == AST_PARAMETER ?
        declaration->as.declaration.type : NULL;
    return type && source_same_file(type->span, use) &&
        use.start.byte_offset >= type->span.start.byte_offset &&
        use.end.byte_offset <= type->span.end.byte_offset;
}

static bool earlier(const Symbol *symbol, SourceSpan use)
{
    if (symbol->kind == SYMBOL_PARAMETER && own_formal_type(symbol, use)) return false;
    return symbol->standard != STANDARD_NONE || !symbol->declaration ||
        symbol->span.start.byte_offset < use.start.byte_offset;
}

typedef enum Visibility { VISIBLE, HIDDEN, LATER, IMPLICIT } Visibility;
typedef struct Found { Symbol *symbol; Visibility visibility; } Found;

static bool routine_heading(const Scope *scope, SourceSpan use)
{
    AstNode *declaration = scope->kind == SCOPE_ROUTINE ? scope->owner : NULL;
    AstNode *body = declaration ? declaration->as.declaration.body : NULL;
    return body && source_same_file(declaration->span, use) &&
        use.start.byte_offset >= declaration->span.start.byte_offset &&
        use.end.byte_offset <= body->span.start.byte_offset;
}

static Found lookup_excluding(SemanticContext *context, Scope *scope, const char *name,
                     size_t length, SourceSpan use, bool assertion, bool future, Symbol *exclude)
{
    bool restricted = false;
    Symbol *recursive = NULL;
    Found hidden = {0};
    for (; scope; scope = scope->parent) {
        Symbol *symbol = (Symbol *)scope_find_local(scope, name, length);
        if (!symbol && scope->kind == SCOPE_MODULE &&
            ((length == 4 && !memcmp(name, "size", 4)) ||
             (length == 9 && !memcmp(name, "alignment", 9))))
            symbol = semantic_module_measure(context, scope,
                length == 4 ? "size" : "alignment", scope->span);
        if (symbol == exclude || (exclude && symbol && !earlier(symbol, use))) symbol = NULL;
        bool formal = scope->kind == SCOPE_PROTOTYPE && symbol &&
            symbol->kind == SYMBOL_PARAMETER;
        if (symbol) {
            bool visible = !restricted || formal ||
                (pervasive(symbol) && symbol != recursive);
            if (visible)
                return (Found){symbol, future || earlier(symbol, use) ? VISIBLE : LATER};
            if (!hidden.symbol) hidden = (Found){symbol, HIDDEN};
        }
        for (ScopeImport *import = scope->imports; import; import = import->next) {
            symbol = import->symbol;
            if (symbol == exclude) continue;
            if (symbol->length != length || memcmp(symbol->name, name, length) != 0)
                continue;
            bool visible = !restricted || pervasive(symbol) || (import->flags & AST_FLAG_PERVASIVE);
            if (!visible) continue;
            if (!future && import->span.start.byte_offset > use.start.byte_offset)
                continue;
            if (!import->implicit || assertion) return (Found){symbol, VISIBLE};
            if (!hidden.symbol || hidden.visibility == HIDDEN)
                hidden = (Found){symbol, IMPLICIT};
        }
        bool heading = routine_heading(scope, use) || (exclude && scope == exclude->scope &&
            (exclude->kind == SYMBOL_PARAMETER || exclude->kind == SYMBOL_RESULT));
        if (closed(scope) && !heading) {
            restricted = true;
            if (scope->kind == SCOPE_ROUTINE && scope->owner)
                recursive = scope->owner->symbol;
        }
    }
    Symbol *standard = (Symbol *)scope_find_local(context->predefined, name, length);
    if (hidden.symbol && hidden.symbol != standard) return hidden;
    if (standard && restricted && !pervasive(standard)) return (Found){standard, HIDDEN};
    return (Found){standard, VISIBLE};
}

static Found lookup(SemanticContext *context, Scope *scope, const char *name,
    size_t length, SourceSpan use, bool assertion, bool future)
{
    return lookup_excluding(context, scope, name, length, use, assertion, future, NULL);
}

Symbol *semantic_export_name(SemanticContext *context, Scope *scope,
    const char *name, size_t length)
{
    Found found = lookup(context, scope, name, length, (SourceSpan){0}, false, true);
    return found.visibility == VISIBLE ? found.symbol : NULL;
}

static Symbol *resolve(Resolver *r, AstNode *name, Scope *scope,
                        bool assertion, bool future)
{
    Found found = lookup(r->context, scope, name->as.text.data,
                         name->as.text.length, name->span, assertion, future);
    if (found.symbol && found.visibility == VISIBLE) {
        if (!name->symbol) r->changes++;
        name->symbol = found.symbol;
        return found.symbol;
    }
    if (r->quiet) return NULL;
    if (!found.symbol) {
        for (Scope *owner = scope; owner; owner = owner->parent) {
            AstNode *module = owner->kind == SCOPE_MODULE ? owner->owner : NULL;
            AstNode *invariant = module ? module->as.type_form.invariant : NULL;
            AstNode *abstraction = invariant ? invariant->as.assertion.abstraction : NULL;
            AstNode *identifier = abstraction ? abstraction->as.declaration.names : NULL;
            if (!identifier || identifier->as.text.length != name->as.text.length ||
                memcmp(identifier->as.text.data, name->as.text.data, name->as.text.length)) continue;
            diagnostic_emit_report(&r->context->diagnostics, DIAGNOSTIC_ERROR, name->span, REPORT_MODULE_ABSTRACTIONS,
                "abstraction functions are not callable");
            diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE, identifier->span,
                "abstraction function '%s' is a verification annotation", identifier->as.text.data);
            return NULL;
        }
    }
    const char *message = "unknown identifier '%s'";
    DiagnosticReportSection section = REPORT_NONE;
    if (found.symbol) {
        if (found.visibility == LATER) {
            bool own_type = own_formal_type(found.symbol, name->span);
            message = own_type ? "formal parameter '%s' is not available in its own type" :
                "identifier '%s' is used before its declaration";
            section = own_type ? REPORT_NONE : REPORT_TYPES;
        } else if (found.visibility == IMPLICIT) {
            message = "identifier '%s' is only implicitly imported; an explicit import is required here";
            section = REPORT_IMPLICIT_IMPORTING;
        } else {
            message = "identifier '%s' is not visible here; an explicit import is required";
            section = REPORT_EXPLICIT_IMPORTING;
        }
    }
    diagnostic_emit_report(&r->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                           section, message, name->as.text.data);
    if (found.symbol)
        diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE, found.symbol->span,
                        "declaration of '%s' is here", found.symbol->name);
    return NULL;
}

static bool add_import(Resolver *r, Scope *scope, Symbol *symbol,
                        SourceSpan span, unsigned flags, bool implicit)
{
    for (ScopeImport *entry = scope->imports; entry; entry = entry->next) {
        if (entry->symbol == symbol) {
            if (!implicit) {
                unsigned previous_flags = entry->flags;
                bool previous_implicit = entry->implicit;
                if (entry->implicit) { entry->span = span; entry->flags = flags; }
                else entry->flags |= flags;
                entry->implicit = false;
                if (previous_implicit || previous_flags != entry->flags) r->changes++;
            } else if (entry->implicit &&
                       span.start.byte_offset < entry->span.start.byte_offset) {
                entry->span = span;
                r->changes++;
            }
            return false;
        }
        if ((entry->symbol->length == symbol->length &&
             memcmp(entry->symbol->name, symbol->name, symbol->length) == 0) ||
            (!implicit && similar_names(entry->symbol->name, symbol->name))) {
            diagnostic_emit_report(&r->context->diagnostics, DIAGNOSTIC_ERROR, span, REPORT_DECLARING_IDENTIFIERS,
                            "conflicting imports of '%s'", symbol->name);
            diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE, entry->span,
                            "previous import of '%s' is here", symbol->name);
            r->failed = true;
            return false;
        }
    }
    ScopeImport *entry = malloc(sizeof(*entry));
    if (!entry) {
        diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while recording imports");
        r->failed = true;
        return false;
    }
    *entry = (ScopeImport){symbol, span, flags, implicit, scope->imports};
    scope->imports = entry;
    r->changes++;
    return true;
}

static void dependency(Resolver *r, NameDependency **head, Symbol *symbol,
                        SourceSpan span, bool expose)
{
    if (!symbol || r->failed) return;
    for (NameDependency *entry = *head; entry; entry = entry->next)
        if (entry->symbol == symbol) {
            if (expose && !entry->expose) { entry->expose = true; r->changes++; }
            if (span.start.byte_offset < entry->span.start.byte_offset) {
                entry->span = span;
                r->changes++;
            }
            return;
        }
    NameDependency *entry = malloc(sizeof(*entry));
    if (!entry) {
        diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while recording name dependencies");
        r->failed = true;
        return;
    }
    *entry = (NameDependency){symbol, span, expose, *head, r->context->dependencies};
    r->context->dependencies = entry;
    *head = entry;
    r->changes++;
}

/* Resolve only unqualified alias links here. Following qualified exports
 * before component visibility is established could expose opaque members.
 */
static AstNode *definition_shape(Resolver *r, Symbol *symbol)
{
    for (size_t steps = 0; symbol && steps < r->alias_limit; steps++) {
        if (symbol->kind != SYMBOL_TYPE || !symbol->definition) return NULL;
        AstNode *type = symbol->definition->as.declaration.type;
        if (type->kind == AST_APPLY) type = type->as.apply.callee;
        if (type->kind != AST_NAME) return type;
        Found next = lookup(r->context, type->scope, type->as.text.data,
                            type->as.text.length, type->span, false, false);
        if (next.visibility != VISIBLE) return NULL;
        symbol = next.symbol;
    }
    return NULL;
}

static void setup_imports(Resolver *r, AstNode *node, AstNode *clauses)
{
    Scope *scope = node->scope;
    for (AstNode *clause = clauses; clause && !r->failed; clause = clause->next) {
        /* Source thus lists are ignored (manual 7.3.2). */
        for (AstNode *name = clause->as.import.items; name; name = name->next) {
            Symbol *symbol = resolve(r, name, scope->parent, false,
                                     (name->flags & AST_FLAG_FORWARD) != 0);
            if (!symbol) continue;
            const Symbol *local = scope_find_local(scope, symbol->name, symbol->length);
            if (local) {
                if (r->quiet) continue;
                diagnostic_emit_report(&r->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                                REPORT_DECLARING_IDENTIFIERS,
                                "import of '%s' conflicts with a local declaration",
                                symbol->name);
                diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE, local->span,
                                "local declaration of '%s' is here", local->name);
                continue;
            }
            add_import(r, scope, symbol, name->span, name->flags, false);
            SemanticTypeView view = symbol->kind == SYMBOL_TYPE ?
                semantic_type_view(r->context, name) : (SemanticTypeView){0};
            AstNode *type = view.shape;
            if (type && type->kind == AST_ENUMERATION) {
                AstNode *values = type->as.enumeration.values;
                for (; values; values = values->next)
                    if (semantic_member_exported(view.policy, values->as.text.data,
                            values->as.text.length))
                        add_import(r, scope, values->symbol, name->span, name->flags, false);
            }
        }
    }
}

static void push(Resolver *r, Task task)
{
    if (!task.node || r->failed) return;
    if (r->count == r->capacity) {
        size_t capacity = r->capacity ? r->capacity * 2 : 64;
        Task *tasks = capacity < r->capacity ||
            capacity > (size_t)-1 / sizeof(*tasks) ? NULL :
            realloc(r->tasks, capacity * sizeof(*tasks));
        if (!tasks) {
            diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_ERROR,
                            task.node->span, "out of memory while resolving names");
            r->failed = true;
            return;
        }
        r->tasks = tasks;
        r->capacity = capacity;
    }
    r->tasks[r->count++] = task;
}

static Symbol *unit_symbol(Scope *scope, AstNode *name)
{
    Symbol *local = (Symbol *)scope_find_local(scope, name->as.text.data, name->as.text.length);
    if (local) return local;
    for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
        if (!entry->implicit && entry->symbol->kind == SYMBOL_TYPE &&
            entry->symbol->length == name->as.text.length &&
            memcmp(entry->symbol->name, name->as.text.data, name->as.text.length) == 0)
            return entry->symbol;
    return NULL;
}

static void include_symbol(Resolver *r, Scope *scope, AstNode *include,
                            AstNode *name, Symbol *symbol)
{
    SourceSpan span = name ? name->span : include->span;
    const Symbol *local = scope_find_local(scope, symbol->name, symbol->length);
    if (local == symbol) {
        if (name && !name->symbol) { name->symbol = symbol; r->changes++; }
        return;
    }
    if (local) {
        if (!r->quiet) {
            diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_ERROR, span,
                            "included module '%s' conflicts with a local declaration", symbol->name);
            diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE, local->span,
                            "local declaration of '%s' is here", symbol->name);
        }
        return;
    }
    if (name && !name->symbol) { name->symbol = symbol; r->changes++; }
    add_import(r, scope, symbol, span, AST_FLAG_CONST, false);
}

static void unit_includes(Resolver *r, AstNode *unit)
{
    AstNode *program = unit->as.single.value;
    for (AstNode *include = program->as.program.includes; include; include = include->next) {
        if (!include->as.include.unit) continue;
        Scope *provider = include->as.include.unit->scope;
        if (include->as.include.names) {
            for (AstNode *name = include->as.include.names; name; name = name->next) {
                Symbol *symbol = unit_symbol(provider, name);
                if (symbol && symbol->kind == SYMBOL_TYPE)
                    include_symbol(r, unit->scope, include, name, symbol);
                else if (!r->quiet) {
                    diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_ERROR, name->span,
                                    "included unit has no module named '%s'", name->as.text.data);
                    diagnostic_emit(&r->context->diagnostics, DIAGNOSTIC_NOTE,
                                    include->as.include.unit->span, "included unit is here");
                }
            }
        } else {
            for (Symbol *symbol = provider->symbols; symbol; symbol = symbol->next)
                if (symbol->kind == SYMBOL_TYPE)
                    include_symbol(r, unit->scope, include, NULL, symbol);
            for (ScopeImport *entry = provider->imports; entry; entry = entry->next)
                if (!entry->implicit && entry->symbol->kind == SYMBOL_TYPE)
                    include_symbol(r, unit->scope, include, NULL, entry->symbol);
        }
    }
}

static bool check_unit_modules(SemanticContext *context)
{
    for (Scope *scope = context->scopes; scope; scope = scope->next_allocated) {
        if (scope->kind != SCOPE_UNIT) continue;
        for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next) {
            if (symbol->kind != SYMBOL_TYPE) continue;
            AstNode name = {.kind = AST_NAME, .symbol = symbol, .span = symbol->span};
            AstNode *shape = semantic_component_shape(context, &name);
            if (shape && shape->kind == AST_MODULE_TYPE) continue;
            if (!shape && context->deferred_members) { context->deferred_includes++; continue; }
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, symbol->span,
                "compilation-unit declaration '%s' must denote a module type", symbol->name);
        }
    }
    /* Includes retain these same symbols, so validating their declaring
     * units also covers every selected and transitively imported type. */
    return context->diagnostics.errors == 0;
}

static void exports(Resolver *r, AstNode *list)
{
    for (AstNode *item = list->as.list.items; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (target->kind == AST_NAME) {
            Symbol *symbol = (Symbol *)scope_find_local(list->scope,
                target->as.text.data, target->as.text.length);
            if (!symbol) symbol = semantic_module_measure(r->context, list->scope,
                target->as.text.data, target->span);
            if (symbol) target->symbol = symbol;
            else if (!r->quiet) diagnostic_emit_report(&r->context->diagnostics, DIAGNOSTIC_ERROR,
                target->span, REPORT_MODULE_EXPORTING, "exported identifier '%s' is not a local module component",
                target->as.text.data);
        } /* Ranges are bound in their enumeration context by the member pass. */
    }
}

static void visit(Resolver *r, Task task)
{
    AstNode *n = task.node;
    push(r, (Task){n->next, task.signature, task.assertion, task.alias});
    if (n->kind == AST_IMPORT) return;
    if (n->kind == AST_INCLUDE) {
        if (r->stage == USES && !r->quiet && !n->as.include.unit)
            r->context->deferred_includes++;
        return;
    }
    if (n->kind == AST_EXPORTS) {
        if (r->stage == USES) exports(r, n);
        return;
    }
    if (r->stage == IMPORTS) {
        if (n->kind == AST_UNIT) unit_includes(r, n);
        if (n->kind == AST_MODULE_TYPE) setup_imports(r, n, n->as.type_form.imports);
        if (n->kind == AST_ROUTINE_BODY) setup_imports(r, n, n->as.routine.imports);
    }
    if (r->stage == DEPENDENCIES && n->symbol &&
        (n->kind == AST_NAME || n->kind == AST_SELECT)) {
        if (task.signature && n->kind == AST_SELECT &&
            !inside_scope(n->symbol->scope, task.signature))
            dependency(r, &task.signature->dependencies, n->symbol, n->span, false);
        if (task.alias && !(n->symbol->kind == SYMBOL_PARAMETER &&
                           n->symbol->scope == task.alias->declaration->scope))
            dependency(r, &task.alias->dependencies, n->symbol, n->span,
                       n->kind == AST_NAME);
    }
    if (n->kind == AST_NAME) {
        if (n->symbol) return; /* Declarations and names bound in signatures. */
        if ((r->stage == SIGNATURES && task.signature) ||
            (r->stage == USES && !task.signature)) {
            Scope *scope = n->scope;
            if (task.signature && scope == task.signature) {
                Symbol *formal = (Symbol *)scope_find_local(scope,
                    n->as.text.data, n->as.text.length);
                if (formal && formal->kind == SYMBOL_PARAMETER && own_formal_type(formal, n->span)) {
                    (void)resolve(r, n, scope, task.assertion, false);
                    return;
                }
                if (formal && formal->kind == SYMBOL_PARAMETER && earlier(formal, n->span)) {
                    n->symbol = formal;
                    return;
                }
                scope = scope->parent;
            }
            Symbol *symbol = resolve(r, n, scope, task.assertion, false);
            if (symbol && task.signature && !inside_scope(symbol->scope, task.signature))
                add_import(r, task.signature, symbol, n->span, 0, true);
        }
        return;
    }
    AstNode *children[AST_MAX_CHILDREN];
    size_t count = ast_compilation_children(n, children);
    for (size_t i = count; i > 0;) {
        AstNode *child = children[--i];
        Scope *signature = task.signature;
        bool assertion = task.assertion;
        Symbol *alias = task.alias;
        if (n->kind == AST_PROCEDURE_DECL || n->kind == AST_FUNCTION_DECL ||
            n->kind == AST_TYPE_DECL) {
            if (child == n->as.declaration.parameters || child == n->as.declaration.result)
                signature = n->scope;
            if (n->kind == AST_TYPE_DECL && child == n->as.declaration.type &&
                (child->kind == AST_NAME || child->kind == AST_SELECT ||
                 child->kind == AST_APPLY))
                alias = n->symbol;
        }
        if (n->kind == AST_ASSERT || n->kind == AST_PRECONDITION ||
            n->kind == AST_POSTCONDITION || n->kind == AST_INVARIANT)
            assertion = child == n->as.assertion.condition;
        push(r, (Task){child, signature, assertion, alias});
    }
}

static void walk(Resolver *r, Stage stage)
{
    r->stage = stage;
    push(r, (Task){r->context->program, NULL, false, NULL});
    push(r, (Task){r->context->builtin_program, NULL, false, NULL});
    while (r->count && !r->failed) visit(r, r->tasks[--r->count]);
}

static size_t dependency_scopes(Resolver *r, Symbol *symbol, Scope **scopes)
{
    AstNode *decl = symbol->declaration;
    if (!decl) return 0;
    if (decl->kind == AST_FUNCTION_DECL || decl->kind == AST_PROCEDURE_DECL) {
        scopes[0] = decl->scope;
        return 1;
    }
    if (decl->kind != AST_TYPE_DECL) return 0;
    size_t count = 0;
    if (decl->as.declaration.parameters) scopes[count++] = decl->scope;
    AstNode *type = definition_shape(r, symbol);
    if (type && type->kind == AST_MODULE_TYPE)
        scopes[count++] = type->scope;
    return count;
}

/* A prototype formal is supplied by its application, not as a free name in
 * the importing scope. Keep its dependency without exposing its spelling. */
static void implicit_dependency(Resolver *r, Scope *scope, Symbol *symbol, SourceSpan span)
{
    if (symbol->type_formal || (symbol->kind == SYMBOL_PARAMETER && symbol->scope->kind == SCOPE_PROTOTYPE))
        dependency(r, &scope->dependencies, symbol, span, false);
    else add_import(r, scope, symbol, span, 0, true);
}

static void expand_symbol(Resolver *r, Scope *scope, Symbol *symbol, SourceSpan span)
{
    Scope *sources[2];
    size_t count = dependency_scopes(r, symbol, sources);
    for (size_t i = 0; i < count; i++) {
        for (ScopeImport *dep = sources[i]->imports; dep && !r->failed; dep = dep->next)
            implicit_dependency(r, scope, dep->symbol, span);
        for (NameDependency *dep = sources[i]->dependencies; dep && !r->failed; dep = dep->next)
            dependency(r, &scope->dependencies, dep->symbol, span, false);
    }
    for (NameDependency *dep = symbol->dependencies; dep && !r->failed; dep = dep->next) {
        if (dep->expose) implicit_dependency(r, scope, dep->symbol, span);
        dependency(r, &scope->dependencies, dep->symbol, span, false);
    }
}

static void implicit_imports(Resolver *r)
{
    bool changed;
    do {
        size_t before = r->changes;
        for (Scope *scope = r->context->scopes; scope && !r->failed;
             scope = scope->next_allocated) {
            if (scope->kind == SCOPE_MODULE && scope->parent &&
                scope->parent->kind == SCOPE_PROTOTYPE)
                for (ScopeImport *dep = scope->parent->imports; dep && !r->failed;
                     dep = dep->next)
                    add_import(r, scope, dep->symbol, dep->span, 0, true);
            for (ScopeImport *entry = scope->imports; entry && !r->failed;
                 entry = entry->next) {
                expand_symbol(r, scope, entry->symbol, entry->span);
            }
            for (NameDependency *entry = scope->dependencies; entry && !r->failed;
                 entry = entry->next)
                expand_symbol(r, scope, entry->symbol, entry->span);
        }
        changed = r->changes != before;
    } while (changed && !r->failed);
}

/* Uses remain exact. Only declarations compare ASCII case and the profile's
 * underscore break character, as required by Manual 3.1 and 7.3.1. */
static bool similar_names(const char *a, const char *b)
{
    for (;;) {
        while (*a == '_') a++;
        while (*b == '_') b++;
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return false;
        if (!x) return true;
        a++; b++;
    }
}

static bool declaration_conflict(SemanticContext *context, Symbol *declared,
    Scope *scope, SourceSpan use, Symbol *candidate)
{
    if (!candidate || declared == candidate || !similar_names(declared->name, candidate->name)) return false;
    Found found = lookup_excluding(context, scope, candidate->name, candidate->length, use, true, false, declared);
    if (found.symbol != candidate || found.visibility != VISIBLE) return false;
    diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, use,
        REPORT_DECLARING_IDENTIFIERS,
        "declaration of '%s' conflicts with known similar identifier '%s'", declared->name, candidate->name);
    diagnostic_emit(&context->diagnostics, DIAGNOSTIC_NOTE, candidate->span,
        "known identifier '%s' is declared here", candidate->name);
    return true;
}

static bool check_declaration_name(SemanticContext *context, Symbol *symbol)
{
    for (Scope *scope = symbol->scope; scope; scope = scope->parent) {
        for (Symbol *other = scope->symbols; other; other = other->next)
            if (declaration_conflict(context, symbol, symbol->scope, symbol->span, other)) return false;
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next)
            if (declaration_conflict(context, symbol, symbol->scope, symbol->span, entry->symbol)) return false;
    }
    for (Symbol *other = context->predefined->symbols; other; other = other->next)
        if (declaration_conflict(context, symbol, symbol->scope, symbol->span, other)) return false;
    return true;
}

static bool check_known_names(Resolver *r)
{
    push(r, (Task){r->context->program, NULL, false, NULL});
    while (r->count && !r->failed) {
        AstNode *node = r->tasks[--r->count].node;
        push(r, (Task){node->next, NULL, false, NULL});
        Symbol *symbol = node->kind == AST_NAME ? node->symbol : NULL;
        if (symbol && symbol->standard == STANDARD_NONE && symbol->scope &&
            symbol->name[0] != '$' && symbol->name[0] != '@' &&
            node->span.start.byte_offset == symbol->span.start.byte_offset &&
            node->span.file_name == symbol->span.file_name && !check_declaration_name(r->context, symbol)) return false;
        if (node->kind == AST_IMPORT || node->kind == AST_EXPORTS || node->kind == AST_INCLUDE) continue;
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_compilation_children(node, children);
        for (size_t i = 0; i < count; i++) push(r, (Task){children[i], NULL, false, NULL});
    }
    return !r->failed;
}

static bool predefined(SemanticContext *context)
{
    Scope *global = context->current;
    SourceSpan span = {.file_name = "<predefined>", .start = {0, 1, 1}, .end = {0, 1, 1}};
    context->predefined = semantic_push_scope(context, SCOPE_GLOBAL, span);
    if (!context->predefined) return false;
    context->predefined->parent = NULL;
    static const char *const names[] = {
        "Boolean", "Integer", "Char", "StorageUnit", "AddressType", "true", "false"
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        Token token = {.kind = TOKEN_IDENTIFIER, .text = names[i],
                       .length = strlen(names[i]), .span = span};
        if (!semantic_declare(context, &token, i < 5 ? SYMBOL_TYPE : SYMBOL_CONSTANT))
            ok = false;
    }
    if (ok && context->enable_real) {
        Token token = {.kind = TOKEN_IDENTIFIER, .text = "Real", .length = 4, .span = span};
        ok = semantic_declare(context, &token, SYMBOL_TYPE) != NULL;
    }
    if (ok) ok = semantic_define_standard_types(context);
    context->current = global;
    return ok;
}

bool semantic_resolve_names(SemanticContext *context)
{
    if (!context->program || context->diagnostics.errors || context->names_started) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR,
                        context->program ? context->program->span : (SourceSpan){0},
                        "name resolution requires a successfully checked, unresolved program");
        return false;
    }
    context->names_started = true;
    if (!predefined(context)) return false;
    Resolver r = {.context = context};
    for (Scope *scope = context->scopes; scope; scope = scope->next_allocated)
        for (Symbol *symbol = scope->symbols; symbol; symbol = symbol->next)
            r.alias_limit++;
    r.quiet = true;
    size_t before, members;
    do {
        before = r.changes;
        members = context->bound_members;
        walk(&r, IMPORTS);
        walk(&r, SIGNATURES);
        implicit_imports(&r);
        walk(&r, USES);
        if (r.failed || context->diagnostics.errors ||
            !semantic_check_definition_rules(context, false) ||
            !semantic_bind_members(context, false) ||
            !semantic_expand_module_generators(context, &r.changes)) break;
        walk(&r, DEPENDENCIES);
        implicit_imports(&r);
    } while (!r.failed && (before != r.changes || members != context->bound_members));
    r.quiet = false;
    if (!r.failed && !context->diagnostics.errors) {
        walk(&r, IMPORTS);
        walk(&r, SIGNATURES);
        walk(&r, USES);
    }
    if (!r.failed && !context->diagnostics.errors) (void)check_known_names(&r);
    free(r.tasks);
    return !r.failed && context->diagnostics.errors == 0 &&
        semantic_check_definition_rules(context, false) &&
        semantic_resolve_members(context) &&
        semantic_check_definition_rules(context, true) &&
        semantic_check_type_rules(context) &&
        semantic_check_bindings(context) &&
        semantic_instantiate_types(context) &&
        /* New projections can introduce obligations even when the earlier
         * binding counter was zero. Finalize the reachable graph, not a
         * historical count of work in the preceding pass. */
        semantic_resolve_members(context) &&
        semantic_check_bindings(context) &&
        semantic_check_constants(context) &&
        check_unit_modules(context);
}
