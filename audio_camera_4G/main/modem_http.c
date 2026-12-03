#include "modem_http.h"
#include "modem_clock.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "modem_http";
static bool enabled;
void camera_modem_native_enable(void) { enabled = true; }
bool camera_modem_native_http(void) { return enabled; }

static esp_err_t wait_for(const char *token, char *response, size_t capacity, int timeout_ms)
{
    size_t used = 0;
    response[0] = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms*1000;
    while (esp_timer_get_time() < deadline && used < capacity-1) {
        int count = uart_read_bytes(UART_NUM_1, response+used, capacity-1-used, pdMS_TO_TICKS(20));
        if (count > 0) {
            used += count;
            response[used] = 0;
            if (strstr(response, token)) return ESP_OK;
            char *opened = strstr(response, "+MIPOPEN:");
            unsigned socket, code;
            if (opened && sscanf(opened, "+MIPOPEN: %u,%u", &socket, &code) == 2 && code != 0) {
                ESP_LOGE(TAG, "TCP open rejected: socket=%u code=%u", socket, code);
                return ESP_FAIL;
            }
            if (strstr(response, "ERROR") || strstr(response, "+MIPURC: \"disconn\"")) {
                ESP_LOGE(TAG, "Modem rejected command: %s", response);
                return ESP_FAIL;
            }
        }
    }
    ESP_LOGE(TAG, "Waiting for %s failed: %s", token, response);
    return ESP_ERR_TIMEOUT;
}

static int remaining_ms(int64_t deadline)
{
    int64_t ms = (deadline-esp_timer_get_time())/1000;
    return ms > 0 ? (int)ms : 0;
}

esp_err_t camera_modem_http_time(const char *host, const char *path, unsigned timeout_ms, time_t *utc)
{
    if (!enabled || !host || !path || !utc || !timeout_ms) return ESP_ERR_INVALID_ARG;
    char request[256], command[160];
    int request_size = snprintf(request, sizeof(request),
        "HEAD %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
        "Cache-Control: no-cache, no-store\r\nPragma: no-cache\r\n\r\n", path, host);
    int command_size = snprintf(command, sizeof(command), "AT+MIPOPEN=0,\"TCP\",\"%s\",80\r", host);
    if (request_size <= 0 || request_size >= sizeof(request) ||
        command_size <= 0 || command_size >= sizeof(command)) return ESP_ERR_INVALID_SIZE;
    char *reply = calloc(1, 8192);
    if (!reply) return ESP_ERR_NO_MEM;
    int64_t deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
    static const char close_command[] = "AT+MIPCLOSE=0\r";
    uart_flush_input(UART_NUM_1);
    uart_write_bytes(UART_NUM_1, close_command, sizeof(close_command)-1);
    uart_read_bytes(UART_NUM_1, reply, 8191, pdMS_TO_TICKS(150));
    uart_write_bytes(UART_NUM_1, command, command_size);
    esp_err_t err = wait_for("+MIPOPEN: 0,0", reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    command_size = snprintf(command, sizeof(command), "AT+MIPSEND=0,%u\r", (unsigned)request_size);
    uart_write_bytes(UART_NUM_1, command, command_size);
    err = wait_for(">", reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    if (uart_write_bytes(UART_NUM_1, request, request_size) != request_size) { err = ESP_FAIL; goto cleanup; }
    err = wait_for("\r\nOK\r\n", reply, 8192, remaining_ms(deadline));
    if (err != ESP_OK) goto cleanup;
    char *ack = strstr(reply, "+MIPSEND:");
    unsigned socket, accepted;
    if (!ack || sscanf(ack, "+MIPSEND: %u,%u", &socket, &accepted) != 2 ||
        socket != 0 || accepted != request_size) { err = ESP_FAIL; goto cleanup; }
    /* Response bytes may already follow the send ACK: preserve that buffer. */
    size_t used = strlen(reply);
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
        int len = uart_read_bytes(UART_NUM_1, reply+used, 8191-used, pdMS_TO_TICKS(20));
        if (len > 0) { used += len; reply[used] = 0; }
    }
cleanup:
    uart_write_bytes(UART_NUM_1, close_command, sizeof(close_command)-1);
    uart_read_bytes(UART_NUM_1, reply, 8191, pdMS_TO_TICKS(100));
    free(reply);
    return err;
}

static esp_err_t send_data(const void *data, size_t length, char *reply, size_t capacity)
{
    const char *bytes = data;
    size_t sent_total = 0;
    unsigned stalled = 0;
    while (length) {
        size_t part = length > 256 ? 256 : length;
        char command[48];
        int len = snprintf(command, sizeof(command), "AT+MIPSEND=0,%u\r", (unsigned)part);
        uart_write_bytes(UART_NUM_1, command, len);
        esp_err_t err = wait_for(">", reply, capacity, 10000);
        if (err != ESP_OK) return err;
        if (uart_write_bytes(UART_NUM_1, bytes, part) != part) return ESP_FAIL;
        err = wait_for("\r\nOK\r\n", reply, capacity, 15000);
        if (err != ESP_OK) return err;
        char *ack = strstr(reply, "+MIPSEND:");
        unsigned socket_id, accepted;
        if (!ack || sscanf(ack, "+MIPSEND: %u,%u", &socket_id, &accepted) != 2 ||
            socket_id != 0 || accepted > part) return ESP_FAIL;
        if (accepted == 0) {
            if (++stalled >= 10) return ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (accepted < part) {
            ESP_LOGW(TAG, "Modem accepted %u/%u bytes; retrying remainder", accepted, (unsigned)part);
            if (++stalled >= 100) return ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(100));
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
    uart_flush_input(UART_NUM_1);
    static const char close_command[] = "AT+MIPCLOSE=0\r";
    uart_write_bytes(UART_NUM_1, close_command, sizeof(close_command)-1);
    /* Closing an unused socket can return CME 551; drain that reply. */
    uart_read_bytes(UART_NUM_1, reply, 16383, pdMS_TO_TICKS(200));
    char command[256];
    int count = snprintf(command, sizeof(command), "AT+MIPOPEN=0,\"TCP\",\"%s\",80\r", host);
    uart_write_bytes(UART_NUM_1, command, count);
    esp_err_t err = wait_for("+MIPOPEN: 0,0", reply, 16384, 30000);
    if (err != ESP_OK) goto cleanup;
    char header[512];
    count = snprintf(header, sizeof(header),
                     "POST /%s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
                     "Content-Type: multipart/form-data; boundary=%.*s\r\nContent-Length: %d\r\n\r\n",
                     path, host, (int)(boundary_end-boundary), boundary, body_length);
    if (count < 0 || count >= sizeof(header)) { err = ESP_FAIL; goto cleanup; }
    ESP_LOGI(TAG, "Uploading %d bytes to %s", body_length, url);
    err = send_data(header, count, reply, 16384);
    if (err != ESP_OK) goto cleanup;
    err = send_data(body, body_length, reply, 16384);
    if (err != ESP_OK) goto cleanup;
    size_t used = strlen(reply);
    int64_t deadline = esp_timer_get_time() + 60000000;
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
        int len = uart_read_bytes(UART_NUM_1, reply+used, 16383-used, pdMS_TO_TICKS(100));
        if (len > 0) { used += len; reply[used] = 0; }
    }
    ESP_LOGE(TAG, "Incomplete HTTP response: %s", reply);
    err = ESP_ERR_TIMEOUT;
cleanup:
    uart_write_bytes(UART_NUM_1, close_command, sizeof(close_command)-1);
    free(reply);
    return err;
}
