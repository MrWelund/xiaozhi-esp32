#pragma once

#include <esp_err.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <cstddef>
#include <cstdint>

#include "orb_state.h"

typedef struct orb_renderer_t* orb_renderer_handle_t;

typedef struct {
    float fps;
    uint32_t stack_free_min;  // байты
    size_t psram_used;
    bool fault;
} orb_renderer_stats_t;

// Одновременно существует не более одного рендерера. Модуль сам хранит его
// адрес, поэтому после неудачного stop() контекст не теряется: его можно
// получить через orb_renderer_current() и остановить повторно.
esp_err_t orb_renderer_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                             orb_renderer_handle_t* out);

// ESP_OK: всё освобождено, *handle = NULL.
// ESP_ERR_TIMEOUT: задача ещё не вышла, ничего не освобождено, можно повторить.
// ESP_FAIL: FAULT, ресурсы сохраняются до перезагрузки.
esp_err_t orb_renderer_stop(orb_renderer_handle_t* handle, uint32_t timeout_ms = 1000);

orb_renderer_handle_t orb_renderer_current();
void orb_renderer_set_processing(orb_renderer_handle_t handle, bool on);
// Принудительный режим (ORB_IDLE..ORB_SPEAK) и возврат к режиму устройства.
void orb_renderer_set_state(orb_renderer_handle_t handle, OrbState state);
void orb_renderer_set_auto(orb_renderer_handle_t handle);
bool orb_renderer_lock(orb_renderer_handle_t handle, int timeout_ms);
void orb_renderer_unlock(orb_renderer_handle_t handle);
esp_err_t orb_renderer_get_stats(orb_renderer_handle_t handle, orb_renderer_stats_t* out);
