// Host tests: PRG button decoder (debounce, click, long press).
#include <unity.h>

#include "input/button.h"

using namespace drivelink::input;

namespace {

struct Run {
  ButtonDecoder b;
  uint32_t now = 1000;
  int clicks = 0;
  int longs = 0;
  // Holds the given level for `ms`, sampling every millisecond like the main loop.
  void hold(bool pressed, uint32_t ms) {
    for (uint32_t i = 0; i < ms; ++i, ++now) {
      const ButtonEvent e = b.update(pressed, now);
      clicks += e == ButtonEvent::Click;
      longs += e == ButtonEvent::LongPress;
    }
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

void test_short_press_is_one_click_on_release() {
  Run r;
  r.hold(false, 100);
  r.hold(true, 200);
  TEST_ASSERT_EQUAL(0, r.clicks);  // not until released
  r.hold(false, 100);
  TEST_ASSERT_EQUAL(1, r.clicks);
  TEST_ASSERT_EQUAL(0, r.longs);
}

void test_long_press_fires_once_while_held_and_no_click() {
  Run r;
  r.hold(true, ButtonDecoder::LONG_PRESS_MS - 1);  // timed from first contact
  TEST_ASSERT_EQUAL(0, r.longs);
  r.hold(true, 2000);
  TEST_ASSERT_EQUAL(1, r.longs);
  r.hold(false, 100);
  TEST_ASSERT_EQUAL(0, r.clicks);
}

void test_bounces_are_ignored() {
  Run r;
  for (int i = 0; i < 10; ++i) {  // contact chatter: 5 ms on / 5 ms off
    r.hold(true, 5);
    r.hold(false, 5);
  }
  TEST_ASSERT_EQUAL(0, r.clicks);
  // A real press with chatter at both ends still counts once.
  r.hold(true, 3);
  r.hold(false, 2);
  r.hold(true, 150);
  r.hold(false, 3);
  r.hold(true, 2);
  r.hold(false, 100);
  TEST_ASSERT_EQUAL(1, r.clicks);
}

void test_glitch_shorter_than_debounce_is_not_a_click() {
  Run r;
  r.hold(true, ButtonDecoder::DEBOUNCE_MS - 1);
  r.hold(false, 100);
  TEST_ASSERT_EQUAL(0, r.clicks);
}

void test_two_clicks() {
  Run r;
  r.hold(true, 100);
  r.hold(false, 100);
  r.hold(true, 100);
  r.hold(false, 100);
  TEST_ASSERT_EQUAL(2, r.clicks);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_short_press_is_one_click_on_release);
  RUN_TEST(test_long_press_fires_once_while_held_and_no_click);
  RUN_TEST(test_bounces_are_ignored);
  RUN_TEST(test_glitch_shorter_than_debounce_is_not_a_click);
  RUN_TEST(test_two_clicks);
  return UNITY_END();
}
