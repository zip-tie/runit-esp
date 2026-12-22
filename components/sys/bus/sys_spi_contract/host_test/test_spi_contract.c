/**
 * @file test_spi_contract.c
 * @brief Host tests of sys_spi_contract (sys_spi_contract.c): attach/detach lifecycle and rollback, blocking write,
 *        read, write_read and duplex transfer, queued transfer and batch submission with CS override and validation.
 */
#include <string.h>

#include "host_err.h"
#include "../../../sys_device/host_test/devtest.h"
#include "sys_spi_contract/sys_spi_contract.h"

#define BUS_TYPE 0x7F31u

extern uint32_t tspi_attach_calls;
extern uint32_t tspi_detach_calls;
extern uint32_t tspi_xfer_calls;
extern uint32_t tspi_queue_calls;
extern uint32_t tspi_batch_calls;
extern spi_attach_args_t tspi_last_attach;
extern uint8_t tspi_last_cs;
extern spi_xfer_t tspi_last_xfer;
extern spi_batch_t tspi_last_batch;
extern bool tspi_attach_fail;

typedef struct __attribute__((packed)) {
  uint8_t bus;
  spi_attach_args_t args;
  uint8_t null_dev;
  uint8_t null_args;
} tspi_chip_cfg_t;

typedef struct {
  sys_spi_dev_t spi;
} tspi_chip_t;

static sys_spi_dev_t* s_chip_dev;

SYS_DEVICE_TYPE_DECLARE(TSPI_CHIP, 0x7F32)
#define SYS_DEVICE_CTX tspi_chip_t

static err_h tspi_chip_create(uint8_t id, tspi_chip_t* c, const tspi_chip_cfg_t* cfg) {
  s_chip_dev = &c->spi;
  return sys_spi_dev_attach(id, cfg->null_dev ? NULL : &c->spi, cfg->bus, cfg->null_args ? NULL : &cfg->args);
}

static err_h tspi_chip_hook(tspi_chip_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_chip_ops[] = {};
SYS_DEVICE_TYPE_DEFINE(TSPI_CHIP, tspi_chip_cfg_t, tspi_chip_create, tspi_chip_hook, tspi_chip_hook, k_chip_ops)

void setUp(void) {
  dev_setup();
  tspi_attach_calls = 0;
  tspi_detach_calls = 0;
  tspi_xfer_calls = 0;
  tspi_queue_calls = 0;
  tspi_batch_calls = 0;
  memset(&tspi_last_attach, 0, sizeof tspi_last_attach);
  tspi_last_cs = 0;
  memset(&tspi_last_xfer, 0, sizeof tspi_last_xfer);
  memset(&tspi_last_batch, 0, sizeof tspi_last_batch);
  tspi_attach_fail = false;
  s_chip_dev = NULL;
}

void tearDown(void) {
  dev_teardown();
}

void test_attach_validates_args_rolls_back_on_fail_and_detaches_on_remove(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  mk(2);

  const tspi_chip_cfg_t null_dev = {.bus = 1, .null_dev = 1};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, create_raw(3, TSPI_CHIP_TYPE, 0, &null_dev, sizeof null_dev));

  const tspi_chip_cfg_t null_args = {.bus = 1, .null_args = 1};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, create_raw(3, TSPI_CHIP_TYPE, 0, &null_args, sizeof null_args));

  const tspi_chip_cfg_t bad_bus = {
      .bus = 2, .args = {.cs = 10, .mode = SYS_SPI_MODE_0, .queue_depth = 2, .clock_Hz = 1000000}};
  TEST_ASSERT_ERR_ROOT(ERR_DEV_UNKNOWN_OP, create_raw(3, TSPI_CHIP_TYPE, 0, &bad_bus, sizeof bad_bus));
  TEST_ASSERT_EQUAL_UINT32(0, tspi_attach_calls);

  tspi_attach_fail = true;
  const tspi_chip_cfg_t ok = {
      .bus = 1, .args = {.cs = 12, .mode = SYS_SPI_MODE_3, .queue_depth = 4, .clock_Hz = 8000000}};
  TEST_ASSERT_ERR_ROOT(ERR_SPI_CS_TAKEN, create_raw(3, TSPI_CHIP_TYPE, 0, &ok, sizeof ok));
  TEST_ASSERT_EQUAL_UINT32(1, tspi_attach_calls);
  TEST_ASSERT_EQUAL_UINT32(0, tspi_detach_calls);

  tspi_attach_fail = false;
  TEST_ASSERT_NULL(create_raw(3, TSPI_CHIP_TYPE, 0, &ok, sizeof ok));
  TEST_ASSERT_EQUAL_UINT32(2, tspi_attach_calls);
  TEST_ASSERT_EQUAL_UINT8(12, tspi_last_attach.cs);
  TEST_ASSERT_EQUAL_UINT8(SYS_SPI_MODE_3, tspi_last_attach.mode);
  TEST_ASSERT_EQUAL_UINT8(4, tspi_last_attach.queue_depth);
  TEST_ASSERT_EQUAL_UINT32(8000000, tspi_last_attach.clock_Hz);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(3, CONTRACT_SYS_DEVICE, OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT32(1, tspi_detach_calls);
  TEST_ASSERT_EQUAL_UINT8(12, tspi_last_cs);
}

void test_blocking_transfers_and_validation(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  const tspi_chip_cfg_t ok = {
      .bus = 1, .args = {.cs = 7, .mode = SYS_SPI_MODE_0, .queue_depth = 2, .clock_Hz = 4000000}};
  TEST_ASSERT_NULL(create_raw(3, TSPI_CHIP_TYPE, 0, &ok, sizeof ok));

  uint8_t tx[3] = {1, 2, 3};
  uint8_t rx[3] = {0};
  sys_spi_dev_t unattached = {.bus = 1, .cs = 7, .attached = 0};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write(NULL, tx, 1));
  TEST_ASSERT_ERR_IS(ERR_SPI_DEV_NOT_ADDED, sys_spi_write(&unattached, tx, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write(s_chip_dev, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write(s_chip_dev, tx, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_read(s_chip_dev, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_read(s_chip_dev, rx, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write_read(s_chip_dev, NULL, 1, rx, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write_read(s_chip_dev, tx, 0, rx, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write_read(s_chip_dev, tx, 1, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_write_read(s_chip_dev, tx, 1, rx, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_transfer(s_chip_dev, NULL, rx, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_transfer(s_chip_dev, tx, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_transfer(s_chip_dev, tx, rx, 0));

  TEST_ASSERT_NULL(sys_spi_write(s_chip_dev, tx, sizeof tx));
  TEST_ASSERT_EQUAL_UINT8(7, tspi_last_xfer.cs);
  TEST_ASSERT_EQUAL_UINT8(0, tspi_last_xfer.flags);
  TEST_ASSERT_EQUAL_PTR(tx, tspi_last_xfer.tx);
  TEST_ASSERT_EQUAL_UINT32(3, tspi_last_xfer.tx_len);
  TEST_ASSERT_NULL(tspi_last_xfer.rx);

  TEST_ASSERT_NULL(sys_spi_read(s_chip_dev, rx, 2));
  TEST_ASSERT_NULL(tspi_last_xfer.tx);
  TEST_ASSERT_EQUAL_HEX8(0xA0, rx[0]);
  TEST_ASSERT_EQUAL_HEX8(0xA1, rx[1]);

  TEST_ASSERT_NULL(sys_spi_write_read(s_chip_dev, tx, 2, rx, 3));
  TEST_ASSERT_EQUAL_UINT8(0, tspi_last_xfer.flags);
  TEST_ASSERT_EQUAL_UINT32(2, tspi_last_xfer.tx_len);
  TEST_ASSERT_EQUAL_UINT32(3, tspi_last_xfer.rx_len);

  TEST_ASSERT_NULL(sys_spi_transfer(s_chip_dev, tx, rx, 3));
  TEST_ASSERT_EQUAL_UINT8(SYS_SPI_XFER_DUPLEX, tspi_last_xfer.flags);
  TEST_ASSERT_EQUAL_UINT32(3, tspi_last_xfer.tx_len);
  TEST_ASSERT_EQUAL_UINT32(3, tspi_last_xfer.rx_len);
}

void test_queue_and_queue_batch_override_cs_and_validate_args(void) {
  TEST_ASSERT_NULL(create_raw(1, BUS_TYPE, 0, NULL, 0));
  const tspi_chip_cfg_t ok = {
      .bus = 1, .args = {.cs = 15, .mode = SYS_SPI_MODE_1, .queue_depth = 4, .clock_Hz = 10000000}};
  TEST_ASSERT_NULL(create_raw(3, TSPI_CHIP_TYPE, 0, &ok, sizeof ok));

  uint8_t tx[2] = {0x11, 0x22};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_queue(s_chip_dev, NULL));
  const spi_xfer_t empty = {.cs = 99};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_queue(s_chip_dev, &empty));
  const spi_xfer_t bad_flags = {.cs = 99, .flags = 0x02u, .tx = tx, .tx_len = 2};
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_queue(s_chip_dev, &bad_flags));

  const spi_xfer_t q = {.cs = 99, .flags = SYS_SPI_XFER_DUPLEX, .tx = tx, .tx_len = 2};
  TEST_ASSERT_NULL(sys_spi_queue(s_chip_dev, &q));
  TEST_ASSERT_EQUAL_UINT32(1, tspi_queue_calls);
  TEST_ASSERT_EQUAL_UINT8(15, tspi_last_xfer.cs);
  TEST_ASSERT_EQUAL_UINT8(SYS_SPI_XFER_DUPLEX, tspi_last_xfer.flags);

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_queue_batch(s_chip_dev, NULL, 1));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_spi_queue_batch(s_chip_dev, &q, 0));
  const spi_xfer_t batch[2] = {
      {.tx = tx, .tx_len = 1},
      {.tx = tx + 1, .tx_len = 1},
  };
  TEST_ASSERT_NULL(sys_spi_queue_batch(s_chip_dev, batch, 2));
  TEST_ASSERT_EQUAL_UINT32(1, tspi_batch_calls);
  TEST_ASSERT_EQUAL_UINT8(15, tspi_last_batch.cs);
  TEST_ASSERT_EQUAL_UINT8(2, tspi_last_batch.count);
  TEST_ASSERT_EQUAL_PTR(batch, tspi_last_batch.xfers);
}
