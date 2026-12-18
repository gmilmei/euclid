#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (!strcmp(argv[1], "output")) { fputs("ok\n", stdout); return 0; }
    if (!strcmp(argv[1], "error")) { fputs("expected diagnostic\n", stderr); return 1; }
    if (!strcmp(argv[1], "sanitizer")) { fputs("runtime error: probe\n", stderr); return 0; }
    if (!strcmp(argv[1], "signal")) { raise(SIGTERM); return 2; }
    if (!strcmp(argv[1], "timeout")) { sleep(10); return 0; }
    return 2;
}
