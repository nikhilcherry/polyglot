// Pure layout, shared by the panel and native tests.
#pragma once
#include <stdio.h>
#include "polyglot/messages.h"

namespace drivelink::display {
struct FinaleView {
  char role = '?';
  polyglot::LightProgress event;
  const char* readiness = ""; // e.g. "RF disabled", "Wi-Fi offline" or "Experiment"
};

struct FinaleLines { char row[8][26]{}; };

inline FinaleLines finaleLines(const FinaleView& view) {
  using polyglot::LightStage;
  FinaleLines lines;
  auto& r = lines.row;
  const auto& ev = view.event;
  const auto& m = ev.message;
  const bool on = m.action == 240;
#ifdef POLYGLOT_ONE_NODE
  snprintf(r[0], sizeof(r[0]), "ONE-NODE BACKUP");
#else
  snprintf(r[0], sizeof(r[0]), "POLYGLOT / NODE %c", view.role);
#endif
  if (view.readiness) snprintf(r[1], sizeof(r[1]), "%.25s", view.readiness);
  const char* stage = "";
  switch (ev.stage) {
    case LightStage::Idle: stage = "WAITING"; break;
    case LightStage::Heard: stage = "HEARD"; break;
    case LightStage::Sent: stage = "SENT"; break;
    case LightStage::Delivered: stage = "DELIVERED"; break;
    case LightStage::Received: stage = "RECEIVED"; break;
    case LightStage::Acting: stage = "ACTING"; break;
    case LightStage::Confirmed: stage = "CONFIRMED"; break;
    case LightStage::Unknown: stage = "UNKNOWN RESULT"; break;
    case LightStage::Failed: stage = "FAILED"; break;
  }
  snprintf(r[2], sizeof(r[2]), "%s", stage);
  if (m.id) {
    if (m.rule) snprintf(r[3], sizeof(r[3]), "Rule %u  #%lu", m.rule, static_cast<unsigned long>(static_cast<uint32_t>(m.id)));
    else snprintf(r[3], sizeof(r[3]), "Manual  #%lu", static_cast<unsigned long>(static_cast<uint32_t>(m.id)));
    if (ev.stage == LightStage::Confirmed) snprintf(r[4], sizeof(r[4]), "BULBS %s", on ? "ON" : "OFF");
    else if (ev.error) snprintf(r[4], sizeof(r[4]), "%.25s", ev.error);
    auto observed = [&](LightStage s) { return (ev.stages & (1u << static_cast<unsigned>(s))) != 0; };
    if (view.role == 'B') {
      snprintf(r[5], sizeof(r[5]), "%s%s", observed(LightStage::Received) ? "RECEIVED " : "",
               observed(LightStage::Acting) ? "ACTING" : "");
    } else {
      snprintf(r[5], sizeof(r[5]), "%s%s%s", observed(LightStage::Heard) ? "HEARD " : "",
               observed(LightStage::Sent) ? "SENT " : "", observed(LightStage::Delivered) ? "DELIVERED" : "");
    }
  }
#ifndef POLYGLOT_ONE_NODE
  snprintf(r[6], sizeof(r[6]), "Radio unauthenticated");
#endif
  snprintf(r[7], sizeof(r[7]), "Harmless lights only");
  return lines;
}

// Renders to RAM; pump() sends one I2C page per call.
void renderFinale(const FinaleView& view);
} // namespace drivelink::display
