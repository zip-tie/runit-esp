/**
 * @file test_board_id.c
 * @brief The board's identity (board_id.md): the id and the name from the store or the defaults, what a save keeps and
 *        when it is taken, the names and ids it refuses, the boot id and the build id.
 *
 * The store is the RAM one (fake_nvs.h); each test starts with an empty flash and calls board_id_init (a boot).
 */
#include <string.h>

#include "board_id.h"
#include "cmd.h"
#include "esp_app_desc.h"
#include "fake_nvs.h"
#include "kconfig/board_id.h"
#include "nvs_store.h"

#include "host_platform.h"
#include "host_test.h"

/** @brief What board_id keeps in the store: the id, then the name zero-padded to 16 bytes. */
typedef struct __attribute__((packed)) {
  uint8_t id;
  char name[16];
} kept_t;

static nvs_store_ns_t s_ns;

void setUp(void) {
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init("nvs"));
  TEST_ASSERT_NULL(nvs_store_open("nvs", "board_id", &s_ns));
}

/** @brief Keeps `len` bytes as board_id's value, as an earlier boot would have. */
static void keep(const void* value, uint32_t len) {
  TEST_ASSERT_NULL(nvs_store_set(s_ns, "board", value, len));
}

/** @brief A boot: board_id_init must succeed. */
static void boot(void) {
  TEST_ASSERT_NULL(board_id_init());
}

/** @brief Asserts board_id() and board_name(). */
static void assert_identity(uint8_t id, const char* name) {
  char got[BOARD_NAME_SIZE];
  memset(got, 0x55, sizeof got);
  board_name(got);
  TEST_ASSERT_EQUAL_HEX8(id, board_id());
  TEST_ASSERT_EQUAL_STRING(name, got);
}

/** @brief Asserts what the store keeps: `id` and `name`, zero-padded. */
static void assert_kept(uint8_t id, const char* name) {
  kept_t want = {.id = id};
  strncpy(want.name, name, sizeof want.name);
  kept_t got;
  uint32_t len = sizeof got;
  TEST_ASSERT_NULL(nvs_store_get(s_ns, "board", &got, &len));
  TEST_ASSERT_EQUAL_UINT32(17, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(&want, &got, sizeof want);
}

/** @brief Asserts that board_id_save refuses the pair with ERR_BAD_ARG and keeps nothing. */
static void assert_refused(uint8_t id, const char* name) {
  err_h e = board_id_save(id, name);
  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, err_tag(e));
  err_free(e);
  TEST_ASSERT_FALSE(board_id_pending());
  uint32_t len = 0;
  err_h none = nvs_store_get(s_ns, "board", NULL, &len);
  TEST_ASSERT_EQUAL_HEX32(ERR_NVS_NOT_FOUND, err_tag(none));
  err_free(none);
}

/* ---- boot ------------------------------------------------------------------------------------------------------- */

void test_board_id_with_nothing_kept_is_the_default_id_and_name(void) {
  boot();

  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT);
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_kept_is_the_boards_from_the_boot(void) {
  const kept_t kept = {.id = 7, .name = "lab-7"};
  keep(&kept, sizeof kept);

  boot();

  assert_identity(7, "lab-7");
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_kept_with_another_size_is_ignored(void) {
  const kept_t kept = {.id = 7, .name = "lab-7"};
  keep(&kept, sizeof kept - 1);

  boot();

  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_kept_that_is_no_boards_id_leaves_the_default_id_and_the_name(void) {
  const kept_t kept = {.id = CMD_SRC_CLIENT_FIRST, .name = "lab"};
  keep(&kept, sizeof kept);

  boot();

  assert_identity(CONFIG_BOARD_ID_DEFAULT, "lab");
}

void test_board_id_kept_name_that_is_no_name_leaves_the_default_name_and_the_id(void) {
  kept_t kept = {.id = 9};
  memset(kept.name, 'x', sizeof kept.name); /* no NUL within the 16 bytes */
  keep(&kept, sizeof kept);

  boot();

  assert_identity(9, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_kept_empty_name_leaves_the_default_name(void) {
  const kept_t kept = {.id = 9, .name = ""};
  keep(&kept, sizeof kept);

  boot();

  assert_identity(9, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_boot_after_a_save_takes_the_saved_pair(void) {
  boot();
  TEST_ASSERT_NULL(board_id_save(0x21, "next"));

  boot();

  assert_identity(0x21, "next");
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_init_gives_the_stores_error_and_keeps_the_defaults(void) {
  const kept_t kept = {.id = 7, .name = "lab-7"};
  keep(&kept, sizeof kept);
  fake_nvs_fail(FAKE_NVS_GET, 0);

  err_h e = board_id_init();

  TEST_ASSERT_EQUAL_HEX32(ERR_ESP_ERR, err_tag(e));
  err_free(e);
  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_init_gives_the_error_of_the_namespaces_open(void) {
  fake_nvs_fail(FAKE_NVS_OPEN, 0);

  err_h e = board_id_init();

  TEST_ASSERT_EQUAL_HEX32(ERR_ESP_ERR, err_tag(e));
  err_free(e);
  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_init_sets_the_defaults_again_over_a_pair_taken_before(void) {
  boot();
  TEST_ASSERT_NULL(board_id_save(0x21, "next"));
  board_id_apply();
  fake_nvs_reset(); /* a new flash */
  TEST_ASSERT_NULL(nvs_store_init("nvs"));

  boot();

  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT);
  TEST_ASSERT_FALSE(board_id_pending());
}

/* ---- boot id and build id --------------------------------------------------------------------------------------- */

void test_board_boot_id_is_the_random_number_of_the_boot(void) {
  host_random_push(0xDEADBEEF);
  boot();
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, board_boot_id());

  host_random_push(0x01020304);
  boot();
  TEST_ASSERT_EQUAL_HEX32(0x01020304, board_boot_id());
}

void test_board_boot_id_is_never_0(void) {
  host_random_push(0);
  boot();
  TEST_ASSERT_EQUAL_HEX32(1, board_boot_id()); /* 0 is a hello's "none" */
}

void test_board_build_id_is_the_first_4_bytes_of_the_firmwares_sha256(void) {
  static const uint8_t sha[32] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
  memcpy(fake_app_desc.app_elf_sha256, sha, sizeof sha);

  boot();

  TEST_ASSERT_EQUAL_HEX32(0x44332211, board_build_id()); /* the bytes in memory order, little-endian */
}

/* ---- save and apply --------------------------------------------------------------------------------------------- */

void test_board_id_save_keeps_the_pair_and_uses_it_only_once_applied(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(0x21, "next"));

  assert_kept(0x21, "next");
  assert_identity(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT); /* the answer still leaves under the old id */
  TEST_ASSERT_TRUE(board_id_pending());
  board_id_apply();
  assert_identity(0x21, "next");
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_save_with_an_empty_name_keeps_the_default_name(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(0x21, ""));

  assert_kept(0x21, CONFIG_BOARD_NAME_DEFAULT);
  board_id_apply();
  assert_identity(0x21, CONFIG_BOARD_NAME_DEFAULT);
}

void test_board_id_save_of_a_new_name_only_is_pending(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(0x00, "other"));

  TEST_ASSERT_TRUE(board_id_pending());
  board_id_apply();
  assert_identity(0x00, "other");
}

void test_board_id_save_of_a_new_id_only_is_pending(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(0x05, "runit"));

  TEST_ASSERT_TRUE(board_id_pending());
}

void test_board_id_save_of_the_same_pair_is_not_pending(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(CONFIG_BOARD_ID_DEFAULT, CONFIG_BOARD_NAME_DEFAULT));

  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_save_takes_no_id_and_the_whole_board_range(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(CMD_SRC_NONE, "a"));
  TEST_ASSERT_NULL(board_id_save(CMD_SRC_BOARD_FIRST, "a"));
  TEST_ASSERT_NULL(board_id_save(CMD_SRC_BOARD_LAST, "a"));

  assert_kept(0xEF, "a");
}

void test_board_id_save_refuses_an_id_that_is_no_boards(void) {
  boot();

  assert_refused(0xF0, "a"); /* the first client's */
  assert_refused(0xFE, "a"); /* the board's own commands' */
  assert_refused(0xFF, "a");
}

void test_board_id_save_takes_a_name_of_15_printable_characters(void) {
  boot();

  TEST_ASSERT_NULL(board_id_save(1, " ~abcdefghijklm")); /* the first and the last printable one */

  assert_kept(1, " ~abcdefghijklm");
  board_id_apply();
  assert_identity(1, " ~abcdefghijklm");
}

void test_board_id_save_refuses_a_name_of_16_characters(void) {
  boot();

  assert_refused(1, "abcdefghijklmnop");
}

void test_board_id_save_refuses_a_name_with_a_character_that_is_not_printable(void) {
  boot();

  assert_refused(1, "ab\x1f");
  assert_refused(1, "ab\x7f");
  assert_refused(1, "\x80");
}

void test_board_id_save_that_the_store_fails_is_its_error_and_nothing_waits(void) {
  boot();
  fake_nvs_fail(FAKE_NVS_SET, 0);

  err_h e = board_id_save(0x21, "next");

  TEST_ASSERT_EQUAL_HEX32(ERR_ESP_ERR, err_tag(e));
  err_free(e);
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_id_save_whose_namespace_does_not_open_is_its_error(void) {
  boot();
  fake_nvs_fail(FAKE_NVS_OPEN, 0);

  err_h e = board_id_save(0x21, "next");

  TEST_ASSERT_EQUAL_HEX32(ERR_ESP_ERR, err_tag(e));
  err_free(e);
  TEST_ASSERT_FALSE(board_id_pending());
}

void test_board_name_is_the_whole_buffer_zero_padded(void) {
  boot();
  TEST_ASSERT_NULL(board_id_save(1, "ab"));
  board_id_apply();
  char got[BOARD_NAME_SIZE];
  memset(got, 0x55, sizeof got);

  board_name(got);

  static const char want[BOARD_NAME_SIZE] = "ab";
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, BOARD_NAME_SIZE);
}
