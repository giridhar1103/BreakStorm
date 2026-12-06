#include "check.h"
#include "http/parser.h"

using namespace bs::http;

TEST(http_parses_post_with_body) {
  std::string raw = "POST /v1/pod?format=json&x=1 HTTP/1.1\r\nHost: a\r\nContent-Length: 4\r\n\r\nbodyEXTRA";
  Request req;
  auto r = parse_request(raw, req);
  CHECK(r.status == ParseStatus::Complete);
  CHECK_EQ(r.consumed, raw.size() - 5);
  CHECK(req.method == "POST");
  CHECK(req.path == "/v1/pod");
  CHECK(req.query_param("format") == "json");
  CHECK(req.query_param("x") == "1");
  CHECK(req.query_param("nope").empty());
  CHECK(req.body == "body");
  CHECK(req.header("HOST") == "a");
  CHECK(req.keep_alive);
}

TEST(http_waits_for_full_body) {
  Request req;
  auto r = parse_request("POST / HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc", req);
  CHECK(r.status == ParseStatus::Incomplete);
  r = parse_request("GET / HTTP/1.1\r\nHost: a\r\n", req);
  CHECK(r.status == ParseStatus::Incomplete);
}

TEST(http_handles_pipelining) {
  std::string raw = "GET /a HTTP/1.1\r\n\r\nGET /b HTTP/1.1\r\nConnection: close\r\n\r\n";
  Request req;
  auto r1 = parse_request(raw, req);
  CHECK(r1.status == ParseStatus::Complete);
  CHECK(req.path == "/a");
  auto r2 = parse_request(std::string_view(raw).substr(r1.consumed), req);
  CHECK(r2.status == ParseStatus::Complete);
  CHECK(req.path == "/b");
  CHECK(!req.keep_alive);
}

TEST(http_rejects_bad_requests) {
  Request req;
  CHECK(parse_request("BAD\r\n\r\n", req).status == ParseStatus::Error);
  CHECK(parse_request("GET / HTTP/2.0\r\n\r\n", req).error_status == 505);
  CHECK(parse_request("POST / HTTP/1.1\r\nContent-Length: x\r\n\r\n", req).error_status == 400);
  CHECK(parse_request("POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n", req).error_status == 400);
  CHECK(parse_request("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", req).error_status == 501);
  Limits small;
  small.max_body_bytes = 3;
  CHECK(parse_request("POST / HTTP/1.1\r\nContent-Length: 9\r\n\r\n", req, small).error_status == 413);
  std::string huge = "GET / HTTP/1.1\r\nX: " + std::string(20000, 'a');
  CHECK(parse_request(huge, req).error_status == 431);
}

TEST(http_10_defaults_to_close) {
  Request req;
  CHECK(parse_request("GET / HTTP/1.0\r\n\r\n", req).status == ParseStatus::Complete);
  CHECK(!req.keep_alive);
  CHECK(parse_request("GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", req).status == ParseStatus::Complete);
  CHECK(req.keep_alive);
}

TEST(http_serializes_response) {
  Response resp;
  resp.body = "{}";
  std::string out;
  serialize(resp, true, out);
  CHECK(out == "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: keep-alive\r\n\r\n{}");
}

TEST(http_head_response_has_length_but_no_body) {
  Response resp;
  resp.body = "hello";
  std::string out;
  serialize(resp, true, out, true);
  CHECK(out.find("Content-Length: 5") != std::string::npos);
  CHECK(out.size() >= 4 && out.compare(out.size() - 4, 4, "\r\n\r\n") == 0);
}
