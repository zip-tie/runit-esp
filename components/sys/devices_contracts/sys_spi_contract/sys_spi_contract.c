/**
 * @file sys_spi_contract.c
 * @brief The SPI contract's client: every call is an operation of the chip's bus; nothing here knows how the bus is
 *        made. The API and errors: sys_spi_contract.h.
 */
#include "sys_spi_contract/sys_spi_contract.h"

ERR_MODULE_DEFINE(MODULE_ID_SPI, ERR_SYS_SPI_MAP)

/**
 * @brief Checks that the chip pointer is set and that the chip is attached.
 * @param dev The chip
 * @return NULL, ERR_BAD_ARG for a NULL chip, or ERR_SPI_DEV_NOT_ADDED
 */
static err_h check_dev(const sys_spi_dev_t *dev)
{
    ERR_CHECK(dev != NULL, ERR_BAD_ARG);
    ERR_CHECK(dev->attached, ERR_SPI_DEV_NOT_ADDED, .bus = dev->bus, .cs = dev->cs);
    return NULL;
}

/**
 * @brief One XFER op on the chip's bus: `tx` sent, then `rx_len` bytes read into `rx`, in the chip's CS.
 * @param dev    The attached chip
 * @param flags  SYS_SPI_XFER_* flags
 * @param tx     Bytes sent first, or NULL
 * @param tx_len Their count
 * @param rx     Bytes read after tx, or NULL
 * @param rx_len Their count
 * @return NULL, or the bus's error
 */
static err_h xfer(const sys_spi_dev_t *dev, sys_spi_xfer_flag_e flags, const uint8_t *tx, size_t tx_len,
                  uint8_t *rx, size_t rx_len)
{
    const spi_xfer_t x = {
        .cs = dev->cs, .flags = flags, .tx = tx, .tx_len = tx_len, .rx = rx, .rx_len = rx_len};
    return SYS_DEVICE_WRITE(dev->bus, CONTRACT_SPI, OP_XFER, &x);
}

/**
 * @brief The owner's resource: DETACH of an attached chip. The chip is not attached afterwards, even when the bus failed.
 * @param arg The chip (sys_spi_dev_t*)
 * @return NULL, or the bus's DETACH error
 */
static err_h dev_release(void *arg)
{
    sys_spi_dev_t *dev = arg;
    if (!dev->attached) {
        return NULL;
    }
    dev->attached = 0;
    return SYS_DEVICE_SET(dev->bus, CONTRACT_SPI, OP_DETACH, .cs = dev->cs);
}

err_h sys_spi_dev_attach(uint8_t owner, sys_spi_dev_t *dev, uint8_t bus,
                         const spi_attach_args_t *args)
{
    ERR_CHECK(dev != NULL && args != NULL, ERR_BAD_ARG);
    dev->bus = bus;
    dev->cs = args->cs;
    ERR_TRY(sys_device_require_op(owner, bus, CONTRACT_SPI_OP_XFER, CMD_DIR_WRITE));
    ERR_TRY(sys_device_res_add(owner, &dev->res, dev_release, dev)); /* before the chip select is taken */
    ERR_TRY(SYS_DEVICE_WRITE(bus, CONTRACT_SPI, OP_ATTACH, args));
    dev->attached = 1;
    return NULL;
}

err_h sys_spi_write(const sys_spi_dev_t *dev, const uint8_t *data, size_t len)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(data != NULL && len > 0, ERR_BAD_ARG);
    return xfer(dev, 0, data, len, NULL, 0);
}

err_h sys_spi_read(const sys_spi_dev_t *dev, uint8_t *data, size_t len)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(data != NULL && len > 0, ERR_BAD_ARG);
    return xfer(dev, 0, NULL, 0, data, len);
}

err_h sys_spi_write_read(const sys_spi_dev_t *dev, const uint8_t *wdata, size_t wlen,
                         uint8_t *rdata, size_t rlen)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(wdata != NULL && wlen > 0 && rdata != NULL && rlen > 0, ERR_BAD_ARG);
    return xfer(dev, 0, wdata, wlen, rdata, rlen);
}

err_h sys_spi_transfer(const sys_spi_dev_t *dev, const uint8_t *tx, uint8_t *rx, size_t len)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(tx != NULL && rx != NULL && len > 0, ERR_BAD_ARG);
    return xfer(dev, SYS_SPI_XFER_DUPLEX, tx, len, rx, len);
}

err_h sys_spi_queue(const sys_spi_dev_t *dev, const spi_xfer_t *xfer_in)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(xfer_in != NULL, ERR_BAD_ARG);
    ERR_CHECK(xfer_in->tx != NULL || xfer_in->rx != NULL, ERR_BAD_ARG);
    ERR_CHECK((xfer_in->flags & ~SYS_SPI_XFER_DUPLEX) == 0, ERR_BAD_ARG);
    spi_xfer_t q = *xfer_in;
    q.cs = dev->cs; /* the caller's cs is ignored */
    return SYS_DEVICE_WRITE(dev->bus, CONTRACT_SPI, OP_QUEUE, &q);
}

err_h sys_spi_queue_batch(const sys_spi_dev_t *dev, const spi_xfer_t *xfers, uint8_t count)
{
    ERR_TRY(check_dev(dev));
    ERR_CHECK(xfers != NULL && count > 0u, ERR_BAD_ARG);
    const spi_batch_t batch = {.cs = dev->cs, .count = count, .xfers = xfers};
    return SYS_DEVICE_WRITE(dev->bus, CONTRACT_SPI, OP_QUEUE_BATCH, &batch);
}
