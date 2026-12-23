#ifndef _CIPHER_TOKEN_H
#define _CIPHER_TOKEN_H

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>


int onenet_token_password(char *product_id,char *device_name, char *device_key, long long time, char *token,int token_len);

//�Զ���ʱ��תʱ���
unsigned long long my_mktime(const unsigned int year0, const unsigned int mon0,
       const unsigned int day, const unsigned int hour,
       const unsigned int min, const unsigned int sec);

#endif
