/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */
#include "critical_error_message.h"
#include "Adapters/adv/display/display.h"
#include "assets/error_bitmaps.h"
#include "charger.h"
#include "main.h"
#include "stm32h7xx_hal.h"
#include "tim.h"
#include <System/Console/nanoprintf.h>
#include <string.h>

#define ERROR_SCREEN_TEXT_COLUMNS 32
#define SDCARD_BOOTLOADER_HOLD_MS 5000U
#define SDCARD_BOOTLOADER_POLL_MS 50U
#define SDCARD_BOOTLOADER_HINT "Hold EDIT+NAV 5s: Bootloader"

extern void platform_bootloader(void);
extern bool platform_has_bootloader(void);

volatile bool debugDisableErrorPoweroff = false;

// This function assumes TIM2 is configured to have a 1MHz clock (1us tick)
// Need to use this instead of HAL_Delay() as critical_error_message() can get
// called in early boot before time for Hal_Delay is configured
static void delay_us(uint32_t us) {
  uint32_t start = __HAL_TIM_GET_COUNTER(&htim2);
  while ((__HAL_TIM_GET_COUNTER(&htim2) - start) < us) {
    // Loop until the desired number of microseconds have passed.
    // This handles counter wrapping correctly because of unsigned arithmetic.
  }
}

static void delay_ms(uint32_t ms) { delay_us(ms * 1000); }

static void draw_error_screen_text_line(uint8_t row, uint8_t fgColor,
                                        const char *text) {
  char buffer[ERROR_SCREEN_TEXT_COLUMNS + 1];

  if (!text || row >= TEXT_HEIGHT) {
    return;
  }

  npf_snprintf(buffer, sizeof(buffer), "%s", text);
  buffer[ERROR_SCREEN_TEXT_COLUMNS] = '\0';

  display_set_foreground((color_t)fgColor);
  for (uint8_t col = 0; col < ERROR_SCREEN_TEXT_COLUMNS && buffer[col] != '\0';
       col++) {
    display_putc_region(row == 0 ? 0 : 1, col, row == 0 ? 0 : row - 1,
                        buffer[col], false);
  }
}

static void draw_error_screen(const ErrorBitmap *bitmap, const char *title,
                              const char *const *detailLines,
                              size_t detailLineCount) {
  uint8_t currentRow = 0;

  // Ensure TIM2 (used by delay_us) and display backlight PWM are running even
  // when a critical error fires during early boot before advSystem::Boot().
  if (htim2.Instance != NULL) {
    HAL_TIM_Base_Start(&htim2);
  }
  if (htim13.Instance != NULL) {
    HAL_TIM_PWM_Start(&htim13, TIM_CHANNEL_1);
  }

  display_set_palette_color(COLOR_WHITE, 0xFFFF);    // WHITE
  display_set_palette_color(COLOR_GURU_TXT, 0xF800); // RED
  display_set_palette_color(COLOR_GURU_BG, 0x0000);  // BLACK
  display_set_background(COLOR_WHITE);
  display_set_foreground(COLOR_GURU_BG);
  // Fault handling owns an independent emergency layout. It must work before
  // application views exist, and cannot rely on the layout of the failed view.
  static const TextRegion errorRegions[] = {
      {8, 4, 704, 24, TEXT_FONT_SMALL}, {8, 30, 704, 690, TEXT_FONT_NORMAL}};
  display_configure_text_regions(errorRegions, 2);
  display_configure_graphics((GraphicsLayout){NULL, 0});
  display_clear(COLOR_WHITE);

  if (bitmap) {
    display_draw_mono_bitmap_rgb565(0, 0, bitmap->data, bitmap->width,
                                    bitmap->height, bitmap->rowBytes, 0x0000,
                                    0xFFFF);
  }

  if (title || detailLineCount > 0) {
    size_t overlayRows = detailLineCount + ((title != NULL) ? 1U : 0U);

    if (overlayRows > TEXT_HEIGHT) {
      overlayRows = TEXT_HEIGHT;
    }

    // Keep the top rows solid white so the fault text stays legible over the
    // illustration regardless of the art in the bitmap.
    display_fill_rect(COLOR_WHITE, 0, 0, DISPLAY_WIDTH,
                      (uint16_t)(overlayRows * CHAR_HEIGHT));
  }

  if (title) {
    draw_error_screen_text_line(currentRow++, COLOR_GURU_TXT, title);
  }

  for (size_t i = 0; i < detailLineCount && currentRow < TEXT_HEIGHT; i++) {
    draw_error_screen_text_line(currentRow++, COLOR_GURU_TXT, detailLines[i]);
  }

  if (title || detailLineCount > 0) {
    display_draw_changed();
  }
}

static __attribute__((noreturn)) void wait_then_poweroff(int shutdownDelay) {
  for (;;) {
    delay_ms(1000);
    if (debugDisableErrorPoweroff) {
      continue;
    }
    if (shutdownDelay-- < 0) {
      powerOff();
    }
  }
}

// show this message and then power down after the given delay (in seconds) so
// only for critical errors where we need to show user a message and cannot
// continue until a reboot
__attribute__((noreturn)) void
critical_error_message(const ErrorBitmap *bitmap, const char *title,
                       const char *const *detailLines, size_t detailLineCount,
                       int shutdownDelay) {
  draw_error_screen(bitmap, title, detailLines, detailLineCount);
  wait_then_poweroff(shutdownDelay);
}

static bool is_key_pressed(GPIO_TypeDef *port, uint16_t pin) {
#ifdef DIY_ACTIVE_LOW_KEYPAD
  return HAL_GPIO_ReadPin(port, pin) == GPIO_PIN_RESET;
#else
  return HAL_GPIO_ReadPin(port, pin) == GPIO_PIN_SET;
#endif
}

static bool is_bootloader_combo_pressed(void) {
  return is_key_pressed(INPUT_EDIT_GPIO_Port, INPUT_EDIT_Pin) &&
         is_key_pressed(INPUT_NAV_GPIO_Port, INPUT_NAV_Pin);
}

static void update_top_status_line(const char *text) {
  char padded[ERROR_SCREEN_TEXT_COLUMNS + 1];
  size_t len = 0;

  if (text) {
    len = strlen(text);
    if (len > ERROR_SCREEN_TEXT_COLUMNS) {
      len = ERROR_SCREEN_TEXT_COLUMNS;
    }
    memcpy(padded, text, len);
  }
  memset(padded + len, ' ', ERROR_SCREEN_TEXT_COLUMNS - len);
  padded[ERROR_SCREEN_TEXT_COLUMNS] = '\0';

  draw_error_screen_text_line(0, COLOR_GURU_TXT, padded);
  display_draw_changed();
}

void critical_sdcard_missing_message(int shutdownDelay) {
  uint32_t holdMs = 0;
  uint32_t idleMs = 0;
  int lastCountdownSec = -1;

  draw_error_screen(&g_sdCardMissingBitmap, SDCARD_BOOTLOADER_HINT, NULL, 0);

  for (;;) {
    delay_ms(SDCARD_BOOTLOADER_POLL_MS);

    if (is_bootloader_combo_pressed()) {
      holdMs += SDCARD_BOOTLOADER_POLL_MS;
      idleMs = 0;

      if (holdMs >= SDCARD_BOOTLOADER_HOLD_MS) {
        if (platform_has_bootloader()) {
          platform_bootloader();
        }
        update_top_status_line("No bootloader installed");
        holdMs = 0;
        lastCountdownSec = -1;
        continue;
      }

      int remainingSec =
          (int)((SDCARD_BOOTLOADER_HOLD_MS - holdMs + 999U) / 1000U);
      if (remainingSec != lastCountdownSec) {
        char status[ERROR_SCREEN_TEXT_COLUMNS + 1];
        lastCountdownSec = remainingSec;
        npf_snprintf(status, sizeof(status), "Bootloader in %ds...",
                     remainingSec);
        update_top_status_line(status);
      }
      continue;
    }

    if (holdMs != 0U) {
      holdMs = 0;
      lastCountdownSec = -1;
      update_top_status_line(SDCARD_BOOTLOADER_HINT);
    }

    idleMs += SDCARD_BOOTLOADER_POLL_MS;
    if (idleMs >= 1000U) {
      idleMs -= 1000U;
      if (debugDisableErrorPoweroff) {
        continue;
      }
      if (shutdownDelay-- < 0) {
        powerOff();
      }
    }
  }
}
