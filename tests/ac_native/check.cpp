// First frame from Node A's external remote capture on 2026-12-01.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <iterator>
#include "polyglot/ac_ir.h"
using namespace polyglot;

int main() {
  constexpr uint32_t sample[] = {
#include "../vectors/coolix-24c.inc"
  };
  Capture capture;
  capture.count = std::size(sample);
  std::copy(std::begin(sample), std::end(sample), capture.timings);
  AcMonitor monitor;
  assert(!monitor.seen && monitor.captures == 0 && monitor.lastCount == 0);
  monitor.observe(capture);
  assert(monitor.seen && monitor.seenState == 0xB2BF40);
  assert(monitor.captures == 1 && monitor.lastCount == 99);
  uint32_t state;
  capture.overflow = true;
  assert(!acDecode(capture, state));
  capture.overflow = false;
  capture.captureLoss = true;
  assert(!acDecode(capture, state));
  capture.captureLoss = false;
  capture.count--;
  assert(!acDecode(capture, state));
  monitor.observe(capture);
  assert(monitor.captures == 2 && monitor.lastCount == 98 && monitor.seenState == 0xB2BF40);
  capture.count++;
  capture.timings[3] = 540;  // bit now disagrees with its inverse
  assert(!acDecode(capture, state));
  std::printf("0x%06X\n", unsigned(monitor.seenState));
}
