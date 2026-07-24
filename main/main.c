#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"

static const char *TAG = "ESP_ADV_HUB";

// State trackers
static bool s_wifi_sta_on = false;
static bool s_ap_on = false;
static bool s_bt_on = false;
static char s_bt_connected_name[64] = "None";

// Embedded HTML UI
extern const unsigned char index_html_start[] asm("_binary_index_html_start");
extern const unsigned char index_html_end[]   asm("_binary_index_html_end");

// --- NVS Storage ---
static void save_wifi_creds(const char *ssid, const char *pass) {
    nvs_handle_t handle;
    if (nvs_open("wifi_store", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_str(handle, "ssid", ssid);
        nvs_set_str(handle, "pass", pass);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static bool load_wifi_creds(char *ssid, char *pass) {
    nvs_handle_t handle;
    if (nvs_open("wifi_store", NVS_READONLY, &handle) != ESP_OK) return false;
    size_t ssid_len = 32, pass_len = 64;
    esp_err_t ssid_err = nvs_get_str(handle, "ssid", ssid, &ssid_len);
    esp_err_t pass_err = nvs_get_str(handle, "pass", pass, &pass_len);
    nvs_close(handle);
    return (ssid_err == ESP_OK && pass_err == ESP_OK);
}

// --- Wi-Fi Event Handler ---
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        s_wifi_sta_on = true;
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_sta_on = false;
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_wifi_sta_on = true;
    }
}

// --- Initialization ---
static void init_network_services(const char *ssid, const char *pass) {
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    // AP Config
    wifi_config_t ap_config = {
        .ap = {
            .ssid = "ESP32-Advanced-Hub",
            .password = "12345678",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK
        },
    };

    // STA Config
    wifi_config_t sta_config = {
        .sta = {
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    if (strlen(ssid) > 0) {
        strncpy((char *)sta_config.sta.ssid, ssid, 32);
        strncpy((char *)sta_config.sta.password, pass, 64);
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
    if (strlen(ssid) > 0) {
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_config));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    s_ap_on = true;
    s_wifi_sta_on = (strlen(ssid) > 0);
}

// --- HTTP Handlers ---
static esp_err_t root_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, (const char *)index_html_start, index_html_end - index_html_start);
    return ESP_OK;
}

static esp_err_t status_get_handler(httpd_req_t *req) {
    char json_buf[256];
    snprintf(json_buf, sizeof(json_buf), 
             "{\"wifi\":%s,\"ap\":%s,\"bt\":%s,\"bt_device\":\"%s\"}",
             s_wifi_sta_on ? "true" : "false",
             s_ap_on ? "true" : "false",
             s_bt_on ? "true" : "false",
             s_bt_connected_name);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t scan_wifi_handler(httpd_req_t *req) {
    wifi_scan_config_t scan_config = { .show_hidden = true };
    esp_wifi_scan_start(&scan_config, true);

    uint16_t ap_count = 10;
    wifi_ap_record_t ap_records[10];
    esp_wifi_scan_get_ap_records(&ap_count, ap_records);

    char json_res[1024] = "[";
    for (int i = 0; i < ap_count; i++) {
        char item[128];
        snprintf(item, sizeof(item), "{\"ssid\":\"%s\",\"rssi\":%d}%s", 
                 ap_records[i].ssid, ap_records[i].rssi, (i == ap_count - 1) ? "" : ",");
        strcat(json_res, item);
    }
    strcat(json_res, "]");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_res, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t scan_bt_handler(httpd_req_t *req) {
    const char *bt_json = "[{\"name\":\"Phone_Placeholder\",\"addr\":\"AA:BB:CC:DD:EE:FF\",\"rssi\":-55}]";
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, bt_json, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t wifi_post_handler(httpd_req_t *req) {
    char buf[256] = {0};
    int received = httpd_req_recv(req, buf, sizeof(buf)-1);
    if (received <= 0) return ESP_FAIL;

    char ssid[32] = {0}, pass[64] = {0};
    sscanf(buf, "{\"ssid\":\"%31[^\"]\",\"password\":\"%63[^\"]\"}", ssid, pass);

    if (strlen(ssid) > 0) {
        save_wifi_creds(ssid, pass);
        httpd_resp_send(req, "Wi-Fi saved & connecting. Rebooting...", HTTPD_RESP_USE_STRLEN);
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    } else {
        httpd_resp_send(req, "Invalid credentials.", HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

static esp_err_t control_post_handler(httpd_req_t *req) {
    char query[64] = {0};
    if (httpd_req_get_url_query_len(req) > 0) {
        httpd_req_get_url_query_str(req, query, sizeof(query));
        char target[16] = {0}, action[16] = {0};
        
        httpd_query_key_value(query, "target", target, sizeof(target));
        httpd_query_key_value(query, "action", action, sizeof(action));

        if (strcmp(target, "wifi") == 0) {
            if (strcmp(action, "on") == 0) {
                esp_wifi_connect();
                s_wifi_sta_on = true;
                httpd_resp_send(req, "Wi-Fi STA turned ON", HTTPD_RESP_USE_STRLEN);
            } else {
                esp_wifi_disconnect();
                s_wifi_sta_on = false;
                httpd_resp_send(req, "Wi-Fi STA turned OFF", HTTPD_RESP_USE_STRLEN);
            }
            return ESP_OK;
        } 
        else if (strcmp(target, "ap") == 0) {
            if (strcmp(action, "on") == 0) {
                esp_wifi_set_mode(WIFI_MODE_APSTA);
                s_ap_on = true;
                httpd_resp_send(req, "Hotspot (AP) turned ON", HTTPD_RESP_USE_STRLEN);
            } else {
                esp_wifi_set_mode(WIFI_MODE_STA);
                s_ap_on = false;
                httpd_resp_send(req, "Hotspot (AP) turned OFF", HTTPD_RESP_USE_STRLEN);
            }
            return ESP_OK;
        }
        else if (strcmp(target, "bt") == 0) {
            if (strcmp(action, "on") == 0) {
                if (!s_bt_on) {
                    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
                        esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
                        esp_bt_controller_init(&bt_cfg);
                    }
                    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
                        esp_bt_controller_enable(ESP_BT_MODE_BTDM);
                    }
                    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
                        esp_bluedroid_init();
                    }
                    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
                        esp_bluedroid_enable();
                    }
                    s_bt_on = true;
                    strcpy(s_bt_connected_name, "Ready / Unpaired");
                }
                httpd_resp_send(req, "Bluetooth turned ON", HTTPD_RESP_USE_STRLEN);
            } else {
                if (s_bt_on) {
                    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
                        esp_bluedroid_disable();
                    }
                    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) {
                        esp_bluedroid_deinit();
                    }
                    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
                        esp_bt_controller_disable();
                    }
                    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
                        esp_bt_controller_deinit();
                    }
                    s_bt_on = false;
                    strcpy(s_bt_connected_name, "None");
                }
                httpd_resp_send(req, "Bluetooth turned OFF", HTTPD_RESP_USE_STRLEN);
            }
            return ESP_OK;
        }
        else if (strcmp(target, "system") == 0 && strcmp(action, "reset") == 0) {
            httpd_resp_send(req, "Executing system reset...", HTTPD_RESP_USE_STRLEN);
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
    }
    httpd_resp_send(req, "Invalid action target", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t update_post_handler(httpd_req_t *req) {
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t update_handle = 0;
    
    if (esp_ota_begin(update_partition, OTA_SIZE_UNKNOWN, &update_handle) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA Begin Failed");
        return ESP_FAIL;
    }

    char *buffer = malloc(4096);
    int received;
    while ((received = httpd_req_recv(req, buffer, 4096)) > 0) {
        esp_ota_write(update_handle, buffer, received);
    }
    free(buffer);

    if (esp_ota_end(update_handle) != ESP_OK || esp_ota_set_boot_partition(update_partition) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA Finalization Failed");
        return ESP_FAIL;
    }

    httpd_resp_send(req, "Firmware update successful!", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

// --- URI Structures ---
static const httpd_uri_t root_uri = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
static const httpd_uri_t status_uri = { .uri = "/api/status", .method = HTTP_GET, .handler = status_get_handler };
static const httpd_uri_t scan_wifi_uri = { .uri = "/api/scan_wifi", .method = HTTP_GET, .handler = scan_wifi_handler };
static const httpd_uri_t scan_bt_uri = { .uri = "/api/scan_bt", .method = HTTP_GET, .handler = scan_bt_handler };
static const httpd_uri_t wifi_uri = { .uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_post_handler };
static const httpd_uri_t control_uri = { .uri = "/api/control", .method = HTTP_POST, .handler = control_post_handler };
static const httpd_uri_t update_uri = { .uri = "/api/update", .method = HTTP_POST, .handler = update_post_handler };

// --- Start Server ---
static void start_web_server(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_register_uri_handler(server, &root_uri);
        httpd_register_uri_handler(server, &status_uri);
        httpd_register_uri_handler(server, &scan_wifi_uri);
        httpd_register_uri_handler(server, &scan_bt_uri);
        httpd_register_uri_handler(server, &wifi_uri);
        httpd_register_uri_handler(server, &control_uri);
        httpd_register_uri_handler(server, &update_uri);
        
        ESP_LOGI(TAG, "All Web Server Endpoints Registered Successfully.");
    }
}

void app_main(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    char ssid[32] = {0}, pass[64] = {0};
    load_wifi_creds(ssid, pass);

    init_network_services(ssid, pass);
    start_web_server();
}
