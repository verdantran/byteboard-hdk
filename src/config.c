#include "config.h"

#include <ctype.h>
#include <driver/usb_serial_jtag.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_vfs_dev.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <hal/usb_serial_jtag_ll.h>
#include <nvs.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "config";

#define NVS_NAMESPACE "config"
#define KEY_SSID "ssid"
#define KEY_PASSWORD "password"
#define KEY_URL "url"

#define CONSOLE_TASK_STACK_SIZE 4096
#define CONSOLE_TASK_PRIO 1
#define CONSOLE_LINE_MAX (CONFIG_URL_MAX_LEN + 16)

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
  nvs_close(nvs);
  return ret;
}

bool config_is_complete(const struct device_config *cfg) {
  // The password may be empty for an open network.
  return cfg->ssid[0] != '\0' && cfg->url[0] != '\0';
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
    if (strncmp(value, "http://", 7) != 0 &&
        strncmp(value, "https://", 8) != 0) {
      return "url must start with http:// or https://";
    }
    if (len > CONFIG_URL_MAX_LEN) {
      return "url is too long";
    }
    return NULL;
  }

  return "unknown setting (use ssid, password or url)";
}

static void cmd_set(const char *key, const char *value) {
  const char *problem = validate(key, value);
  if (problem) {
    printf(REPLY_ERR "%s\n", problem);
    return;
  }

  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err == ESP_OK) {
    err = nvs_set_str(nvs, key, value);
    if (err == ESP_OK) {
      err = nvs_commit(nvs);
    }
    nvs_close(nvs);
  }
  if (err != ESP_OK) {
    printf(REPLY_ERR "could not save %s: %s\n", key, esp_err_to_name(err));
    return;
  }

  // Never echo the password back.
  printf(REPLY_OK "%s saved\n", key);
}

static void cmd_show(void) {
  struct device_config cfg;
  if (config_load(&cfg)) {
    printf(REPLY_ERR "could not read settings\n");
    return;
  }
  printf(REPLY_OK "ssid: %s\n", cfg.ssid[0] ? cfg.ssid : "(not set)");
  printf(REPLY_OK "password: %s\n", cfg.password[0] ? "(set)" : "(not set)");
  printf(REPLY_OK "url: %s\n", cfg.url[0] ? cfg.url : "(not set)");
  printf(REPLY_OK "complete: %s\n", config_is_complete(&cfg) ? "yes" : "no");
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
  printf(REPLY_OK "  set url <url>         set image URL (http/https)\n");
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
