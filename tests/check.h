// Minimal test registry. Each TEST registers itself; CHECK records failures
// without aborting so one run reports everything that broke.
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace bst {

struct Case {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}

inline int& failures() {
  static int f = 0;
  return f;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

}  // namespace bst

#define BST_CAT2(a, b) a##b
#define BST_CAT(a, b) BST_CAT2(a, b)

#define TEST(name)                                                        \
  static void name();                                                     \
  static ::bst::Registrar BST_CAT(reg_, name)(#name, name);               \
  static void name()

#define CHECK(cond)                                                                   \
  do {                                                                                \
    if (!(cond)) {                                                                    \
      std::fprintf(stderr, "  %s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++::bst::failures();                                                            \
    }                                                                                 \
  } while (0)

#define CHECK_EQ(a, b)                                                                          \
  do {                                                                                          \
    auto _va = (a);                                                                             \
    auto _vb = (b);                                                                             \
    if (!(_va == _vb)) {                                                                        \
      std::fprintf(stderr, "  %s:%d: CHECK_EQ failed: %s == %s\n", __FILE__, __LINE__, #a, #b); \
      ++::bst::failures();                                                                      \
    }                                                                                           \
  } while (0)
