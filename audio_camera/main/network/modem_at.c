/* AT 回包解析。
 * 输入可能包含命令回显、异步注册通知和分段数据。
 * 只读取已结束的行，并按字段类型检查长度、字符和输出空间。 */
#include "modem_at.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *next_line(const char *p, const char **end)
{
    if (!p) return NULL;
    while (*p == '\r' || *p == '\n') ++p;
    if (!*p) return NULL;
    *end = strpbrk(p, "\r\n");
    return *end ? p : NULL;
}

// 区分查询结果和主动通知的字段偏移，保留空字段以正确定位拒绝码。
bool camera_at_registration(const char *reply,int *status,int *cause_type,int *reject_cause)
{
    char value[192];
    if(!status||!cause_type||!reject_cause||!camera_at_field(reply,"+CEREG:",value,sizeof(value)))return false;
    char *fields[12];unsigned count=1;bool quoted=false;
    fields[0]=value;
    for(char *p=value;*p;p++) {
        if(*p=='"')quoted=!quoted;
        else if(*p==','&&!quoted) {
            if(count>=12)return false;
            *p=0;fields[count++]=p+1;
        }
    }
    if(quoted)return false;
    /* Unsolicited reports omit <n>. Their second field is a quoted TAC
       or empty, while query responses have a numeric status there. */
    if (count == 1 || !fields[1][0] || fields[1][0] == '"') {
        if (count == 12) return false;
        memmove(fields+1, fields, count*sizeof(fields[0]));
        fields[0] = "0";
        ++count;
    }
    int numbers[4]={-1,-1,-1,-1};
    unsigned indices[]={0,1,5,6};
    for(unsigned i=0;i<4;i++) {
        if(indices[i]>=count||!fields[indices[i]][0]) {if(i<2)return false;continue;}
        char *end;long n=strtol(fields[indices[i]],&end,10);
        if(end==fields[indices[i]])return false;
        while(*end==' ')end++;
        if(*end||n<0||n>255)return false;
        numbers[i]=(int)n;
    }
    if(numbers[0]>5||numbers[1]>10)return false;
    *status=numbers[1];*cause_type=numbers[2];*reject_cause=numbers[3];return true;
}

camera_at_result_t camera_at_result(const char *reply)
{
    const char *end, *line = reply;
    bool ok = false;
    while ((line = next_line(line, &end))) {
        size_t n = (size_t)(end-line);
        if ((n == 5 && !memcmp(line, "ERROR", 5)) ||
            (n >= 11 && !memcmp(line, "+CME ERROR:", 11)) ||
            (n >= 11 && !memcmp(line, "+CMS ERROR:", 11))) return CAMERA_AT_ERROR;
        if (n == 2 && !memcmp(line, "OK", 2)) ok = true;
        line = end;
    }
    return ok ? CAMERA_AT_OK : CAMERA_AT_PENDING;
}

static bool copy_value(const char *begin, const char *end, char *out, size_t capacity)
{
    while (begin < end && isspace((unsigned char)*begin)) ++begin;
    while (end > begin && isspace((unsigned char)end[-1])) --end;
    if (end-begin >= 2 && *begin == '"' && end[-1] == '"') { ++begin; --end; }
    size_t n = (size_t)(end-begin);
    if (!out || !capacity || !n || n >= capacity) return false;
    memcpy(out, begin, n); out[n] = 0;
    return true;
}

bool camera_at_field(const char *reply, const char *prefix, char *out, size_t capacity)
{
    if (!reply || !prefix) return false;
    const char *end, *line = reply;
    size_t n = strlen(prefix);
    while ((line = next_line(line, &end))) {
        if ((size_t)(end-line) >= n && !memcmp(line, prefix, n))
            return copy_value(line+n, end, out, capacity);
        line = end;
    }
    return false;
}

static bool identifier_valid(const char *value, unsigned minimum, unsigned maximum, bool digits, bool iccid)
{
    size_t n = strlen(value);
    if (n < minimum || n > maximum) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)value[i];
        // 部分物联网卡的 ICCID 含 D 或末尾填充 F，保留原文和前导零。
        // 只有卡号允许十六进制字符，IMEI 和 IMSI 必须全部为十进制数字。
        if (iccid) {
            if (!isxdigit(c)) return false;
        } else if (digits) {
            if (!isdigit(c)) return false;
        } else if (!isalnum(c) && c != '-' && c != '_' && c != '.') return false;
    }
    return true;
}

// 优先读取带前缀的结果，也接受独立一行的标识。忽略命令回显和其他通知。
bool camera_at_identifier(const char *reply, const char *prefix, unsigned minimum,
                          unsigned maximum, bool digits, char *out, size_t capacity)
{
    if (!reply || !out || !capacity) return false;
    bool iccid = prefix && (!strcmp(prefix, "+ICCID:") || !strcmp(prefix, "+CCID:") ||
                            !strcmp(prefix, "+QCCID:"));
    char value[96];
    if (prefix && camera_at_field(reply, prefix, value, sizeof(value)) &&
        identifier_valid(value, minimum, maximum, digits, iccid)) {
        if (strlen(value) >= capacity) return false;
        strcpy(out, value); return true;
    }
    const char *end, *line = reply;
    while ((line = next_line(line, &end))) {
        /* Bare replies are accepted, but never AT echoes, URCs or final OK. */
        if (*line != '+' && strncmp(line, "AT", 2) &&
            !(end-line == 2 && !memcmp(line, "OK", 2)) &&
            !(end-line == 5 && !memcmp(line, "ERROR", 5)) &&
            copy_value(line, end, value, sizeof(value)) &&
            identifier_valid(value, minimum, maximum, digits, iccid)) {
            if (strlen(value) >= capacity) return false;
            strcpy(out, value); return true;
        }
        line = end;
    }
    return false;
}

bool camera_at_model(const char *reply, char *out, size_t capacity)
{
    if (!reply) return false;
    const char *end, *line = reply;
    while ((line = next_line(line, &end))) {
        char value[128];
        if (strncmp(line, "AT", 2) && copy_value(line, end, value, sizeof(value)) &&
            (strstr(value, "ML307") || strstr(value, "780E") ||
             strstr(value, "EC800E") || strstr(value, "EG800"))) {
            const char *begin = value;
            if (!strncmp(begin, "+CGMR:", 6)) {
                begin += 6; while (*begin == ' ' || *begin == '"') ++begin;
            }
            size_t n = strlen(begin);
            if (n && begin[n-1] == '"') --n;
            if (!n || n >= capacity) return false;
            memcpy(out, begin, n); out[n] = 0; return true;
        }
        line = end;
    }
    return false;
}

// 将模组响应归类为就绪、缺卡、锁定或未知，供上层决定是否继续等待。
camera_sim_state_t camera_at_sim_state(const char *reply)
{
    char value[64];
    if (camera_at_field(reply, "+CPIN:", value, sizeof(value))) {
        if (!strcmp(value, "READY")) return CAMERA_SIM_READY;
        if (strstr(value, "PUK")) return CAMERA_SIM_PUK;
        if (strstr(value, "PIN")) return CAMERA_SIM_PIN;
        if (strstr(value, "NOT INSERTED")) return CAMERA_SIM_MISSING;
    }
    if (camera_at_field(reply, "+CME ERROR:", value, sizeof(value))) {
        if (!strcmp(value, "10") || strstr(value, "not inserted")) return CAMERA_SIM_MISSING;
        if (!strcmp(value, "11") || strstr(value, "SIM PIN")) return CAMERA_SIM_PIN;
        if (!strcmp(value, "12") || strstr(value, "SIM PUK")) return CAMERA_SIM_PUK;
    }
    return CAMERA_SIM_WAIT;
}

bool camera_at_signal(const char *reply, int *rssi)
{
    char value[64], trailing;
    int signal, ber;
    if (!rssi || !camera_at_field(reply, "+CSQ:", value, sizeof(value)) ||
        sscanf(value, " %d , %d %c", &signal, &ber, &trailing) != 2 ||
        (signal != 99 && (signal < 0 || signal > 31)) || ber < 0 || (ber > 7 && ber != 99)) return false;
    *rssi = signal; return true;
}
