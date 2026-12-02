#pragma once
#include <cstddef>
#include <cstdint>

constexpr int RMT_CHANNEL_0 = 0;
constexpr int ESP_OK = 0;
constexpr int pdMS_TO_TICKS(int ms) { return ms; }
struct rmt_item32_t { uint16_t level0, duration0, level1, duration1; };
int rmt_write_items(int, const rmt_item32_t*, int, bool);
int rmt_wait_tx_done(int, int);
