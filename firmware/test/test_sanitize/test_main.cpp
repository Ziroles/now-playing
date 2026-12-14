// On-board test of uiSanitize: pio test -e test
#include <Arduino.h>
#include <unity.h>
#include "ui.h"

static void check(const char *in, const char *expected) { TEST_ASSERT_EQUAL_STRING(expected, uiSanitize(in).c_str()); }

void test_sanitize() {
  check("Ça va, l'été — “ok”…", "Ça va, l'été — “ok”…");  // accents and typographic punctuation kept
  check("Группа крови", "Группа крови");                 // Cyrillic kept
  check("夜に駆ける (Racing)", "? (Racing)");               // a run of unsupported characters becomes one '?'
  check("THE BOOK 🎵", "THE BOOK ?");                     // 4-byte UTF-8 (emoji)
  check("Cafe\xcc\x81", "Cafe");                          // combining accent dropped
  check("a\xff" "b", "a?b");                              // invalid byte
  check("a\tb\n", "a b");                                 // control characters, trimmed
}

void setup() {
  delay(2000);  // let the serial monitor attach
  UNITY_BEGIN();
  RUN_TEST(test_sanitize);
  UNITY_END();
}
void loop() {}
