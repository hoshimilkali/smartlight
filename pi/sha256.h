// sha256.h - SHA-256 (FIPS 180-4)。差分のファイルの元と新しい像を確かめるため (2026/12/29)
#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

void sha256(const uint8_t *data, size_t len, uint8_t out[32]);

#endif
