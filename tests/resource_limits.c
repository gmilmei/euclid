#include "cgen_bounds.h"
#include "cgen_types.h"
#include "cgen_values.h"
#include "cgen_modules.h"
#include "cgen_module_walk.h"
#include "record_model.h"
#include "type_access.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SourceSpan site(void)
{
    return (SourceSpan){.file_name = "resource \"é.euc",
        .start = {.line = 17, .column = 9}, .end = {.line = 17, .column = 10}};
}

static void cached(AstNode *node, AstKind kind, ExpressionType type)
{
    *node = (AstNode){.kind = kind, .span = site(), .expression_type = type,
        .expression_type_state = 2};
}

static void member_boundary(void)
{
    const size_t counts[] = {255, 256, 257, 1025};
    for (size_t c = 0; c < sizeof counts / sizeof *counts; c++) {
        size_t count = counts[c];
        FILE *stream = tmpfile(); assert(stream);
        SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stream);
        AstNode *arrays = calloc(count, sizeof(*arrays));
        AstNode *calls = calloc(count, sizeof(*calls));
        assert(arrays && calls);
        AstNode leaf = {.kind = AST_SYMBOL}, argument = {.kind = AST_LITERAL};
        for (size_t i = 0; i < count; i++)
            arrays[i] = (AstNode){.kind = AST_ARRAY_TYPE, .span = site(),
                .as.type_form = {.element = i + 1 < count ? &arrays[i + 1] : &leaf}};
        AstNode declaration = {.kind = AST_VAR_DECL, .as.declaration = {.type = arrays}};
        Symbol symbol = {.kind = SYMBOL_VARIABLE, .declaration = &declaration};
        AstNode variable = {.kind = AST_NAME, .span = site(), .symbol = &symbol};
        for (size_t i = 0; i < count; i++)
            calls[i] = (AstNode){.kind = AST_APPLY, .span = site(),
                .as.apply = {.callee = i ? &calls[i - 1] : &variable, .arguments = &argument}};
        SemanticTypeView view = semantic_type_view(&context, &calls[count - 1]);
        assert(view.shape == &leaf && !context.diagnostics.errors);
        /* A malformed active path terminates, without losing the valid root. */
        calls[0].as.apply.callee = &calls[count - 1];
        view = semantic_type_view(&context, &calls[count - 1]);
        assert(view.cycle && !view.shape && !context.diagnostics.errors);
        fclose(stream); free(arrays); free(calls);
    }
}

static void pointer_member_boundary(void)
{
    enum { COUNT = 1025 };
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stream);
    AstNode *pointers = calloc(COUNT, sizeof(*pointers));
    AstNode *collections = calloc(COUNT, sizeof(*collections));
    AstNode *dereferences = calloc(COUNT, sizeof(*dereferences));
    assert(pointers && collections && dereferences);
    AstNode leaf = {.kind = AST_SYMBOL};
    AstNode declaration = {.kind = AST_VAR_DECL, .as.declaration = {.type = pointers}};
    Symbol symbol = {.kind = SYMBOL_VARIABLE, .declaration = &declaration};
    AstNode variable = {.kind = AST_NAME, .span = site(), .symbol = &symbol};
    for (size_t i = 0; i < COUNT; i++) {
        pointers[i] = (AstNode){.kind = AST_POINTER_TYPE,
            .as.type_form = {.element = &collections[i]}};
        collections[i] = (AstNode){.kind = AST_COLLECTION_TYPE,
            .as.type_form = {.element = i + 1 < COUNT ? &pointers[i + 1] : &leaf}};
        dereferences[i] = (AstNode){.kind = AST_DEREFERENCE, .span = site(),
            .as.dereference = {.operand = i ? &dereferences[i - 1] : &variable}};
    }
    SemanticTypeView view = semantic_type_view(&context, &dereferences[COUNT - 1]);
    assert(view.shape == &leaf && !context.diagnostics.errors);
    fclose(stream); free(pointers); free(collections); free(dereferences);
}

static void qualifier_boundary(void)
{
    const size_t counts[] = {512, 513, 1025};
    for (size_t c = 0; c < sizeof counts / sizeof *counts; c++) {
        size_t count = counts[c];
        FILE *stream = tmpfile(); assert(stream);
        SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stream);
        AstNode *calls = calloc(count, sizeof(*calls));
        AstNode *instances = calloc(count, sizeof(*instances));
        assert(calls && instances);
        AstNode callee, array;
        cached(&callee, AST_SYMBOL, (ExpressionType){.kind = TYPE_BOOLEAN, .denotes_type = true});
        cached(&array, AST_NAME, (ExpressionType){.kind = TYPE_ARRAY});
        AstNode component = {.kind = AST_SELECT, .span = site(),
            .as.select = {.base = &array, .field = "ComponentType"}};
        for (size_t i = 0; i < count; i++) {
            cached(&calls[i], AST_APPLY, callee.expression_type);
            calls[i].as.apply.callee = &callee;
            calls[i].type_instance = &instances[i];
            instances[i].type_definition = i + 1 < count ? &calls[i + 1] : NULL;
        }
        TypeAccess access = semantic_type_access(&context, calls, NULL, TYPE_ACCESS_COMPONENT);
        assert(!access.component && !context.diagnostics.errors);
        instances[count - 1].type_definition = &component;
        access = semantic_type_access(&context, calls, NULL, TYPE_ACCESS_COMPONENT);
        assert(access.component == &component && access.component_array == &array);
        /* A cyclic definition still permits a successful callee fallback. */
        instances[count - 1].type_definition = calls;
        calls[count - 1].as.apply.callee = &component;
        access = semantic_type_access(&context, calls, NULL, TYPE_ACCESS_COMPONENT);
        assert(access.component == &component && !context.diagnostics.errors);
        calls[count - 1].as.apply.callee = &callee;
        access = semantic_type_access(&context, calls, NULL, TYPE_ACCESS_COMPONENT);
        assert(!access.component && !context.diagnostics.errors);
        fclose(stream); free(calls); free(instances);
    }
}

static void binding_access_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *selections = calloc(COUNT, sizeof(*selections)); assert(selections);
    Scope scope = {.kind = SCOPE_BLOCK};
    Symbol root = {.kind = SYMBOL_VARIABLE, .scope = &scope, .span = site()};
    Symbol field = {.kind = SYMBOL_FIELD, .span = site()};
    AstNode variable = {.kind = AST_NAME, .scope = &scope, .span = site(), .symbol = &root};
    AstNode inner = {.span = site()}, outer = {.span = site()};
    inner.span.start.line = 19; outer.span.start.line = 23;
    for (size_t i = 0; i < COUNT; i++) {
        cached(&selections[i], AST_SELECT, (ExpressionType){.kind = TYPE_BOOLEAN});
        selections[i].scope = &scope; selections[i].symbol = &field;
        selections[i].as.select.base = i ? &selections[i - 1] : &variable;
        selections[i].as.select.field_span = site();
    }
    AstNode value = {.kind = AST_LITERAL};
    AstNode assignment = {.kind = AST_ASSIGN, .span = site(),
        .as.assignment = {.target = &selections[COUNT - 1], .value = &value}};
    for (size_t mode = 0; mode < 3; mode++) {
        FILE *stream = tmpfile(); assert(stream);
        SemanticContext context = {.program = &assignment};
        diagnostics_init(&context.diagnostics, stream);
        selections[0].binding_restriction = mode == 2 ? &inner : NULL;
        selections[COUNT - 1].binding_restriction = mode ? &outer : NULL;
        assert(semantic_check_bindings(&context) == (mode == 0));
        assert(!context.deferred_bindings);
        if (mode) {
            rewind(stream); char text[1024] = {0};
            assert(fread(text, 1, sizeof text - 1, stream));
            assert(strstr(text, ":17:9: error: assignment target is readonly"));
            assert(strstr(text, mode == 2 ? ":19:9: note: readonly access" : ":23:9: note: readonly access"));
            assert(context.diagnostics.errors == 1);
        }
        fclose(stream);
    }
    free(selections);
}

static void export_list_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *shapes = calloc(COUNT + 1, sizeof(*shapes));
    AstNode *declarations = calloc(COUNT + 1, sizeof(*declarations));
    AstNode *lists = calloc(COUNT + 2, sizeof(*lists));
    AstNode *items = calloc(COUNT + 2, sizeof(*items));
    AstNode *names = calloc(COUNT + 1, sizeof(*names));
    Symbol *symbols = calloc(COUNT + 1, sizeof(*symbols));
    Scope *scopes = calloc(COUNT + 1, sizeof(*scopes));
    assert(shapes && declarations && lists && items && names && symbols && scopes);
    for (size_t i = 0; i <= COUNT; i++) {
        cached(&shapes[i], i == COUNT ? AST_ENUMERATION : AST_RECORD_TYPE,
            (ExpressionType){.kind = i == COUNT ? TYPE_ENUM : TYPE_RECORD,
                .identity = &shapes[i], .denotes_type = true});
        shapes[i].scope = &scopes[i];
        scopes[i] = (Scope){.kind = SCOPE_RECORD, .owner = &shapes[i],
            .symbols = i < COUNT ? &symbols[i + 1] : NULL,
            .next_allocated = i < COUNT ? &scopes[i + 1] : NULL};
        declarations[i] = (AstNode){.kind = AST_TYPE_DECL, .as.declaration = {.type = &shapes[i]}};
        symbols[i] = (Symbol){.kind = SYMBOL_TYPE, .name = i ? "Child" : "Root",
            .length = i ? 5 : 4, .declaration = &declarations[i], .span = site()};
        names[i] = (AstNode){.kind = AST_NAME, .span = site(),
            .symbol = i ? NULL : &symbols[0],
            .as.text = {.data = symbols[i].name, .length = symbols[i].length}};
        lists[i] = (AstNode){.kind = AST_EXPORTS, .span = site(), .as.list = {.items = &items[i]}};
        items[i] = (AstNode){.kind = AST_EXPORT_ITEM, .span = site(),
            .as.export = {.target = &names[i], .with = &lists[i + 1]}};
    }
    Symbol red = {.kind = SYMBOL_ENUM_VALUE, .name = "red", .length = 3, .declaration = &shapes[COUNT]};
    Symbol blue = {.kind = SYMBOL_ENUM_VALUE, .name = "blue", .length = 4, .declaration = &shapes[COUNT]};
    AstNode red_name = {.kind = AST_NAME, .symbol = &red, .as.text = {.data = "red", .length = 3}};
    AstNode blue_name = {.kind = AST_NAME, .symbol = &blue, .as.text = {.data = "blue", .length = 4}};
    red_name.next = &blue_name; shapes[COUNT].as.enumeration.values = &red_name;
    AstNode low = red_name, high = blue_name; low.next = NULL;
    AstNode range = {.kind = AST_RANGE, .span = site(), .as.range = {.lower = &low, .upper = &high}};
    lists[COUNT + 1] = (AstNode){.kind = AST_EXPORTS, .span = site(), .as.list = {.items = &items[COUNT + 1]}};
    items[COUNT + 1] = (AstNode){.kind = AST_EXPORT_ITEM, .span = site(), .as.export = {.target = &range}};
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {.program = lists, .scopes = scopes};
    diagnostics_init(&context.diagnostics, stream);
    assert(semantic_resolve_members(&context));
    assert(!context.diagnostics.errors && !context.deferred_members);
    AstNode *expanded = lists[COUNT + 1].as.list.items;
    assert(expanded->as.export.target->symbol == &red);
    assert(expanded->next && expanded->next->as.export.target->symbol == &blue);
    assert(!expanded->next->next);
    for (size_t i = 0; i <= COUNT; i++) assert(names[i].symbol == &symbols[i]);
    /* A completed shared child list is legal in a later sibling branch. */
    AstNode sibling = items[0];
    items[0].next = &sibling;
    assert(semantic_resolve_members(&context));
    assert(!context.diagnostics.errors);
    items[0].next = NULL;
    /* Invalid components at the same depth retain their source diagnostic. */
    expanded->as.export.target->as.text.data[0] = 'x';
    assert(!semantic_resolve_members(&context));
    rewind(stream); char text[1024] = {0}; assert(fread(text, 1, sizeof text - 1, stream));
    assert(strstr(text, ":17:9: error: unknown component 'xed' in export with list"));
    fclose(stream); stream = tmpfile(); assert(stream);
    diagnostics_init(&context.diagnostics, stream);
    scopes[0].symbols = &symbols[0];
    names[1].as.text = names[0].as.text;
    items[1].as.export.with = &lists[1];
    assert(!semantic_resolve_members(&context));
    rewind(stream); memset(text, 0, sizeof text);
    assert(fread(text, 1, sizeof text - 1, stream));
    assert(strstr(text, ":17:9: error: cyclic export with list"));
    while (context.ast.nodes) {
        AstNode *node = context.ast.nodes; context.ast.nodes = node->next_allocated;
        if (node->kind == AST_NAME) free(node->as.text.data);
        free(node);
    }
    while (context.member_policies) {
        MemberPolicy *entry = context.member_policies;
        context.member_policies = entry->next_allocated; free(entry);
    }
    fclose(stream);
    free(shapes); free(declarations); free(lists); free(items); free(names); free(symbols); free(scopes);
}

static void record_comparison_boundary(void)
{
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stderr);
    const size_t counts[] = {510, 511, 513, 1025};
    for (size_t c = 0; c < sizeof counts / sizeof *counts; c++) {
        size_t count = counts[c];
        AstNode *left = calloc(count, sizeof(*left)), *right = calloc(count, sizeof(*right));
        assert(left && right);
        AstNode range = {.kind = AST_RANGE}, index, leaf;
        ExpressionType scalar = {.kind = TYPE_INTEGER, .range = &range, .denotes_type = true};
        cached(&index, AST_RANGE, scalar); cached(&leaf, AST_SYMBOL, scalar);
        for (size_t i = 0; i < count; i++) {
            cached(&left[i], AST_ARRAY_TYPE, (ExpressionType){.kind = TYPE_ARRAY, .identity = &left[i], .denotes_type = true});
            cached(&right[i], AST_ARRAY_TYPE, (ExpressionType){.kind = TYPE_ARRAY, .identity = &right[i], .denotes_type = true});
            left[i].as.type_form.index = right[i].as.type_form.index = &index;
            left[i].as.type_form.element = i + 1 < count ? &left[i + 1] : &leaf;
            right[i].as.type_form.element = i + 1 < count ? &right[i + 1] : &leaf;
        }
        AstNode a, b;
        cached(&a, AST_NAME, left[0].expression_type); cached(&b, AST_NAME, right[0].expression_type);
        a.as.text.data = b.as.text.data = "data";
        AstNode x = {.kind = AST_VAR_DECL, .as.declaration = {.names = &a, .type = left}};
        AstNode y = {.kind = AST_VAR_DECL, .as.declaration = {.names = &b, .type = right}};
        AstNode first = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = &x}};
        AstNode second = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = &y}};
        assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_EQUAL);
        AstNode different;
        cached(&different, AST_SYMBOL, (ExpressionType){.kind = TYPE_BOOLEAN});
        right[count - 1].as.type_form.element = &different;
        assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
        left[count - 1].as.type_form.element = left;
        right[count - 1].as.type_form.element = right;
        assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_EQUAL);
        right[count - 1].as.type_form.index = &different;
        assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
        assert(record_model_basic_equal(&context, &first, &first) == RECORD_SYNTAX_EQUAL);
        free(left); free(right);
    }
    assert(!context.diagnostics.errors);
}

static void tag_traversal_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *arrays = calloc(COUNT, sizeof(*arrays));
    AstNode *binary = calloc(COUNT, sizeof(*binary));
    assert(arrays && binary);
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stream);
    AstNode owner = {.kind = AST_TYPE_DECL};
    Scope prototype = {.kind = SCOPE_PROTOTYPE, .owner = &owner};
    Symbol formal = {.kind = SYMBOL_PARAMETER, .scope = &prototype};
    AstNode tag = {.kind = AST_NAME, .symbol = &formal};
    AstNode variant = {.kind = AST_VARIANT, .as.variant = {.tag = &tag}};
    AstNode shape = {.kind = AST_RECORD_TYPE};
    AstNode element = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = &variant}};
    AstNode field = {.kind = AST_VAR_DECL, .as.declaration = {.type = arrays}};
    owner.as.declaration.type = &shape;
    AstNode marker = {.kind = AST_ACTUAL, .span = site(), .as.text = {.data = "parameter"},
        .constant_class = CONSTANT_CLASS_FIXED, .constant_class_state = 2};
    AstNode declaration = {.kind = AST_CONST_DECL, .as.declaration = {.value = &marker}};
    Symbol alias = {.kind = SYMBOL_CONSTANT, .declaration = &declaration, .type_formal = &formal};
    AstNode value = {.kind = AST_NAME, .span = site(), .symbol = &alias,
        .constant_class = CONSTANT_CLASS_FIXED, .constant_class_state = 2};
    for (size_t i = 0; i < COUNT; i++)
        arrays[i] = (AstNode){.kind = AST_ARRAY_TYPE, .span = site(),
            .as.type_form = {.element = i + 1 < COUNT ? &arrays[i + 1] : &element}};
    shape.as.type_form.members = &field;
    assert(semantic_parameter_tag(&context, &value));
    /* A referenced named body does not establish ownership in this prototype. */
    AstNode foreign = {.kind = AST_TYPE_DECL, .as.declaration = {.type = &element}};
    Symbol foreign_type = {.kind = SYMBOL_TYPE, .declaration = &foreign};
    AstNode reference = {.kind = AST_NAME, .symbol = &foreign_type};
    field.as.declaration.type = &reference;
    assert(!semantic_parameter_tag(&context, &value));
    /* A cyclic unrelated owned branch still allows the following tag. */
    field.as.declaration.type = arrays; field.next = &variant;
    arrays[0].as.type_form.element = arrays;
    assert(semantic_parameter_tag(&context, &value));
    shape.as.type_form.members = &variant;
    AstNode manifest = {.kind = AST_LITERAL, .span = site(),
        .constant_class = CONSTANT_CLASS_MANIFEST, .constant_class_state = 2};
    for (size_t i = 0; i < COUNT; i++)
        binary[i] = (AstNode){.kind = AST_BINARY, .span = site(),
            .as.binary = {.op = AST_ADD, .left = i ? &binary[i - 1] : &value, .right = &manifest},
            .constant_class = CONSTANT_CLASS_FIXED, .constant_class_state = 2};
    assert(semantic_parameter_tag(&context, &binary[COUNT - 1]));
    /* The same growing expression occurs on both edges: evaluate once. */
    for (size_t i = 0; i < COUNT; i++) binary[i].as.binary.right = binary[i].as.binary.left;
    assert(semantic_parameter_tag(&context, &binary[COUNT - 1]));
    /* Shared actual nodes need distinct marker contexts. */
    binary[0].as.binary.right = &marker;
    assert(!semantic_parameter_tag(&context, &binary[COUNT - 1]));
    binary[0].as.binary.right = &binary[COUNT - 1];
    assert(!semantic_parameter_tag(&context, &binary[COUNT - 1]));
    binary[0].as.binary.right = &manifest;
    assert(semantic_parameter_tag(&context, &binary[COUNT - 1]));
    assert(!semantic_parameter_tag(&context, &manifest));
    assert(!context.diagnostics.errors);
    fclose(stream); free(arrays); free(binary);
}

static void variant_comparison_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *left = calloc(COUNT, sizeof(*left)), *right = calloc(COUNT, sizeof(*right));
    AstNode *a = calloc(COUNT, sizeof(*a)), *b = calloc(COUNT, sizeof(*b));
    assert(left && right && a && b);
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stderr);
    AstNode tag;
    cached(&tag, AST_NAME, (ExpressionType){.kind = TYPE_BOOLEAN});
    for (size_t i = 0; i < COUNT; i++) {
        left[i] = (AstNode){.kind = AST_VARIANT, .as.variant = {.tag = &tag, .arms = &a[i]}};
        right[i] = (AstNode){.kind = AST_VARIANT, .as.variant = {.tag = &tag, .arms = &b[i]}};
        a[i] = (AstNode){.kind = AST_VARIANT_ARM, .flags = AST_FLAG_OTHERWISE,
            .as.arm = {.body = i + 1 < COUNT ? &left[i + 1] : NULL}};
        b[i] = (AstNode){.kind = AST_VARIANT_ARM, .flags = AST_FLAG_OTHERWISE,
            .as.arm = {.body = i + 1 < COUNT ? &right[i + 1] : NULL}};
    }
    AstNode first = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = left}};
    AstNode second = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = right}};
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_EQUAL);
    b[COUNT - 1].flags = 0;
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
    b[COUNT - 1].flags = AST_FLAG_OTHERWISE;
    right[COUNT - 1].as.variant.default_value = &tag;
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
    right[COUNT - 1].as.variant.default_value = NULL;
    AstNode literal = {.kind = AST_LITERAL}, range = {.kind = AST_RANGE};
    AstNode labels_a = {.kind = AST_LABELS, .as.list = {.items = &literal}};
    AstNode labels_b = {.kind = AST_LABELS, .as.list = {.items = &range}};
    a[COUNT - 1].as.arm.labels = &labels_a; b[COUNT - 1].as.arm.labels = &labels_b;
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
    assert(!context.diagnostics.errors);
    free(left); free(right); free(a); free(b);
}

static void recursive_record_comparison(void)
{
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stderr);
    AstNode first = {.kind = AST_RECORD_TYPE}, second = {.kind = AST_RECORD_TYPE};
    AstNode a, b, x, y;
    cached(&a, AST_NAME, (ExpressionType){.kind = TYPE_RECORD, .identity = &first});
    cached(&b, AST_NAME, (ExpressionType){.kind = TYPE_RECORD, .identity = &second});
    cached(&x, AST_NAME, (ExpressionType){.kind = TYPE_BOOLEAN});
    cached(&y, AST_NAME, (ExpressionType){.kind = TYPE_BOOLEAN});
    a.as.text.data = b.as.text.data = "recursive";
    x.as.text.data = y.as.text.data = "tail";
    AstNode tail_a = {.kind = AST_VAR_DECL, .as.declaration = {.names = &x}};
    AstNode tail_b = {.kind = AST_VAR_DECL, .as.declaration = {.names = &y}};
    AstNode head_a = {.kind = AST_VAR_DECL, .as.declaration = {.names = &a}, .next = &tail_a};
    AstNode head_b = {.kind = AST_VAR_DECL, .as.declaration = {.names = &b}, .next = &tail_b};
    first.as.type_form.members = &head_a; second.as.type_form.members = &head_b;
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_EQUAL);
    y.expression_type.kind = TYPE_CHAR;
    assert(record_model_basic_equal(&context, &first, &second) == RECORD_SYNTAX_DIFFERENT);
    assert(!context.diagnostics.errors);
}

static void type_measure_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *records = calloc(COUNT, sizeof(*records));
    AstNode *fields = calloc(COUNT, sizeof(*fields));
    AstNode *names = calloc(COUNT, sizeof(*names));
    assert(records && fields && names);
    FILE *stream = tmpfile(); assert(stream);
    Diagnostics diagnostics; diagnostics_init(&diagnostics, stream);
    AstNode leaf = {.kind = AST_SYMBOL, .span = site(), .as.text = {.data = "StorageUnit"}};
    for (size_t i = 0; i < COUNT; i++) {
        records[i] = (AstNode){.kind = AST_RECORD_TYPE, .span = site(), .as.type_form = {.members = &fields[i]}};
        fields[i] = (AstNode){.kind = AST_VAR_DECL, .as.declaration = {.names = &names[i],
            .type = i + 1 < COUNT ? &records[i + 1] : &leaf}};
        names[i] = (AstNode){.kind = AST_NAME, .span = site()};
    }
    for (unsigned module = 0; module < 2; module++) {
        for (size_t i = 0; i < COUNT; i++) records[i].kind = module ? AST_MODULE_TYPE : AST_RECORD_TYPE;
        assert(constant_type_class(records, &diagnostics) == CONSTANT_CLASS_MANIFEST);
        ConstantValue size = constant_type_measure(records, false, &diagnostics);
        ConstantValue alignment = constant_type_measure(records, true, &diagnostics);
        assert(size.kind == CONSTANT_INTEGER && size.magnitude == 1);
        assert(alignment.kind == CONSTANT_INTEGER && alignment.magnitude == 1);
        leaf.kind = AST_POINTER_TYPE;
        assert(constant_type_class(records, &diagnostics) == CONSTANT_CLASS_FIXED);
        size = constant_type_measure(records, false, &diagnostics);
        assert(size.kind == CONSTANT_INTEGER && size.magnitude == sizeof(void *));
        leaf.kind = AST_NAME;
        assert(constant_type_class(records, &diagnostics) == CONSTANT_CLASS_UNKNOWN);
        assert(constant_type_measure(records, false, &diagnostics).kind == CONSTANT_UNKNOWN);
        fields[COUNT - 1].as.declaration.type = records;
        assert(constant_type_class(records, &diagnostics) == CONSTANT_CLASS_UNKNOWN);
        assert(constant_type_measure(records, false, &diagnostics).kind == CONSTANT_UNKNOWN);
        fields[COUNT - 1].as.declaration.type = &leaf; leaf.kind = AST_SYMBOL;
    }
    assert(!diagnostics.errors);
    fclose(stream); free(records); free(fields); free(names);
}

static void empty_type_measures(void)
{
    Diagnostics diagnostics; diagnostics_init(&diagnostics, stderr);
    AstNode leaf = {.kind = AST_POINTER_TYPE};
    AstNode low = {.kind = AST_LITERAL, .constant_state = 2,
        .constant = {.kind = CONSTANT_INTEGER, .magnitude = 1}};
    AstNode high = low; high.constant.magnitude = 0;
    AstNode range = {.kind = AST_RANGE, .as.range = {.lower = &low, .upper = &high}};
    AstNode array = {.kind = AST_ARRAY_TYPE, .as.type_form = {.index = &range, .element = &leaf}};
    AstNode name = {.kind = AST_NAME};
    AstNode field = {.kind = AST_VAR_DECL, .as.declaration = {.names = &name, .type = &array}};
    AstNode record = {.kind = AST_RECORD_TYPE, .as.type_form = {.members = &field}};
    AstNode module = {.kind = AST_MODULE_TYPE, .as.type_form = {.members = &field}};
    ConstantValue value = constant_type_measure(&array, false, &diagnostics);
    assert(value.kind == CONSTANT_INTEGER && value.magnitude == 0);
    value = constant_type_measure(&array, true, &diagnostics);
    assert(value.kind == CONSTANT_INTEGER && value.magnitude == _Alignof(void *));
    value = constant_type_measure(&record, false, &diagnostics);
    assert(value.kind == CONSTANT_INTEGER && value.magnitude == sizeof(void *));
    value = constant_type_measure(&module, false, &diagnostics);
    assert(value.kind == CONSTANT_INTEGER && value.magnitude == 0);
    value = constant_type_measure(&module, true, &diagnostics);
    assert(value.kind == CONSTANT_INTEGER && value.magnitude == 1);
    high.constant.magnitude = UINT64_MAX;
    low.constant.magnitude = 0;
    assert(constant_type_measure(&array, false, &diagnostics).kind == CONSTANT_UNKNOWN);
    assert(!diagnostics.errors);
}

static void fixed_type_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *aliases = calloc(COUNT, sizeof(*aliases));
    AstNode *declarations = calloc(COUNT, sizeof(*declarations));
    Symbol *symbols = calloc(COUNT, sizeof(*symbols));
    assert(aliases && declarations && symbols);
    FILE *stream = tmpfile(); assert(stream);
    AstNode owner = {.kind = AST_MODULE_TYPE, .flags = AST_FLAG_MACHINE};
    Scope scope = {.kind = SCOPE_MODULE, .owner = &owner, .symbols = symbols};
    owner.scope = &scope;
    SemanticContext context = {.has_fixed_addresses = true, .scopes = &scope};
    diagnostics_init(&context.diagnostics, stream);
    AstNode lower = {.kind = AST_LITERAL, .span = site(), .constant_state = 2,
        .constant = {.kind = CONSTANT_INTEGER}, .constant_class_state = 2, .constant_class = CONSTANT_CLASS_MANIFEST};
    AstNode upper = lower; upper.constant.magnitude = 255;
    AstNode range = {.kind = AST_RANGE, .span = site(), .as.range = {.lower = &lower, .upper = &upper}};
    for (size_t i = 0; i < COUNT; i++) {
        declarations[i] = (AstNode){.kind = AST_TYPE_DECL, .as.declaration = {
            .type = i + 1 < COUNT ? &aliases[i + 1] : &range}};
        symbols[i] = (Symbol){.kind = SYMBOL_TYPE, .name = "Alias", .length = 5, .scope = &scope,
            .declaration = &declarations[i], .next = i + 1 < COUNT ? &symbols[i + 1] : NULL};
        aliases[i] = (AstNode){.kind = AST_NAME, .span = site(), .symbol = &symbols[i]};
    }
    AstNode address = {.kind = AST_ADDRESS, .span = site(), .as.address = {.value = &lower}};
    AstNode variable = {.kind = AST_VAR_DECL, .span = site(), .scope = &scope,
        .as.declaration = {.type = aliases, .address = &address}};
    semantic_fixed_address_rules(&context, &variable);
    assert(!context.diagnostics.errors);
    /* The member walker has its own former budget: exercise nested records. */
    AstNode field_name = {.kind = AST_NAME};
    for (size_t i = 0; i < COUNT; i++) {
        aliases[i] = (AstNode){.kind = AST_RECORD_TYPE, .span = site(),
            .as.type_form = {.members = &declarations[i]}};
        declarations[i] = (AstNode){.kind = AST_VAR_DECL,
            .as.declaration = {.names = &field_name, .type = i + 1 < COUNT ? &aliases[i + 1] : &range}};
    }
    semantic_fixed_address_rules(&context, &variable);
    assert(!context.diagnostics.errors);
    upper.constant_class = CONSTANT_CLASS_FIXED;
    semantic_fixed_address_rules(&context, &variable);
    assert(context.diagnostics.errors == 1);
    rewind(stream); char text[1024] = {0}; assert(fread(text, 1, sizeof text - 1, stream));
    assert(strstr(text, ":17:9: error: fixed-address component requires a manifest type"));
    fclose(stream); free(aliases); free(declarations); free(symbols);
}

static void implicit_expression_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *expressions = calloc(COUNT, sizeof(*expressions)); assert(expressions);
    AstNode one, zero, marker, element, range, array;
    ExpressionType scalar = {.kind = TYPE_INTEGER};
    cached(&one, AST_LITERAL, scalar); one.constant_state = 2;
    one.constant = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = 1};
    one.constant_class_state = 2; one.constant_class = CONSTANT_CLASS_MANIFEST;
    zero = one; zero.constant.magnitude = 0;
    cached(&marker, AST_ACTUAL, scalar); marker.as.text.data = "unknown";
    marker.constant_state = marker.constant_class_state = 2;
    cached(&element, AST_SYMBOL, (ExpressionType){.kind = TYPE_BOOLEAN});
    for (size_t i = 0; i < COUNT; i++) {
        cached(&expressions[i], AST_BINARY, scalar);
        expressions[i].as.binary.op = AST_ADD;
        expressions[i].as.binary.left = i ? &expressions[i - 1] : &marker;
        expressions[i].as.binary.right = &zero;
        expressions[i].constant_state = expressions[i].constant_class_state = 2;
    }
    cached(&range, AST_RANGE, (ExpressionType){.kind = TYPE_INTEGER, .range = &range, .denotes_type = true});
    range.as.range.lower = &one; range.as.range.upper = &expressions[COUNT - 1];
    cached(&array, AST_ARRAY_TYPE, (ExpressionType){.kind = TYPE_ARRAY, .identity = &array, .denotes_type = true});
    array.as.type_form.index = &range; array.as.type_form.element = &element;
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {.program = &array}; diagnostics_init(&context.diagnostics, stream);
    Generator generator = {.context = &context, .out = stream, .globals = stream};
    ArrayLayout layout = {0};
    assert(cgen_array_layout(&generator, array.expression_type, &array, &layout));
    assert(layout.dynamic && layout.variable_bounds && !generator.failed && !context.diagnostics.errors);
    /* With no implicit marker, a shared graph still terminates with the ordinary error. */
    expressions[0].as.binary.left = &zero;
    for (size_t i = 0; i < COUNT; i++) expressions[i].as.binary.right = expressions[i].as.binary.left;
    assert(!cgen_array_layout(&generator, array.expression_type, &array, &layout));
    rewind(stream); char text[1024] = {0}; assert(fread(text, 1, sizeof text - 1, stream));
    assert(strstr(text, ":17:9: error: C generation requires manifest array index bounds"));
    assert(context.diagnostics.errors == 1);
    fclose(stream); free(expressions);
}

static void structured_projection_boundary(void)
{
    enum { COUNT = 1025 };
    AstNode *nodes = calloc(COUNT + 1, sizeof(*nodes));
    AstNode *declarations = calloc(COUNT + 1, sizeof(*declarations));
    Symbol *symbols = calloc(COUNT + 1, sizeof(*symbols));
    assert(nodes && declarations && symbols);
    AstNode array = {.kind = AST_ARRAY_TYPE};
    ExpressionType type = {.kind = TYPE_ARRAY, .identity = &array};
    for (size_t i = 0; i <= COUNT; i++) {
        cached(&nodes[i], AST_NAME, type); nodes[i].symbol = &symbols[i];
        declarations[i] = (AstNode){.kind = AST_CONST_DECL,
            .as.declaration = {.value = i < COUNT ? &nodes[i + 1] : NULL, .type = i == COUNT ? &array : NULL}};
        symbols[i] = (Symbol){.kind = SYMBOL_CONSTANT, .declaration = &declarations[i],
            .standard = i < COUNT ? STANDARD_COMPONENT : STANDARD_NONE};
    }
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {.program = nodes}; diagnostics_init(&context.diagnostics, stream);
    AggregateStorage stored = {.symbol = &symbols[COUNT], .global = true,
        .argument_snapshot = true, .initialized = true};
    Generator generator = {.context = &context, .out = stream, .globals = stream, .aggregates = &stored};
    assert(cgen_aggregate_value(&generator, nodes) == &stored);
    assert(!generator.failed && !context.diagnostics.errors);
    declarations[COUNT - 1].as.declaration.value = nodes;
    assert(!cgen_aggregate_value(&generator, nodes));
    rewind(stream); char text[1024] = {0}; assert(fread(text, 1, sizeof text - 1, stream));
    assert(strstr(text, ":17:9: error: cyclic structured input projection"));
    fclose(stream); stream = tmpfile(); assert(stream);
    diagnostics_init(&context.diagnostics, stream);
    generator.out = generator.globals = stream; generator.failed = false;
    /* Existing frozen storage takes precedence over the now cyclic recipe. */
    stored.symbol = symbols;
    assert(cgen_aggregate_value(&generator, nodes) == &stored);
    assert(!generator.failed && !context.diagnostics.errors);
    fclose(stream); free(nodes); free(declarations); free(symbols);
}

static void conservative_bounds(void)
{
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stderr);
    Generator generator = {.context = &context};
    AstNode lower = {.kind = AST_LITERAL, .constant_state = 2,
        .constant = {.kind = CONSTANT_INTEGER}};
    AstNode upper = lower; upper.constant.magnitude = 1;
    AstNode range = {.kind = AST_RANGE, .as.range = {.lower = &lower, .upper = &upper}};
    AstNode leaf;
    cached(&leaf, AST_NAME, (ExpressionType){.kind = TYPE_INTEGER, .range = &range});
    AstNode *nodes = calloc(514, sizeof(*nodes)); assert(nodes);
    for (size_t i = 0; i < 514; i++) {
        cached(&nodes[i], AST_UNARY, (ExpressionType){.kind = TYPE_INTEGER});
        nodes[i].as.unary.op = AST_NEGATE;
        nodes[i].as.unary.operand = i ? &nodes[i - 1] : &leaf;
    }
    ConstantValue a, b;
    assert(cgen_scalar_recipe_bounds(&generator, &nodes[9], &a, &b));
    assert(!cgen_scalar_recipe_bounds(&generator, &nodes[513], &a, &b));
    assert(!generator.failed && !context.diagnostics.errors);
    free(nodes);
}

static void conservative_capture_context(void)
{
    enum { COUNT = 129 };
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stderr);
    AstNode *types = calloc(COUNT, sizeof(*types));
    ModuleNamespace *modules = calloc(COUNT, sizeof(*modules));
    ModuleInstance *children = calloc(COUNT - 1, sizeof(*children));
    assert(types && modules && children);
    for (size_t i = 0; i < COUNT; i++) {
        types[i].kind = AST_MODULE_TYPE; modules[i].type = &types[i];
        if (i + 1 < COUNT) {
            children[i].parent = &modules[i]; children[i].module = &modules[i + 1];
            children[i].next = i + 2 < COUNT ? &children[i + 1] : NULL;
        }
    }
    Generator generator = {.context = &context, .instances = children};
    assert(!cgen_module_result_captures(&generator, &modules[COUNT - 10], 0));
    /* The complete graph, including cycles, now has an exact absence proof. */
    assert(!cgen_module_result_captures(&generator, modules, 0));
    ModuleInstance cycle = {.parent = &modules[COUNT - 1], .module = modules, .next = children};
    generator.instances = &cycle;
    assert(!cgen_module_result_captures(&generator, modules, 0));
    Capture capture = {.place = {.kind = VALUE_AGGREGATE}};
    modules[COUNT - 1].environment = &capture;
    assert(cgen_module_result_captures(&generator, modules, 0));
    assert(!generator.failed && !context.diagnostics.errors);
    free(types); free(modules); free(children);
}

static void stable_module_paths(void)
{
    enum { COUNT = 513 };
    AstNode *types = calloc(COUNT, sizeof(*types));
    ModuleNamespace *modules = calloc(COUNT, sizeof(*modules));
    assert(types && modules);
    FILE *stream = tmpfile(); assert(stream);
    SemanticContext context = {0}; diagnostics_init(&context.diagnostics, stream);
    Generator generator = {.context = &context};
    ModuleFieldWalk walk = {0};
    AstNode root = {.kind = AST_NAME, .span = site()};
    for (size_t i = 0; i < COUNT; i++) {
        types[i].kind = AST_MODULE_TYPE; modules[i].type = &types[i];
        AstNode child = {.kind = AST_SELECT, .span = site(),
            .as.select = {.base = walk.top ? walk.top->left_source : &root}};
        assert(cgen_module_fields_push(&generator, &walk, i ? &child : &root, NULL, &modules[i], NULL, &root));
        assert(cgen_module_fields_next(&walk) == MODULE_FIELD_ENTER);
        if (walk.top->parent) assert(walk.top->left.as.select.base == walk.top->parent->left_source);
        else assert(walk.top->left_source == &root);
    }
    for (size_t i = 0; i < COUNT; i++) assert(cgen_module_fields_next(&walk) == MODULE_FIELD_LEAVE);
    assert(cgen_module_fields_next(&walk) == MODULE_FIELD_END);
    /* A shared sibling is a fresh value path, not a recursive layout. */
    for (size_t i = 0; i < 2; i++) {
        assert(cgen_module_fields_push(&generator, &walk, &root, NULL, modules, NULL, &root));
        cgen_module_fields_dispose(&walk);
    }
    assert(cgen_module_fields_push(&generator, &walk, &root, NULL, modules, NULL, &root));
    assert(!cgen_module_fields_push(&generator, &walk, &root, NULL, modules, NULL, &root));
    assert(generator.failed && context.diagnostics.errors == 1);
    rewind(stream); char text[256] = {0}; assert(fgets(text, sizeof text, stream));
    assert(strstr(text, "resource \"é.euc:17:9: error: cyclic module component path"));
    cgen_module_fields_dispose(&walk);
    fclose(stream); free(types); free(modules);
}

int main(void)
{
    member_boundary();
    pointer_member_boundary(); qualifier_boundary(); record_comparison_boundary(); conservative_bounds();
    conservative_capture_context();
    stable_module_paths();
    binding_access_boundary(); export_list_boundary();
    tag_traversal_boundary(); variant_comparison_boundary(); recursive_record_comparison();
    type_measure_boundary(); empty_type_measures(); fixed_type_boundary();
    implicit_expression_boundary(); structured_projection_boundary();
    puts("17 resource boundary/proof tests, 0 failures");
    return 0;
}
