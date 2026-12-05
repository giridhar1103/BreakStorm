#include "check.h"
#include "json/json.h"

using bs::json::Value;

TEST(json_parses_nested_document) {
  Value v;
  std::string err;
  CHECK(bs::json::parse(R"({"a":[1,2.5,-3e2],"b":{"c":"x\u00e9\n"},"t":true,"n":null})", v, &err));
  CHECK_EQ(v["a"].size(), size_t{3});
  CHECK_EQ(v["a"][1].as_number(), 2.5);
  CHECK_EQ(v["a"][2].as_int(), int64_t{-300});
  CHECK(v["b"]["c"].as_string() == "x\xc3\xa9\n");
  CHECK(v["t"].as_bool());
  CHECK(v["n"].is_null());
  CHECK(v["missing"]["deeper"].is_null());
}

TEST(json_decodes_surrogate_pairs) {
  Value v;
  CHECK(bs::json::parse(R"("\ud83d\ude00")", v));
  CHECK(v.as_string() == "\xf0\x9f\x98\x80");
}

TEST(json_rejects_malformed_input) {
  Value v;
  const char* bad[] = {"", "{", "[1,]", "{\"a\" 1}", "01", "1.", "\"\\x\"", "\"a", "tru", "[1] 2",
                       "\"\\ud800\"", "{\"a\":1,}", "\"tab\there\""};
  for (const char* s : bad) CHECK(!bs::json::parse(s, v));
}

TEST(json_limits_nesting_depth) {
  std::string deep(100, '[');
  deep += std::string(100, ']');
  Value v;
  CHECK(!bs::json::parse(deep, v));
}

TEST(json_writer_escapes_and_formats) {
  std::string out;
  bs::json::append_quoted(out, "a\"b\\c\n\x01");
  CHECK(out == "\"a\\\"b\\\\c\\n\\u0001\"");
  out.clear();
  bs::json::append_number(out, 30);
  out += ",";
  bs::json::append_number(out, 0.25);
  CHECK(out == "30,0.25");
}
