/**
 * @file sim_i2c.c
 * @brief ESP-IDF's i2c_master calls on simulated buses. Nobody lists the chips: one is there from the moment a device
 * attaches at its address, with the model of the device's type, and stays. An address nothing attached to does not ack.
 * The parts on pins are in the same table: each at the "address" of its device on a port that no bus has.
 */
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "sim_i2c.h"
#include "sys_device_driver.h"
#include "utils.h"

#define CHIPS_MAX 32u
#define PINS_PORT 0xFFu
#define WRITE_MAX 1100u  // a two-part write as one: a register and the largest frame

/** @brief ESP-IDF's handles are pointers to its own structs: these are ours. */
struct i2c_master_bus_t {
  uint8_t port;
};
struct i2c_master_dev_t {
  sim_chip_t* chip;
};

U_PSRAM_BSS static sim_chip_t s_chip[CHIPS_MAX];

/** @brief The chip at an address of a bus, NULL for none. */
static sim_chip_t* chip_at(uint8_t port, uint16_t addr) {
  for (size_t i = 0; i < CHIPS_MAX; i++) {
    if (s_chip[i].model != NULL && s_chip[i].port == port && s_chip[i].addr == addr) {
      return &s_chip[i];
    }
  }
  return NULL;
}

/** @brief The device being created puts its chip on the bus: a new one, or the one there when it is of the same type. */
static void solder(uint8_t port, uint8_t addr, uint8_t device) {
  const sim_model_t* model = sim_model(sim_device_type(device));
  sim_chip_t* c = chip_at(port, addr);
  for (size_t i = 0; c == NULL && i < CHIPS_MAX; i++) {
    c = s_chip[i].model == NULL ? &s_chip[i] : NULL;
  }
  if (c == NULL || (c->model != NULL && c->device != SYS_DEVICE_ID_NONE)) {
    return;  // the board is full: no ack; or the address has a device: the driver refuses the second one
  }
  const bool fresh = c->model != model;
  if (fresh) {
    memset(c, 0, sizeof(*c));
    c->model = model;
    c->port = port;
    c->addr = addr;
  }
  c->device = device;
  c->line[0] = c->line[1] = SYS_IO_PIN_NONE;
  model->attach(c, sim_device_cfg(device), fresh);
}

void sim_part_place(uint8_t id) {
  if (sim_model(sim_device_type(id))->pulse != NULL) {
    solder(PINS_PORT, id, id);
  }
}

static bool on_line(sys_io_pin_t line, sys_io_pin_t pin) {
  return line.device == pin.device && line.pin == pin.pin;
}

bool sim_part_pulse(sys_io_pin_t pin, const io_pulse_args_t* p) {
  bool high = p->level == 0;  // nobody on it: it is where the pulse left it
  sim_lock();
  for (size_t i = 0; i < CHIPS_MAX; i++) {
    sim_chip_t* c = &s_chip[i];
    if (c->model != NULL && c->port == PINS_PORT && c->device != SYS_DEVICE_ID_NONE &&
        (on_line(c->line[0], pin) || on_line(c->line[1], pin))) {
      high = c->model->pulse(c, pin, p);
      break;
    }
  }
  sim_unlock();
  return high;
}

void sim_i2c_device_gone(uint8_t id) {
  for (size_t i = 0; i < CHIPS_MAX; i++) {
    sim_chip_t* c = &s_chip[i];
    if (c->model != NULL && c->device == id) {
      c->device = SYS_DEVICE_ID_NONE;
      sim_pin_release(c->line[0], false);
      sim_pin_release(c->line[1], false);
    }
  }
}

bool sim_i2c_models_used(const sim_model_t* models, uint32_t count) {
  for (size_t i = 0; i < CHIPS_MAX; i++) {
    if (s_chip[i].model >= models && s_chip[i].model < models + count) {
      if (s_chip[i].device != SYS_DEVICE_ID_NONE) {
        return true;
      }
      s_chip[i].model = NULL;
    }
  }
  return false;
}

void sim_i2c_step(void) {
  for (size_t i = 0; i < CHIPS_MAX; i++) {
    if (s_chip[i].model != NULL && s_chip[i].device != SYS_DEVICE_ID_NONE && s_chip[i].model->step != NULL) {
      s_chip[i].model->step(&s_chip[i]);
    }
  }
}

esp_err_t __wrap_i2c_new_master_bus(const i2c_master_bus_config_t* cfg, i2c_master_bus_handle_t* out) {
  *out = calloc(1, sizeof(**out));
  if (*out == NULL) {
    return ESP_ERR_NO_MEM;
  }
  (*out)->port = (uint8_t)cfg->i2c_port;
  return ESP_OK;
}

esp_err_t __wrap_i2c_del_master_bus(i2c_master_bus_handle_t bus) {
  free(bus);
  return ESP_OK;
}

esp_err_t __wrap_i2c_master_bus_reset(i2c_master_bus_handle_t bus) {
  (void)bus;
  return ESP_OK;
}

/** @brief A probe by a device in its create() is the moment its chip comes to be. */
esp_err_t __wrap_i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t addr, int ms) {
  (void)ms;
  const uint8_t caller = sys_device_caller();
  sim_lock();
  if (sim_device_type(caller) != 0) {
    solder(bus->port, (uint8_t)addr, caller);
  }
  const bool ack = chip_at(bus->port, addr) != NULL;
  sim_unlock();
  return ack ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t __wrap_i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t* cfg,
                                           i2c_master_dev_handle_t* out) {
  *out = calloc(1, sizeof(**out));
  if (*out == NULL) {
    return ESP_ERR_NO_MEM;
  }
  (*out)->chip = chip_at(bus->port, cfg->device_address);
  return ESP_OK;
}

esp_err_t __wrap_i2c_master_bus_rm_device(i2c_master_dev_handle_t dev) {
  free(dev);
  return ESP_OK;
}

/** @brief One transfer: the parts of a write, then a read after a repeated start; either may be empty. */
static esp_err_t transfer(i2c_master_dev_handle_t dev, const uint8_t* w1, size_t n1, const uint8_t* w2, size_t n2,
                          uint8_t* r, size_t rn) {
  static uint8_t joined[WRITE_MAX];  // under the lock
  if (dev->chip == NULL) {
    return ESP_ERR_INVALID_RESPONSE;  // nothing acks
  }
  if (n1 + n2 > sizeof(joined)) {
    return ESP_ERR_INVALID_SIZE;
  }
  sim_lock();
  if (n1 + n2 > 0) {
    memcpy(joined, w1, n1);
    if (n2 > 0) {
      memcpy(joined + n1, w2, n2);
    }
    dev->chip->model->write(dev->chip, joined, n1 + n2);
  }
  if (rn > 0) {
    dev->chip->model->read(dev->chip, r, rn);
  }
  sim_unlock();
  return ESP_OK;
}

esp_err_t __wrap_i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t* w, size_t n, int ms) {
  (void)ms;
  return transfer(dev, w, n, NULL, 0, NULL, 0);
}

esp_err_t __wrap_i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t* r, size_t n, int ms) {
  (void)ms;
  return transfer(dev, NULL, 0, NULL, 0, r, n);
}

esp_err_t __wrap_i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t* w, size_t n, uint8_t* r, size_t rn,
                                             int ms) {
  (void)ms;
  return transfer(dev, w, n, NULL, 0, r, rn);
}

esp_err_t __wrap_i2c_master_multi_buffer_transmit(i2c_master_dev_handle_t dev, i2c_master_transmit_multi_buffer_info_t* b,
                                                  size_t count, int ms) {
  (void)ms;
  return count == 2 ? transfer(dev, b[0].write_buffer, b[0].buffer_size, b[1].write_buffer, b[1].buffer_size, NULL, 0)
                    : ESP_ERR_INVALID_ARG;
}
