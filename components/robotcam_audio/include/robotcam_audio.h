#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

/* The caller owns the bus for the life of the audio service. */
esp_err_t rc_audio_start(i2c_master_bus_handle_t bus, uint64_t boot_id);
bool rc_audio_console_command(const char *line);
