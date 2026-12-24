/**
 * @file tspi_bus.h
 * @brief tspi, a bus with the SPI contract that runs nothing: it counts the calls and keeps the last of each. The end
 *        of a queued transfer is the test's to give: it calls the `done` of tspi_last_xfer.
 */
#pragma once

#include "sys_spi_contract/sys_spi_contract.h"

#define TSPI_BUS_TYPE_ID 0x7F31u

extern uint32_t tspi_attach_calls;
extern uint32_t tspi_detach_calls;
extern uint32_t tspi_xfer_calls;
extern uint32_t tspi_queue_calls;
extern uint32_t tspi_batch_calls;
extern spi_attach_args_t tspi_last_attach;
extern uint8_t tspi_last_cs;
/** @brief The last transfer of XFER or QUEUE, or the last one of a QUEUE_BATCH. */
extern spi_xfer_t tspi_last_xfer;
extern spi_batch_t tspi_last_batch;
/** @brief ATTACH fails with ERR_SPI_CS_TAKEN. */
extern bool tspi_attach_fail;

/** @brief Clears the counts and what was kept. */
static inline void tspi_reset(void) {
  tspi_attach_calls = tspi_detach_calls = tspi_xfer_calls = tspi_queue_calls = tspi_batch_calls = 0;
  tspi_last_attach = (spi_attach_args_t){0};
  tspi_last_cs = 0;
  tspi_last_xfer = (spi_xfer_t){0};
  tspi_last_batch = (spi_batch_t){0};
  tspi_attach_fail = false;
}
