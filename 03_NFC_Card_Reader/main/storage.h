#ifndef STORAGE_H
#define STORAGE_H

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"
#include "pn532_reader.h"

// Maximum size of one segment file, measured in bytes.
// A 21-byte record format allows 195 complete records (4095 bytes).
#define STORAGE_SEGMENT_MAX_BYTES 4096U

// One attendance record = 21 bytes.
typedef struct __attribute__((packed))
{
    uint8_t cardUID[MAX_UID_LENGTH];
    uint8_t uidLength;
    uint32_t punchTime;
} AttendanceRecord;

// Initialize LittleFS and the segment storage layout.
esp_err_t storage_init(void);

// Initialize storage mutex.
esp_err_t storage_mutex_init(void);

void storage_lock(void);
void storage_unlock(void);

// Append one record to the current active segment.
// Supports UID length from 1 to 16 bytes.
esp_err_t storage_append_record(
    const uint8_t *uid,
    uint8_t uid_length,
    uint32_t punch_time);

// Get total records in all ready and active segments.
uint32_t storage_get_record_count(void);

// Seal the current non-empty active segment so it becomes ready for upload.
// A new active segment is created after successful sealing.
esp_err_t storage_seal_active_segment(void);

// Get the record count in the oldest ready segment.
// Returns ESP_ERR_NOT_FOUND when there is no ready segment.
esp_err_t storage_get_oldest_ready_record_count(uint32_t *record_count);

// Sequential reader opens the oldest ready segment.
esp_err_t storage_reader_open(FILE **file);

esp_err_t storage_reader_read(
    FILE *file,
    AttendanceRecord records[],
    uint32_t max_records,
    uint32_t *records_read);

long storage_reader_get_position(FILE *file);
void storage_reader_close(FILE *file);

// Delete the oldest ready segment, only after the server ACK is accepted.
esp_err_t storage_delete_oldest_ready_segment(void);

// Compatibility helper: removes records only when count exactly matches
// the oldest ready segment. New upload code should delete whole segments.
esp_err_t storage_remove_records(uint32_t count);

// Clear all ready/active segments and create a fresh active segment.
esp_err_t storage_clear(void);

#endif
