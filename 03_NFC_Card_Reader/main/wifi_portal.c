
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_err.h"

#include "nvs_flash.h"
#include "nvs.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "wifi_portal.h"

// =====================================================
// GLOBAL VARIABLES
// =====================================================

static const char *TAG = "WIFI_PORTAL";

static httpd_handle_t server = NULL;

static uint32_t reconnect_attempts = 0;

static bool sta_configured = false;

static volatile bool wifi_connected = false;

// WiFi configuration synchronization
static SemaphoreHandle_t wifi_config_mutex = NULL;

// Prevent automatic reconnect during reconfiguration
static volatile bool sta_reconfiguring = false;

// Configuration retry settings
#define WIFI_CONFIG_RETRY_COUNT 50
#define WIFI_CONFIG_RETRY_DELAY_MS 100

// =====================================================
// FUNCTION PROTOTYPES
// =====================================================

static esp_err_t initialize_nvs(void);

static esp_err_t save_wifi_credentials(
    const char *ssid,
    const char *password);

static esp_err_t load_wifi_credentials(
    char *ssid,
    size_t ssid_size,
    char *password,
    size_t password_size);

static esp_err_t connect_saved_wifi(void);

static esp_err_t start_web_server(void);

static esp_err_t root_handler(httpd_req_t *req);

static esp_err_t connect_post_handler(httpd_req_t *req);

static void wifi_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data);

static int hex_to_int(char c);

static bool url_decode(
    const char *src,
    char *dest,
    size_t dest_size);

static bool get_form_value(
    const char *data,
    const char *key,
    char *output,
    size_t output_size);

// =====================================================
// 1. INITIALIZE NVS
// =====================================================

static esp_err_t initialize_nvs(void)
{
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGW(TAG, "NVS needs to be erased");

        err = nvs_flash_erase();

        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "NVS erase failed: %s",
                     esp_err_to_name(err));
            return err;
        }

        err = nvs_flash_init();
    }

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "NVS initialization failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "NVS initialized successfully");

    return ESP_OK;
}

// =====================================================
// 2. SAVE WIFI CREDENTIALS TO NVS
// =====================================================

static esp_err_t save_wifi_credentials(
    const char *ssid,
    const char *password)
{
    nvs_handle_t nvs_handle;

    esp_err_t err = nvs_open(
        "wifi_config",
        NVS_READWRITE,
        &nvs_handle);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "NVS open failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(
        nvs_handle,
        "ssid",
        ssid);

    if (err == ESP_OK)
    {
        err = nvs_set_str(
            nvs_handle,
            "password",
            password);
    }

    if (err == ESP_OK)
    {
        err = nvs_commit(nvs_handle);
    }

    nvs_close(nvs_handle);

    if (err == ESP_OK)
    {
        ESP_LOGI(TAG, "WiFi credentials saved to NVS");
    }
    else
    {
        ESP_LOGE(TAG, "Failed to save credentials: %s",
                 esp_err_to_name(err));
    }

    return err;
}

// =====================================================
// 3. LOAD WIFI CREDENTIALS FROM NVS
// =====================================================

static esp_err_t load_wifi_credentials(
    char *ssid,
    size_t ssid_size,
    char *password,
    size_t password_size)
{
    nvs_handle_t nvs_handle;

    esp_err_t err = nvs_open(
        "wifi_config",
        NVS_READONLY,
        &nvs_handle);

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "No saved WiFi credentials found");
        return err;
    }

    err = nvs_get_str(
        nvs_handle,
        "ssid",
        ssid,
        &ssid_size);

    if (err == ESP_OK)
    {
        err = nvs_get_str(
            nvs_handle,
            "password",
            password,
            &password_size);
    }

    nvs_close(nvs_handle);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to load credentials: %s",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Saved WiFi credentials loaded");
    ESP_LOGI(TAG, "SSID: %s", ssid);

    return ESP_OK;
}

// =====================================================
// 4. HEX CHARACTER TO INTEGER
// =====================================================

static int hex_to_int(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';

    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;

    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;

    return -1;
}

// =====================================================
// 5. URL DECODE FUNCTION
// =====================================================

static bool url_decode(
    const char *src,
    char *dest,
    size_t dest_size)
{
    if (dest_size == 0)
    {
        return false;
    }

    size_t i = 0;
    size_t j = 0;

    while (src[i] != '\0')
    {
        if (j >= dest_size - 1)
        {
            dest[j] = '\0';
            return false;
        }

        if (src[i] == '+')
        {
            dest[j++] = ' ';
            i++;
        }
        else if (src[i] == '%' &&
                 src[i + 1] != '\0' &&
                 src[i + 2] != '\0')
        {
            int high = hex_to_int(src[i + 1]);
            int low = hex_to_int(src[i + 2]);

            if (high >= 0 && low >= 0)
            {
                dest[j++] = (char)((high << 4) | low);
                i += 3;
            }
            else
            {
                dest[j++] = src[i++];
            }
        }
        else
        {
            dest[j++] = src[i++];
        }
    }

    dest[j] = '\0';

    return true;
}

// =====================================================
// 6. EXTRACT VALUE FROM FORM DATA
// =====================================================

static bool get_form_value(
    const char *data,
    const char *key,
    char *output,
    size_t output_size)
{
    if (output_size == 0)
    {
        return false;
    }

    char search_key[40];

    snprintf(
        search_key,
        sizeof(search_key),
        "%s=",
        key);

    const char *start = strstr(data, search_key);

    if (start == NULL)
    {
        return false;
    }

    start += strlen(search_key);

    const char *end = strchr(start, '&');

    size_t length = (end != NULL)
                        ? (size_t)(end - start)
                        : strlen(start);

    char encoded[256];

    if (length >= sizeof(encoded))
    {
        return false;
    }

    memcpy(encoded, start, length);
    encoded[length] = '\0';

    return url_decode(
        encoded,
        output,
        output_size);
}

// =====================================================
// 7. BROWSER ROOT PAGE
// =====================================================

static esp_err_t root_handler(httpd_req_t *req)
{
    static const char *HTML_PAGE =
        "<!DOCTYPE html>"
        "<html>"
        "<head>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>ESP32 WiFi Setup</title>"
        "</head>"

        "<body style='font-family:Arial;padding:20px;'>"

        "<h2>ESP32 WiFi Setup</h2>"
        "<p>Connect ESP32 to your WiFi network.</p>"

        "<form action='/connect' method='POST'>"

        "<label>WiFi Name (SSID)</label><br>"
        "<input type='text' name='ssid' required "
        "style='width:100%;padding:10px;'><br><br>"

        "<label>WiFi Password</label><br>"
        "<input type='password' name='password' "
        "style='width:100%;padding:10px;'><br><br>"

        "<button type='submit' "
        "style='padding:12px;width:100%;'>"
        "Save & Connect"
        "</button>"

        "</form>"
        "</body>"
        "</html>";

    httpd_resp_set_type(req, "text/html");

    return httpd_resp_send(
        req,
        HTML_PAGE,
        HTTPD_RESP_USE_STRLEN);
}

// =====================================================
// 8. HANDLE WIFI CREDENTIALS FROM BROWSER
// =====================================================

static esp_err_t connect_post_handler(httpd_req_t *req)
{
    char content[384] = {0};

    int total_len = req->content_len;

    if (total_len <= 0 ||
        total_len >= sizeof(content))
    {
        httpd_resp_send_err(
            req,
            HTTPD_400_BAD_REQUEST,
            "Invalid request");

        return ESP_FAIL;
    }

    // Receive complete HTTP request body
    int received = 0;

    while (received < total_len)
    {
        int ret = httpd_req_recv(
            req,
            content + received,
            total_len - received);

        if (ret <= 0)
        {
            httpd_resp_send_err(
                req,
                HTTPD_400_BAD_REQUEST,
                "Incomplete request");

            return ESP_FAIL;
        }

        received += ret;
    }

    content[received] = '\0';

    char ssid[33] = {0};
    char password[65] = {0};

    bool ssid_ok = get_form_value(
        content,
        "ssid",
        ssid,
        sizeof(ssid));

    bool password_ok = get_form_value(
        content,
        "password",
        password,
        sizeof(password));

    if (!ssid_ok ||
        !password_ok ||
        strlen(ssid) == 0)
    {
        httpd_resp_send_err(
            req,
            HTTPD_400_BAD_REQUEST,
            "Invalid WiFi credentials");

        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "WiFi form data received");
    ESP_LOGI(TAG, "SSID: %s", ssid);
    ESP_LOGI(TAG, "Password received successfully");

    // Save credentials
    esp_err_t err = save_wifi_credentials(
        ssid,
        password);

    if (err != ESP_OK)
    {
        httpd_resp_send_err(
            req,
            HTTPD_500_INTERNAL_SERVER_ERROR,
            "Failed to save credentials");

        return ESP_FAIL;
    }

    // Send browser response before starting WiFi connection
    httpd_resp_set_type(req, "text/html");

    const char *response =
        "<html><body>"
        "<h2>WiFi Details Received!</h2>"
        "<p>Credentials saved successfully.</p>"
        "<p>ESP32 is trying to connect.</p>"
        "</body></html>";

    err = httpd_resp_send(
        req,
        response,
        HTTPD_RESP_USE_STRLEN);

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "Could not send browser response: %s",
                 esp_err_to_name(err));
    }

    // Connect using newly saved credentials
    err = connect_saved_wifi();

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Could not start WiFi connection: %s",
                 esp_err_to_name(err));
    }

    return ESP_OK;
}

// =====================================================
// 9. START HTTP SERVER
// =====================================================

static esp_err_t start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.stack_size = 8192;

    esp_err_t err = httpd_start(
        &server,
        &config);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTP server start failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_handler,
        .user_ctx = NULL};

    httpd_uri_t connect_uri = {
        .uri = "/connect",
        .method = HTTP_POST,
        .handler = connect_post_handler,
        .user_ctx = NULL};

    err = httpd_register_uri_handler(
        server,
        &root_uri);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Root URI registration failed");
        return err;
    }

    err = httpd_register_uri_handler(
        server,
        &connect_uri);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Connect URI registration failed");
        return err;
    }

    ESP_LOGI(TAG, "HTTP server started");

    return ESP_OK;
}

// =====================================================
// 10. WIFI EVENT HANDLER
// =====================================================

static void wifi_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data)
{
    // Station started
    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_START)
    {
        ESP_LOGI(TAG, "WiFi Station started");
    }

    // Station disconnected
    else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED)
    {
        wifi_connected = false;

        wifi_event_sta_disconnected_t *event =
            (wifi_event_sta_disconnected_t *)event_data;

        ESP_LOGW(TAG, "WiFi disconnected. Reason: %d",
                 event->reason);

        // Do not reconnect during reconfiguration
        if (sta_reconfiguring)
        {
            ESP_LOGI(TAG,
                     "WiFi reconfiguration in progress. "
                     "Skipping reconnect.");

            return;
        }

        if (!sta_configured)
        {
            ESP_LOGW(TAG, "No WiFi credentials configured");
            return;
        }

        reconnect_attempts++;

        ESP_LOGI(TAG, "Reconnect Attempt: %lu",
                 (unsigned long)reconnect_attempts);

        ESP_LOGI(TAG, "Trying to reconnect...");

        esp_err_t err = esp_wifi_connect();

        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "Reconnect request failed: %s",
                     esp_err_to_name(err));
        }
    }

    // Station received IP address
    else if (event_base == IP_EVENT &&
             event_id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *event =
            (ip_event_got_ip_t *)event_data;

        wifi_connected = true;

        reconnect_attempts = 0;

        ESP_LOGI(TAG, "WiFi Connected Successfully!");

        ESP_LOGI(TAG, "IP Address: " IPSTR,
                 IP2STR(&event->ip_info.ip));

        ESP_LOGI(TAG, "Reconnect counter reset");
    }
}

// =====================================================
// 11. CONNECT USING SAVED WIFI CREDENTIALS
// =====================================================

static esp_err_t connect_saved_wifi(void)
{
    esp_err_t err = ESP_OK;

    char ssid[33] = {0};
    char password[65] = {0};

    if (wifi_config_mutex == NULL)
    {
        ESP_LOGE(TAG, "WiFi mutex not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    // Lock configuration operation
    if (xSemaphoreTake(
            wifi_config_mutex,
            portMAX_DELAY) != pdTRUE)
    {
        return ESP_FAIL;
    }

    // Load credentials from NVS
    err = load_wifi_credentials(
        ssid,
        sizeof(ssid),
        password,
        sizeof(password));

    if (err != ESP_OK)
    {
        sta_configured = false;

        ESP_LOGW(TAG, "Cannot connect: credentials unavailable");

        goto cleanup;
    }

    // Prepare station configuration
    wifi_config_t wifi_config = {0};

    memcpy(
        wifi_config.sta.ssid,
        ssid,
        strlen(ssid));

    memcpy(
        wifi_config.sta.password,
        password,
        strlen(password));

    // Keep AP + Station mode
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Setting WiFi mode failed: %s",
                 esp_err_to_name(err));

        goto cleanup;
    }

    // Prevent automatic reconnect during reconfiguration
    sta_reconfiguring = true;

    ESP_LOGI(TAG, "Stopping previous STA connection...");

    // Request disconnect from current/connecting network
    err = esp_wifi_disconnect();

    if (err == ESP_OK)
    {
        ESP_LOGI(TAG, "Disconnect request accepted");
    }
    else if (err == ESP_ERR_WIFI_NOT_CONNECT)
    {
        ESP_LOGI(TAG, "STA is already disconnected");
        err = ESP_OK;
    }
    else
    {
        ESP_LOGE(TAG, "WiFi disconnect request failed: %s",
                 esp_err_to_name(err));

        goto cleanup;
    }

    // -------------------------------------------------
    // APPLY NEW CONFIGURATION WITH RETRIES
    // -------------------------------------------------

    ESP_LOGI(TAG, "Applying new WiFi configuration...");

    bool config_applied = false;

    for (int attempt = 1;
         attempt <= WIFI_CONFIG_RETRY_COUNT;
         attempt++)
    {
        err = esp_wifi_set_config(
            WIFI_IF_STA,
            &wifi_config);

        if (err == ESP_OK)
        {
            config_applied = true;

            ESP_LOGI(TAG,
                     "New WiFi configuration applied successfully");

            break;
        }

        // STA may still be transitioning between states
        if (err == ESP_ERR_WIFI_STATE)
        {
            ESP_LOGW(TAG,
                     "WiFi is still changing state. Retry %d/%d",
                     attempt,
                     WIFI_CONFIG_RETRY_COUNT);

            vTaskDelay(
                pdMS_TO_TICKS(WIFI_CONFIG_RETRY_DELAY_MS));

            continue;
        }

        // Other errors should not be retried
        ESP_LOGE(TAG,
                 "WiFi configuration failed: %s",
                 esp_err_to_name(err));

        goto cleanup;
    }

    // Configuration was not applied within retry period
    if (!config_applied)
    {
        ESP_LOGE(TAG,
                 "Could not apply WiFi configuration after retries");

        err = ESP_ERR_TIMEOUT;

        goto cleanup;
    }

    // -------------------------------------------------
    // START CONNECTION USING NEW CONFIGURATION
    // -------------------------------------------------

    sta_configured = true;

    reconnect_attempts = 0;

    wifi_connected = false;

    ESP_LOGI(TAG, "Connecting to WiFi: %s", ssid);

    // Allow normal reconnect handling
    sta_reconfiguring = false;

    err = esp_wifi_connect();

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "WiFi connection request failed: %s",
                 esp_err_to_name(err));

        goto cleanup;
    }

    ESP_LOGI(TAG, "WiFi connection request started");

cleanup:

    if (err != ESP_OK)
    {
        sta_reconfiguring = false;
    }

    xSemaphoreGive(wifi_config_mutex);

    return err;
}

// =====================================================
// 12. MAIN WIFI PORTAL INITIALIZATION
// =====================================================

esp_err_t wifi_portal_start(void)
{
    ESP_LOGI(TAG, "Starting WiFi portal...");

    // Initialize NVS
    ESP_ERROR_CHECK(initialize_nvs());

    // Initialize network interface
    ESP_ERROR_CHECK(esp_netif_init());

    // Create synchronization object
    wifi_config_mutex = xSemaphoreCreateMutex();

    if (wifi_config_mutex == NULL)
    {
        ESP_LOGE(TAG, "WiFi mutex creation failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "WiFi synchronization initialized");

    // Create default event loop
    esp_err_t err = esp_event_loop_create_default();

    if (err == ESP_OK)
    {
        ESP_LOGI(TAG, "Default event loop created");
    }
    else if (err == ESP_ERR_INVALID_STATE)
    {
        ESP_LOGI(TAG, "Default event loop already exists");
    }
    else
    {
        ESP_ERROR_CHECK(err);
    }

    // Register WiFi event handler
    ESP_ERROR_CHECK(
        esp_event_handler_register(
            WIFI_EVENT,
            ESP_EVENT_ANY_ID,
            &wifi_event_handler,
            NULL));

    // Register IP event handler
    ESP_ERROR_CHECK(
        esp_event_handler_register(
            IP_EVENT,
            IP_EVENT_STA_GOT_IP,
            &wifi_event_handler,
            NULL));

    // Create AP and STA network interfaces
    esp_netif_create_default_wifi_ap();

    esp_netif_create_default_wifi_sta();

    // Initialize WiFi driver
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // Configure Access Point
    wifi_config_t wifi_config = {
        .ap = {
            .ssid = "ESP32_Setup",
            .ssid_len = 0,
            .channel = 1,
            .password = "12345678",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK}};

    // Enable AP + Station mode
    ESP_ERROR_CHECK(
        esp_wifi_set_mode(WIFI_MODE_APSTA));

    // Configure AP
    ESP_ERROR_CHECK(
        esp_wifi_set_config(
            WIFI_IF_AP,
            &wifi_config));

    // Start WiFi
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi Access Point started");
    ESP_LOGI(TAG, "SSID: ESP32_Setup");
    ESP_LOGI(TAG, "Password: 12345678");
    ESP_LOGI(TAG, "IP Address: 192.168.4.1");

    // Start HTTP server
    ESP_ERROR_CHECK(start_web_server());

    // Connect using previously saved credentials
    err = connect_saved_wifi();

    if (err != ESP_OK)
    {
        ESP_LOGW(TAG,
                 "Initial saved WiFi connection could not start: %s",
                 esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "WiFi portal initialization complete");

    return ESP_OK;
}

// =====================================================
// 13. CHECK WIFI CONNECTION STATUS
// =====================================================

bool wifi_portal_is_connected(void)
{
    return wifi_connected;
}
