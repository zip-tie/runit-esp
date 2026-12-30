/**
 * @file sys_watch.h
 * @brief Watches (sys_watch.md): reads run on this board every period (ADD, REMOVE, LIST of sys_watch_router), their
 * answers (all, or the changed ones) out of the port WATCH with the peer that added them, and the cached reads of
 * other boards made of them (sys_watch_read / sys_watch_stale).
 */

#pragma once

#include <stdint.h>

#include "cmd.h"
#include "err_record.h"
#include "sys_watch_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * Wire format (never renumber): the ADD head, the LIST row, the triggers. Entries go out of the module's port WATCH
 * (DATA_MATRIX_PORT(MODULE, MODULE_ID_WATCH)) as [hdr PUSH, MODULE_ID_WATCH][owner u8][id u8][status u8][data], to
 * the owner's session and to the raw outputs linked: whoever listens there keeps its own by `owner`.
 * ------------------------------------------------------------------------- */

/** @brief Base tick duration (ms) for watch periods and max_silence counters. */
//#ref-defines watch_tick @alias Watch tick @prefix SYS_WATCH_TICK_
#define SYS_WATCH_TICK_MS 10u  //@alias Tick @description The unit of a period and of max_silence (ms), the server timer step

/** @brief Largest entry the client keeps: an OK answer or an error record. */
#define SYS_WATCH_COPY_MAX ERR_RECORD_MAX
/** @brief Largest watched read command (bytes), including router key and dir. */
#define SYS_WATCH_READ_MAX 48u

/** @brief When a watch runs its read and when its entry goes out. */
//#ref-enum @alias Watch Trigger
typedef enum sys_watch_trigger_e : uint8_t {
  SYS_WATCH_PERIODIC = 0,   //@alias Periodic @description Every period: run read and send answer
  SYS_WATCH_ON_CHANGE = 1,  //@alias On change @description Every period: run read, send when CRC-32 differs from last sent or max_silence elapsed
} sys_watch_trigger_e;

/**
 * @brief ADD head: followed in OP_ADD by the read command (2..SYS_WATCH_READ_MAX bytes, dir == CMD_DIR_READ).
 * Packed, little-endian (consumed in place by CMD_HANDLER_TAIL).
 */
typedef struct __attribute__((packed)) {
  uint8_t id;            /**< Owner's watch id (1..255); ADD with an existing id replaces it */
  sys_watch_trigger_e trigger;
  uint16_t period;       /**< Ticks of SYS_WATCH_TICK_MS (>= 1) */
  uint16_t max_silence;  /**< Ticks (ON_CHANGE: send anyway after this many silent ticks; 0 = never) */
} sys_watch_head_t;

_Static_assert(sizeof(sys_watch_head_t) == 6, "sys_watch_head_t size");
_Static_assert(_Alignof(sys_watch_head_t) == 1, "sys_watch_head_t must be packed");

/** @brief LIST answer row: one per watch on this board. */
typedef struct __attribute__((packed)) {
  sys_watch_head_t head;  /**< Watch head configuration (id, trigger, period, max_silence) */
  uint8_t owner;          /**< Peer id receiving the watch's entries */
  uint8_t read_len;       /**< Length of the read command (the command bytes are not sent) */
} sys_watch_info_t;

_Static_assert(sizeof(sys_watch_info_t) == 8, "sys_watch_info_t size");

/* ----------------------------------------------------------------------------
 * Cached reads of another board (never block on the link)
 * ------------------------------------------------------------------------- */

/**
 * @brief Reads a remote value from the local watch cache (sys_watch.md "Cached reads"). Never blocks on the wire:
 * - First call for `(board, read)` claims a client slot and asynchronously sends WATCH ADD (ON_CHANGE, period
 *   CONFIG_SYS_WATCH_READ_PERIOD_MS, max_silence 2x), returning ERR_WATCH_NO_VALUE.
 * - Before the first PUSH entry after that ADD's OK, returns ERR_WATCH_NO_VALUE. After a write (sys_watch_stale())
 *   it returns the value from before the write until the first entry read after it arrives.
 * - Nothing newer than 3 * CONFIG_SYS_WATCH_READ_PERIOD_MS (no entry since ADD's OK, or the last one that old): the
 *   watch is added again and this read returns ERR_WATCH_STALE (it had an entry) or ERR_WATCH_NO_VALUE.
 * - An answer longer than SYS_WATCH_COPY_MAX returns ERR_CMD_OUT_FULL.
 * - If the latest entry was an error record from `board`, returns that chain wrapped in ERR_REMOTE{board, 0}.
 * - A read not read for CONFIG_SYS_WATCH_IDLE_MS is REMOVEd from `board` and its slot freed.
 *
 * @param[in]  board Remote board id.
 * @param[in]  read  Read command (`[key][CMD_DIR_READ][...]`, 2..SYS_WATCH_READ_MAX bytes).
 * @param[out] buf   Output buffer for cached answer.
 * @param[in]  cap   Capacity of `buf`.
 * @param[out] len   Cached answer length (set before ERR_CMD_BAD_LEN check if `cap` is too small).
 * @return NULL on cached hit; ERR_BAD_ARG, ERR_WATCH_NOT_READ, ERR_FULL, ERR_WATCH_NO_VALUE,
 *         ERR_WATCH_STALE, ERR_CMD_OUT_FULL, ERR_CMD_BAD_LEN, or ERR_REMOTE chain from a failed remote read.
 */
MUST_USE err_h sys_watch_read(uint8_t board, cmd_in_t read, void* buf, uint32_t cap, uint32_t* len);

/**
 * @brief Reads anew every cached read on `board` whose command shares `write.data[0]` (router key) and
 * `write.data[2 .. 2 + target_len - 1]`: its watch is added again. The entries taken after that ADD's OK were read
 * after the write, and the first comes at once. The value held is served until then, an error held is dropped. Call
 * when a write's answer arrives from `board`.
 * @param[in] board      Remote board id.
 * @param[in] write      The completed write command.
 * @param[in] target_len Bytes after `dir` identifying the target (e.g. 2 for device id, 0 to match key only).
 */
void sys_watch_stale(uint8_t board, cmd_in_t write, uint32_t target_len);

/* ----------------------------------------------------------------------------
 * What a peer may watch
 * ------------------------------------------------------------------------- */

/**
 * @brief Checks a read a peer wants watched, at its ADD: the read runs later as this board's own command, so whoever
 * would refuse it to the peer refuses it here. On the caller's task, with no lock held.
 * @param[in] read  The read command (`[key][CMD_DIR_READ][...]`, 2..SYS_WATCH_READ_MAX bytes).
 * @param[in] owner The peer: a board or a client.
 * @return NULL to watch it; an error to refuse the ADD with.
 */
typedef err_h (*sys_watch_check_f)(cmd_in_t read, uint8_t owner);

/**
 * @brief Sets the check of ADD. Boot only, one (sys_device_remote).
 * @param[in] fn The check; valid for good.
 */
void sys_watch_set_check(sys_watch_check_f fn);

#ifdef __cplusplus
}
#endif
