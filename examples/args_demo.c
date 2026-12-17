// An ordinary C program, nothing Pico-specific: picovm_program() in
// CMakeLists.txt sets up the SD card and virtual memory and passes the
// command line. It prints its arguments, shows the file the previous run
// left (written without fclose: exit flushes it), allocates more memory
// than the chip has, and exits with a status.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long checksum(const unsigned char *p, size_t n) {
    unsigned long h = 5381;
    for (size_t i = 0; i < n; i++)
        h = h * 33 + p[i];
    return h;
}

int main(int argc, char **argv) {
    printf("argc = %d\n", argc);
    for (int i = 0; i < argc; i++)
        printf("argv[%d] = [%s]\n", i, argv[i]);
    if (argc < 3) {
        fprintf(stderr, "usage: %s <kilobytes> <file> [words...]\n", argv[0]);
        return 2;
    }

    const char *path = argv[2];
    FILE *prev = fopen(path, "r");
    if (prev) {
        char line[128];
        printf("%s from the previous run:\n", path);
        while (fgets(line, sizeof line, prev))
            printf("  %s", line);
        fclose(prev);
    } else {
        printf("%s doesn't exist yet (first run)\n", path);
    }

    size_t n = (size_t)atol(argv[1]) * 1024;
    unsigned char *buf = malloc(n);
    if (!buf) {
        perror("malloc");
        return 1;
    }
    for (size_t i = 0; i < n; i++)
        buf[i] = (unsigned char)(i * 7 + i / 4096);
    unsigned long sum = checksum(buf, n);
    printf("malloc(%zu) at %p, checksum %lu\n", n, (void *)buf, sum);

    FILE *out = fopen(path, "w");
    if (!out) {
        perror(path);
        return 1;
    }
    fprintf(out, "%zu bytes, checksum %lu\n", n, sum);
    fprintf(out, "args:");
    for (int i = 3; i < argc; i++)
        fprintf(out, " [%s]", argv[i]);
    fprintf(out, "\n");
    // no fclose: exit() must flush it
    free(buf);
    exit(3);
}
