#include "ast.h"

size_t ast_child_slots(AstNode *n, AstNode ***children)
{
    size_t count = 0;
#define CHILD(value) do { if (value) children[count++] = &(value); } while (0)
    switch (n->kind) {
    case AST_PROGRAM: CHILD(n->as.program.includes); CHILD(n->as.program.declarations); break;
    case AST_INCLUDE: CHILD(n->as.include.names); CHILD(n->as.include.path); break;
    case AST_TYPE_DECL: case AST_CONST_DECL: case AST_VAR_DECL:
    case AST_PROCEDURE_DECL: case AST_FUNCTION_DECL: case AST_PARAMETER: case AST_RESULT:
        CHILD(n->as.declaration.names); CHILD(n->as.declaration.parameters);
        CHILD(n->as.declaration.result); CHILD(n->as.declaration.pre);
        CHILD(n->as.declaration.address); CHILD(n->as.declaration.type);
        CHILD(n->as.declaration.value); CHILD(n->as.declaration.body); break;
    case AST_CONVERTER_DECL:
        CHILD(n->as.converter.name); CHILD(n->as.converter.source_type);
        CHILD(n->as.converter.target_type); break;
    case AST_ROUTINE_BODY:
        CHILD(n->as.routine.imports); CHILD(n->as.routine.pre);
        CHILD(n->as.routine.post); CHILD(n->as.routine.body); break;
    case AST_SCOPE: CHILD(n->as.scope.declarations); CHILD(n->as.scope.statements); break;
    case AST_MODULE_TYPE: case AST_RECORD_TYPE: case AST_ARRAY_TYPE:
    case AST_SET_TYPE: case AST_POINTER_TYPE: case AST_COLLECTION_TYPE:
        CHILD(n->as.type_form.name); CHILD(n->as.type_form.alignment);
        CHILD(n->as.type_form.index); CHILD(n->as.type_form.count);
        CHILD(n->as.type_form.element); CHILD(n->as.type_form.zone);
        CHILD(n->as.type_form.imports); CHILD(n->as.type_form.exports);
        CHILD(n->as.type_form.members); CHILD(n->as.type_form.initial);
        CHILD(n->as.type_form.invariant); CHILD(n->as.type_form.final); break;
    case AST_VARIANT:
        CHILD(n->as.variant.tag); CHILD(n->as.variant.default_value);
        CHILD(n->as.variant.arms); break;
    case AST_CASE_ARM: case AST_VARIANT_ARM:
        CHILD(n->as.arm.labels); CHILD(n->as.arm.body); CHILD(n->as.arm.end_label); break;
    case AST_IMPORT: CHILD(n->as.import.items); CHILD(n->as.import.thus); break;
    case AST_EXPORT_ITEM: CHILD(n->as.export.target); CHILD(n->as.export.with); break;
    case AST_BINDING: case AST_DISCRIMINANT:
        CHILD(n->as.binding.name); CHILD(n->as.binding.value); break;
    case AST_ADDRESS: CHILD(n->as.address.value); CHILD(n->as.address.bits); break;
    case AST_ASSIGN: CHILD(n->as.assignment.target); CHILD(n->as.assignment.value); break;
    case AST_BRANCH: CHILD(n->as.branch.condition); CHILD(n->as.branch.body); break;
    case AST_FOR:
        CHILD(n->as.for_stmt.name); CHILD(n->as.for_stmt.generator);
        CHILD(n->as.for_stmt.body); break;
    case AST_CASE: CHILD(n->as.case_stmt.selector); CHILD(n->as.case_stmt.arms); break;
    case AST_RETURN: case AST_EXIT:
        CHILD(n->as.transfer.value); CHILD(n->as.transfer.guard); break;
    case AST_ASSERT: case AST_PRECONDITION: case AST_POSTCONDITION: case AST_INVARIANT:
        CHILD(n->as.assertion.abstraction); CHILD(n->as.assertion.condition); break;
    case AST_PARAMETERS: case AST_BIND_DECL: case AST_STRUCTURED_CONSTANT:
    case AST_CODE: case AST_EXPORTS: case AST_IF: case AST_LABELS:
        CHILD(n->as.list.items); break;
    case AST_UNIT: case AST_INITIAL_ACTION: case AST_FINAL_ACTION: case AST_BLOCK: case AST_LOOP:
    case AST_CALL_STATEMENT: case AST_BITS: case AST_INITIALIZER: case AST_GUARD:
        CHILD(n->as.single.value); break;
    case AST_UNARY: CHILD(n->as.unary.operand); break;
    case AST_BINARY: CHILD(n->as.binary.left); CHILD(n->as.binary.right); break;
    case AST_APPLY: CHILD(n->as.apply.callee); CHILD(n->as.apply.arguments); break;
    case AST_SELECT: CHILD(n->as.select.base); break;
    case AST_DEREFERENCE: CHILD(n->as.dereference.operand); break;
    case AST_RANGE: CHILD(n->as.range.lower); CHILD(n->as.range.upper); break;
    case AST_ENUMERATION: CHILD(n->as.enumeration.values); break;
    case AST_NAME: case AST_LITERAL: case AST_ALL: case AST_ACTUAL:
    case AST_FORWARD: case AST_SYMBOL: break;
    }
#undef CHILD
    return count;
}

size_t ast_children(AstNode *node, AstNode **children)
{
    AstNode **slots[AST_MAX_CHILDREN];
    size_t count = ast_child_slots(node, slots);
    for (size_t i = 0; i < count; i++) children[i] = *slots[i];
    return count;
}

size_t ast_compilation_children(AstNode *node, AstNode **children)
{
    if (node->flags & AST_FLAG_ANNOTATION) return 0;
    size_t count = ast_children(node, children), retained = 0;
    for (size_t i = 0; i < count; i++) {
        if (node->kind == AST_INVARIANT && children[i] == node->as.assertion.abstraction) continue;
        children[retained++] = children[i];
    }
    return retained;
}
