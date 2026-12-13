#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_err.h"
#include "esp_littlefs.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "storage.h"

// ==========================================
// CONFIGURATION
// ==========================================

#define PARTITION_NAME "storage"
#define BASE_PATH "/littlefs"

#define READY_PREFIX "ready_"
#define ACTIVE_PREFIX "active_"
#define SEGMENT_EXTENSION ".bin"
#define SEGMENT_NAME_MAX 32
#define SEGMENT_PATH_MAX 96

static const char *TAG = "STORAGE";

// ==========================================
// STORAGE STATE
// ==========================================

static SemaphoreHandle_t storage_mutex = NULL;
static char active_segment_path[SEGMENT_PATH_MAX] = {0};
static uint32_t active_segment_id = 0;

// ==========================================
// MUTEX FUNCTIONS
// ==========================================

esp_err_t storage_mutex_init(void)
{
    if (storage_mutex != NULL)
    {
        return ESP_OK;
    }

    storage_mutex = xSemaphoreCreateMutex();

    if (storage_mutex == NULL)
    {
        ESP_LOGE(TAG, "Failed to create storage mutex");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Storage mutex initialized");
    return ESP_OK;
}

void storage_lock(void)
{
    if (storage_mutex != NULL)
    {
        xSemaphoreTake(storage_mutex, portMAX_DELAY);
    }
}

void storage_unlock(void)
{
    if (storage_mutex != NULL)
    {
        xSemaphoreGive(storage_mutex);
    }
}

// ==========================================
// FILE / SEGMENT HELPERS
// ==========================================

static bool file_exists(const char *path)
{
    struct stat st;
    return (stat(path, &st) == 0);
}

static bool parse_segment_filename(
    const char *filename,
    const char *prefix,
    uint32_t *segment_id)
{
    if (filename == NULL || prefix == NULL || segment_id == NULL)
    {
        return false;
    }

    size_t prefix_length = strlen(prefix);

    if (strncmp(filename, prefix, prefix_length) != 0)
    {
        return false;
    }

    const char *number_start = filename + prefix_length;
    char *number_end = NULL;
    unsigned long parsed_id = strtoul(number_start, &number_end, 10);

    if (number_end == number_start ||
        strcmp(number_end, SEGMENT_EXTENSION) != 0 ||
        parsed_id > UINT32_MAX)
    {
        return false;
    }

    *segment_id = (uint32_t)parsed_id;
    return true;
}

static esp_err_t make_segment_path(
    char *path,
    size_t path_size,
    const char *prefix,
    uint32_t segment_id)
{
    if (path == NULL || prefix == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    int written = snprintf(
        path,
        path_size,
        BASE_PATH "/%s%010lu%s",
        prefix,
        (unsigned long)segment_id,
        SEGMENT_EXTENSION);

    if (written < 0 || (size_t)written >= path_size)
    {
        return ESP_ERR_INVALID_SIZE;
    }

    return ESP_OK;
}

static esp_err_t find_oldest_ready_segment(
    char *path,
    size_t path_size,
    uint32_t *segment_id)
{
    DIR *directory = opendir(BASE_PATH);

    if (directory == NULL)
    {
        ESP_LOGE(TAG, "Cannot open LittleFS directory");
        return ESP_FAIL;
    }

    bool found = false;
    uint32_t oldest_id = UINT32_MAX;
    struct dirent *entry;

    while ((entry = readdir(directory)) != NULL)
    {
        uint32_t current_id;

        if (parse_segment_filename(entry->d_name, READY_PREFIX, &current_id))
        {
            if (!found || current_id < oldest_id)
            {
                oldest_id = current_id;
                found = true;
            }
        }
    }

    closedir(directory);

    if (!found)
    {
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t ret = make_segment_path(
        path,
        path_size,
        READY_PREFIX,
        oldest_id);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (segment_id != NULL)
    {
        *segment_id = oldest_id;
    }

    return ESP_OK;
}

static esp_err_t find_active_segment(
    char *path,
    size_t path_size,
    uint32_t *segment_id,
    bool *found)
{
    if (found == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *found = false;

    DIR *directory = opendir(BASE_PATH);

    if (directory == NULL)
    {
        return ESP_FAIL;
    }

    struct dirent *entry;
    uint32_t found_id = 0;
    unsigned int active_count = 0;

    while ((entry = readdir(directory)) != NULL)
    {
        uint32_t current_id;

        if (parse_segment_filename(entry->d_name, ACTIVE_PREFIX, &current_id))
        {
            active_count++;
            found_id = current_id;
        }
    }

    closedir(directory);

    if (active_count > 1)
    {
        ESP_LOGE(TAG, "More than one active segment exists");
        return ESP_ERR_INVALID_STATE;
    }

    if (active_count == 0)
    {
        return ESP_OK;
    }

    esp_err_t ret = make_segment_path(
        path,
        path_size,
        ACTIVE_PREFIX,
        found_id);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (segment_id != NULL)
    {
        *segment_id = found_id;
    }

    *found = true;
    return ESP_OK;
}

static esp_err_t find_max_segment_id(uint32_t *max_id, bool *found_any)
{
    if (max_id == NULL || found_any == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *max_id = 0;
    *found_any = false;

    DIR *directory = opendir(BASE_PATH);

    if (directory == NULL)
    {
        return ESP_FAIL;
    }

    struct dirent *entry;

    while ((entry = readdir(directory)) != NULL)
    {
        uint32_t current_id;
        bool is_segment =
            parse_segment_filename(entry->d_name, READY_PREFIX, &current_id) ||
            parse_segment_filename(entry->d_name, ACTIVE_PREFIX, &current_id);

        if (is_segment)
        {
            if (!*found_any || current_id > *max_id)
            {
                *max_id = current_id;
            }

            *found_any = true;
        }
    }

    closedir(directory);
    return ESP_OK;
}

static esp_err_t create_active_segment(uint32_t segment_id)
{
    char path[SEGMENT_PATH_MAX];

    esp_err_t ret = make_segment_path(
        path,
        sizeof(path),
        ACTIVE_PREFIX,
        segment_id);

    if (ret != ESP_OK)
    {
        return ret;
    }

    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        ESP_LOGE(TAG, "Failed to create active segment: %s", path);
        return ESP_FAIL;
    }

    if (fclose(file) != 0)
    {
        ESP_LOGE(TAG, "Failed to close new active segment");
        return ESP_FAIL;
    }

    snprintf(active_segment_path, sizeof(active_segment_path), "%s", path);
    active_segment_id = segment_id;

    ESP_LOGI(TAG, "Created active segment: %s", active_segment_path);
    return ESP_OK;
}

static esp_err_t create_next_active_segment(void)
{
    uint32_t max_id = 0;
    bool found_any = false;

    esp_err_t ret = find_max_segment_id(&max_id, &found_any);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (found_any && max_id == UINT32_MAX)
    {
        ESP_LOGE(TAG, "Segment ID space exhausted");
        return ESP_ERR_INVALID_SIZE;
    }

    uint32_t next_id = found_any ? (max_id + 1U) : 1U;
    return create_active_segment(next_id);
}

static esp_err_t ensure_active_segment(void)
{
    if (active_segment_path[0] != '\0' && file_exists(active_segment_path))
    {
        return ESP_OK;
    }

    active_segment_path[0] = '\0';
    return create_next_active_segment();
}

// ==========================================
// SEAL ACTIVE SEGMENT
// ==========================================

static esp_err_t seal_active_segment_internal(void)
{
    esp_err_t ret = ensure_active_segment();

    if (ret != ESP_OK)
    {
        return ret;
    }

    struct stat st;

    if (stat(active_segment_path, &st) != 0)
    {
        ESP_LOGE(TAG, "Cannot stat active segment");
        return ESP_FAIL;
    }

    if (st.st_size == 0)
    {
        return ESP_OK;
    }

    char ready_path[SEGMENT_PATH_MAX];

    ret = make_segment_path(
        ready_path,
        sizeof(ready_path),
        READY_PREFIX,
        active_segment_id);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (file_exists(ready_path))
    {
        ESP_LOGE(TAG, "Ready segment already exists: %s", ready_path);
        return ESP_ERR_INVALID_STATE;
    }

    if (rename(active_segment_path, ready_path) != 0)
    {
        ESP_LOGE(TAG, "Failed to seal active segment");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Segment sealed: %s (%lu bytes)",
             ready_path,
             (unsigned long)st.st_size);

    active_segment_path[0] = '\0';
    active_segment_id = 0;

    return create_next_active_segment();
}

// ==========================================
// INITIALIZE LITTLEFS
// ==========================================

esp_err_t storage_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = BASE_PATH,
        .partition_label = PARTITION_NAME,
        .format_if_mount_failed = false,
        .dont_mount = false,
    };

    esp_err_t ret = esp_vfs_littlefs_register(&conf);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "LittleFS mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "LittleFS mounted successfully");

    char found_active_path[SEGMENT_PATH_MAX];
    uint32_t found_active_id = 0;
    bool active_found = false;

    ret = find_active_segment(
        found_active_path,
        sizeof(found_active_path),
        &found_active_id,
        &active_found);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (active_found)
    {
        snprintf(active_segment_path,
                 sizeof(active_segment_path),
                 "%s",
                 found_active_path);
        active_segment_id = found_active_id;

        ESP_LOGI(TAG, "Existing active segment: %s", active_segment_path);
    }
    else
    {
        ret = create_next_active_segment();

        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Failed to create initial active segment");
            return ret;
        }
    }

    size_t total = 0;
    size_t used = 0;

    ret = esp_littlefs_info(PARTITION_NAME, &total, &used);

    if (ret == ESP_OK)
    {
        ESP_LOGI(TAG, "LittleFS total: %u bytes", (unsigned int)total);
        ESP_LOGI(TAG, "LittleFS used: %u bytes", (unsigned int)used);
    }

    ESP_LOGI(TAG, "Segment storage initialized");
    ESP_LOGI(TAG, "Maximum segment size: %u bytes",
             (unsigned int)STORAGE_SEGMENT_MAX_BYTES);

    return ESP_OK;
}

// ==========================================
// APPEND ONE ATTENDANCE RECORD
// ==========================================

esp_err_t storage_append_record(
    const uint8_t *uid,
    uint8_t uid_length,
    uint32_t punch_time)
{
    if (uid == NULL ||
        uid_length == 0 ||
        uid_length > MAX_UID_LENGTH ||
        punch_time == 0)
    {
        ESP_LOGE(TAG, "Invalid attendance record arguments");
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = ensure_active_segment();

    if (ret != ESP_OK)
    {
        return ret;
    }

    struct stat st;

    if (stat(active_segment_path, &st) != 0)
    {
        ESP_LOGE(TAG, "Failed to get active segment size");
        return ESP_FAIL;
    }

    // Never split a record across segment files.
    if (((uint64_t)st.st_size + sizeof(AttendanceRecord)) >
        STORAGE_SEGMENT_MAX_BYTES)
    {
        ret = seal_active_segment_internal();

        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "Could not rotate full active segment");
            return ret;
        }
    }

    AttendanceRecord record = {0};
    memcpy(record.cardUID, uid, uid_length);
    record.uidLength = uid_length;
    record.punchTime = punch_time;

    FILE *file = fopen(active_segment_path, "ab");

    if (file == NULL)
    {
        ESP_LOGE(TAG, "Failed to open active segment for append");
        return ESP_FAIL;
    }

    size_t written = fwrite(&record, sizeof(AttendanceRecord), 1, file);
    int close_result = fclose(file);

    if (written != 1 || close_result != 0)
    {
        ESP_LOGE(TAG, "Failed to save attendance record");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Attendance record saved to %s", active_segment_path);
    ESP_LOGI(TAG, "UID length: %u bytes", uid_length);

    // If another complete record cannot fit, make this segment ready now.
    if (stat(active_segment_path, &st) == 0 &&
        ((uint64_t)st.st_size + sizeof(AttendanceRecord)) >
            STORAGE_SEGMENT_MAX_BYTES)
    {
        ret = seal_active_segment_internal();

        if (ret != ESP_OK)
        {
            // The record itself has been written successfully. Keep the
            // append result successful; a later append/upload cycle can retry.
            ESP_LOGW(TAG, "Record saved, but automatic segment rotation failed");
        }
    }

    return ESP_OK;
}

// ==========================================
// GET TOTAL RECORD COUNT (ALL SEGMENTS)
// ==========================================

uint32_t storage_get_record_count(void)
{
    DIR *directory = opendir(BASE_PATH);

    if (directory == NULL)
    {
        ESP_LOGE(TAG, "Cannot open LittleFS directory for record count");
        return 0;
    }

    uint64_t total_records = 0;
    struct dirent *entry;

    while ((entry = readdir(directory)) != NULL)
    {
        uint32_t segment_id;
        bool is_segment =
            parse_segment_filename(entry->d_name, READY_PREFIX, &segment_id) ||
            parse_segment_filename(entry->d_name, ACTIVE_PREFIX, &segment_id);

        if (!is_segment)
        {
            continue;
        }

        char path[SEGMENT_PATH_MAX];

        int written = snprintf(path, sizeof(path), BASE_PATH "/%s", entry->d_name);

        if (written < 0 || (size_t)written >= sizeof(path))
        {
            continue;
        }

        struct stat st;

        if (stat(path, &st) != 0 || st.st_size < 0)
        {
            ESP_LOGW(TAG, "Could not stat segment: %s", path);
            continue;
        }

        if (((uint64_t)st.st_size % sizeof(AttendanceRecord)) != 0)
        {
            ESP_LOGE(TAG, "Segment has incomplete record bytes: %s", path);
            continue;
        }

        total_records += (uint64_t)st.st_size / sizeof(AttendanceRecord);
    }

    closedir(directory);

    if (total_records > UINT32_MAX)
    {
        ESP_LOGE(TAG, "Total record count exceeds uint32_t range");
        return UINT32_MAX;
    }

    return (uint32_t)total_records;
}

// ==========================================
// SEAL ACTIVE SEGMENT (PUBLIC)
// ==========================================

esp_err_t storage_seal_active_segment(void)
{
    return seal_active_segment_internal();
}

// ==========================================
// GET OLDEST READY SEGMENT RECORD COUNT
// ==========================================

esp_err_t storage_get_oldest_ready_record_count(uint32_t *record_count)
{
    if (record_count == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *record_count = 0;

    char path[SEGMENT_PATH_MAX];

    esp_err_t ret = find_oldest_ready_segment(path, sizeof(path), NULL);

    if (ret != ESP_OK)
    {
        return ret;
    }

    struct stat st;

    if (stat(path, &st) != 0 || st.st_size < 0)
    {
        ESP_LOGE(TAG, "Failed to stat oldest ready segment");
        return ESP_FAIL;
    }

    if (((uint64_t)st.st_size % sizeof(AttendanceRecord)) != 0)
    {
        ESP_LOGE(TAG, "Oldest ready segment has incomplete record bytes");
        return ESP_ERR_INVALID_SIZE;
    }

    *record_count = (uint32_t)((uint64_t)st.st_size / sizeof(AttendanceRecord));
    return ESP_OK;
}

// ==========================================
// OPEN SEQUENTIAL READER (OLDEST READY SEGMENT)
// ==========================================

esp_err_t storage_reader_open(FILE **file)
{
    if (file == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *file = NULL;

    char path[SEGMENT_PATH_MAX];

    esp_err_t ret = find_oldest_ready_segment(path, sizeof(path), NULL);

    if (ret != ESP_OK)
    {
        return ret;
    }

    *file = fopen(path, "rb");

    if (*file == NULL)
    {
        ESP_LOGE(TAG, "Cannot open ready segment: %s", path);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Sequential reader opened: %s", path);
    return ESP_OK;
}

// ==========================================
// READ RECORDS SEQUENTIALLY
// ==========================================

esp_err_t storage_reader_read(
    FILE *file,
    AttendanceRecord records[],
    uint32_t max_records,
    uint32_t *records_read)
{
    if (file == NULL ||
        records == NULL ||
        records_read == NULL ||
        max_records == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *records_read = 0;

    size_t count = fread(
        records,
        sizeof(AttendanceRecord),
        max_records,
        file);

    *records_read = (uint32_t)count;

    if (ferror(file))
    {
        ESP_LOGE(TAG, "LittleFS read error");
        return ESP_FAIL;
    }

    return ESP_OK;
}

// ==========================================
// GET CURRENT FILE POSITION
// ==========================================

long storage_reader_get_position(FILE *file)
{
    if (file == NULL)
    {
        return -1;
    }

    return ftell(file);
}

// ==========================================
// CLOSE SEQUENTIAL READER
// ==========================================

void storage_reader_close(FILE *file)
{
    if (file != NULL)
    {
        fclose(file);
        ESP_LOGI(TAG, "Sequential segment reader closed");
    }
}

// ==========================================
// DELETE OLDEST READY SEGMENT AFTER ACK
// ==========================================

esp_err_t storage_delete_oldest_ready_segment(void)
{
    char path[SEGMENT_PATH_MAX];

    esp_err_t ret = find_oldest_ready_segment(path, sizeof(path), NULL);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (remove(path) != 0)
    {
        ESP_LOGE(TAG, "Failed to delete acknowledged segment: %s", path);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Deleted acknowledged segment: %s", path);
    return ESP_OK;
}

// ==========================================
// COMPATIBILITY: REMOVE WHOLE OLDEST SEGMENT
// ==========================================

esp_err_t storage_remove_records(uint32_t count)
{
    if (count == 0)
    {
        return ESP_OK;
    }

    uint32_t oldest_count = 0;

    esp_err_t ret = storage_get_oldest_ready_record_count(&oldest_count);

    if (ret != ESP_OK)
    {
        return ret;
    }

    if (count != oldest_count)
    {
        ESP_LOGE(TAG, "Partial segment removal is not supported");
        return ESP_ERR_NOT_SUPPORTED;
    }

    return storage_delete_oldest_ready_segment();
}

// ==========================================
// CLEAR ALL SEGMENTS
// ==========================================

esp_err_t storage_clear(void)
{
    DIR *directory = opendir(BASE_PATH);

    if (directory == NULL)
    {
        ESP_LOGE(TAG, "Cannot open LittleFS directory for clear");
        return ESP_FAIL;
    }

    struct dirent *entry;
    bool delete_failed = false;

    while ((entry = readdir(directory)) != NULL)
    {
        uint32_t segment_id;
        bool is_segment =
            parse_segment_filename(entry->d_name, READY_PREFIX, &segment_id) ||
            parse_segment_filename(entry->d_name, ACTIVE_PREFIX, &segment_id);

        if (!is_segment)
        {
            continue;
        }

        char path[SEGMENT_PATH_MAX];
        int written = snprintf(path, sizeof(path), BASE_PATH "/%s", entry->d_name);

        if (written < 0 || (size_t)written >= sizeof(path) || remove(path) != 0)
        {
            ESP_LOGE(TAG, "Failed to remove segment: %s", entry->d_name);
            delete_failed = true;
        }
    }

    closedir(directory);

    if (delete_failed)
    {
        return ESP_FAIL;
    }

    active_segment_path[0] = '\0';
    active_segment_id = 0;

    esp_err_t ret = create_active_segment(1);

    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to create active segment after clear");
        return ret;
    }

    ESP_LOGI(TAG, "All attendance segments cleared");
    return ESP_OK;
}
