#include <cstdio>
#include <cstring>

#include "check.h"

int main(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int ran = 0;
  for (const auto& c : bst::registry()) {
    if (filter && !std::strstr(c.name, filter)) continue;
    int before = bst::failures();
    c.fn();
    ++ran;
    std::printf("%s %s\n", bst::failures() == before ? "ok  " : "FAIL", c.name);
  }
  std::printf("\n%d tests, %d failed checks\n", ran, bst::failures());
  return bst::failures() == 0 ? 0 : 1;
}
