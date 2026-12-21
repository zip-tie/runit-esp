/**
 * @file tspy.c
 * @brief The spy of the sys_device suite's test drivers (devtest.h): the trace of their hooks and ops, the failures a
 *        test sets, what each saw. Defines the errors test module, whose ERR_T_LOW the drivers fail with.
 */
#include <stdio.h>
#include <string.h>

#include "devtest.h"

char tspy_trace[1024];
uint8_t tspy_fail[SYS_DEVICE_COUNT];
tspy_seen_t tspy_seen[SYS_DEVICE_COUNT];
uint16_t tspy_suspend_ms;
bool tspy_create_latches;
bool tspy_resume_latches;
uint8_t tspy_suspend_calls[SYS_DEVICE_COUNT];
err_h tspy_suspend_call_err[SYS_DEVICE_COUNT];

void tspy_log(char what, uint8_t id) {
  const size_t at = strlen(tspy_trace);
  (void)snprintf(tspy_trace + at, sizeof tspy_trace - at, "%c%u ", what, (unsigned)id);
}

void tspy_reset(void) {
  tspy_trace[0] = '\0';
  memset(tspy_fail, 0, sizeof tspy_fail);
  memset(tspy_seen, 0, sizeof tspy_seen);
  tspy_suspend_ms = 0;
  tspy_create_latches = false;
  tspy_resume_latches = false;
  memset(tspy_suspend_calls, SYS_DEVICE_ID_NONE, sizeof tspy_suspend_calls);
  for (uint32_t i = 0; i < SYS_DEVICE_COUNT; i++) {
    err_free(tspy_suspend_call_err[i]);
    tspy_suspend_call_err[i] = NULL;
  }
}
