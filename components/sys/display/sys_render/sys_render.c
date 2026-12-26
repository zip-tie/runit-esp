/**
 * @file sys_render.c
 * @brief The render adapter (sys_render): the state of one installed display, the checks of the
 *        arguments of install and set_rotation, and the acquiring and releasing of what the engine
 *        runs on (its pool, the draw buffers, its display). The engine itself (sys_render_driver)
 *        and the memory (board_mem_*) are reached only through their interfaces.
 */
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "board_time.h"
#include "sys_device.h"
#include "sys_device_events.h"
#include "kconfig/sys_render.h"
#include "sys_render/internal/sys_render_internal.h"
#include "sys_render/sys_render.h"
#include "sys_render/sys_render_lane.h"
#include "board_mem.h"
#include "sys_render/sys_render_interface.h"
#include "utils.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* The LVGL pool prefers PSRAM, the draw buffers fast internal DMA RAM (software rendering at SRAM
 * speed); each falls back to the other memory: a board without PSRAM, internal RAM tight. A board
 * whose DMA cannot read PSRAM (classic ESP32) gives no fallback buffer (board_mem_alloc: NULL). */
#define RENDER_POOL_CAPS     BOARD_MEM_SPIRAM
#define RENDER_POOL_FALLBACK BOARD_MEM_INTERNAL
#define RENDER_BUF_CAPS      (BOARD_MEM_INTERNAL | BOARD_MEM_DMA)
#define RENDER_BUF_FALLBACK  (BOARD_MEM_SPIRAM | BOARD_MEM_DMA)

ERR_MODULE_DEFINE(MODULE_ID_RENDER, ERR_SYS_RENDER_MAP)

_Static_assert(CONFIG_SYS_RENDER_QUEUE_SIZE % 4 == 0, "SYS_RENDER_QUEUE_SIZE must be a multiple of 4");

/** @brief Bytes of a pixel of the only format drawn (SYS_DISPLAY_FORMAT_RGB565_SWAPPED) */
#define BYTES_PER_PIXEL 2u

/** @brief The panel as install reads it: native size, the draw buffer and the first rotation */
typedef struct {
    uint16_t width;      /**< Native width of the panel (orientation 0), px */
    uint16_t height;     /**< Native height of the panel (orientation 0), px */
    uint32_t buf_bytes;  /**< Size of one draw buffer */
    uint8_t format;      /**< sys_display_format_e */
    uint8_t orientation; /**< sys_display_orientation_e the panel is in */
} panel_t;

/** @brief How many events of the display's life the adapter listens to */
#define SUB_COUNT 4u

/** @brief What the listener flagged for the render task: the display was suspended or resumed */
#define BIT_STATE 0x01u
/** @brief What the listener flagged for the render task: the display was reset */
#define BIT_RESET 0x02u
/** @brief What the listener flagged for the render task: the display was removed */
#define BIT_GONE 0x04u

/** @brief The one instance of the adapter */
typedef struct {
    sys_render_state_e state;        /**< EMPTY until install worked */
    sys_render_install_t install;    /**< What install was given */
    uint8_t rotation;                /**< sys_display_orientation_e */
    bool engine_up;                  /**< The engine's init worked: deinit is due */
    void *pool;                      /**< The engine's pool */
    void *buf[2];                    /**< The draw buffers; the second NULL when
                                          CONFIG_SYS_RENDER_BUF_COUNT is 1 */
    void *display;                   /**< The engine's display */
    uint16_t sub[SUB_COUNT];         /**< Handles of the subscriptions */
    uint8_t subs;                    /**< How many subscriptions were made */
    bool flush_pending;              /**< A flush was accepted and its end not yet taken */
    bool refusal_reported;           /**< A refusal was reported: the next ones are not, until one
                                          goes through */
    bool redraw; /**< A flush was lost: the whole screen again after the round */
} render_t;

/** @brief The adapter's one instance: its state, install args, engine objects and draw buffers */
static render_t s;

/** @brief What the listener flagged, taken by the render task (BIT_*) */
static uint8_t s_bits;

/** @brief The last round drew something: set by the engine's flush, taken by the render task's loop, both on that task */
static bool s_drew;

/** @brief The display events the adapter listens to: SUSPENDED, RESUMED, RESET, REMOVED */
static const uint32_t k_device_events[SUB_COUNT] = {SYS_DEVICE_EV_SUSPENDED, SYS_DEVICE_EV_RESUMED,
                                                    SYS_DEVICE_EV_RESET, SYS_DEVICE_EV_REMOVED};

/** @brief The state last published as RENDER_EV_STATE_CHANGED (EMPTY at boot) */
static sys_render_state_e s_state_pub = SYS_RENDER_STATE_EMPTY;

/** @brief The render lock: taken by the adapter's functions and by sys_render_lock() */
U_RECURSIVE_MUTEX_DEFINE(s_lock);
/** @brief The end of the flush in flight: given by the display's done (ISR), taken by wait */
U_BINARY_SEM_DEFINE(s_flush_done);
/** @brief The render task: started by the first install, runs the lane's commands and sys_render_task_step */
U_TASK_DEFINE(s_task, CONFIG_SYS_RENDER_TASK_STACK);
/** @brief The commands of the render lane that wait for the render task */
U_RINGBUFFER_PSRAM_DEFINE(sys_render_rb, CONFIG_SYS_RENDER_QUEUE_SIZE, RINGBUF_TYPE_NOSPLIT);
/** @brief The render task's answer to a command of the lane */
static U_PSRAM_BSS uint8_t s_answer[CMD_FRAME_MAX];

static void finish_flush(bool reset_on_timeout);
static void start_task(void);

/**
 * @brief Wakes the render task (from a task, not an ISR): commands or bits to handle, or drawing to start.
 * @return false when it has not started: nothing was installed yet
 */
static bool wake_task(void)
{
    if (s_task == NULL) {
        return false;
    }
    (void)xTaskNotifyGive(s_task);
    return true;
}

const router_lane_t sys_render_lane = {.rb = &sys_render_rb, .wake = wake_task};

static uint32_t tick_ms(void)
{
    return (uint32_t)board_time_uptime_ms();
}

/** @brief Frees all that install made and brings the adapter back to EMPTY */
static void release(void)
{
    finish_flush(false); /* the buffers are freed below: no transfer may still read them */
    if (s.display != NULL) {
        sys_render_driver.display_delete(s.display);
    }
    if (s.engine_up) {
        sys_render_driver.deinit();
    }
    for (uint32_t i = 0; i < CONFIG_SYS_RENDER_BUF_COUNT; i++) {
        board_mem_free(s.buf[i]);
    }
    board_mem_free(s.pool);
    for (uint8_t i = 0; i < s.subs; i++) {
        err_free(sys_event_unsubscribe(s.sub[i]));
    }
    memset(&s, 0, sizeof(s));
    s.state = SYS_RENDER_STATE_EMPTY;
    __atomic_store_n(&s_bits, 0, __ATOMIC_RELAXED);
}

/**
 * @brief Sets the state. A state other than the last published one is published (deferred); RUNNING
 * wakes the render task.
 * @param[in] state The new state
 */
static void set_state(sys_render_state_e state)
{
    s.state = state;
    if (state != s_state_pub) {
        s_state_pub = state;
        err_report(SYS_EVENT_PUBLISH_DEFER(RENDER_EV_STATE_CHANGED, 0, 0, .state = (uint8_t)state));
    }
    if (state == SYS_RENDER_STATE_RUNNING) {
        (void)wake_task();
    }
}

/**
 * @brief Checks the refresh rate and the pool size against their config ranges (both ends allowed).
 * @param[in] in The install args
 * @return ERR_RENDER_REFRESH_HZ_OUT_OF_RANGE, ERR_RENDER_HEAP_BYTES_OUT_OF_RANGE, or NULL
 */
static err_h check_install_args(const sys_render_install_t *in)
{
    ERR_CHECK_IN_RANGE(in->refresh_hz, CONFIG_SYS_RENDER_REFRESH_HZ_MIN, CONFIG_SYS_RENDER_REFRESH_HZ_MAX,
                       ERR_RENDER_REFRESH_HZ_OUT_OF_RANGE, .refresh_hz = in->refresh_hz,
                       .min = CONFIG_SYS_RENDER_REFRESH_HZ_MIN, .max = CONFIG_SYS_RENDER_REFRESH_HZ_MAX);
    ERR_CHECK_IN_RANGE(in->heap_bytes, CONFIG_SYS_RENDER_HEAP_BYTES_MIN, CONFIG_SYS_RENDER_HEAP_BYTES_MAX,
                       ERR_RENDER_HEAP_BYTES_OUT_OF_RANGE, .heap_bytes = in->heap_bytes,
                       .min = CONFIG_SYS_RENDER_HEAP_BYTES_MIN, .max = CONFIG_SYS_RENDER_HEAP_BYTES_MAX);
    return NULL;
}

/**
 * @brief Reads GEOMETRY and ORIENTATION of the display and sizes the draw buffer.
 * @param[in] id The display
 * @param[out] panel Its native size, format, orientation and draw buffer size
 * @return The display's error, ERR_RENDER_PIXEL_FORMAT_UNSUPPORTED, ERR_RENDER_ROW_EXCEEDS_FLUSH_MAX, or NULL
 */
static err_h read_panel(uint8_t id, panel_t *panel)
{
    display_geometry_t geometry;
    uint8_t orientation = 0;

    err_h e = SYS_DISPLAY_READ(id, OP_GEOMETRY, &geometry);
    if (e != NULL) {
        return e;
    }
    e = sys_display_get_orientation(id, &orientation);
    if (e != NULL) {
        return e;
    }
    ERR_CHECK(geometry.format == SYS_DISPLAY_FORMAT_RGB565_SWAPPED,
              ERR_RENDER_PIXEL_FORMAT_UNSUPPORTED, .id = id, .format = geometry.format);

    /* GEOMETRY is in the current orientation: at 90 and 270 deg its sides are the native ones
       swapped */
    const bool turned =
        (orientation == SYS_DISPLAY_ORIENTATION_90) || (orientation == SYS_DISPLAY_ORIENTATION_270);
    panel->width = turned ? geometry.height : geometry.width;
    panel->height = turned ? geometry.width : geometry.height;
    panel->format = geometry.format;
    panel->orientation = orientation;

    const uint32_t row = (uint32_t)panel->width * BYTES_PER_PIXEL;
    ERR_CHECK(geometry.flush_max >= row, ERR_RENDER_ROW_EXCEEDS_FLUSH_MAX, .id = id,
              .flush_max = geometry.flush_max, .row = row);
    uint32_t lines = geometry.flush_max / row;
    lines = lines < CONFIG_SYS_RENDER_BUF_LINES ? lines : CONFIG_SYS_RENDER_BUF_LINES;
    panel->buf_bytes = row * lines;
    return NULL;
}

/**
 * @brief Makes the ERR_RENDER_ALLOC_FAILED error for `bytes` of memory of `caps`, with the largest free
 * block of `caps` left in it.
 * @param[in] bytes The size asked for
 * @param[in] caps BOARD_MEM_* the block had to be
 * @return ERR_RENDER_ALLOC_FAILED
 */
static err_h alloc_failed(uint32_t bytes, uint32_t caps)
{
    return ERR_NEW(ERR_RENDER_ALLOC_FAILED, .bytes = bytes, .free = board_mem_largest_free(caps));
}

/**
 * @brief A block of `caps`, else one of `fallback`.
 * @param[in] bytes The size of the block
 * @param[in] caps BOARD_MEM_* asked for first
 * @param[in] fallback BOARD_MEM_* asked for when `caps` gives NULL
 * @return The block, or NULL when neither gives one
 */
static void *take(uint32_t bytes, uint32_t caps, uint32_t fallback)
{
    void *block = board_mem_alloc(bytes, caps);
    return block != NULL ? block : board_mem_alloc(bytes, fallback);
}

/* ---- flush (not in TDD) ---- */

/**
 * @brief The display's done, from the transfer-done ISR: only gives the semaphore.
 * @param[in] ctx Unused
 */
static void on_flush_done(void *ctx)
{
    (void)ctx;
    BaseType_t woken = pdFALSE;
    (void)xSemaphoreGiveFromISR(s_flush_done, &woken);
    portYIELD_FROM_ISR(woken);
}

/**
 * @brief The engine's flush: hands the window to the display; a refusal ends the flush now.
 * @param[in] ctx Unused
 * @param[in] w Where the pixels go
 * @param[in] px The pixels of the window
 * @param[in] len Bytes of the window
 */
static void on_flush(void *ctx, const display_window_t *w, const void *px, uint32_t len)
{
    (void)ctx;
    s_drew = true;
    (void)xSemaphoreTake(s_flush_done, 0); /* an end that came after its timeout is not this flush's */
    err_h e = sys_display_flush(s.install.display, px, len, w, on_flush_done, NULL);
    s.flush_pending = (e == NULL);
    if (e == NULL) {
        s.refusal_reported = false;
        return;
    }
    s.redraw = true;
    if (s.refusal_reported) {
        err_free(e);
    } else {
        s.refusal_reported = true;
        err_report(e);
    }
}

/**
 * @brief Waits for the end of the flush in flight, if any. On its timeout: reported, and with
 * reset_on_timeout the display is reset (its RESET event turns the panel back and redraws)
 * @param[in] reset_on_timeout Whether a timeout also resets the display
 */
static void finish_flush(bool reset_on_timeout)
{
    if (!s.flush_pending) {
        return;
    }
    s.flush_pending = false;
    if (xSemaphoreTake(s_flush_done, MSEC(CONFIG_SYS_RENDER_FLUSH_TIMEOUT_MS)) == pdTRUE) {
        return;
    }
    err_report(ERR_NEW(ERR_DISPLAY_FLUSH_TIMEOUT, .id = s.install.display,
                       .timeout_ms = CONFIG_SYS_RENDER_FLUSH_TIMEOUT_MS));
    if (reset_on_timeout) {
        err_report(SYS_DEVICE_SET(s.install.display, CONTRACT_SYS_DEVICE, OP_RESET));
        s.redraw = true;
    }
}

/**
 * @brief The engine's wait: the end of the flush (or its timeout), then the engine goes on.
 * @param[in] ctx Unused
 */
static void on_flush_wait(void *ctx)
{
    (void)ctx;
    finish_flush(true);
    sys_render_driver.display_flush_ready(s.display);
}

/**
 * @brief Takes the pool and the draw buffers, starts the engine and makes its display.
 * @param[in] in The install args
 * @param[in] panel The panel as read_panel found it
 * @return ERR_RENDER_ALLOC_FAILED when the pool, a buffer or the display cannot be made, else NULL
 */
static err_h acquire(const sys_render_install_t *in, const panel_t *panel)
{
    s.pool = take(in->heap_bytes, RENDER_POOL_CAPS, RENDER_POOL_FALLBACK);
    if (s.pool == NULL) {
        return alloc_failed(in->heap_bytes, RENDER_POOL_FALLBACK);
    }
    sys_render_driver.set_pool(s.pool, in->heap_bytes);
    if (!sys_render_driver.init(tick_ms)) {
        return alloc_failed(in->heap_bytes, RENDER_POOL_FALLBACK);
    }
    s.engine_up = true;

    for (uint32_t i = 0; i < CONFIG_SYS_RENDER_BUF_COUNT; i++) {
        s.buf[i] = take(panel->buf_bytes, RENDER_BUF_CAPS, RENDER_BUF_FALLBACK);
        if (s.buf[i] == NULL) {
            return alloc_failed(panel->buf_bytes, RENDER_BUF_CAPS);
        }
    }

    /* nothing is drawn before start: the engine's round runs only in RUNNING */
    const sys_render_display_cfg_t cfg = {.w = panel->width,
                                          .h = panel->height,
                                          .format = panel->format,
                                          .buf1 = s.buf[0],
                                          .buf2 = s.buf[1],
                                          .buf_bytes = panel->buf_bytes,
                                          .refresh_ms = 1000u / in->refresh_hz,
                                          .flush = on_flush,
                                          .wait = on_flush_wait,
                                          .ctx = NULL};
    s.display = sys_render_driver.display_create(&cfg);
    if (s.display == NULL) {
        /* the engine does not say how much its display needed: bytes 0 */
        return ERR_NEW(ERR_RENDER_ALLOC_FAILED, .bytes = 0,
                       .free = sys_render_driver.pool_free_biggest());
    }
    return NULL;
}

/**
 * @brief Flags what happened to the display; the render task does the rest.
 * @param[in] event The device event (its source and tag)
 * @param[in] ctx Unused
 * @return NULL
 */
static err_h on_device_event(const sys_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->key.source != SYS_DEVICE_ID_NONE && event->key.source != s.install.display) {
        return NULL;
    }
    uint8_t bit = BIT_STATE;
    if (event->key.tag == SYS_DEVICE_EV_RESET) {
        bit = BIT_RESET;
    } else if (event->key.tag == SYS_DEVICE_EV_REMOVED) {
        bit = BIT_GONE;
    }
    __atomic_fetch_or(&s_bits, bit, __ATOMIC_RELAXED);
    (void)wake_task();
    return NULL;
}

/**
 * @brief Subscribes to the display's SUSPENDED, RESUMED, RESET and REMOVED events.
 * @return The error of a subscription, or NULL
 */
static err_h subscribe_events(void)
{
    for (uint8_t i = 0; i < SUB_COUNT; i++) {
        ERR_TRY(sys_event_subscribe(SYS_EVENT_FILTER(k_device_events[i]), on_device_event, NULL,
                                    SYS_EVENT_RUN_INLINE, &s.sub[i]));
        s.subs++;
    }
    return NULL;
}

/** @brief Puts the panel in the rotation the adapter keeps */
static void turn_panel(void)
{
    err_report(sys_display_set_orientation(s.install.display, s.rotation));
}

/** @brief SUSPENDED or RESUMED: the state follows the display's INFO */
static void handle_state_bit(void)
{
    sys_device_info_t info;
    err_h e = SYS_DEVICE_GET(s.install.display, CONTRACT_SYS_DEVICE, OP_INFO, &info);
    if (e != NULL) {
        err_report(e);
        return;
    }
    if (info.suspended != 0) {
        if (s.state == SYS_RENDER_STATE_RUNNING) {
            set_state(SYS_RENDER_STATE_PAUSED);
        }
    } else if (s.state == SYS_RENDER_STATE_PAUSED) {
        turn_panel();
        sys_render_driver.invalidate_screen();
        set_state(SYS_RENDER_STATE_RUNNING);
    }
}

/** @brief The display was reset: its rotation again, and a redraw while drawing */
static void handle_reset_bit(void)
{
    if (s.state == SYS_RENDER_STATE_PAUSED) {
        return;
    }
    turn_panel();
    if (s.state == SYS_RENDER_STATE_RUNNING) {
        sys_render_driver.invalidate_screen();
    }
}

/** @brief Announces the reset, frees all and brings the adapter back to EMPTY */
static void drop_adapter(void)
{
    err_report(SYS_EVENT_PUBLISH(RENDER_EV_RESET, 0, 0));
    release();
    set_state(SYS_RENDER_STATE_EMPTY);
}

void sys_render_lock(void)
{
    (void)xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}

void sys_render_unlock(void)
{
    const bool wake = (s.state == SYS_RENDER_STATE_RUNNING) && (s_task != NULL) &&
                      (xTaskGetCurrentTaskHandle() != s_task);
    (void)xSemaphoreGiveRecursive(s_lock);
    if (wake) {
        (void)wake_task();
    }
}

err_h sys_render_install(const sys_render_install_t *install)
{
    ERR_CHECK(install != NULL, ERR_NULL_PTR);
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state == SYS_RENDER_STATE_EMPTY, ERR_RENDER_ALREADY_INSTALLED);
    ERR_TRY(check_install_args(install));

    panel_t panel = {0};
    ERR_TRY(read_panel(install->display, &panel));
    start_task();
#ifdef ESP_PLATFORM
    if (s_task == NULL) {
        return alloc_failed(CONFIG_SYS_RENDER_TASK_STACK, BOARD_MEM_INTERNAL);
    }
#endif
    s.install = *install;
    err_h e = acquire(install, &panel);
    if (e == NULL) {
        e = subscribe_events();
    }
    if (e != NULL) {
        release();
        return e;
    }
    sys_render_driver.display_set_rotation(s.display, panel.orientation);
    s.rotation = panel.orientation;
    set_state(SYS_RENDER_STATE_STOPPED);
    return NULL;
}

err_h sys_render_get_install(sys_render_install_t *out)
{
    ERR_CHECK(out != NULL, ERR_NULL_PTR);
    U_RMUTEX_GUARD(s_lock);
    if (s.state == SYS_RENDER_STATE_EMPTY) {
        memset(out, 0, sizeof(*out));
        out->display = SYS_DEVICE_ID_NONE;
    } else {
        *out = s.install;
    }
    return NULL;
}

err_h sys_render_start(void)
{
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    if (s.state != SYS_RENDER_STATE_STOPPED) {
        return NULL;
    }
    sys_device_info_t info;
    ERR_TRY(SYS_DEVICE_GET(s.install.display, CONTRACT_SYS_DEVICE, OP_INFO, &info));
    if (info.suspended != 0) {
        set_state(SYS_RENDER_STATE_PAUSED);
        return NULL;
    }
    sys_render_driver.invalidate_screen();
    set_state(SYS_RENDER_STATE_RUNNING);
    return NULL;
}

err_h sys_render_stop(void)
{
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    finish_flush(true); /* the last flush ends before the loop stops */
    set_state(SYS_RENDER_STATE_STOPPED);
    return NULL;
}

err_h sys_render_reset(void)
{
    U_RMUTEX_GUARD(s_lock);
    if (s.state == SYS_RENDER_STATE_EMPTY) {
        return NULL;
    }
    drop_adapter();
    return NULL;
}

err_h sys_render_set_rotation(uint8_t rotation)
{
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    ERR_CHECK_RANGE(rotation, SYS_DISPLAY_ORIENTATION_0, SYS_DISPLAY_ORIENTATION_270);
    finish_flush(true); /* the panel turns between flushes, never during one */
    /* a suspended panel takes the rotation when it resumes: only the engine turns now */
    if (s.state != SYS_RENDER_STATE_PAUSED) {
        ERR_TRY(sys_display_set_orientation(s.install.display, rotation));
    }
    sys_render_driver.display_set_rotation(s.display, rotation);
    s.rotation = rotation;
    err_report(SYS_EVENT_PUBLISH_DEFER(RENDER_EV_ROTATION_CHANGED, 0, 0, .rotation = rotation));
    (void)wake_task();
    return NULL;
}

err_h sys_render_get_rotation(uint8_t *out)
{
    ERR_CHECK(out != NULL, ERR_NULL_PTR);
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    *out = s.rotation;
    return NULL;
}

err_h sys_render_get_state(uint8_t *out)
{
    ERR_CHECK(out != NULL, ERR_NULL_PTR);
    U_RMUTEX_GUARD(s_lock);
    *out = (uint8_t)s.state;
    return NULL;
}

err_h sys_render_pool_check(uint32_t need)
{
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    const uint32_t largest = sys_render_driver.pool_free_biggest();
    ERR_CHECK((uint64_t)largest >= (uint64_t)need + CONFIG_SYS_RENDER_POOL_RESERVE_BYTES,
              ERR_RENDER_POOL_BELOW_RESERVE, .free = largest, .need = need,
              .reserve = CONFIG_SYS_RENDER_POOL_RESERVE_BYTES);
    return NULL;
}

err_h sys_render_test_screen(void)
{
    U_RMUTEX_GUARD(s_lock);
    ERR_CHECK(s.state != SYS_RENDER_STATE_EMPTY, ERR_RENDER_NOT_INSTALLED);
    if (sys_render_driver.draw_test_screen != NULL) {
        ERR_TRY(sys_render_pool_check(sys_render_driver.test_screen_bytes));
        sys_render_driver.draw_test_screen();
        sys_render_driver.invalidate_screen();
        (void)wake_task();
    }
    return NULL;
}

uint32_t sys_render_task_step(void)
{
    U_RMUTEX_GUARD(s_lock);
    if (s.state == SYS_RENDER_STATE_EMPTY) {
        return SYS_RENDER_TASK_SLEEP_FOREVER;
    }
    const uint8_t bits = __atomic_exchange_n(&s_bits, 0, __ATOMIC_RELAXED);
    if ((bits & BIT_GONE) != 0) {
        s.flush_pending = false; /* the removed display dropped its transfer */
        drop_adapter();
        return SYS_RENDER_TASK_SLEEP_FOREVER;
    }
    if ((bits & BIT_STATE) != 0) {
        handle_state_bit();
    }
    if ((bits & BIT_RESET) != 0) {
        handle_reset_bit();
    }
    if (s.state != SYS_RENDER_STATE_RUNNING) {
        return SYS_RENDER_TASK_SLEEP_FOREVER; /* woken by start or a display event */
    }
    uint32_t next_ms = sys_render_driver.timer_handler();
    if (s.redraw) {
        s.redraw = false;
        sys_render_driver.invalidate_screen();
        next_ms = 0;
    }
    return next_ms < CONFIG_SYS_RENDER_TASK_SLEEP_MAX_MS ? next_ms : CONFIG_SYS_RENDER_TASK_SLEEP_MAX_MS;
}

/* ---- the render task ---- */

/**
 * @brief The loop: sleeps until woken or until the engine's next round, then runs the commands that wait in the lane,
 * with the render lock free, and one step. While it draws, a command comes or the next round falls due, so it might never
 * sleep: after a round that drew it leaves its core for a tick, for the tasks below it (the idle one feeds the watchdog).
 * @param[in] arg Unused
 */
static void render_task(void *arg)
{
    (void)arg;
    uint32_t sleep_ms = SYS_RENDER_TASK_SLEEP_FOREVER;
    for (;;) {
        if (s_drew) {
            s_drew = false;
            board_time_delay_ms(1);
        }
        const TickType_t ticks =
            (sleep_ms == SYS_RENDER_TASK_SLEEP_FOREVER) ? portMAX_DELAY : MSEC(sleep_ms);
        (void)ulTaskNotifyTake(pdTRUE, ticks);
        router_lane_run(&sys_render_lane, s_answer);
        sleep_ms = sys_render_task_step();
    }
}

/** @brief Starts the render task once; it lives as long as the system */
static void start_task(void)
{
    if (s_task == NULL) {
#if defined(ESP_PLATFORM) && defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
        /* Pinned to CONFIG_SYS_RENDER_TASK_CORE (core 1 by default) so BLE, esp_timer and SPI interrupts
           on core 0 never preempt the rendering. */
        U_TASK_TRY_START_ON_CORE(s_task, render_task, NULL, CONFIG_SYS_RENDER_TASK_PRIORITY,
                                 CONFIG_SYS_RENDER_TASK_CORE);
#else
        U_TASK_START(s_task, render_task, NULL, CONFIG_SYS_RENDER_TASK_PRIORITY);
#endif
    }
}
