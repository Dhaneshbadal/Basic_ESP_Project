
#ifndef WIFI_PORTAL_H
#define WIFI_PORTAL_H

#include "esp_err.h"
#include <stdbool.h>

// Start Wi-Fi setup portal
esp_err_t wifi_portal_start(void);

// Check whether Wi-Fi is connected
bool wifi_portal_is_connected(void);

#endif
