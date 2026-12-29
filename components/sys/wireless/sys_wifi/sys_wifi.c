/**
 * @file sys_wifi.c
 * @brief The board's Wi-Fi station (sys_wifi.md): ESP-IDF's esp_wifi / esp_netif driven by `wanted`.
 *
 * Three threads touch it: callers of the API (the router's work task, the boot), the default event loop (the driver's
 * events) and the board timers' task (the retry, `board_timer`). `g_wifi_lock` guards the state only and is never held
 * across a driver call; `g_wifi_ctl` serialises configure / connect / disconnect / scan and the scan's end, which stop
 * and start the driver. The driver itself is made at the first connect or scan (ensure_driver) and kept: a board that
 * never uses Wi-Fi pays nothing.
 */
#include "sys_wifi.h"

#include <stdio.h>
#include <string.h>

#include "board_mem.h"
#include "board_timer.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "kconfig/sys_wifi.h"
#include "utils.h"

/** @brief The log tag. */
#define TAG "wifi"

ERR_MODULE_DEFINE(MODULE_ID_WIFI, ERR_SYS_WIFI_MAP)

/** @brief Guards the fields of s_wifi (never held across a driver call). */
U_MUTEX_DEFINE(g_wifi_lock);
/** @brief Serialises configure, connect, disconnect and scan, which start and stop the driver. */
U_MUTEX_DEFINE(g_wifi_ctl);

/** @brief The station's state; every field under g_wifi_lock. */
static struct {
    char ssid[SYS_WIFI_SSID_MAX];
    char password[SYS_WIFI_PASSWORD_MAX];
    char ip[SYS_WIFI_IP_MAX];
    int32_t last_error;
    sys_wifi_state_t state;
    bool wanted;
    bool scanning;                       /**< From sys_wifi_scan to the scan's end (its SCAN_DONE, or apply's stop) */
    sys_wifi_ap_t aps[CONFIG_SYS_WIFI_SCAN_MAX]; /**< The last scan's networks, strongest first */
    size_t ap_count;
} s_wifi U_PSRAM_BSS;

/** @brief The networks of the scan being read out; the event loop's only (scan_done). */
static U_PSRAM_BSS sys_wifi_ap_t s_found[CONFIG_SYS_WIFI_SCAN_MAX];

/**
 * @brief Joins again after a drop or a refused try while wanted (once, CONFIG_SYS_WIFI_RETRY_MS later).
 * @param ctx Unused.
 */
static void retry_cb(void *ctx);
static board_timer_t s_retry = BOARD_TIMER(retry_cb, NULL); // the driver waits for its first use (ensure_driver)

/** @brief The driver's parts, made by ensure_driver at the first use and kept to the restart; under g_wifi_ctl. */
static bool s_events;      /**< the handlers on the default event loop */
static esp_netif_t *s_sta; /**< the station's network interface */
static bool s_driver;      /**< esp_wifi initialised, in RAM storage and STA mode */

/* ----------------------------------------------------------------------------
 * The driver's events
 * ------------------------------------------------------------------------- */

/**
 * @brief Whether the network is wanted (`s_wifi.wanted`, read under g_wifi_lock).
 * @return true while wanted.
 */
static bool is_wanted(void)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return s_wifi.wanted;
}

/**
 * @brief Asks the driver to join; a refusal is kept as the last error and tried again after the retry period. A retry
 * still to come is this one. Not while scanning: a join aborts the scan, and the scan's end joins (scan_done).
 */
static void try_join(void)
{
    if (sys_wifi_is_scanning()) {
        return;
    }
    board_timer_stop(&s_retry);
    esp_err_t rc = esp_wifi_connect();
    if (rc != ESP_OK) {
        U_MUTEX_GUARD(g_wifi_lock);
        s_wifi.last_error = (int32_t)rc;
        board_timer_once(&s_retry, CONFIG_SYS_WIFI_RETRY_MS);
    }
}

static void retry_cb(void *ctx)
{
    (void)ctx;
    if (is_wanted()) {
        try_join();
    }
}

/**
 * @brief Adds an access point to s_found: one entry per SSID (its strongest), the strongest CONFIG_SYS_WIFI_SCAN_MAX.
 * @param rec         The access point the driver reported.
 * @param[in,out] count Entries in s_found; grows by one when a new network fits.
 */
static void keep_ap(const wifi_ap_record_t *rec, size_t *count)
{
    size_t len = strnlen((const char *)rec->ssid, sizeof(rec->ssid));
    if (len == 0u || len >= SYS_WIFI_SSID_MAX) {
        return; // hidden
    }
    size_t at = *count;
    for (size_t i = 0; i < *count; i++) {
        if (strncmp(s_found[i].ssid, (const char *)rec->ssid, SYS_WIFI_SSID_MAX) == 0) {
            if (rec->rssi <= s_found[i].rssi) {
                return;
            }
            at = i;
            break;
        }
    }
    if (at == *count) {
        if (*count < CONFIG_SYS_WIFI_SCAN_MAX) {
            (*count)++;
        } else {
            at = *count - 1u; // the weakest, the list being sorted
            if (rec->rssi <= s_found[at].rssi) {
                return;
            }
        }
    }
    sys_wifi_ap_t ap = { .rssi = rec->rssi, .secured = (rec->authmode != WIFI_AUTH_OPEN) ? 1u : 0u };
    memcpy(ap.ssid, rec->ssid, len);
    while (at > 0u && s_found[at - 1u].rssi < ap.rssi) { // stronger first
        s_found[at] = s_found[at - 1u];
        at--;
    }
    s_found[at] = ap;
}

/**
 * @brief The scan's end: its networks become the results; then the radio stops again when not wanted, or the join it
 * held back goes on. A scan apply() ended by stopping the driver found nothing to show and leaves the driver to apply.
 */
static void scan_done(void)
{
    size_t count = 0;
    wifi_ap_record_t rec;
    while (esp_wifi_scan_get_ap_record(&rec) == ESP_OK) {
        keep_ap(&rec, &count);
    }
    (void)esp_wifi_clear_ap_list();

    U_MUTEX_GUARD(g_wifi_ctl);
    bool scanning;
    sys_wifi_state_t state;
    bool wanted;
    {
        U_MUTEX_GUARD(g_wifi_lock);
        scanning = s_wifi.scanning;
        if (scanning) {
            memcpy(s_wifi.aps, s_found, count * sizeof(s_found[0]));
            s_wifi.ap_count = count;
        }
        s_wifi.scanning = false;
        state = s_wifi.state;
        wanted = s_wifi.wanted;
    }
    if (!scanning) {
        return;
    }
    if (!wanted) {
        (void)esp_wifi_stop();
    } else if (state != SYS_WIFI_STATE_CONNECTED) {
        try_join();
    }
}

/**
 * @brief Whether a disconnect's reason is a leave: ASSOC_LEAVE, or STA_LEAVING, which the driver gives when a join in
 * progress is dropped.
 * @param reason A wifi_err_reason_t.
 * @return true for a leave.
 */
static bool is_leave(uint8_t reason)
{
    return reason == WIFI_REASON_ASSOC_LEAVE || reason == WIFI_REASON_STA_LEAVING;
}

/**
 * @brief Handles a WIFI_EVENT on the event loop: a scan's end, the station's start, or a lost connection (kept, retried).
 * @param id   The WIFI_EVENT_* id.
 * @param data The event's payload (wifi_event_sta_disconnected_t for a disconnect).
 */
static void on_wifi_event(int32_t id, const void *data)
{
    if (id == WIFI_EVENT_SCAN_DONE) {
        scan_done();
    } else if (id == WIFI_EVENT_STA_START) {
        if (is_wanted()) {
            try_join();
        }
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *evt = data;
        U_MUTEX_GUARD(g_wifi_lock);
        s_wifi.ip[0] = '\0';
        if (s_wifi.wanted) {
            // A leave may be the access point's or this module's own (apply, a scan while joining): the reason does not
            // say. The module leaves only when not connected: then it is no error to show. What joins next stops the
            // retry (try_join).
            if (!is_leave(evt->reason) || s_wifi.state == SYS_WIFI_STATE_CONNECTED) {
                s_wifi.last_error = (int32_t)evt->reason;
            }
            s_wifi.state = SYS_WIFI_STATE_CONNECTING;
            board_timer_once(&s_retry, CONFIG_SYS_WIFI_RETRY_MS);
        }
    }
}

/**
 * @brief Handles an IP_EVENT on the event loop: the IPv4 address on GOT_IP, its loss on LOST_IP.
 * @param id   The IP_EVENT_* id.
 * @param data The event's payload (ip_event_got_ip_t for GOT_IP).
 */
static void on_ip_event(int32_t id, const void *data)
{
    if (id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *evt = data;
        U_MUTEX_GUARD(g_wifi_lock);
        if (s_wifi.wanted) {
            (void)snprintf(s_wifi.ip, sizeof(s_wifi.ip), IPSTR, IP2STR(&evt->ip_info.ip));
            s_wifi.last_error = 0;
            s_wifi.state = SYS_WIFI_STATE_CONNECTED;
        }
    } else if (id == IP_EVENT_STA_LOST_IP) {
        U_MUTEX_GUARD(g_wifi_lock);
        s_wifi.ip[0] = '\0';
        if (s_wifi.state == SYS_WIFI_STATE_CONNECTED) {
            s_wifi.state = SYS_WIFI_STATE_CONNECTING;
        }
    }
}

/**
 * @brief The event loop's handler for the Wi-Fi and IP event bases; dispatches to on_wifi_event or on_ip_event.
 * @param arg  Unused.
 * @param base WIFI_EVENT or IP_EVENT.
 * @param id   The event id within `base`.
 * @param data The event's payload.
 */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        on_wifi_event(id, data);
    } else if (base == IP_EVENT) {
        on_ip_event(id, data);
    }
}

/* ----------------------------------------------------------------------------
 * Control (under g_wifi_ctl)
 * ------------------------------------------------------------------------- */

/**
 * @brief Turns an ESP-IDF status into an error.
 * @param rc The status of an ESP-IDF call.
 * @return NULL for ESP_OK, else ERR_WIFI_HW with the status.
 */
static err_h check_esp(esp_err_t rc)
{
    return (rc == ESP_OK) ? NULL : ERR_NEW(ERR_WIFI_HW, .esp_err = (int32_t)rc);
}

/**
 * @brief The driver, made at its first use (a connect or a scan) and kept: lwIP, the default event loop, the station's
 * interface and esp_wifi with their buffers and tasks. A part that failed is made again by the next call; the parts
 * made stay. Logs what it took of the internal heap.
 * @return NULL when the driver is up, else the error of the part that failed.
 */
static err_h ensure_driver(void)
{
    if (s_driver) {
        return NULL;
    }
    uint32_t before = board_mem_free_size(BOARD_MEM_INTERNAL);
    ERR_TRY(check_esp(esp_netif_init())); // a second call does nothing
    esp_err_t rc = esp_event_loop_create_default();
    if (rc != ESP_ERR_INVALID_STATE) {
        ERR_TRY(check_esp(rc));
    }
    if (!s_events) {
        ERR_TRY(check_esp(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL)));
        ERR_TRY(check_esp(esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL)));
        s_events = true;
    }
    if (s_sta == NULL) {
        s_sta = esp_netif_create_default_wifi_sta();
        if (s_sta == NULL) {
            return ERR_NEW(ERR_WIFI_NO_MEM);
        }
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ERR_TRY(check_esp(esp_wifi_init(&cfg)));
    rc = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (rc == ESP_OK) {
        rc = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (rc != ESP_OK) {
        (void)esp_wifi_deinit();
        return check_esp(rc);
    }
    s_driver = true;
    ESP_LOGI(TAG, "driver started: internal heap %u -> %u B free (largest block %u B), PSRAM %u B free",
             (unsigned)before, (unsigned)board_mem_free_size(BOARD_MEM_INTERNAL),
             (unsigned)board_mem_largest_free(BOARD_MEM_INTERNAL),
             (unsigned)board_mem_free_size(BOARD_MEM_SPIRAM));
    return NULL;
}

/**
 * @brief Stops the driver, then, when wanted, starts it on the set network (STA_START joins). The state moves at once:
 * CONNECTING when wanted, else OFF; a driver that does not start is left unwanted.
 * @return NULL, or the error of the driver's creation or start.
 */
static err_h apply(void)
{
    wifi_config_t cfg = { 0 };
    bool wanted;
    {
        U_MUTEX_GUARD(g_wifi_lock);
        wanted = s_wifi.wanted;
        s_wifi.state = wanted ? SYS_WIFI_STATE_CONNECTING : SYS_WIFI_STATE_OFF;
        s_wifi.scanning = false; // the stop below ends a scan
        s_wifi.ip[0] = '\0';
        memcpy(cfg.sta.ssid, s_wifi.ssid, strlen(s_wifi.ssid));
        memcpy(cfg.sta.password, s_wifi.password, strlen(s_wifi.password));
    }
    cfg.sta.threshold.authmode = (cfg.sta.password[0] != 0u) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;

    board_timer_stop(&s_retry);
    if (s_driver) {
        (void)esp_wifi_stop();
    }
    if (!wanted) {
        return NULL;
    }

    err_h err = ensure_driver();
    if (err == NULL) {
        esp_err_t rc = esp_wifi_set_config(WIFI_IF_STA, &cfg);
        if (rc == ESP_OK) {
            rc = esp_wifi_start();
        }
        err = check_esp(rc);
    }
    if (err != NULL) {
        U_MUTEX_GUARD(g_wifi_lock);
        s_wifi.wanted = false;
        s_wifi.state = SYS_WIFI_STATE_OFF;
        s_wifi.last_error = (err_tag(err) == ERR_WIFI_HW) ? ERR_DATA(err, ERR_WIFI_HW)->esp_err : (int32_t)ESP_ERR_NO_MEM;
    }
    return err;
}

/* ----------------------------------------------------------------------------
 * API
 * ------------------------------------------------------------------------- */

err_h sys_wifi_configure(const char *ssid, const char *password)
{
    if (ssid == NULL || password == NULL) {
        return ERR_NEW(ERR_WIFI_BAD_ARG);
    }
    size_t ssid_len = strlen(ssid);
    size_t pass_len = strlen(password);
    if (ssid_len == 0u || ssid_len >= SYS_WIFI_SSID_MAX || pass_len >= SYS_WIFI_PASSWORD_MAX) {
        return ERR_NEW(ERR_WIFI_BAD_ARG);
    }

    U_MUTEX_GUARD(g_wifi_ctl);
    bool wanted;
    {
        U_MUTEX_GUARD(g_wifi_lock);
        memset(s_wifi.ssid, 0, sizeof(s_wifi.ssid));
        memset(s_wifi.password, 0, sizeof(s_wifi.password));
        memcpy(s_wifi.ssid, ssid, ssid_len);
        memcpy(s_wifi.password, password, pass_len);
        wanted = s_wifi.wanted;
    }
    return wanted ? apply() : NULL;
}

err_h sys_wifi_connect(void)
{
    U_MUTEX_GUARD(g_wifi_ctl);
    {
        U_MUTEX_GUARD(g_wifi_lock);
        if (s_wifi.ssid[0] == '\0') {
            return ERR_NEW(ERR_WIFI_BAD_STATE, .state = (uint8_t)s_wifi.state);
        }
        if (s_wifi.wanted) {
            return NULL;
        }
        s_wifi.wanted = true;
        s_wifi.last_error = 0;
    }
    return apply();
}

err_h sys_wifi_disconnect(void)
{
    U_MUTEX_GUARD(g_wifi_ctl);
    {
        U_MUTEX_GUARD(g_wifi_lock);
        s_wifi.wanted = false;
    }
    return apply();
}

sys_wifi_state_t sys_wifi_get_state(void)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return s_wifi.state;
}

bool sys_wifi_is_connected(void)
{
    return sys_wifi_get_state() == SYS_WIFI_STATE_CONNECTED;
}

int32_t sys_wifi_get_last_error(void)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return s_wifi.last_error;
}

/**
 * @brief Copies `text` into `buf`, its NUL included.
 * @param[out] buf     Receives the text.
 * @param      max_len Size of `buf` in bytes.
 * @param      text    NUL-terminated text to copy.
 * @return NULL, ERR_WIFI_BAD_ARG for a NULL `buf`, or ERR_WIFI_BUF_TOO_SMALL when the text does not fit.
 */
static err_h copy_text(char *buf, size_t max_len, const char *text)
{
    if (buf == NULL) {
        return ERR_NEW(ERR_WIFI_BAD_ARG);
    }
    size_t needed = strlen(text) + 1u;
    if (needed > max_len) {
        return ERR_NEW(ERR_WIFI_BUF_TOO_SMALL, .needed_len = (uint32_t)needed, .buffer_len = (uint32_t)max_len);
    }
    memcpy(buf, text, needed);
    return NULL;
}

err_h sys_wifi_get_ip(char *buf, size_t max_len)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return copy_text(buf, max_len, s_wifi.ip);
}

err_h sys_wifi_get_ssid(char *buf, size_t max_len)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return copy_text(buf, max_len, s_wifi.ssid);
}

err_h sys_wifi_scan(void)
{
    U_MUTEX_GUARD(g_wifi_ctl);
    ERR_TRY(ensure_driver());
    bool running;
    bool connected;
    {
        U_MUTEX_GUARD(g_wifi_lock);
        if (s_wifi.scanning) {
            return NULL;
        }
        s_wifi.scanning = true;
        running = s_wifi.wanted; // the driver runs while wanted
        connected = (s_wifi.state == SYS_WIFI_STATE_CONNECTED);
    }
    board_timer_stop(&s_retry);
    esp_err_t rc = ESP_OK;
    if (!running) {
        rc = esp_wifi_start(); // not wanted: STA_START does not join
    } else if (!connected) {
        (void)esp_wifi_disconnect(); // a join in progress refuses a scan; scan_done joins again
    }
    if (rc == ESP_OK) {
        rc = esp_wifi_scan_start(NULL, false);
    }
    if (rc != ESP_OK) {
        {
            U_MUTEX_GUARD(g_wifi_lock);
            s_wifi.scanning = false;
        }
        if (!running) {
            (void)esp_wifi_stop();
        } else if (!connected) {
            board_timer_once(&s_retry, CONFIG_SYS_WIFI_RETRY_MS);
        }
        return ERR_NEW(ERR_WIFI_HW, .esp_err = (int32_t)rc);
    }
    return NULL;
}

bool sys_wifi_is_scanning(void)
{
    U_MUTEX_GUARD(g_wifi_lock);
    return s_wifi.scanning;
}

size_t sys_wifi_get_scan(sys_wifi_ap_t *aps, size_t max)
{
    U_MUTEX_GUARD(g_wifi_lock);
    size_t count = (s_wifi.ap_count < max) ? s_wifi.ap_count : max;
    memcpy(aps, s_wifi.aps, count * sizeof(aps[0]));
    return count;
}
