// 宿主进程内的注入桥 HTTP 服务。
//
// 只监听 127.0.0.1，校验 Host、拒绝浏览器 Origin 与跨域，要求与注入器共享的
// X-Pudding-Token。所有业务逻辑位于 maafw_runtime.hpp，由宿主内已加载的框架执行。
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

#include "control_ipc.hpp"
#include "maafw_runtime.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace maaend::runtime_server {

using runtime::Arr;
using runtime::Obj;
using runtime::Val;

inline constexpr size_t kMaxHeaderBytes = 16 * 1024;
inline constexpr size_t kMaxInboundBody = 16 * 1024 * 1024;
inline constexpr size_t kMaxResponseBytes = 64 * 1024 * 1024;
inline constexpr int kMaxConnections = 8;

struct Route {
  const char* path;
};

inline const std::vector<Route>& Routes() {
  static const std::vector<Route> routes = {
      {"/status"},        {"/runtime/catalog"}, {"/runtime/describe"},
      {"/runtime/read"},  {"/runtime/invoke"},  {"/runtime/host/secrets"},
      {"/runtime/host/prestop"}, {"/bridge/stop"},
  };
  return routes;
}

inline const Route* FindRoute(std::string_view path) {
  for (const auto& route : Routes())
    if (path == route.path) return &route;
  return nullptr;
}

struct ServerState {
  std::mutex mutex;
  SOCKET listener = INVALID_SOCKET;
  std::thread accept_thread;
  std::atomic<bool> stop{false};
  std::atomic<bool> running{false};
  std::atomic<int> active{0};
  std::string token;
  uint16_t port = 0;
  bool wsa_started = false;
};

inline ServerState& State() {
  static ServerState state;
  return state;
}

inline bool ValidToken(const std::string& token) {
  if (token.size() < 16 || token.size() >= control::kTokenMax) return false;
  for (unsigned char c : token)
    if (c < 33 || c > 126) return false;
  return true;
}

inline void SendAll(SOCKET socket, const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
    const int count = ::send(socket, data.data() + sent, static_cast<int>(data.size() - sent), 0);
    if (count <= 0) return;
    sent += static_cast<size_t>(count);
  }
}

inline void SendResponse(SOCKET socket, int status, const std::string& body) {
  const char* reason = status == 200   ? "OK"
                       : status == 400 ? "Bad Request"
                       : status == 401 ? "Unauthorized"
                       : status == 403 ? "Forbidden"
                       : status == 404 ? "Not Found"
                       : status == 405 ? "Method Not Allowed"
                       : status == 413 ? "Payload Too Large"
                       : status == 503 ? "Service Unavailable"
                                       : "Internal Server Error";
  std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason +
                     "\r\nContent-Type: application/json; charset=utf-8\r\n"
                     "Content-Length: " +
                     std::to_string(body.size()) +
                     "\r\nConnection: close\r\nCache-Control: no-store\r\n";
  if (status == 405) head += "Allow: POST\r\n";
  head += "\r\n";
  SendAll(socket, head + body);
}

inline std::string Trim(std::string_view text) {
  size_t begin = 0, end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
  return std::string(text.substr(begin, end - begin));
}

struct ParsedRequest {
  std::string method;
  std::string path;
  std::map<std::string, std::string> headers;
  std::string body;
  bool ok = false;
  bool too_large = false;
};

inline bool RecvExact(SOCKET socket, std::string& out, size_t want) {
  out.clear();
  out.reserve(want);
  char buffer[16384];
  while (out.size() < want) {
    size_t chunk = want - out.size();
    if (chunk > sizeof(buffer)) chunk = sizeof(buffer);
    const int count = ::recv(socket, buffer, static_cast<int>(chunk), 0);
    if (count <= 0) return false;
    out.append(buffer, static_cast<size_t>(count));
  }
  return true;
}

inline ParsedRequest ReadRequest(SOCKET socket) {
  ParsedRequest request;
  std::string raw;
  raw.reserve(4096);
  char buffer[4096];
  size_t header_end = std::string::npos;
  while (raw.size() < kMaxHeaderBytes + 4096) {
    const int count = ::recv(socket, buffer, sizeof(buffer), 0);
    if (count <= 0) return request;
    raw.append(buffer, static_cast<size_t>(count));
    header_end = raw.find("\r\n\r\n");
    if (header_end != std::string::npos) break;
  }
  if (header_end == std::string::npos || header_end > kMaxHeaderBytes) return request;
  const std::string head = raw.substr(0, header_end);
  const size_t body_received = raw.size() - (header_end + 4);
  const size_t line_end = head.find("\r\n");
  const std::string request_line = line_end == std::string::npos ? head : head.substr(0, line_end);
  const size_t space1 = request_line.find(' ');
  const size_t space2 = space1 == std::string::npos ? std::string::npos
                                                    : request_line.find(' ', space1 + 1);
  if (space1 == std::string::npos || space2 == std::string::npos) return request;
  request.method = Trim(request_line.substr(0, space1));
  request.path = Trim(request_line.substr(space1 + 1, space2 - space1 - 1));
  size_t position = line_end == std::string::npos ? head.size() : line_end + 2;
  while (position < head.size()) {
    size_t next = head.find("\r\n", position);
    if (next == std::string::npos) next = head.size();
    const std::string line = head.substr(position, next - position);
    position = next + 2;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    request.headers[LowerAscii(Trim(line.substr(0, colon)))] = Trim(line.substr(colon + 1));
  }
  if (request.headers.contains("transfer-encoding")) return request;
  size_t content_length = 0;
  if (const auto found = request.headers.find("content-length"); found != request.headers.end()) {
    try {
      content_length = static_cast<size_t>(std::stoull(found->second));
    } catch (...) {
      return request;
    }
  }
  if (content_length > kMaxInboundBody) {
    request.too_large = true;
    request.method = "POST";
    request.path = "/__too_large__";
    return request;
  }
  if (content_length > 0) {
    if (body_received >= content_length) {
      request.body = raw.substr(header_end + 4, content_length);
    } else {
      std::string rest;
      if (!RecvExact(socket, rest, content_length - body_received)) return request;
      request.body = raw.substr(header_end + 4) + rest;
      if (request.body.size() > content_length) request.body.resize(content_length);
    }
  }
  request.ok = true;
  return request;
}

inline Obj BuildStatus() {
  Obj out = MakeOk();
  InsertInt(out, L"hostPid", GetCurrentProcessId());
  InsertStrUtf8(out, L"hostExecutable", runtime::HostExecutablePath());
  InsertStrUtf8(out, L"bridgeVersion", runtime_policy::kBridgeVersion);
  InsertStrUtf8(out, L"policyRevision", runtime_policy::kPolicyRevision);
  InsertStrUtf8(out, L"nativeImage", runtime::NativeImageHash());
  InsertStrUtf8(out, L"catalogVersion", runtime::CatalogVersion());
  const auto framework = runtime::FrameworkVersion();
  if (!framework.empty()) InsertStrUtf8(out, L"frameworkVersion", framework);
  long long total = 2, callable = 2;
  for (const auto& method : runtime::Metadata()) {
    ++total;
    if (runtime::MethodCallable(method)) ++callable;
  }
  for (const auto& method : runtime::host::HostMetadata()) {
    (void)method;
    ++total;
    ++callable;
  }
  InsertInt(out, L"methodCount", total);
  InsertInt(out, L"callableCount", callable);
  Arr modules;
  for (const auto& name : runtime::LoadedMaaModules())
    modules.Append(Val::CreateStringValue(ToH(name)));
  out.Insert(L"loadedModules", modules);
  InsertBool(out, L"injected", true);
  return out;
}

inline std::string SerializeSafe(const Obj& object) {
  const std::string body = Stringify(object);
  if (body.size() > kMaxResponseBytes) {
    return Stringify(runtime::RuntimeError("response_too_large", "响应超出注入桥体积上限。"));
  }
  return body;
}

struct ApartmentGuard {
  bool active = false;
  ApartmentGuard() {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
      active = true;
    } catch (...) {
    }
  }
  ~ApartmentGuard() {
    if (!active) return;
    try {
      winrt::uninit_apartment();
    } catch (...) {
    }
  }
};

inline void HandleClient(SOCKET socket) {
  ApartmentGuard apartment;
  try {
    auto request = ReadRequest(socket);
    auto& state = State();
    std::string token;
    {
      std::lock_guard<std::mutex> lock(state.mutex);
      token = state.token;
    }
    if (request.too_large) {
      SendResponse(socket, 413,
                   Stringify(runtime::RuntimeError("request_too_large", "请求体超出上限。")));
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    if (!request.ok) {
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    auto reject = [&](int status, const char* code, const char* message) {
      SendResponse(socket, status, Stringify(runtime::RuntimeError(code, message)));
    };
    if (request.path.find('?') != std::string::npos) {
      reject(404, "unknown_route", "路径不支持查询串。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    const Route* route = FindRoute(request.path);
    if (!route) {
      reject(404, "unknown_route", "未知路径。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    if (request.method != "POST") {
      reject(405, "method_not_allowed", "该路径只接受 POST。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    const auto host = request.headers.find("host");
    if (host == request.headers.end() || !HostIsLoopbackLiteral(host->second)) {
      reject(host == request.headers.end() ? 400 : 403, "bad_host",
             "Host 必须是 127.0.0.1 或 localhost。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    if (request.headers.contains("origin")) {
      reject(403, "origin_rejected", "注入桥不接受浏览器来源请求。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    if (token.empty()) {
      reject(403, "token_not_configured", "注入桥尚未配置访问令牌。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    const auto supplied = request.headers.find("x-pudding-token");
    if (supplied == request.headers.end() || supplied->second.empty()) {
      reject(401, "missing_token", "缺少 X-Pudding-Token 头。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }
    if (!ConstantTimeEqual(supplied->second, token)) {
      reject(403, "bad_token", "访问令牌不匹配。");
      ::closesocket(socket);
      state.active.fetch_sub(1);
      return;
    }

    Obj args;
    if (!request.body.empty()) {
      if (!ParseJsonObject(request.body, args)) {
        reject(400, "invalid_json", "请求体必须是 JSON 对象。");
        ::closesocket(socket);
        state.active.fetch_sub(1);
        return;
      }
    }
    Obj response;
    if (request.path == "/status") {
      response = BuildStatus();
    } else if (request.path == "/runtime/catalog") {
      response = runtime::Catalog(args);
    } else if (request.path == "/runtime/describe") {
      response = runtime::Describe(args);
    } else if (request.path == "/runtime/read") {
      response = runtime::Invoke("/runtime/read", args);
    } else if (request.path == "/runtime/invoke") {
      response = runtime::Invoke("/runtime/invoke", args);
    } else if (request.path == "/runtime/host/secrets") {
      Arr secrets;
      if (!TryGetArray(args, L"secrets", secrets)) {
        response = runtime::RuntimeError("invalid_argument", "secrets 必须是字符串数组。");
      } else {
        std::vector<std::string> values;
        bool valid = true;
        for (const auto& value : secrets) {
          if (value.ValueType() != runtime::JsonValueType::String) {
            valid = false;
            break;
          }
          values.push_back(ToUtf8(value.GetString()));
        }
        if (!valid) {
          response = runtime::RuntimeError("invalid_argument", "secrets 必须是字符串数组。");
        } else {
          runtime::host::AddLogSecrets(values);
          response = MakeOk();
        }
      }
    } else if (request.path == "/runtime/host/prestop") {
      std::string instanceId;
      bool stop = false;
      if (!runtime::ReadStringArg(args, L"instanceId", instanceId, true, 128) ||
          !TryGetBool(args, L"stop", stop)) {
        response = runtime::RuntimeError("invalid_argument", "需要 instanceId 与 stop。");
      } else {
        runtime::host::SetPreActionStop(instanceId, stop);
        response = MakeOk();
      }
    } else if (request.path == "/bridge/stop") {
      state.stop.store(true);
      response = MakeOk();
      InsertBool(response, L"stopping", true);
    } else {
      response = runtime::RuntimeError("unknown_route", "未知路径。");
    }
    SendResponse(socket, 200, SerializeSafe(response));
  } catch (...) {
    try {
      SendResponse(socket, 500,
                   "{\"ok\":false,\"error\":{\"code\":\"bridge_internal_error\",\"message\":"
                   "\"注入桥处理失败，结果未确认。\"}}");
    } catch (...) {
    }
  }
  ::closesocket(socket);
  State().active.fetch_sub(1);
}

inline void AcceptLoop() {
  auto& state = State();
  const SOCKET listener = state.listener;
  while (!state.stop.load()) {
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(listener, &read_set);
    timeval timeout{};
    timeout.tv_usec = 200000;
    const int ready = ::select(0, &read_set, nullptr, nullptr, &timeout);
    if (ready <= 0) continue;
    sockaddr_in address{};
    int length = sizeof(address);
    SOCKET client = ::accept(listener, reinterpret_cast<sockaddr*>(&address), &length);
    if (client == INVALID_SOCKET) continue;
    if (state.active.load() >= kMaxConnections) {
      SendResponse(client, 503,
                   Stringify(runtime::RuntimeError("busy", "并发连接过多，请稍后重试。")));
      ::closesocket(client);
      continue;
    }
    state.active.fetch_add(1);
    try {
      std::thread([client]() { HandleClient(client); }).detach();
    } catch (...) {
      state.active.fetch_sub(1);
      ::closesocket(client);
    }
  }
  ::closesocket(listener);
  std::lock_guard<std::mutex> lock(state.mutex);
  state.listener = INVALID_SOCKET;
}

inline int StopRuntimeBridge() {
  auto& state = State();
  {
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.running.load()) return runtime_policy::kResultOk;
    state.stop.store(true);
  }
  if (state.accept_thread.joinable()) state.accept_thread.join();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.running.store(false);
  state.token.clear();
  state.port = 0;
  runtime::host::SetUpstreamPort(0);
  state.stop.store(false);
  return runtime_policy::kResultOk;
}

inline int StartRuntimeBridge(uint32_t port, const std::string& token,
                              uint32_t upstream_port = 12701) {
  if (port == 0 || port > 65535) return runtime_policy::kResultInvalidPort;
  if (upstream_port == 0 || upstream_port > 65535) return runtime_policy::kResultInvalidPort;
  if (!ValidToken(token)) return runtime_policy::kResultInvalidToken;
  StopRuntimeBridge();
  auto& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (!state.wsa_started) {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return runtime_policy::kResultStartFailed;
    state.wsa_started = true;
  }
  SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) return runtime_policy::kResultStartFailed;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<u_short>(port));
  if (inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) != 1 ||
      ::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
      ::listen(listener, 16) == SOCKET_ERROR) {
    ::closesocket(listener);
    return runtime_policy::kResultStartFailed;
  }
  runtime::host::PrimeOptionalModules();
  runtime::host::SetUpstreamPort(static_cast<uint16_t>(upstream_port));
  state.listener = listener;
  state.token = token;
  state.port = static_cast<uint16_t>(port);
  state.stop.store(false);
  state.running.store(true);
  try {
    state.accept_thread = std::thread(AcceptLoop);
  } catch (...) {
    ::closesocket(listener);
    state.listener = INVALID_SOCKET;
    state.running.store(false);
    state.token.clear();
    return runtime_policy::kResultStartFailed;
  }
  return runtime_policy::kResultOk;
}

}  // namespace maaend::runtime_server
