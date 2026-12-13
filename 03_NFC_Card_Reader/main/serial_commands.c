
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "esp_log.h"
#include "esp_console.h"
#include "argtable3/argtable3.h"
#include "esp_wifi.h"

#include "serial_commands.h"
#include "storage.h"
#include "time_sync.h"

static const char *TAG = "SERIAL_CMD";

#define MAX_TEST_RECORDS 10000

// ==========================================
// CARD COMMAND
// ==========================================

static int card_command(int argc, char **argv)
{
    storage_lock();

    uint32_t count = storage_get_record_count();

    storage_unlock();

    printf("Total saved records: %lu\n",
           (unsigned long)count);

    return 0;
}

// ==========================================
// CLEAR COMMAND
// ==========================================

static int clear_command(int argc, char **argv)
{
    printf("Clearing attendance records...\n");

    storage_lock();

    esp_err_t ret = storage_clear();

    storage_unlock();

    if (ret == ESP_OK)
    {
        printf("All attendance records cleared.\n");
    }
    else
    {
        printf("Failed to clear attendance records.\n");

        ESP_LOGE(TAG,
                 "Clear operation failed: %s",
                 esp_err_to_name(ret));
    }

    return 0;
}

// ==========================================
// TEST COMMAND
// ==========================================

static int test_command(int argc, char **argv)
{
    if (argc != 3)
    {
        printf("Usage: TEST <number_of_records> <uid_length>\n");
        printf("Example: TEST 100 10\n");
        printf("Allowed UID length: 1 to %d bytes\n",
               MAX_UID_LENGTH);
        return 1;
    }

    // ======================================
    // 1. Validate number of records
    // ======================================

    char *endptr;

    unsigned long count = strtoul(argv[1], &endptr, 10);

    if (argv[1][0] == '\0' ||
        *endptr != '\0' ||
        count == 0 ||
        count > MAX_TEST_RECORDS)
    {
        printf("Invalid number!\n");
        printf("Allowed range: 1 to %d\n",
               MAX_TEST_RECORDS);
        return 1;
    }

    // ======================================
    // 2. Validate UID length
    // ======================================

    unsigned long input_length = strtoul(argv[2], &endptr, 10);

    if (argv[2][0] == '\0' ||
        *endptr != '\0' ||
        input_length < 1 ||
        input_length > MAX_UID_LENGTH)
    {
        printf("Invalid UID length!\n");
        printf("Allowed range: 1 to %d bytes\n",
               MAX_UID_LENGTH);
        return 1;
    }

    uint8_t uid_length = (uint8_t)input_length;

    // ======================================
    // 3. Check unique UID capacity
    // ======================================

    // A UID of N bytes can represent 256^N unique values.
    // For 1-byte UID, maximum unique values = 256.
    if (uid_length == 1 && count > 256)
    {
        printf("Cannot generate %lu unique UIDs with 1 byte.\n",
               count);
        return 1;
    }

    // ======================================
    // 4. Get current timestamp
    // ======================================

    uint32_t base_time = time_sync_get_timestamp();

    if (base_time == 0)
    {
        printf("Time is not synchronized.\n");
        printf("Please wait for NTP synchronization.\n");
        return 1;
    }

    printf("\nGenerating %lu test records...\n", count);
    printf("UID length: %u bytes\n", uid_length);

    uint32_t generated = 0;

    // ======================================
    // 5. Initialize UID
    // ======================================

    uint8_t uid[MAX_UID_LENGTH] = {0};

    // ======================================
    // 6. Lock storage
    // ======================================

    storage_lock();

    for (uint32_t i = 1; i <= count; i++)
    {
        // Save current UID and timestamp.
        uint32_t punch_time = base_time;

        esp_err_t ret = storage_append_record(
            uid,
            uid_length,
            punch_time);

        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG,
                     "Failed to save test record %lu",
                     (unsigned long)i);
            break;
        }

        generated++;

        // ==================================
        // 7. Increment UID for next record
        // ==================================

        for (int j = uid_length - 1; j >= 0; j--)
        {
            uid[j]++;

            // Stop when there is no carry.
            if (uid[j] != 0)
            {
                break;
            }
        }

        if (i % 100 == 0)
        {
            printf("Generated: %lu / %lu\n",
                   (unsigned long)i,
                   count);
        }
    }

    uint32_t total = storage_get_record_count();

    storage_unlock();

    // ======================================
    // 8. Display result
    // ======================================

    printf("\n========== TEST RESULT ==========\n");

    printf("Requested records: %lu\n", count);

    printf("Generated records: %lu\n",
           (unsigned long)generated);

    printf("UID length: %u bytes\n", uid_length);

    printf("Total saved records: %lu\n",
           (unsigned long)total);

    printf("=================================\n");

    return 0;
}

// ==========================================
// WIFI COMMAND
// ==========================================

static int cmd_wifi(int argc, char **argv)
{
    if (argc != 2)
    {
        printf("Usage: WIFI ON or WIFI OFF\n");
        return 1;
    }

    // Disconnect Wi-Fi
    if (strcmp(argv[1], "OFF") == 0)
    {
        esp_err_t err = esp_wifi_disconnect();

        if (err == ESP_OK)
        {
            printf("Wi-Fi disconnect requested.\n");
        }
        else
        {
            printf("Wi-Fi disconnect error: %s\n",
                   esp_err_to_name(err));
        }

        return 0;
    }

    // Reconnect Wi-Fi
    if (strcmp(argv[1], "ON") == 0)
    {
        esp_err_t err = esp_wifi_connect();

        if (err == ESP_OK)
        {
            printf("Wi-Fi reconnect requested.\n");
        }
        else
        {
            printf("Wi-Fi connect error: %s\n",
                   esp_err_to_name(err));
        }

        return 0;
    }

    printf("Invalid command. Use WIFI ON or WIFI OFF\n");

    return 1;
}

// ==========================================
// START SERIAL COMMANDS
// ==========================================

esp_err_t serial_commands_start(void)
{
    esp_console_repl_t *repl = NULL;

    esp_console_repl_config_t repl_config =
        ESP_CONSOLE_REPL_CONFIG_DEFAULT();

    repl_config.prompt = "ESP32>";

    esp_console_dev_uart_config_t uart_config =
        ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();

    esp_err_t ret = esp_console_new_repl_uart(
        &uart_config,
        &repl_config,
        &repl);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG,
                 "Console initialization failed: %s",
                 esp_err_to_name(ret));

        return ret;
    }

    // ======================================
    // CARD COMMAND
    // ======================================

    const esp_console_cmd_t card_cmd = {
        .command = "CARD",
        .help = "Show saved attendance record count",
        .func = &card_command,
    };

    ret = esp_console_cmd_register(&card_cmd);

    if (ret != ESP_OK)
    {
        return ret;
    }

    // ======================================
    // WIFI COMMAND
    // ======================================

    const esp_console_cmd_t wifi_cmd = {
        .command = "WIFI",
        .help = "Connect or disconnect Wi-Fi",
        .hint = "<ON|OFF>",
        .func = &cmd_wifi,
    };

    ret = esp_console_cmd_register(&wifi_cmd);

    if (ret != ESP_OK)
    {
        return ret;
    }

    // ======================================
    // CLEAR COMMAND
    // ======================================

    const esp_console_cmd_t clear_cmd = {
        .command = "CLEAR",
        .help = "Clear all attendance records",
        .func = &clear_command,
    };

    ret = esp_console_cmd_register(&clear_cmd);

    if (ret != ESP_OK)
    {
        return ret;
    }

    // ======================================
    // TEST COMMAND
    // ======================================

    const esp_console_cmd_t test_cmd = {
        .command = "TEST",
        .help = "Generate dummy attendance records. Usage: TEST <number>",
        .func = &test_command,
    };

    ret = esp_console_cmd_register(&test_cmd);

    if (ret != ESP_OK)
    {
        return ret;
    }

    // ======================================
    // START CONSOLE
    // ======================================

    ret = esp_console_start_repl(repl);

    if (ret == ESP_OK)
    {
        ESP_LOGI(TAG, "Serial command system started");
    }

    return ret;
}
