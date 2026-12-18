// 本机注入桥的最小 HTTP 客户端：只访问 127.0.0.1 的固定端口，关闭代理和重定向。
// 供注入器探测 /status 与提供者调用 /runtime/* 使用。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <winhttp.h>

#include <string>

#pragma comment(lib, "winhttp.lib")

namespace maaend::http_client {

struct Reply {
  int status = 0;
  std::string body;
  bool network_error = false;
  std::string reason;
};

inline std::wstring WidenUtf8(const std::string& text) {
  if (text.empty()) return {};
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
  if (count <= 0) return {};
  std::wstring out(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), count);
  return out;
}

inline Reply PostJson(int port, const std::string& path, const std::string& body,
                      const std::string& token, int timeout_ms = 15000,
                      size_t max_bytes = 64 * 1024 * 1024) {
  Reply reply;
  if (port <= 0 || port > 65535 || path.empty() || path[0] != '/' ||
      path.find_first_of("?#") != std::string::npos ||
      path.find("..") != std::string::npos) {
    reply.network_error = true;
    reply.reason = "invalid_target";
    return reply;
  }
  HINTERNET session = nullptr;
  HINTERNET connection = nullptr;
  HINTERNET request = nullptr;
  auto close_all = [&]() {
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
  };
  session = WinHttpOpen(L"pudding-maaend-runtime/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    reply.network_error = true;
    reply.reason = "winhttp_open_failed";
    return reply;
  }
  WinHttpSetTimeouts(session, 2000, 2000, 5000, timeout_ms);
  connection = WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
  if (!connection) {
    reply.network_error = true;
    reply.reason = "connect_failed";
    close_all();
    return reply;
  }
  request = WinHttpOpenRequest(connection, L"POST", WidenUtf8(path).c_str(), nullptr,
                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
  if (!request) {
    reply.network_error = true;
    reply.reason = "request_failed";
    close_all();
    return reply;
  }
  DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
  WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled));
  std::wstring headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
  if (!token.empty()) headers += L"X-Pudding-Token: " + WidenUtf8(token) + L"\r\n";
  DWORD body_len = static_cast<DWORD>(body.size());
  BOOL ok = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
                               body.empty() ? nullptr : const_cast<char*>(body.data()),
                               body_len, body_len, 0);
  if (ok) ok = WinHttpReceiveResponse(request, nullptr);
  if (!ok) {
    reply.network_error = true;
    const DWORD error = GetLastError();
    reply.reason = error == ERROR_WINHTTP_TIMEOUT
                       ? "timeout"
                       : error == ERROR_WINHTTP_CANNOT_CONNECT ||
                                 error == ERROR_WINHTTP_CONNECTION_ERROR
                             ? "unreachable"
                             : "winhttp_" + std::to_string(error);
    close_all();
    return reply;
  }
  DWORD status_code = 0;
  DWORD size = sizeof(status_code);
  if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &size,
                           WINHTTP_NO_HEADER_INDEX)) {
    reply.network_error = true;
    reply.reason = "status_failed";
    close_all();
    return reply;
  }
  reply.status = static_cast<int>(status_code);
  DWORD content_length = 0;
  size = sizeof(content_length);
  if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                          nullptr, &content_length, &size, nullptr) &&
      content_length > max_bytes) {
    reply.network_error = true;
    reply.reason = "too_large";
    close_all();
    return reply;
  }
  std::string received;
  char buffer[65536];
  for (;;) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available)) {
      reply.network_error = true;
      reply.reason = "read_failed";
      close_all();
      return reply;
    }
    if (available == 0) break;
    const DWORD want = available < sizeof(buffer) ? available : static_cast<DWORD>(sizeof(buffer));
    DWORD got = 0;
    if (!WinHttpReadData(request, buffer, want, &got)) {
      reply.network_error = true;
      reply.reason = "read_failed";
      close_all();
      return reply;
    }
    if (got == 0) break;
    if (received.size() + got > max_bytes) {
      reply.network_error = true;
      reply.reason = "too_large";
      close_all();
      return reply;
    }
    received.append(buffer, got);
  }
  reply.body = std::move(received);
  close_all();
  return reply;
}

}  // namespace maaend::http_client
