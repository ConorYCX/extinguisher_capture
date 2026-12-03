idf_component_register(SRCS "main.c" "demo.c" "gy_gpio.c" "wifi.c"
                           "modem_start.c" "modem_clock.c" "upload_response.c" "modem_http.c" "camera_image.c"
                    INCLUDE_DIRS "." "inc")

option(CAMERA_TIME_DIAGNOSTIC "Run device clock regression checks and simulate missed startup clock" OFF)
if(CAMERA_TIME_DIAGNOSTIC)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAMERA_TIME_DIAGNOSTIC=1)
endif()
option(CAMERA_TIME_FORCE_HTTP "Diagnostic: ignore operator clock and require real HTTP time" OFF)
if(CAMERA_TIME_FORCE_HTTP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAMERA_TIME_FORCE_HTTP=1)
endif()
option(CAMERA_TIME_FAIL_PRIMARY "Diagnostic: simulate primary HTTP time source failure" OFF)
if(CAMERA_TIME_FAIL_PRIMARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAMERA_TIME_FAIL_PRIMARY=1)
endif()

string(LENGTH "${CONFIG_CAMERA_UPLOAD_CLIENT_ID}" client_id_length)
if(client_id_length GREATER 64 OR
   (NOT "${CONFIG_CAMERA_UPLOAD_CLIENT_ID}" STREQUAL "" AND
    NOT "${CONFIG_CAMERA_UPLOAD_CLIENT_ID}" MATCHES "^[A-Za-z0-9_-]+$"))
    message(FATAL_ERROR "Camera upload Client ID must contain 1-64 letters, digits, underscores or hyphens")
endif()
