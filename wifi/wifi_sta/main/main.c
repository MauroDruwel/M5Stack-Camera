#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "sdkconfig.h"
#include "esp_log.h"

#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_camera.h"
#include "esp_event_loop.h"
#include "esp_http_server.h"
#include "config.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#include "wifi_credentials.example.h"
#endif

static const char* TAG = "camera";
#define CAM_USE_WIFI
#define STREAM_PORT 81
#define SNAPSHOT_IDLE_BIT BIT0

#define PART_BOUNDARY "123456789000000000000987654321"
static const char* _STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char* _STREAM_PART =
    "\r\n--" PART_BOUNDARY "\r\n"
    "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static EventGroupHandle_t s_wifi_event_group;
static EventGroupHandle_t s_capture_events;
static SemaphoreHandle_t s_capture_lock;
static ip4_addr_t s_ip_addr;
const int CONNECTED_BIT = BIT0;
extern void led_brightness(int duty);
static camera_config_t camera_config = {
    .pin_reset = CAM_PIN_RESET,
    .pin_xclk = CAM_PIN_XCLK,
    .pin_sscb_sda = CAM_PIN_SIOD,
    .pin_sscb_scl = CAM_PIN_SIOC,

    .pin_d7 = CAM_PIN_D7,
    .pin_d6 = CAM_PIN_D6,
    .pin_d5 = CAM_PIN_D5,
    .pin_d4 = CAM_PIN_D4,
    .pin_d3 = CAM_PIN_D3,
    .pin_d2 = CAM_PIN_D2,
    .pin_d1 = CAM_PIN_D1,
    .pin_d0 = CAM_PIN_D0,
    .pin_vsync = CAM_PIN_VSYNC,
    .pin_href = CAM_PIN_HREF,
    .pin_pclk = CAM_PIN_PCLK,

    .xclk_freq_hz = CONFIG_M5CAM_XCLK_MHZ * 1000000,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,

    .pixel_format = PIXFORMAT_JPEG,
#if CONFIG_M5CAM_UXGA
    .frame_size = FRAMESIZE_UXGA,
#else
    .frame_size = FRAMESIZE_SVGA,
#endif
    .jpeg_quality = CONFIG_M5CAM_JPEG_QUALITY,
    .fb_count = CONFIG_M5CAM_FRAME_BUFFERS,
};

static void wifi_init_softap();
static esp_err_t http_server_init();

void app_main()
{
    esp_log_level_set("wifi", ESP_LOG_INFO);
    ESP_LOGI(TAG, "Profile: %d MHz XCLK, %d MHz CPU, %u JPEG buffers, quality %d",
             CONFIG_M5CAM_XCLK_MHZ, CONFIG_ESP32_DEFAULT_CPU_FREQ_MHZ,
             (unsigned)camera_config.fb_count, camera_config.jpeg_quality);
    
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_ERROR_CHECK( nvs_flash_erase() );
        ESP_ERROR_CHECK( nvs_flash_init() );
    }

    err = esp_camera_init(&camera_config);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera Init Failed");
        for(;;) {
            vTaskDelay(10);
        }
    } else {
        led_brightness(20);
    }

#ifdef FISH_EYE_CAM
    // flip img, other cam setting view sensor.h
    sensor_t *s = esp_camera_sensor_get();
    s->set_vflip(s, 1);
    s->set_hmirror(s, 1);
#endif

#ifdef CAM_USE_WIFI
    wifi_init_softap();

    vTaskDelay(100 / portTICK_PERIOD_MS);
    ESP_ERROR_CHECK(http_server_init());
#endif
}

#ifdef CAM_USE_WIFI

static camera_fb_t *capture_frame(void)
{
    xSemaphoreTake(s_capture_lock, portMAX_DELAY);
    camera_fb_t *frame = esp_camera_fb_get();
    xSemaphoreGive(s_capture_lock);
    return frame;
}

static esp_err_t send_snapshot(httpd_req_t *req){
    camera_fb_t * fb = NULL;
    esp_err_t res = ESP_OK;
    size_t fb_len = 0;
    int64_t fr_start = esp_timer_get_time();

    fb = capture_frame();
    if (!fb) {
        ESP_LOGE(TAG, "Camera capture failed");
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    res = httpd_resp_set_type(req, "image/jpeg");
    if(res == ESP_OK){
        res = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    }
    if(res == ESP_OK){
        res = httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    }

    if(res == ESP_OK){
        fb_len = fb->len;
        res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
    }
    esp_camera_fb_return(fb);
    int64_t fr_end = esp_timer_get_time();
    ESP_LOGI(TAG, "JPG: %uKB %ums", (uint32_t)(fb_len/1024), (uint32_t)((fr_end - fr_start)/1000));
    return res;
}

static esp_err_t jpg_httpd_handler(httpd_req_t *req)
{
    xEventGroupClearBits(s_capture_events, SNAPSHOT_IDLE_BIT);
    esp_err_t result = send_snapshot(req);
    xEventGroupSetBits(s_capture_events, SNAPSHOT_IDLE_BIT);
    return result;
}

esp_err_t jpg_stream_httpd_handler(httpd_req_t *req){
    camera_fb_t * fb = NULL;
    esp_err_t res = ESP_OK;
    size_t _jpg_buf_len;
    uint8_t * _jpg_buf;
    char part_buf[96];

    res = httpd_resp_set_type(req, _STREAM_CONTENT_TYPE);
    if(res == ESP_OK){
        res = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    }
    if(res != ESP_OK){
        return res;
    }

    while(true){
        xEventGroupWaitBits(s_capture_events, SNAPSHOT_IDLE_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
        fb = capture_frame();
        if (!fb) {
            ESP_LOGE(TAG, "Camera capture failed");
            res = ESP_FAIL;
            break;
        } else {
            if(fb->format != PIXFORMAT_JPEG){
                bool jpeg_converted = frame2jpg(fb, 80, &_jpg_buf, &_jpg_buf_len);
                if(!jpeg_converted){
                    ESP_LOGE(TAG, "JPEG compression failed");
                    esp_camera_fb_return(fb);
                    res = ESP_FAIL;
                    break;
                }
            } else {
                _jpg_buf_len = fb->len;
                _jpg_buf = fb->buf;
            }
        }
        if(res == ESP_OK){
            int header_len = snprintf(part_buf, sizeof(part_buf), _STREAM_PART,
                                      (unsigned)_jpg_buf_len);
            if (header_len < 0 || (size_t)header_len >= sizeof(part_buf)) {
                res = ESP_FAIL;
            } else {
                res = httpd_resp_send_chunk(req, part_buf, header_len);
            }
        }
        if(res == ESP_OK){
            res = httpd_resp_send_chunk(req, (const char *)_jpg_buf, _jpg_buf_len);
        }
        if(fb->format != PIXFORMAT_JPEG){
            free(_jpg_buf);
        }
        esp_camera_fb_return(fb);
        if(res != ESP_OK){
            break;
        }
    }
    return res;
}

static esp_err_t redirect_to_stream(httpd_req_t *req)
{
    char address[16];
    char location[32];
    ip4addr_ntoa_r(&s_ip_addr, address, sizeof(address));
    snprintf(location, sizeof(location), "http://%s:%d/", address, STREAM_PORT);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t http_server_init(){
    httpd_handle_t snapshot_server = NULL;
    httpd_handle_t stream_server = NULL;
    httpd_uri_t jpeg_uri = {
        .uri = "/jpg",
        .method = HTTP_GET,
        .handler = jpg_httpd_handler,
        .user_ctx = NULL
    };

    httpd_uri_t stream_redirect_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = redirect_to_stream,
        .user_ctx = NULL
    };

    httpd_uri_t jpeg_stream_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = jpg_stream_httpd_handler,
        .user_ctx = NULL
    };
    httpd_uri_t capture_uri = jpeg_uri;
    capture_uri.uri = "/capture";
    httpd_uri_t stream_uri = jpeg_stream_uri;
    stream_uri.uri = "/stream";

    s_capture_lock = xSemaphoreCreateMutex();
    s_capture_events = xEventGroupCreate();
    if (s_capture_lock == NULL || s_capture_events == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xEventGroupSetBits(s_capture_events, SNAPSHOT_IDLE_BIT);

    // A long-running MJPEG request occupies the server task that handles it.
    // Run snapshots independently and give them priority when taking a frame.
    httpd_config_t snapshot_options = HTTPD_DEFAULT_CONFIG();
    snapshot_options.max_open_sockets = 2;
    snapshot_options.task_priority++;
#if CONFIG_CAMERA_CORE0 && CONFIG_ESP32_WIFI_TASK_PINNED_TO_CORE_1
    snapshot_options.core_id = 1;
#endif
    ESP_ERROR_CHECK(httpd_start(&snapshot_server, &snapshot_options));
    ESP_ERROR_CHECK(httpd_register_uri_handler(snapshot_server, &jpeg_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(snapshot_server, &capture_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(snapshot_server, &stream_redirect_uri));

    httpd_config_t stream_options = HTTPD_DEFAULT_CONFIG();
    stream_options.max_open_sockets = 2;
    stream_options.server_port = STREAM_PORT;
    stream_options.ctrl_port++;
#if CONFIG_CAMERA_CORE0 && CONFIG_ESP32_WIFI_TASK_PINNED_TO_CORE_1
    stream_options.core_id = 1;
#endif
    ESP_ERROR_CHECK(httpd_start(&stream_server, &stream_options));
    ESP_ERROR_CHECK(httpd_register_uri_handler(stream_server, &jpeg_stream_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(stream_server, &stream_uri));

    return ESP_OK;
}

static esp_err_t event_handler(void* ctx, system_event_t* event) 
{
  switch (event->event_id) {
    case SYSTEM_EVENT_STA_START:
      esp_wifi_connect();
      break;
    case SYSTEM_EVENT_STA_GOT_IP:
      ESP_LOGI(TAG, "got ip:%s", ip4addr_ntoa(&event->event_info.got_ip.ip_info.ip));
      s_ip_addr = event->event_info.got_ip.ip_info.ip;
      xEventGroupSetBits(s_wifi_event_group, CONNECTED_BIT);
      break;
    case SYSTEM_EVENT_AP_STACONNECTED:
      ESP_LOGI(TAG, "station:" MACSTR " join, AID=%d", MAC2STR(event->event_info.sta_connected.mac),
               event->event_info.sta_connected.aid);
      xEventGroupSetBits(s_wifi_event_group, CONNECTED_BIT);
      break;
    case SYSTEM_EVENT_AP_STADISCONNECTED:
      ESP_LOGI(TAG, "station:" MACSTR "leave, AID=%d", MAC2STR(event->event_info.sta_disconnected.mac),
               event->event_info.sta_disconnected.aid);
      xEventGroupClearBits(s_wifi_event_group, CONNECTED_BIT);
      break;
    case SYSTEM_EVENT_STA_DISCONNECTED:
      esp_wifi_connect();
      xEventGroupClearBits(s_wifi_event_group, CONNECTED_BIT);
      break;
    default:
      break;
  }
  return ESP_OK;
}

static void wifi_init_softap() 
{
  s_wifi_event_group = xEventGroupCreate();

  tcpip_adapter_init();
  ESP_ERROR_CHECK(esp_event_loop_init(event_handler, NULL));

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

  wifi_config_t wifi_config = {
      .sta = {
           .ssid = ESP_WIFI_SSID,
           .password = ESP_WIFI_PASS
      },
  };
  ESP_LOGI(TAG, "Setting WiFi configuration SSID %s...", wifi_config.sta.ssid);
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(ESP_IF_WIFI_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());
}

#endif
