/* PC build tool: links rp_regs.h + sofia-script/2-c to emit hostlist.txt and print host_api_hash.
   Usage: hostlist_gen [output_hostlist_path] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RP_REGS_STUBS 1
#include "rp_regs.h"
#include "rp_host.h"
#include "rp_crc.h"

typedef struct Buf {
    char *p;
    size_t len, cap;
} Buf;

static void write_cb(void *ud, const char *s, size_t n) {
    Buf *b = (Buf *)ud;
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 1024;
        while (ncap < b->len + n + 1)
            ncap *= 2;
        b->p = (char *)realloc(b->p, ncap);
        b->cap = ncap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

int main(int argc, char **argv) {
    sf_State *S = sf_newstate(NULL, NULL);
    Buf b = {NULL, 0, 0};
    uint32_t hash;
    size_t hlen;

    if (S == NULL) {
        fprintf(stderr, "hostlist_gen: sf_newstate failed\n");
        return 1;
    }
    if (chaino_register_tables(S, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0) != SF_OK) {
        fprintf(stderr, "hostlist_gen: registration failed\n");
        sf_close(S);
        return 1;
    }
    if (sf_hostlist(S, write_cb, &b) != SF_OK) {
        fprintf(stderr, "hostlist_gen: sf_hostlist failed\n");
        sf_close(S);
        return 1;
    }
    sf_close(S);

    hlen = b.len;
    if (hlen >= RP_HOSTLIST_CAP) {
        fprintf(stderr, "hostlist_gen: hostlist size (%u) exceeds RP_HOSTLIST_CAP (%u)!\n",
                (unsigned)hlen, (unsigned)RP_HOSTLIST_CAP);
        free(b.p);
        return 1;
    }
    if (hlen > 0 && b.p[hlen - 1] == '\n')
        hlen--;
    hash = hlen ? rp_crc32(b.p, hlen) : 0u;

    if (argc >= 2) {
        FILE *f = fopen(argv[1], "wb");
        if (f == NULL) {
            fprintf(stderr, "hostlist_gen: cannot write %s\n", argv[1]);
            free(b.p);
            return 1;
        }
        fwrite(b.p, 1, b.len, f);
        fclose(f);
        printf("wrote %s (%u bytes), host_api_hash=0x%08X\n", argv[1], (unsigned)b.len, (unsigned)hash);
    } else {
        fwrite(b.p, 1, b.len, stdout);
        fprintf(stderr, "host_api_hash=0x%08X\n", (unsigned)hash);
    }
    free(b.p);
    return 0;
}
