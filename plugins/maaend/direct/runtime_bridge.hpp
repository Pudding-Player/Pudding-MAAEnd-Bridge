// 插件提供者侧的注入桥连接管理。
//
// 通过注入器把 maaend_bridge.dll 附着到正在运行的 MaaEnd 宿主进程，并把
// MaaFramework C API 的运行时目录与调用转发给宿主内桥。连接文件保存在插件
// 数据目录；本文件不启动或重启 MaaEnd，也不读取宿主私有内存。
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "../bridge/bridge_http_client.hpp"
#include "../bridge/runtime_policy.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace maaend::direct::runtime {

using Obj = json::JsonObject;
using Array = json::JsonArray;
using Val = json::JsonValue;

struct Connection {
  bool valid = false;
  int port = 0;
  std::string token;
  unsigned long target_pid = 0;
  std::string dll_sha256;
};

struct Probe {
  Connection connection;
  bool reachable = false;
  bool policy_ok = false;
  bool image_ok = false;
  std::string error;
  Obj status;
};

struct Host {
  bool available = false;
  std::string catalogVersion;
  std::string frameworkVersion;
  Array methods;
  Obj status;
  std::string error;
};

inline std::filesystem::path DataDirectory() {
  wchar_t buffer[32768]{};
  const DWORD length = GetEnvironmentVariableW(L"PUDDING_PLUGIN_DATA_DIR", buffer, 32768);
  if (!length || length >= 32768) return {};
  std::filesystem::path path(std::wstring(buffer, length));
  return path.is_absolute() ? path : std::filesystem::path{};
}

inline std::filesystem::path ConnectionPath() {
  const auto root = DataDirectory();
  if (root.empty()) return {};
  return root / L"runtime-bridge.json";
}

inline Connection LoadConnection() {
  Connection connection;
  const auto path = ConnectionPath();
  if (path.empty()) return connection;
  std::ifstream file(path, std::ios::binary);
  if (!file) return connection;
  const std::string text((std::istreambuf_iterator<char>(file)), {});
  if (text.empty() || text.size() > 32768) return connection;
  Obj object;
  if (!ParseJsonObject(text, object)) return connection;
  const auto port = object.GetNamedNumber(L"port", 0);
  std::wstring token;
  const auto pid = object.GetNamedNumber(L"targetPid", 0);
  if (!(port >= 1 && port <= 65535) || port != static_cast<int>(port)) return connection;
  if (!TryGetString(object, L"token", token)) return connection;
  if (!(pid >= 1 && pid <= 4294967295.0) || pid != static_cast<unsigned long>(pid))
    return connection;
  connection.port = static_cast<int>(port);
  connection.token = ToUtf8(token);
  connection.target_pid = static_cast<unsigned long>(pid);
  if (connection.token.size() < 16 || connection.token.size() >= 128) return connection;
  for (unsigned char c : connection.token)
    if (c < 33 || c > 126) return connection;
  std::wstring sha;
  if (TryGetString(object, L"dllSha256", sha)) connection.dll_sha256 = ToUtf8(sha);
  connection.valid = true;
  return connection;
}

inline bool SaveConnection(const Connection& connection, std::string& error) {
  const auto path = ConnectionPath();
  if (path.empty()) {
    error = "未设置 PUDDING_PLUGIN_DATA_DIR，无法保存宿主连接配置。";
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    error = "无法创建插件数据目录：" + ec.message();
    return false;
  }
  Obj object;
  InsertInt(object, L"port", connection.port);
  InsertStrUtf8(object, L"token", connection.token);
  InsertInt(object, L"targetPid", static_cast<long long>(connection.target_pid));
  InsertStrUtf8(object, L"dllSha256", connection.dll_sha256);
  const auto pending = path.wstring() + L".pending";
  {
    std::ofstream file(std::filesystem::path(pending), std::ios::binary | std::ios::trunc);
    file << Stringify(object);
    if (!file.good()) {
      error = "无法写入宿主连接配置。";
      return false;
    }
  }
  if (!MoveFileExW(pending.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    error = "无法替换宿主连接配置。";
    return false;
  }
  return true;
}

inline std::string ReadBinary(const std::filesystem::path& path, std::string& error) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    error = "无法读取文件：" + ToUtf8(path.wstring());
    return {};
  }
  return std::string((std::istreambuf_iterator<char>(file)), {});
}

struct LocalFiles {
  std::filesystem::path dll;
  std::filesystem::path injector;
  std::string dll_sha256;
};

inline bool LocateLocalFiles(LocalFiles& out, std::string& error) {
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
  if (!length) {
    error = "无法定位本机提供者路径。";
    return false;
  }
  const std::filesystem::path exe(buffer);
  const auto directory = exe.parent_path();
  const std::filesystem::path candidates[] = {directory / L"bridge", directory};
  for (const auto& candidate : candidates) {
    const auto dll = candidate / runtime_policy::kDllName;
    const auto injector = candidate / runtime_policy::kInjectorName;
    std::error_code ec1, ec2;
    if (std::filesystem::is_regular_file(dll, ec1) &&
        std::filesystem::is_regular_file(injector, ec2)) {
      std::string read_error;
      const auto bytes = ReadBinary(dll, read_error);
      if (bytes.empty()) {
        error = read_error;
        return false;
      }
      out.dll = dll;
      out.injector = injector;
      out.dll_sha256 = Sha256Hex(bytes);
      if (out.dll_sha256.empty()) {
        error = "无法计算注入桥摘要。";
        return false;
      }
      return true;
    }
  }
  error = "插件缺少宿主注入桥文件（bridge/maaend_bridge.dll 与 bridge/maaend_injector.exe）。";
  return false;
}

inline bool FileEquals(const std::filesystem::path& path, const std::string& bytes) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  const std::string existing((std::istreambuf_iterator<char>(file)), {});
  return existing == bytes;
}

inline bool CopyIfChanged(const std::filesystem::path& source,
                          const std::filesystem::path& target, std::string& error) {
  std::string read_error;
  const auto bytes = ReadBinary(source, read_error);
  if (bytes.empty()) {
    error = read_error;
    return false;
  }
  if (FileEquals(target, bytes)) return true;
  const auto pending = target.wstring() + L".pending";
  {
    std::ofstream file(std::filesystem::path(pending), std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file.good()) {
      error = "无法写入桥运行文件。";
      return false;
    }
  }
  if (!MoveFileExW(pending.c_str(), target.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::error_code ec;
    std::filesystem::remove(pending, ec);
    error = "无法替换桥运行文件（文件可能正被宿主占用）。";
    return false;
  }
  return true;
}

inline bool PrepareRuntimeFiles(const LocalFiles& local, std::filesystem::path& runtime_dir,
                                std::string& error) {
  const auto root = DataDirectory();
  if (root.empty()) {
    error = "未设置 PUDDING_PLUGIN_DATA_DIR，无法准备注入桥运行目录。";
    return false;
  }
  runtime_dir = root / L"runtime" / ToW(local.dll_sha256.substr(0, 16));
  std::error_code ec;
  std::filesystem::create_directories(runtime_dir, ec);
  if (ec) {
    error = "无法创建注入桥运行目录：" + ec.message();
    return false;
  }
  return CopyIfChanged(local.injector, runtime_dir / runtime_policy::kInjectorName, error) &&
         CopyIfChanged(local.dll, runtime_dir / runtime_policy::kDllName, error);
}

inline DWORD FindHostPid(int upstream_port, std::string& error) {
  DWORD bytes = 0;
  GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
  if (bytes == 0) {
    error = "无法读取本机监听端口表。";
    return 0;
  }
  std::vector<unsigned char> data(bytes);
  if (GetExtendedTcpTable(data.data(), &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) !=
      NO_ERROR) {
    error = "无法读取本机监听端口表。";
    return 0;
  }
  const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
  std::set<DWORD> owners;
  for (DWORD i = 0; i < table->dwNumEntries; ++i) {
    const auto& row = table->table[i];
    if (ntohs(static_cast<u_short>(row.dwLocalPort)) == upstream_port)
      owners.insert(row.dwOwningPid);
  }
  std::vector<DWORD> hosts;
  for (DWORD pid : owners) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) continue;
    wchar_t buffer[32768]{};
    DWORD length = 32768;
    const bool ok = QueryFullProcessImageNameW(process, 0, buffer, &length);
    USHORT process_machine = 0, native_machine = 0;
    const bool arch_ok = IsWow64Process2(process, &process_machine, &native_machine) &&
                         process_machine == IMAGE_FILE_MACHINE_UNKNOWN &&
                         native_machine == IMAGE_FILE_MACHINE_AMD64;
    CloseHandle(process);
    if (!ok || !arch_ok) continue;
    std::wstring name = std::filesystem::path(std::wstring(buffer, length)).filename().wstring();
    for (auto& c : name) c = static_cast<wchar_t>(towlower(c));
    if (name == L"maaend.exe" || name == L"mxu.exe") hosts.push_back(pid);
  }
  if (hosts.empty()) {
    error = "本机 MaaEnd 服务端口 " + std::to_string(upstream_port) +
            " 的监听进程不是 x64 的 MaaEnd.exe/mxu.exe，或当前权限无法读取。";
    return 0;
  }
  if (hosts.size() > 1) {
    error = "本机服务端口对应多个宿主进程，拒绝选择不确定的目标。";
    return 0;
  }
  return hosts.front();
}

// MXU 在配置端口被占用时会自动顺延。只发现真实 x64 宿主拥有的回环监听，
// 再核对官方只读心跳；注入桥自己的端口及已退出进程的残留端口不能作为上游。
inline int DiscoverUpstreamPort(int preferred, bool require_heartbeat = false) {
  DWORD bytes = 0;
  GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
  if (!bytes) return require_heartbeat ? 0 : preferred;
  std::vector<unsigned char> data(bytes);
  if (GetExtendedTcpTable(data.data(), &bytes, FALSE, AF_INET,
                         TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) return require_heartbeat ? 0 : preferred;
  const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
  std::set<int> candidates;
  for (DWORD i = 0; i < table->dwNumEntries; ++i) {
    const auto& row = table->table[i];
    if (ntohl(row.dwLocalAddr) != INADDR_LOOPBACK && row.dwLocalAddr != INADDR_ANY) continue;
    const int port = ntohs(static_cast<u_short>(row.dwLocalPort));
    std::string error;
    const DWORD host = FindHostPid(port, error);
    if (host && host == row.dwOwningPid) candidates.insert(port);
  }
  auto responds = [](int port) {
    BridgeOptions options;
    options.upstream_port = port;
    options.upstream_receive_timeout_ms = 500;
    WinHttpTransport transport(options);
    const auto reply = transport.Request({"GET", "/api/heartbeat", ""});
    Obj body;
    return !reply.network_error && reply.status == 200 &&
           ParseJsonObject(reply.body, body) && body.GetNamedBoolean(L"ok", false);
  };
  if (candidates.contains(preferred) && responds(preferred)) return preferred;
  std::vector<int> available;
  for (int port : candidates) {
    if (port != preferred && responds(port)) available.push_back(port);
  }
  // 多个宿主时保留显式配置，不能替用户猜选实例。
  return available.size() == 1 ? available.front() : (require_heartbeat ? 0 : preferred);
}

inline int ChoosePort(std::string& error) {
  DWORD bytes = 0;
  GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
  std::vector<unsigned char> data(bytes);
  std::set<int> used;
  if (bytes && GetExtendedTcpTable(data.data(), &bytes, FALSE, AF_INET,
                                   TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i)
      used.insert(ntohs(static_cast<u_short>(table->table[i].dwLocalPort)));
  }
  const int base = runtime_policy::kDefaultPort;
  for (int port = base; port < base + 64; ++port)
    if (!used.contains(port)) return port;
  error = "没有可用的注入桥本机端口。";
  return 0;
}

inline std::string RandomToken() {
  unsigned char bytes[32]{};
  if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return {};
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (unsigned char byte : bytes) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

inline bool BuildEnvironment(const std::string& token, std::vector<wchar_t>& block,
                             std::string& error) {
  std::vector<std::wstring> entries;
  LPWCH raw = GetEnvironmentStringsW();
  if (!raw) {
    error = "无法读取当前进程环境。";
    return false;
  }
  const std::wstring prefix = maaend::http_client::WidenUtf8(runtime_policy::kTokenEnv) + L"=";
  for (LPWCH cursor = raw; *cursor; cursor += wcslen(cursor) + 1) {
    std::wstring entry(cursor);
    if (entry.rfind(prefix, 0) == 0) continue;
    entries.push_back(std::move(entry));
  }
  FreeEnvironmentStringsW(raw);
  entries.push_back(prefix + maaend::http_client::WidenUtf8(token));
  std::sort(entries.begin(), entries.end(), [](const std::wstring& left, const std::wstring& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
  });
  block.clear();
  for (const auto& entry : entries) {
    block.insert(block.end(), entry.begin(), entry.end());
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return true;
}

inline Probe ProbeBridge() {
  Probe probe;
  probe.connection = LoadConnection();
  if (!probe.connection.valid) {
    probe.error = "尚未建立本体注入通道；请先调用 connection.connect。";
    return probe;
  }
  const auto reply = http_client::PostJson(probe.connection.port, "/status", "{}",
                                           probe.connection.token, 8000, 1024 * 1024);
  if (reply.network_error || reply.status != 200) {
    probe.error = "注入桥未响应：" + (reply.network_error ? reply.reason
                                                         : "HTTP " + std::to_string(reply.status));
    return probe;
  }
  Obj status;
  if (!ParseJsonObject(reply.body, status)) {
    probe.error = "注入桥状态响应不是 JSON 对象。";
    return probe;
  }
  if (!status.GetNamedBoolean(L"ok", false)) {
    probe.error = "注入桥拒绝了状态查询。";
    return probe;
  }
  const auto pid = status.GetNamedNumber(L"hostPid", 0);
  if (pid != static_cast<double>(probe.connection.target_pid)) {
    probe.error = "注入桥状态中的宿主进程与连接配置不一致。";
    return probe;
  }
  probe.reachable = true;
  std::wstring policy, image;
  TryGetString(status, L"policyRevision", policy);
  TryGetString(status, L"nativeImage", image);
  probe.policy_ok = ToUtf8(policy) == runtime_policy::kPolicyRevision;
  std::string expected_hash = probe.connection.dll_sha256;
  LocalFiles local;
  std::string ignored;
  if (LocateLocalFiles(local, ignored)) expected_hash = local.dll_sha256;
  probe.image_ok = !expected_hash.empty() && ToUtf8(image) == expected_hash;
  if (!probe.policy_ok || !probe.image_ok)
    probe.error = "宿主内载入的注入桥版本与当前插件不一致，请关闭并重新打开 MaaEnd 后连接。";
  probe.status = status;
  return probe;
}

inline Obj BridgeRequest(const Connection& connection, const std::string& path, const Obj& body,
                         int timeout_ms, bool write) {
  const auto reply = http_client::PostJson(connection.port, path, Stringify(body),
                                           connection.token, timeout_ms);
  if (reply.network_error) {
    if (write) {
      if (reply.reason == "unreachable" || reply.reason == "connect_failed")
        return MakeError("runtime_unavailable", "注入桥未监听，请重新连接 MaaEnd。");
      return MakeError("outcome_unknown", "注入桥未返回完整结果，写入结果未知，请核实状态，不自动重试。");
    }
    return MakeError("runtime_unavailable", "注入桥未响应：" + reply.reason);
  }
  if (reply.status != 200) {
    if (write) return MakeError("outcome_unknown", "注入桥返回异常 HTTP 状态，写入结果未知。");
    return MakeError("runtime_protocol_error",
                     "注入桥返回 HTTP " + std::to_string(reply.status));
  }
  Obj object;
  if (!ParseJsonObject(reply.body, object)) {
    if (write) return MakeError("outcome_unknown", "注入桥响应不是 JSON 对象，写入结果未知。");
    return MakeError("runtime_protocol_error", "注入桥响应不是 JSON 对象。");
  }
  return object;
}

inline void NotifyHost(const std::string& path, const Obj& body) {
  const auto connection = LoadConnection();
  if (!connection.valid) return;
  http_client::PostJson(connection.port, path, Stringify(body), connection.token, 5000,
                        1024 * 1024);
}

inline Host Fetch(BridgeContext& ctx) {
  (void)ctx;
  Host host;
  const auto probe = ProbeBridge();
  if (!probe.reachable) {
    host.error = probe.error;
    return host;
  }
  if (!probe.policy_ok || !probe.image_ok) {
    host.error = probe.error;
    host.status = probe.status;
    return host;
  }
  host.status = probe.status;
  Array methods;
  uint64_t offset = 0;
  for (int page = 0; page < 16; ++page) {
    Obj request;
    InsertInt(request, L"offset", static_cast<long long>(offset));
    InsertInt(request, L"limit", 200);
    const auto reply =
        BridgeRequest(probe.connection, "/runtime/catalog", request, 15000, false);
    if (reply.HasKey(L"error")) {
      Obj error = reply.GetNamedObject(L"error");
      host.error = ToUtf8(error.GetNamedString(L"message", L"读取本体接口目录失败。"));
      return host;
    }
    if (!reply.GetNamedBoolean(L"ok", false)) {
      host.error = "注入桥拒绝了目录查询。";
      return host;
    }
    const std::string version = ToUtf8(reply.GetNamedString(L"catalogVersion", L""));
    if (version.empty()) {
      host.error = "注入桥目录缺少版本标识。";
      return host;
    }
    if (host.catalogVersion.empty()) {
      host.catalogVersion = version;
      host.frameworkVersion = ToUtf8(reply.GetNamedString(L"frameworkVersion", L""));
    } else if (host.catalogVersion != version) {
      host.error = "本体接口目录在分页读取期间发生变化，请重试。";
      return host;
    }
    Array items;
    if (!TryGetArray(reply, L"items", items)) {
      host.error = "注入桥目录缺少 items 数组。";
      return host;
    }
    for (const auto& item : items) methods.Append(item);
    if (!reply.HasKey(L"nextOffset")) break;
    const auto next = reply.Lookup(L"nextOffset");
    if (next.ValueType() != json::JsonValueType::Number) break;
    offset = static_cast<uint64_t>(next.GetNumber());
  }
  host.available = true;
  host.methods = methods;
  return host;
}

inline Obj Describe(BridgeContext& ctx, const std::wstring& method_id, const Host& host) {
  (void)ctx;
  (void)host;
  const auto connection = LoadConnection();
  if (!connection.valid) return MakeError("runtime_unavailable", "尚未建立本体注入通道。");
  Obj request;
  InsertStrUtf8(request, L"methodId", ToUtf8(method_id));
  return BridgeRequest(connection, "/runtime/describe", request, 15000, false);
}

inline bool IsWritableEffect(const std::wstring& effect) { return effect != L"readOnly"; }

inline Obj Call(BridgeContext& ctx, const Host& host, const std::wstring& method_id,
                const std::wstring& effect, const Obj& input, bool write) {
  (void)ctx;
  const auto connection = LoadConnection();
  if (!connection.valid) return MakeError("runtime_unavailable", "尚未建立本体注入通道。");
  if (!host.available)
    return MakeError("runtime_unavailable",
                     host.error.empty() ? "本体注入桥当前不可用。" : host.error);
  if (IsWritableEffect(effect) != write)
    return MakeError(write ? "read_requires_read" : "write_requires_invoke",
                     write ? "此接口只读，请使用 api.read。" : "此接口会改变宿主状态，请使用 api.invoke。");
  Obj request;
  InsertStrUtf8(request, L"methodId", ToUtf8(method_id));
  request.Insert(L"arguments", input);
  if (write) InsertStrUtf8(request, L"catalogVersion", host.catalogVersion);
  if (write) maaend::submission_possible = true;
  return BridgeRequest(connection, write ? "/runtime/invoke" : "/runtime/read", request,
                       write ? 90000 : 45000, write);
}

inline Obj Connect(BridgeContext& ctx) {
  const auto probe = ProbeBridge();
  if (probe.reachable && probe.policy_ok && probe.image_ok) {
    return MakeOk();
  }
  if (probe.reachable && (!probe.policy_ok || !probe.image_ok)) {
    return MakeError("bridge_reload_required",
                     "宿主内载入的注入桥版本与当前插件不一致，请关闭并重新打开 MaaEnd 后连接。");
  }
  LocalFiles local;
  std::string error;
  if (!LocateLocalFiles(local, error)) return MakeError("bridge_files_missing", error);
  int upstream_port = ctx.options ? ctx.options->upstream_port : 12701;
  const DWORD pid = FindHostPid(upstream_port, error);
  if (!pid) return MakeError("host_not_found", error);
  std::filesystem::path runtime_dir;
  if (!PrepareRuntimeFiles(local, runtime_dir, error))
    return MakeError("bridge_prepare_failed", error);
  const int port = ChoosePort(error);
  if (!port) return MakeError("bridge_prepare_failed", error);
  const std::string token = RandomToken();
  if (token.empty()) return MakeError("bridge_prepare_failed", "无法生成访问令牌。");
  Connection connection;
  connection.valid = true;
  connection.port = port;
  connection.token = token;
  connection.target_pid = pid;
  connection.dll_sha256 = local.dll_sha256;
  if (!SaveConnection(connection, error)) return MakeError("bridge_prepare_failed", error);

  std::vector<wchar_t> environment;
  if (!BuildEnvironment(token, environment, error))
    return MakeError("bridge_prepare_failed", error);
  const std::filesystem::path injector = runtime_dir / runtime_policy::kInjectorName;
  std::wstring command = L"\"" + injector.wstring() + L"\" --pid " + std::to_wstring(pid) +
                         L" --port " + std::to_wstring(port) + L" --upstream " +
                         std::to_wstring(upstream_port);
  std::vector<wchar_t> command_line(command.begin(), command.end());
  command_line.push_back(L'\0');
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION child{};
  if (!CreateProcessW(injector.c_str(), command_line.data(), nullptr, nullptr, FALSE,
                      CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, environment.data(),
                      runtime_dir.c_str(), &startup, &child)) {
    return MakeError("bridge_start_failed", "无法启动随插件提供的宿主注入程序。");
  }
  maaend::submission_possible = true;
  const ULONGLONG deadline = GetTickCount64() + 45000;
  DWORD exit_code = 0;
  bool exited = false;
  while (GetTickCount64() < deadline) {
    if (WaitForSingleObject(child.hProcess, 100) == WAIT_OBJECT_0) {
      GetExitCodeProcess(child.hProcess, &exit_code);
      exited = true;
      break;
    }
  }
  if (!exited) {
    TerminateProcess(child.hProcess, 1);
    WaitForSingleObject(child.hProcess, 5000);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return MakeError("connect_timeout",
                     "宿主连接请求超时，注入结果未知；请先读取连接状态，勿重复提交。");
  }
  CloseHandle(child.hThread);
  CloseHandle(child.hProcess);
  const auto after = ProbeBridge();
  if (!after.reachable || !after.policy_ok || !after.image_ok) {
    Obj error = MakeError(
        "bridge_attach_failed",
        (!after.error.empty() && exit_code != 0)
            ? after.error + "（注入器退出码 " + std::to_string(exit_code) + "）"
            : (after.error.empty() ? "宿主注入桥未就绪。" : after.error));
    const bool clearly_not_injected =
        exit_code == runtime_policy::kExitInvalidArgument ||
        exit_code == runtime_policy::kExitInvalidToken ||
        exit_code == runtime_policy::kExitInvalidPort ||
        exit_code == runtime_policy::kExitTargetNotFound ||
        exit_code == runtime_policy::kExitMultipleTargets ||
        exit_code == runtime_policy::kExitTargetRejected ||
        exit_code == runtime_policy::kExitAccessDenied ||
        exit_code == runtime_policy::kExitRemoteWriteFailed ||
        exit_code == runtime_policy::kExitRemoteThreadFailed ||
        exit_code == runtime_policy::kExitBridgeConflict ||
        exit_code == runtime_policy::kExitLoadLibraryFailed;
    if (clearly_not_injected) InsertStrUtf8(error, L"submissionStatus", "notSubmitted");
    return error;
  }
  return MakeOk();
}

}  // namespace maaend::direct::runtime
