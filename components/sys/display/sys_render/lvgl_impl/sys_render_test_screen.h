/**
 * @file sys_render_test_screen.h
 * @brief Diagnostic LVGL test screen for sys_render (separate from core LVGL driver glue).
 */
#pragma once

/** @brief What the test screen takes of LVGL's heap at most, in bytes (about 3.1 KB, measured on an ESP32-S3 in QEMU) */
#define SYS_RENDER_LVGL_TEST_SCREEN_BYTES 4096u

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Draws the built-in diagnostic screen (RGB swatches, border, animated bar & counter) on the active screen, in
 * place of what is on it. It lives until that screen is cleaned or deleted.
 */
void sys_render_lvgl_draw_test_screen(void);

#ifdef __cplusplus
}
#endif
