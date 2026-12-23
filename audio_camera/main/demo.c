#define demo_c_
#include "demo.h"
#include "modem_start.h"
#include "modem_clock.h"
#include "upload_response.h"
#include "modem_http.h"
#include "camera_image.h"
#include "camera_network.h"
#include "remote_config.h"


#define TAG "demo"

static const camera_network_config_t camera_network_config = {
    .wifi_enabled = CAMERA_WIFI_ENABLE,
    .wifi_ssid = CAMERA_WIFI_SSID,
    .wifi_password = CAMERA_WIFI_PASSWORD,
    .wifi_timeout_ms = CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS * 1000U,
};


// 默认上传ID只在这里修改；留空使用IMEI，无法获取时使用MAC。
// 改成与上次固件不同的ID再烧录，可覆盖远程ID；默认值不变则保留远程ID。
#define CAMERA_UPLOAD_CLIENT_ID "409-A"
_Static_assert(sizeof(CAMERA_UPLOAD_CLIENT_ID) <= 65, "Default client ID must not exceed 64 characters");
#define gpio_camera_power_pin 0 //控制摄像头的电源引脚

int32_t on_modem_event_id = MODEM_EVENT_UNKNOWN;


//操作nvs时用的句柄
nvs_handle_t my_nvs_handle;
//设置休眠时间
uint64_t sleep_time_ok=60;//正常休眠时间(分钟)
uint64_t sleep_time_err=30;//错误休眠时间(分钟)

// Modem readiness is checked by AT replies after enabling its supply.



#define sleep_gpio_pin         GPIO_NUM_18  //设置唤醒引脚,不使用可设置为 -1
#define sleep_gpio_wakeup_type WAKEUP_TYPE_LOW_LEVEL  //设置唤醒方式

//sleep_time:休眠时间(秒,调用处传入:分钟*60); gpio_num:使用哪个引脚唤醒(GPIO0-GPIO21);  gpio_wakeup_type:高电平或低电平唤醒
void sleep_time_gpio_wakeup(uint64_t sleep_time, gpio_num_t gpio_num, struct_gpio_wakeup_type gpio_wakeup_type) 
{
    //使能一个GPIO作为唤醒引脚(可选设置)
    if (gpio_num>=0)
    {
        rtc_gpio_init(gpio_num);
        rtc_gpio_set_direction(gpio_num, RTC_GPIO_MODE_INPUT_ONLY);
        if (gpio_wakeup_type == WAKEUP_TYPE_LOW_LEVEL) {
            rtc_gpio_pullup_en(gpio_num);
            rtc_gpio_pulldown_dis(gpio_num);
        } else {
            rtc_gpio_pulldown_en(gpio_num);
            rtc_gpio_pullup_dis(gpio_num);
        }
        ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(gpio_num,
                        gpio_wakeup_type == WAKEUP_TYPE_HIGH_LEVEL));
        //可以多设置几个唤醒IO
        //gy_sleep_gpio_wakeup(gpio_num, gpio_wakeup_type);//设置GPIO18 低电平唤醒
    }
    if (sleep_time>0)
    {
        //使能定时唤醒(参数单位是秒,这里换算成us;调用处传入的是:分钟*60)
        ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(sleep_time*1000000ULL));
    }
    //进入休眠前确保摄像头/SD卡和补光灯断电(GPIO0输出高电平为断电),降低休眠电流
    camera_network_stop();
    camera_image_light_off();
    gpio_set_level(46, 0);//关闭补光灯
    gpio_set_level(gpio_camera_power_pin, 1);//给SD卡和摄像头断电
    ESP_LOGI(TAG, "sleep sleep sleep sleep sleep.....");
    gpio_set_level(45, 0);
    gpio_hold_en(gpio_camera_power_pin);
    gpio_hold_en(GPIO_NUM_46);
    gpio_hold_en(GPIO_NUM_45);
    gpio_deep_sleep_hold_en();
    ESP_LOGI(TAG, "Deep sleep for %llu seconds", sleep_time);
    esp_deep_sleep_start();
}



/*摄像头配置参数*/
#define amera_focus_enable 0//是否支持自动对焦

camera_config_t camera_config_init = {
    .xclk_freq_hz = 8000000,
    .pixel_format = PIXFORMAT_JPEG, //PIXFORMAT_JPEG, PIXFORMAT_YUV422, PIXFORMAT_GRAYSCALE, PIXFORMAT_RGB565, PIXFORMAT_JPEG
    .frame_size = FRAMESIZE_QXGA,    //OV3660: 2048x1536
    .jpeg_quality = 5, //压缩率(取值范围0-63);  值越小,图片质量越好
    .fb_count = 2,       //if more than one, i2s runs in continuous mode. Use only with JPEG
    .grab_mode = CAMERA_GRAB_WHEN_EMPTY
};


/*SD卡配置参数*************************************************************************************************************************************/
#define MOUNT_POINT "/sdcard"
#define PIN_NUM_MISO  21
#define PIN_NUM_MOSI  41
#define PIN_NUM_CLK   42

const char mount_point[] = MOUNT_POINT;
sdmmc_card_t *card=NULL;
esp_err_t mount_ret = ESP_OK;
esp_err_t sdcard_init()
{
    esp_err_t ret;
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
    #ifdef CONFIG_EXAMPLE_FORMAT_IF_MOUNT_FAILED
            .format_if_mount_failed = true,
    #else
        .format_if_mount_failed = false,
    #endif // EXAMPLE_FORMAT_IF_MOUNT_FAILED
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };
    
    
    ESP_LOGI(TAG, "Initializing SD card");
    ESP_LOGI(TAG, "Using SPI peripheral");

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = PIN_NUM_MOSI,
        .miso_io_num = PIN_NUM_MISO,
        .sclk_io_num = PIN_NUM_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };

    if (card!=NULL)
    {
        if (mount_ret == ESP_OK)
        {
            esp_vfs_fat_sdcard_unmount(mount_point, card);          /* 取消挂载 */
        }
        //deinitialize the bus after all devices are removed
        spi_bus_free(host.slot);
    }
    ret = spi_bus_initialize(host.slot, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize bus.");
        return ret;
    }
    // This initializes the slot without card detect (CD) and write protect (WP) signals.
    // Modify slot_config.gpio_cd and slot_config.gpio_wp if your board has these signals.
    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = 0xFF;
    slot_config.host_id = host.slot;

    ESP_LOGI(TAG, "Mounting filesystem");
    mount_ret = esp_vfs_fat_sdspi_mount(mount_point, &host, &slot_config, &mount_config, &card);/* 挂载文件系统 */

    if (mount_ret != ESP_OK) {
        if (mount_ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Failed to mount filesystem. "
                     "If you want the card to be formatted, set the CONFIG_EXAMPLE_FORMAT_IF_MOUNT_FAILED menuconfig option.");
        } else {
            ESP_LOGE(TAG, "Failed to initialize the card (%s). "
                     "Make sure SD card lines have pull-up resistors in place.", esp_err_to_name(ret));
        }
        return mount_ret;
    }
    ESP_LOGI(TAG, "Filesystem mounted");

    return mount_ret;
}



/*****配置和4G模组相连接的串口************************************************************************************************************************************/


/*OneNet_HTTP******************************************************************************************************************/

char onenet_http_user_id[60]="476571";//用户ID
char onenet_http_user_access_key[100]="a05dca81570f469c95f6afe25d943869";//用户密钥(key)
char onenet_http_product_id[60]="fp33xKY3eE";//产品ID
char onenet_http_product_access_key[100]="ac+P2RVBXTEn3zkXXSkPdbOBQ2/TLbGBn1fdjcfJz98==";//产品密钥(key)

/*设置设备到期时间,到期之后连接不上服务器(到期之后可重新更改时间)*/
int onenet_http_expire_year = 2286;//年,最大只能设置这么大
int onenet_http_expire_mon = 1;//月
int onenet_http_expire_day = 1;//日
int onenet_http_expire_hour = 0;//时
int onenet_http_expire_min = 0;//分
int onenet_http_expire_sec = 0;//秒

/*注册设备时,如果这里不填写设备名称, 程序会使用设备的唯一ID作为设备名称*/
char onenet_http_device_name[66]="";//设备名称

/*OneNet_HTTP******************************************************************************************************************/

//使用OneNet实现基站定位
struct_onenet_http_device_t struct_onenet_http_device_getlocation={0};


esp_err_t onenet_http_device_getlocation_http_callback(esp_http_client_event_t *event)
{
    switch (event->event_id)
    {
    case HTTP_EVENT_ERROR:
        ESP_LOGD(TAG, "HTTP_EVENT_ERROR");
        break;
    case HTTP_EVENT_ON_CONNECTED:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_CONNECTED");
        break;
    case HTTP_EVENT_HEADER_SENT:
        ESP_LOGD(TAG, "HTTP_EVENT_HEADER_SENT");
        break;
    case HTTP_EVENT_ON_HEADER:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", event->header_key, event->header_value);
        break;
    case HTTP_EVENT_ON_DATA://接收到服务器数据
        {
        /*把数据发送到队列*/
        struct_queue_data* queue_data = (struct_queue_data*)malloc(sizeof(struct_queue_data));
        if (queue_data!=0)
        {
            char *malloc_buff = (char *) malloc(event->data_len+1);//注意这里申请内存一定要比实际数据个数+1
            if (malloc_buff!=0)
            {
                memcpy(malloc_buff, event->data, event->data_len);

                queue_data->data = malloc_buff;
                queue_data->data_len = event->data_len;
            
                //把消息发送到消息队列
                if (xQueueSend(struct_onenet_http_device_getlocation.queue_handle, &queue_data, 0) != pdPASS)
                {
                    free(queue_data);
                    free(malloc_buff);
                    ESP_LOGE(TAG, "xQueueSend  ERR");
                }
            }
            else
            {
                free(queue_data);
                ESP_LOGE(TAG, "malloc_buff ERR");
            }  
        }
        else
        {
            ESP_LOGE(TAG, "queue_data ERR");
        }
        }
        
        break;
    case HTTP_EVENT_ON_FINISH:
        ESP_LOGD(TAG, "HTTP_EVENT_ON_FINISH");
        break;
    case HTTP_EVENT_DISCONNECTED:
        ESP_LOGD(TAG, "HTTP_EVENT_DISCONNECTED");
        break;
    }
    return ESP_OK;
}


void onenet_http_device_getlocation_http_init(void)
{
    struct_onenet_http_device_getlocation.queue_handle = xQueueCreate(20, sizeof(struct_queue_data *));

    //HTTP
    struct_onenet_http_device_getlocation.http_client.event_handler = onenet_http_device_getlocation_http_callback;//http回调函数
    struct_onenet_http_device_getlocation.http_client.buffer_size=1024*17;
    //到期时间
    struct_onenet_http_device_getlocation.et_time_year = onenet_http_expire_year;
    struct_onenet_http_device_getlocation.et_time_month = onenet_http_expire_mon;
    struct_onenet_http_device_getlocation.et_time_day = onenet_http_expire_day;
    struct_onenet_http_device_getlocation.et_time_hour = onenet_http_expire_hour;
    struct_onenet_http_device_getlocation.et_time_minute = onenet_http_expire_min;
    struct_onenet_http_device_getlocation.et_time_second = onenet_http_expire_sec;

    struct_onenet_http_device_getlocation.user_id = onenet_http_user_id;//用户ID
    struct_onenet_http_device_getlocation.user_access_key = onenet_http_user_access_key;//用户秘钥
    struct_onenet_http_device_getlocation.product_id = onenet_http_product_id;//产品ID
    struct_onenet_http_device_getlocation.product_access_key = onenet_http_product_access_key;//产品秘钥
}


/* Modem AT access is serialized in modem_start/modem_http. */
float modem_vbat_value=0; // 0 means unavailable, not a measured zero voltage.

/*****拍照上传到http************************************************************************************************************************************/
TaskHandle_t TaskHandle_http_camera_task;

static void send_pending_config_receipt(char *body, size_t capacity)
{
    if(!camera_remote_pending_ack())return;
    /* The upload task already owns an 8 KB response on its stack. Allocate
       the receipt response on the heap instead of nesting another 8 KB. */
    camera_upload_response_t *response=calloc(1,sizeof(*response));
    if(!response){ESP_LOGE(TAG,"No memory for config receipt; retaining pending receipt");return;}
    esp_http_client_config_t config={.url=camera_remote_ack_url(),.method=HTTP_METHOD_POST,
        .event_handler=camera_upload_http_event,.user_data=response,.timeout_ms=30000,.buffer_size_tx=1460*4};
    esp_http_client_handle_t client=esp_http_client_init(&config);
    if(!client){free(response);return;}
    esp_err_t err=gy_http_post_form_data_start(client,body,capacity,0);
    const char *keys[]={"command_id","client_id","server_url"};
    const char *values[]={camera_remote_command_id(),camera_remote_client_id(),camera_remote_server_url()};
    ESP_LOGI(TAG,"REMOTE_CONFIG_RECEIPT_SEND: client_id=%s server_url=%s ack_url=%s",values[1],values[2],config.url);
    for(int i=0;i<3&&err==ESP_OK;i++)err=gy_http_post_form_data_body(client,keys[i],NULL,NULL,values[i],strlen(values[i]),0);
    if(err==ESP_OK)err=gy_http_post_form_data_stop(client,0);
    int status=0;
    if(err==ESP_OK)err=camera_network_perform(client,config.url,response,&status);
    ESP_LOGI(TAG,"REMOTE_CONFIG_RECEIPT_RESPONSE: transport=%s HTTP=%d body=%s",esp_err_to_name(err),status,response->data);
    bool accepted=err==ESP_OK&&!response->overflow&&camera_remote_accept_ack(response->data,status);
    ESP_LOGI(TAG,"REMOTE_CONFIG_RECEIPT: %s; stack minimum free=%u bytes",
             accepted?"confirmed":camera_remote_pending_ack()?"pending retry after next wake":"obsolete receipt cleared; current settings retained",(unsigned)uxTaskGetStackHighWaterMark(NULL));
    esp_http_client_cleanup(client);
    free(response);
}

static void http_camera_task(void *pvParameters)
{
    int len;
    int errCnt=0;int okCnt=0;int err=0;
    camera_fb_t *fb = NULL;
    esp_err_t res = ESP_OK;
    size_t _jpg_buf_len;
    uint8_t *_jpg_buf;

    char upload_client_id[65];
    const char *configured_id = CAMERA_UPLOAD_CLIENT_ID;
    if (configured_id[0]) {
        snprintf(upload_client_id, sizeof(upload_client_id), "%s", configured_id);
    } else if (modem_imei[0]) {
        snprintf(upload_client_id, sizeof(upload_client_id), "%.64s", modem_imei);
    } else {
        uint8_t efuse_mac[6];
        ESP_ERROR_CHECK(esp_efuse_mac_get_default(efuse_mac));
        snprintf(upload_client_id, sizeof(upload_client_id), "%02X%02X%02X%02X%02X%02X",
                 efuse_mac[0], efuse_mac[1], efuse_mac[2], efuse_mac[3], efuse_mac[4], efuse_mac[5]);
    }
    ESP_ERROR_CHECK(camera_remote_config_init(upload_client_id,"http://118.31.169.196/audio_camera1.php",configured_id));
    snprintf(upload_client_id,sizeof(upload_client_id),"%s",camera_remote_client_id());
    ESP_LOGI(TAG, "Upload client_id=%s", upload_client_id);

    char data_buff[70]="";

    //http
    camera_upload_response_t response = {0};
    bool upload_success = false;
    esp_http_client_config_t config = {
        .url = camera_remote_server_url(),
        .method = HTTP_METHOD_POST,
        .event_handler = camera_upload_http_event,
        .user_data = &response,
        .timeout_ms = 60000,
        .buffer_size_tx = 1460*17,
    };

    #define  define_body_buff_len (1024*1000)
    char *body_buff = (char *)heap_caps_malloc(define_body_buff_len, MALLOC_CAP_SPIRAM);
    if (!body_buff) {
        ESP_LOGE(TAG, "No PSRAM for upload body");
        sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
    }

    /*SD卡*/
    char sdcard_image_name[50];
    FILE *f;
    int image_count=0;
    esp_err_t sdcard_ret = ESP_OK;
    
    uint32_t NotifyValue;//获取任务通知


    #define camera_power_down_enable 1  //使能每次拍照重新给摄像头上电 (500W摄像头长时间工作会发热)

    #if !camera_power_down_enable

        gpio_set_level(gpio_camera_power_pin, 0);//给SD卡和摄像头上电

        gpio_set_level(46, 0);//自适应拍摄先测环境光，再按需补光
        vTaskDelay(pdMS_TO_TICKS(1000));

        //初始化SD卡
        sdcard_ret = sdcard_init();
        if (sdcard_ret != ESP_OK){
            ESP_LOGE(TAG, "Camera SD Card Failed");
        }

        //初始化摄像头
        errCnt=0;
        esp_camera_deinit();
        res = gy_camera_init(&camera_config_init);
        while (res != ESP_OK)
        {
            res = gy_camera_init(&camera_config_init);
            ESP_LOGE(TAG, "Camera Init Failed");
            vTaskDelay(pdMS_TO_TICKS(500));
            errCnt ++;
            if (errCnt>=3)
            {
                #if 1
                    errCnt=0;
                    sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
                #else
                    esp_restart();//重启
                #endif
            }
        }
        /*配置摄像垂直或水平镜像*/
        sensor_t *sensor = esp_camera_sensor_get();
        if (sensor->id.PID == 0x5640)
        {
            sensor->set_vflip(sensor,1);//设置垂直翻转(0=关闭, 1=开启)
            // sensor->set_hmirror(sensor, 0); // 水平镜像 (0=关闭, 1=开启)   
        }
        else if (sensor->id.PID == 0x3660)
        {
            // sensor->set_vflip(sensor,1);//设置垂直翻转(0=关闭, 1=开启)
            // sensor->set_hmirror(sensor, 0); // 水平镜像 (0=关闭, 1=开启)   
        }


        #if amera_focus_enable //是否支持自动对焦
            char camera_focus_err=0;
            if ( (res=gy_camera_focus_init(sensor)) != 0) {
                ESP_LOGE(TAG, "camera_focus_init fail, or not supported");
                camera_focus_err=1;
            }
            else
            {
                ESP_LOGD(TAG, "camera_focus_init success");
            }
        #endif

    #endif


    while (true)
    {
        #if camera_power_down_enable

            gpio_set_level(gpio_camera_power_pin, 0);//给SD卡和摄像头上电
            gpio_set_level(46, 0);//自适应拍摄先测环境光，再按需补光
            vTaskDelay(pdMS_TO_TICKS(1000));

            //初始化SD卡
            sdcard_ret = sdcard_init();
            if (sdcard_ret != ESP_OK){
                ESP_LOGE(TAG, "Camera SD Card Failed");
            }

            //初始化摄像头
            errCnt=0;
            esp_camera_deinit();
            res = gy_camera_init(&camera_config_init);
            while (res != ESP_OK)
            {
                res = gy_camera_init(&camera_config_init);
                ESP_LOGE(TAG, "Camera Init Failed");
                vTaskDelay(pdMS_TO_TICKS(500));
                errCnt ++;
                if (errCnt>=3)
                {
                    #if 1
                        errCnt=0;

                        sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
                    #else
                        esp_restart();//重启
                    #endif
                }
            }
            /*配置摄像垂直或水平镜像*/
            sensor_t *sensor = esp_camera_sensor_get();
            if (sensor->id.PID == 0x5640)
            {
                // sensor->set_vflip(sensor,0);//设置垂直翻转(0=关闭, 1=开启)
                // sensor->set_hmirror(sensor, 0); // 水平镜像 (0=关闭, 1=开启)   
            }
            else if (sensor->id.PID == 0x3660)
            {
                sensor->set_vflip(sensor,0);//设置垂直翻转(0=关闭, 1=开启)
                sensor->set_hmirror(sensor, 1); // 水平镜像 (0=关闭, 1=开启)   
            }


            #if amera_focus_enable //是否支持自动对焦
                char camera_focus_err=0;
                if ( (res=gy_camera_focus_init(sensor)) != 0) {
                    ESP_LOGE(TAG, "camera_focus_init fail, or not supported");
                    camera_focus_err=1;
                }
                else
                {
                    ESP_LOGD(TAG, "camera_focus_init success");
                }
            #endif
        #endif


        /*支持自动对焦,启动对焦, 判断是否对焦完成*/
        #if amera_focus_enable //是否支持自动对焦
        if (camera_focus_err==0)
        {
            errCnt=0;okCnt=0;err=0;
            while (true)
            {
                if ( (res=gy_camera_focus_enable(sensor)) != 0) {
                    ESP_LOGE(TAG, "camera_autofocus_mode fail, or not supported");
                    errCnt++;
                    vTaskDelay(pdMS_TO_TICKS(100)); 
                    if (errCnt>=10)
                    {
                        errCnt=0;
                        err=1;
                        break;
                    }
                }
                else{
                    ESP_LOGE(TAG, "camera_autofocus_mode success");
                    break;
                }
            }


            errCnt=0;okCnt=0;
            while (!err)
            {
                res = gy_camera_focus_tatus(sensor);//判断是否对焦完成
                vTaskDelay(pdMS_TO_TICKS(100));    
                if (res == -1) {
                ESP_LOGE(TAG, "camera_get_fwstatus fail");
                } else if (res == FW_STATUS_S_FOCUSED) {
                    ESP_LOGE(TAG, "camera_get_fwstatus focused");
                    break;
                } else if (res == FW_STATUS_S_FOCUSING) {
                    ESP_LOGE(TAG, "camera_get_fwstatus focusing...");
                }
                else{
                    ESP_LOGE(TAG, "camera_get_fwstatus fail, or not supported");
                    break;
                }
                
                errCnt++;
                if (errCnt>=10)
                {
                    errCnt=0;
                    break;
                }
            }
        }
        #endif


        res = camera_image_capture(&fb);
        if (res != ESP_OK || !fb) {
            ESP_LOGE(TAG, "Adaptive capture failed: %s", esp_err_to_name(res));
            sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
        }

        /*拍照成功*/
        if (fb )
        {
            ESP_LOGI(TAG, "image size: %zu bytes;width:%d;height:%d", fb->len,fb->width,fb->height);

            
            char upload_time[32];
            res = camera_network_upload_time(upload_time, sizeof(upload_time), 120000);
            if (res != ESP_OK) {
                ESP_LOGE(TAG, "Real time unavailable: %s reason=%s; upload cancelled", esp_err_to_name(res),
                         camera_network_last_error());
                camera_image_release(fb); fb = NULL;
                free(body_buff);
                sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
                return;
            }
            ESP_LOGI(TAG, "Upload time verified: %s", upload_time);

            /* Telemetry is refreshed synchronously before returning upload time.
               Missing battery/SIM metadata does not block image transmission. */
            if (!camera_network_is_wifi() && modem_vbat_value == 0)
                ESP_LOGW(TAG, "Battery measurement unavailable; uploading image with vbat=0");
            res = ESP_OK;
            //电池电压确认结束////////////////////////////////////////////////////


            //如果获取的图片格式不是jpg转成jpg////////////////////////////////////////////////////
            if(res == ESP_OK)
            {
                if (fb->format != PIXFORMAT_JPEG)
                {
                    bool jpeg_converted = frame2jpg(fb, 50, &_jpg_buf, &_jpg_buf_len);
                    if (!jpeg_converted)
                    {
                        ESP_LOGE(TAG, "JPEG compression failed");
                        camera_image_release(fb);fb=NULL;
                        res = ESP_FAIL;
                        vTaskDelay(pdMS_TO_TICKS(1000));
                    }
                }
                else
                {
                    _jpg_buf_len = fb->len;
                    _jpg_buf = fb->buf;
                }
            }//如果获取的图片格式不是jpg转成jpg////////////////////////////////////////////////////

            

            if(res == ESP_OK)
            {
                //把图片存储到SD卡/////////////////////////////////////////////////////////////////////////////////
                if (sdcard_ret == ESP_OK)
                {
                    memset(sdcard_image_name,0,sizeof(sdcard_image_name));
                    sniprintf(sdcard_image_name,sizeof(sdcard_image_name),"%s/%d%s",MOUNT_POINT,image_count,".jpg");

                    ESP_LOGI(TAG, "Opening file %s", sdcard_image_name);
                    FILE *f = fopen(sdcard_image_name, "w");
                    if (f == NULL) {
                        ESP_LOGE(TAG, "Failed to open file for writing");
                    }
                    else{
                        fwrite(fb->buf, fb->len, 1,f);
                        fclose(f);
                        ESP_LOGI(TAG, "File %s OK",sdcard_image_name);

                        image_count++;                    
                    }
                }//把图片存储到SD卡/////////////////////////////////////////////////////////////////////////////////
                

                //把图片通过HTTP发送到服务器/////////////////////////////////////////////////////////////////////////////////
                errCnt=0;okCnt=0;
                upload_success=false;
                while (true)
                {
                    send_pending_config_receipt(body_buff,define_body_buff_len);
                    snprintf(upload_client_id,sizeof(upload_client_id),"%s",camera_remote_client_id());
                    config.url=camera_remote_server_url();
                    memset(&response, 0, sizeof(response));
                    esp_http_client_handle_t esp_client = esp_http_client_init(&config);
                    if (!esp_client) {
                        ESP_LOGE(TAG, "HTTP client allocation failed");
                        errCnt = 3;
                        break;
                    }//初始化

                    //初始化form_data,开始填充数据            数据缓存     缓存数组的长度       打印错误日志
                    res = gy_http_post_form_data_start(esp_client, body_buff, define_body_buff_len, 1);

                    // Use the configured upload identity without changing modem_imei.
                    snprintf(data_buff, sizeof(data_buff), "%s", upload_client_id);
                    //设置数据                                数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "client_id", NULL, NULL, data_buff, strlen(data_buff), 1);

                    // Advertise receipt-capable remote configuration support to the server.
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client,"config_protocol",NULL,NULL,"1",1,0);

                    //上报设置的正常休眠时间(分钟)
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff,sizeof(data_buff),"%lld",sleep_time_ok);//modem_sn 是初始化4G模组是底层获取的
                    //设置数据                                 数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "sleep_time_ok", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报设置的错误休眠时间(分钟)
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff,sizeof(data_buff),"%lld",sleep_time_err);//modem_sn 是初始化4G模组是底层获取的
                    //设置数据                                 数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "sleep_time_err", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报模组的SN
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff,sizeof(data_buff),"%s",modem_sn);//modem_sn 是初始化4G模组是底层获取的
                    //设置数据                             数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "sn", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报模组所安装SIM卡的iccid
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff,sizeof(data_buff),"%s",modem_iccid);//modem_iccid 是初始化4G模组是底层获取的
                    //设置数据                               数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "iccid", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报模组的所安装SIM卡的imsi
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff,sizeof(data_buff),"%s",modem_imsi);//modem_imsi 是初始化4G模组是底层获取的
                    //设置数据                              数据name                 数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "imsi", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报时间
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff, sizeof(data_buff), "%s", upload_time);
                    //设置数据                             数据name              数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "time", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报电池电压
                    memset(data_buff,0,sizeof(data_buff));
                    snprintf(data_buff, sizeof(data_buff), "%.2f",modem_vbat_value);
                    //设置数据                              数据name              数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "vbat", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报信号强度
                    memset(data_buff,0,sizeof(data_buff));
                    // modem_rssi = modem_rssi*2-113;//modem_imei是初始化4G模组是底层获取的
                    snprintf(data_buff,sizeof(data_buff),"%d",modem_rssi);
                    //设置数据                             数据name              数据        数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "rssi", NULL, NULL, data_buff, strlen(data_buff), 1);

                    //上报文件(图片)                        文件name  详细文件路径名称    上传的是图片         数据      数据长度         打印错误日志
                    if (res == ESP_OK) res = gy_http_post_form_data_body(esp_client, "files",     "files",       "image/jpg", (char *)_jpg_buf, _jpg_buf_len, 1);

                    //停止form_data,填充数据完成
                    if (res == ESP_OK) res = gy_http_post_form_data_stop(esp_client, 1);

                    int http_status = 0;
                    if (res == ESP_OK) {
                        res = camera_network_perform(esp_client, config.url, &response, &http_status);
                    }
                    upload_success = res == ESP_OK && camera_upload_accept(&response, http_status, upload_client_id, config.url, &sleep_time_ok, &sleep_time_err);

                    if (upload_success)//http发送OK
                    {
                        ESP_LOGI(TAG, "Image upload accepted, HTTP %d", http_status);
                        ESP_ERROR_CHECK(esp_http_client_cleanup(esp_client));//清理
                        send_pending_config_receipt(body_buff,define_body_buff_len);

                        break;
                    }
                    else//发送失败
                    {
                        ESP_LOGE(TAG, "Upload attempt failed: %s, HTTP %d", esp_err_to_name(res), http_status);
                        ESP_ERROR_CHECK(esp_http_client_cleanup(esp_client));//清理
                        
                        /* Destroy the Wi-Fi HTTP client before changing network.
                           Re-sync and rebuild multipart on the next attempt. */
                        if (camera_network_is_wifi() && (res != ESP_OK || http_status == 0)) {
                            res = camera_network_fallback();
                            if (res == ESP_OK)
                                res = camera_network_upload_time(upload_time, sizeof(upload_time), 90000);
                            if (res != ESP_OK) {
                                ESP_LOGE(TAG, "4G fallback/time failed: %s; no upload without real time", esp_err_to_name(res));
                                break;
                            }
                            ESP_LOGI(TAG, "Retry upload over 4G with time=%s", upload_time);
                        }
                        errCnt++;
                        if (errCnt>=3)
                        {
                            // errCnt=0;
                            break;
                        }
                        vTaskDelay(pdMS_TO_TICKS(2000));//延时一会再次尝试
                    }
                }//把图片通过HTTP发送到服务器/////////////////////////////////////////////////////////////////////////////////

                
                /*释放图片内存*/
                if (fb->format != PIXFORMAT_JPEG)
                {
                    free(_jpg_buf);
                }
                camera_image_release(fb);fb=NULL;
                /*释放图片内存*/
                
                
                #if camera_power_down_enable
                    gpio_set_level(gpio_camera_power_pin, 1);//给SD卡和摄像头断电
                #endif


                sleep_time_gpio_wakeup((upload_success ? sleep_time_ok : sleep_time_err)*60,
                                       sleep_gpio_pin, sleep_gpio_wakeup_type);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}



/***4G初始化回调******************************************************************************************************************************************************************/
static void esp_event_handler_4g(void *arg, esp_event_base_t event_base,int32_t event_id, void *event_data)
{
    static char modem_timeout_cnt=0;
    if (event_base == MODEM_BOARD_EVENT)
    {
        on_modem_event_id = event_id;
        if (event_id == MODEM_EVENT_SIMCARD_DISCONN)//检测sim卡错误
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_SIMCARD_DISCONN...................11111111111111");
        }
        else if (event_id == MODEM_EVENT_SIMCARD_CONN)
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_SIMCARD_CONN......................222222222222222222222");
        }
        else if (event_id == MODEM_EVENT_DTE_DISCONN)//USB disconnected
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_DTE_DISCONN......................3333333333333333");
        }
        else if (event_id == MODEM_EVENT_DTE_CONN)//USB connected
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_DTE_CONN......................44444444444444");
        }
        else if (event_id == MODEM_EVENT_DTE_RESTART)//Hardware restart
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_DTE_RESTART......................55555555555");
        }
        else if (event_id == MODEM_EVENT_DTE_RESTART_DONE)//Hardware restart done
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_DTE_RESTART_DONE......................6666666666666666");
        }
        else if (event_id == MODEM_EVENT_NET_CONN)//Network connected
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_NET_CONN......................77777777777777");
            modem_timeout_cnt=0;
        }
        else if (event_id == MODEM_EVENT_NET_DISCONN)//Network disconnected
        {
            modem_timeout_cnt++;
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_NET_DISCONN:%d",modem_timeout_cnt);
            if (modem_timeout_cnt>=3)
            {
                modem_timeout_cnt=0;

                sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
            }
        }
        else if (event_id == MODEM_EVENT_WIFI_STA_CONN)
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_WIFI_STA_CONN......................999999999999999999");
        }
        else if (event_id == MODEM_EVENT_WIFI_STA_DISCONN)
        {
            ESP_LOGI(TAG, "on_modem_event MODEM_EVENT_WIFI_STA_DISCONN......................000000000000000");
        }
    }
}
/***4G初始化回调***/



/*OTA*************************************************************************************************************************************************************************/
#define ENABLE_OTA  0  //是否打开OTA功能 使用说明看这个: 基础例程- http OTA升级程序


#if ENABLE_OTA 

struct_ota_task_t struct_ota_task={0};

#define HASH_LEN 32
size_t ota_data_len=0;
char ota_callback(struct_ota_state ota_state, char code, char *data, size_t data_len)
{
    if(ota_state == enum_ota_start)
    {
        ota_data_len=0;
        ESP_LOGI(TAG, "ota_state == enum_ota_start");
    }
    else if(ota_state == enum_ota_err_http_read)//异常断开
    {
        ESP_LOGE(TAG, "ota_state == enum_ota_err_http_read");
    }
    else if(ota_state == enum_ota_firmware_version_same)//固件版本相同
    {
        return 0;//返回0:不下载;  返回1:下载
    }
    else if(ota_state == enum_ota_write)//正在循环下载和往flash写数据
    {//data:写数据; data_len:数据长度
        ota_data_len = ota_data_len + data_len;
        ESP_LOGI(TAG, "ota_data_len %d", ota_data_len);//打印已经写入的数据长度
    }
    return 0;
}


/*把此函数放到认为程序执行没有问题的地方执行一次*/
/*如果没有执行  esp_ota_mark_app_valid_cancel_rollback ,设备重启以后会回滚*/
void ota_check(void)
{
    esp_ota_img_states_t ota_state;
    if (gy_ota_get_state_run(&ota_state) == ESP_OK)//是运行的新程序
    {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY)//还没有设置验证的标志位
        {
            ESP_LOGI(TAG, "ota_state == ESP_OTA_IMG_PENDING_VERIFY");
            esp_ota_mark_app_valid_cancel_rollback(); //设置该固件可以用; 把固件状态改为已验证状态
            //esp_ota_mark_app_invalid_rollback_and_reboot();//设置该固件无效,程序里面会重启并执行回滚
        }
        else if (ota_state == ESP_OTA_IMG_VALID)//固件已验证
        {
            ESP_LOGI(TAG, "ota_state == ESP_OTA_IMG_VALID");
        }
        else if (ota_state == ESP_OTA_IMG_INVALID)//固件无效，可能回滚
        {
            ESP_LOGI(TAG, "ota_state == ESP_OTA_IMG_INVALID");
        }
    }
    else
    {
        ESP_LOGE(TAG, "audio_camera_ota_get_state_run");//无效/为空
    }
}


static void printf_sha256 (const uint8_t *image_hash, const char *label)
{
    char hash_print[HASH_LEN * 2 + 1];
    hash_print[HASH_LEN * 2] = 0;
    for (int i = 0; i < HASH_LEN; ++i) {
        sprintf(&hash_print[i * 2], "%02x", image_hash[i]);
    }
    ESP_LOGI(TAG, "%s: %s", label, hash_print);
}
/******************************************************************************************************************OTA*/
#endif



/*获取保存的参数*/
void nvs_init(void)
{
    int32_t int32_value=0;
    esp_err_t err = nvs_flash_init();

    /*打开*/     //操作的表格名字 //以读写模式打开
    err = nvs_open("storage", NVS_READWRITE, &my_nvs_handle);

    err = nvs_get_i32(my_nvs_handle, "sleep_time_ok", &int32_value);//休眠时间
    if (err==ESP_OK && int32_value>0 && int32_value<=10080)
    {
        sleep_time_ok = int32_value;
        ESP_LOGI(TAG, "sleep_time_ok=%lld",sleep_time_ok);
    }

    err = nvs_get_i32(my_nvs_handle, "sleep_time_err", &int32_value);//执行错误休眠时间
    if (err==ESP_OK && int32_value>0 && int32_value<=10080)
    {
        sleep_time_err = int32_value;
        ESP_LOGI(TAG, "sleep_time_err=%lld",sleep_time_err);
    }
    nvs_close(my_nvs_handle);
}



void demo_test(void)
{
    int errCnt=0;int okCnt=0;int err=0;

    nvs_init();

    //获取唤醒源
    esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
    switch(wakeup_reason)
    {
        case ESP_SLEEP_WAKEUP_EXT0 : ESP_LOGI(TAG, "ESP_SLEEP_WAKEUP_EXT0"); break;//外部中断0唤醒 RTC IO  GPIO0 - GPIO21
        case ESP_SLEEP_WAKEUP_EXT1 : ESP_LOGI(TAG, "ESP_SLEEP_WAKEUP_EXT1"); break;//外部中断1唤醒 RTC IO组合式
        case ESP_SLEEP_WAKEUP_TIMER : ESP_LOGI(TAG, "ESP_SLEEP_WAKEUP_TIMER"); break;//定时器唤醒
        case ESP_SLEEP_WAKEUP_TOUCHPAD : ESP_LOGI(TAG, "ESP_SLEEP_WAKEUP_TOUCHPAD"); break;//触摸引脚唤醒
        case ESP_SLEEP_WAKEUP_ULP : ESP_LOGI(TAG, "ESP_SLEEP_WAKEUP_ULP"); break;//ULP协处理器唤醒
        default : ESP_LOGI(TAG, "wakeup_reason:%d\n",wakeup_reason); break;
    }
    
    ESP_LOGI(TAG, "esp_reset_reason=%d",esp_reset_reason());//获取重启原因
    
    #if ENABLE_OTA 
    char version[32];
    uint8_t sha_256[HASH_LEN] = { 0 };

    gy_ota_get_sha256_table(sha_256);
    printf_sha256(sha_256, "SHA-256 for the partition table: ");

    gy_ota_get_sha256_boot(sha_256);
    printf_sha256(sha_256, "SHA-256 for bootloader: ");

    gy_ota_get_sha256_run(sha_256);
    printf_sha256(sha_256, "SHA-256 for current firmware: ");


    struct_ota_task.task_priority = 7;
    struct_ota_task.task_stack = 1024*12;
    struct_ota_task.http_client_config.url = "http://mnifdv.cn/ota/hardware/audioCamera/A1/audioCamera.bin";
    struct_ota_task.http_client_config.keep_alive_enable = true;
    struct_ota_task.ota_callback = ota_callback;
    struct_ota_task.http_client_config.buffer_size = 17*1024;

    gy_ota_get_version_running(version, 32);//获取当前运行的固件版本
    ESP_LOGI(TAG, "running firmware version: %s", version);
    #endif

    esp_err_t network_err = camera_network_start(esp_event_handler_4g, &camera_network_config);
    if (network_err != ESP_OK) {
        ESP_LOGE(TAG, "No network available: %s reason=%s", esp_err_to_name(network_err), camera_modem_last_error());
        sleep_time_gpio_wakeup(sleep_time_err*60, sleep_gpio_pin, sleep_gpio_wakeup_type);
        return;
    }

    #if ENABLE_OTA 
        gy_ota_task_create(&struct_ota_task);//执行OTA升级(在执行过程中下载失败会自动删除这个任务)
        while (struct_ota_task.runing==1)//如果程序处于执行更新, 不往下执行
        {
            vTaskDelay(pdMS_TO_TICKS(5000));
            ESP_LOGI(TAG, "ota....");
        }
    #endif
    
    //队列传输数据通用模板
    // HTTP responses are processed after the complete request.
    
    /* Network selection, SNTP/HTTP time and modem AT access are synchronous.
       Do not start background SNTP or auxiliary modem UART tasks here. */

    //摄像头采集图片,并发送到服务器
    xTaskCreate(&http_camera_task, "http_test_task", 1024*16, NULL, 10, &TaskHandle_http_camera_task);

    #if ENABLE_OTA 
        vTaskDelay(pdMS_TO_TICKS(5000));//这里的意思是,等待了5S程序没重启,认为程序没问题了;
        ota_check();/*把此函数放到认为程序执行没有问题的地方执行一次*/
    #endif
}


