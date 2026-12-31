#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <input.h> <output.h>\n", argv[0]);
        return 2;
    }
    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 1; }
    FILE *out = fopen(argv[2], "wb");
    if (!out) { perror(argv[2]); fclose(in); return 1; }

    fputs("/* Auto-generated from runtime/sw_rt.h at build time. */\n", out);
    fputs("#ifndef SHAAWI_SW_RT_EMBEDDED_H\n#define SHAAWI_SW_RT_EMBEDDED_H\n#include <stddef.h>\n", out);
    fputs("static const unsigned char SW_RT_BYTES[] = {\n", out);

    unsigned char buf[16];
    size_t n, total = 0;
    while ((n = fread(buf, 1u, sizeof(buf), in)) > 0u) {
        fputs("    ", out);
        for (size_t i = 0; i < n; i++) {
            fprintf(out, "%u,", (unsigned)buf[i]);
            total++;
        }
        fputc('\n', out);
    }
    if (total == 0u) fputs("    0\n", out);
    fprintf(out, "};\nstatic const size_t SW_RT_LEN = %zuu;\n#endif\n", total);

    int err = ferror(in) || ferror(out);
    fclose(in);
    if (fclose(out) != 0 || err) {
        fprintf(stderr, "embed_rt: I/O error\n");
        return 1;
    }
    return 0;
}
