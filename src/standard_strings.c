#include "semantic.h"
#include "scalar_standard.h"
#include "type_access.h"
#include <stdlib.h>
#include <string.h>

static AstNode *node(SemanticContext *context, AstKind kind, SourceSpan span)
{
    AstNode *result = calloc(1, sizeof(*result));
    if (!result) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while defining standard types");
        return NULL;
    }
    result->kind = kind;
    result->span = span;
    result->scope = context->current;
    result->next_allocated = context->ast.nodes;
    context->ast.nodes = result;
    return result;
}

static AstNode *name_node(SemanticContext *context, const char *name, SourceSpan span)
{
    AstNode *result = node(context, AST_NAME, span);
    if (!result) return NULL;
    size_t length = strlen(name);
    result->as.text.data = malloc(length + 1);
    if (!result->as.text.data) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, span,
                        "out of memory while defining standard types");
        return NULL;
    }
    memcpy(result->as.text.data, name, length + 1);
    result->as.text.length = length;
    return result;
}

static Symbol *define(SemanticContext *context, const char *name, SymbolKind kind,
                       StandardKind standard, AstNode *declaration)
{
    if (!declaration) return NULL;
    if (!declaration->as.declaration.names)
        declaration->as.declaration.names = name_node(context, name, declaration->span);
    if (!declaration->as.declaration.names) return NULL;
    Token token = {.kind = TOKEN_IDENTIFIER, .text = name, .length = strlen(name),
                   .span = declaration->span};
    Symbol *symbol = semantic_declare(context, &token, kind);
    if (!symbol) return NULL;
    symbol->standard = standard;
    symbol->declaration = symbol->definition = declaration;
    declaration->flags |= AST_FLAG_PERVASIVE | AST_FLAG_DECLARATION;
    declaration->scope = context->current;
    declaration->symbol = declaration->as.declaration.names->symbol = symbol;
    declaration->as.declaration.names->scope = context->current;
    return symbol;
}

static Symbol *component(SemanticContext *context, const char *name,
                          AstNode *value, bool type)
{
    AstNode *declaration = node(context, type ? AST_TYPE_DECL : AST_CONST_DECL, value->span);
    if (!declaration) return NULL;
    if (type) declaration->as.declaration.type = value;
    else declaration->as.declaration.value = value;
    return define(context, name, type ? SYMBOL_TYPE : SYMBOL_CONSTANT,
                  STANDARD_COMPONENT, declaration);
}

static bool define_io(SemanticContext *context, AstNode *type)
{
    Scope *outer = context->current;
    AstNode *decl = node(context, AST_VAR_DECL, type->span);
    if (!decl) return false;
    decl->as.declaration.type = type;
    Symbol *io = define(context, "IO", SYMBOL_VARIABLE, STANDARD_IO, decl);
    if (!io) return false;
    decl->flags &= ~AST_FLAG_PERVASIVE; /* Mutable standard state requires an import. */
    Scope *module = semantic_push_scope(context, SCOPE_MODULE, type->span);
    if (!module) return false;
    module->owner = type;
    type->scope = module;
    AstNode *state_decl = node(context, AST_VAR_DECL, type->span);
    Symbol *state = state_decl ? define(context, "@streams", SYMBOL_VARIABLE, STANDARD_IO, state_decl) : NULL;
    if (!state) { context->current = outer; return false; }
    state_decl->flags &= ~AST_FLAG_PERVASIVE;
    bool ok = true;
    for (AstNode *p = type->as.type_form.members; p && ok; p = p->next) {
        const char *name = p->as.declaration.names->as.text.data;
        StandardKind kind = !strcmp(name, "Write") ? STANDARD_WRITE :
            !strcmp(name, "WriteLn") ? STANDARD_WRITE_LN :
            !strcmp(name, "Read") ? STANDARD_READ : !strcmp(name, "ReadLn") ? STANDARD_READ_LN :
            !strcmp(name, "Eof") ? STANDARD_EOF : STANDARD_EOLN;
        bool query = standard_io_query(kind);
        Symbol *s = define(context, name, query ? SYMBOL_FUNCTION : SYMBOL_PROCEDURE, kind, p);
        Scope *scope = s ? semantic_push_scope(context, SCOPE_ROUTINE, p->span) : NULL;
        ScopeImport *effect = scope ? calloc(1, sizeof(*effect)) : NULL;
        if (!effect) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, p->span,
                            "out of memory while defining standard I/O effects");
            ok = false;
        } else {
            scope->owner = p;
            p->scope = scope;
            p->flags &= ~AST_FLAG_PERVASIVE;
            *effect = (ScopeImport){.symbol = state, .flags = query ? 0 : AST_FLAG_VAR, .span = p->span};
            scope->imports = effect;
            if (query) {
                AstNode *result = p->as.declaration.result;
                result->scope = result->as.declaration.type->scope = scope;
                result->as.declaration.type->symbol = (Symbol *)scope_find_local(outer, "Boolean", 7);
            }
        }
        context->current = module;
    }
    context->current = outer;
    return ok;
}

bool semantic_define_standard_types(SemanticContext *context)
{
    static const char source[] =
        "type SignedInt = -9223372036854775808 .. 9223372036854775807\n"
        "type UnsignedInt = 0 .. 18446744073709551615\n"
        "type StringIndex = 0 .. 9223372036854775807\n"
        "type String(length: StringIndex) = packed array 1 .. length of Char\n"
        "type IO = module exports (Write, WriteLn, Read, ReadLn, Eof, Eoln, Flush, ReadLine, WriteField, WriteText, Ok, EndOfFile, InvalidData, RangeError, NotOpen, WrongMode, AlreadyOpen, InvalidName, NoMemory, HostError, Status with (:=, =, var kind, var hostError), "
        "TextFile with (OpenRead, OpenWrite, OpenAppend, Close, Flush, IsOpen, Eof, Eoln, Read, Write, ReadLn, WriteLn, ReadLine, WriteField, WriteText), "
        "BinaryFile with (OpenRead, OpenWrite, OpenAppend, Close, Flush, IsOpen, Eof, Read, Write, ReadByte, WriteByte, ReadBytes, WriteBytes)) "
        "procedure Write = begin end Write "
        "procedure WriteLn = begin end WriteLn "
        "procedure Read = begin end Read "
        "procedure ReadLn = begin end ReadLn "
        "function Eof returns result: Boolean = begin end Eof "
        "function Eoln returns result: Boolean = begin end Eoln end IO\n";
    TokenBuffer tokens;
    bool scanned = lexer_scan("<predefined>", source, sizeof(source) - 1,
                               &tokens, context->diagnostics.stream);
    AstNode *program = scanned ? ast_parse_program(&context->ast, &tokens) : NULL;
    token_buffer_free(&tokens);
    if (!program) return false;
    AstNode *signed_int = program->as.program.declarations;
    AstNode *unsigned_int = signed_int->next;
    if (!define(context, "SignedInt", SYMBOL_TYPE, STANDARD_INTEGER_RANGE, signed_int) ||
        !define(context, "UnsignedInt", SYMBOL_TYPE, STANDARD_INTEGER_RANGE, unsigned_int))
        return false;
    /* Manual 6.1.2 defines AddressType as a nonnegative Integer subrange.
     * The initial 64-bit target uses the complete native unsigned domain. */
    Symbol *address = (Symbol *)scope_find_local(context->predefined, "AddressType", 11);
    AstNode *address_type = node(context, AST_TYPE_DECL, unsigned_int->span);
    AstNode *address_name = name_node(context, "AddressType", unsigned_int->span);
    AstNode *address_value = name_node(context, "UnsignedInt", unsigned_int->span);
    if (!address || !address_type || !address_name || !address_value) return false;
    address_value->symbol = unsigned_int->symbol;
    address_name->symbol = address_type->symbol = address;
    address_type->as.declaration.names = address_name;
    address_type->as.declaration.type = address_value;
    address_type->flags = AST_FLAG_PERVASIVE | AST_FLAG_DECLARATION;
    address->standard = STANDARD_INTEGER_RANGE;
    address->declaration = address->definition = address_type;
    Symbol *storage = (Symbol *)scope_find_local(context->predefined, "StorageUnit", 11);
    AstNode *storage_type = node(context, AST_TYPE_DECL, signed_int->span);
    AstNode *storage_shape = name_node(context, "StorageUnit", signed_int->span);
    AstNode *storage_bits = node(context, AST_LITERAL, signed_int->span);
    if (!storage || !storage_type || !storage_shape || !storage_bits) return false;
    storage_shape->kind = AST_SYMBOL;
    storage_type->as.declaration.type = storage_shape;
    storage_type->flags = AST_FLAG_PERVASIVE | AST_FLAG_DECLARATION;
    storage_type->scope = storage_shape->scope = context->predefined;
    storage->declaration = storage->definition = storage_type;
    storage_bits->as.literal.kind = TOKEN_NUMBER;
    storage_bits->as.literal.text = malloc(2);
    if (!storage_bits->as.literal.text) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, signed_int->span,
            "out of memory while defining StorageUnit metadata");
        return false;
    }
    memcpy(storage_bits->as.literal.text, "8", 2);
    storage_bits->as.literal.length = 1;
    if (!component(context, "@StorageUnit.sizeInBits", storage_bits, false)) return false;
    if (context->enable_real) {
        Symbol *real = (Symbol *)scope_find_local(context->predefined, "Real", 4);
        AstNode *declaration = node(context, AST_TYPE_DECL, signed_int->span);
        AstNode *shape = name_node(context, "Real", signed_int->span);
        if (!real || !declaration || !shape) return false;
        shape->kind = AST_SYMBOL;
        declaration->as.declaration.type = shape;
        declaration->flags = AST_FLAG_PERVASIVE | AST_FLAG_DECLARATION;
        declaration->scope = shape->scope = context->predefined;
        real->declaration = real->definition = declaration;
    }
    AstNode *index = unsigned_int->next;
    AstNode *string = index->next;
    if (!define_io(context, string->next->as.declaration.type)) return false;
    AstNode *zone = node(context, AST_VAR_DECL, signed_int->span);
    AstNode *zone_type = node(context, AST_MODULE_TYPE, signed_int->span);
    if (!zone || !zone_type) return false;
    zone->as.declaration.type = zone_type;
    Symbol *system_zone = define(context, "systemZone", SYMBOL_VARIABLE, STANDARD_SYSTEM_ZONE, zone);
    if (!system_zone) return false;
    zone->flags &= ~AST_FLAG_PERVASIVE;
    AstNode *range = index->as.declaration.type;
    AstNode *maximum = node(context, AST_CONST_DECL, range->span);
    if (!maximum) return false;
    maximum->as.declaration.value = range->as.range.upper;
    Symbol *max_symbol = define(context, "stringMaxLength", SYMBOL_CONSTANT,
                                 STANDARD_STRING_MAX, maximum);
    Symbol *index_symbol = define(context, "StringIndex", SYMBOL_TYPE,
                                   STANDARD_STRING_INDEX, index);
    Symbol *string_symbol = define(context, "String", SYMBOL_TYPE, STANDARD_STRING, string);
    if (!max_symbol || !index_symbol || !string_symbol) return false;
    AstNode *upper = name_node(context, "stringMaxLength", range->span);
    if (!upper) return false;
    upper->symbol = max_symbol;
    range->as.range.upper = upper;
    if (!component(context, "@StringIndex.first", range->as.range.lower, false) ||
        !component(context, "@StringIndex.last", upper, false)) return false;
    Scope *outer = context->current;
    Scope *prototype = semantic_push_scope(context, SCOPE_PROTOTYPE, string->span);
    if (!prototype) return false;
    prototype->owner = string;
    string->scope = prototype;
    AstNode *parameter = string->as.declaration.parameters->as.list.items;
    AstNode *name = parameter->as.declaration.names;
    Token token = {.kind = TOKEN_IDENTIFIER, .text = name->as.text.data,
                   .length = name->as.text.length, .span = name->span};
    Symbol *length = semantic_declare(context, &token, SYMBOL_PARAMETER);
    if (!length) { context->current = outer; return false; }
    length->standard = STANDARD_STRING_LENGTH;
    length->declaration = length->definition = parameter;
    parameter->scope = name->scope = prototype;
    parameter->symbol = name->symbol = length;
    parameter->as.declaration.type->symbol = index_symbol;
    AstNode *array = string->as.declaration.type;
    array->scope = prototype;
    array->as.type_form.index->as.range.upper->symbol = length;
    array->as.type_form.element->symbol = (Symbol *)scope_find_local(outer, "Char", 4);
    context->current = outer;
    if (!component(context, "@String.ComponentType", array->as.type_form.element, true) ||
        !semantic_define_scalar_standards(context) || !semantic_define_real_math(context) ||
        !semantic_define_file_types(context)) return false;
    Symbol *io = (Symbol *)scope_find_local(outer, "IO", 2);
    Scope *io_scope = io->declaration->as.declaration.type->scope;
    static const char *const names[] = {"Status", "TextFile", "BinaryFile"};
    AstNode *decl = context->builtin_program->as.program.declarations;
    context->current = io_scope;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++, decl = decl->next) {
        AstNode *alias = name_node(context, decl->symbol->name, decl->span);
        if (!alias) return false;
        alias->symbol = decl->symbol;
        if (!component(context, names[i], alias, true)) return false;
    }
    bool ok = semantic_define_io_control(context);
    context->current = outer;
    /* IO is assembled manually; its export names still need their symbols. */
    AstNode *exports = io_scope->owner->as.type_form.exports;
    for (AstNode *item = exports ? exports->as.list.items : NULL; item; item = item->next) {
        AstNode *target = item->as.export.target;
        if (target->kind == AST_NAME)
            target->symbol = (Symbol *)scope_find_local(io_scope,
                target->as.text.data, target->as.text.length);
    }
    if (context->enable_real) {
        Symbol *math = (Symbol *)scope_find_local(outer, "RealMath", 8);
        AstNode **tail = &context->builtin_program->as.program.declarations;
        while (*tail) tail = &(*tail)->next;
        *tail = math ? math->declaration : NULL;
    }
    return ok;
}

Symbol *semantic_string_member(SemanticContext *context, AstNode *shape, const char *name)
{
    Symbol *storage = (Symbol *)scope_find_local(context->predefined, "StorageUnit", 11);
    if (storage && shape == storage->definition->as.declaration.type && !strcmp(name, "sizeInBits"))
        return (Symbol *)scope_find_local(context->predefined, "@StorageUnit.sizeInBits", sizeof("@StorageUnit.sizeInBits") - 1);
    Symbol *index = (Symbol *)scope_find_local(context->predefined, "StringIndex", 11);
    Symbol *string = (Symbol *)scope_find_local(context->predefined, "String", 6);
    if (index && shape == index->definition->as.declaration.type) {
        if (!strcmp(name, "first")) return (Symbol *)scope_find_local(context->predefined, "@StringIndex.first", 18);
        if (!strcmp(name, "last")) return (Symbol *)scope_find_local(context->predefined, "@StringIndex.last", 17);
    }
    if (string && shape == string->definition->as.declaration.type) {
        if (!strcmp(name, "length")) return (Symbol *)scope_find_local(string->declaration->scope, "length", 6);
        if (!strcmp(name, "ComponentType"))
            return (Symbol *)scope_find_local(context->predefined, "@String.ComponentType", 21);
    }
    return NULL;
}

static AstNode *next_type(AstNode *node)
{
    if (node && node->kind == AST_APPLY) {
        Symbol *callee = node->as.apply.callee->symbol;
        if ((callee && callee->kind == SYMBOL_TYPE) ||
            (node->expression_type_state == 2 && node->expression_type.denotes_type)) return NULL;
        return semantic_value_type_syntax(node);
    }
    if (!node || (node->kind != AST_NAME && node->kind != AST_SELECT) || !node->symbol)
        return NULL;
    Symbol *symbol = node->symbol;
    AstNode *decl = symbol->definition ? symbol->definition : symbol->declaration;
    if (!decl) return NULL;
    if (decl->kind == AST_FUNCTION_DECL) return semantic_declaration_type_syntax(decl);
    if (symbol->kind == SYMBOL_TYPE) return decl->as.declaration.type;
    if (decl->kind == AST_VAR_DECL || decl->kind == AST_CONST_DECL ||
        decl->kind == AST_PARAMETER || decl->kind == AST_RESULT)
        return decl->as.declaration.type ? decl->as.declaration.type : decl->as.declaration.value;
    if (decl->kind == AST_BINDING || decl->kind == AST_DISCRIMINANT) return decl->as.binding.value;
    return NULL;
}

AstNode *semantic_string_length(AstNode *receiver, bool *literal, AstNode **application)
{
    AstNode *slow = receiver;
    size_t steps = 0;
    *literal = false;
    if (application) *application = NULL;
    while (receiver) {
        if (receiver->kind == AST_LITERAL && receiver->as.literal.kind == TOKEN_STRING) {
            *literal = true;
            return receiver;
        }
        if (receiver->kind == AST_APPLY) {
            Symbol *symbol = receiver->as.apply.callee->symbol;
            if (symbol && symbol->standard == STANDARD_STRING && application)
                *application = receiver;
            if (symbol && symbol->standard == STANDARD_STRING) return receiver->as.apply.arguments;
            /* Transparent aliases carry the substituted String bound in
             * their instance, rather than in the written argument list. */
            AstNode *shape = receiver->type_instance;
            AstNode *index = shape && shape->kind == AST_ARRAY_TYPE ? shape->as.type_form.index : NULL;
            AstNode *upper = index && index->kind == AST_RANGE ? index->as.range.upper : NULL;
            if (upper && upper->symbol && upper->symbol->standard == STANDARD_STRING_LENGTH)
                return upper;
        }
        if ((receiver->kind == AST_NAME || receiver->kind == AST_SELECT) && receiver->symbol &&
            receiver->symbol->standard == STANDARD_STRING) {
            if (application) *application = receiver;
            return NULL;
        }
        receiver = next_type(receiver);
        if (++steps % 2 == 0) slow = next_type(slow);
        if (receiver && receiver == slow) return NULL;
    }
    return NULL;
}

bool semantic_check_string_argument(Diagnostics *diagnostics, AstNode *actual,
                                     ConstantValue value)
{
    if (value.kind == CONSTANT_UNKNOWN) return true;
    if (value.kind == CONSTANT_ERROR) return false;
    if (value.kind != CONSTANT_INTEGER)
        diagnostic_emit_report(diagnostics, DIAGNOSTIC_ERROR, actual->span,
                        value.kind == CONSTANT_REAL ? REPORT_NONE : REPORT_ARRAY_TYPES,
                        "String length must have type Integer");
    else if (value.negative || value.magnitude > INT64_MAX)
        diagnostic_emit(diagnostics, DIAGNOSTIC_ERROR, actual->span,
                        "String length must be in the range 0..9223372036854775807");
    else return true;
    return false;
}

static bool generic_scope(const Scope *scope)
{
    for (; scope; scope = scope->parent)
        if (scope->kind == SCOPE_PROTOTYPE && scope->owner &&
            scope->owner->kind == AST_TYPE_DECL && scope->owner->as.declaration.parameters)
            return true;
    return false;
}

/* A value's type is a transparent component, not a fresh nominal type. */
Symbol *semantic_value_type(SemanticContext *context, AstNode *selection, AstNode *shape)
{
    ExpressionType value = shape ? (ExpressionType){0} :
        semantic_expression_type(context, selection->as.select.base);
    const char *primitive = value.kind == TYPE_INTEGER ? "Integer" : value.kind == TYPE_BOOLEAN ? "Boolean" :
        value.kind == TYPE_CHAR ? "Char" : value.kind == TYPE_STORAGE_UNIT ? "StorageUnit" : NULL;
    if (!shape && !primitive) return NULL;
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = selection->scope;
    if (!shape) {
        shape = name_node(context, primitive, selection->span);
        if (shape) shape->symbol = (Symbol *)scope_find_local(context->predefined, primitive, strlen(primitive));
        if (!shape) { context->current = outer; return NULL; }
    }
    Symbol *result = component(context, "@ItsType", shape, true);
    if (result) scope->owner = result->declaration;
    context->current = outer;
    return result;
}

Symbol *semantic_array_index(SemanticContext *context, AstNode *selection, AstNode *shape)
{
    if (shape->kind != AST_ARRAY_TYPE) return NULL;
    Symbol *string = (Symbol *)scope_find_local(context->predefined, "String", 6);
    bool is_string = string && shape == string->definition->as.declaration.type;
    if (is_string) {
        bool literal;
        AstNode *application;
        if (!semantic_string_length(selection->as.select.base, &literal, &application)) {
            if (application && application->kind != AST_APPLY)
                diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, application->span, REPORT_ARRAY_TYPES,
                                "String prototype requires one length argument");
            return semantic_project_array_index(context, selection);
        }
    } else if (generic_scope(shape->scope)) return semantic_project_array_index(context, selection);
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = context->predefined;
    AstNode *index = shape->as.type_form.index;
    Symbol *result = NULL;
    if (is_string) {
        AstNode *lower = node(context, AST_LITERAL, selection->span);
        AstNode *upper = name_node(context, "length", selection->span);
        AstNode *range = node(context, AST_RANGE, selection->span);
        if (!lower || !upper || !range) goto done;
        lower->as.literal.kind = TOKEN_NUMBER;
        lower->as.literal.length = 1;
        lower->as.literal.text = malloc(2);
        if (!lower->as.literal.text) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, selection->span,
                            "out of memory while deriving an array index type");
            goto done;
        }
        memcpy(lower->as.literal.text, "1", 2);
        char *field = upper->as.text.data;
        upper->kind = AST_SELECT;
        memset(&upper->as, 0, sizeof(upper->as));
        upper->as.select.base = selection->as.select.base;
        upper->as.select.field = field;
        upper->as.select.length = 6;
        upper->as.select.field_span = selection->as.select.field_span;
        upper->symbol = semantic_string_member(context, shape, "length");
        range->as.range.lower = lower;
        range->as.range.upper = upper;
        index = range;
    }
    result = component(context, "@IndexType", index, true);
    if (result) scope->owner = result->declaration;
done:
    context->current = outer;
    return result;
}

Symbol *semantic_scalar_member(SemanticContext *context, AstNode *shape, const char *name)
{
    if (strcmp(name, "first") && strcmp(name, "last")) return NULL;
    if ((shape->kind != AST_RANGE && shape->kind != AST_ENUMERATION) || generic_scope(shape->scope))
        return NULL;
    if (!shape->component_scope) {
        Scope *outer = context->current;
        Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, shape->span);
        if (!scope) return NULL;
        scope->parent = context->predefined;
        scope->owner = shape;
        AstNode *first, *last;
        if (shape->kind == AST_RANGE) {
            first = shape->as.range.lower;
            last = shape->as.range.upper;
        } else {
            first = last = shape->as.enumeration.values;
            while (last && last->next) last = last->next;
        }
        bool ok = first && last && component(context, "first", first, false) &&
            component(context, "last", last, false);
        context->current = outer;
        if (!ok) return NULL;
        shape->component_scope = scope;
    }
    return (Symbol *)scope_find_local(shape->component_scope, name, strlen(name));
}

AstNode *semantic_literal_string_type(SemanticContext *context, AstNode *literal)
{
    if (literal->type_instance) return literal->type_instance;
    ConstantValue value = constant_evaluate(literal, &context->diagnostics);
    if (value.kind != CONSTANT_STRING) return NULL;
    AstNode *array = node(context, AST_ARRAY_TYPE, literal->span);
    AstNode *range = node(context, AST_RANGE, literal->span);
    AstNode *lower = node(context, AST_LITERAL, literal->span);
    AstNode *upper = node(context, AST_LITERAL, literal->span);
    AstNode *element = name_node(context, "Char", literal->span);
    if (!array || !range || !lower || !upper || !element) return NULL;
    lower->as.literal.kind = upper->as.literal.kind = TOKEN_NUMBER;
    lower->constant = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = 1};
    upper->constant = (ConstantValue){.kind = CONSTANT_INTEGER, .magnitude = value.magnitude};
    lower->constant_state = upper->constant_state = 2;
    lower->constant_class = upper->constant_class = CONSTANT_CLASS_MANIFEST;
    lower->constant_class_state = upper->constant_class_state = 2;
    lower->expression_type = upper->expression_type = (ExpressionType){.kind = TYPE_INTEGER};
    lower->expression_type_state = upper->expression_type_state = 2;
    element->symbol = (Symbol *)scope_find_local(context->predefined, "Char", 4);
    element->expression_type = (ExpressionType){.kind = TYPE_CHAR, .denotes_type = true};
    element->expression_type_state = 2;
    range->as.range.lower = lower;
    range->as.range.upper = upper;
    array->flags = AST_FLAG_PACKED;
    array->as.type_form.index = range;
    array->as.type_form.element = element;
    literal->type_instance = array;
    return array;
}

static Symbol *type_measure(SemanticContext *context, const char *name, SourceSpan span)
{
    AstNode *decl = node(context, AST_CONST_DECL, span);
    AstNode *integer = name_node(context, "Integer", span);
    if (!decl || !integer) return NULL;
    integer->symbol = (Symbol *)scope_find_local(context->predefined, "Integer", 7);
    decl->as.declaration.type = integer;
    return define(context, name, SYMBOL_CONSTANT,
        !strcmp(name, "size") ? STANDARD_TYPE_SIZE : STANDARD_TYPE_ALIGNMENT, decl);
}

Symbol *semantic_storage_address(SemanticContext *context, AstNode *selection)
{
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = context->predefined;
    AstNode *decl = node(context, AST_CONST_DECL, selection->as.select.field_span);
    AstNode *type = name_node(context, "AddressType", selection->span);
    Symbol *result = NULL;
    if (decl && type) {
        type->symbol = (Symbol *)scope_find_local(context->predefined, "AddressType", 11);
        decl->as.declaration.type = type;
        result = define(context, "address", SYMBOL_CONSTANT, STANDARD_STORAGE_ADDRESS, decl);
        scope->owner = decl;
    }
    context->current = outer;
    return result;
}

Symbol *semantic_type_measure(SemanticContext *context, AstNode *selection)
{
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = context->predefined;
    Symbol *result = type_measure(context, selection->as.select.field, selection->span);
    if (result) scope->owner = result->declaration;
    context->current = outer;
    return result;
}

Symbol *semantic_module_measure(SemanticContext *context, Scope *scope,
                                const char *name, SourceSpan span)
{
    if (!scope || scope->kind != SCOPE_MODULE ||
        (strcmp(name, "size") && strcmp(name, "alignment"))) return NULL;
    Symbol *result = (Symbol *)scope_find_local(scope, name, strlen(name));
    if (result) return result;
    Scope *outer = context->current;
    context->current = scope;
    result = type_measure(context, name, span);
    if (result) {
        result->standard_receiver = scope->owner;
        result->declaration->flags &= ~AST_FLAG_PERVASIVE;
    }
    context->current = outer;
    return result;
}


/* ObjectType exposes just the holes of the declared prototype. Known inputs
 * are immutable metadata of the collection, not recipes to evaluate again. */
static AstNode *collection_object_prototype(SemanticContext *context, AstNode *selection,
    AstNode *source, AstNode *declaration)
{
    if (source->kind != AST_APPLY || !source->as.apply.callee->symbol) return source;
    Symbol *prototype = source->as.apply.callee->symbol;
    AstNode *parameters = prototype->declaration->as.declaration.parameters;
    if (!parameters) return source;
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_PROTOTYPE, selection->span);
    if (!scope) return NULL;
    scope->parent = selection->scope;
    scope->owner = declaration;
    AstNode *body = node(context, AST_APPLY, selection->span);
    AstNode *formals = node(context, AST_PARAMETERS, selection->span);
    if (!body || !formals) { context->current = outer; return NULL; }
    body->as.apply.callee = source->as.apply.callee;
    AstNode **tail = &body->as.apply.arguments, **formal_tail = &formals->as.list.items;
    AstNode *actual = source->as.apply.arguments;
    for (AstNode *group = parameters->as.list.items; group && actual; group = group->next)
        for (AstNode *formal = group->as.declaration.names; formal && actual; formal = formal->next, actual = actual->next) {
            AstNode *value = name_node(context, formal->as.text.data, actual->span);
            bool unknown = actual->kind == AST_ACTUAL && !strcmp(actual->as.text.data, "unknown");
            AstNode *argument = node(context, unknown ? AST_PARAMETER : AST_CONST_DECL, actual->span);
            if (!value || !argument) { context->current = outer; return NULL; }
            argument->as.declaration.type = group->as.declaration.type;
            argument->as.declaration.names = name_node(context, formal->as.text.data, actual->span);
            Token token = {.kind = TOKEN_IDENTIFIER, .text = formal->as.text.data,
                .length = formal->as.text.length, .span = actual->span};
            Symbol *symbol = semantic_declare(context, &token, unknown ? SYMBOL_PARAMETER : SYMBOL_CONSTANT);
            if (!symbol || !argument->as.declaration.names) { context->current = outer; return NULL; }
            symbol->declaration = symbol->definition = argument;
            symbol->type_formal = formal->symbol;
            argument->as.declaration.names->symbol = symbol;
            value->symbol = symbol;
            if (unknown) {
                *formal_tail = argument; formal_tail = &argument->next;
            } else if (constant_classify(actual, &context->diagnostics) == CONSTANT_CLASS_MANIFEST &&
                semantic_expression_type(context, actual).kind != TYPE_ARRAY &&
                semantic_expression_type(context, actual).kind != TYPE_RECORD)
                argument->as.declaration.value = actual;
            else {
                symbol->standard = STANDARD_COLLECTION_INPUT;
                value->standard_argument = selection->as.select.base;
            }
            *tail = value; tail = &value->next;
        }
    declaration->as.declaration.parameters = formals->as.list.items ? formals : NULL;
    context->current = outer;
    return body;
}

Symbol *semantic_collection_member(SemanticContext *context, AstNode *selection, AstNode *shape)
{
    const char *name = selection->as.select.field;
    bool object = !strcmp(name, "ObjectType"), nil = !strcmp(name, "nil");
    StandardKind standard = nil ? STANDARD_COLLECTION_NIL : !strcmp(name, "Index") ? STANDARD_COLLECTION_INDEX :
        !strcmp(name, "New") ? STANDARD_COLLECTION_NEW : !strcmp(name, "Free") ? STANDARD_COLLECTION_FREE : STANDARD_NONE;
    if (!strcmp(name, "zone")) {
        selection->standard_argument = selection->as.select.base;
        return shape->as.type_form.zone ? shape->as.type_form.zone->symbol :
            (Symbol *)scope_find_local(context->predefined, "systemZone", 10);
    }
    if (!object && standard == STANDARD_NONE) return NULL;
    if (standard == STANDARD_COLLECTION_FREE && (shape->flags & AST_FLAG_COUNTED)) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, selection->as.select.field_span,
            REPORT_POINTER_COLLECTION_TYPES,
            "counted collections do not have a Free operation"); return NULL;
    }
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = context->predefined;
    AstNode *pointer = node(context, AST_POINTER_TYPE, selection->span);
    AstNode *decl = node(context, object ? AST_TYPE_DECL : nil ? AST_CONST_DECL :
        standard == STANDARD_COLLECTION_INDEX ? AST_FUNCTION_DECL : AST_PROCEDURE_DECL, selection->span);
    Symbol *result = NULL;
    if (pointer && decl) {
        pointer->as.type_form.element = selection->as.select.base;
        if (object) decl->as.declaration.type = collection_object_prototype(context, selection, shape->as.type_form.element, decl);
        if (nil) {
            AstNode *value = node(context, AST_LITERAL, selection->span);
            if (value) {
                value->constant = (ConstantValue){.kind = CONSTANT_NIL, .pointer_type = pointer}; value->constant_state = 2;
                value->constant_class = CONSTANT_CLASS_MANIFEST; value->constant_class_state = 2;
                value->expression_type = (ExpressionType){.kind = TYPE_POINTER, .identity = pointer};
                value->expression_type_state = 2;
            }
            decl->as.declaration.type = pointer; decl->as.declaration.value = value;
        }
        if (standard == STANDARD_COLLECTION_INDEX) {
            AstNode *value = node(context, AST_RESULT, selection->span);
            AstNode *integer = name_node(context, "Integer", selection->span);
            if (value && integer) {
                integer->symbol = (Symbol *)scope_find_local(context->predefined, "Integer", 7);
                value->as.declaration.type = integer; decl->as.declaration.result = value;
            }
        }
        result = define(context, name, object ? SYMBOL_TYPE : nil ? SYMBOL_CONSTANT :
            standard == STANDARD_COLLECTION_INDEX ? SYMBOL_FUNCTION : SYMBOL_PROCEDURE, object ? STANDARD_COMPONENT : standard, decl);
        scope->owner = decl;
        selection->standard_argument = selection->as.select.base;
    }
    context->current = outer;
    return result;
}


AstNode *semantic_pointer_collection_projection(SemanticContext *context, ExpressionType type, AstNode *use)
{
    AstNode selection = {0};
    AstNode *collection = semantic_pointer_collection_site(type, use, &selection);
    if (collection != &selection) return collection;
    AstNode *result = node(context, AST_SELECT, use->span);
    if (!result) return NULL;
    result->symbol = selection.symbol;
    result->scope = selection.scope;
    result->binding_restriction = selection.binding_restriction;
    result->as.select = selection.as.select;
    result->as.select.field = malloc(selection.as.select.length + 1);
    if (!result->as.select.field) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, use->span,
            "out of memory while projecting a pointer collection"); return NULL;
    }
    memcpy(result->as.select.field, selection.as.select.field, selection.as.select.length + 1);
    result->as.select.field_span = use->span;
    return result;
}

/* refCount belongs to a dynamic variable, not to the pointer cell. */
Symbol *semantic_collection_ref_count(SemanticContext *context, AstNode *selection)
{
    AstNode *value = semantic_dynamic_variable(context, selection->as.select.base), *collection = NULL;
    if (!value) return NULL;
    if (value->kind == AST_DEREFERENCE)
        collection = semantic_pointer_collection(semantic_expression_type(context, value->as.dereference.operand));
    else if (value->kind == AST_APPLY && semantic_expression_type(context, value->as.apply.callee).kind == TYPE_COLLECTION)
        collection = value->as.apply.callee;
    if (!collection) return NULL;
    AstNode *shape = semantic_component_shape(context, collection);
    if (!shape || shape->kind != AST_COLLECTION_TYPE) return NULL;
    if (!(shape->flags & (AST_FLAG_COUNTED | AST_FLAG_CHECKABLE))) {
        diagnostic_emit_report(&context->diagnostics, DIAGNOSTIC_ERROR, selection->as.select.field_span,
            REPORT_POINTER_COLLECTION_TYPES,
            "refCount requires a counted or checkable collection");
        selection->member_checked = true;
        return NULL;
    }
    Scope *outer = context->current;
    Scope *scope = semantic_push_scope(context, SCOPE_BLOCK, selection->span);
    if (!scope) return NULL;
    scope->parent = context->predefined;
    AstNode *decl = node(context, AST_CONST_DECL, selection->span);
    AstNode *type = name_node(context, "UnsignedInt", selection->span);
    Symbol *result = NULL;
    if (decl && type) {
        type->symbol = (Symbol *)scope_find_local(context->predefined, "UnsignedInt", 11);
        decl->as.declaration.type = type;
        result = define(context, "refCount", SYMBOL_CONSTANT, STANDARD_COLLECTION_REF_COUNT, decl);
        selection->standard_argument = value; scope->owner = decl;
    }
    context->current = outer; return result;
}
