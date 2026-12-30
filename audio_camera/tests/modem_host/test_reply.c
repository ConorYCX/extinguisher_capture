// Exercise the firmware envelope parser with the Windows system HMAC implementation.
#include <windows.h>
#include <bcrypt.h>
#include <assert.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#pragma comment(lib,"bcrypt.lib")
#define TEST_REPLY_AUTH 1
static bool reply_mac(const char *key, const char *prefix, const char *payload, size_t size, unsigned char out[32])
{
    BCRYPT_ALG_HANDLE alg;
    unsigned char msg[512];
    if (strlen(prefix)+size>sizeof(msg)) return false;
    memcpy(msg,prefix,strlen(prefix));
    memcpy(msg+strlen(prefix),payload,size);
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,BCRYPT_ALG_HANDLE_HMAC_FLAG)) return false;
    NTSTATUS result=BCryptHash(alg,(PUCHAR)key,(ULONG)strlen(key),msg,(ULONG)(strlen(prefix)+size),out,32);
    BCryptCloseAlgorithmProvider(alg,0);
    return result==0;
}
#include "reply_auth.h"
int main(void)
{
    const char *key="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", *nonce="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    camera_upload_response_t r={.data="{\"mac\":\"ef67a6efaf134e0c547bc62a862e1142cba1129169a870772a34b0725ede573a\",\"payload\":{\"code\":\"OK\"}}"};
    r.length=strlen(r.data);
    assert(!verify_reply(&r,key,nonce,409,true));
    assert(!verify_reply(&r,key,nonce,200,false));
    assert(!verify_reply(&r,key,"other",200,true));
    r.data[8]^=1;
    assert(!verify_reply(&r,key,nonce,200,true));
    r.data[8]^=1;
    assert(verify_reply(&r,key,nonce,200,true));
    assert(!strcmp(r.data,"{\"code\":\"OK\"}") && r.length==strlen(r.data));
    assert(!verify_reply(&r,key,nonce,200,true));
    puts("REPLY_AUTH_PASS");
    return 0;
}
