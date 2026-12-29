/**
 * @file sim_controls.c
 * @brief The controls of the simulated hardware and their line, one line of text per message: out on QEMU's standard output,
 * in on UART1 (8N1).
 *
 * The board sends JSON, one object per line:
 *   {"boot":1}                                                     the simulation started: every control is told again
 *   {"id":"20.voltage_1","device":20,"type":68,"name":"Voltage 1","kind":"input","unit":"V","scale":1000,"min":0,
 *    "max":26000,"value":0}                                        a control to show; `driven` true: not the user's to set
 *   {"id":"20.voltage_1","value":10000}                            its value changed
 *   {"id":"20.voltage_1","gone":true}                              its device is gone
 *   {"id":"30.line","tx":"6869"}                                   bytes a serial line put out, hex
 *   {"id":"21.picture","row":0,"runs":"f0ffff"}                    a row of a display's next picture, hex; its description also
 *                                                                  has `width` and `height`
 *   {"id":"21.picture","shown":true}                               the rows since the last one of these are a whole picture
 * and takes these lines:
 *   set <id> <value>     an input's value, also before the device exists: it is there when the device is created
 *   send <id> <hex>      bytes into a serial line
 *   list                 every control is told again
 *
 * The same task runs the chips' own work (sim_i2c_step). A second one raises interrupts: the drivers' handlers must run in
 * a real interrupt, since they pick the FromISR calls by it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_intr_alloc.h"
#include "esp_private/startup_internal.h"
#include "sim.h"
#include "utils.h"
#include "xtensa_api.h"

#define LINE_PORT     UART_NUM_1
#define LINE_RX_BUF   2048
#define SIMCALL_WRITE  4
#define SIMCALL_STDOUT 1
#define TEXT_MAX      600u  // a `send` line with 256 bytes in hex, or a description
#define ROW_MAX       2048u  // a display's row of 320 pixels with no two alike, in hex
#define CONTROLS_MAX  320u  // about what a board full of expanders shows
#define IRQ_QUEUE     64u
#define SHOW_EVERY    5u    // steps between two looks for changed values
#define LINE_TASK_PRIO 4
#define IRQ_TASK_PRIO  20
#define LINE_TASK_STACK 4096
#define IRQ_TASK_STACK  2048
#if CONFIG_IDF_TARGET_ESP32
#define IRQ_SOURCE ETS_INTERNAL_SW1_INTR_SOURCE  // the first software interrupt of this core is the Bluetooth controller's
#else
#define IRQ_SOURCE ETS_INTERNAL_SW0_INTR_SOURCE
#endif

/** @brief The firmware's UART calls end in sim_uart.c: the simulation's own line is QEMU's real UART1. */
esp_err_t __real_uart_driver_install(uart_port_t port, int rx, int tx, int queue, QueueHandle_t* events, int flags);
esp_err_t __real_uart_param_config(uart_port_t port, const uart_config_t* cfg);
int __real_uart_read_bytes(uart_port_t port, void* buf, uint32_t len, uint32_t ticks);

/** @brief Work for an interrupt. */
typedef struct {
  void (*fn)(void*);
  void* arg;
} irq_t;

U_RECURSIVE_MUTEX_DEFINE(sim_mutex);
U_QUEUE_DEFINE(sim_irq_queue, IRQ_QUEUE, sizeof(irq_t));
U_TASK_DEFINE(sim_line, LINE_TASK_STACK);
U_TASK_DEFINE(sim_irq, IRQ_TASK_STACK);

U_PSRAM_BSS static sim_ctl_t s_ctl[CONTROLS_MAX];
static volatile irq_t s_irq;  // what the interrupt runs now
static unsigned s_irq_mask;

void sim_lock(void) {
  (void)xSemaphoreTakeRecursive(sim_mutex, portMAX_DELAY);
}

void sim_unlock(void) {
  (void)xSemaphoreGiveRecursive(sim_mutex);
}

/* ---- The table ---- */

/** @brief The control with this ID, added with no description when there is none yet; NULL when the table is full. */
static sim_ctl_t* find_or_add(const char* id) {
  for (size_t i = 0; i < CONTROLS_MAX; i++) {
    if (s_ctl[i].id[0] == '\0') {  // rows are never given back, so nothing follows a free one
      strlcpy(s_ctl[i].id, id, sizeof(s_ctl[i].id));
      return &s_ctl[i];
    }
    if (strcmp(s_ctl[i].id, id) == 0) {
      return &s_ctl[i];
    }
  }
  return NULL;
}

/** @brief The control a model asks for. The table is far larger than what a board shows: a full one ends the run. */
static sim_ctl_t* model_ctl(const char* id) {
  sim_ctl_t* ctl = find_or_add(id);
  if (ctl == NULL) {
    printf("sim: more than %u controls\n", (unsigned)CONTROLS_MAX);
    abort();
  }
  return ctl;
}

/** @brief A value within the control's limits. */
static int32_t clamp(const sim_desc_t* d, int32_t v) {
  return v < d->min ? d->min : v > d->max ? d->max : v;
}

/** @brief A new input value; the model hears of it when the control is live. */
static void set_value(sim_ctl_t* ctl, int32_t value) {
  ctl->set = true;
  ctl->value = ctl->desc != NULL ? clamp(ctl->desc, value) : value;
  ctl->changed = true;
  if (ctl->live && ctl->on_change != NULL) {
    ctl->on_change(ctl->ctx, ctl);
  }
}

sim_ctl_t* sim_ctl(uint8_t device, const char* key, const char* name, const sim_desc_t* desc, sim_changed_f on_change,
                   void* ctx) {
  char id[SIM_ID_MAX];
  snprintf(id, sizeof(id), "%u.%s", (unsigned)device, key);
  sim_lock();
  sim_ctl_t* ctl = model_ctl(id);
  strlcpy(ctl->name, name, sizeof(ctl->name));
  ctl->desc = desc;
  ctl->device = device;
  ctl->on_change = on_change;
  ctl->ctx = ctx;
  if (desc->kind == SIM_OUTPUT || !ctl->set) {
    ctl->value = desc->def;
  }
  ctl->value = clamp(desc, ctl->value);
  ctl->live = true;
  ctl->tell = true;
  sim_unlock();
  return ctl;
}

sim_ctl_t* sim_ctl_n(uint8_t device, const char* key, const char* name, unsigned n, const sim_desc_t* desc,
                     sim_changed_f on_change, void* ctx) {
  char k[SIM_ID_MAX - 4];
  char full[SIM_NAME_MAX];
  snprintf(k, sizeof(k), "%s_%u", key, n);
  snprintf(full, sizeof(full), "%s %u", name, n);
  return sim_ctl(device, k, full, desc, on_change, ctx);
}

void sim_ctl_hide(sim_ctl_t* ctl) {
  if (ctl == NULL || !ctl->live) {
    return;
  }
  sim_lock();
  ctl->live = false;
  ctl->on_change = NULL;
  ctl->tell = true;
  sim_unlock();
}

void sim_ctl_hide_device(uint8_t device) {
  for (size_t i = 0; i < CONTROLS_MAX && s_ctl[i].id[0] != '\0'; i++) {
    if (s_ctl[i].device == device) {
      sim_ctl_hide(&s_ctl[i]);
    }
  }
}

void sim_ctl_show(sim_ctl_t* ctl, int32_t value) {
  if (ctl->value != value) {
    ctl->value = value;
    ctl->changed = true;
  }
}

/** @brief Made with no description when the pin is not set up yet. */
sim_ctl_t* sim_pin_row(sys_io_pin_t pin, const char* key) {
  char id[SIM_ID_MAX];
  snprintf(id, sizeof(id), "%u.%s_%u", (unsigned)pin.device, key, (unsigned)pin.pin);
  sim_lock();
  sim_ctl_t* ctl = model_ctl(id);
  sim_unlock();
  return ctl;
}

static sim_ctl_t* line_of(sys_io_pin_t pin, bool analog) {
  return sim_pin_row(pin, analog ? "mV" : "level");
}

void sim_pin_drive(sys_io_pin_t pin, bool analog, int32_t value) {
  if (!sys_io_pin_valid(pin)) {
    return;
  }
  sim_lock();
  sim_ctl_t* ctl = line_of(pin, analog);
  if (!ctl->driven) {
    ctl->driven = true;
    ctl->tell = ctl->live;
  }
  if (!ctl->set || ctl->value != value) {
    set_value(ctl, value);
  }
  sim_unlock();
}

void sim_pin_release(sys_io_pin_t pin, bool analog) {
  if (!sys_io_pin_valid(pin)) {
    return;
  }
  sim_lock();
  sim_ctl_t* ctl = line_of(pin, analog);
  ctl->driven = false;
  ctl->set = false;  // back to the pin's default once it is set up again
  ctl->tell = ctl->live;
  sim_unlock();
}

/* ---- The line: out ---- */

/** @brief Text out, in one call to the emulator (Xtensa's simcall): a UART's bytes cost it as much each. This task only. */
static void put_line(const char* line, int len) {
  while (len > 0) {
    register int op __asm__("a2") = SIMCALL_WRITE;  // the bytes written after it, or less than 0
    register int fd __asm__("a3") = SIMCALL_STDOUT;
    register const char* from __asm__("a4") = line;
    register int count __asm__("a5") = len;
    __asm__ volatile("simcall" : "+r"(op), "+r"(fd) : "r"(from), "r"(count) : "memory");
    if (op <= 0) {
      return;  // nobody listens
    }
    line += op;
    len -= op;
  }
}

/** @brief Tells one control: its description, its value, or that it is gone. */
static void tell(sim_ctl_t* ctl) {
  static const char* const k_kinds[] = {
      [SIM_INPUT] = "input", [SIM_SWITCH] = "switch", [SIM_OUTPUT] = "output", [SIM_SERIAL] = "serial",
      [SIM_DISPLAY] = "display"};
  static char line[TEXT_MAX];  // this task's only
  int n = 0;
  const bool whole = ctl->tell;
  const bool changed = ctl->changed;
  ctl->tell = false;  // before the value is read: a change from now on is told next time
  ctl->changed = false;
  if (whole && !ctl->live) {
    n = snprintf(line, sizeof(line), "{\"id\":\"%s\",\"gone\":true}\n", ctl->id);
  } else if (whole) {
    const sim_desc_t* d = ctl->desc;
    char size[40] = "";
    if (d->kind == SIM_DISPLAY) {
      uint16_t width, height;
      if (!sim_leds_told(ctl, &width, &height)) {
        sim_lcd_told(ctl, &width, &height);
      }
      snprintf(size, sizeof(size), "\"width\":%u,\"height\":%u,", (unsigned)width, (unsigned)height);
    }
    n = snprintf(line, sizeof(line),
                 "{\"id\":\"%s\",\"device\":%u,\"type\":%u,\"name\":\"%s\",\"kind\":\"%s\",\"unit\":\"%s\",\"scale\":%d,"
                 "\"min\":%d,\"max\":%d,%s\"driven\":%s,\"value\":%d}\n",
                 ctl->id, (unsigned)ctl->device, (unsigned)sim_device_type(ctl->device), ctl->name, k_kinds[d->kind],
                 d->unit, (int)d->scale, (int)d->min, (int)d->max, size, ctl->driven ? "true" : "false", (int)ctl->value);
  } else if (ctl->live && changed) {
    n = snprintf(line, sizeof(line), "{\"id\":\"%s\",\"value\":%d}\n", ctl->id, (int)ctl->value);
  }
  if (n > 0) {
    put_line(line, n);
  }
}

/** @brief Tells every control with something new. */
static void tell_new(void) {
  for (size_t i = 0; i < CONTROLS_MAX && s_ctl[i].id[0] != '\0'; i++) {
    if (s_ctl[i].tell || s_ctl[i].changed) {
      sim_lock();
      tell(&s_ctl[i]);
      sim_unlock();
    }
  }
}

/** @brief Bytes as hex digits; how many digits. */
static int put_hex(char* out, const uint8_t* data, size_t len) {
  static const char k_digits[] = "0123456789abcdef";
  for (size_t i = 0; i < len; i++) {
    out[2 * i] = k_digits[data[i] >> 4];
    out[2 * i + 1] = k_digits[data[i] & 0xFu];
  }
  return (int)(2 * len);
}

void sim_row_out(const sim_ctl_t* ctl, uint16_t row, const uint8_t* runs, size_t len) {
  static char line[ROW_MAX];  // the line's task only
  int n = snprintf(line, sizeof(line), "{\"id\":\"%s\",\"row\":%u,\"runs\":\"", ctl->id, (unsigned)row);
  n += put_hex(line + n, runs, len);
  n += snprintf(line + n, sizeof(line) - (size_t)n, "\"}\n");
  put_line(line, n);
}

void sim_picture_out(const sim_ctl_t* ctl) {
  char line[SIM_ID_MAX + 32];
  put_line(line, snprintf(line, sizeof(line), "{\"id\":\"%s\",\"shown\":true}\n", ctl->id));
}

void sim_serial_out(const sim_ctl_t* ctl, const uint8_t* data, size_t len) {
  static char line[TEXT_MAX];  // the line's task only
  while (len > 0) {
    const size_t part = len < 256 ? len : 256;
    int n = snprintf(line, sizeof(line), "{\"id\":\"%s\",\"tx\":\"", ctl->id);
    n += put_hex(line + n, data, part);
    n += snprintf(line + n, sizeof(line) - (size_t)n, "\"}\n");
    put_line(line, n);
    data += part;
    len -= part;
  }
}

/* ---- The line: in ---- */

/** @brief The number of a hex digit, -1 for another character. */
static int hex(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/** @brief Runs one line from the user; one it does not know is dropped. */
static void take_line(char* line) {
  char* rest = NULL;
  const char* verb = strtok_r(line, " ", &rest);
  const char* id = strtok_r(NULL, " ", &rest);
  char* arg = strtok_r(NULL, " ", &rest);
  if (verb == NULL) {
    return;
  }
  sim_lock();
  if (strcmp(verb, "list") == 0) {
    for (size_t i = 0; i < CONTROLS_MAX && s_ctl[i].id[0] != '\0'; i++) {
      s_ctl[i].tell = s_ctl[i].live;
    }
  } else if (id != NULL && strlen(id) < SIM_ID_MAX && arg != NULL && strcmp(verb, "set") == 0) {
    sim_ctl_t* ctl = find_or_add(id);
    if (ctl != NULL && !ctl->driven && (ctl->desc == NULL || ctl->desc->kind == SIM_INPUT || ctl->desc->kind == SIM_SWITCH)) {
      set_value(ctl, (int32_t)strtol(arg, NULL, 10));
    }
  } else if (id != NULL && strlen(id) < SIM_ID_MAX && arg != NULL && strcmp(verb, "send") == 0) {
    size_t n = 0;
    uint8_t* data = (uint8_t*)arg;  // decoded in place: two digits per byte
    while (hex(arg[2 * n]) >= 0 && hex(arg[2 * n + 1]) >= 0) {
      data[n] = (uint8_t)(hex(arg[2 * n]) << 4 | hex(arg[2 * n + 1]));
      n++;
    }
    sim_uart_in(id, data, n);
  }
  sim_unlock();
}

/** @brief Reads what came on the line and runs each line that is whole. */
static void read_line(void) {
  static char line[TEXT_MAX];
  static size_t len;
  char c;
  while (__real_uart_read_bytes(LINE_PORT, &c, 1, 0) == 1) {
    if (c == '\n') {
      line[len < sizeof(line) ? len : 0] = '\0';  // one too long is dropped
      take_line(line);
      len = 0;
    } else if (c != '\r') {
      len += len < sizeof(line) ? 1 : 0;
      if (len < sizeof(line)) {
        line[len - 1] = c;
      }
    }
  }
}

/** @brief The simulation's task: the line, and the chips' own work, every tick of 10 ms. */
static void line_task(void* arg) {
  (void)arg;
  static const uart_config_t k_cfg = {.baud_rate = 921600,
                                      .data_bits = UART_DATA_8_BITS,
                                      .parity = UART_PARITY_DISABLE,
                                      .stop_bits = UART_STOP_BITS_1,
                                      .source_clk = UART_SCLK_DEFAULT};
  ESP_ERROR_CHECK(__real_uart_driver_install(LINE_PORT, LINE_RX_BUF, 0, 0, NULL, 0));
  ESP_ERROR_CHECK(__real_uart_param_config(LINE_PORT, &k_cfg));
  static char boot[] = "\n{\"boot\":1}\n";  // in RAM: the ESP32's QEMU tells zeros of what is in the flash
  put_line(boot, sizeof(boot) - 1);
  for (uint32_t step = 0;; step++) {
    read_line();
    sim_lock();
    sim_i2c_step();
    sim_unlock();
    if (step % SHOW_EVERY == 0) {
      tell_new();
      sim_uart_step();
    }
    sim_lcd_step();
    sim_leds_step();
    vTaskDelay(pdMS_TO_TICKS(10) > 0 ? pdMS_TO_TICKS(10) : 1);
  }
}

/* ---- Interrupts ---- */

/** @brief The interrupt: runs the work the task below left for it. */
static void irq_handler(void* arg) {
  (void)arg;
  xt_set_intclear(s_irq_mask);
  void (*fn)(void*) = s_irq.fn;
  if (fn != NULL) {
    s_irq.fn = NULL;
    fn(s_irq.arg);
  }
}

/** @brief Raises one interrupt per piece of work, a software interrupt of the core it runs on. */
static void irq_task(void* arg) {
  (void)arg;
  intr_handle_t handle;
  ESP_ERROR_CHECK(esp_intr_alloc(IRQ_SOURCE, 0, irq_handler, NULL, &handle));
  s_irq_mask = 1u << esp_intr_get_intno(handle);
  irq_t work;
  for (;;) {
    if (xQueueReceive(sim_irq_queue, &work, portMAX_DELAY) == pdTRUE) {
      s_irq.arg = work.arg;
      s_irq.fn = work.fn;
      while (s_irq.fn != NULL) {  // taken at once; the loop is for a core with its interrupts masked
        xt_set_intset(s_irq_mask);
      }
    }
  }
}

void sim_interrupt(void (*fn)(void*), void* arg) {
  const irq_t work = {.fn = fn, .arg = arg};
  (void)xQueueSend(sim_irq_queue, &work, portMAX_DELAY);
}

/** @brief The task above is on this core and more urgent than the caller: it is done with all that it took from the queue. */
bool sim_interrupts_done(void) {
  return uxQueueMessagesWaiting(sim_irq_queue) == 0;
}

/** @brief Starts the simulation before app_main: the firmware does not know of it. */
ESP_SYSTEM_INIT_FN(sim_start, SECONDARY, BIT(0), 900) {
  U_TASK_START(sim_irq, irq_task, NULL, IRQ_TASK_PRIO, U_CORE_IO);
  U_TASK_START(sim_line, line_task, NULL, LINE_TASK_PRIO, U_CORE_IO);
  return ESP_OK;
}
