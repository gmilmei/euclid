#include "cgen_module_walk.h"
#include "cgen_modules.h"
#include <stdlib.h>

bool cgen_module_fields_push(Generator *g, ModuleFieldWalk *walk,
    AstNode *left, AstNode *right, ModuleNamespace *module, ModuleNamespace *other,
    AstNode *site)
{
    for (ModuleFieldFrame *p = walk->top; p; p = p->parent)
        if (p->module == module && p->other == other) {
            cgen_error(g, site, "cyclic module component path in value operation");
            return false;
        }
    ModuleFieldFrame *frame = calloc(1, sizeof(*frame));
    if (!frame) {
        cgen_error(g, site, "out of memory while traversing module components");
        return false;
    }
    *frame = (ModuleFieldFrame){.parent = walk->top, .left = *left,
        .right = right ? *right : *left, .module = module, .other = other,
        .declaration = module->type->as.type_form.members};
    /* Result caches are keyed by the written expression's address. Keep the
     * root identity; only generated child selections need an owned copy. */
    frame->left_source = frame->parent ? &frame->left : left;
    frame->right_source = frame->parent ? &frame->right : right ? right : left;
    walk->top = frame;
    return true;
}

ModuleFieldEvent cgen_module_fields_next(ModuleFieldWalk *walk)
{
    ModuleFieldFrame *frame = walk->top;
    if (frame && frame->state == 3) {
        walk->top = frame->parent;
        if (frame->snapshot_id && frame->snapshot_map) fclose(frame->snapshot_map);
        free(frame);
        frame = walk->top;
    }
    if (!frame) return MODULE_FIELD_END;
    if (!frame->state) { frame->state = 1; return MODULE_FIELD_ENTER; }
    if (frame->state == 2) {
        frame->name = frame->name->next;
        if (!frame->name) frame->declaration = frame->declaration->next;
        frame->state = 1;
    }
    while (frame->declaration) {
        AstNode *declaration = frame->declaration;
        if (!frame->name) {
            if (declaration->kind == AST_VAR_DECL ||
                (walk->constants && declaration->kind == AST_CONST_DECL))
                frame->name = declaration->as.declaration.names;
            else if (walk->bindings && declaration->kind == AST_BIND_DECL)
                frame->name = declaration->as.list.items;
        }
        if (frame->name) { frame->state = 2; return MODULE_FIELD_ITEM; }
        frame->declaration = declaration->next;
    }
    frame->state = 3;
    return MODULE_FIELD_LEAVE;
}

void cgen_module_fields_dispose(ModuleFieldWalk *walk)
{
    while (walk->top) {
        ModuleFieldFrame *frame = walk->top;
        walk->top = frame->parent;
        if (frame->snapshot_id && frame->snapshot_map) fclose(frame->snapshot_map);
        free(frame);
    }
}

bool cgen_module_tree_test(Generator *g, ModuleNamespace *root,
    bool (*test)(Generator *, ModuleNamespace *, void *), void *data)
{
    ModuleNamespace **pending = NULL, **seen = NULL;
    size_t count = 0, capacity = 0, visited = 0, seen_capacity = 0;
    bool result = true;
    pending = worklist_reserve(pending, &capacity, count, 1, sizeof(*pending));
    if (!pending) goto memory;
    pending[count++] = root;
    while (count && !g->failed) {
        ModuleNamespace *module = pending[--count];
        bool known = false;
        for (size_t i = 0; i < visited; i++) if (seen[i] == module) { known = true; break; }
        if (known) continue;
        ModuleNamespace **grown = worklist_reserve(seen, &seen_capacity, visited, 1, sizeof(*seen));
        if (!grown) goto memory;
        seen = grown; seen[visited++] = module;
        if (test(g, module, data)) goto done;
        for (ModuleInstance *child = g->instances; child; child = child->next) {
            if (child->parent != module || child->reference) continue;
            grown = worklist_reserve(pending, &capacity, count, 1, sizeof(*pending));
            if (!grown) goto memory;
            pending = grown;
            pending[count++] = cgen_module_place(g, child).module;
        }
    }
    result = g->failed;
    goto done;
memory:
    cgen_error(g, root->type, "out of memory while traversing module definitions");
done:
    free(pending); free(seen);
    return result;
}

bool cgen_module_receivers_push(Generator *g, ModuleReceiverWalk *walk,
    ModuleInstance *instance, AstNode *name, AstNode *site)
{
    ModuleNamespace *module = cgen_module_place(g, instance).module;
    for (ModuleReceiverFrame *p = walk->top; p; p = p->parent)
        if (cgen_module_place(g, p->instance).module == module) {
            cgen_error(g, site, "cyclic module receiver component path"); return false;
        }
    ModuleReceiverFrame *frame = calloc(1, sizeof(*frame));
    if (!frame) { cgen_error(g, site, "out of memory while traversing module receivers"); return false; }
    *frame = (ModuleReceiverFrame){.parent = walk->top, .instance = instance,
        .name = name ? *name : (AstNode){.span = site->span}};
    walk->top = frame;
    return true;
}

ModuleFieldEvent cgen_module_receivers_next(Generator *g, ModuleReceiverWalk *walk, AstNode *site)
{
    if (walk->top && walk->top->state == 2) {
        ModuleReceiverFrame *frame = walk->top;
        walk->top = frame->parent; free(frame);
    }
    while (walk->top && !g->failed) {
        ModuleReceiverFrame *frame = walk->top;
        if (!frame->state) { frame->state = 1; return MODULE_FIELD_ENTER; }
        if (frame->state == 1) {
            frame->child = g->instances;
            frame->state = 3;
        }
        ModuleNamespace *module = cgen_module_place(g, frame->instance).module;
        while (frame->child && !frame->prune) {
            ModuleInstance *child = frame->child;
            frame->child = child->next;
            if (child->parent != module || !child->symbol || (!walk->references && child->reference)) continue;
            ModuleInstance *selected = cgen_module_field_receiver(g, child, frame->instance, MODULE_CHILD, site);
            if (!selected) break;
            AstNode name = {.kind = AST_SELECT, .symbol = child->symbol, .span = site->span,
                .scope = module->type->scope, .as.select = {.base = &frame->name,
                    .field = child->symbol->name, .length = child->symbol->length}};
            if (cgen_module_receivers_push(g, walk, selected, &name, site)) break;
        }
        if (walk->top != frame) continue;
        frame->state = 2; return MODULE_FIELD_LEAVE;
    }
    return MODULE_FIELD_END;
}

void cgen_module_receivers_dispose(ModuleReceiverWalk *walk)
{
    while (walk->top) {
        ModuleReceiverFrame *frame = walk->top;
        walk->top = frame->parent; free(frame);
    }
}
