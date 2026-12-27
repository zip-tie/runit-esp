/**
 * @file sim_chips.c
 * @brief The models of the chips on the simulated I2C bus: the ones of this firmware (sim_<chip>.c) and those that came in
 * packages. A chip that has none is registers that keep what is written.
 */
#include "errors.h"
#include "sim_i2c.h"
#include "utils.h"

static void plain_attach(sim_chip_t* c, const uint8_t* cfg, bool fresh) {
  (void)c, (void)cfg, (void)fresh;
}

static void plain_write(sim_chip_t* c, const uint8_t* w, size_t n) {
  c->reg = w[0];
  for (size_t i = 1; i < n; i++) {
    c->r[c->reg++] = w[i];
  }
}

static void plain_read(sim_chip_t* c, uint8_t* r, size_t n) {
  for (size_t i = 0; i < n; i++) {
    r[i] = c->r[c->reg++];
  }
}

LINKER_SET_DEFINE(sim_models, sim_model_t);

/** @brief Models that a package brought. */
typedef struct {
  const sim_model_t* models;  /**< NULL: free */
  uint32_t count;
} set_t;

static set_t s_sets[SIM_MODEL_SETS];

static const sim_model_t* find(const sim_model_t* models, uint32_t count, uint16_t type) {
  for (uint32_t i = 0; i < count; i++) {
    if (models[i].type == type) {
      return &models[i];
    }
  }
  return NULL;
}

const sim_model_t* sim_model(uint16_t type) {
  static const sim_model_t k_plain = {.attach = plain_attach, .write = plain_write, .read = plain_read};
  const sim_model_t* found = find(LINKER_SET_BEGIN(sim_models), LINKER_SET_COUNT(sim_models), type);
  for (uint32_t i = 0; i < SIM_MODEL_SETS && found == NULL; i++) {
    found = find(s_sets[i].models, s_sets[i].count, type);
  }
  return found != NULL ? found : &k_plain;
}

err_h sim_models_add(const void* entries, uint32_t size) {
  const sim_model_t* added = entries;
  const uint32_t count = size / sizeof(*added);
  ERR_CHECK(count != 0 && size % sizeof(*added) == 0, ERR_BAD_ARG);
  err_h err = ERR_NEW(ERR_FULL, .max = SIM_MODEL_SETS);
  sim_lock();
  for (uint32_t i = 0; i < SIM_MODEL_SETS; i++) {
    if (s_sets[i].models == NULL) {
      s_sets[i] = (set_t){.models = added, .count = count};
      err_free(err);
      err = NULL;
      break;
    }
  }
  sim_unlock();
  return err;
}

err_h sim_models_remove(const void* entries) {
  sim_lock();
  err_h err = NULL;
  for (uint32_t i = 0; i < SIM_MODEL_SETS; i++) {
    if (s_sets[i].models == entries) {
      if (sim_i2c_models_used(s_sets[i].models, s_sets[i].count)) {
        err = ERR_NEW(ERR_BAD_ARG);
      } else {
        s_sets[i] = (set_t){0};
      }
    }
  }
  sim_unlock();
  return err;
}
