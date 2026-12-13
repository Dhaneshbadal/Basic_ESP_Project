
#ifndef PN532_READER_H
#define PN532_READER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define MAX_UID_LENGTH 16

esp_err_t pn532_reader_init(void);

bool pn532_reader_read_uid(
    uint8_t uid[MAX_UID_LENGTH],
    uint8_t *uid_length);

#endif
