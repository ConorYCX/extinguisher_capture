# 登记实际参与编译的源文件。下方故障注入开关只用于定向测试，正式构建保持关闭。
idf_component_register(SRCS "main.c" "demo.c" "network/wifi.c"
                           "network/modem_start.c" "network/modem_at.c" "network/modem_clock.c" "protocol/upload_response.c" "protocol/remote_config.c" "network/modem_http.c" "imaging/camera_image.c" "network/camera_network.c"
                    INCLUDE_DIRS "." "network" "imaging" "protocol")

option(CAMERA_NETWORK_TEST_FAIL_WIFI_UPLOAD "Diagnostic: force first Wi-Fi upload to fail" OFF)
option(CAMERA_NETWORK_TEST_SKIP_SNTP "Diagnostic: require real HTTP time on Wi-Fi" OFF)
option(CAMERA_NETWORK_TEST_NO_AP "Diagnostic: use an absent Wi-Fi SSID to test connection fallback" OFF)
foreach(test_option CAMERA_NETWORK_TEST_FAIL_WIFI_UPLOAD CAMERA_NETWORK_TEST_SKIP_SNTP CAMERA_NETWORK_TEST_NO_AP)
    if(${test_option})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${test_option}=1)
    endif()
endforeach()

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
