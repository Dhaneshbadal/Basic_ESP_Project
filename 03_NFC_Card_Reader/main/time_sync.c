
#include <stdio.h>
#include <time.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "time_sync.h"

static const char *TAG = "TIME_SYNC";

#define NTP_SERVER "pool.ntp.org"
#define VALID_TIME 1704067200

static bool time_ready = false;

esp_err_t time_sync_init(void)
{
    ESP_LOGI(TAG, "Starting NTP synchronization...");

    esp_sntp_config_t config =
        ESP_NETIF_SNTP_DEFAULT_CONFIG(NTP_SERVER);

    esp_err_t ret = esp_netif_sntp_init(&config);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "SNTP initialization failed: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Waiting for NTP time...");

    ret = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000));

    if (ret == ESP_OK)
    {
        time_t now;
        time(&now);

        if (now >= VALID_TIME)
        {
            time_ready = true;

            ESP_LOGI(TAG, "NTP synchronization successful");
            ESP_LOGI(TAG, "Unix timestamp: %lld",
                     (long long)now);

            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "NTP synchronization not completed");
    ESP_LOGW(TAG, "Will retry later");

    return ESP_FAIL;
}

bool time_sync_is_ready(void)
{
    time_t now;
    time(&now);

    return now >= VALID_TIME;
}

uint32_t time_sync_get_timestamp(void)
{
    if (!time_sync_is_ready())
    {
        return 0;
    }

    time_t now;
    time(&now);

    return (uint32_t)now;
}

void time_sync_print_time(void)
{
    if (!time_sync_is_ready())
    {
        ESP_LOGW(TAG, "Time is not synchronized");
        return;
    }

    time_t now;
    struct tm local_time;

    time(&now);

    setenv("TZ", "NPT-5:45", 1);
    tzset();

    localtime_r(&now, &local_time);

    char buffer[32];

    strftime(buffer, sizeof(buffer),
             "%Y-%m-%d %H:%M:%S", &local_time);

    ESP_LOGI(TAG, "Nepal Time: %s", buffer);
}
