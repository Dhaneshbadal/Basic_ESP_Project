#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "esp_log.h"
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

#include "http_client.h"

static const char *TAG = "HTTP_CLIENT";

// ==========================================
// SERVER CONFIGURATION
// ==========================================

#define API_URL "https://client.replsolutions.com.np/api/Client/AddPunchCards"

// #define API_URL "http://192.168.1.139:8000/api/attendance"

#define HTTP_TIMEOUT_MS 15000
#define RESPONSE_BUFFER_SIZE 512

// ==========================================
// HTTP CLIENT
// ==========================================

static esp_http_client_handle_t http_client = NULL;

// ==========================================
// 1. START HTTPS POST
// ==========================================

esp_err_t http_client_post_begin(size_t content_length)
{
    if (http_client != NULL)
    {
        http_client_disconnect();
    }

    esp_http_client_config_t config = {
        .url = API_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    http_client = esp_http_client_init(&config);

    if (http_client == NULL)
    {
        ESP_LOGE(TAG, "HTTP client initialization failed");
        return ESP_FAIL;
    }

    esp_http_client_set_header(
        http_client,
        "Content-Type",
        "application/json");

    esp_http_client_set_header(
        http_client,
        "Accept",
        "application/json");

    ESP_LOGI(TAG, "Opening HTTPS POST request");
    ESP_LOGI(TAG, "Endpoint: %s", API_URL);
    ESP_LOGI(TAG, "JSON body length: %u bytes",
             (unsigned int)content_length);

    // A known body length makes esp_http_client send Content-Length.
    esp_err_t err = esp_http_client_open(
        http_client,
        (int64_t)content_length);

    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTPS request open failed: %s",
                 esp_err_to_name(err));

        http_client_disconnect();
        return err;
    }

    ESP_LOGI(TAG, "HTTPS POST request opened");

    return ESP_OK;
}

// ==========================================
// 2. WRITE JSON BODY
// ==========================================

esp_err_t http_client_write(
    const void *data,
    size_t length)
{
    if (http_client == NULL || (data == NULL && length > 0))
    {
        return ESP_ERR_INVALID_STATE;
    }

    const uint8_t *buffer = (const uint8_t *)data;
    size_t total_written = 0;

    while (total_written < length)
    {
        size_t remaining = length - total_written;
        int write_length = (remaining > (size_t)INT_MAX)
                               ? INT_MAX
                               : (int)remaining;

        int written = esp_http_client_write(
            http_client,
            (const char *)(buffer + total_written),
            write_length);

        if (written < 0)
        {
            ESP_LOGE(TAG, "HTTPS body write failed");
            return ESP_FAIL;
        }

        if (written == 0)
        {
            ESP_LOGE(TAG, "HTTPS body write returned zero");
            return ESP_FAIL;
        }

        total_written += (size_t)written;
    }

    return ESP_OK;
}

// ==========================================
// 3. FINISH POST AND RECEIVE RESPONSE
// ==========================================

esp_err_t http_client_post_finish(void)
{
    if (http_client == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Waiting for API response");

    // Read response headers after the complete request body is written.
    (void)esp_http_client_fetch_headers(http_client);

    int status_code =
        esp_http_client_get_status_code(http_client);

    if (status_code <= 0)
    {
        ESP_LOGE(TAG, "No valid HTTP response status received");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "HTTP status code: %d", status_code);

    // Read the response body for diagnostics.
    char response_buffer[RESPONSE_BUFFER_SIZE] = {0};
    size_t total_received = 0;

    while (total_received < sizeof(response_buffer) - 1)
    {
        int received = esp_http_client_read(
            http_client,
            response_buffer + total_received,
            (int)(sizeof(response_buffer) - 1 - total_received));

        if (received < 0)
        {
            ESP_LOGE(TAG, "Failed to read API response body");
            return ESP_FAIL;
        }

        if (received == 0)
        {
            break;
        }

        total_received += (size_t)received;
    }

    response_buffer[total_received] = '\0';

    if (total_received > 0)
    {
        ESP_LOGI(TAG, "API response body: %s", response_buffer);
    }
    else
    {
        ESP_LOGI(TAG, "API response body is empty");
    }

    // Current provisional rule:
    // Any HTTP 2xx response is treated as an accepted upload.
    // Confirm the API's actual response schema before relying on
    // application-level success fields.
    if (status_code >= 200 && status_code < 300)
    {
        ESP_LOGI(TAG, "HTTP request returned a 2xx status");
        return ESP_OK;
    }

    ESP_LOGE(TAG, "HTTP request failed with status: %d",
             status_code);

    return ESP_FAIL;
}

// ==========================================
// 4. DISCONNECT
// ==========================================

void http_client_disconnect(void)
{
    if (http_client != NULL)
    {
        esp_http_client_close(http_client);
        esp_http_client_cleanup(http_client);

        http_client = NULL;

        ESP_LOGI(TAG, "HTTPS client closed");
    }
}
