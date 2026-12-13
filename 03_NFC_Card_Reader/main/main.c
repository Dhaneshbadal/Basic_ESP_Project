#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <time.h>

#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_err.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "wifi_portal.h"
#include "pn532_reader.h"
#include "storage.h"
#include "time_sync.h"
#include "serial_commands.h"
#include "http_client.h"

// ==========================================
// TAG
// ==========================================

static const char *TAG = "MAIN";

// ==========================================
// CONFIGURATION
// ==========================================

#define INACTIVITY_TIMEOUT_MS 5000

#define RECORDS_PER_CHUNK 12
#define JSON_BUFFER_SIZE 192

#define NFC_TASK_STACK_SIZE 4096
#define UPLOAD_TASK_STACK_SIZE 8192

#define NFC_TASK_PRIORITY 5
#define UPLOAD_TASK_PRIORITY 4

#define DEVICE_ID "demo7"
#define DEVICE_LATITUDE 27.66
#define DEVICE_LONGITUDE 85.36

#define JSON_PREFIX "{\"deviceIdentifier\":\"" DEVICE_ID "\",\"punchCards\":["
#define JSON_SUFFIX "]}"

// ==========================================
// SHARED VARIABLES
// ==========================================

static TickType_t last_scan_tick = 0;
static bool have_scan = false;

// ==========================================
// UID TO HEX STRING
// ==========================================

static bool uid_to_hex_string(
    const AttendanceRecord *record,
    char *output,
    size_t output_size)
{
    if (record == NULL ||
        output == NULL ||
        record->uidLength == 0 ||
        record->uidLength > MAX_UID_LENGTH ||
        output_size < ((size_t)record->uidLength * 2 + 1))
    {
        return false;
    }

    static const char hex_digits[] = "0123456789ABCDEF";

    const uint8_t *uid_ptr = record->cardUID;
    char *output_ptr = output;

    const uint8_t *uid_end =
        record->cardUID + record->uidLength;

    while (uid_ptr < uid_end)
    {
        uint8_t value = *uid_ptr;

        *output_ptr++ = hex_digits[value >> 4];
        *output_ptr++ = hex_digits[value & 0x0F];

        uid_ptr++;
    }

    *output_ptr = '\0';

    return true;
}

// ==========================================
// FORMAT ONE RECORD AS JSON
// ==========================================

static bool format_record_json(
    const AttendanceRecord *record,
    char *json_buffer,
    size_t buffer_size,
    size_t *json_length)
{
    if (record == NULL ||
        json_buffer == NULL ||
        json_length == NULL ||
        record->punchTime == 0)
    {
        return false;
    }

    char uid_string[(MAX_UID_LENGTH * 2) + 1];

    if (!uid_to_hex_string(
            record,
            uid_string,
            sizeof(uid_string)))
    {
        ESP_LOGE(TAG, "Invalid UID data");
        return false;
    }

    // Convert Unix timestamp to UTC ISO 8601.
    time_t timestamp = (time_t)record->punchTime;

    struct tm time_info;

    if (gmtime_r(&timestamp, &time_info) == NULL)
    {
        ESP_LOGE(TAG, "Timestamp conversion failed");
        return false;
    }

    char punch_on[25];

    if (strftime(
            punch_on,
            sizeof(punch_on),
            "%Y-%m-%dT%H:%M:%SZ",
            &time_info) == 0)
    {
        ESP_LOGE(TAG, "Failed to format timestamp");
        return false;
    }

    // Format one attendance object.
    int written = snprintf(
        json_buffer,
        buffer_size,
        "{\"cardIdentifier\":\"%s\","
        "\"punchOn\":\"%s\","
        "\"latitude\":%.2f,"
        "\"longitude\":%.2f}",
        uid_string,
        punch_on,
        DEVICE_LATITUDE,
        DEVICE_LONGITUDE);

    if (written < 0 || (size_t)written >= buffer_size)
    {
        ESP_LOGE(TAG, "JSON record buffer is too small");
        return false;
    }

    *json_length = (size_t)written;

    return true;
}

// ==========================================
// ADD TO JSON LENGTH SAFELY
// ==========================================

static bool add_json_length(
    uint32_t *total_length,
    size_t additional_length)
{
    if (total_length == NULL ||
        additional_length > UINT32_MAX - *total_length)
    {
        return false;
    }

    *total_length += (uint32_t)additional_length;

    return true;
}

// ==========================================
// CALCULATE JSON PAYLOAD LENGTH
//
// PASS 1:
// Read every record in ONE ready segment and calculate exact JSON size.
// ==========================================

static bool calculate_json_payload_length(
    uint32_t records_to_send,
    uint32_t *payload_length)
{
    if (payload_length == NULL || records_to_send == 0)
    {
        return false;
    }

    *payload_length = 0;

    uint32_t total_length = 0;

    if (!add_json_length(
            &total_length,
            sizeof(JSON_PREFIX) - 1))
    {
        return false;
    }

    FILE *reader = NULL;
    esp_err_t ret;

    storage_lock();
    ret = storage_reader_open(&reader);
    storage_unlock();

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to open oldest ready segment for length calculation");
        return false;
    }

    AttendanceRecord records[RECORDS_PER_CHUNK];
    uint32_t remaining_records = records_to_send;
    bool first_record = true;
    bool calculation_ok = true;

    while (remaining_records > 0)
    {
        uint32_t max_records = remaining_records;

        if (max_records > RECORDS_PER_CHUNK)
        {
            max_records = RECORDS_PER_CHUNK;
        }

        uint32_t records_read = 0;

        storage_lock();
        ret = storage_reader_read(
            reader,
            records,
            max_records,
            &records_read);
        storage_unlock();

        if (ret != ESP_OK || records_read != max_records)
        {
            ESP_LOGE(TAG, "Failed to read records during length calculation");
            calculation_ok = false;
            break;
        }

        AttendanceRecord *current_record = records;
        AttendanceRecord *end_record = records + records_read;

        while (current_record < end_record)
        {
            char json_buffer[JSON_BUFFER_SIZE];
            size_t json_length = 0;

            if (!format_record_json(
                    current_record,
                    json_buffer,
                    sizeof(json_buffer),
                    &json_length))
            {
                calculation_ok = false;
                break;
            }

            if (!first_record)
            {
                if (!add_json_length(&total_length, 1))
                {
                    calculation_ok = false;
                    break;
                }
            }

            if (!add_json_length(&total_length, json_length))
            {
                calculation_ok = false;
                break;
            }

            first_record = false;
            current_record++;
        }

        if (!calculation_ok)
        {
            break;
        }

        remaining_records -= records_read;
    }

    storage_lock();
    storage_reader_close(reader);
    storage_unlock();

    if (!calculation_ok)
    {
        return false;
    }

    if (!add_json_length(
            &total_length,
            sizeof(JSON_SUFFIX) - 1))
    {
        return false;
    }

    *payload_length = total_length;
    return true;
}

// ==========================================
// STREAM JSON PAYLOAD
//
// PASS 2:
// Read the SAME oldest ready segment again and stream all its records
// in one HTTPS request.
// ==========================================

static bool stream_json_payload(uint32_t records_to_send)
{
    if (records_to_send == 0)
    {
        return false;
    }

    FILE *reader = NULL;
    esp_err_t ret;

    storage_lock();
    ret = storage_reader_open(&reader);
    storage_unlock();

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to open oldest ready segment for streaming");
        return false;
    }

    bool stream_ok = true;

    ret = http_client_write(
        JSON_PREFIX,
        sizeof(JSON_PREFIX) - 1);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to send JSON prefix");
        stream_ok = false;
    }

    AttendanceRecord records[RECORDS_PER_CHUNK];
    uint32_t remaining_records = records_to_send;
    bool first_record = true;

    while (stream_ok && remaining_records > 0)
    {
        uint32_t max_records = remaining_records;

        if (max_records > RECORDS_PER_CHUNK)
        {
            max_records = RECORDS_PER_CHUNK;
        }

        uint32_t records_read = 0;

        storage_lock();
        ret = storage_reader_read(
            reader,
            records,
            max_records,
            &records_read);
        storage_unlock();

        if (ret != ESP_OK || records_read != max_records)
        {
            ESP_LOGE(TAG, "Failed to read records during streaming");
            stream_ok = false;
            break;
        }

        AttendanceRecord *current_record = records;
        AttendanceRecord *end_record = records + records_read;

        while (stream_ok && current_record < end_record)
        {
            char json_buffer[JSON_BUFFER_SIZE];
            size_t json_length = 0;

            if (!format_record_json(
                    current_record,
                    json_buffer,
                    sizeof(json_buffer),
                    &json_length))
            {
                stream_ok = false;
                break;
            }

            if (!first_record)
            {
                const char comma = ',';

                ret = http_client_write(&comma, sizeof(comma));

                if (ret != ESP_OK)
                {
                    ESP_LOGE(TAG, "Failed to send JSON comma");
                    stream_ok = false;
                    break;
                }
            }

            ret = http_client_write(json_buffer, json_length);

            if (ret != ESP_OK)
            {
                ESP_LOGE(TAG, "Failed to stream JSON record");
                stream_ok = false;
                break;
            }

            first_record = false;
            current_record++;
        }

        if (!stream_ok)
        {
            break;
        }

        remaining_records -= records_read;

        ESP_LOGI(
            TAG,
            "Records streamed from segment: %lu / %lu",
            (unsigned long)(records_to_send - remaining_records),
            (unsigned long)records_to_send);
    }

    storage_lock();
    storage_reader_close(reader);
    storage_unlock();

    if (!stream_ok)
    {
        return false;
    }

    ret = http_client_write(
        JSON_SUFFIX,
        sizeof(JSON_SUFFIX) - 1);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to send JSON suffix");
        return false;
    }

    return true;
}

// ==========================================
// UPLOAD ONE COMPLETE READY SEGMENT
// ==========================================

static bool process_upload(bool backlog_mode)
{
    if (!wifi_portal_is_connected())
    {
        return true;
    }

    TickType_t scan_tick = 0;
    bool scan_available = false;

    storage_lock();
    scan_tick = last_scan_tick;
    scan_available = have_scan;
    storage_unlock();

    // Keep the existing inactivity behavior unchanged.
    if (!backlog_mode)
    {
        if (!scan_available)
        {
            return true;
        }

        TickType_t elapsed = xTaskGetTickCount() - scan_tick;

        if (elapsed < pdMS_TO_TICKS(INACTIVITY_TIMEOUT_MS))
        {
            return true;
        }
    }

    uint32_t records_to_send = 0;
    esp_err_t ret;

    // Seal current active data so it can be uploaded as a complete segment.
    // NFC can append to the newly created active segment after this lock ends.
    storage_lock();

    ret = storage_seal_active_segment();

    if (ret == ESP_OK)
    {
        ret = storage_get_oldest_ready_record_count(&records_to_send);
    }

    storage_unlock();

    if (ret == ESP_ERR_NOT_FOUND)
    {
        return true;
    }

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Could not prepare oldest ready segment");
        return false;
    }

    if (records_to_send == 0)
    {
        return true;
    }

    ESP_LOGI(TAG, "Starting HTTPS segment upload");
    ESP_LOGI(TAG, "Records in this segment: %lu",
             (unsigned long)records_to_send);

    // ======================================
    // PASS 1: CALCULATE THIS SEGMENT JSON LENGTH
    // ======================================

    uint32_t payload_length = 0;

    if (!calculate_json_payload_length(
            records_to_send,
            &payload_length))
    {
        ESP_LOGE(TAG, "Segment JSON payload length calculation failed");
        return false;
    }

    ESP_LOGI(TAG, "Segment JSON payload length: %lu bytes",
             (unsigned long)payload_length);

    // ======================================
    // OPEN ONE HTTPS POST REQUEST
    // ======================================

    ret = http_client_post_begin(payload_length);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTPS POST initialization failed");
        http_client_disconnect();
        return false;
    }

    // ======================================
    // PASS 2: STREAM ALL RECORDS IN THIS SEGMENT
    // ======================================

    bool transmission_ok = stream_json_payload(records_to_send);

    // ======================================
    // FINISH HTTPS REQUEST AND CHECK SERVER RESPONSE
    // ======================================

    if (transmission_ok)
    {
        ESP_LOGI(TAG, "Segment JSON sent. Waiting for API response...");

        ret = http_client_post_finish();

        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "API did not confirm successful segment upload");
            transmission_ok = false;
        }
    }

    http_client_disconnect();

    if (!transmission_ok)
    {
        ESP_LOGW(TAG, "Segment transmission failed. Segment retained");
        return false;
    }

    ESP_LOGI(TAG, "API accepted segment upload");

    // ======================================
    // DELETE THE ACKNOWLEDGED SEGMENT
    // ======================================

    storage_lock();

    ret = storage_delete_oldest_ready_segment();

    if (ret == ESP_OK)
    {
        uint32_t remaining_records = storage_get_record_count();

        if (remaining_records == 0)
        {
            have_scan = false;
        }

        ESP_LOGI(TAG, "Acknowledged segment deleted");
        ESP_LOGI(TAG, "Remaining records in storage: %lu",
                 (unsigned long)remaining_records);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to delete acknowledged segment");
    }

    storage_unlock();

    return ret == ESP_OK;
}

// ==========================================
// LOG UID
// ==========================================

static void log_card_uid(
    const uint8_t *uid,
    uint8_t uid_length)
{
    if (uid == NULL ||
        uid_length == 0 ||
        uid_length > MAX_UID_LENGTH)
    {
        return;
    }

    static const char hex_digits[] = "0123456789ABCDEF";

    char uid_string[(MAX_UID_LENGTH * 2) + 1];

    const uint8_t *uid_ptr = uid;
    char *output_ptr = uid_string;
    const uint8_t *uid_end = uid + uid_length;

    while (uid_ptr < uid_end)
    {
        uint8_t value = *uid_ptr;

        *output_ptr++ = hex_digits[value >> 4];
        *output_ptr++ = hex_digits[value & 0x0F];

        uid_ptr++;
    }

    *output_ptr = '\0';

    ESP_LOGI(TAG, "Card UID: %s", uid_string);
    ESP_LOGI(TAG, "UID length: %u bytes", uid_length);
}

// ==========================================
// NFC SCANNING TASK
// ==========================================

static void nfc_task(void *pvParameters)
{
    uint8_t uid[MAX_UID_LENGTH];
    uint8_t uid_length = 0;

    bool card_was_present = false;

    ESP_LOGI(TAG, "NFC task started");

    while (1)
    {
        if (pn532_reader_read_uid(uid, &uid_length))
        {
            if (!card_was_present)
            {
                card_was_present = true;
                log_card_uid(uid, uid_length);

                uint32_t punch_time = time_sync_get_timestamp();

                if (punch_time == 0)
                {
                    ESP_LOGW(
                        TAG,
                        "Time not synchronized. Attendance not saved");
                }
                else
                {
                    storage_lock();

                    esp_err_t ret = storage_append_record(
                        uid,
                        uid_length,
                        punch_time);

                    if (ret == ESP_OK)
                    {
                        last_scan_tick = xTaskGetTickCount();
                        have_scan = true;

                        ESP_LOGI(TAG, "Attendance saved successfully");
                        ESP_LOGI(TAG, "Total records: %lu",
                                 (unsigned long)storage_get_record_count());
                    }
                    else
                    {
                        ESP_LOGE(TAG, "Attendance save failed");
                    }

                    storage_unlock();
                }
            }
        }
        else
        {
            card_was_present = false;
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// ==========================================
// BACKGROUND UPLOAD TASK
// ==========================================

static void upload_task(void *pvParameters)
{
    bool was_wifi_connected = false;
    bool backlog_mode = false;

    ESP_LOGI(TAG, "Upload task started");

    while (1)
    {
        bool wifi_connected = wifi_portal_is_connected();

        if (wifi_connected && !was_wifi_connected)
        {
            ESP_LOGI(TAG, "WiFi connected");
            ESP_LOGI(TAG, "Starting backlog segment uploads");
            backlog_mode = true;
        }

        if (!wifi_connected && was_wifi_connected)
        {
            ESP_LOGW(TAG, "WiFi disconnected");
            ESP_LOGI(TAG, "Segments remain in LittleFS");
        }

        was_wifi_connected = wifi_connected;

        if (wifi_connected)
        {
            bool success = process_upload(backlog_mode);

            if (!success)
            {
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            }

            if (backlog_mode)
            {
                storage_lock();
                uint32_t remaining = storage_get_record_count();
                storage_unlock();

                if (remaining == 0)
                {
                    backlog_mode = false;
                    ESP_LOGI(TAG, "Backlog segment uploads completed");
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// ==========================================
// APPLICATION START
// ==========================================

void app_main(void)
{
    ESP_LOGI(TAG, "Attendance system starting");

    // STEP 1: INITIALIZE NVS
    esp_err_t ret = nvs_flash_init();

    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGE(TAG, "NVS requires erase");
        return;
    }

    ESP_ERROR_CHECK(ret);
    ESP_LOGI(TAG, "NVS initialized");

    // STEP 2: START WIFI
    ESP_ERROR_CHECK(wifi_portal_start());
    ESP_LOGI(TAG, "WiFi portal started");

    // STEP 3: TIME SYNCHRONIZATION
    if (time_sync_init() == ESP_OK)
    {
        time_sync_print_time();
    }
    else
    {
        ESP_LOGW(TAG, "Time synchronization not available");
    }

    // STEP 4: INITIALIZE PN532
    if (pn532_reader_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "PN532 initialization failed");
        return;
    }

    ESP_LOGI(TAG, "PN532 initialized");

    // STEP 5: INITIALIZE LITTLEFS SEGMENT STORAGE
    if (storage_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "LittleFS segment storage initialization failed");
        return;
    }

    ESP_LOGI(TAG, "LittleFS segment storage initialized");

    // STEP 6: INITIALIZE STORAGE MUTEX
    ESP_ERROR_CHECK(storage_mutex_init());

    // STEP 7: SERIAL COMMANDS
    if (serial_commands_start() == ESP_OK)
    {
        ESP_LOGI(TAG, "Serial commands started");
    }

    // STEP 8: CHECK STORED RECORDS
    storage_lock();
    uint32_t total_records = storage_get_record_count();
    storage_unlock();

    ESP_LOGI(TAG, "Stored attendance records: %lu",
             (unsigned long)total_records);

    // STEP 9: CREATE NFC TASK
    BaseType_t task_ret = xTaskCreate(
        nfc_task,
        "nfc_task",
        NFC_TASK_STACK_SIZE,
        NULL,
        NFC_TASK_PRIORITY,
        NULL);

    if (task_ret != pdPASS)
    {
        ESP_LOGE(TAG, "Failed to create NFC task");
        return;
    }

    // STEP 10: CREATE UPLOAD TASK
    task_ret = xTaskCreate(
        upload_task,
        "upload_task",
        UPLOAD_TASK_STACK_SIZE,
        NULL,
        UPLOAD_TASK_PRIORITY,
        NULL);

    if (task_ret != pdPASS)
    {
        ESP_LOGE(TAG, "Failed to create upload task");
        return;
    }

    ESP_LOGI(TAG, "Both tasks started successfully");
    ESP_LOGI(TAG, "System ready");
}
