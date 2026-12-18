// SPDX-License-Identifier: MIT
// A single read-only resource for testing TCP from a phone on the AP.
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char ok[] =
    "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
    "Cache-Control: no-store\r\nConnection: close\r\n\r\n"
    "<!doctype html><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>CedarMAC</title><h1>CedarMAC connected</h1>"
    "<p>Your phone reached the ESP32 over its local Wi-Fi network.</p>";
static const char missing[] = "HTTP/1.0 404 Not Found\r\nConnection: close\r\n\r\n";

static void respond(int fd)
{
    struct timeval timeout = {.tv_sec = 2};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    char request[1024];
    size_t used = 0;
    while (used < sizeof(request) - 1) {
        int n = recv(fd, request + used, sizeof(request) - 1 - used, 0);
        if (n <= 0) {
            return;
        }
        used += n;
        request[used] = 0;
        if (strstr(request, "\r\n\r\n")) {
            break;
        }
    }
    bool root = !strncmp(request, "GET / HTTP/1.", 13);
    const char *body = root ? ok : missing;
    size_t left = strlen(body);
    while (left) {
        int n = send(fd, body, left, 0);
        if (n <= 0) {
            return;
        }
        left -= n;
        body += n;
    }
    if (root) {
        ESP_LOGI("cedarmac-ap", "Served local test page");
    }
}

static void serve(void *arg)
{
    int server = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(server, NULL, NULL);
        if (fd >= 0) {
            respond(fd);
            close(fd);
        } else {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
}

esp_err_t softap_page_start(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return ESP_FAIL;
    }
    struct sockaddr_in local = {
        .sin_family = AF_INET, .sin_port = htons(80), .sin_addr.s_addr = inet_addr("192.168.4.1"),
    };
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) || listen(fd, 2) ||
        xTaskCreate(serve, "ap-page", 4096, (void *)(intptr_t)fd, 4, NULL) != pdPASS) {
        close(fd);
        return ESP_FAIL;
    }
    return ESP_OK;
}
