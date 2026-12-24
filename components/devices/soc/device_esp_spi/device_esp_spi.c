/**
 * @file device_esp_spi.c
 * @brief The SPI controller of ESP32 / ESP32-S3 as a device, type 0x004F (device_esp_spi.md): implements the SPI
 * contract (sys_spi_contract) on ESP-IDF's driver/spi_master.h. One device is one controller (SPI2 or SPI3).
 */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/spi_master.h"
#include "errors_esp.h"
#include "esp_attr.h"
#include "kconfig/device_esp_spi.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "sys_device_driver.h"
#include "sys_io_driver.h"
#include "sys_spi_contract/sys_spi_contract.h"
#include "utils.h"

SYS_DEVICE_TYPE_DECLARE(ESP_SPI, 0x004F)

#define SLOTS            CONFIG_ESP_SPI_SLOTS      /**< Chip slots per controller (Kconfig) */
#define QUEUE_MAX        CONFIG_ESP_SPI_QUEUE_MAX  /**< Largest queue depth a chip may ask for (Kconfig) */
#define BOUNCE           CONFIG_ESP_SPI_BOUNCE_BYTES /**< Size of each bounce buffer, in bytes (Kconfig) */
#define DRAIN_RACE_TICKS 1u /**< Window between post_cb and the return queue (ret_queue) on the other core */

/** @brief CREATE config, in wire format. */
typedef struct __attribute__((packed)) {
    uint8_t host;          /**< 2: SPI2, 3: SPI3 */
    sys_io_pin_t sclk;     /**< ESP pin */
    sys_io_pin_t mosi;     /**< SYS_IO_PIN_NONE: none */
    sys_io_pin_t miso;     /**< SYS_IO_PIN_NONE: none */
    uint32_t max_transfer; /**< Largest transfer, in bytes */
} esp_spi_cfg_t;

/** @brief One ESP-IDF transaction with the transfer's callbacks; `t.user` points back to it (the ISR trampolines). */
typedef struct {
    spi_transaction_t t; /**< The ESP-IDF transaction */
    sys_spi_cb_f pre;    /**< Runs in the ISR before the transfer starts (NULL: none) */
    void *pre_ctx;       /**< Passed to pre */
    sys_spi_cb_f done;   /**< Runs in the ISR after the transfer ended (NULL: none) */
    void *ctx;           /**< Passed to done */
} trans_t;

/**
 * @brief A chip on the bus. used with owner NONE: detached, waiting for its queue to drain before it is removed.
 */
typedef struct {
    uint8_t used;      /**< 1 while the slot holds an attached or detached-but-not-removed chip */
    uint8_t owner;     /**< The caller that attached it; SYS_DEVICE_ID_NONE once detached */
    uint8_t cs;        /**< Chip select GPIO, or SYS_SPI_CS_NONE */
    uint8_t depth;     /**< Queue depth from ATTACH: the size of q */
    uint8_t queued;    /**< Transactions queued and not yet collected */
    uint8_t head;      /**< Index in q of the oldest queued transaction */
    spi_device_handle_t h; /**< ESP-IDF device handle */
    trans_t q[QUEUE_MAX];  /**< Ring of transactions */
} chip_t;

/** @brief The SPI controller: its pins, its bus and its chips. It is the device context (SYS_DEVICE_CTX). */
typedef struct {
    uint8_t id;                 /**< Device id */
    uint8_t ready;              /**< 1 once the bus is initialised */
    spi_host_device_t host;     /**< ESP-IDF host (SPI2_HOST, ...) */
    uint32_t max_transfer;      /**< Largest transfer, in bytes (from CREATE) */
    sys_io_claim_t sclk;        /**< Claimed clock pin */
    sys_io_claim_t mosi;        /**< Claimed MOSI pin */
    sys_io_claim_t miso;        /**< Claimed MISO pin */
    sys_device_res_t bus_res;   /**< Resource that removes the chips and frees the bus on release */
    chip_t chip[SLOTS];         /**< Chip slots */
    uint8_t bounce_tx[BOUNCE];  /**< Write-then-read transfer: the bytes written, then 0xFF while reading */
    uint8_t bounce_rx[BOUNCE];  /**< Write-then-read transfer: the bytes read */
} esp_spi_t;

#define SYS_DEVICE_CTX esp_spi_t

/**
 * @brief The GPIO number of a pin.
 * @param p The pin (may be SYS_IO_PIN_NONE).
 * @return The GPIO number, or -1 for SYS_IO_PIN_NONE.
 */
static int gpio_of(sys_io_pin_t p)
{
    return p.device == SYS_IO_PIN_NONE_DEVICE ? -1 : (int)p.pin;
}

/**
 * @brief ISR trampoline: runs the chip's `pre` callback before its transaction. It runs in the SPI interrupt and is
 * not placed in IRAM, so it works while the cache is enabled.
 * @param t The transaction; `t->user` is its trans_t.
 */
static void pre_isr(spi_transaction_t *t)
{
    const trans_t *x = t->user;
    if (x != NULL && x->pre != NULL) {
        x->pre(x->pre_ctx);
    }
}

/**
 * @brief ISR trampoline: runs the chip's `done` callback after its transaction.
 * @param t The transaction; `t->user` is its trans_t.
 */
static void post_isr(spi_transaction_t *t)
{
    const trans_t *x = t->user;
    if (x != NULL && x->done != NULL) {
        x->done(x->ctx);
    }
}

/**
 * @brief Collects the finished transactions of a chip's queue.
 * @param ch The chip.
 * @param ticks How long to wait for each result (FreeRTOS ticks; 0: do not wait).
 * @return true when the queue is empty, false when a result did not come within `ticks`.
 */
static bool drain(chip_t *ch, TickType_t ticks)
{
    while (ch->queued > 0) {
        spi_transaction_t *t = NULL;
        if (spi_device_get_trans_result(ch->h, &t, ticks) != ESP_OK) {
            return false;
        }
        ch->queued--;
        ch->head = (uint8_t)((ch->head + 1u) % ch->depth);
    }
    return true;
}

/**
 * @brief Removes a chip's SPI device and clears its slot.
 * @param c The controller.
 * @param ch The chip.
 * @return NULL, or ERR_SPI_DEV_REMOVE with the ESP error.
 */
static err_h remove_chip(esp_spi_t *c, chip_t *ch)
{
    esp_err_t rc = spi_bus_remove_device(ch->h);
    const uint8_t cs = ch->cs;
    memset(ch, 0, sizeof(*ch)); /* the slot is free again even after an error */
    return rc == ESP_OK ? NULL : ERR_WRAP(ERR_ESP(rc), ERR_SPI_DEV_REMOVE, .bus = c->id, .cs = cs);
}

/**
 * @brief Removes the chips detached earlier (owner NONE) whose queue has drained.
 * @param c The controller.
 */
static void purge(esp_spi_t *c)
{
    for (unsigned i = 0; i < SLOTS; i++) {
        chip_t *ch = &c->chip[i];
        if (ch->used && ch->owner == SYS_DEVICE_ID_NONE && drain(ch, 0)) {
            err_report(remove_chip(c, ch));
        }
    }
}

/**
 * @brief Finds the chip slot in use on a chip select.
 * @param c The controller.
 * @param cs The chip select.
 * @return The slot, or NULL when no chip uses `cs`.
 */
static chip_t *find(esp_spi_t *c, uint8_t cs)
{
    for (unsigned i = 0; i < SLOTS; i++) {
        if (c->chip[i].used && c->chip[i].cs == cs) {
            return &c->chip[i];
        }
    }
    return NULL;
}

/**
 * @brief Finds an unused chip slot.
 * @param c The controller.
 * @return The free slot, or NULL when all SLOTS are in use.
 */
static chip_t *free_slot(esp_spi_t *c)
{
    for (unsigned i = 0; i < SLOTS; i++) {
        if (!c->chip[i].used) {
            return &c->chip[i];
        }
    }
    return NULL;
}

/**
 * @brief Gets the chip on a chip select that is attached and owned by the caller. Purges drained chips first.
 * @param c The controller.
 * @param cs The chip select.
 * @param[out] out The chip.
 * @return NULL, ERR_SPI_DEV_NOT_ADDED when no chip is attached on `cs`, or ERR_SPI_NOT_OWNER.
 */
static err_h owned(esp_spi_t *c, uint8_t cs, chip_t **out)
{
    purge(c);
    chip_t *ch = find(c, cs);
    ERR_CHECK(ch != NULL && ch->owner != SYS_DEVICE_ID_NONE, ERR_SPI_DEV_NOT_ADDED, .bus = c->id,
              .cs = cs);
    ERR_CHECK(ch->owner == sys_device_caller(), ERR_SPI_NOT_OWNER, .bus = c->id, .cs = cs,
              .owner = ch->owner);
    *out = ch;
    return NULL;
}

/*******************************************************************************
 * CONTRACT_SPI : OP_ATTACH
 ******************************************************************************/
/**
 * @brief Validates an ATTACH: the chip's config, and that its chip select is free. A chip that is detached but not yet
 * removed (owner NONE) still holds its chip select.
 * @param c The controller.
 * @param a The ATTACH arguments.
 * @return NULL, ERR_SPI_BAD_DEV_CFG, or ERR_SPI_CS_TAKEN.
 */
static err_h check_attach(esp_spi_t *c, const spi_attach_args_t *a)
{
    const bool cfg_ok = a->mode <= 3 && a->clock_Hz > 0 && a->queue_depth > 0;
    ERR_CHECK(cfg_ok && a->queue_depth <= QUEUE_MAX, ERR_SPI_BAD_DEV_CFG, .bus = c->id,
              .cs = a->cs);
    purge(c);
    const chip_t *taken = find(c, a->cs);
    if (taken != NULL) {
        return ERR_NEW(ERR_SPI_CS_TAKEN, .bus = c->id, .cs = a->cs, .owner = taken->owner);
    }
    return NULL;
}

/**
 * @brief OP_ATTACH: adds an SPI device for the chip on `args->cs`, in a free slot, owned by the caller.
 * @param c The controller.
 * @param args The ATTACH arguments: clock, mode, queue depth and chip select.
 * @return NULL, or the error of check_attach, ERR_SPI_NO_SLOT, or ERR_SPI_DEV_ADD.
 */
OP_DECLARE_WRITE(CONTRACT_SPI, OP_ATTACH)
{
    ERR_TRY(check_attach(c, args));
    chip_t *ch = free_slot(c);
    ERR_CHECK(ch != NULL, ERR_SPI_NO_SLOT, .bus = c->id, .cs = args->cs, .slots = SLOTS);
    const spi_device_interface_config_t cfg = {
        .mode = args->mode,
        .clock_speed_hz = (int)args->clock_Hz,
        .spics_io_num = args->cs == SYS_SPI_CS_NONE ? -1 : (int)args->cs,
        .queue_size = args->queue_depth,
        .pre_cb = pre_isr,
        .post_cb = post_isr,
    };
    spi_device_handle_t h = NULL;
    esp_err_t rc = spi_bus_add_device(c->host, &cfg, &h);
    if (rc != ESP_OK) {
        return ERR_WRAP(ERR_ESP(rc), ERR_SPI_DEV_ADD, .bus = c->id, .cs = args->cs);
    }
    *ch = (chip_t){.used = 1,
                   .owner = sys_device_caller(),
                   .cs = args->cs,
                   .depth = args->queue_depth,
                   .h = h};
    return NULL;
}

/*******************************************************************************
 * CONTRACT_SPI : OP_DETACH
 ******************************************************************************/
/**
 * @brief OP_DETACH: waits up to SYS_SPI_WAIT_MAX_MS for the chip's queue to drain, then removes its device. On a
 * timeout the chip loses its owner and is removed by purge() once its queue has drained.
 * @param c The controller.
 * @param args The chip select of the chip.
 * @return NULL, ERR_SPI_TIMEOUT, or an ownership or removal error.
 */
OP_DECLARE_WRITE(CONTRACT_SPI, OP_DETACH)
{
    chip_t *ch = NULL;
    ERR_TRY(owned(c, args->cs, &ch));
    if (!drain(ch, MSEC(SYS_SPI_WAIT_MAX_MS))) {
        ch->owner = SYS_DEVICE_ID_NONE; /* chip select without an owner; removed once the queue is empty */
        return ERR_NEW(ERR_SPI_TIMEOUT, .bus = c->id, .cs = args->cs,
                       .timeout_ms = SYS_SPI_WAIT_MAX_MS);
    }
    return remove_chip(c, ch);
}

/*******************************************************************************
 * CONTRACT_SPI : OP_XFER
 ******************************************************************************/
/**
 * @brief Validates a transfer: its flags, buffers and length. A write followed by a read (rx set, not duplex) must be
 * blocking, and it goes through the bounce buffers, so it must fit them.
 * @param c The controller.
 * @param x The transfer.
 * @param queued true when the transfer is to be queued (OP_QUEUE, OP_QUEUE_BATCH).
 * @return NULL, ERR_BAD_ARG, or ERR_SPI_TOO_LONG.
 */
static err_h check_xfer(const esp_spi_t *c, const spi_xfer_t *x, bool queued)
{
    const bool duplex = (x->flags & SYS_SPI_XFER_DUPLEX) != 0;
    ERR_CHECK((x->flags & ~SYS_SPI_XFER_DUPLEX) == 0, ERR_BAD_ARG);
    ERR_CHECK(x->tx != NULL || x->rx != NULL, ERR_BAD_ARG);
    ERR_CHECK(!duplex || (x->tx != NULL && x->rx != NULL && x->tx_len == x->rx_len), ERR_BAD_ARG);
    const size_t len = duplex ? x->tx_len : x->tx_len + x->rx_len;
    ERR_CHECK(len <= c->max_transfer, ERR_SPI_TOO_LONG, .bus = c->id, .cs = x->cs,
              .len = (uint32_t)len, .max = c->max_transfer);
    if (!duplex && x->rx != NULL) {
        ERR_CHECK(!queued, ERR_BAD_ARG);
        ERR_CHECK(len <= BOUNCE, ERR_SPI_TOO_LONG, .bus = c->id, .cs = x->cs, .len = (uint32_t)len,
                  .max = BOUNCE);
    }
    return NULL;
}

/**
 * @brief Fills an ESP-IDF transaction from a transfer. A write followed by a read goes through the bounce buffers.
 * @param c The controller (its bounce buffers).
 * @param[out] t The transaction; its `t.user` is set to `t`.
 * @param x The transfer, already checked by check_xfer.
 */
static void fill_trans(esp_spi_t *c, trans_t *t, const spi_xfer_t *x)
{
    *t = (trans_t){.pre = x->pre, .pre_ctx = x->pre_ctx, .done = x->done, .ctx = x->ctx};
    t->t.user = t;
    if ((x->flags & SYS_SPI_XFER_DUPLEX) != 0) {
        t->t.length = x->tx_len * 8u;
        t->t.rxlength = x->rx_len * 8u;
        t->t.tx_buffer = x->tx;
        t->t.rx_buffer = x->rx;
    } else if (x->rx == NULL) {
        t->t.length = x->tx_len * 8u;
        if (x->tx_len <= sizeof(t->t.tx_data)) {
            /* Short write (1..4 bytes, e.g. LCD CASET/RASET/RAMWR): the data goes in the transaction's inline tx_data,
             * avoiding a DMA/malloc bounce. */
            t->t.flags = SPI_TRANS_USE_TXDATA;
            memcpy(t->t.tx_data, x->tx, x->tx_len);
            return;
        }
        t->t.tx_buffer = x->tx;
    } else {
        if (x->tx_len > 0) {
            memcpy(c->bounce_tx, x->tx, x->tx_len);
        }
        memset(c->bounce_tx + x->tx_len, 0xFF, x->rx_len);
        t->t.length = (x->tx_len + x->rx_len) * 8u;
        t->t.rxlength = t->t.length;
        t->t.tx_buffer = c->bounce_tx;
        t->t.rx_buffer = c->bounce_rx;
    }
#if defined(CONFIG_SPIRAM) && defined(SPI_TRANS_DMA_USE_PSRAM) && !defined(CONFIG_IDF_TARGET_ESP32)
    t->t.flags = SPI_TRANS_DMA_USE_PSRAM; /* aligned PSRAM buffers are transferred zero-copy */
#endif
}

/**
 * @brief OP_XFER: a blocking transfer. Waits for the chip's queue to drain, then runs the transfer by polling. Data
 * read after a write goes to `args->rx`.
 * @param c The controller.
 * @param args The transfer.
 * @return NULL, ERR_SPI_TIMEOUT, ERR_SPI_XFER, or an ownership or check error.
 */
OP_DECLARE_WRITE(CONTRACT_SPI, OP_XFER)
{
    chip_t *ch = NULL;
    ERR_TRY(owned(c, args->cs, &ch));
    ERR_TRY(check_xfer(c, args, false));
    if (!drain(ch, MSEC(SYS_SPI_WAIT_MAX_MS))) {
        return ERR_NEW(ERR_SPI_TIMEOUT, .bus = c->id, .cs = args->cs,
                       .timeout_ms = SYS_SPI_WAIT_MAX_MS);
    }
    trans_t t;
    fill_trans(c, &t, args);
    esp_err_t rc = spi_device_polling_transmit(ch->h, &t.t);
    if (rc != ESP_OK) {
        return ERR_WRAP(ERR_ESP(rc), ERR_SPI_XFER, .bus = c->id, .cs = args->cs);
    }
    if (t.t.rx_buffer == c->bounce_rx) {
        memcpy(args->rx, c->bounce_rx + args->tx_len, args->rx_len);
    }
    return NULL;
}

/**
 * @brief Frees the finished transactions to make room for `need` new ones. If that is not enough, it waits up to
 * DRAIN_RACE_TICKS for the race between post_cb and the return queue on the other core.
 * @param c The controller.
 * @param ch The chip.
 * @param cs The chip select (for the error).
 * @param need The number of queue entries needed.
 * @return NULL, or ERR_SPI_QUEUE_FULL when the queue has no room.
 */
static err_h reserve_slots(esp_spi_t *c, chip_t *ch, uint8_t cs, uint8_t need)
{
    (void)drain(ch, 0);
    if ((uint32_t)ch->queued + need > ch->depth) {
        (void)drain(ch, DRAIN_RACE_TICKS);
    }
    ERR_CHECK((uint32_t)ch->queued + need <= ch->depth, ERR_SPI_QUEUE_FULL, .bus = c->id, .cs = cs,
              .depth = ch->depth);
    return NULL;
}

/**
 * @brief Queues one validated transfer on the controller's hardware queue.
 * @param c The controller.
 * @param ch The chip.
 * @param args The transfer, already checked by check_xfer.
 * @return NULL, or ERR_SPI_XFER with the ESP error.
 */
static err_h enqueue_one(esp_spi_t *c, chip_t *ch, const spi_xfer_t *args)
{
    trans_t *x = &ch->q[(ch->head + ch->queued) % ch->depth];
    fill_trans(c, x, args);
    esp_err_t rc = spi_device_queue_trans(ch->h, &x->t, 0);
    if (rc != ESP_OK) {
        return ERR_WRAP(ERR_ESP(rc), ERR_SPI_XFER, .bus = c->id, .cs = args->cs);
    }
    ch->queued++;
    return NULL;
}

/*******************************************************************************
 * CONTRACT_SPI : OP_QUEUE
 ******************************************************************************/
/**
 * @brief OP_QUEUE: queues one transfer and returns at once. Its `done` callback runs from the ISR when it ends.
 * @param c The controller.
 * @param args The transfer.
 * @return NULL, or an ownership, check, queue-full or transfer error.
 */
OP_DECLARE_WRITE(CONTRACT_SPI, OP_QUEUE)
{
    chip_t *ch = NULL;
    ERR_TRY(owned(c, args->cs, &ch));
    ERR_TRY(check_xfer(c, args, true));
    ERR_TRY(reserve_slots(c, ch, args->cs, 1u));
    return enqueue_one(c, ch, args);
}

/*******************************************************************************
 * CONTRACT_SPI : OP_QUEUE_BATCH
 ******************************************************************************/
/**
 * @brief OP_QUEUE_BATCH: queues `args->count` transfers in order. The checks run on all of them before any is queued.
 * @param c The controller.
 * @param args The batch: its chip select, the transfers and their count.
 * @return NULL, or an ownership, check, queue-full or transfer error.
 */
OP_DECLARE_WRITE(CONTRACT_SPI, OP_QUEUE_BATCH)
{
    chip_t *ch = NULL;
    ERR_TRY(owned(c, args->cs, &ch));
    ERR_CHECK(args->xfers != NULL && args->count > 0u, ERR_BAD_ARG);
    ERR_TRY(reserve_slots(c, ch, args->cs, args->count));
    for (uint8_t i = 0; i < args->count; i++) {
        spi_xfer_t xi = args->xfers[i];
        xi.cs = args->cs;
        ERR_TRY(check_xfer(c, &xi, true));
    }
    for (uint8_t i = 0; i < args->count; i++) {
        spi_xfer_t xi = args->xfers[i];
        xi.cs = args->cs;
        ERR_TRY(enqueue_one(c, ch, &xi));
    }
    return NULL;
}

/**
 * @brief The controller's device resource: removes the chips still attached, then frees the SPI bus. Normally the
 * chips were removed before.
 * @param arg The controller (esp_spi_t *).
 * @return The first error, or NULL.
 */
static err_h bus_release(void *arg)
{
    esp_spi_t *c = arg;
    if (!c->ready) {
        return NULL;
    }
    err_h err = NULL;
    for (unsigned i = 0; i < SLOTS; i++) {
        if (c->chip[i].used) {
            ERR_KEEP_FIRST(err, remove_chip(c, &c->chip[i]));
        }
    }
    ERR_KEEP_FIRST(err, ERR_ESP(spi_bus_free(c->host)));
    c->ready = 0;
    return err;
}

/**
 * @brief Suspend hook: the bus has no outputs to make safe, so its ops stay ALWAYS and nothing is done.
 * @param c The controller (unused).
 * @return NULL.
 */
static err_h suspend(esp_spi_t *c)
{
    (void)c;
    return NULL;
}

/**
 * @brief Resume hook: nothing to restore (see suspend).
 * @param c The controller (unused).
 * @return NULL.
 */
static err_h resume(esp_spi_t *c)
{
    (void)c;
    return NULL;
}

/**
 * @brief CREATE: claims the SCLK, MOSI and MISO pins, registers the bus resource and initialises the SPI bus.
 * @param id The device id.
 * @param c The controller.
 * @param cfg The CREATE config: host 2..SOC_SPI_PERIPH_NUM, largest transfer above 0.
 * @return NULL, ERR_SPI_BAD_DEV_CFG, ERR_SPI_BUS_INIT, or a pin claim or resource error.
 */
static err_h create(uint8_t id, esp_spi_t *c, const esp_spi_cfg_t *cfg)
{
    ERR_CHECK(cfg->host >= 2 && cfg->host <= SOC_SPI_PERIPH_NUM && cfg->max_transfer > 0,
              ERR_SPI_BAD_DEV_CFG, .bus = id, .cs = SYS_SPI_CS_NONE);
    c->id = id;
    c->host = (spi_host_device_t)(cfg->host - 1u); /* SPI2 -> SPI2_HOST (1) */
    c->max_transfer = cfg->max_transfer;
    ERR_TRY(sys_io_claim_peripheral(id, &c->sclk, cfg->sclk));
    ERR_TRY(sys_io_claim_peripheral(id, &c->mosi, cfg->mosi));
    ERR_TRY(sys_io_claim_peripheral(id, &c->miso, cfg->miso));
    ERR_TRY(sys_device_res_add(id, &c->bus_res, bus_release, c));
    const spi_bus_config_t bus_cfg = {
        .mosi_io_num = gpio_of(cfg->mosi),
        .miso_io_num = gpio_of(cfg->miso),
        .sclk_io_num = gpio_of(cfg->sclk),
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = (int)cfg->max_transfer,
    };
    esp_err_t rc = spi_bus_initialize(c->host, &bus_cfg, SPI_DMA_CH_AUTO);
    if (rc != ESP_OK) {
        return ERR_WRAP(ERR_ESP(rc), ERR_SPI_BUS_INIT, .bus = id,
                        .sclk = (uint8_t)gpio_of(cfg->sclk), .mosi = (uint8_t)gpio_of(cfg->mosi),
                        .miso = (uint8_t)gpio_of(cfg->miso));
    }
    c->ready = 1;
    return NULL;
}

/** @brief The op table: the CONTRACT_SPI ops this driver serves (all writes). */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SPI, OP_ATTACH),
    OP_ENTRY_W(CONTRACT_SPI, OP_DETACH),
    OP_ENTRY_W(CONTRACT_SPI, OP_XFER),
    OP_ENTRY_W(CONTRACT_SPI, OP_QUEUE),
    OP_ENTRY_W(CONTRACT_SPI, OP_QUEUE_BATCH),
};

SYS_DEVICE_TYPE_DEFINE(ESP_SPI, esp_spi_cfg_t, create, suspend, resume, k_ops)
