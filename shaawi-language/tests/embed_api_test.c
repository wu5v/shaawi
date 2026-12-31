#include "shaawi_embed.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    char out[4096], err[512];
    const char *prog =
        "دالة اجمع أ, ب\n"
        "    ارجع أ + ب\n"
        "نهاية\n"
        "اطبع اجمع(15, 27)\n"
        "اطبع 7 / 2\n"
        "اطبع 7.5 % 2\n";
    int rc = shaawi_eval_memory(prog, 100000, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "embed_api_test failed: %s\n", err);
        return 1;
    }
    const char *expected = "42\n3.5\n1.5\n";
    if (strcmp(out, expected) != 0) {
        fprintf(stderr, "embed_api_test mismatch: got [%s]\n", out);
        return 1;
    }
    /* Verify runtime line map error works in-memory too */
    const char *bad = "ثابت أ = 1\nثابت ب = 0\nاطبع أ / ب\n";
    rc = shaawi_eval_memory(bad, 100000, out, sizeof(out), err, sizeof(err));
    assert(rc != 0);
    assert(strstr(err, "(line 3)") != NULL);
    printf("Embed / WASM API tests passed (2 cases)\n");
    return 0;
}
