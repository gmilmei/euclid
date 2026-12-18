#define _POSIX_C_SOURCE 200809L
#include "driver.h"
#include "cgen.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef EUCLID_RUNTIME_DIR
#define EUCLID_RUNTIME_DIR "src"
#endif

void driver_progress(unsigned verbosity, unsigned level, const char *message)
{
    if (verbosity >= level) fprintf(stderr, "euclidc: %s\n", message);
}

static void print_argument(const char *argument)
{
    fputc('\'', stderr);
    for (; *argument; argument++) {
        if (*argument == '\'') fputs("'\\''", stderr);
        else if (*argument == '\n') fputs("\\n", stderr);
        else if (*argument == '\r') fputs("\\r", stderr);
        else if (*argument == '\t') fputs("\\t", stderr);
        else fputc((unsigned char)*argument, stderr);
    }
    fputc('\'', stderr);
}

static void driver_error(const char *source, const char *message, const char *detail)
{
    fprintf(stderr, "%s:1:1: error: %s: %s\n", source, message, detail);
}

static void driver_path_error(const char *source, const char *message,
                              const char *path, int error)
{
    fprintf(stderr, "%s:1:1: error: %s ", source, message);
    print_argument(path);
    fprintf(stderr, ": %s\n", strerror(error));
}

static char *append(const char *base, const char *suffix)
{
    size_t a = strlen(base), b = strlen(suffix);
    if (a > (size_t)-1 - b - 1) return NULL;
    char *result = malloc(a + b + 1);
    if (result) { memcpy(result, base, a); memcpy(result + a, suffix, b + 1); }
    return result;
}

static char *derived_output(const char *source, bool emit_c)
{
    char *result = append(source, ".out");
    if (!result) return NULL;
    char *base = strrchr(result, '/');
    base = base ? base + 1 : result;
    /* Inspect the source portion only; the extra allocation holds any suffix. */
    result[strlen(source)] = '\0';
    char *dot = strrchr(base, '.');
    if (dot == base) dot = NULL;
    if (dot) *dot = '\0';
    if (emit_c) strcat(result, ".c");
    else if (!dot) strcat(result, ".out");
    return result;
}

static int compile_c(const char *source, const char *c_path, const char *binary, bool optimize,
                     bool enable_real, unsigned verbosity)
{
    const char *compiler = getenv("CC");
    if (!compiler || !*compiler) compiler = "cc";
    const char *arguments[] = {compiler, "-std=c17", optimize ? "-O2" : "-O0",
        "-I", EUCLID_RUNTIME_DIR, c_path, "-o", binary, enable_real ? "-lm" : NULL, NULL};
    driver_progress(verbosity, 1, "Compiling and linking C");
    if (verbosity >= 2) {
        fputs("euclidc: C command:", stderr);
        for (size_t i = 0; arguments[i]; i++) {
            fputc(' ', stderr);
            print_argument(arguments[i]);
        }
        fputc('\n', stderr);
    }
    pid_t child = fork();
    if (child == -1) {
        driver_path_error(source, "cannot start C compiler", compiler, errno);
        return 2;
    }
    if (!child) {
        execvp(compiler, (char *const *)arguments);
        driver_path_error(source, "cannot execute C compiler", compiler, errno);
        _exit(127);
    }
    int status;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited == -1 && errno == EINTR);
    if (waited == -1) {
        driver_path_error(source, "cannot wait for C compiler", compiler, errno);
        return 2;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return 0;
    if (WIFSIGNALED(status))
        fprintf(stderr, "%s:1:1: error: C compiler terminated by signal %d\n",
                source, WTERMSIG(status));
    else fprintf(stderr, "%s:1:1: error: C compiler failed with exit status %d\n",
                 source, WEXITSTATUS(status));
    return 1;
}

int driver_generate(SemanticContext *context, const char *source,
                    const char *output, const char *entry, bool emit_c, bool optimize, bool checks,
                    unsigned verbosity)
{
    int result = 2;
    char *derived = output ? NULL : derived_output(source, emit_c);
    if (!output) output = derived;
    char *base = output ? (*output == '/' ? append(output, "") : append("./", output)) : NULL;
    char *directory = base ? append(base, ".tmp.XXXXXX") : NULL;
    char *c_path = NULL, *binary = NULL;
    bool created = false;
    if (!directory) {
        driver_error(source, "cannot prepare output", "out of memory");
        goto done;
    }
    struct stat input_stat, output_stat;
    if (!strcmp(source, output) || (stat(source, &input_stat) == 0 && stat(output, &output_stat) == 0 &&
        input_stat.st_dev == output_stat.st_dev && input_stat.st_ino == output_stat.st_ino)) {
        driver_error(source, "output would overwrite the source file", output);
        goto done;
    }
    if (!mkdtemp(directory)) {
        driver_path_error(source, "cannot create temporary output directory", directory, errno);
        goto done;
    }
    created = true;
    c_path = append(directory, "/source.c");
    binary = append(directory, "/program");
    if (!c_path || !binary) {
        driver_error(source, "cannot prepare temporary files", "out of memory");
        goto done;
    }
    FILE *c_file = fopen(c_path, "wb");
    if (!c_file) {
        driver_path_error(source, "cannot open temporary C file", c_path, errno);
        goto done;
    }
    driver_progress(verbosity, 1, "Generating C");
    if (verbosity >= 2)
        fprintf(stderr, "euclidc: Entry module: %s; runtime checks: %s; Real: %s\n",
                entry ? entry : "Main", checks ? "enabled" : "disabled",
                context->enable_real ? "enabled" : "disabled");
    bool generated = cgen_program(context, c_file, entry, checks);
    bool closed = fclose(c_file) == 0;
    if (!generated) { result = 1; goto done; }
    if (!closed) {
        driver_path_error(source, "cannot write generated C", c_path, errno);
        goto done;
    }
    if (!emit_c) {
        result = compile_c(source, c_path, binary, optimize, context->enable_real, verbosity);
        if (result) goto done;
    }
    if (rename(emit_c ? c_path : binary, output) != 0) {
        driver_path_error(source, "cannot install output file", output, errno);
        result = 2;
        goto done;
    }
    result = 0;
    if (verbosity >= 2) {
        fputs("euclidc: Output: ", stderr);
        print_argument(output);
        fputc('\n', stderr);
    }
    driver_progress(verbosity, 1, "Compilation completed");
done:
    if (c_path) unlink(c_path);
    if (binary) unlink(binary);
    if (created) rmdir(directory);
    free(c_path); free(binary); free(directory); free(base); free(derived);
    return result;
}
