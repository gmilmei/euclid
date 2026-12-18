#define _POSIX_C_SOURCE 200809L
#include "import_listing.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    const char *source = "type Main = module const seed := 7 const other := 9 type Domain = 0 .. 9 "
        "procedure First = imports (seed) begin end First "
        "procedure Second = imports (other, seed) begin end Second "
        "procedure Read = imports (First); imports (Second); begin end Read "
        "procedure Inspect(value: Domain) = begin assert (Domain.last = 9) end Inspect "
        "type Row(width: Integer) = array 1 .. width of SignedInt "
        "procedure Measure(value: Row(parameter)) = begin end Measure "
        "initially imports (Read) begin Read end start end Main\n";
    char path[] = "/tmp/euclid-listing-source-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return 1;
    FILE *file = fdopen(fd, "w");
    if (!file) { close(fd); unlink(path); return 1; }
    bool ok = fputs(source, file) >= 0;
    ok = fclose(file) == 0 && ok;
    ProgramContext program;
    program_context_init(&program, stderr);
    AstNode *root = ok ? program_load(&program, path) : NULL;
    /* The loaded bytes must stay authoritative, even if the file is gone. */
    unlink(path);
    SemanticContext context = {0};
    ok = root && semantic_init(&context, stderr);
    if (ok) ok = semantic_check_ast(&context, root) && semantic_resolve_names(&context);
    FILE *listing = tmpfile();
    if (ok && listing) ok = import_listing_write(&program, &context, listing);
    else ok = false;
    if (ok) {
        rewind(listing);
        char result[2048];
        size_t length = fread(result, 1, sizeof(result) - 1, listing);
        result[length] = 0;
        ok = !ferror(listing) && strstr(result, "imports (Read) thus (First, Second, other, seed)") &&
            strstr(result, "imports (First) thus (seed)") &&
            strstr(result, "imports (Second) thus (other)") &&
            strstr(result, "imports () thus (Domain)") &&
            strstr(result, "const euc_parameter_1: Integer <- Row.width for value") &&
            strstr(result, "const seed := 7") && !strstr(result, "{ File:");
    }
    if (listing) fclose(listing);
    semantic_destroy(&context);
    program_context_destroy(&program);
    if (!ok) { fputs("FAIL: listing must retain the loaded source\n", stderr); return 1; }
    puts("Retained source listing test passed");
    return 0;
}
