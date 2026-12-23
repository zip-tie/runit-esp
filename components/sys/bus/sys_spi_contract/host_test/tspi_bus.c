/**
 * @file tspi_bus.c
 * @brief tspi (tspi_bus.h): the driver, and what it keeps for the tests.
 */
#include "tspi_bus.h"

#include "sys_device_driver.h"

uint32_t tspi_attach_calls;
uint32_t tspi_detach_calls;
uint32_t tspi_xfer_calls;
uint32_t tspi_queue_calls;
uint32_t tspi_batch_calls;
spi_attach_args_t tspi_last_attach;
uint8_t tspi_last_cs;
spi_xfer_t tspi_last_xfer;
spi_batch_t tspi_last_batch;
bool tspi_attach_fail;

typedef struct {
  uint8_t dummy;
} tspi_bus_t;

SYS_DEVICE_TYPE_DECLARE(TSPI_BUS, 0x7F31)
_Static_assert(TSPI_BUS_TYPE == TSPI_BUS_TYPE_ID, "tspi_bus.h names the type");
#define SYS_DEVICE_CTX tspi_bus_t

OP_DECLARE_WRITE(CONTRACT_SPI, OP_ATTACH) {
  (void)c, (void)out;
  tspi_attach_calls++;
  tspi_last_attach = *args;
  ERR_CHECK(!tspi_attach_fail, ERR_SPI_CS_TAKEN, .bus = 0, .cs = args->cs, .owner = 9);
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SPI, OP_DETACH) {
  (void)c, (void)out;
  tspi_detach_calls++;
  tspi_last_cs = args->cs;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SPI, OP_XFER) {
  (void)c, (void)out;
  tspi_xfer_calls++;
  tspi_last_xfer = *args;
  if (args->rx != NULL && args->rx_len > 0) {
    for (size_t i = 0; i < args->rx_len; i++) {
      args->rx[i] = (uint8_t)(0xA0u + i);
    }
  }
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SPI, OP_QUEUE) {
  (void)c, (void)out;
  tspi_queue_calls++;
  tspi_last_xfer = *args;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SPI, OP_QUEUE_BATCH) {
  (void)c, (void)out;
  tspi_batch_calls++;
  tspi_last_batch = *args;
  tspi_last_xfer = args->xfers[args->count - 1u];
  return NULL;
}

static err_h tspi_bus_create(uint8_t id, tspi_bus_t* c, const cmd_none_t* cfg) {
  (void)id, (void)c, (void)cfg;
  return NULL;
}

static err_h tspi_bus_hook(tspi_bus_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_bus_ops[] = {
    OP_ENTRY_W(CONTRACT_SPI, OP_ATTACH),
    OP_ENTRY_W(CONTRACT_SPI, OP_DETACH),
    OP_ENTRY_W(CONTRACT_SPI, OP_XFER),
    OP_ENTRY_W(CONTRACT_SPI, OP_QUEUE),
    OP_ENTRY_W(CONTRACT_SPI, OP_QUEUE_BATCH),
};
SYS_DEVICE_TYPE_DEFINE(TSPI_BUS, cmd_none_t, tspi_bus_create, tspi_bus_hook, tspi_bus_hook, k_bus_ops)
