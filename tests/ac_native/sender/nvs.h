#pragma once
#include <cstdint>

using nvs_handle_t = unsigned;
constexpr int NVS_READWRITE = 1;
constexpr int ESP_ERR_NVS_NOT_FOUND = 2;
int nvs_open(const char*, int, nvs_handle_t*);
int nvs_get_u8(nvs_handle_t, const char*, uint8_t*);
int nvs_set_u8(nvs_handle_t, const char*, uint8_t);
int nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);
