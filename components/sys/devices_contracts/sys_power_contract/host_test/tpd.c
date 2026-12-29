/**
 * @file tpd.c
 * @brief tpd, the suite's USB-PD test driver (pdtest.h): OPTIONS answers the bytes the test set.
 */
#include "pdtest.h"

SYS_DEVICE_TYPE_DECLARE(TPD, 0x7F31)
_Static_assert(TPD_TYPE == TPD_TYPE_ID, "pdtest.h names the type");

sys_power_usb_pd_option_t tpd_options[SYS_POWER_USB_PD_OPTIONS_MAX + 1];
uint32_t tpd_answer_len;
uint32_t tpd_reads;

/** @brief The driver's struct. */
typedef struct {
  uint8_t id;
} tpd_t;

#define SYS_DEVICE_CTX tpd_t

OP_DECLARE_READ_OUT(CONTRACT_PD, OP_OPTIONS) {
  tpd_reads++;
  return cmd_append(out, tpd_options, tpd_answer_len);
}

static err_h create(uint8_t id, tpd_t* c, const cmd_none_t* cfg) {
  (void)cfg;
  c->id = id;
  return NULL;
}

static err_h suspend(tpd_t* c) {
  (void)c;
  return NULL;
}

static err_h resume(tpd_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_R(CONTRACT_PD, OP_OPTIONS),
};

SYS_DEVICE_TYPE_DEFINE(TPD, cmd_none_t, create, suspend, resume, k_ops)
