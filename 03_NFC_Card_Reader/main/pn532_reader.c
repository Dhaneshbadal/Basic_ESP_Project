
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"

#include "pn532.h"
#include "pn532_reader.h"

static const char *TAG = "PN532_READER";

// SPI pins
#define PN532_SCK GPIO_NUM_18
#define PN532_MISO GPIO_NUM_19
#define PN532_MOSI GPIO_NUM_23
#define PN532_CS GPIO_NUM_5

// PN532 handles
static pn532_bus_t *pn532_bus = NULL;
static pn532_t *pn532 = NULL;

// Initialize PN532
esp_err_t pn532_reader_init(void)
{
    ESP_LOGI(TAG, "Initializing PN532...");

    // Initialize SPI communication
    pn532_bus = pn532_spi_init(
        SPI2_HOST,
        PN532_SCK,
        PN532_MISO,
        PN532_MOSI,
        PN532_CS,
        0);

    if (pn532_bus == NULL)
    {
        ESP_LOGE(TAG, "SPI initialization failed");
        return ESP_FAIL;
    }

    // Initialize PN532 device
    pn532 = pn532_init(
        pn532_bus,
        GPIO_NUM_NC,
        GPIO_NUM_NC);

    if (pn532 == NULL)
    {
        ESP_LOGE(TAG, "PN532 not detected");

        pn532_bus_destroy(pn532_bus);
        pn532_bus = NULL;

        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "PN532 initialized successfully");

    return ESP_OK;
}

// Read NFC card UID (1 to 16 bytes)
bool pn532_reader_read_uid(
    uint8_t uid[MAX_UID_LENGTH],
    uint8_t *uid_length)
{
    if (pn532 == NULL || uid == NULL || uid_length == NULL)
    {
        return false;
    }

    // Initialize output values
    memset(uid, 0, MAX_UID_LENGTH);
    *uid_length = 0;

    pn532_poll_status_t status;

    pn532_uids_array_t *cards =
        pn532_14443_get_all_uids_ex(pn532, &status);

    bool card_found = false;

    if (status == PN532_POLL_FOUND && cards != NULL)
    {

        for (uint8_t i = 0; i < cards->uids_count; i++)
        {

            pn532_uid_t *card = &cards->uids[i];

            // Validate actual UID length
            if (card->uid_length == 0 ||
                card->uid_length > MAX_UID_LENGTH)
            {

                ESP_LOGW(
                    TAG,
                    "Unsupported UID length: %u bytes",
                    card->uid_length);

                continue;
            }

            // Copy only actual UID bytes
            memcpy(
                uid,
                card->uid,
                card->uid_length);

            *uid_length = card->uid_length;

            ESP_LOGI(
                TAG,
                "Card detected. UID length: %u bytes",
                *uid_length);

            card_found = true;
            break;
        }
    }

    free(cards);

    // Finish UID-only polling cycle
    pn532_set_rf_off(pn532);

    return card_found;
}
