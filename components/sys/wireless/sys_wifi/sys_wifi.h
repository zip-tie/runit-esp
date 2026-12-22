/**
 * @file sys_wifi.h
 * @brief The board's Wi-Fi station (sys_wifi.md), one per board: the network it joins, kept joined while wanted (it
 * reconnects by itself). Sockets over it: sys_tcp.h.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sys_wifi_errors.h"

/** @brief The most bytes of an SSID, its NUL included (32 + 1, IEEE 802.11). */
#define SYS_WIFI_SSID_MAX 33u

/** @brief The most bytes of a password, its NUL included (64 + 1, WPA2). */
#define SYS_WIFI_PASSWORD_MAX 65u

/** @brief The most bytes of an IPv4 address as text, its NUL included. */
#define SYS_WIFI_IP_MAX 16u

/** @brief The most networks a scan keeps: the strongest, one per SSID. */
#define SYS_WIFI_SCAN_MAX 12u

/** @brief A network a scan found (packed: the SCAN_RESULTS answer is an array of these). */
typedef struct __attribute__((packed)) sys_wifi_ap {
    char ssid[SYS_WIFI_SSID_MAX]; /**< NUL-padded; hidden networks are left out */
    int8_t rssi;                  /**< Signal of its strongest access point, dBm */
    uint8_t secured;              /**< 1 when it asks for a password, 0 for an open network */
} sys_wifi_ap_t;

/** @brief The station's state, as sys_wifi_get_state reports it. */
//#ref-enum @alias Wi-Fi state
typedef enum sys_wifi_state {
    SYS_WIFI_STATE_OFF = 0,     //@alias Off @description Not wanted: the radio is stopped
    SYS_WIFI_STATE_CONNECTING,  //@alias Connecting @description Wanted: joining the network or waiting for its IP
    SYS_WIFI_STATE_CONNECTED    //@alias Connected @description Joined, with an IPv4 address
} sys_wifi_state_t;


/**
 * @brief Sets the network: `ssid` 1..32 characters, `password` 0..64 ("" = an open network). When connected or
 * connecting, it joins the new network at once.
 * @param ssid     Network name, NUL-terminated.
 * @param password Password, NUL-terminated; "" for an open network.
 * @return ERR_WIFI_BAD_ARG for a NULL argument or a length out of range, else the driver's error.
 */
err_h sys_wifi_configure(const char *ssid, const char *password);

/**
 * @brief Wants the network joined: starts joining and returns at once. Kept joined from then on: after a drop or a
 * failed try it tries again every CONFIG_SYS_WIFI_RETRY_MS, until sys_wifi_disconnect.
 * @return ERR_WIFI_BAD_STATE when no network is set, else the driver's error.
 */
err_h sys_wifi_connect(void);

/**
 * @brief Wants the network left: the radio stops. A socket over it is its owner's to close.
 * @return NULL; the result of the radio's stop is not reported.
 */
err_h sys_wifi_disconnect(void);

/**
 * @brief The station's state.
 * @return SYS_WIFI_STATE_OFF, SYS_WIFI_STATE_CONNECTING or SYS_WIFI_STATE_CONNECTED.
 */
sys_wifi_state_t sys_wifi_get_state(void);

/**
 * @brief Whether the board is on the network with an IPv4 address (SYS_WIFI_STATE_CONNECTED).
 * @return true when the state is SYS_WIFI_STATE_CONNECTED.
 */
bool sys_wifi_is_connected(void);

/**
 * @brief The last reason the network was lost (`wifi_err_reason_t`) or the driver's error; 0 once joined.
 * @return The last error code, 0 when there is none.
 */
int32_t sys_wifi_get_last_error(void);

/**
 * @brief The IPv4 address as text, "" when not connected.
 * @param[out] buf     Receives the NUL-terminated text.
 * @param      max_len Size of `buf` in bytes.
 * @return NULL, ERR_WIFI_BAD_ARG for a NULL `buf`, or ERR_WIFI_BUF_TOO_SMALL when the text does not fit.
 */
err_h sys_wifi_get_ip(char *buf, size_t max_len);

/**
 * @brief The network's SSID, "" when none is set.
 * @param[out] buf     Receives the NUL-terminated text.
 * @param      max_len Size of `buf` in bytes.
 * @return NULL, ERR_WIFI_BAD_ARG for a NULL `buf`, or ERR_WIFI_BUF_TOO_SMALL when the text does not fit.
 */
err_h sys_wifi_get_ssid(char *buf, size_t max_len);

/**
 * @brief Starts a scan of the networks in range and returns at once (a scan running already: nothing). Works in every
 * state: when off, the radio runs for the scan only; a join in progress waits for it and goes on after it.
 * sys_wifi_is_scanning tells when it is done.
 * @return NULL when the scan started, else ERR_WIFI_HW (the driver's error) or ERR_WIFI_NO_MEM.
 */
err_h sys_wifi_scan(void);

/**
 * @brief Whether a scan is running.
 * @return true from sys_wifi_scan until the scan's end.
 */
bool sys_wifi_is_scanning(void);

/**
 * @brief The networks the last scan found, strongest first, at most `max` (SYS_WIFI_SCAN_MAX are kept).
 * @param[out] aps Receives the networks, up to `max` entries.
 * @param      max Number of entries `aps` can hold.
 * @return How many were written.
 */
size_t sys_wifi_get_scan(sys_wifi_ap_t *aps, size_t max);
