#include "semantic.h"
#include "ast_nodes.h"
#include <stdlib.h>
#include <string.h>

static const FileDataOperation data_operations[] = {
    {STANDARD_FILE_READ, "Read", 2, 3},
    {STANDARD_FILE_WRITE, "Write", 2, 2},
    {STANDARD_FILE_READ_LN, "ReadLn", 1, 1},
    {STANDARD_FILE_WRITE_LN, "WriteLn", 1, 1},
    {STANDARD_FILE_READ_LINE, "ReadLine", 3, 7},
    {STANDARD_FILE_WRITE_FIELD, "WriteField", 3, 4},
    {STANDARD_FILE_WRITE_TEXT, "WriteText", 3, 4},
    {STANDARD_FILE_READ_BYTES, "ReadBytes", 4, 13},
    {STANDARD_FILE_WRITE_BYTES, "WriteBytes", 3, 4},
    {STANDARD_FILE_READ_BYTE, "ReadByte", 2, 3},
    {STANDARD_FILE_WRITE_BYTE, "WriteByte", 2, 2}
};

const FileDataOperation *semantic_file_data_operation(StandardKind kind)
{
    if (kind == STANDARD_IO_READ_LINE) kind = STANDARD_FILE_READ_LINE;
    if (kind == STANDARD_IO_WRITE_FIELD) kind = STANDARD_FILE_WRITE_FIELD;
    if (kind == STANDARD_IO_WRITE_TEXT) kind = STANDARD_FILE_WRITE_TEXT;
    return kind >= STANDARD_FILE_READ && kind <= STANDARD_FILE_WRITE_BYTE ?
        &data_operations[kind - STANDARD_FILE_READ] : NULL;
}

/* File types use ordinary declarations, scopes, exports and final actions. */
bool semantic_define_file_types(SemanticContext *context)
{
    static const char source[] =
        "type IOStatusCore = record var kind: 0 .. 9 var hostError: SignedInt end IOStatusCore "
        "type IOTextCore = module exports (OpenRead, OpenWrite, OpenAppend, Close, Flush, IsOpen, Eof, Eoln, Read, Write, ReadLn, WriteLn, ReadLine, WriteField, WriteText) "
        "var streamState: UnsignedInt := 0 "
        "procedure OpenRead(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenRead "
        "procedure OpenWrite(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenWrite "
        "procedure OpenAppend(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenAppend "
        "procedure Close(var status: IOStatusCore) = imports (var streamState) begin end Close "
        "procedure Flush(var status: IOStatusCore) = imports (var streamState) begin end Flush "
        "procedure IsOpen(var opened: Boolean, var status: IOStatusCore) = imports (streamState) begin end IsOpen "
        "procedure Eof(var ended: Boolean, var status: IOStatusCore) = imports (streamState) begin end Eof "
        "procedure Eoln(var ended: Boolean, var status: IOStatusCore) = imports (streamState) begin end Eoln "
        "procedure Read = imports (var streamState) begin end Read "
        "procedure Write = imports (var streamState) begin end Write "
        "procedure ReadLn = imports (var streamState) begin end ReadLn "
        "procedure WriteLn = imports (var streamState) begin end WriteLn "
        "procedure ReadLine = imports (var streamState) begin end ReadLine "
        "procedure WriteField = imports (var streamState) begin end WriteField "
        "procedure WriteText = imports (var streamState) begin end WriteText "
        "finally imports (var streamState) begin end finish end IOTextCore "
        "type IOBinaryCore = module exports (OpenRead, OpenWrite, OpenAppend, Close, Flush, IsOpen, Eof, Read, Write, ReadByte, WriteByte, ReadBytes, WriteBytes) "
        "var streamState: UnsignedInt := 0 "
        "procedure OpenRead(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenRead "
        "procedure OpenWrite(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenWrite "
        "procedure OpenAppend(name: String(parameter), var status: IOStatusCore) = imports (var streamState) begin end OpenAppend "
        "procedure Close(var status: IOStatusCore) = imports (var streamState) begin end Close "
        "procedure Flush(var status: IOStatusCore) = imports (var streamState) begin end Flush "
        "procedure IsOpen(var opened: Boolean, var status: IOStatusCore) = imports (streamState) begin end IsOpen "
        "procedure Eof(var ended: Boolean, var status: IOStatusCore) = imports (streamState) begin end Eof "
        "procedure Read = imports (var streamState) begin end Read "
        "procedure Write = imports (var streamState) begin end Write "
        "procedure ReadByte = imports (var streamState) begin end ReadByte "
        "procedure WriteByte = imports (var streamState) begin end WriteByte "
        "procedure ReadBytes = imports (var streamState) begin end ReadBytes "
        "procedure WriteBytes = imports (var streamState) begin end WriteBytes "
        "finally imports (var streamState) begin end finish end IOBinaryCore ";
    TokenBuffer tokens;
    if (!lexer_scan("<predefined I/O>", source, sizeof(source) - 1, &tokens, context->diagnostics.stream)) return false;
    AstNode *program = ast_parse_program(&context->ast, &tokens);
    token_buffer_free(&tokens);
    if (!program || !semantic_declare_builtins(context, program)) return false;
    context->builtin_program = program;
    /* References are bound before implementation-only root names are hidden. */
    AstNodes pending = {0};
    bool ok = ast_nodes_push(&pending, program);
    while (ok && pending.count) {
        AstNode *n = pending.items[--pending.count];
        if (n->kind == AST_NAME && !n->symbol)
            n->symbol = (Symbol *)scope_find_enclosing(n->scope, n->as.text.data, n->as.text.length);
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(n, children);
        ok = ast_nodes_push(&pending, n->next);
        for (size_t i = 0; ok && i < count; i++)
            ok = ast_nodes_push(&pending, children[i]);
    }
    ast_nodes_dispose(&pending);
    if (!ok) {
        diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, program->span,
            "out of memory while defining file types");
        return false;
    }
    static const char *const names[] = {"IO.Status", "IO.TextFile", "IO.BinaryFile"};
    static const StandardKind kinds[] = {STANDARD_IO_STATUS_TYPE, STANDARD_TEXT_FILE_TYPE, STANDARD_BINARY_FILE_TYPE};
    size_t index = 0;
    for (AstNode *decl = program->as.program.declarations; decl; decl = decl->next, index++) {
        Symbol *symbol = decl->symbol;
        size_t length = strlen(names[index]);
        char *name = malloc(length + 1);
        if (!name) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, decl->span,
                "out of memory while defining file types");
            return false;
        }
        memcpy(name, names[index], length + 1);
        free(symbol->name);
        symbol->name = name;
        symbol->length = length; symbol->standard = kinds[index];
        if (index == 0) continue;
        AstNode *type = decl->as.declaration.type;
        type->symbol = symbol;
        for (AstNode *member = type->as.type_form.members; member; member = member->next) {
            if (member->kind != AST_PROCEDURE_DECL) continue;
            const char *name = member->as.declaration.names->as.text.data;
            static const char *const operations[] = {"OpenRead", "OpenWrite", "OpenAppend", "Close", "Flush", "IsOpen", "Eof", "Eoln"};
            for (size_t i = 0; i < sizeof operations / sizeof *operations; i++)
                if (!strcmp(name, operations[i])) member->symbol->standard = STANDARD_FILE_OPEN_READ + i;
            for (size_t i = 0; i < sizeof data_operations / sizeof *data_operations; i++)
                if (!strcmp(name, data_operations[i].name)) member->symbol->standard = data_operations[i].kind;
        }
    }
    return true;
}

bool semantic_static_io_type(AstNode *syntax)
{
    if (!syntax || (syntax->kind != AST_SELECT && syntax->kind != AST_NAME) || !syntax->symbol ||
        syntax->symbol->standard != STANDARD_COMPONENT) return false;
    AstNode *decl = syntax->symbol->declaration;
    AstNode *type = decl && decl->kind == AST_TYPE_DECL ? decl->as.declaration.type : NULL;
    StandardKind kind = type && type->symbol ? type->symbol->standard : STANDARD_NONE;
    return standard_file_type(kind) || kind == STANDARD_IO_STATUS_TYPE;
}

/* Declare ordinary parameters and constants in the public IO namespace. */
bool semantic_define_io_control(SemanticContext *context)
{
    static const char source[] =
        "type IOControlCore = module const Ok := 0 const EndOfFile := 1 const InvalidData := 2 "
        "const RangeError := 3 const NotOpen := 4 const WrongMode := 5 "
        "const AlreadyOpen := 6 const InvalidName := 7 const NoMemory := 8 const HostError := 9 "
        "procedure Flush(var status: Status) = begin end Flush "
        "procedure ReadLine = begin end ReadLine "
        "procedure WriteField = begin end WriteField "
        "procedure WriteText = begin end WriteText end IOControlCore ";
    TokenBuffer tokens;
    if (!lexer_scan("<predefined I/O>", source, sizeof(source) - 1,
        &tokens, context->diagnostics.stream)) return false;
    AstNode *program = ast_parse_program(&context->ast, &tokens);
    token_buffer_free(&tokens);
    if (!program) return false;
    AstNode *members = program->as.program.declarations->as.declaration.type->as.type_form.members;
    if (!semantic_declare_builtins(context, members)) return false;
    for (AstNode *member = members; member; member = member->next)
        if (member->kind == AST_CONST_DECL) member->symbol->standard = STANDARD_COMPONENT;
    AstNode **tail = &context->builtin_program->as.program.declarations;
    while (*tail) tail = &(*tail)->next;
    *tail = members;
    static const char *const names[] = {"Flush", "ReadLine", "WriteField", "WriteText"};
    static const StandardKind kinds[] = {STANDARD_IO_FLUSH, STANDARD_IO_READ_LINE, STANDARD_IO_WRITE_FIELD, STANDARD_IO_WRITE_TEXT};
    Symbol *state = (Symbol *)scope_find_local(context->current, "@streams", 8);
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        Symbol *operation = (Symbol *)scope_find_local(context->current, names[i], strlen(names[i]));
        ScopeImport *effect = calloc(1, sizeof *effect);
        if (!effect) {
            diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, program->span,
                "out of memory while defining standard I/O effects");
            return false;
        }
        operation->standard = kinds[i];
        *effect = (ScopeImport){.symbol = state, .flags = AST_FLAG_VAR, .span = operation->span};
        operation->declaration->scope->imports = effect;
    }
    return true;
}

/* RealMath is an opt-in ordinary module interface with native leaf operations. */
bool semantic_define_real_math(SemanticContext *context)
{
    if (!context->enable_real) return true;
    static const char source[] =
        "type RealMath = module exports (ToReal, ToSigned, ToUnsigned, Abs, Sqrt, Exp, Log, Log10, Sin, Cos, Tan, Asin, Acos, Atan, Atan2, Pow, Hypot, Floor, Ceil, Round, Trunc, IsNaN, IsFinite, IsInfinite, Pi, E, NaN, Infinity) "
        "function ToReal(value: Integer) returns result: Real = begin end ToReal "
        "function ToSigned(value: Real) returns result: SignedInt = begin end ToSigned "
        "function ToUnsigned(value: Real) returns result: UnsignedInt = begin end ToUnsigned "
        "function Abs(value: Real) returns result: Real = begin end Abs "
        "function Sqrt(value: Real) returns result: Real = begin end Sqrt "
        "function Exp(value: Real) returns result: Real = begin end Exp "
        "function Log(value: Real) returns result: Real = begin end Log "
        "function Log10(value: Real) returns result: Real = begin end Log10 "
        "function Sin(value: Real) returns result: Real = begin end Sin "
        "function Cos(value: Real) returns result: Real = begin end Cos "
        "function Tan(value: Real) returns result: Real = begin end Tan "
        "function Asin(value: Real) returns result: Real = begin end Asin "
        "function Acos(value: Real) returns result: Real = begin end Acos "
        "function Atan(value: Real) returns result: Real = begin end Atan "
        "function Atan2(left, right: Real) returns result: Real = begin end Atan2 "
        "function Pow(left, right: Real) returns result: Real = begin end Pow "
        "function Hypot(left, right: Real) returns result: Real = begin end Hypot "
        "function Floor(value: Real) returns result: Real = begin end Floor "
        "function Ceil(value: Real) returns result: Real = begin end Ceil "
        "function Round(value: Real) returns result: Real = begin end Round "
        "function Trunc(value: Real) returns result: Real = begin end Trunc "
        "function IsNaN(value: Real) returns result: Boolean = begin end IsNaN "
        "function IsFinite(value: Real) returns result: Boolean = begin end IsFinite "
        "function IsInfinite(value: Real) returns result: Boolean = begin end IsInfinite "
        "const Pi := 3.1415926535897932384626433832795 "
        "const E := 2.7182818284590452353602874713527 "
        "const NaN := 0.0 const Infinity := 0.0 end RealMath";
    TokenBuffer tokens;
    if (!lexer_scan_options("<predefined RealMath>", source, sizeof source - 1,
        &tokens, context->diagnostics.stream, true)) return false;
    AstNode *program = ast_parse_program(&context->ast, &tokens);
    token_buffer_free(&tokens);
    if (!program || !semantic_declare_builtins(context, program)) return false;
    AstNode *declaration = program->as.program.declarations;
    declaration->symbol->standard = STANDARD_REAL_MATH;
    declaration->flags |= AST_FLAG_PERVASIVE;
    AstNode *module = declaration->as.declaration.type;
    for (AstNode *member = module->as.type_form.members; member; member = member->next) {
        Symbol *symbol = member->symbol;
        if (!symbol) continue;
        symbol->standard = symbol->kind == SYMBOL_FUNCTION ?
            STANDARD_REAL_FUNCTION : STANDARD_REAL_CONSTANT;
        if (!strcmp(symbol->name, "NaN") || !strcmp(symbol->name, "Infinity")) {
            AstNode *literal = member->as.declaration.value;
            const char *text = !strcmp(symbol->name, "NaN") ? "nan" : "inf";
            memcpy(literal->as.literal.text, text, 4);
            literal->as.literal.length = 3;
        }
    }
    AstNodes pending = {0};
    bool ok = ast_nodes_push(&pending, program);
    while (ok && pending.count) {
        AstNode *n = pending.items[--pending.count];
        if (n->kind == AST_NAME && !n->symbol)
            n->symbol = (Symbol *)scope_find_enclosing(n->scope, n->as.text.data, n->as.text.length);
        AstNode *children[AST_MAX_CHILDREN];
        size_t count = ast_children(n, children);
        ok = ast_nodes_push(&pending, n->next);
        for (size_t i = 0; ok && i < count; i++) ok = ast_nodes_push(&pending, children[i]);
    }
    ast_nodes_dispose(&pending);
    if (!ok) diagnostic_emit(&context->diagnostics, DIAGNOSTIC_ERROR, program->span,
        "out of memory while defining RealMath");
    return ok;
}
