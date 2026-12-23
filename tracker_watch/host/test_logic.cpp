// Desktop checks for tracker_logic.h, running the same scripted cases as the board's "selftest" command.
// c++ -std=c++17 -O1 -Wall -Wextra -fsanitize=address,undefined -o /tmp/tw_test test_logic.cpp && /tmp/tw_test
#include <cstdio>
#include "../scenarios.h"

int main() {
  int n = 0;
  int fails = tw::runScenarios([&](const char* name, bool ok, long got) {
    n++;
    printf("%s  %s (got %ld)\n", ok ? "PASS" : "FAIL", name, got);
  });
  printf("%d of %d cases passed\n", n - fails, n);
  return fails ? 1 : 0;
}
