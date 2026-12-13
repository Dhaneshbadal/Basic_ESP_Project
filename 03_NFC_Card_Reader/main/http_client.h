#ifndef HTTP_CLIENT_H
#define HTTP_CLIENT_H

#include <stddef.h>
#include "esp_err.h"

// Open an HTTPS POST request with a known JSON body length.
esp_err_t http_client_post_begin(size_t content_length);

// Write part of the JSON request body.
// The function handles partial writes.
esp_err_t http_client_write(
    const void *data,
    size_t length);

// Finish the request and read the HTTP response.
// Returns ESP_OK for an HTTP 2xx status code.
esp_err_t http_client_post_finish(void);

// Close and release the HTTP client.
void http_client_disconnect(void);

#endif
