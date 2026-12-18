#define _XOPEN_SOURCE 700
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Cases are data. Commands are argument vectors, never shell commands. */
#define LIMIT (8 * 1024 * 1024)
#define ARGS 64
static char root[4096], compiler[4096], work_root[4096];
static unsigned timeout_seconds = 30;
static bool sanitize;

static void die(const char *message)
{
    fprintf(stderr, "test-runner: %s: %s\n", message, strerror(errno));
    exit(2);
}

static char *join(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *p = malloc(n);
    if (!p) die("allocate path");
    snprintf(p, n, "%s/%s", a, b);
    return p;
}

static char *read_file(const char *path, size_t *length)
{
    FILE *f = fopen(path, "rb");
    if (!f) die(path);
    if (fseek(f, 0, SEEK_END)) die(path);
    long n = ftell(f);
    if (n < 0 || n > LIMIT) { errno = EFBIG; die(path); }
    rewind(f);
    char *s = calloc((size_t)n + 1, 1);
    if (!s) die("allocate input");
    if (fread(s, 1, (size_t)n, f) != (size_t)n || ferror(f)) die(path);
    if (fclose(f)) die(path);
    *length = (size_t)n;
    return s;
}

static void copy_file(const char *from, const char *to)
{
    size_t n;
    char *s = read_file(from, &n);
    FILE *f = fopen(to, "wb");
    if (!f || fwrite(s, 1, n, f) != n || fclose(f)) die(to);
    free(s);
}

static double now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) die("clock");
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int command(char *const argv[], const char *cwd, const char *input,
                   const char *out, const char *err)
{
    fflush(NULL);
    pid_t child = fork();
    if (child < 0) die("fork");
    if (!child) {
        if (setpgid(0, 0) || chdir(cwd)) _exit(126);
        int in = open(input, O_RDONLY);
        int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (in < 0 || o < 0 || e < 0 || dup2(in, 0) < 0 || dup2(o, 1) < 0 || dup2(e, 2) < 0)
            _exit(126);
        close(in); close(o); close(e);
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    /* Both parent and child establish the group, avoiding a timeout race. */
    if (setpgid(child, child) && errno != EACCES && errno != ESRCH) die("setpgid");
    double start = now();
    int status;
    for (;;) {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child) break;
        if (result < 0 && errno != EINTR) die("waitpid");
        if (now() - start >= timeout_seconds) {
            kill(-child, SIGKILL);
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            return 124;
        }
        struct timespec delay = {0, 10000000};
        nanosleep(&delay, NULL);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static bool match(const char *actual, const char *spec, bool diagnostic)
{
    size_t n, m = 0;
    char *value = read_file(actual, &n);
    bool ok = true;
    if (diagnostic && (strstr(value, "AddressSanitizer") || strstr(value, "LeakSanitizer") ||
                       strstr(value, "runtime error:") || strstr(value, "UndefinedBehaviorSanitizer")))
        ok = false;
    if (!strcmp(spec, "-")) ok = ok && n == 0;
    else if (strcmp(spec, "*")) {
        bool contains = spec[0] == '~';
        char *path = join(root, spec + contains);
        char *expected = read_file(path, &m);
        ok = ok && (contains ? strstr(value, expected) != NULL :
                     n == m && !memcmp(value, expected, n));
        free(expected); free(path);
    }
    if (!ok) fprintf(stderr, "  output mismatch: %s (expected %s)\n", actual, spec);
    free(value);
    return ok;
}

static void remove_directory(const char *path)
{
    DIR *d = opendir(path);
    if (!d) die(path);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *child = join(path, e->d_name);
        struct stat st;
        if (lstat(child, &st)) die(child);
        if (S_ISDIR(st.st_mode)) remove_directory(child);
        else if (unlink(child)) die(child);
        free(child);
    }
    if (closedir(d) || rmdir(path)) die(path);
}

static void add_options(char **argv, size_t *n, char *options, const char *directory,
                        char **owned)
{
    if (!strcmp(options, "-")) return;
    char *state;
    for (char *p = strtok_r(options, "|", &state); p; p = strtok_r(NULL, "|", &state)) {
        if (*n >= ARGS - 2) { errno = E2BIG; die("too many arguments"); }
        if (!strncmp(p, "@work@/", 7)) {
            owned[*n] = join(directory, p + 7);
            p = owned[*n];
        }
        argv[(*n)++] = p;
    }
}

/* TSV: tier, group, id, action, source/binary, arguments, status, stdout,
 * stderr, stdin. '-' means empty; '*' ignores output; '~file' matches text.
 * Arguments are separated by '|'. Expected files are relative to root. */
static bool run_case(char **v)
{
    char *directory = join(work_root, "case-XXXXXX");
    if (!mkdtemp(directory)) die("create test directory");
    char *out = join(directory, "stdout"), *err = join(directory, "stderr");
    char *source = join(root, v[4]);
    char *input = !strcmp(v[9], "-") ? strdup("/dev/null") : join(root, v[9]);
    char *program = join(directory, "program"), *local = join(directory, "source \"é.euc");
    char *argv[ARGS] = {0};
    char *owned[ARGS] = {0};
    size_t n = 0;
    bool run = !strcmp(v[3], "run"), reject = !strcmp(v[3], "reject");
    bool direct = !strcmp(v[3], "exec") || !strcmp(v[3], "unit");
    bool ok = true;
    const char *cwd = directory;
    char *unit_cwd = join(root, "tests");
    if (direct) {
        argv[n++] = source;
        cwd = !strcmp(v[3], "unit") ? unit_cwd : root;
    } else {
        copy_file(source, local);
        argv[n++] = compiler;
        if (run || reject) {
            if (reject) argv[n++] = "--emit-c";
            argv[n++] = "-o"; argv[n++] = program;
        }
        argv[n++] = "-I";
        char *slash = strrchr(source, '/');
        *slash = 0;
        argv[n++] = source;
        argv[n++] = local;
    }
    add_options(argv, &n, v[5], directory, owned);
    argv[n] = NULL;
    int status = command(argv, cwd, input, out, err);
    if (run) {
        ok = status == 0 && match(out, "-", false) && match(err, "-", true);
        if (ok) {
            n = 0; argv[n++] = program; argv[n] = NULL;
            status = command(argv, directory, input, out, err);
        }
    }
    int expected = atoi(v[6]);
    if (status != expected) {
        fprintf(stderr, "  status %d, expected %d; diagnostics: %s\n", status, expected, err);
        ok = false;
    }
    ok = match(out, v[7], false) && ok;
    ok = match(err, v[8], true) && ok;
    if (reject && access(program, F_OK) == 0) {
        fprintf(stderr, "  rejected source produced output\n"); ok = false;
    }
    if (ok) remove_directory(directory);
    else fprintf(stderr, "  retained artifacts: %s\n", directory);
    free(directory); free(out); free(err); free(source); free(input);
    free(program); free(local); free(unit_cwd);
    for (size_t i = 0; i < ARGS; i++) free(owned[i]);
    return ok;
}

int main(int argc, char **argv)
{
    const char *tier = "regular", *group = NULL, *manifest = "tests/cases/index.tsv";
    const char *compiler_arg = "build/euclidc";
    bool list = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--list")) list = true;
        else if (!strcmp(argv[i], "--sanitize")) sanitize = true;
        else if ((!strcmp(argv[i], "--tier") || !strcmp(argv[i], "--group") ||
                  !strcmp(argv[i], "--manifest") || !strcmp(argv[i], "--compiler") ||
                  !strcmp(argv[i], "--timeout")) && i + 1 < argc) {
            const char *option = argv[i++];
            if (!strcmp(option, "--tier")) tier = argv[i];
            else if (!strcmp(option, "--group")) group = argv[i];
            else if (!strcmp(option, "--manifest")) manifest = argv[i];
            else if (!strcmp(option, "--compiler")) compiler_arg = argv[i];
            else {
                char *end; unsigned long value = strtoul(argv[i], &end, 10);
                if (*end || !value || value > 3600) { fputs("invalid timeout\n", stderr); return 2; }
                timeout_seconds = (unsigned)value;
            }
        } else { fprintf(stderr, "invalid test-runner argument: %s\n", argv[i]); return 2; }
    }
    if (strcmp(tier, "quick") && strcmp(tier, "regular") && strcmp(tier, "stress")) {
        fputs("tier must be quick, regular or stress\n", stderr); return 2;
    }
    if (!getcwd(root, sizeof(root))) die("working directory");
    if (!list && !realpath(compiler_arg, compiler)) die("compiler");
    if (snprintf(work_root, sizeof(work_root), "%s/build/test-work", root) >= (int)sizeof(work_root)) {
        errno = ENAMETOOLONG; die("working directory");
    }
    if (!list && mkdir(work_root, 0700) && errno != EEXIST) die(work_root);
    FILE *f = fopen(manifest, "r");
    if (!f) die(manifest);
    char *line = NULL;
    size_t cap = 0, count = 0, failures = 0, line_number = 0;
    ssize_t length;
    double start = now();
    while ((length = getline(&line, &cap, f)) >= 0) {
        line_number++;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (length && line[length - 1] == '\n') line[--length] = 0;
        char *v[10], *p = line;
        bool valid = true;
        for (size_t j = 0; j < 10; j++) {
            v[j] = p;
            char *tab = strchr(p, '\t');
            if (!*p || tab == p || (j < 9 && !tab) || (j == 9 && tab)) { valid = false; break; }
            if (tab) { *tab = 0; p = tab + 1; }
        }
        if (!valid || (strcmp(v[0], "quick") && strcmp(v[0], "regular") && strcmp(v[0], "stress")) ||
            (strcmp(v[3], "run") && strcmp(v[3], "reject") && strcmp(v[3], "compiler") &&
             strcmp(v[3], "exec") && strcmp(v[3], "unit")) ||
            (strcmp(v[6], "0") && strcmp(v[6], "1") && strcmp(v[6], "2"))) {
            fprintf(stderr, "%s:%zu: invalid case\n", manifest, line_number); return 2;
        }
        if (strcmp(v[0], tier) && !(strcmp(tier, "regular") == 0 && !strcmp(v[0], "quick"))) continue;
        if (group && strcmp(group, v[1])) continue;
        if (sanitize && (!strcmp(v[3], "exec") || !strcmp(v[3], "unit"))) continue;
        count++;
        if (list) printf("%s\t%s\t%s\n", v[0], v[1], v[2]);
        else if (!run_case(v)) { failures++; fprintf(stderr, "FAIL %s/%s\n", v[1], v[2]); }
    }
    if (ferror(f) || fclose(f)) die(manifest);
    free(line);
    if (!count) { fputs("no matching tests\n", stderr); return 2; }
    if (!list) printf("%zu tests, %zu failures (%.2f seconds)\n", count, failures, now() - start);
    return failures ? 1 : 0;
}
