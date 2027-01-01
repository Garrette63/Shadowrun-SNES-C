#ifndef SNESRECOMP_SHA256_H
#define SNESRECOMP_SHA256_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SrSha256 {
    uint32_t state[8];
    uint64_t total_len;
    unsigned char buffer[64];
    size_t buffer_len;
} SrSha256;

void sr_sha256_init(SrSha256 *ctx);
void sr_sha256_update(SrSha256 *ctx, const void *data, size_t len);
void sr_sha256_final(SrSha256 *ctx, unsigned char out[32]);

/* Hash a file and write the lowercase 64-character hex digest to out_hex
 * (which must have room for at least 65 bytes). */
bool sr_sha256_file(const char *path, char out_hex[65]);

#endif
