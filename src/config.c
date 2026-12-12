#include "config.h"

#include <ctype.h>
#include <driver/usb_serial_jtag.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_vfs_dev.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <hal/usb_serial_jtag_ll.h>
#include <mbedtls/base64.h>
#include <mbedtls/pem.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509_crt.h>
#include <nvs.h>

#include "effects.h"
#include "gfx.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "config";

#define NVS_NAMESPACE "config"
#define KEY_SSID "ssid"
#define KEY_PASSWORD "password"
#define KEY_URL "url"
#define KEY_SERVER "server"
#define KEY_TOKEN "token"
#define KEY_CERT "cert"
#define KEY_SPLASH "splash"
#define KEY_CONFIRMED "confirmed"  // set once the server accepts the pairing

#define TOKEN_PREFIX "bbd_"

#define CONSOLE_TASK_STACK_SIZE 8192  // certificate parsing needs room
#define CONSOLE_TASK_PRIO 1
// Long enough for "set cert <base64 DER>".
#define CONSOLE_LINE_MAX 1600

#define PEM_BEGIN "-----BEGIN CERTIFICATE-----\n"
#define PEM_END "-----END CERTIFICATE-----\n"

// Every reply starts with this prefix so tools/configure.py can pick replies
// out from the normal log output.
#define REPLY_OK "config: OK "
#define REPLY_ERR "config: ERR "

static int load_str(nvs_handle_t nvs, const char *key, char *out,
                    size_t size) {
  size_t len = size;
  esp_err_t err = nvs_get_str(nvs, key, out, &len);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    out[0] = '\0';
    return 0;
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Could not read %s: %s", key, esp_err_to_name(err));
    out[0] = '\0';
    return 1;
  }
  return 0;
}

int config_load(struct device_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return 0;  // Nothing saved yet.
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Could not open settings: %s", esp_err_to_name(err));
    return 1;
  }

  int ret = load_str(nvs, KEY_SSID, cfg->ssid, sizeof(cfg->ssid));
  ret |= load_str(nvs, KEY_PASSWORD, cfg->password, sizeof(cfg->password));
  ret |= load_str(nvs, KEY_URL, cfg->url, sizeof(cfg->url));
  ret |= load_str(nvs, KEY_SERVER, cfg->server, sizeof(cfg->server));
  ret |= load_str(nvs, KEY_TOKEN, cfg->token, sizeof(cfg->token));
  ret |= load_str(nvs, KEY_CERT, cfg->cert, sizeof(cfg->cert));
  ret |= load_str(nvs, KEY_SPLASH, cfg->splash, sizeof(cfg->splash));
  nvs_close(nvs);
  return ret;
}

bool config_is_paired(const struct device_config *cfg) {
  return cfg->server[0] != '\0' && cfg->token[0] != '\0' &&
         cfg->cert[0] != '\0';
}

bool config_is_complete(const struct device_config *cfg) {
  // The password may be empty for an open network.
  return cfg->ssid[0] != '\0' &&
         (cfg->url[0] != '\0' || config_is_paired(cfg));
}

// Writes the certificate's SHA-256 as "AB:CD:..." (96 bytes with the NUL).
static void fingerprint(const unsigned char *der, size_t len, char out[96]) {
  unsigned char sum[32];
  mbedtls_sha256(der, len, sum, 0);
  for (int i = 0; i < 32; i++) {
    sprintf(out + i * 3, i < 31 ? "%02X:" : "%02X", sum[i]);
  }
}

int config_cert_fingerprint(const char *pem, unsigned char out[32]) {
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  int ret = mbedtls_x509_crt_parse(&crt, (const unsigned char *)pem,
                                   strlen(pem) + 1);
  if (ret == 0) {
    mbedtls_sha256(crt.raw.p, crt.raw.len, out, 0);
  }
  mbedtls_x509_crt_free(&crt);
  return ret != 0;
}

bool config_pairing_confirmed(void) {
  nvs_handle_t nvs;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return false;
  char value[4];
  int failed = load_str(nvs, KEY_CONFIRMED, value, sizeof(value));
  nvs_close(nvs);
  return !failed && value[0] != '\0';
}

// Fingerprint of a stored PEM certificate, or 1 if it doesn't parse.
static int pem_fingerprint(const char *pem, char out[96]) {
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  int ret = mbedtls_x509_crt_parse(&crt, (const unsigned char *)pem,
                                   strlen(pem) + 1);
  if (ret == 0) {
    fingerprint(crt.raw.p, crt.raw.len, out);
  }
  mbedtls_x509_crt_free(&crt);
  return ret != 0;
}

// Returns NULL if value is acceptable for key, otherwise a reason.
static const char *validate(const char *key, const char *value) {
  size_t len = strlen(value);

  if (strcmp(key, KEY_SSID) == 0) {
    if (len == 0 || len > CONFIG_SSID_MAX_LEN) {
      return "ssid must be 1-32 characters";
    }
    return NULL;
  }

  if (strcmp(key, KEY_PASSWORD) == 0) {
    if (len == 0) {
      return NULL;  // Open network.
    }
    if (len >= 8 && len <= 63) {
      return NULL;
    }
    if (len == 64) {
      for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)value[i])) {
          return "a 64-character password must be hex digits";
        }
      }
      return NULL;
    }
    return "password must be 8-63 characters (or empty for an open network)";
  }

  if (strcmp(key, KEY_URL) == 0) {
    if (len == 0) {
      return NULL;  // Removes it.
    }
    if (strncmp(value, "http://", 7) != 0 &&
        strncmp(value, "https://", 8) != 0) {
      return "url must start with http:// or https://";
    }
    if (len > CONFIG_URL_MAX_LEN) {
      return "url is too long";
    }
    return NULL;
  }

  if (strcmp(key, KEY_SERVER) == 0) {
    if (len == 0) {
      return NULL;
    }
    // Paired devices only ever talk to the server over TLS.
    if (strncmp(value, "https://", 8) != 0) {
      return "server must start with https://";
    }
    if (len > CONFIG_SERVER_MAX_LEN) {
      return "server is too long";
    }
    if (value[len - 1] == '/' || strchr(value + 8, '/') != NULL) {
      return "server is just https://host:port, without a path";
    }
    return NULL;
  }

  if (strcmp(key, KEY_TOKEN) == 0) {
    if (len == 0) {
      return NULL;
    }
    if (len != CONFIG_TOKEN_LEN ||
        strncmp(value, TOKEN_PREFIX, strlen(TOKEN_PREFIX)) != 0) {
      return "token must be the bbd_... token from the dashboard";
    }
    for (size_t i = strlen(TOKEN_PREFIX); i < len; i++) {
      if (!isxdigit((unsigned char)value[i])) {
        return "token must be the bbd_... token from the dashboard";
      }
    }
    return NULL;
  }

  if (strcmp(key, KEY_CERT) == 0) {
    return NULL;  // Checked when it's decoded.
  }

  if (strcmp(key, KEY_SPLASH) == 0) {
    if (len == 0 || strcmp(value, "random") == 0 ||
        effects_splash_from_name(value) >= 0) {
      return NULL;
    }
    return "splash must be plasma, greyscale, ripples, starfield, fire or random";
  }

  return "unknown setting (use ssid, password, url, server, token, cert or splash)";
}

static esp_err_t save(const char *key, const char *value) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err == ESP_OK) {
    if (value[0] == '\0' && strcmp(key, KEY_PASSWORD) != 0 &&
        strcmp(key, KEY_SSID) != 0) {
      err = nvs_erase_key(nvs, key);
      if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    } else {
      err = nvs_set_str(nvs, key, value);
    }
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    nvs_close(nvs);
  }
  return err;
}

int config_confirm_pairing(void) { return save(KEY_CONFIRMED, "1") != ESP_OK; }

// A change to what the device is paired with means the server hasn't
// accepted it yet: the next start shows the pairing animation.
static void pairing_changed(void) {
  if (save(KEY_CONFIRMED, "") != ESP_OK) {
    ESP_LOGW(TAG, "Could not reset the pairing state");
  }
}

int config_save_splash(const char *name) {
  if (validate(KEY_SPLASH, name) != NULL) return 1;
  return save(KEY_SPLASH, name) != ESP_OK;
}

// "set cert <base64 DER>": the server's certificate, which the device will
// trust and nothing else. It's sent as one line of base64 because the
// console reads a line at a time, and stored as PEM, which TLS wants.
static void cmd_set_cert(const char *b64) {
  static unsigned char der[CONFIG_CERT_DER_MAX];
  static char pem[CONFIG_CERT_MAX_LEN + 1];

  if (b64[0] == '\0') {
    esp_err_t err = save(KEY_CERT, "");
    if (err != ESP_OK) {
      printf(REPLY_ERR "could not remove cert: %s\n", esp_err_to_name(err));
    } else {
      pairing_changed();
      printf(REPLY_OK "cert removed\n");
    }
    return;
  }

  size_t der_len = 0;
  if (mbedtls_base64_decode(der, sizeof(der), &der_len,
                            (const unsigned char *)b64, strlen(b64)) != 0) {
    printf(REPLY_ERR "cert must be the certificate as base64 DER\n");
    return;
  }

  // Make sure it really is a certificate before trusting it.
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  int ret = mbedtls_x509_crt_parse_der(&crt, der, der_len);
  mbedtls_x509_crt_free(&crt);
  if (ret != 0) {
    printf(REPLY_ERR "that is not a valid certificate (-0x%04x)\n", -ret);
    return;
  }

  size_t pem_len = 0;
  if (mbedtls_pem_write_buffer(PEM_BEGIN, PEM_END, der, der_len,
                               (unsigned char *)pem, sizeof(pem),
                               &pem_len) != 0) {
    printf(REPLY_ERR "certificate is too large\n");
    return;
  }

  esp_err_t err = save(KEY_CERT, pem);
  if (err != ESP_OK) {
    printf(REPLY_ERR "could not save cert: %s\n", esp_err_to_name(err));
    return;
  }
  pairing_changed();
  char fp[96];
  fingerprint(der, der_len, fp);
  printf(REPLY_OK "cert saved, sha256 %s\n", fp);
}

static void cmd_set(const char *key, const char *value) {
  const char *problem = validate(key, value);
  if (problem) {
    printf(REPLY_ERR "%s\n", problem);
    return;
  }
  if (strcmp(key, KEY_CERT) == 0) {
    cmd_set_cert(value);
    return;
  }

  esp_err_t err = save(key, value);
  if (err != ESP_OK) {
    printf(REPLY_ERR "could not save %s: %s\n", key, esp_err_to_name(err));
    return;
  }

  if (strcmp(key, KEY_SERVER) == 0 || strcmp(key, KEY_TOKEN) == 0) {
    pairing_changed();
  }

  if (strcmp(key, KEY_SPLASH) == 0 && strcmp(value, "random") != 0) {
    int kind = effects_splash_from_name(value);
    gfx_set_splash(kind >= 0 ? kind : EFFECTS_SPLASH_PLASMA);
  }

  // Never echo the password or token back.
  printf(REPLY_OK "%s %s\n", key, value[0] || !strcmp(key, KEY_PASSWORD) ? "saved" : "removed");
}

static void cmd_show(void) {
  static struct device_config cfg;  // large (the cert); keep it off the stack
  if (config_load(&cfg)) {
    printf(REPLY_ERR "could not read settings\n");
    return;
  }
  printf(REPLY_OK "ssid: %s\n", cfg.ssid[0] ? cfg.ssid : "(not set)");
  printf(REPLY_OK "password: %s\n", cfg.password[0] ? "(set)" : "(not set)");
  printf(REPLY_OK "url: %s\n", cfg.url[0] ? cfg.url : "(not set)");
  printf(REPLY_OK "server: %s\n", cfg.server[0] ? cfg.server : "(not set)");
  printf(REPLY_OK "token: %s\n", cfg.token[0] ? "(set)" : "(not set)");
  char fp[96];
  if (!cfg.cert[0]) {
    printf(REPLY_OK "cert: (not set)\n");
  } else if (pem_fingerprint(cfg.cert, fp)) {
    printf(REPLY_OK "cert: (unreadable)\n");
  } else {
    printf(REPLY_OK "cert: sha256 %s\n", fp);
  }
  printf(REPLY_OK "splash: %s\n", cfg.splash[0] ? cfg.splash : "plasma (default)");
  printf(REPLY_OK "mode: %s\n", config_is_paired(&cfg) ? "paired" : "legacy");
  // Always last: tools/configure.py reads up to this line.
  printf(REPLY_OK "complete: %s\n", config_is_complete(&cfg) ? "yes" : "no");
}

// "demo pairing": replays the pairing animation with the stored
// certificate's fingerprint, or random digits if there isn't one.
static void cmd_demo_pairing(void) {
  static struct device_config cfg;  // large (the cert); keep it off the stack
  unsigned char fp[32];
  if (config_load(&cfg) || !cfg.cert[0] ||
      config_cert_fingerprint(cfg.cert, fp)) {
    esp_fill_random(fp, sizeof(fp));
  }
  gfx_demo_pairing(fp);
  printf(REPLY_OK "playing\n");
}

static void cmd_clear(void) {
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err == ESP_OK) {
    err = nvs_erase_all(nvs);
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    nvs_close(nvs);
  }
  if (err != ESP_OK) {
    printf(REPLY_ERR "could not clear settings: %s\n", esp_err_to_name(err));
    return;
  }
  printf(REPLY_OK "settings cleared\n");
}

static void cmd_help(void) {
  printf(REPLY_OK "commands:\n");
  printf(REPLY_OK "  show                  show current settings\n");
  printf(REPLY_OK "  set ssid <name>       set WiFi network name\n");
  printf(REPLY_OK "  set password <pass>   set WiFi password (blank = open)\n");
  printf(REPLY_OK "  set url <url>         set image URL (http/https), unpaired\n");
  printf(REPLY_OK "  set server <url>      pair: server's https://host:port\n");
  printf(REPLY_OK "  set token <token>     pair: device token from the dashboard\n");
  printf(REPLY_OK "  set cert <base64>     pair: server certificate (DER, base64)\n");
  printf(REPLY_OK "  set splash <style>    plasma, greyscale, ripples, starfield, fire, random\n");
  printf(REPLY_OK "  set <key>             (no value) removes url/server/token/cert/splash\n");
  printf(REPLY_OK "  demo secure|insecure  replay the splash's padlock finale\n");
  printf(REPLY_OK "  demo pairing          replay the pairing animation\n");
  printf(REPLY_OK "  clear                 erase all settings\n");
  printf(REPLY_OK "  reboot                restart to apply changes\n");
}

static void handle_line(char *line) {
  // Skip leading whitespace. Trailing whitespace is only trimmed for
  // commands other than "set", whose values (e.g. a password ending in a
  // space) must be kept exactly as sent.
  while (*line == ' ' || *line == '\t') line++;
  if (strncmp(line, "set ", 4) != 0) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
      line[--len] = '\0';
    }
  }
  if (line[0] == '\0') {
    return;
  }

  if (strcmp(line, "help") == 0) {
    cmd_help();
  } else if (strcmp(line, "show") == 0) {
    cmd_show();
  } else if (strcmp(line, "clear") == 0) {
    cmd_clear();
  } else if (strcmp(line, "demo secure") == 0 ||
             strcmp(line, "demo insecure") == 0) {
    gfx_demo_lock(strcmp(line, "demo secure") == 0 ? EFFECTS_LOCK_SECURE
                                                   : EFFECTS_LOCK_INSECURE);
    printf(REPLY_OK "playing\n");
  } else if (strcmp(line, "demo pairing") == 0) {
    cmd_demo_pairing();
  } else if (strcmp(line, "reboot") == 0) {
    printf(REPLY_OK "rebooting\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
  } else if (strncmp(line, "set ", 4) == 0) {
    // "set <key>" or "set <key> <value>". Exactly one space separates the
    // key from the value; everything after it is the value.
    char *key = line + 4;
    while (*key == ' ') key++;
    char *value = strchr(key, ' ');
    if (value) {
      *value++ = '\0';
    } else {
      value = key + strlen(key);  // "set password" => empty value
    }
    cmd_set(key, value);
  } else {
    printf(REPLY_ERR "unknown command (type help)\n");
  }
  fflush(stdout);
}

static void console_task(void *arg) {
  char line[CONSOLE_LINE_MAX + 1];
  size_t len = 0;
  bool overflow = false;

  for (;;) {
    uint8_t c;
    if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) {
      continue;
    }

    if (c == '\r' || c == '\n') {
      if (overflow) {
        printf(REPLY_ERR "line too long\n");
        fflush(stdout);
      } else if (len > 0) {
        line[len] = '\0';
        handle_line(line);
      }
      len = 0;
      overflow = false;
    } else if (c == '\b' || c == 0x7f) {
      if (len > 0) len--;
    } else if (len < CONSOLE_LINE_MAX) {
      line[len++] = (char)c;
    } else {
      overflow = true;
    }
  }
}

int config_console_start(void) {
  // Use the USB serial driver so we can read input. Log output keeps going
  // to USB too, now through the driver; if no computer is reading, the
  // driver drops output rather than blocking.
  // Workaround for an ESP-IDF 4.4 driver bug: installing the driver clears
  // the "packet received" interrupt without reading the packet. Anything the
  // computer sent during boot would then sit in the hardware FIFO, which
  // blocks all further input until the next reset. Discard it first.
  uint8_t discard[64];
  while (usb_serial_jtag_ll_rxfifo_data_available()) {
    usb_serial_jtag_ll_read_rxfifo(discard, sizeof(discard));
  }

  usb_serial_jtag_driver_config_t usb_cfg =
      USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
  esp_err_t err = usb_serial_jtag_driver_install(&usb_cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Could not start USB serial driver: %s",
             esp_err_to_name(err));
    return 1;
  }
  esp_vfs_usb_serial_jtag_use_driver();

  BaseType_t ret = xTaskCreate(console_task, "config_console",
                               CONSOLE_TASK_STACK_SIZE, NULL,
                               CONSOLE_TASK_PRIO, NULL);
  if (ret != pdPASS) {
    ESP_LOGE(TAG, "Could not start config console task");
    return 1;
  }
  return 0;
}
