#pragma once
#include <stddef.h>
#include <stdint.h>
struct sha256 { uint32_t state[8];uint64_t bytes;unsigned used;unsigned char block[64]; };
void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s,const void *data,size_t size);
void sha256_finish(struct sha256 *s,char hex[65]);
void sha256_hex(const void *data,size_t size,char hex[65]);
