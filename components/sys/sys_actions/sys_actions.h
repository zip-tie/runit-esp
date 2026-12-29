/**
 * @file sys_actions.h
 * @brief Stored command records (sys_actions.md): NVS-backed command lists replayed through router_route.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "sys_actions_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Records: lists of router commands stored in NVS under a 32-bit ID,
 * replayed through router_route (sys_actions.md). One store for everything the
 * board keeps as commands: the user's actions, the system's settings (log,
 * power), the default commands of each device, the project and the board's profile.
 *
 * A record is written whole by its client (begin, write, commit) and read back by offset, the image as it
 * was stored. Nothing replays by itself: the VM or the app calls RUN. A record
 * runs only on a router task: a remote RUN, or router_inject of a RUN frame
 * (sys_actions_request) from anywhere else. So a replay never interleaves with
 * live normal frames, and an urgent STOP still overtakes it.
 *
 * Image: frames back to back, each [u16 len LE][keys + payload] (what
 * router_route takes: no seq / flags), 1..CMD_DATA_MAX bytes.
 */

/**
 * @brief The firmware's version of stored records: every record is stored behind it, and one stored by another version
 * is never run (ERR_ACTION_FIRMWARE), the board's profile and project included. Bumped by hand with a change that gives
 * a stored frame another meaning (a module's key, an op, a frame's fields): the profile and the project are then
 * written again from the app.
 */
#define SYS_ACTIONS_FIRMWARE_VERSION 7u

/* ----------------------------------------------------------------------------
 * IDs: [class u8][index u24]. The one place they are assigned; never renumber.
 * 0 is "no record". Any client may write any class; the class only keeps the
 * ranges apart.
 * ------------------------------------------------------------------------- */

/** @brief Sentinel record ID meaning "no record". */
#define SYS_ACTIONS_ID_NONE 0u

/** @brief Record ID classes ([class u8][index u24]). */
//#ref-defines action_class @alias Action classes @prefix SYS_ACTIONS_CLASS_
#define SYS_ACTIONS_CLASS_USER    0x00u  //@alias Action @description the app's own actions
#define SYS_ACTIONS_CLASS_SYSTEM  0x01u  //@alias Settings @description settings of the system modules
#define SYS_ACTIONS_CLASS_DEVICE  0x02u  //@alias Device @description install and default commands
#define SYS_ACTIONS_CLASS_PROJECT 0x03u  //@alias Project @description stored project run list and sections
#define SYS_ACTIONS_CLASS_BOARD   0x04u  //@alias Board @description the board's profile: its buses, ports and devices

/** @brief Packs a class and 24-bit index into a 32-bit record ID. */
#define SYS_ACTIONS_ID(class, n) ((((uint32_t)(class)) << 24) | ((uint32_t)(n) & 0xFFFFFFu))

/** @brief Well-known system settings record IDs replayed at boot or on demand. */
//#ref-defines settings_record @alias Settings records @prefix SYS_ACTIONS_ID_
#define SYS_ACTIONS_ID_LOG             SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 1)  //@alias Log @description Log options: the CONFIG write
#define SYS_ACTIONS_ID_POWER_CFG       SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 2)  //@alias Power configuration @description Power configuration: the CONFIG write
#define SYS_ACTIONS_ID_POWER_PSU       SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 3)  //@alias Power supply @description Power supply: the PSU write
#define SYS_ACTIONS_ID_POWER_BATTERY   SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 4)  //@alias Battery @description Battery: the BATTERY write
#define SYS_ACTIONS_ID_POWER_RESPONSES SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 5)  //@alias Power responses @description Power responses: the MATRIX write
#define SYS_ACTIONS_ID_BLE             SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 6)  //@alias Bluetooth @description Bluetooth: the BLE providers (their characteristics) the app adds
#define SYS_ACTIONS_ID_DATA_MATRIX     SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 7)  //@alias Data matrix @description Provider roles and routes of the data
#define SYS_ACTIONS_ID_POWER_PD        SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 8)  //@alias USB-PD request @description USB-PD request: the PD write
#define SYS_ACTIONS_ID_LINKS           SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 9)  //@alias Links to boards @description The links to other boards, per board: the BLE central or the UART's CREATE, then the session's ATTACH
#define SYS_ACTIONS_ID_POWER_LAYOUT    SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 10) //@alias Power manager @description The project's power manager: its LAYOUT and a RAIL per rail, which start it
#define SYS_ACTIONS_ID_SCREENS         SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 11) //@alias Screens @description The project's screens: RENDER RESET, INSTALL and START, then the screens' NEW, ADD, SET and SHOW
#define SYS_ACTIONS_ID_WIFI            SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 12) //@alias Wi-Fi @description Wi-Fi STA credentials and link settings: WIFI CONFIG and CONNECT
#define SYS_ACTIONS_ID_MQTT            SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 13) //@alias MQTT @description MQTT broker configuration: MQTT CONFIG and CONNECT
#define SYS_ACTIONS_ID_MQTT_CHANNELS   SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_SYSTEM, 14) //@alias MQTT channels @description Custom MQTT providers (pub/sub channels) the project adds

/**
 * @brief The firmware's own actions: user-class records sys_actions_init() writes at every boot (sys_actions.md "Onboard
 * actions"), replacing what is stored under these IDs. An app stores its own actions under other IDs.
 */
//#ref-defines onboard_action @alias Onboard actions @prefix SYS_ACTIONS_ONBOARD_
#define SYS_ACTIONS_ONBOARD_RESUME     SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 1)  //@alias Resume all @description Resume every device
#define SYS_ACTIONS_ONBOARD_SUSPEND    SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 2)  //@alias Suspend all @description Suspend every device (outputs off)
#define SYS_ACTIONS_ONBOARD_RESET      SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 3)  //@alias Reset all @description Reset every device (newest first)
#define SYS_ACTIONS_ONBOARD_HARD_RESET SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, 4)  //@alias Hard reset @description Restart the board

/** @brief The project record: the list of RUN frames sys_project replays (sys_project.md). The other IDs of this class are sys_project's. */
#define SYS_ACTIONS_ID_PROJECT SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_PROJECT, 0)

/** @brief The board's profile (sys_board.md): the frames that create its buses, ports and devices, run at boot. */
#define SYS_ACTIONS_ID_BOARD SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_BOARD, 0)

/** @brief The record of device `dev` (its device ID, u16): install and default commands. */
#define SYS_ACTIONS_ID_DEVICE(dev) SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_DEVICE, dev)

/** @brief What INFO answers: a stored record (packed, little-endian) */
typedef struct __attribute__((packed)) {
  uint16_t bytes;  /**< Image size in bytes */
  uint16_t count;  /**< Frame count */
  uint32_t crc32;  /**< CRC-32 of image */
  uint8_t runs;    /**< 1: this firmware runs it; 0: another version stored it (ERR_ACTION_FIRMWARE) */
} sys_actions_info_t;

/**
 * @brief Opens the actions namespace (partition CONFIG_SYS_ACTIONS_PARTITION, made ready by nvs_store_init) and writes
 * the onboard actions. Boot, after nvs_store_init.
 * @return The error of opening the namespace or of an onboard action's store
 */
MUST_USE err_h sys_actions_init(void);

/**
 * @brief Runs a record now: every frame through router_route, in order. Answers are dropped. A failing frame is
 * wrapped in ERR_ACTION_STEP. With `keep_going` false the run stops at the first failure; with true it runs every
 * frame (the way to start a project: one failing device doesn't leave the rest unconfigured), reports each later
 * failure (err_report) and returns the first. Only on a router task (ERR_ACTION_WRONG_TASK otherwise); a RUN in a
 * record nests up to CONFIG_SYS_ACTIONS_MAX_DEPTH.
 * @param[in] id         The record's ID
 * @param[in] keep_going false: stop at the first failing frame; true: run every frame
 * @return ERR_ACTION_NOT_FOUND, ERR_ACTION_WRONG_TASK, or the (first) failing frame wrapped in ERR_ACTION_STEP
 */
MUST_USE err_h sys_actions_run(uint32_t id, bool keep_going);

/**
 * @brief Queues a RUN of `id` as the board's own command (router_inject), for
 * callers that aren't a router task (events, the VM). Never blocks.
 * NULL = queued, not done: the run's errors are reported by the router.
 * @param[in] id     The record's ID
 * @param[in] urgent Queue it as an urgent command
 * @return The error of queueing the RUN
 */
MUST_USE err_h sys_actions_request(uint32_t id, bool urgent);

/**
 * @brief Writes a whole image: begin, write in order, commit. Commit checks the length, the CRC and the framing, stores
 * the image (replacing a record with that ID) and closes the draft, also on failure. One draft at a time, owned by
 * the peer that began it (router_origin's src): a BEGIN replaces any open draft, so one left by a link that ended
 * never blocks; only the owner writes, commits or aborts it. The image is on the heap only while it is written.
 * @param[in] id  The record's ID
 * @param[in] len Image size in bytes
 * @return ERR_ACTION_TOO_BIG, ERR_NO_MEM
 */
MUST_USE err_h sys_actions_record_begin(uint32_t id, uint16_t len);

/**
 * @brief The next bytes of the caller's draft.
 * @param[in] offset Must equal the bytes written so far
 * @param[in] data   The bytes
 * @param[in] len    Number of bytes
 * @return ERR_ACTION_NO_DRAFT (none of the caller's: another BEGIN replaced it), ERR_BAD_OFFSET
 */
MUST_USE err_h sys_actions_record_write(uint16_t offset, const uint8_t* data, uint16_t len);

/**
 * @brief Checks the caller's draft (length, CRC, framing) and stores it; the draft is closed also on failure.
 * @param[in] crc32 CRC-32 of the whole image
 * @return ERR_ACTION_NO_DRAFT, the error of the check or of the store
 */
MUST_USE err_h sys_actions_record_commit(uint32_t crc32);

/**
 * @brief Stores a whole image from the firmware (the onboard actions), replacing a record with that ID. The
 * framing is checked like a commit's; nothing is written when the same image is already stored. Does not touch an
 * open draft.
 * @param[in] id    The record's ID
 * @param[in] image Frames back to back, each [u16 len LE][keys + payload]
 * @param[in] len   Image size in bytes
 * @return ERR_ACTION_BAD_FRAME for a damaged image, or the error of the store
 */
MUST_USE err_h sys_actions_set(uint32_t id, const uint8_t* image, uint16_t len);

/**
 * @brief Copies record `from` to `to` (replacing it); CONFIG_SYS_ACTIONS_MAX_BYTES applies. Nothing is written when
 * `to` already holds the same image.
 * @param[in] from The record to copy
 * @param[in] to   The record to write
 * @return ERR_ACTION_NOT_FOUND, or the error of the store
 */
MUST_USE err_h sys_actions_copy(uint32_t from, uint32_t to);

/** @brief Drops the caller's draft (nothing stored). No-op when it has none. */
void sys_actions_abort(void);

/**
 * @brief Reads size, frame count and CRC of a stored record, and whether this firmware runs it
 * @param[in]  id  The record's ID
 * @param[out] out Size, frame count, CRC-32, whether it runs
 * @return ERR_ACTION_NOT_FOUND, or the error of the read
 */
MUST_USE err_h sys_actions_info(uint32_t id, sys_actions_info_t* out);

/**
 * @brief Copies the stored image from byte `offset` into `buf`: as many bytes as are left, at most `cap` (`*len`; 0 at
 * the end). The mirror of an upload's writes; the image is what INFO's CRC covers.
 * @param[in]  id     The record's ID
 * @param[in]  offset Byte to start from
 * @param[out] buf    Buffer for the bytes
 * @param[in]  cap    Size of buf
 * @param[out] len    Number of bytes written
 * @return ERR_ACTION_NOT_FOUND, ERR_BAD_OFFSET for an offset past the image
 */
MUST_USE err_h sys_actions_read(uint32_t id, uint16_t offset, uint8_t* buf, uint32_t cap, uint32_t* len);

/**
 * @brief Called once per frame, in order: the frame exactly as recorded (keys + payload), borrowed.
 * @param frame The frame
 * @param len   Its size in bytes
 * @param last  true for the last frame of the record
 * @param ctx   The caller's context
 * @return An error stops the walk
 */
typedef err_h (*sys_actions_frame_f)(const uint8_t* frame, uint16_t len, bool last, void* ctx);

/**
 * @brief Walks a record frame by frame, as it was recorded or uploaded: `fn` for every frame, in order, until
 * one fails (that error is returned).
 * @param[in] id  The record's ID
 * @param[in] fn  Called for every frame
 * @param[in] ctx Passed to fn
 * @return ERR_ACTION_NOT_FOUND, ERR_ACTION_BAD_FRAME for a stored image that is damaged, or the error of fn
 */
MUST_USE err_h sys_actions_dump(uint32_t id, sys_actions_frame_f fn, void* ctx);

/**
 * @brief Removes a stored record
 * @param[in] id The record's ID
 * @return ERR_ACTION_NOT_FOUND, or the error of the store
 */
MUST_USE err_h sys_actions_remove(uint32_t id);

/**
 * @brief Removes every stored record, of every class (settings, devices, project, user), and drops a draft being
 * written. Stops at the first failing removal and returns its error; the records after it stay.
 * @return The error of the first failing removal
 */
MUST_USE err_h sys_actions_remove_all(void);

/**
 * @brief The stored IDs from `start` up, ascending, at most `cap` of them.
 * @param[in]  start First ID to list
 * @param[out] ids   Buffer for the IDs
 * @param[in]  cap   Size of ids
 * @param[out] count Set to the number written
 * @param[out] total Number of stored records (all IDs); may be NULL
 * @return The error of the read
 */
MUST_USE err_h sys_actions_list(uint32_t start, uint32_t* ids, uint16_t cap, uint16_t* count, uint16_t* total);

#ifdef __cplusplus
}
#endif
