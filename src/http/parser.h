// Incremental HTTP/1.1 request parser. Views point into the caller's
// buffer, so a Request is only valid until that buffer changes.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bs::http {

struct Request {
  std::string_view method;
  std::string_view target;  // path plus query, as sent
  std::string_view path;
  std::string_view query;
  std::string_view body;
  bool keep_alive = true;
  std::vector<std::pair<std::string_view, std::string_view>> headers;

  // Case-insensitive header lookup. Empty view when absent.
  std::string_view header(std::string_view name) const;
  // Value of a query parameter, undecoded. Empty view when absent.
  std::string_view query_param(std::string_view name) const;
};

enum class ParseStatus { Complete, Incomplete, Error };

struct ParseResult {
  ParseStatus status = ParseStatus::Incomplete;
  size_t consumed = 0;    // bytes of buf used by this request when Complete
  int error_status = 0;   // HTTP status to answer with when Error
  const char* error = nullptr;
};

struct Limits {
  size_t max_header_bytes = 16 * 1024;
  size_t max_body_bytes = 1024 * 1024;
};

ParseResult parse_request(std::string_view buf, Request& req, const Limits& limits = {});

struct Response {
  int status = 200;
  std::string content_type = "application/json";
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
};

// Appends the wire form of resp to out. For a HEAD request pass head_only: the
// headers (including the real Content-Length) go out, the body does not.
void serialize(const Response& resp, bool keep_alive, std::string& out, bool head_only = false);

const char* reason_phrase(int status);

}  // namespace bs::http
