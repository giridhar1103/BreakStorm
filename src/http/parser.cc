#include "http/parser.h"

#include <charconv>

namespace bs::http {

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

bool iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

bool is_token_char(char c) {
  if (c >= 'a' && c <= 'z') return true;
  if (c >= 'A' && c <= 'Z') return true;
  if (c >= '0' && c <= '9') return true;
  switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
    case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
      return true;
    default:
      return false;
  }
}

ParseResult error(int status, const char* why) {
  ParseResult r;
  r.status = ParseStatus::Error;
  r.error_status = status;
  r.error = why;
  return r;
}

}  // namespace

std::string_view Request::header(std::string_view name) const {
  for (const auto& [k, v] : headers) {
    if (iequals(k, name)) return v;
  }
  return {};
}

std::string_view Request::query_param(std::string_view name) const {
  std::string_view q = query;
  while (!q.empty()) {
    size_t amp = q.find('&');
    std::string_view part = q.substr(0, amp);
    size_t eq = part.find('=');
    std::string_view k = part.substr(0, eq);
    if (k == name) return eq == std::string_view::npos ? std::string_view{} : part.substr(eq + 1);
    if (amp == std::string_view::npos) break;
    q.remove_prefix(amp + 1);
  }
  return {};
}

ParseResult parse_request(std::string_view buf, Request& req, const Limits& limits) {
  // Tolerate stray CRLFs between pipelined requests (RFC 9112 2.2).
  size_t lead = 0;
  while (lead + 1 < buf.size() && buf[lead] == '\r' && buf[lead + 1] == '\n') lead += 2;
  std::string_view s = buf.substr(lead);

  size_t head_end = s.find("\r\n\r\n");
  if (head_end == std::string_view::npos) {
    if (s.size() > limits.max_header_bytes) return error(431, "headers too large");
    return {};
  }
  if (head_end > limits.max_header_bytes) return error(431, "headers too large");

  std::string_view head = s.substr(0, head_end);
  size_t line_end = head.find("\r\n");
  std::string_view line = head.substr(0, line_end);

  size_t sp1 = line.find(' ');
  if (sp1 == std::string_view::npos || sp1 == 0) return error(400, "bad request line");
  size_t sp2 = line.find(' ', sp1 + 1);
  if (sp2 == std::string_view::npos) return error(400, "bad request line");

  req = Request{};
  req.method = line.substr(0, sp1);
  for (char c : req.method) {
    if (!is_token_char(c)) return error(400, "bad method");
  }
  req.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
  if (req.target.empty() || req.target.front() != '/') return error(400, "bad target");
  std::string_view version = line.substr(sp2 + 1);
  bool http11;
  if (version == "HTTP/1.1") {
    http11 = true;
  } else if (version == "HTTP/1.0") {
    http11 = false;
  } else {
    return error(505, "unsupported version");
  }

  size_t qmark = req.target.find('?');
  req.path = req.target.substr(0, qmark);
  if (qmark != std::string_view::npos) req.query = req.target.substr(qmark + 1);

  size_t content_length = 0;
  bool have_length = false;
  std::string_view connection;

  std::string_view rest = line_end == std::string_view::npos ? std::string_view{} : head.substr(line_end + 2);
  while (!rest.empty()) {
    size_t eol = rest.find("\r\n");
    std::string_view h = rest.substr(0, eol);
    rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 2);
    if (h.empty()) continue;
    size_t colon = h.find(':');
    if (colon == std::string_view::npos || colon == 0) return error(400, "bad header");
    std::string_view name = h.substr(0, colon);
    for (char c : name) {
      if (!is_token_char(c)) return error(400, "bad header name");
    }
    std::string_view value = trim(h.substr(colon + 1));
    req.headers.emplace_back(name, value);

    if (iequals(name, "content-length")) {
      size_t n = 0;
      auto r = std::from_chars(value.data(), value.data() + value.size(), n);
      if (r.ec != std::errc() || r.ptr != value.data() + value.size()) {
        return error(400, "bad content-length");
      }
      if (have_length && n != content_length) return error(400, "conflicting content-length");
      content_length = n;
      have_length = true;
    } else if (iequals(name, "transfer-encoding")) {
      // Chunked uploads are not needed by any client of this service.
      return error(501, "transfer-encoding not supported");
    } else if (iequals(name, "connection")) {
      connection = value;
    }
  }

  if (content_length > limits.max_body_bytes) return error(413, "body too large");

  size_t body_start = head_end + 4;
  if (s.size() - body_start < content_length) return {};

  req.body = s.substr(body_start, content_length);
  req.keep_alive = http11 ? !iequals(connection, "close") : iequals(connection, "keep-alive");

  ParseResult r;
  r.status = ParseStatus::Complete;
  r.consumed = lead + body_start + content_length;
  return r;
}

const char* reason_phrase(int status) {
  switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 416: return "Range Not Satisfiable";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 505: return "HTTP Version Not Supported";
    default: return "Unknown";
  }
}

void serialize(const Response& resp, bool keep_alive, std::string& out, bool head_only) {
  char num[24];
  out += "HTTP/1.1 ";
  auto r = std::to_chars(num, num + sizeof num, resp.status);
  out.append(num, r.ptr);
  out.push_back(' ');
  out += reason_phrase(resp.status);
  out += "\r\nContent-Type: ";
  out += resp.content_type;
  out += "\r\nContent-Length: ";
  r = std::to_chars(num, num + sizeof num, resp.body.size());
  out.append(num, r.ptr);
  out += keep_alive ? "\r\nConnection: keep-alive" : "\r\nConnection: close";
  for (const auto& [k, v] : resp.headers) {
    out += "\r\n";
    out += k;
    out += ": ";
    out += v;
  }
  out += "\r\n\r\n";
  if (!head_only) out += resp.body;
}

}  // namespace bs::http
