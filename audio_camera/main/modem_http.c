#include "modem_http.h"
#include "modem_clock.h"
#include "modem_at.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "modem_http";
static bool enabled;
static bool quectel;
void camera_modem_native_disable(void) { enabled = false; quectel = false; }
void camera_modem_native_enable(void) { enabled = true; quectel = false; }
void camera_modem_quectel_enable(void) { enabled = true; quectel = true; }
bool camera_modem_is_quectel(void) { return quectel; }
bool camera_modem_native_http(void) { return enabled; }

static esp_err_t wait_response(const char *token, bool require_send_ack, char *response, size_t capacity, int timeout_ms)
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
            if (camera_at_result(response) == CAMERA_AT_ERROR || strstr(response, "SEND FAIL") ||
                strstr(response, "+MIPURC: \"disconn\"")) {
                ESP_LOGW(TAG,"MODEM_RESPONSE_ERROR waiting=%s reply=%.300s",token,response);
                return ESP_FAIL;
            }
            if (strstr(response, token)) {
                char value[80]; unsigned socket, accepted; char tail;
                if (!require_send_ack || (camera_at_field(response, "+MIPSEND:", value, sizeof(value)) &&
                    sscanf(value, " %u , %u %c", &socket, &accepted, &tail) == 2)) return ESP_OK;
            }
            char *opened = strstr(response, "+MIPOPEN:");
            if (quectel) opened = strstr(response, "+QIOPEN:");
            unsigned socket, code;
            if (opened && sscanf(opened, quectel ? "+QIOPEN: %u,%u" : "+MIPOPEN: %u,%u", &socket, &code) == 2 && code != 0) {
                ESP_LOGE(TAG, "TCP open rejected: socket=%u code=%u", socket, code);
                return ESP_FAIL;
            }
        }
    }
    ESP_LOGE(TAG, "Waiting for %s failed: %s", token, response);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t wait_for(const char *token, char *response, size_t capacity, int timeout_ms)
{
    return wait_response(token, false, response, capacity, timeout_ms);
}

static esp_err_t wait_send_ack(char *response, size_t capacity, int timeout_ms)
{
    return wait_response(quectel ? "\r\nSEND OK\r\n" : "\r\nOK\r\n", !quectel, response, capacity, timeout_ms);
}

static int remaining_ms(int64_t deadline)
{
    int64_t ms = (deadline-esp_timer_get_time())/1000;
    return ms > 0 ? (int)ms : 0;
}

static const char *socket_close_command(void)
{
    return quectel ? "AT+QICLOSE=0\r" : "AT+MIPCLOSE=0\r";
}

static esp_err_t open_socket(const char *host, char *reply, size_t capacity, int64_t deadline)
{
    uart_flush_input(UART_NUM_1);
    const char *close = socket_close_command();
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
    if (!remaining_ms(deadline)) return ESP_ERR_TIMEOUT;
    if (quectel) {
        uart_write_bytes(UART_NUM_1, "AT+QIACT?\r", 10);
        esp_err_t err = wait_for("\r\nOK\r\n", reply, capacity, remaining_ms(deadline));
        if (err != ESP_OK) return err;
        if (!strstr(reply, "+QIACT: 1,1,")) {
            ESP_LOGI(TAG, "Activating EC800E data context 1 using modem APN configuration");
            uart_write_bytes(UART_NUM_1, "AT+QIACT=1\r", 11);
            err = wait_for("\r\nOK\r\n", reply, capacity, remaining_ms(deadline));
            if (err != ESP_OK) return err;
        }
    }
    char command[180];
    int size = snprintf(command, sizeof(command), quectel ?
        "AT+QIOPEN=1,0,\"TCP\",\"%s\",80,0,1\r" : "AT+MIPOPEN=0,\"TCP\",\"%s\",80\r", host);
    if (size < 0 || size >= sizeof(command)) return ESP_ERR_INVALID_SIZE;
    uart_write_bytes(UART_NUM_1, command, size);
    return wait_for(quectel ? "+QIOPEN: 0,0" : "+MIPOPEN: 0,0", reply, capacity, remaining_ms(deadline));
}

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
    esp_err_t err = open_socket(host, reply, 8192, deadline);
    if (err != ESP_OK) goto cleanup;
    phase = "send_prompt";
    int command_size = snprintf(command, sizeof(command), quectel ? "AT+QISEND=0,%u\r" : "AT+MIPSEND=0,%u\r", (unsigned)request_size);
    uart_write_bytes(UART_NUM_1, command, command_size);
    err = wait_for(">", reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    if (uart_write_bytes(UART_NUM_1, request, request_size) != request_size) { err = ESP_FAIL; goto cleanup; }
    phase = "send_ack";
    err = wait_send_ack(reply, 8192, remaining_ms(deadline));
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
    const char *close_command = socket_close_command();
    uart_write_bytes(UART_NUM_1, close_command, strlen(close_command));
    int close_budget = remaining_ms(deadline);
    if (close_budget > 0) uart_read_bytes(UART_NUM_1, reply, 8191, pdMS_TO_TICKS(close_budget > 100 ? 100 : close_budget));
    free(reply);
    return err;
}

static int bounded_timeout_ms(int64_t deadline, int cap)
{
    int left = remaining_ms(deadline);
    return left < cap ? left : cap;
}

static esp_err_t send_data(const void *data, size_t length, char *reply, size_t capacity, int64_t deadline)
{
    const char *bytes = data;
    size_t sent_total = 0;
    unsigned stalled = 0;
    while (length) {
        if (remaining_ms(deadline) <= 0) return ESP_ERR_TIMEOUT;
        size_t part = length > 256 ? 256 : length;
        char command[48];
        int len = snprintf(command, sizeof(command), quectel ? "AT+QISEND=0,%u\r" : "AT+MIPSEND=0,%u\r", (unsigned)part);
        uart_write_bytes(UART_NUM_1, command, len);
        esp_err_t err = wait_for(">", reply, capacity, bounded_timeout_ms(deadline, 10000));
        if (err != ESP_OK) return err;
        if (uart_write_bytes(UART_NUM_1, bytes, part) != part) return ESP_FAIL;
        err = wait_send_ack(reply, capacity, bounded_timeout_ms(deadline, 15000));
        if (err != ESP_OK) return err;
        char *ack = strstr(reply, "+MIPSEND:");
        unsigned socket_id, accepted = (unsigned)part;
        if (!quectel && (!ack || sscanf(ack, "+MIPSEND: %u,%u", &socket_id, &accepted) != 2 ||
            socket_id != 0 || accepted > part)) return ESP_FAIL;
        if (accepted == 0) {
            if (++stalled >= 10) return ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(bounded_timeout_ms(deadline, 200)));
            continue;
        }
        if (accepted < part) {
            ESP_LOGW(TAG, "Modem accepted %u/%u bytes; retrying remainder", accepted, (unsigned)part);
            if (++stalled >= 100) return ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(bounded_timeout_ms(deadline, 100)));
        } else {
            stalled = 0;
        }
        sent_total += accepted;
        if (sent_total % 16384 == 0) ESP_LOGI(TAG, "Sent %u bytes", (unsigned)sent_total);
        bytes += accepted;
        length -= accepted;
    }
    return ESP_OK;
}

esp_err_t camera_modem_http_perform(esp_http_client_handle_t client, const char *url,
                                   camera_upload_response_t *response, int *status)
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
    int64_t upload_deadline = esp_timer_get_time()+240000000;
    esp_err_t err = open_socket(host, reply, 16384, esp_timer_get_time()+45000000);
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
    err = send_data(header, count, reply, 16384, upload_deadline);
    if (err != ESP_OK) goto cleanup;
    err = send_data(body, body_length, reply, 16384, upload_deadline);
    if (err != ESP_OK) goto cleanup;
    size_t used = strlen(reply);
    int64_t deadline = esp_timer_get_time() + 60000000;
    if (deadline > upload_deadline) deadline = upload_deadline;
    while (esp_timer_get_time() < deadline && used < 16383) {
        char *http = strstr(reply, "HTTP/1.");
        char *json = http ? strchr(http, '{') : NULL;
        char *end = json ? strrchr(json, '}') : NULL;
        if (http && json && end) {
            if (sscanf(http, "HTTP/%*s %d", status) != 1) { err = ESP_FAIL; break; }
            size_t size = end-json+1;
            if (size >= sizeof(response->data)) { response->overflow = true; err = ESP_FAIL; break; }
            memcpy(response->data, json, size);
            response->data[size] = 0;
            response->length = size;
            ESP_LOGI(TAG, "HTTP response: %s", response->data);
            err = ESP_OK;
            goto cleanup;
        }
        int left = remaining_ms(deadline);
        if (left <= 0) break;
        int len = uart_read_bytes(UART_NUM_1, reply+used, (unsigned)(16383-used), pdMS_TO_TICKS(left > 100 ? 100 : left));
        if (len > 0) { used += len; reply[used] = 0; }
    }
    ESP_LOGE(TAG, "Incomplete HTTP response: %s", reply);
    err = ESP_ERR_TIMEOUT;
cleanup:;
    const char *close_command = socket_close_command();
    uart_write_bytes(UART_NUM_1, close_command, strlen(close_command));
    free(reply);
    return err;
}
