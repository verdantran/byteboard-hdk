// Modified by ByteBoard contributors, 2026: report the server's X-Brightness header
// Modified by ByteBoard contributors, 2026: general requests with pinned certificates and device tokens; reusable connections

#pragma once

#include <stddef.h>
#include <stdint.h>

struct remote_request {
  const char* url;
  // If set, the server must present exactly this certificate (PEM) and its
  // name isn't checked. Otherwise the usual public CAs are trusted.
  const char* cert_pem;
  // If set, sent as "Authorization: Bearer <token>", along with the
  // identity from remote_set_identity().
  const char* token;
  int timeout_ms;  // 0: 10 s
  size_t max_len;  // largest body accepted; 0: 512 KB
};

struct remote_response {
  int status;       // HTTP status
  uint8_t* body;    // a 200 response's body (caller frees), else NULL
  size_t len;
  int brightness;   // X-Brightness (0-100), or -1
};

// Performs a GET. Returns 0 if a response arrived (whatever its status), 1 if
// the server couldn't be reached or the body was too large.
int remote_request(const struct remote_request* req,
                   struct remote_response* resp);

// A connection kept open between requests to the same server, so TLS is
// negotiated once rather than per request. The first request fixes the
// certificate, token and timeout; after an error it reconnects.
struct remote_session;
struct remote_session* remote_session_new(void);
int remote_session_request(struct remote_session* s,
                           const struct remote_request* req,
                           struct remote_response* resp);

// Firmware version and MAC address sent to a paired server.
void remote_set_identity(const char* firmware, const char* mac);

// Retrieves url via HTTP GET. Caller is responsible for freeing buf
// on success. If the response carried an X-Brightness header (0-100), it is
// written to *brightness even when the request otherwise fails (a 204 "no
// apps" reply still sets brightness); otherwise *brightness is -1.
int remote_get(const char* url, uint8_t** buf, size_t* len, int* brightness);
