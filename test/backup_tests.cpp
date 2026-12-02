// Encrypted backup: round trip, wrong password, tampering, and interoperability with Python.
// Needs mbedtls on the PC:  sudo apt install libmbedtls-dev   then   make -C test backup
#include "../src/backup_crypto.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
static int checks = 0, failed = 0;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(int argc, char **argv) {
    const char *json = "{\"app\":\"esp32-wifi-repeater\",\"v\":1,\"devices\":[{\"mac\":\"aa:bb:cc:dd:ee:ff\",\"name\":\"Mom\\u0027s phone\"}]}";
    uint8_t plan[300]; for (int i = 0; i < 300; i++) plan[i] = (uint8_t)(i * 13);
    uint8_t packed[2000];
    size_t pn = bc_pack(packed, sizeof(packed), json, strlen(json), plan, sizeof(plan));
    CHECK(pn == 12 + strlen(json) + 300);
    const char *j2; size_t jl; const uint8_t *p2; size_t pl;
    CHECK(bc_unpack(packed, pn, j2, jl, p2, pl) && jl == strlen(json) && pl == 300 && memcmp(p2, plan, 300) == 0 && memcmp(j2, json, jl) == 0);
    CHECK(!bc_unpack(packed, pn - 1, j2, jl, p2, pl));
    packed[5] ^= 0x40;  CHECK(!bc_unpack(packed, pn, j2, jl, p2, pl));  packed[5] ^= 0x40;

    size_t tl = 0;
    char *text = bak_seal("correct horse", packed, pn, 2000, tl);          // few rounds: this is a unit test
    CHECK(text && tl == strlen(text));
    size_t n = 0; int err = -1;
    uint8_t *back = bak_open("correct horse", text, tl, n, err);
    CHECK(back && err == BAK_OK && n == pn && memcmp(back, packed, pn) == 0);
    free(back);

    back = bak_open("correct horsf", text, tl, n, err);                      // wrong password
    CHECK(!back && err == BAK_ERR_AUTH);
    back = bak_open("short", text, tl, n, err);                              // too short to even try
    CHECK(!back);
    char *bad = strdup(text);
    bad[tl / 2] = bad[tl / 2] == 'A' ? 'B' : 'A';                            // one changed character in the ciphertext
    back = bak_open("correct horse", bad, tl, n, err);
    CHECK(!back && (err == BAK_ERR_AUTH || err == BAK_ERR_FORMAT));
    free(bad);
    const char *junk = "not a backup at all, just some text that is long enough to be checked...........";
    back = bak_open("correct horse", junk, strlen(junk), n, err);
    CHECK(!back && err == BAK_ERR_FORMAT);
    CHECK(!bak_seal("short", packed, pn, 2000, tl));

    char *t2 = bak_seal("correct horse", packed, pn, 2000, tl);              // fresh salt and iv every time
    CHECK(t2 && strcmp(t2, text) != 0);
    free(t2);

    if (argc > 1) {                                                          // write a real-strength file for the Python check
        size_t l2 = 0;
        char *real = bak_seal("correct horse", packed, pn, BAK_ITERATIONS, l2);
        FILE *f = fopen(argv[1], "wb"); if (f) { fwrite(real, 1, l2, f); fclose(f); }
        free(real);
    }
    free(text);
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
