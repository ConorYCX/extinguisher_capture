/* 模组原生 HTTP 传输。
 * ML307 授时使用连接 0，上传使用连接 1。
 * AT 命令成功只表示受理，建连、数据接收和服务器回执分别判定。 */
#include "modem_http.h"
#include "wake_budget.h"
#include "modem_start.h"
#include "modem_clock.h"
#include "modem_at.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "modem_http";
enum { ML307_OPEN_SECONDS = 15 };
static bool enabled;
static bool quectel;
void camera_modem_native_disable(void) { enabled = false; quectel = false; }
void camera_modem_native_enable(void) { enabled = true; quectel = false; }
void camera_modem_quectel_enable(void) { enabled = true; quectel = true; }
bool camera_modem_is_quectel(void) { return quectel; }
bool camera_modem_native_http(void) { return enabled; }

// 只匹配目标连接的完整异步结果。另一个连接的迟到断开通知不应中断当前请求。
static esp_err_t wait_response(unsigned id, const char *token, bool require_send_ack, bool uploading, char *response, size_t capacity, int timeout_ms)
{
    size_t used = 0;
    response[0] = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms*1000;
    while (esp_timer_get_time() < deadline && used < capacity-1) {
        int64_t left = (deadline-esp_timer_get_time())/1000;
        if (left <= 0) break;
        unsigned wait = left > 20 ? 20 : (unsigned)left;
        int count = uart_read_bytes(UART_NUM_1, response+used, (unsigned)(capacity-1-used), pdMS_TO_TICKS(wait));
        if (count > 0) {
            used += count;
            response[used] = 0;
            // 服务器可在发完图片前拒绝请求。保留已读字节，不再发下个分块。
            char *tail_http = strrchr(response,'\n');
            bool partial_http = tail_http && tail_http[1] && strlen(tail_http+1)<7 &&
                                !strncmp(tail_http+1, "HTTP/1.", strlen(tail_http+1));
            if (uploading && (partial_http || strstr(response, "HTTP/1.")) &&
                (!strcmp(token, ">") || require_send_ack || !strcmp(token, "\r\nSEND OK\r\n")))
                return ESP_ERR_INVALID_STATE;
            char *disconnect = strstr(response, "+MIPURC: \"disconn\"");
            unsigned closed;
            bool disconnected = disconnect && strpbrk(disconnect, "\r\n") &&
                sscanf(disconnect, "+MIPURC: \"disconn\",%u", &closed) == 1 && closed == id;
            if (camera_at_result(response) == CAMERA_AT_ERROR || strstr(response, "SEND FAIL") ||
                (disconnected && !strstr(response, "HTTP/1."))) {
                ESP_LOGW(TAG,"MODEM_RESPONSE_ERROR waiting=%s reply=%.300s",token,response);
                return ESP_FAIL;
            }
            /* Parse only complete open URCs for the requested socket. A late
               time-socket event must not hide a following 1,559 or 1,0. */
            const char *prefix = quectel ? "+QIOPEN:" : "+MIPOPEN:";
            const char *format = quectel ? "+QIOPEN: %u,%u" : "+MIPOPEN: %u,%u";
            unsigned requested, expected;
            if (sscanf(token, format, &requested, &expected) == 2) {
                for (char *p = strstr(response, prefix); p; p = strstr(p+1, prefix)) {
                    if (!strpbrk(p, "\r\n")) break;
                    unsigned socket, code;
                    if (sscanf(p, format, &socket, &code) != 2 || socket != requested) continue;
                    if (code == expected) return ESP_OK;
                    ESP_LOGE(TAG, "TCP open rejected: socket=%u code=%u", socket, code);
                    return ESP_FAIL;
                }
            } else if (strstr(response, token)) {
                char value[80]; unsigned socket, accepted; char tail;
                if (!require_send_ack || (camera_at_field(response, "+MIPSEND:", value, sizeof(value)) &&
                    sscanf(value, " %u , %u %c", &socket, &accepted, &tail) == 2)) return ESP_OK;
            }
        }
    }
    ESP_LOGE(TAG, "Waiting for %s failed: %s", token, response);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t wait_for(unsigned id, const char *token, char *response, size_t capacity, int timeout_ms)
{
    return wait_response(id, token, false, false, response, capacity, timeout_ms);
}

static esp_err_t wait_send_ack(unsigned id, char *response, size_t capacity, int timeout_ms)
{
    return wait_response(id, quectel ? "\r\nSEND OK\r\n" : "\r\nOK\r\n", !quectel, false, response, capacity, timeout_ms);
}

static int remaining_ms(int64_t deadline)
{
    int64_t ms = (deadline-esp_timer_get_time())/1000;
    return ms > 0 ? (int)ms : 0;
}

static const char *socket_close_command(unsigned id)
{
    if (quectel) return "AT+QICLOSE=0\r";
    return id == 1 ? "AT+MIPCLOSE=1\r" : "AT+MIPCLOSE=0\r";
}

// 清理残留数据并等待关闭结果。不存在的连接可能返回错误，不能把它带到下一条命令。
static void close_socket(unsigned id, char *reply, size_t capacity, int64_t deadline)
{
    uart_flush_input(UART_NUM_1);
    const char *close = socket_close_command(id);
    uart_write_bytes(UART_NUM_1, close, strlen(close));
    /* Closing a nonexistent socket can return ERROR. Drain without treating
       that expected result as failure of the following command. */
    size_t used = 0;
    int64_t close_deadline = esp_timer_get_time()+400000;
    if (close_deadline > deadline) close_deadline = deadline;
    reply[0] = 0;
    while (remaining_ms(close_deadline) > 0 && used < capacity-1) {
        int left = remaining_ms(close_deadline);
        int n = uart_read_bytes(UART_NUM_1, reply+used, (unsigned)(capacity-1-used), pdMS_TO_TICKS(left > 20 ? 20 : left));
        if (n > 0) { used += n; reply[used] = 0; }
        if (camera_at_result(reply) != CAMERA_AT_PENDING) break;
    }
}

// 发起连接前清理旧状态，等待模组报告实际连接结果，不能只检查 OK。
static esp_err_t open_socket(const char *host, unsigned id, char *reply, size_t capacity, int64_t deadline)
{
    close_socket(id, reply, capacity, deadline);
    if (!remaining_ms(deadline)) return ESP_ERR_TIMEOUT;
    if (quectel) {
        uart_write_bytes(UART_NUM_1, "AT+QIACT?\r", 10);
        esp_err_t err = wait_for(id, "\r\nOK\r\n", reply, capacity, remaining_ms(deadline));
        if (err != ESP_OK) return err;
        if (!strstr(reply, "+QIACT: 1,1,")) {
            ESP_LOGI(TAG, "Activating EC800E data context 1 using modem APN configuration");
            uart_write_bytes(UART_NUM_1, "AT+QIACT=1\r", 11);
            err = wait_for(id, "\r\nOK\r\n", reply, capacity, remaining_ms(deadline));
            if (err != ESP_OK) return err;
        }
    }
    char command[180];
    int size = quectel ?
        snprintf(command, sizeof(command), "AT+QIOPEN=1,%u,\"TCP\",\"%s\",80,0,1\r", id, host) :
        snprintf(command, sizeof(command), "AT+MIPOPEN=%u,\"TCP\",\"%s\",80,%d\r",
                 id, host, id ? ML307_OPEN_SECONDS : 6);
    if (size < 0 || size >= sizeof(command)) return ESP_ERR_INVALID_SIZE;
    if (uart_write_bytes(UART_NUM_1, command, size) != size) return ESP_FAIL;
    const char *opened = id == 1 ? "+MIPOPEN: 1,0" : "+MIPOPEN: 0,0";
    return wait_for(id, quectel ? "+QIOPEN: 0,0" : opened, reply, capacity, remaining_ms(deadline));
}

/* Same socket and deadline as image upload, without issuing a POST. */
// 仅验证上传主机的 TCP 端口，不发送图片或表单。
esp_err_t camera_modem_probe_upload(const char *host)
{
    if (!enabled || quectel) return ESP_ERR_NOT_SUPPORTED;
    char reply[768];
    esp_err_t err = open_socket(host, 1, reply, sizeof(reply),
                                esp_timer_get_time()+(ML307_OPEN_SECONDS+2)*1000000);
    close_socket(1, reply, sizeof(reply), esp_timer_get_time()+400000);
    ESP_LOGI(TAG,"UPLOAD_PROBE host=%s socket=1 result=%s",host,esp_err_to_name(err));
    return err;
}

// 用 HEAD 获取服务器时间，时间连接独立于上传连接。
esp_err_t camera_modem_http_time(const char *host, const char *path, unsigned timeout_ms, time_t *utc)
{
    if (!enabled || !host || !path || !utc || !timeout_ms) return ESP_ERR_INVALID_ARG;
    char request[256], command[160];
    int request_size = snprintf(request, sizeof(request),
        "HEAD %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
        "Cache-Control: no-cache, no-store\r\nPragma: no-cache\r\n\r\n", path, host);
    if (request_size <= 0 || request_size >= sizeof(request)) return ESP_ERR_INVALID_SIZE;
    char *reply = calloc(1, 8192);
    if (!reply) return ESP_ERR_NO_MEM;
    int64_t deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
    const char *phase = "tcp_open";
    esp_err_t err = open_socket(host, 0, reply, 8192, deadline);
    if (err != ESP_OK) goto cleanup;
    phase = "send_prompt";
    int command_size = snprintf(command, sizeof(command), quectel ? "AT+QISEND=0,%u\r" : "AT+MIPSEND=0,%u\r", (unsigned)request_size);
    uart_write_bytes(UART_NUM_1, command, command_size);
    err = wait_for(0, ">", reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    if (uart_write_bytes(UART_NUM_1, request, request_size) != request_size) { err = ESP_FAIL; goto cleanup; }
    phase = "send_ack";
    err = wait_send_ack(0, reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    char *ack = strstr(reply, "+MIPSEND:");
    unsigned socket, accepted;
    if (!quectel && (!ack || sscanf(ack, "+MIPSEND: %u,%u", &socket, &accepted) != 2 ||
        socket != 0 || accepted != request_size)) { err = ESP_FAIL; goto cleanup; }
    /* Response bytes may already follow the send ACK: preserve that buffer. */
    size_t used = strlen(reply);
    phase = "http_date_header";
    err = ESP_ERR_TIMEOUT;
    while (remaining_ms(deadline) > 0 && used < 8191) {
        char *http = strstr(reply, "HTTP/1.");
        if (http && strstr(http, "\r\n\r\n")) {
            time_t parsed;
            if (camera_http_date_parse(http, &parsed)) {
                *utc = parsed;
                ESP_LOGI(TAG, "HTTP Date received from %s: UTC epoch=%ld", host, (long)parsed);
                err = ESP_OK;
            } else {
                ESP_LOGW(TAG, "HTTP time response from %s has no valid fresh Date header", host);
                err = ESP_FAIL;
            }
            break;
        }
        int left = remaining_ms(deadline);
        if (left <= 0) break;
        int len = uart_read_bytes(UART_NUM_1, reply+used, (unsigned)(8191-used), pdMS_TO_TICKS(left > 20 ? 20 : left));
        if (len > 0) { used += len; reply[used] = 0; }
    }
cleanup:;
    if (err != ESP_OK) ESP_LOGW(TAG, "HTTP_TIME_FAILED host=%s phase=%s result=%s", host, phase, esp_err_to_name(err));
    close_socket(0, reply, 8192, deadline);
    free(reply);
    return err;
}

static int bounded_timeout_ms(int64_t deadline, int cap)
{
    int left = remaining_ms(deadline);
    return left < cap ? left : cap;
}

// 每块只推进模组确认接收的字节数，零进度受停滞时间和总时限双重约束。
static esp_err_t send_data(bool body, unsigned id, const void *data, size_t length, char *reply, size_t capacity, int64_t deadline)
{
    const char *bytes = data;
    size_t sent_total = 0;
    int64_t stalled_since = 0;
    size_t next_report = 16384;
    while (length) {
        if (remaining_ms(deadline) <= 0) return ESP_ERR_TIMEOUT;
        size_t part = length > 256 ? 256 : length;
        char command[48];
        int len = snprintf(command, sizeof(command), quectel ? "AT+QISEND=%u,%u\r" : "AT+MIPSEND=%u,%u\r", id, (unsigned)part);
        if (uart_write_bytes(UART_NUM_1, command, len) != len) return ESP_FAIL;
        esp_err_t err = wait_response(id, ">", false, true, reply, capacity, bounded_timeout_ms(deadline, 10000));
        if (err != ESP_OK) return err;
        if (uart_write_bytes(UART_NUM_1, bytes, part) != part) return ESP_FAIL;
        err = wait_response(id, quectel ? "\r\nSEND OK\r\n" : "\r\nOK\r\n", !quectel, true, reply, capacity, bounded_timeout_ms(deadline, 15000));
        if (err == ESP_ERR_INVALID_STATE && body && length == part) {
            // 最后一块的确认和 HTTP 回包可能位于同一 UART 包。
            if ((quectel && strstr(reply, "\r\nSEND OK\r\n")) || (!quectel && strstr(reply, "+MIPSEND:")))
                err = ESP_OK;
        }
        if (err != ESP_OK) return err;
        char *ack = strstr(reply, "+MIPSEND:");
        unsigned socket_id, accepted = (unsigned)part;
        if (!quectel && (!ack || sscanf(ack, "+MIPSEND: %u,%u", &socket_id, &accepted) != 2 ||
            socket_id != id || accepted > part)) return ESP_FAIL;
        if (accepted < part && strstr(reply, "HTTP/1.")) return ESP_ERR_INVALID_STATE;
        if (accepted == 0) {
            int64_t now = esp_timer_get_time();
            if (!stalled_since) {
                stalled_since = now;
                ESP_LOGW(TAG, "TCP send buffer full at %u bytes", (unsigned)sent_total);
            }
            if (now-stalled_since >= 30000000) {
                ESP_LOGE(TAG, "TCP send stalled for 30 s at %u bytes", (unsigned)sent_total);
                return ESP_ERR_TIMEOUT;
            }
            vTaskDelay(pdMS_TO_TICKS(bounded_timeout_ms(deadline, 500)));
            continue;
        }
        /* A partial ACK advances the stream and ends any previous stall. */
        stalled_since = 0;
        if (accepted < part) {
            ESP_LOGW(TAG, "Modem accepted %u/%u bytes; retrying remainder", accepted, (unsigned)part);
            vTaskDelay(pdMS_TO_TICKS(bounded_timeout_ms(deadline, 100)));
        }
        sent_total += accepted;
        if (sent_total >= next_report) {
            ESP_LOGI(TAG, "Sent %u bytes", (unsigned)sent_total);
            next_report += 16384;
        }
        bytes += accepted;
        length -= accepted;
    }
    return ESP_OK;
}

/* Wait for the outer object even when a UART fragment ends at the
   nested device_config closing brace. cJSON validates the complete object. */
static const char *object_end(const char *p)
{
    unsigned depth = 0;
    bool quoted = false;
    for (; *p; ++p) {
        if (quoted && *p == '\\' && p[1]) { ++p; continue; }
        if (*p == '"') quoted = !quoted;
        if (quoted) continue;
        if (*p == '{') ++depth;
        if (*p == '}' && --depth == 0) return p;
    }
    return NULL;
}

// 从已构造的表单提取边界与长度。保留发送确认后紧随的响应字节，避免漏掉首段 HTTP。
esp_err_t camera_modem_http_perform(esp_http_client_handle_t client, const char *url,
                                   camera_upload_response_t *response, int *status, unsigned timeout_ms)
{
    char host[96], path[192];
    if (sscanf(url, "http://%95[^/]/%191s", host, path) != 2) return ESP_ERR_INVALID_ARG;
    char *body;
    int body_length = esp_http_client_get_post_field(client, &body);
    if (body_length <= 4 || !body) return ESP_ERR_INVALID_ARG;
    char *boundary = body;
    if (!memcmp(boundary, "\r\n", 2)) boundary += 2;
    if (memcmp(boundary, "--", 2)) return ESP_ERR_INVALID_ARG;
    boundary += 2;
    char *boundary_end = memchr(boundary, '\r', body + body_length - boundary);
    if (!boundary_end || boundary_end-boundary > 100) return ESP_ERR_INVALID_ARG;
    char *reply = calloc(1, 16384);
    if (!reply) return ESP_ERR_NO_MEM;
    /* Bound the complete raw-TCP upload, including every partial send retry.
       Large camera JPEGs on LTE can exceed the IP client's 30-second timeout. */
    int64_t upload_deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
    /* ML307 may still be opening the time socket after a HEAD timeout. */
    unsigned id = quectel ? 0 : 1;
    /* Allow the asynchronous result to arrive before reusing socket 1. */
    int open_seconds = quectel ? 45 : ML307_OPEN_SECONDS + 2;
    esp_err_t err = open_socket(host, id, reply, 16384, esp_timer_get_time()+
                                (int64_t)bounded_timeout_ms(upload_deadline, open_seconds*1000)*1000);
    if (err != ESP_OK) {
        ESP_LOGE(TAG,"UPLOAD_TCP_FAILED host=%s result=%s reply=%.300s",host,esp_err_to_name(err),reply);
        goto cleanup;
    }
    char header[512];
    int count = snprintf(header, sizeof(header),
                     "POST /%s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
                     "Content-Type: multipart/form-data; boundary=%.*s\r\nContent-Length: %d\r\n\r\n",
                     path, host, (int)(boundary_end-boundary), boundary, body_length);
    if (count < 0 || count >= sizeof(header)) { err = ESP_FAIL; goto cleanup; }
    ESP_LOGI(TAG, "Uploading %d bytes to %s", body_length, url);
    err = send_data(false, id, header, count, reply, 16384, upload_deadline);
    bool early = err == ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        err = send_data(true, id, body, body_length, reply, 16384, upload_deadline);
        early = err == ESP_ERR_INVALID_STATE;
    }
    if (!early && err != ESP_OK) goto cleanup;
    size_t used = strlen(reply);
    int64_t deadline = esp_timer_get_time() + 60000000;
    if (deadline > upload_deadline) deadline = upload_deadline;
    while (esp_timer_get_time() < deadline && used < 16383) {
        char *http = strstr(reply, "HTTP/1.");
        if (http && strpbrk(http, "\r\n")) {
            char boundary_char;
            if (sscanf(http, "HTTP/1.%*1[01] %3d%c", status, &boundary_char) != 2 ||
                (*status < 200 || *status > 599) ||
                (boundary_char != ' ' && boundary_char != '\r' && boundary_char != '\n')) {
                err = ESP_ERR_INVALID_STATE;
                goto cleanup;
            }
            if (early) { err = ESP_ERR_INVALID_STATE; goto cleanup; }
            if (*status >= 300 && *status != 409) { err = ESP_FAIL; goto cleanup; }
        }
        char *payload = http ? strstr(http, "\r\n\r\n") : NULL;
        char *json = payload ? strchr(payload, '{') : NULL;
        const char *end = json && strchr(json, '}') ? object_end(json) : NULL;
        if (http && json && end) {
            size_t size = end-json+1;
            if (size >= sizeof(response->data)) { response->overflow = true; err = ESP_ERR_INVALID_SIZE; goto cleanup; }
            memcpy(response->data, json, size);
            response->data[size] = 0;
            response->length = size;
            ESP_LOGI(TAG, "HTTP response: status=%d bytes=%u", *status, (unsigned)size);
            err = ESP_OK;
            goto cleanup;
        }
        int left = remaining_ms(deadline);
        if (left <= 0) break;
        int len = uart_read_bytes(UART_NUM_1, reply+used, (unsigned)(16383-used), pdMS_TO_TICKS(left > 100 ? 100 : left));
        if (len > 0) { used += len; reply[used] = 0; }
    }
    ESP_LOGE(TAG, "Incomplete HTTP response: status=%d bytes=%u", *status, (unsigned)used);
    if (used >= 16383) {
        response->overflow = true;
        err = ESP_ERR_INVALID_SIZE;
    } else err = early ? ESP_ERR_INVALID_STATE : ESP_ERR_TIMEOUT;
cleanup:;
    close_socket(id, reply, 16384, upload_deadline);
    free(reply);
    return err;
}

/* Keep the exact multipart bytes and timestamp until the final outcome.
   Only the image path owns retries. Configuration receipts use one attempt. */
// 在未读到 HTTP 状态时按阶段恢复。新连接重发同一份请求，不重新拍照或更换时间戳。
esp_err_t camera_modem_upload_image(esp_http_client_handle_t client, const char *url,
                                    camera_upload_response_t *response, int *status, unsigned *stage)
{
    for (;;) {
        *status = 0;
        memset(response, 0, sizeof(*response));
        unsigned budget = wake_remaining_ms(240000);
        if (!budget) return ESP_ERR_TIMEOUT;
        esp_err_t err = camera_modem_http_perform(client, url, response, status, budget);
        if (*status || (err != ESP_FAIL && err != ESP_ERR_TIMEOUT)) return err;
        ESP_LOGW(TAG, "UPLOAD_TRANSPORT_FAILED stage=%u result=%s", *stage, esp_err_to_name(err));
        if (wake_remaining_ms(60000) < 60000 || *stage >= 3 || camera_modem_recover_upload(stage) != ESP_OK) {
            ESP_LOGE(TAG, "UPLOAD_RECOVERY_FAILED stage=%u", *stage);
            return err;
        }
        ESP_LOGI(TAG, "UPLOAD_RETRY stage=%u same_image=1", *stage);
    }
}
