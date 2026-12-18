// 宿主内注入桥的 MXU 桌面命令适配层。
//
// 本文件把 MXU 注册在桌面进程内、但未通过本机 HTTP 暴露的命令，按原参数与返回
// 语义在宿主进程内实现。文件、更新、下载、系统、托盘、通知等操作直接使用 Windows
// API；少数与宿主内存私有状态强绑定的命令只能维护桥侧等价状态并在文档中说明边界。
#pragma once

#include "generated/host_commands.hpp"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winhttp.lib")

namespace host {

using std::filesystem::path;

// ---------------------------------------------------------------------------
// 桥侧共享状态
// ---------------------------------------------------------------------------

struct State {
  std::mutex mutex;
  std::atomic<uint16_t> upstreamPort{0};
  std::wstring libDir;
  std::string resourceDir;
  std::string excludeGui;
  std::map<std::string, bool> preActionStop;
  std::set<std::string> destroyedResources;
  std::set<std::string> logSecrets;
  std::atomic<bool> downloadCancelled{false};
  std::atomic<uint64_t> downloadSession{0};
  std::atomic<uint64_t> screencapSequence{0};
  std::atomic<bool> minimizeToTray{false};
  std::atomic<bool> minimizeExplicit{false};
  HWND mainWindow = nullptr;
  bool subclassInstalled = false;
  std::atomic<bool> telemetryEnabled{false};
  std::string telemetryConfig;
  std::atomic<int> vcredistCheck{0};
  HICON trayIcon = nullptr;
  std::mutex trayMutex;
};

inline State& Shared() {
  static State state;
  return state;
}

// 由 runtime_server 在启动时写入上游端口、停止请求与日志脱敏密钥。
inline void SetUpstreamPort(uint16_t port) { Shared().upstreamPort.store(port); }
inline uint16_t UpstreamPort() { return Shared().upstreamPort.load(); }
inline void SetPreActionStop(const std::string& instance, bool stop) {
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.preActionStop[instance] = stop;
}
inline bool GetPreActionStop(const std::string& instance) {
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  const auto found = state.preActionStop.find(instance);
  return found != state.preActionStop.end() && found->second;
}
inline void AddLogSecrets(const std::vector<std::string>& secrets) {
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  for (const auto& secret : secrets) {
    if (secret.empty()) continue;
    state.logSecrets.insert(secret);
    // 与宿主 log_secrets::register 一致，同时登记 JSON 字符串转义后的内容。
    std::string escaped;
    escaped.reserve(secret.size() + 2);
    for (unsigned char c : secret) {
      switch (c) {
        case '"':
          escaped += "\\\"";
          break;
        case '\\':
          escaped += "\\\\";
          break;
        case '\b':
          escaped += "\\b";
          break;
        case '\f':
          escaped += "\\f";
          break;
        case '\n':
          escaped += "\\n";
          break;
        case '\r':
          escaped += "\\r";
          break;
        case '\t':
          escaped += "\\t";
          break;
        default:
          if (c < 0x20) {
            static const char* kHex = "0123456789abcdef";
            escaped += "\\u00";
            escaped.push_back(kHex[c >> 4]);
            escaped.push_back(kHex[c & 15]);
          } else {
            escaped.push_back(static_cast<char>(c));
          }
      }
    }
    if (!escaped.empty()) state.logSecrets.insert(escaped);
  }
}

// ---------------------------------------------------------------------------
// 基础转换、错误与参数读取
// ---------------------------------------------------------------------------

inline std::string U8(const std::wstring& text) {
  if (text.empty()) return {};
  const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0, nullptr, nullptr);
  if (count <= 0) return {};
  std::string out(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), count,
                      nullptr, nullptr);
  return out;
}

inline std::string U8(const path& value) { return U8(value.wstring()); }

inline std::wstring Wide(std::string_view text) {
  if (text.empty()) return {};
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0);
  if (count <= 0) return {};
  std::wstring out(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), count);
  return out;
}

inline std::string WinError(DWORD error) {
  wchar_t buffer[1024]{};
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, buffer,
      static_cast<DWORD>(std::size(buffer)), nullptr);
  if (!length) return "Windows 错误 " + std::to_string(error);
  std::wstring text(buffer, length);
  while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' '))
    text.pop_back();
  return U8(text) + " (错误 " + std::to_string(error) + ")";
}

inline Obj Value(const Val& value) {
  Obj out = MakeOk();
  out.Insert(L"value", value);
  return out;
}
inline Obj Value(const Obj& value) {
  Obj out = MakeOk();
  out.Insert(L"value", value);
  return out;
}
inline Obj Value(const Arr& value) {
  Obj out = MakeOk();
  out.Insert(L"value", value);
  return out;
}
inline Obj ValueNull() { return Value(Val::CreateNullValue()); }
inline Obj ValueString(std::string_view text) {
  return Value(Val::CreateStringValue(ToH(text)));
}
inline Obj ValueBool(bool flag) { return Value(Val::CreateBooleanValue(flag)); }
inline Obj ValueInt(long long number) { return Value(Val::CreateNumberValue((double)number)); }

inline Obj Invalid(const std::string& message) {
  return RuntimeError("invalid_argument", message);
}
inline Obj HostFail(const std::string& message, std::string_view code = "host_command_failed") {
  return MakeError(code, message);
}

inline bool ArgString(const Obj& args, const wchar_t* key, std::string& out, bool required,
                      size_t max_length = 16 * 1024 * 1024) {
  if (!args.HasKey(key)) return !required;
  const auto value = args.Lookup(key);
  if (value.ValueType() != JsonValueType::String) return false;
  out = ToUtf8(value.GetString());
  return out.size() <= max_length;
}

inline bool ArgOptString(const Obj& args, const wchar_t* key, std::optional<std::string>& out,
                         std::string& error) {
  out.reset();
  if (!args.HasKey(key)) return true;
  const auto value = args.Lookup(key);
  if (value.ValueType() == JsonValueType::Null) return true;
  if (value.ValueType() != JsonValueType::String) {
    error = U8(std::wstring(key)) + " 必须是字符串或 null。";
    return false;
  }
  out = ToUtf8(value.GetString());
  return true;
}

inline bool ArgBool(const Obj& args, const wchar_t* key, bool& out, bool required = true) {
  if (!args.HasKey(key)) return !required;
  const auto value = args.Lookup(key);
  if (value.ValueType() != JsonValueType::Boolean) return false;
  out = value.GetBoolean();
  return true;
}

inline bool ArgOptBool(const Obj& args, const wchar_t* key, std::optional<bool>& out,
                       std::string& error) {
  out.reset();
  if (!args.HasKey(key)) return true;
  const auto value = args.Lookup(key);
  if (value.ValueType() == JsonValueType::Null) return true;
  if (value.ValueType() != JsonValueType::Boolean) {
    error = U8(std::wstring(key)) + " 必须是布尔值或 null。";
    return false;
  }
  out = value.GetBoolean();
  return true;
}

inline bool ArgI64(const Obj& args, const wchar_t* key, int64_t& out, bool required = true) {
  if (!args.HasKey(key)) return !required;
  const auto value = args.Lookup(key);
  return ReadSafeInteger(value, out);
}

inline bool ArgOptU64(const Obj& args, const wchar_t* key, std::optional<uint64_t>& out,
                      std::string& error) {
  out.reset();
  if (!args.HasKey(key)) return true;
  const auto value = args.Lookup(key);
  if (value.ValueType() == JsonValueType::Null) return true;
  uint64_t number = 0;
  if (!ReadUnsigned(value, number)) {
    error = U8(std::wstring(key)) + " 必须是非负安全整数或 null。";
    return false;
  }
  out = number;
  return true;
}

inline std::string JsonString(const json::IJsonValue& value) {
  if (value.ValueType() == JsonValueType::String) return ToUtf8(value.GetString());
  return ToUtf8(value.Stringify());
}

// ---------------------------------------------------------------------------
// 路径与文件
// ---------------------------------------------------------------------------

inline path ExePath() {
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
  return length ? path(std::wstring(buffer, length)) : path();
}

inline path ExeDir() {
  const auto exe = ExePath();
  return exe.empty() ? path() : exe.parent_path();
}

inline path DataDir() { return ExeDir(); }

inline path OldDir() { return ExeDir() / L"cache" / L"old"; }
inline path DataOldDir() { return DataDir() / L"cache" / L"old"; }

inline path NormalizePath(const path& input) {
  path out;
  for (const auto& component : input) {
    if (component == L".") continue;
    if (component == L"..") {
      if (out.has_filename() && out.filename() != L"..")
        out = out.parent_path();
      else if (!out.has_root_path())
        out /= L"..";
      continue;
    }
    out /= component;
  }
  return out;
}

inline std::wstring LowerWide(std::wstring text) {
  for (auto& c : text) c = (wchar_t)std::towlower(c);
  return text;
}

inline bool PathStartsWith(const path& child, const path& parent) {
  const auto a = NormalizePath(child);
  const auto b = NormalizePath(parent);
  auto ai = a.begin();
  for (auto bi = b.begin(); bi != b.end(); ++bi, ++ai) {
    if (ai == a.end()) return false;
    if (LowerWide(ai->wstring()) != LowerWide(bi->wstring())) return false;
  }
  return true;
}

inline bool FileExists(const path& value) {
  const DWORD attributes = GetFileAttributesW(value.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool AnyExists(const path& value) {
  return GetFileAttributesW(value.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool DirExists(const path& value) {
  const DWORD attributes = GetFileAttributesW(value.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool IsReparse(const path& value) {
  const DWORD attributes = GetFileAttributesW(value.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

inline bool ReadAllBytes(const path& file, std::string& out, std::string& error) {
  out.clear();
  std::ifstream stream(file, std::ios::binary);
  if (!stream) {
    error = "打开文件失败 [" + U8(file) + "]: " + WinError(GetLastError());
    return false;
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  if (size < 0) {
    error = "读取文件大小失败 [" + U8(file) + "]";
    return false;
  }
  stream.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(size));
  if (size > 0) stream.read(out.data(), size);
  if (!stream && !stream.eof()) {
    error = "读取文件失败 [" + U8(file) + "]";
    return false;
  }
  return true;
}

inline bool WriteAllBytes(const path& file, std::string_view bytes, std::string& error) {
  std::ofstream stream(file, std::ios::binary | std::ios::trunc);
  if (!stream) {
    error = "写入文件失败 [" + U8(file) + "]: " + WinError(GetLastError());
    return false;
  }
  stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  stream.flush();
  if (!stream.good()) {
    error = "写入文件失败 [" + U8(file) + "]";
    return false;
  }
  return true;
}

inline bool IsValidUtf8(std::string_view bytes) {
  if (bytes.empty()) return true;
  return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                             static_cast<int>(bytes.size()), nullptr, 0) != 0;
}

inline bool ResolveLocalFile(const std::string& filename, path& out, std::string& error) {
  const auto exe = NormalizePath(ExeDir());
  const auto joined = NormalizePath(exe / Wide(filename));
  if (!PathStartsWith(joined, exe)) {
    error = "非法文件路径: " + filename;
    return false;
  }
  out = joined;
  return true;
}

inline void RemoveTreeRaw(const path& target, uint64_t& removed, uint64_t& failed) {
  const DWORD attributes = GetFileAttributesW(target.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return;
  const bool reparse = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    if (!reparse) {
      std::error_code ec;
      for (const auto& entry : std::filesystem::directory_iterator(target, ec)) {
        if (ec) break;
        RemoveTreeRaw(entry.path(), removed, failed);
      }
    }
    if (RemoveDirectoryW(target.c_str())) {
      ++removed;
    } else {
      ++failed;
    }
    return;
  }
  if (DeleteFileW(target.c_str())) {
    ++removed;
  } else {
    ++failed;
  }
}

inline bool RemovePath(const path& target) {
  uint64_t removed = 0, failed = 0;
  RemoveTreeRaw(target, removed, failed);
  return failed == 0;
}

inline uint64_t ClearDirContents(const path& dir) {
  uint64_t deleted = 0;
  std::error_code ec;
  if (!DirExists(dir)) return 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) break;
    const DWORD attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) continue;
    bool ok = false;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      ok = RemoveDirectoryW(entry.path().c_str()) ||
           ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 && RemovePath(entry.path()));
      // 对普通目录递归删除；RemoveDirectoryW 仅在空目录成功，失败后再完整删除。
      if (!ok) {
        uint64_t removed = 0, failed = 0;
        RemoveTreeRaw(entry.path(), removed, failed);
        ok = failed == 0;
      }
    } else {
      ok = DeleteFileW(entry.path().c_str()) != 0;
    }
    if (ok) ++deleted;
  }
  return deleted;
}

inline std::filesystem::file_time_type MTime(const path& value, bool& ok) {
  std::error_code ec;
  auto time = std::filesystem::last_write_time(value, ec);
  ok = !ec;
  return time;
}

inline std::string LowerExt(const path& value) {
  return LowerAscii(U8(value.extension()));
}

inline std::string ReadFileU8String(const path& file, bool& ok) {
  std::string bytes;
  std::string ignored;
  ok = ReadAllBytes(file, bytes, ignored);
  if (!ok) return {};
  return bytes;
}

// ---------------------------------------------------------------------------
// 框架加载与版本
// ---------------------------------------------------------------------------

inline FARPROC FrameworkProc(const char* name) {
  const auto resolved = ResolveFunction(name, "MaaFramework.dll");
  return resolved.address ? reinterpret_cast<FARPROC>(resolved.address) : nullptr;
}

inline std::string FrameworkVersionText() { return FrameworkVersion(); }

inline void LoadOptionalFrameworkModules(const path& dir) {
  for (const wchar_t* name : {L"MaaToolkit.dll", L"MaaAgentClient.dll", L"MaaAgentServer.dll"}) {
    if (GetModuleHandleW(name)) continue;
    const auto full = dir / name;
    if (FileExists(full))
      LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  }
}

inline void PrimeOptionalModules() {
  HMODULE framework = GetModuleHandleW(L"MaaFramework.dll");
  if (!framework) return;
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(framework, buffer, 32768);
  if (!length || length >= 32768) return;
  LoadOptionalFrameworkModules(path(std::wstring(buffer, length)).parent_path());
}

inline bool LoadFrameworkAt(const path& lib, bool is_file, std::string& version, std::string& error) {
  const path dir = is_file ? lib.parent_path() : lib;
  if (!AnyExists(lib)) {
    error = "MaaFramework library directory not found: " + U8(lib);
    return false;
  }
  SetDllDirectoryW(dir.c_str());
  const path dll_path = is_file ? lib : lib / L"MaaFramework.dll";
  if (!GetModuleHandleW(L"MaaFramework.dll")) {
    HMODULE module = LoadLibraryExW(dll_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
      error = "Failed to load MaaFramework: " + WinError(GetLastError());
      return false;
    }
  }
  LoadOptionalFrameworkModules(dir);
  version = FrameworkVersionText();
  if (version.empty() || version == "unknown") {
    error = "MaaFramework library not loaded";
    return false;
  }
  const auto init_fn = FrameworkProc("MaaToolkitConfigInitOption");
  if (init_fn) {
    using InitFn = bool (*)(const char*, const char*);
    const std::string data_dir = U8(DataDir());
    try {
      reinterpret_cast<InitFn>(init_fn)(data_dir.c_str(), "{}");
    } catch (...) {
    }
  }
  return true;
}

struct Semver {
  long long major = 0, minor = 0, patch = 0;
  std::vector<std::string> prerelease;
};

inline bool ParseSemver(std::string text, Semver& out) {
  while (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.erase(text.begin());
  const auto plus = text.find('+');
  if (plus != std::string::npos) text.resize(plus);
  const auto dash = text.find('-');
  std::string core = text, pre;
  if (dash != std::string::npos) {
    core = text.substr(0, dash);
    pre = text.substr(dash + 1);
  }
  std::vector<std::string> parts;
  size_t start = 0;
  for (;;) {
    const auto dot = core.find('.', start);
    parts.push_back(core.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  if (parts.size() != 3) return false;
  auto parse_num = [](const std::string& part, long long& value) -> bool {
    if (part.empty()) return false;
    long long result = 0;
    for (char c : part) {
      if (c < '0' || c > '9') return false;
      result = result * 10 + (c - '0');
      if (result > 9007199254740991LL) return false;
    }
    value = result;
    return true;
  };
  if (!parse_num(parts[0], out.major) || !parse_num(parts[1], out.minor) ||
      !parse_num(parts[2], out.patch))
    return false;
  out.prerelease.clear();
  if (!pre.empty()) {
    size_t from = 0;
    for (;;) {
      const auto dot = pre.find('.', from);
      const auto item =
          pre.substr(from, dot == std::string::npos ? std::string::npos : dot - from);
      if (item.empty()) return false;
      out.prerelease.push_back(item);
      if (dot == std::string::npos) break;
      from = dot + 1;
    }
  }
  return true;
}

inline int CompareSemver(const Semver& a, const Semver& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  const bool ae = a.prerelease.empty(), be = b.prerelease.empty();
  if (ae && be) return 0;
  if (ae) return 1;
  if (be) return -1;
  const size_t count = (std::min)(a.prerelease.size(), b.prerelease.size());
  for (size_t i = 0; i < count; ++i) {
    const auto& x = a.prerelease[i];
    const auto& y = b.prerelease[i];
    if (x == y) continue;
    const bool xn = !x.empty() && x.find_first_not_of("0123456789") == std::string::npos;
    const bool yn = !y.empty() && y.find_first_not_of("0123456789") == std::string::npos;
    if (xn && yn) return x.size() != y.size() ? (x.size() < y.size() ? -1 : 1)
                                             : (x < y ? -1 : 1);
    if (xn) return -1;
    if (yn) return 1;
    return x < y ? -1 : 1;
  }
  if (a.prerelease.size() == b.prerelease.size()) return 0;
  return a.prerelease.size() < b.prerelease.size() ? -1 : 1;
}

// ---------------------------------------------------------------------------
// 上游 HTTP 与通用 WinHTTP 辅助
// ---------------------------------------------------------------------------

struct HttpReply {
  int status = 0;
  std::string body;
  bool network_error = false;
  std::string error;
};

inline HttpReply UpstreamRequest(const std::string& method, const std::string& path,
                                 const std::string& body = {}, int timeout_ms = 15000,
                                 size_t max_bytes = 32 * 1024 * 1024) {
  HttpReply reply;
  const uint16_t port = UpstreamPort();
  if (!port) {
    reply.network_error = true;
    reply.error = "上游端口未配置";
    return reply;
  }
  HINTERNET session = WinHttpOpen(L"pudding-maaend-host-bridge/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    reply.network_error = true;
    reply.error = "WinHttpOpen 失败";
    return reply;
  }
  WinHttpSetTimeouts(session, 3000, 3000, 10000, timeout_ms);
  HINTERNET connection = WinHttpConnect(session, L"127.0.0.1", port, 0);
  HINTERNET request = nullptr;
  if (connection) {
    const std::wstring wmethod = Wide(method);
    const std::wstring wpath = Wide(path);
    request = WinHttpOpenRequest(connection, wmethod.c_str(), wpath.c_str(), nullptr,
                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
  }
  if (!request) {
    reply.network_error = true;
    reply.error = "无法连接 MaaEnd 本机服务";
  } else {
    const wchar_t* headers = L"Accept: application/json\r\nContent-Type: application/json\r\n";
    const bool has_body = method != "GET" && method != "HEAD";
    const DWORD body_len = has_body ? static_cast<DWORD>(body.size()) : 0;
    BOOL ok = WinHttpSendRequest(request, headers, static_cast<DWORD>(-1),
                                 has_body && body_len ? const_cast<char*>(body.data()) : nullptr,
                                 body_len, body_len, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);
    if (!ok) {
      reply.network_error = true;
      reply.error = "MaaEnd 本机服务请求失败：" + WinError(GetLastError());
    } else {
      DWORD status = 0, status_size = sizeof(status);
      WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                          WINHTTP_NO_HEADER_INDEX);
      reply.status = static_cast<int>(status);
      std::string data;
      for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
          reply.network_error = true;
          reply.error = "读取上游响应失败";
          break;
        }
        if (!available) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read)) {
          reply.network_error = true;
          reply.error = "读取上游响应失败";
          break;
        }
        if (!read) break;
        if (data.size() + read > max_bytes) {
          reply.network_error = true;
          reply.error = "上游响应过大";
          break;
        }
        data.append(chunk.data(), read);
      }
      reply.body = std::move(data);
    }
  }
  if (request) WinHttpCloseHandle(request);
  if (connection) WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
  return reply;
}

inline std::string StripProxyScheme(std::string proxy, std::string& error) {
  if (proxy.empty()) return proxy;
  const auto scheme_end = proxy.find("://");
  if (scheme_end != std::string::npos) {
    const std::string scheme = LowerAscii(proxy.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https") {
      error = "代理配置失败: 当前桥仅支持 http/https 代理，暂不支持 " + scheme + "://。";
      return {};
    }
    proxy = proxy.substr(scheme_end + 3);
  }
  while (!proxy.empty() && proxy.back() == '/') proxy.pop_back();
  if (proxy.empty()) error = "代理配置失败: 代理地址为空。";
  return proxy;
}

struct HttpHeader {
  std::string name;
  std::string value;
};

inline HttpReply ExternalRequest(const std::string& url, const std::vector<HttpHeader>& headers,
                                 int timeout_ms = 10000, int connect_timeout_ms = 3000,
                                 const std::string& proxy_url = {},
                                 size_t max_bytes = 32 * 1024 * 1024) {
  HttpReply reply;
  std::string proxy_error;
  const std::string proxy = StripProxyScheme(proxy_url, proxy_error);
  if (!proxy_error.empty()) {
    reply.network_error = true;
    reply.error = proxy_error;
    return reply;
  }
  const std::wstring wurl = Wide(url);
  URL_COMPONENTSW parts{};
  parts.dwStructSize = sizeof(parts);
  wchar_t host[512]{};
  wchar_t path_buffer[4096]{};
  parts.lpszHostName = host;
  parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
  parts.lpszUrlPath = path_buffer;
  parts.dwUrlPathLength = static_cast<DWORD>(std::size(path_buffer));
  parts.dwExtraInfoLength = 0;
  if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &parts)) {
    reply.network_error = true;
    reply.error = "请求失败: URL 无效";
    return reply;
  }
  if (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) {
    reply.network_error = true;
    reply.error = "请求失败: 仅支持 http/https 地址";
    return reply;
  }
  const wchar_t* agent = L"MXU/0.1.0 (windows; x86_64) Tauri/2.9.5";
  HINTERNET session = nullptr;
  if (!proxy.empty()) {
    const std::wstring wproxy = Wide(proxy);
    session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NAMED_PROXY, wproxy.c_str(),
                          WINHTTP_NO_PROXY_BYPASS, 0);
  } else {
    session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (!session) {
    reply.network_error = true;
    reply.error = "创建 HTTP 客户端失败: " + WinError(GetLastError());
    return reply;
  }
  WinHttpSetTimeouts(session, connect_timeout_ms, connect_timeout_ms, timeout_ms, timeout_ms);
  HINTERNET connection =
      WinHttpConnect(session, std::wstring(host, parts.dwHostNameLength).c_str(),
                     parts.nPort ? parts.nPort : (parts.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80),
                     0);
  HINTERNET request = nullptr;
  if (connection) {
    const std::wstring wpath(std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
                             std::wstring(parts.lpszExtraInfo ? parts.lpszExtraInfo : L"",
                                          parts.dwExtraInfoLength));
    request = WinHttpOpenRequest(connection, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  }
  if (!request) {
    reply.network_error = true;
    reply.error = "创建 HTTP 客户端失败: " + WinError(GetLastError());
  } else {
    std::wstring header_text;
    for (const auto& header : headers)
      header_text += Wide(header.name) + L": " + Wide(header.value) + L"\r\n";
    BOOL ok = WinHttpSendRequest(request,
                                 header_text.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS
                                                     : header_text.c_str(),
                                 static_cast<DWORD>(header_text.empty() ? 0 : -1),
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);
    if (!ok) {
      reply.network_error = true;
      reply.error = "请求失败: " + WinError(GetLastError());
    } else {
      DWORD status = 0, status_size = sizeof(status);
      WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                          WINHTTP_NO_HEADER_INDEX);
      reply.status = static_cast<int>(status);
      std::string data;
      for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
          reply.network_error = true;
          reply.error = "请求失败: " + WinError(GetLastError());
          break;
        }
        if (!available) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read)) {
          reply.network_error = true;
          reply.error = "请求失败: " + WinError(GetLastError());
          break;
        }
        if (!read) break;
        if (data.size() + read > max_bytes) {
          reply.network_error = true;
          reply.error = "请求失败: 响应超出上限";
          break;
        }
        data.append(chunk.data(), read);
      }
      reply.body = std::move(data);
    }
  }
  if (request) WinHttpCloseHandle(request);
  if (connection) WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
  return reply;
}

// 读取上游 interface.json 状态；上游不可用时退回 exe 同目录 interface.json。
struct InterfaceInfo {
  bool ok = false;
  std::string basePath;
  Obj interfaceObj;
  Obj translations;
  std::string name = "mxu";
  std::string version;
  std::string icon;
};

inline InterfaceInfo LoadInterfaceInfo() {
  InterfaceInfo info;
  const auto reply = UpstreamRequest("GET", "/api/interface", {}, 8000);
  if (!reply.network_error && reply.status == 200) {
    Obj root;
    if (ParseJsonObject(reply.body, root) && TryGetObject(root, L"interface", info.interfaceObj)) {
      std::wstring base;
      if (TryGetString(root, L"basePath", base)) info.basePath = ToUtf8(base);
      TryGetObject(root, L"translations", info.translations);
      info.ok = true;
    }
  }
  if (!info.ok) {
    const auto file = ExeDir() / L"interface.json";
    bool read_ok = false;
    const auto text = ReadFileU8String(file, read_ok);
    if (read_ok && ParseJsonObject(text, info.interfaceObj)) {
      info.basePath = U8(ExeDir());
      info.ok = true;
    }
  }
  if (info.ok) {
    std::wstring name, version, icon;
    if (TryGetString(info.interfaceObj, L"name", name) && !name.empty()) info.name = ToUtf8(name);
    if (TryGetString(info.interfaceObj, L"version", version)) info.version = ToUtf8(version);
    if (TryGetString(info.interfaceObj, L"icon", icon)) info.icon = ToUtf8(icon);
  }
  return info;
}

#include "host_process.hpp"
#include "host_files.hpp"
#include "host_update.hpp"
#include "host_download.hpp"
#include "host_system.hpp"
#include "host_api.hpp"

}  // namespace host
