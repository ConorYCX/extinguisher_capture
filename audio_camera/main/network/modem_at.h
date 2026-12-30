/* 接口约定：AT 回包解析。
 * 输入可能包含命令回显、异步注册通知和分段数据。
 * 只读取已结束的行，并按字段类型检查长度、字符和输出空间。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef enum { CAMERA_AT_PENDING, CAMERA_AT_OK, CAMERA_AT_ERROR } camera_at_result_t;
typedef enum { CAMERA_SIM_WAIT, CAMERA_SIM_READY, CAMERA_SIM_PIN, CAMERA_SIM_PUK,
               CAMERA_SIM_MISSING } camera_sim_state_t;
/* Only complete lines are inspected: fragmented UART data must be accumulated. */
camera_at_result_t camera_at_result(const char *reply);
bool camera_at_field(const char *reply, const char *prefix, char *out, size_t capacity);
bool camera_at_identifier(const char *reply, const char *prefix, unsigned min_length,
                          unsigned max_length, bool digits, char *out, size_t capacity);
bool camera_at_model(const char *reply, char *out, size_t capacity);
camera_sim_state_t camera_at_sim_state(const char *reply);
bool camera_at_signal(const char *reply, int *rssi);
/* Query or unsolicited report: [<n>,]<stat>[,<tac>,<ci>,<AcT>,<cause_type>,<reject_cause>]. */
bool camera_at_registration(const char *reply, int *status, int *cause_type, int *reject_cause);
