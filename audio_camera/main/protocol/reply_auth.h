#pragma once
#include "upload_response.h"
#include <string.h>
#include <stdio.h>
#include <stdbool.h>

// 只鉴别回包，不加密图像。启用后拒绝缺失或错误的签名。
#ifdef ESP_PLATFORM
#include "esp_system.h"
#include "mbedtls/md.h"
static void reply_nonce(char out[33])
{
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (unsigned i=0; i<sizeof(random); ++i) snprintf(out+2*i, 3, "%02x", random[i]);
}
static bool reply_mac(const char *key, const char *prefix, const char *payload, size_t size, unsigned char out[32])
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool ok = info && !mbedtls_md_setup(&ctx, info, 1) &&
        !mbedtls_md_hmac_starts(&ctx, (const unsigned char *)key, strlen(key)) &&
        !mbedtls_md_hmac_update(&ctx, (const unsigned char *)prefix, strlen(prefix)) &&
        !mbedtls_md_hmac_update(&ctx, (const unsigned char *)payload, size) &&
        !mbedtls_md_hmac_finish(&ctx, out);
    mbedtls_md_free(&ctx);
    return ok;
}
#endif

#if defined(ESP_PLATFORM) || defined(TEST_REPLY_AUTH)
static bool verify_reply(camera_upload_response_t *r, const char *key, const char *nonce, int status, bool image)
{
    const char start[] = "{\"mac\":\"", middle[] = "\",\"payload\":";
    size_t pos = sizeof(start)-1, payload = pos+64+sizeof(middle)-1;
    if (r->overflow || r->length >= sizeof(r->data) || r->length < payload+3 ||
        memcmp(r->data, start, pos) || memcmp(r->data+pos+64, middle, sizeof(middle)-1) ||
        r->data[payload]!='{' || r->data[r->length-1]!='}' || r->data[r->length-2]!='}') return false;
    char prefix[64];
    int n = snprintf(prefix, sizeof(prefix), "%s\n%s\n%d\n", image?"upload":"ack", nonce, status);
    unsigned char digest[32];
    size_t size = r->length-payload-1;
    if (n<0 || (size_t)n>=sizeof(prefix) || !reply_mac(key,prefix,r->data+payload,size,digest)) return false;
    static const char hex[] = "0123456789abcdef";
    volatile unsigned diff = 0;
    for (unsigned i=0;i<sizeof(digest);i++) {
        diff |= r->data[pos+2*i] ^ hex[digest[i]>>4];
        diff |= r->data[pos+2*i+1] ^ hex[digest[i]&15];
    }
    if (diff) return false;
    memmove(r->data,r->data+payload,size);
    r->data[size]=0;
    r->length=size;
    return true;
}
#endif
