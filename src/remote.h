// Modified by ByteBoard contributors, 2026: report the server's X-Brightness header

#pragma once

#include <stdint.h>

// Retrieves url via HTTP GET. Caller is responsible for freeing buf
// on success. If the response carried an X-Brightness header (0-100), it is
// written to *brightness even when the request otherwise fails (a 204 "no
// apps" reply still sets brightness); otherwise *brightness is -1.
int remote_get(const char* url, uint8_t** buf, size_t* len, int* brightness);
