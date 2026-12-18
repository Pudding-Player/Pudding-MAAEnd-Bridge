// 宿主进程内的 MaaFramework C API 运行时桥。
//
// 在 MaaEnd 进程内解析已加载的 MaaFramework/MaaToolkit/MaaAgentClient/MaaAgentServer
// 导出函数，按生成的签名元数据把 JSON 参数转换为 x64 C ABI 调用，并维护桥签发的
// 句柄、调用结果与事件队列。不能在进程外调用这些句柄：它们指向宿主进程内的对象。
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

#include "maaend_bridge_core.h"
#include "generated/maafw_api.hpp"
#include "runtime_policy.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace maaend::runtime {

using Obj = json::JsonObject;
using Arr = json::JsonArray;
using Val = json::JsonValue;
using json::JsonValueType;

inline constexpr size_t kMaxEvents = 512;
inline constexpr size_t kMaxCStringReturn = 4 * 1024 * 1024;
inline constexpr size_t kMaxInputArray = 100000;

// ---------------------------------------------------------------------------
// 基础编码与 JSON 辅助
// ---------------------------------------------------------------------------

inline std::string Base64Encode(const void* data, size_t size) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto* bytes = static_cast<const unsigned char*>(data);
  std::string out;
  out.reserve((size + 2) / 3 * 4);
  for (size_t i = 0; i < size; i += 3) {
    const size_t count = (std::min)(size_t{3}, size - i);
    const uint32_t bits = (static_cast<uint32_t>(bytes[i]) << 16) |
                          (count > 1 ? static_cast<uint32_t>(bytes[i + 1]) << 8 : 0) |
                          (count > 2 ? bytes[i + 2] : 0);
    out.push_back(kAlphabet[(bits >> 18) & 63]);
    out.push_back(kAlphabet[(bits >> 12) & 63]);
    out.push_back(count > 1 ? kAlphabet[(bits >> 6) & 63] : '=');
    out.push_back(count > 2 ? kAlphabet[bits & 63] : '=');
  }
  return out;
}

inline int Base64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

inline bool Base64Decode(std::string_view text, std::vector<uint8_t>& out) {
  out.clear();
  int buffer = 0, bits = 0;
  size_t padding = 0;
  for (char c : text) {
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
    if (c == '=') {
      padding++;
      continue;
    }
    if (padding) return false;
    const int value = Base64Value(c);
    if (value < 0) return false;
    buffer = (buffer << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFF));
      if (out.size() > 32 * 1024 * 1024) return false;
    }
  }
  if (bits >= 6) return false;
  return true;
}

inline bool ReadSafeInteger(const json::IJsonValue& value, int64_t& out) {
  if (value.ValueType() != JsonValueType::Number) return false;
  const double number = value.GetNumber();
  if (!std::isfinite(number) || std::floor(number) != number ||
      number < -9007199254740991.0 || number > 9007199254740991.0)
    return false;
  out = static_cast<int64_t>(number);
  return true;
}

inline bool ReadUnsigned(const json::IJsonValue& value, uint64_t& out) {
  int64_t signed_value = 0;
  if (!ReadSafeInteger(value, signed_value) || signed_value < 0) return false;
  out = static_cast<uint64_t>(signed_value);
  return true;
}

inline Obj RuntimeError(std::string_view code, std::string_view message,
                        bool not_submitted = true) {
  Obj error = MakeError(code, message);
  if (not_submitted) InsertStrUtf8(error, L"submissionStatus", "notSubmitted");
  return error;
}

inline bool ReadStringArg(const Obj& object, const wchar_t* key, std::string& out,
                         bool required = false, size_t max_length = 512) {
  if (!object.HasKey(key)) return !required;
  const auto value = object.Lookup(key);
  if (value.ValueType() != JsonValueType::String) return false;
  out = ToUtf8(value.GetString());
  return out.size() <= max_length;
}

inline std::string CopyCString(const char* text, size_t limit = kMaxCStringReturn) {
  if (!text) return {};
  size_t length = 0;
  while (length < limit && text[length] != '\0') ++length;
  return std::string(text, length);
}

// ---------------------------------------------------------------------------
// 元数据索引
// ---------------------------------------------------------------------------

inline const std::vector<Obj>& Metadata() {
  static const std::vector<Obj> methods = [] {
    std::vector<Obj> out;
    for (const auto& item : Arr::Parse(ToH(kMaaFwApi)))
      out.push_back(item.GetObject());
    return out;
  }();
  return methods;
}

inline const std::map<std::string, Obj>& MethodIndex() {
  static const std::map<std::string, Obj> index = [] {
    std::map<std::string, Obj> out;
    for (const auto& method : Metadata())
      out.emplace(ToUtf8(method.GetNamedString(L"methodId")), method);
    return out;
  }();
  return index;
}

inline std::string MethodName(const Obj& method) {
  return ToUtf8(method.GetNamedString(L"name"));
}

inline const std::string& HelperMethodIds() {
  static const std::string ids = "runtime.events|runtime.handles";
  return ids;
}

// ---------------------------------------------------------------------------
// 原生模块与导出解析
// ---------------------------------------------------------------------------

struct ResolvedFunction {
  void* address = nullptr;
  std::wstring module;
};

inline const std::map<std::string, std::vector<std::wstring>>& ModuleCandidates() {
  static const std::map<std::string, std::vector<std::wstring>> table = {
      {"MaaFramework.dll", {L"MaaFramework.dll", L"MaaAgentServer.dll"}},
      {"MaaToolkit.dll", {L"MaaToolkit.dll"}},
      {"MaaAgentClient.dll", {L"MaaAgentClient.dll"}},
      {"MaaAgentServer.dll", {L"MaaAgentServer.dll"}},
  };
  return table;
}

inline HMODULE LoadSiblingFrameworkModule(const std::wstring& name) {
  HMODULE handle = GetModuleHandleW(name.c_str());
  if (handle) return handle;
  if (name != L"MaaToolkit.dll" && name != L"MaaAgentClient.dll" &&
      name != L"MaaAgentServer.dll")
    return nullptr;
  HMODULE framework = GetModuleHandleW(L"MaaFramework.dll");
  if (!framework) return nullptr;
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(framework, buffer, 32768);
  if (!length || length >= 32768) return nullptr;
  std::filesystem::path dir = std::filesystem::path(std::wstring(buffer, length)).parent_path();
  const auto full = dir / name;
  const DWORD attributes = GetFileAttributesW(full.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
    return nullptr;
  return LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

inline ResolvedFunction ResolveFunction(const std::string& name, const std::string& module) {
  ResolvedFunction out;
  const auto found = ModuleCandidates().find(module);
  if (found == ModuleCandidates().end()) return out;
  for (const auto& candidate : found->second) {
    HMODULE handle = LoadSiblingFrameworkModule(candidate);
    if (!handle) continue;
    FARPROC proc = GetProcAddress(handle, name.c_str());
    if (!proc) continue;
    out.address = reinterpret_cast<void*>(proc);
    out.module = candidate;
    return out;
  }
  return out;
}

inline std::vector<std::string> LoadedMaaModules() {
  std::vector<std::string> names;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snapshot == INVALID_HANDLE_VALUE) return names;
  MODULEENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (Module32FirstW(snapshot, &entry)) {
    do {
      std::wstring name(entry.szModule);
      if (name.size() > 4 && name.compare(name.size() - 4, 4, L".dll") == 0) {
        std::wstring lower = name;
        for (auto& c : lower) c = (wchar_t)towlower(c);
        if (lower.rfind(L"maa", 0) == 0) names.push_back(ToUtf8(name));
      }
    } while (Module32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

inline std::string HostExecutablePath() {
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
  return length ? ToUtf8(std::wstring(buffer, length)) : std::string();
}

inline std::string OwnModulePath() {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&OwnModulePath), &module))
    return {};
  wchar_t buffer[32768]{};
  const DWORD length = GetModuleFileNameW(module, buffer, 32768);
  return length ? ToUtf8(std::wstring(buffer, length)) : std::string();
}

inline std::string NativeImageHash() {
  static const std::string digest = [] {
    const std::string path = OwnModulePath();
    if (path.empty()) return std::string();
    const std::wstring wide = ToW(path);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::string();
    std::string bytes;
    char buffer[65536];
    for (;;) {
      DWORD got = 0;
      if (!ReadFile(file, buffer, sizeof(buffer), &got, nullptr)) break;
      if (!got) break;
      bytes.append(buffer, got);
      if (bytes.size() > 32 * 1024 * 1024) break;
    }
    CloseHandle(file);
    if (bytes.empty()) return std::string();
    return Sha256Hex(bytes);
  }();
  return digest;
}

inline std::string FrameworkVersion() {
  for (const auto& pair : {std::pair<std::string, std::string>{"MaaVersion", "MaaFramework.dll"},
                           std::pair<std::string, std::string>{"MaaVersion", "MaaAgentServer.dll"}}) {
    const auto resolved = ResolveFunction(pair.first, pair.second);
    if (!resolved.address) continue;
    using VersionFn = const char* (*)();
    try {
      const char* value = reinterpret_cast<VersionFn>(resolved.address)();
      if (value) {
        std::string text = CopyCString(value, 256);
        if (!text.empty()) return text;
      }
    } catch (...) {
    }
  }
  return {};
}

// ---------------------------------------------------------------------------
// 句柄表
// ---------------------------------------------------------------------------

struct HandleEntry {
  void* ptr = nullptr;
  std::string type;
  bool owned = false;
  bool released = false;
  std::string parent;
};

struct SinkContext {
  std::atomic<long long> sinkId{0};
};

struct EventRecord {
  uint64_t seq = 0;
  long long sinkId = 0;
  std::string message;
  std::string details;
};

struct State {
  std::mutex handleMutex;
  std::map<std::string, HandleEntry> handles;
  uint64_t nextHandle = 1;

  std::mutex eventMutex;
  std::deque<EventRecord> events;
  uint64_t nextEventSeq = 1;
  std::vector<std::unique_ptr<SinkContext>> sinks;
  uint64_t nextSinkToken = 1;
};

inline State& GlobalState() {
  static State state;
  return state;
}

inline void OnMaaEvent(void* handle, const char* message, const char* details, void* arg) {
  (void)handle;
  try {
    auto* context = static_cast<SinkContext*>(arg);
    if (!context) return;
    EventRecord record;
    record.sinkId = context->sinkId.load(std::memory_order_relaxed);
    record.message = message ? CopyCString(message, 65536) : std::string();
    record.details = details ? CopyCString(details, 65536) : std::string();
    auto& state = GlobalState();
    std::lock_guard<std::mutex> lock(state.eventMutex);
    record.seq = state.nextEventSeq++;
    state.events.push_back(std::move(record));
    while (state.events.size() > kMaxEvents) state.events.pop_front();
  } catch (...) {
  }
}

inline unsigned char OnCancelCallback(void*) {
  return 0;
}

inline SinkContext* NewSinkContext() {
  auto& state = GlobalState();
  std::lock_guard<std::mutex> lock(state.eventMutex);
  if (state.sinks.size() >= 512) return nullptr;
  state.sinks.push_back(std::make_unique<SinkContext>());
  (void)state.nextSinkToken++;
  return state.sinks.back().get();
}

inline std::string RegisterHandle(void* ptr, const std::string& type, bool owned,
                                  const std::string& parent) {
  if (!ptr) return {};
  auto& state = GlobalState();
  std::lock_guard<std::mutex> lock(state.handleMutex);
  for (const auto& [id, entry] : state.handles) {
    if (!entry.released && entry.ptr == ptr && entry.type == type) return id;
  }
  const std::string id = "h" + std::to_string(state.nextHandle++);
  state.handles.emplace(id, HandleEntry{ptr, type, owned, false, parent});
  return id;
}

inline bool LookupHandle(const std::string& id, const std::string& expected_type,
                         void*& pointer, std::string& code, std::string& message) {
  if (id.empty() || id.size() > 32 || id[0] != 'h') {
    code = "invalid_handle";
    message = "句柄编号格式无效。";
    return false;
  }
  auto& state = GlobalState();
  std::lock_guard<std::mutex> lock(state.handleMutex);
  const auto found = state.handles.find(id);
  if (found == state.handles.end()) {
    code = "unknown_handle";
    message = "句柄编号不存在或已经释放，请重新创建或读取。";
    return false;
  }
  const auto& entry = found->second;
  if (entry.released) {
    code = "released_handle";
    message = "句柄已经释放，不能继续使用。";
    return false;
  }
  if (!expected_type.empty() && entry.type != expected_type) {
    code = "handle_type_mismatch";
    message = "句柄类型不匹配：需要 " + expected_type + "，实际为 " + entry.type + "。";
    return false;
  }
  if (!entry.parent.empty()) {
    const auto parent = state.handles.find(entry.parent);
    if (parent == state.handles.end() || parent->second.released) {
      code = "released_handle";
      message = "句柄所属的列表已经释放。";
      return false;
    }
  }
  pointer = entry.ptr;
  return true;
}

inline bool HandleOwned(const std::string& id) {
  auto& state = GlobalState();
  std::lock_guard<std::mutex> lock(state.handleMutex);
  const auto found = state.handles.find(id);
  return found != state.handles.end() && found->second.owned && !found->second.released;
}

inline void ReleaseHandle(const std::string& id) {
  if (id.empty()) return;
  auto& state = GlobalState();
  std::lock_guard<std::mutex> lock(state.handleMutex);
  const auto found = state.handles.find(id);
  if (found == state.handles.end()) return;
  std::vector<std::string> pending{id};
  std::set<std::string> invalidated;
  while (!pending.empty()) {
    const std::string current = pending.back();
    pending.pop_back();
    if (!invalidated.insert(current).second) continue;
    const auto entry = state.handles.find(current);
    if (entry == state.handles.end()) continue;
    const void* released_ptr = entry->second.ptr;
    entry->second.released = true;
    for (const auto& [candidate_id, candidate] : state.handles) {
      if (candidate.released || candidate_id == current) continue;
      if (candidate.parent == current || candidate.ptr == released_ptr)
        pending.push_back(candidate_id);
    }
  }
}

// ---------------------------------------------------------------------------
// 参数编码
// ---------------------------------------------------------------------------

inline bool EncodeOptionValue(const json::IJsonValue& value, std::vector<uint8_t>& out,
                              std::string& error) {
  out.clear();
  auto append_int64 = [&](int64_t number) {
    out.resize(8);
    std::memcpy(out.data(), &number, 8);
  };
  auto append_int32 = [&](int32_t number) {
    out.resize(4);
    std::memcpy(out.data(), &number, 4);
  };
  const auto kind = value.ValueType();
  if (kind == JsonValueType::Boolean) {
    out.push_back(value.GetBoolean() ? 1 : 0);
    return true;
  }
  if (kind == JsonValueType::String) {
    const std::string text = ToUtf8(value.GetString());
    if (text.size() > 4 * 1024 * 1024) {
      error = "选项值字符串过长。";
      return false;
    }
    out.assign(text.begin(), text.end());
    return true;
  }
  if (kind == JsonValueType::Array) {
    for (const auto& item : value.GetArray()) {
      int64_t number = 0;
      if (!ReadSafeInteger(item, number) || number < INT32_MIN || number > INT32_MAX) {
        error = "选项值的 int32 数组包含越界或非整数值。";
        return false;
      }
      uint8_t bytes[4];
      const int32_t narrow = static_cast<int32_t>(number);
      std::memcpy(bytes, &narrow, 4);
      out.insert(out.end(), bytes, bytes + 4);
    }
    return true;
  }
  if (kind == JsonValueType::Number) {
    int64_t number = 0;
    if (!ReadSafeInteger(value, number) || number < INT32_MIN || number > INT32_MAX) {
      error = "整数选项值默认按 int32 编码；越界时请使用 {type:'int64'|'uint64', value:...}。";
      return false;
    }
    append_int32(static_cast<int32_t>(number));
    return true;
  }
  if (kind == JsonValueType::Object) {
    const auto object = value.GetObject();
    if (!object.HasKey(L"type") || !object.HasKey(L"value")) {
      error = "选项值对象需要 type 与 value 字段。";
      return false;
    }
    const std::string type = ToUtf8(object.GetNamedString(L"type"));
    const auto inner = object.Lookup(L"value");
    if (type == "bool") {
      if (inner.ValueType() != JsonValueType::Boolean) {
        error = "bool 选项值需要布尔值。";
        return false;
      }
      out.push_back(inner.GetBoolean() ? 1 : 0);
      return true;
    }
    if (type == "int32" || type == "int64" || type == "uint64") {
      int64_t signed_value = 0;
      if (!ReadSafeInteger(inner, signed_value)) {
        error = type + " 选项值需要安全范围内的整数。";
        return false;
      }
      if (type == "int32") {
        if (signed_value < INT32_MIN || signed_value > INT32_MAX) {
          error = "int32 选项值越界。";
          return false;
        }
        append_int32(static_cast<int32_t>(signed_value));
      } else if (type == "int64") {
        append_int64(signed_value);
      } else {
        if (signed_value < 0) {
          error = "uint64 选项值不能为负。";
          return false;
        }
        append_int64(signed_value);
      }
      return true;
    }
    if (type == "string") {
      if (inner.ValueType() != JsonValueType::String) {
        error = "string 选项值需要字符串。";
        return false;
      }
      const std::string text = ToUtf8(inner.GetString());
      out.assign(text.begin(), text.end());
      return true;
    }
    if (type == "bytes") {
      if (inner.ValueType() == JsonValueType::String) {
        if (!Base64Decode(ToUtf8(inner.GetString()), out)) {
          error = "bytes 选项值需要 Base64 字符串。";
          return false;
        }
        return true;
      }
      if (inner.ValueType() == JsonValueType::Array) {
        for (const auto& item : inner.GetArray()) {
          uint64_t byte = 0;
          if (!ReadUnsigned(item, byte) || byte > 255) {
            error = "bytes 数组需要 0..255 的整数。";
            return false;
          }
          out.push_back(static_cast<uint8_t>(byte));
        }
        return true;
      }
      error = "bytes 选项值需要 Base64 字符串或字节数组。";
      return false;
    }
    if (type == "int32[]") {
      if (inner.ValueType() != JsonValueType::Array) {
        error = "int32[] 选项值需要数组。";
        return false;
      }
      for (const auto& item : inner.GetArray()) {
        int64_t number = 0;
        if (!ReadSafeInteger(item, number) || number < INT32_MIN || number > INT32_MAX) {
          error = "int32[] 选项值包含越界或非整数值。";
          return false;
        }
        const int32_t narrow = static_cast<int32_t>(number);
        uint8_t bytes[4];
        std::memcpy(bytes, &narrow, 4);
        out.insert(out.end(), bytes, bytes + 4);
      }
      return true;
    }
    error = "未知的选项值类型标记：" + type;
    return false;
  }
  error = "无法编码该选项值。";
  return false;
}

// ---------------------------------------------------------------------------
// 动态 x64 调用入口
// ---------------------------------------------------------------------------

template <typename Fn>
inline uint64_t InvokeRawC(Fn fn, const std::vector<uint64_t>& args) {
  switch (args.size()) {
    case 0:
      return reinterpret_cast<uint64_t (*)()>(fn)();
    case 1:
      return reinterpret_cast<uint64_t (*)(uint64_t)>(fn)(args[0]);
    case 2:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t)>(fn)(args[0], args[1]);
    case 3:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t)>(fn)(args[0], args[1],
                                                                             args[2]);
    case 4:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3]);
    case 5:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4]);
    case 6:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5]);
    case 7:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6]);
    case 8:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7]);
    case 9:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8]);
    case 10:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8],
          args[9]);
    case 11:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8],
          args[9], args[10]);
    case 12:
      return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t)>(fn)(
          args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8],
          args[9], args[10], args[11]);
    default:
      return 0;
  }
}

#include "host_runtime.hpp"
#include "callback_runtime.hpp"

// ---------------------------------------------------------------------------
// 结果描述与目录版本
// ---------------------------------------------------------------------------

inline std::string ResultKindName(const Obj& result) {
  return ToUtf8(result.GetNamedString(L"kind"));
}

inline Obj ResultContract(const Obj& method) {
  Obj contract;
  const auto result = method.GetNamedObject(L"result");
  const std::string kind = ResultKindName(result);
  contract.Insert(L"kind", json::JsonValue::CreateStringValue(ToH(kind)));
  if (result.HasKey(L"rustType"))
    contract.Insert(L"rustType", result.Lookup(L"rustType"));
  if (result.HasKey(L"handleType"))
    contract.Insert(L"handleType", result.Lookup(L"handleType"));
  if (result.HasKey(L"elem")) contract.Insert(L"elem", result.Lookup(L"elem"));
  std::string description;
  if (kind == "null")
    description = "无返回值。";
  else if (kind == "bool")
    description = "布尔结果。";
  else if (kind == "i32" || kind == "u32" || kind == "i64" || kind == "u64")
    description = "整数结果。";
  else if (kind == "string")
    description = "UTF-8 字符串副本；空指针返回 null。";
  else if (kind == "handle")
    description = "桥签发的句柄编号字符串；空指针返回 null。";
  else if (kind == "raw-bytes-return")
    description = "原始图像像素字节的 Base64 字符串。";
  else if (kind == "encoded-bytes-return")
    description = "编码图像字节的 Base64 字符串。";
  else if (kind == "ptr-int")
    description = "原始指针值（例如窗口句柄）的整数形式。";
  else
    description = "原始 C API 返回值。";
  contract.Insert(L"description", json::JsonValue::CreateStringValue(ToH(description)));
  Obj outputs;
  for (const auto& value : method.GetNamedArray(L"params", Arr{})) {
    if (value.ValueType() != JsonValueType::Object) continue;
    const auto param = value.GetObject();
    const std::string type = ToUtf8(param.GetNamedString(L"type"));
    if (type.rfind("out-", 0) != 0 || !param.GetNamedBoolean(L"hidden", false)) continue;
    Obj output;
    InsertStrUtf8(output, L"kind", type);
    if (type == "out-array") output.Insert(L"elem", param.Lookup(L"elem"));
    outputs.Insert(param.GetNamedString(L"name"), output);
  }
  if (outputs.Size()) contract.Insert(L"outputs", outputs);
  return contract;
}

inline bool MethodPresent(const Obj& method) {
  const auto resolved = ResolveFunction(MethodName(method),
                                        ToUtf8(method.GetNamedString(L"module")));
  return resolved.address != nullptr;
}

inline bool IsHelperMethod(const std::string& methodId);

inline bool MethodCallable(const Obj& method) {
  if (IsHelperMethod(MethodName(method))) return !method.HasKey(L"unsupportedReason");
  return !method.HasKey(L"unsupportedReason") && MethodPresent(method);
}

inline std::string CatalogVersion() {
  std::string material = std::string(kMaaFwApiVersion) + "|" + kMaaHostCommandsVersion + "|" +
                         runtime_policy::kPolicyRevision + "|" + HelperMethodIds();
  for (const auto& method : Metadata()) {
    material += "|";
    material += ToUtf8(method.GetNamedString(L"methodId"));
    material += MethodPresent(method) ? "+" : "-";
  }
  for (const auto& method : host::HostMetadata()) {
    material += "|";
    material += ToUtf8(method.GetNamedString(L"methodId"));
    material += "+";
  }
  return Sha256Hex(material);
}

inline std::string UnavailableReason(const Obj& method) {
  if (method.HasKey(L"unsupportedReason"))
    return ToUtf8(method.GetNamedString(L"unsupportedReason"));
  if (!MethodPresent(method)) {
    return "宿主进程当前未加载 " + ToUtf8(method.GetNamedString(L"module")) +
           " 或该版本不包含此导出函数。";
  }
  return {};
}

inline Obj SourceOf(const Obj& method) {
  Obj source;
  const auto module = method.GetNamedString(L"module");
  InsertStrUtf8(source, L"type", "maa-framework-c-api");
  source.Insert(L"module", json::JsonValue::CreateStringValue(module));
  source.Insert(L"signature", method.Lookup(L"signature"));
  return source;
}

inline std::string SourceText(const Obj& method) {
  const auto declared = method.GetNamedString(L"source", L"");
  if (!declared.empty()) return ToUtf8(declared);
  return "MaaFramework C API · " + ToUtf8(method.GetNamedString(L"module"));
}

inline Obj HelperMethod(const std::string& methodId) {
  Obj method;
  InsertStrUtf8(method, L"methodId", methodId);
  InsertStrUtf8(method, L"name", methodId);
  InsertStrUtf8(method, L"group", "注入桥 · 运行状态");
  InsertStrUtf8(method, L"category", "bridge");
  InsertStrUtf8(method, L"effect", "readOnly");
  InsertStrUtf8(method, L"source", "bridge:injected-runtime");
  InsertStrUtf8(method, L"transport", "injected-bridge");
  InsertStrUtf8(method, L"module", "bridge");
  InsertBool(method, L"callable", true);
  if (methodId == "runtime.events") {
    InsertStrUtf8(method, L"summary", "读取本桥收集的宿主回调事件，按递增序号取新事件。");
    method.Insert(L"inputSchema", Obj::Parse(
        LR"({"type":"object","properties":{"after":{"type":"integer","minimum":0,"maximum":9007199254740991,"description":"只返回序号大于该值的事件"},"limit":{"type":"integer","minimum":1,"maximum":200,"description":"本次最多返回条目数，默认 50"}},"additionalProperties":false})"));
  } else {
    InsertStrUtf8(method, L"summary", "查看本桥签发且尚未释放的宿主对象句柄。");
    method.Insert(L"inputSchema", Obj::Parse(
        LR"({"type":"object","properties":{},"required":[],"additionalProperties":false})"));
  }
  return method;
}

inline bool IsHelperMethod(const std::string& methodId) {
  return methodId == "runtime.events" || methodId == "runtime.handles";
}

// ---------------------------------------------------------------------------
// 目录与详情
// ---------------------------------------------------------------------------

inline Obj CatalogItem(const Obj& method, bool include_schema) {
  Obj item;
  item.Insert(L"methodId", method.Lookup(L"methodId"));
  const auto name = method.GetNamedString(L"name");
  InsertStrUtf8(item, L"displayName", ToUtf8(name));
  item.Insert(L"group", method.Lookup(L"group"));
  item.Insert(L"summary", method.Lookup(L"summary"));
  item.Insert(L"effect", method.Lookup(L"effect"));
  item.Insert(L"module", method.Lookup(L"module"));
  item.Insert(L"category", method.Lookup(L"category"));
  const auto declared_source = method.GetNamedString(L"source", L"");
  if (!declared_source.empty())
    item.Insert(L"source", method.Lookup(L"source"));
  else
    InsertStrUtf8(item, L"source", SourceText(method));
  InsertStrUtf8(item, L"transport", "injected-bridge");
  const bool callable = MethodCallable(method);
  InsertBool(item, L"callable", callable);
  InsertBool(item, L"metadataOnly", !callable);
  if (!callable) InsertStrUtf8(item, L"unavailableReason", UnavailableReason(method));
  if (include_schema) item.Insert(L"inputSchema", method.Lookup(L"inputSchema"));
  return item;
}

inline Obj HelperCatalogItem(const std::string& methodId) {
  return CatalogItem(HelperMethod(methodId), true);
}

inline Obj DescribeItem(const Obj& method) {
  Obj item = CatalogItem(method, false);
  item.Insert(L"inputSchema", method.Lookup(L"inputSchema"));
  item.Insert(L"signature", method.Lookup(L"signature"));
  item.Insert(L"resultContract", ResultContract(method));
  item.Insert(L"sourceDeclaration", SourceOf(method));
  Arr parameters;
  Obj properties;
  if (method.HasKey(L"inputSchema")) {
    properties = method.GetNamedObject(L"inputSchema").GetNamedObject(L"properties", Obj{});
  }
  for (const auto& value : method.GetNamedArray(L"params", Arr{})) {
    if (value.ValueType() != JsonValueType::Object) continue;
    const auto param = value.GetObject();
    if (param.GetNamedBoolean(L"hidden", false)) continue;
    const std::string name = ToUtf8(param.GetNamedString(L"name"));
    const std::string type = ToUtf8(param.GetNamedString(L"type"));
    Obj entry;
    InsertStrUtf8(entry, L"name", name);
    InsertStrUtf8(entry, L"type", type);
    if (param.HasKey(L"handleType"))
      entry.Insert(L"handleType", param.Lookup(L"handleType"));
    if (properties.HasKey(ToH(name)) &&
        properties.GetNamedObject(ToH(name)).HasKey(L"description"))
      entry.Insert(L"description", properties.GetNamedObject(ToH(name)).Lookup(L"description"));
    InsertBool(entry, L"required", true);
    parameters.Append(entry);
  }
  if (properties.HasKey(L"callback")) {
    Obj entry;
    InsertStrUtf8(entry, L"name", "callback");
    InsertStrUtf8(entry, L"type", "object");
    if (properties.GetNamedObject(L"callback").HasKey(L"description"))
      entry.Insert(L"description", properties.GetNamedObject(L"callback").Lookup(L"description"));
    InsertBool(entry, L"required", true);
    parameters.Append(entry);
  }
  item.Insert(L"parameters", parameters);
  Obj result = item.GetNamedObject(L"resultContract");
  Obj guide;
  InsertStr(guide, L"purpose", method.GetNamedString(L"summary"));
  InsertStr(guide, L"sourceReference", ToW(SourceText(method)));
  guide.Insert(L"parameters", parameters);
  InsertStr(guide, L"verification",
            L"函数返回值不等同于游戏业务完成；任务编号、控制器编号需另行查询状态或事件队列。");
  item.Insert(L"guide", guide);
  return item;
}

inline Obj DescribeHelper(const std::string& methodId) {
  Obj method = HelperMethod(methodId);
  Obj item = CatalogItem(method, true);
  InsertStrUtf8(item, L"signature", "bridge helper");
  Obj contract;
  InsertStr(contract, L"kind", L"object");
  InsertStr(contract, L"description",
            methodId == "runtime.events" ? L"事件序号、回调内容与最新序号。" : L"桥签发的句柄列表。");
  item.Insert(L"resultContract", contract);
  Obj guide;
  InsertStr(guide, L"purpose", method.GetNamedString(L"summary"));
  InsertStr(guide, L"sourceReference", L"bridge:injected-runtime");
  InsertStr(guide, L"verification", L"事件来自宿主回调线程，按序号区分新旧。");
  item.Insert(L"guide", guide);
  item.Insert(L"parameters", Arr{});
  return item;
}

inline Obj Catalog(const Obj& args) {
  std::string query, group, category;
  if (!ReadStringArg(args, L"query", query, false, 200))
    return RuntimeError("invalid_argument", "query 必须是不超过 200 字符的字符串。");
  if (!ReadStringArg(args, L"group", group, false, 128))
    return RuntimeError("invalid_argument", "group 必须是字符串。");
  if (!ReadStringArg(args, L"category", category, false, 64))
    return RuntimeError("invalid_argument", "category 必须是字符串。");
  uint64_t offset = 0, limit = 100;
  if (args.HasKey(L"offset") && (!ReadUnsigned(args.Lookup(L"offset"), offset) || offset > 1000000))
    return RuntimeError("invalid_argument", "offset 必须是非负整数。");
  if (args.HasKey(L"limit") &&
      (!ReadUnsigned(args.Lookup(L"limit"), limit) || limit < 1 || limit > 200))
    return RuntimeError("invalid_argument", "limit 必须是 1 到 200 的整数。");
  const std::string lowered_query = LowerAscii(query);
  struct Entry {
    Obj item;
    std::string search;
  };
  std::vector<Entry> matches;
  auto consider = [&](const Obj& item, const std::string& search_text) {
    const std::string item_group = ToUtf8(item.GetNamedString(L"group", L""));
    if (!group.empty() && group != item_group && group != "runtime") return;
    if (!category.empty()) {
      const std::string item_category = ToUtf8(item.GetNamedString(L"category", L""));
      if (item_category != category) return;
    }
    if (!lowered_query.empty() &&
        LowerAscii(search_text).find(lowered_query) == std::string::npos)
      return;
    matches.push_back(Entry{item, search_text});
  };
  for (const auto& method : Metadata()) {
    const auto item = CatalogItem(method, true);
    std::string text = ToUtf8(method.GetNamedString(L"methodId")) + " " +
                       ToUtf8(method.GetNamedString(L"name")) + " " +
                       ToUtf8(method.GetNamedString(L"summary")) + " " +
                       ToUtf8(method.GetNamedString(L"group")) + " " +
                       ToUtf8(method.GetNamedString(L"module"));
    consider(item, text);
  }
  for (const auto& method : host::HostMetadata()) {
    const auto item = host::HostCatalogItem(method, true);
    std::string text = ToUtf8(method.GetNamedString(L"methodId")) + " " +
                       ToUtf8(method.GetNamedString(L"name")) + " " +
                       ToUtf8(method.GetNamedString(L"summary")) + " " +
                       "本体 · " + ToUtf8(method.GetNamedString(L"group")) + " " +
                       host::HostSourceText(method);
    consider(item, text);
  }
  for (const auto& id : {"runtime.events", "runtime.handles"}) {
    const auto item = HelperCatalogItem(id);
    consider(item, id + std::string(" 注入桥 运行状态 ") + id);
  }
  Arr items;
  const size_t total = matches.size();
  size_t index = 0;
  for (const auto& entry : matches) {
    if (index++ < offset) continue;
    if (items.Size() >= limit) break;
    items.Append(entry.item);
  }
  const bool has_more = offset + items.Size() < total;
  Obj out = MakeOk();
  out.Insert(L"items", items);
  InsertInt(out, L"total", static_cast<long long>(total));
  InsertInt(out, L"offset", static_cast<long long>(offset));
  InsertInt(out, L"limit", static_cast<long long>(limit));
  if (has_more)
    InsertInt(out, L"nextOffset", static_cast<long long>(offset + items.Size()));
  else
    out.Insert(L"nextOffset", Val::CreateNullValue());
  InsertStrUtf8(out, L"catalogVersion", CatalogVersion());
  const auto version = FrameworkVersion();
  if (!version.empty()) InsertStrUtf8(out, L"frameworkVersion", version);
  return out;
}

inline Obj Describe(const Obj& args) {
  std::string method_id;
  if (!ReadStringArg(args, L"methodId", method_id, true, 512) || method_id.empty())
    return RuntimeError("invalid_argument", "需要 methodId。");
  if (IsHelperMethod(method_id)) {
    Obj out = MakeOk();
    const auto item = DescribeHelper(method_id);
    for (const auto& entry : item) out.Insert(entry.Key(), entry.Value());
    InsertStrUtf8(out, L"catalogVersion", CatalogVersion());
    return out;
  }
  if (host::IsHostMethodId(method_id)) {
    Obj out = MakeOk();
    const auto item = host::HostDescribe(host::HostMethodIndex().at(method_id));
    for (const auto& entry : item) out.Insert(entry.Key(), entry.Value());
    InsertStrUtf8(out, L"catalogVersion", CatalogVersion());
    return out;
  }
  const auto found = MethodIndex().find(method_id);
  if (found == MethodIndex().end())
    return RuntimeError("method_not_found", "当前已知接口目录中没有该方法。");
  Obj out = MakeOk();
  const auto item = DescribeItem(found->second);
  for (const auto& entry : item) out.Insert(entry.Key(), entry.Value());
  InsertStrUtf8(out, L"catalogVersion", CatalogVersion());
  return out;
}

// ---------------------------------------------------------------------------
// 调用
// ---------------------------------------------------------------------------

struct OutField {
  std::string name;
  std::string type;
  size_t slot = 0;
};

inline Obj InvokeHelper(const std::string& methodId, const Obj& args) {
  auto& state = GlobalState();
  if (methodId == "runtime.events") {
    uint64_t after = 0, limit = 50;
    if (args.HasKey(L"after") &&
        (!ReadUnsigned(args.Lookup(L"after"), after) || after > 9007199254740991ULL))
      return RuntimeError("invalid_argument", "after 必须是非负整数。");
    if (args.HasKey(L"limit") &&
        (!ReadUnsigned(args.Lookup(L"limit"), limit) || limit < 1 || limit > 200))
      return RuntimeError("invalid_argument", "limit 必须是 1 到 200 的整数。");
    Arr events;
    uint64_t latest = 0;
    {
      std::lock_guard<std::mutex> lock(state.eventMutex);
      for (const auto& record : state.events) {
        if (record.seq <= after) continue;
        latest = (std::max)(latest, record.seq);
        if (events.Size() >= limit) continue;
        Obj item;
        InsertInt(item, L"seq", static_cast<long long>(record.seq));
        InsertInt(item, L"sinkId", record.sinkId);
        InsertStrUtf8(item, L"message", record.message);
        InsertStrUtf8(item, L"details", record.details);
        events.Append(item);
      }
      if (!state.events.empty()) latest = (std::max)(latest, state.events.back().seq);
    }
    Obj out = MakeOk();
    InsertStrUtf8(out, L"methodId", methodId);
    out.Insert(L"result", events);
    InsertInt(out, L"latest", static_cast<long long>(latest));
    InsertInt(out, L"total", static_cast<long long>(events.Size()));
    return out;
  }
  if (methodId == "runtime.handles") {
    Arr handles;
    {
      std::lock_guard<std::mutex> lock(state.handleMutex);
      for (const auto& [id, entry] : state.handles) {
        if (entry.released) continue;
        Obj item;
        InsertStr(item, L"id", ToW(id));
        InsertStr(item, L"type", ToW(entry.type));
        InsertBool(item, L"owned", entry.owned);
        if (!entry.parent.empty()) InsertStr(item, L"parent", ToW(entry.parent));
        handles.Append(item);
      }
    }
    Obj out = MakeOk();
    InsertStrUtf8(out, L"methodId", methodId);
    out.Insert(L"result", handles);
    InsertInt(out, L"total", static_cast<long long>(handles.Size()));
    return out;
  }
  return RuntimeError("method_not_found", "没有该运行状态接口。");
}

inline Obj Invoke(const std::string& path, const Obj& args) {
  std::string method_id;
  if (!ReadStringArg(args, L"methodId", method_id, true, 512) || method_id.empty())
    return RuntimeError("invalid_argument", "需要 methodId。");
  Obj call_args;
  if (args.HasKey(L"arguments") && !TryGetObject(args, L"arguments", call_args))
    return RuntimeError("invalid_argument", "arguments 必须是对象。");
  if (IsHelperMethod(method_id)) {
    if (path == "/runtime/invoke")
      return RuntimeError("read_requires_read", "该接口只读，请使用 /runtime/read。");
    return InvokeHelper(method_id, call_args);
  }
  if (host::IsHostMethodId(method_id)) {
    const Obj host_method = host::HostMethodIndex().at(method_id);
    const std::string host_effect = ToUtf8(host_method.GetNamedString(L"effect"));
    if (path == "/runtime/read" && host_effect != "readOnly")
      return RuntimeError("write_requires_invoke", "此接口会改变宿主状态，请使用 /runtime/invoke。");
    if (path == "/runtime/invoke" && host_effect == "readOnly")
      return RuntimeError("read_requires_read", "此接口只读，请使用 /runtime/read。");
    if (path == "/runtime/invoke") {
      std::string version;
      if (!ReadStringArg(args, L"catalogVersion", version, true, 128) ||
          version != CatalogVersion())
        return RuntimeError("catalog_conflict", "本体接口目录已变化，请重新读取契约。");
    }
    return host::HostInvoke(method_id, call_args);
  }
  const auto found = MethodIndex().find(method_id);
  if (found == MethodIndex().end())
    return RuntimeError("method_not_found", "当前已知接口目录中没有该方法。");
  const Obj method = found->second;
  const std::string effect = ToUtf8(method.GetNamedString(L"effect"));
  if (path == "/runtime/read" && effect != "readOnly")
    return RuntimeError("write_requires_invoke", "此接口会改变宿主状态，请使用 /runtime/invoke。");
  if (path == "/runtime/invoke" && effect == "readOnly")
    return RuntimeError("read_requires_read", "此接口只读，请使用 /runtime/read。");
  if (path == "/runtime/invoke") {
    std::string version;
    if (!ReadStringArg(args, L"catalogVersion", version, true, 128) ||
        version != CatalogVersion())
      return RuntimeError("catalog_conflict", "本体接口目录已变化，请重新读取契约。");
  }
  if (method.HasKey(L"unsupportedReason"))
    return RuntimeError("not_callable", UnavailableReason(method));
  const std::string name = MethodName(method);
  const std::string module = ToUtf8(method.GetNamedString(L"module"));
  const auto resolved = ResolveFunction(name, module);
  if (!resolved.address) return RuntimeError("host_capability_missing", UnavailableReason(method));

  std::set<std::string> visible;
  for (const auto& value : method.GetNamedArray(L"params", Arr{})) {
    if (value.ValueType() != JsonValueType::Object) continue;
    const auto param = value.GetObject();
    if (param.GetNamedBoolean(L"hidden", false)) continue;
    visible.insert(ToUtf8(param.GetNamedString(L"name")));
  }
  callback::CallbackContext* callback_context = nullptr;
  if (const char* callback_kind = callback::CallbackKindForMethod(name)) {
    visible.insert("callback");
    Obj callback_spec;
    if (!TryGetObject(call_args, L"callback", callback_spec))
      return RuntimeError("invalid_argument", "该接口需要 callback 回调配置对象。");
    std::string callback_error;
    callback_context = callback::CreateContext(callback_kind, callback_spec, callback_error);
    if (!callback_context) return RuntimeError("invalid_argument", callback_error);
    if (name == "MaaCustomControllerCreateV2") {
      uint64_t struct_size = 0;
      if (call_args.HasKey(L"struct_size") &&
          ReadUnsigned(call_args.Lookup(L"struct_size"), struct_size) &&
          struct_size > sizeof(callback::CustomControllerCallbacks))
        return RuntimeError("invalid_argument", "struct_size 超出桥支持的回调表长度。");
    }
  }
  for (const auto& entry : call_args) {
    if (!visible.contains(ToUtf8(entry.Key())))
      return RuntimeError("invalid_argument", "参数不在当前方法契约内：" + ToUtf8(entry.Key()));
  }

  const auto params = method.GetNamedArray(L"params", Arr{});
  std::vector<uint64_t> slots(params.Size(), 0);
  std::deque<std::string> strings;
  std::deque<std::vector<uint8_t>> blobs;
  std::deque<uint64_t> out_slots;
  std::map<std::string, size_t> out_index;
  std::vector<OutField> out_fields;
  std::string first_handle_id;
  SinkContext* pending_sink = nullptr;
  uint64_t pending_size = 0;
  bool has_pending_size = false;
  size_t out_array_index = SIZE_MAX;
  std::string out_array_param;
  std::string out_array_elem;
  std::string out_array_size_param;
  Arr out_array_value;
  bool has_out_array_value = false;

  constexpr int64_t kInt32Min = (std::numeric_limits<int32_t>::min)();
  constexpr int64_t kInt32Max = (std::numeric_limits<int32_t>::max)();

  for (uint32_t index = 0; index < params.Size(); ++index) {
    const auto param = params.GetAt(index).GetObject();
    const std::string name_utf8 = ToUtf8(param.GetNamedString(L"name"));
    const std::string type = ToUtf8(param.GetNamedString(L"type"));
    const bool hidden = param.GetNamedBoolean(L"hidden", false);
    const bool auto_size = type == "u64" && name_utf8 == "size" && hidden;
    if (hidden && type != "trans-arg" && type != "option-size" && type != "event-sink" &&
        type != "cancel-callback" && type != "userdata" && type != "out-array" &&
        type != "callback-pointer" && type.rfind("out-", 0) != 0 && !auto_size)
      return RuntimeError("unsupported_signature", "参数编码尚未支持：" + type);
    if (!hidden && !call_args.HasKey(ToH(name_utf8)))
      return RuntimeError("invalid_argument", "缺少必填参数：" + name_utf8);
    auto number_arg = [&](int64_t& out) -> bool {
      return call_args.HasKey(ToH(name_utf8)) &&
             ReadSafeInteger(call_args.Lookup(ToH(name_utf8)), out);
    };
    auto unsigned_arg = [&](uint64_t& out) -> bool {
      return call_args.HasKey(ToH(name_utf8)) &&
             ReadUnsigned(call_args.Lookup(ToH(name_utf8)), out);
    };
    if (type == "bool") {
      const auto value = call_args.Lookup(ToH(name_utf8));
      if (value.ValueType() != JsonValueType::Boolean)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是布尔值。");
      slots[index] = value.GetBoolean() ? 1 : 0;
      has_pending_size = false;
    } else if (type == "i32") {
      int64_t value = 0;
      if (!number_arg(value) || value < kInt32Min || value > kInt32Max)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是 32 位有符号整数。");
      slots[index] = static_cast<uint64_t>(value);
      has_pending_size = false;
    } else if (type == "u32") {
      uint64_t value = 0;
      if (!unsigned_arg(value) || value > 0xFFFFFFFFULL)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是 32 位无符号整数。");
      slots[index] = value;
      has_pending_size = false;
    } else if (type == "i64") {
      int64_t value = 0;
      if (!number_arg(value))
        return RuntimeError("invalid_argument", name_utf8 + " 必须是安全范围内的整数。");
      slots[index] = static_cast<uint64_t>(value);
      has_pending_size = false;
    } else if (type == "u64" && !auto_size) {
      uint64_t value = 0;
      if (!unsigned_arg(value))
        return RuntimeError("invalid_argument", name_utf8 + " 必须是非负安全整数。");
      slots[index] = value;
      has_pending_size = false;
    } else if (type == "string") {
      const auto value = call_args.Lookup(ToH(name_utf8));
      if (value.ValueType() != JsonValueType::String)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是字符串。");
      strings.push_back(ToUtf8(value.GetString()));
      if (strings.back().size() > 16 * 1024 * 1024)
        return RuntimeError("invalid_argument", name_utf8 + " 字符串过长。");
      slots[index] = reinterpret_cast<uint64_t>(strings.back().c_str());
      pending_size = strings.back().size();
      has_pending_size = true;
    } else if (type == "handle") {
      const auto value = call_args.Lookup(ToH(name_utf8));
      if (value.ValueType() != JsonValueType::String)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是句柄编号字符串。");
      const std::string id = ToUtf8(value.GetString());
      const std::string expected = ToUtf8(param.GetNamedString(L"handleType", L""));
      void* pointer = nullptr;
      std::string code, message;
      if (!LookupHandle(id, expected, pointer, code, message))
        return RuntimeError(code, message);
      if (method.GetNamedBoolean(L"destroysFirstHandle", false) && index == 0 &&
          !HandleOwned(id))
        return RuntimeError("handle_not_owned", "该句柄由宿主或其它对象持有，不能通过本接口销毁。");
      slots[index] = reinterpret_cast<uint64_t>(pointer);
      if (index == 0) first_handle_id = id;
      has_pending_size = false;
    } else if (type == "window-handle") {
      uint64_t value = 0;
      if (!unsigned_arg(value))
        return RuntimeError("invalid_argument", name_utf8 + " 必须是非负整数句柄。");
      slots[index] = value;
      has_pending_size = false;
    } else if (type == "option-value") {
      blobs.emplace_back();
      std::string error;
      if (!EncodeOptionValue(call_args.Lookup(ToH(name_utf8)), blobs.back(), error))
        return RuntimeError("invalid_argument", error);
      slots[index] = reinterpret_cast<uint64_t>(blobs.back().data());
      pending_size = blobs.back().size();
      has_pending_size = true;
    } else if (type == "option-size" || auto_size) {
      if (!has_pending_size)
        return RuntimeError("unsupported_signature", "缺少配对的长度参数来源。");
      slots[index] = pending_size;
      has_pending_size = false;
    } else if (type == "raw-bytes" || type == "encoded-bytes") {
      const auto value = call_args.Lookup(ToH(name_utf8));
      if (value.ValueType() != JsonValueType::String)
        return RuntimeError("invalid_argument", name_utf8 + " 必须是 Base64 字符串。");
      blobs.emplace_back();
      if (!Base64Decode(ToUtf8(value.GetString()), blobs.back()))
        return RuntimeError("invalid_argument", name_utf8 + " 不是有效的 Base64 数据。");
      slots[index] = blobs.back().empty() ? 0 : reinterpret_cast<uint64_t>(blobs.back().data());
      pending_size = blobs.back().size();
      has_pending_size = true;
    } else if (type == "event-sink") {
      pending_sink = NewSinkContext();
      if (!pending_sink) return RuntimeError("sink_limit", "事件回调数量已达上限。");
      slots[index] = reinterpret_cast<uint64_t>(&OnMaaEvent);
      has_pending_size = false;
    } else if (type == "trans-arg") {
      slots[index] = pending_sink ? reinterpret_cast<uint64_t>(pending_sink)
                                  : reinterpret_cast<uint64_t>(callback_context);
      has_pending_size = false;
    } else if (type == "callback-pointer") {
      if (name_utf8 == "recognition")
        slots[index] = reinterpret_cast<uint64_t>(&callback::OnCustomRecognition);
      else if (name_utf8 == "action")
        slots[index] = reinterpret_cast<uint64_t>(&callback::OnCustomAction);
      else if (name_utf8 == "controller")
        slots[index] = reinterpret_cast<uint64_t>(&callback::ControllerCallbacks());
      else if (name_utf8 == "controller_arg")
        slots[index] = reinterpret_cast<uint64_t>(callback_context);
      else
        return RuntimeError("unsupported_signature", "未知回调参数：" + name_utf8);
      has_pending_size = false;
    } else if (type == "cancel-callback") {
      slots[index] = reinterpret_cast<uint64_t>(&OnCancelCallback);
      has_pending_size = false;
    } else if (type == "userdata") {
      slots[index] = 0;
      has_pending_size = false;
    } else if (type == "out-array") {
      if (out_array_index != SIZE_MAX)
        return RuntimeError("unsupported_signature", "一次调用只支持一个输出数组。");
      out_array_index = index;
      out_array_param = name_utf8;
      out_array_elem = ToUtf8(param.GetNamedString(L"elem", L"i64"));
      out_array_size_param = ToUtf8(param.GetNamedString(L"sizeParam", L""));
      slots[index] = 0;
      has_pending_size = false;
    } else if (type.rfind("out-", 0) == 0) {
      out_slots.push_back(0);
      const size_t slot_index = out_slots.size() - 1;
      out_index[name_utf8] = slot_index;
      out_fields.push_back(OutField{name_utf8, type, slot_index});
      slots[index] = reinterpret_cast<uint64_t>(&out_slots.back());
      has_pending_size = false;
    } else {
      return RuntimeError("unsupported_signature", "参数编码尚未支持：" + type);
    }
  }

  auto call_once = [&]() -> uint64_t { return InvokeRawC(resolved.address, slots); };
  const Obj result_meta = method.GetNamedObject(L"result");
  const std::string result_kind = ResultKindName(result_meta);
  auto bool_result = [](uint64_t value) { return (value & 0xFF) != 0; };
  uint64_t raw = call_once();
  if (out_array_index != SIZE_MAX && (result_kind != "bool" || bool_result(raw))) {
    const auto size_found = out_index.find(out_array_size_param);
    if (size_found != out_index.end()) {
      const uint64_t declared = out_slots[size_found->second];
      if (declared > kMaxInputArray)
        return RuntimeError("result_too_large", "宿主返回的数组长度超出上限。");
      out_array_value = Arr{};
      has_out_array_value = true;
      if (declared > 0) {
        std::vector<uint64_t> data(static_cast<size_t>(declared), 0);
        slots[out_array_index] = reinterpret_cast<uint64_t>(data.data());
        out_slots[size_found->second] = declared;
        raw = call_once();
        const uint64_t actual = (std::min)(declared, out_slots[size_found->second]);
        for (uint64_t i = 0; i < actual; ++i) {
          if (out_array_elem == "i32") {
            const int32_t value = static_cast<int32_t>(data[static_cast<size_t>(i)] & 0xFFFFFFFFULL);
            out_array_value.Append(Val::CreateNumberValue(static_cast<double>(value)));
          } else {
            const int64_t value = static_cast<int64_t>(data[static_cast<size_t>(i)]);
            if (value < -9007199254740991LL || value > 9007199254740991LL)
              return RuntimeError("result_out_of_range", "数组元素超出 JSON 安全范围。");
            out_array_value.Append(Val::CreateNumberValue(static_cast<double>(value)));
          }
        }
      }
    }
  }

  Val result{nullptr};
  bool call_succeeded = true;
  if (result_kind == "null") {
    result = Val::CreateNullValue();
  } else if (result_kind == "bool") {
    call_succeeded = bool_result(raw);
    result = Val::CreateBooleanValue(call_succeeded);
  } else if (result_kind == "i32") {
    result = Val::CreateNumberValue(static_cast<double>(static_cast<int32_t>(raw & 0xFFFFFFFFULL)));
  } else if (result_kind == "u32") {
    result = Val::CreateNumberValue(static_cast<double>(static_cast<uint32_t>(raw & 0xFFFFFFFFULL)));
  } else if (result_kind == "i64") {
    const int64_t value = static_cast<int64_t>(raw);
    if (value < -9007199254740991LL || value > 9007199254740991LL)
      return RuntimeError("result_out_of_range", "宿主返回的 64 位整数超出 JSON 安全范围。");
    result = Val::CreateNumberValue(static_cast<double>(value));
  } else if (result_kind == "u64") {
    if (raw > 9007199254740991ULL)
      return RuntimeError("result_out_of_range", "宿主返回的无符号整数超出 JSON 安全范围。");
    result = Val::CreateNumberValue(static_cast<double>(raw));
  } else if (result_kind == "string") {
    result = raw ? Val::CreateStringValue(ToH(CopyCString(reinterpret_cast<const char*>(raw))))
                 : Val::CreateNullValue();
  } else if (result_kind == "ptr-int") {
    if (raw > 9007199254740991ULL)
      return RuntimeError("result_out_of_range", "宿主返回的指针值超出 JSON 安全范围。");
    result = Val::CreateNumberValue(static_cast<double>(raw));
  } else if (result_kind == "raw-bytes-return" || result_kind == "encoded-bytes-return") {
    if (!raw) {
      result = Val::CreateNullValue();
    } else {
      void* buffer_handle = params.Size() ? reinterpret_cast<void*>(slots[0]) : nullptr;
      size_t size = 0;
      if (result_kind == "encoded-bytes-return") {
        const auto size_fn = ResolveFunction("MaaImageBufferGetEncodedSize", "MaaFramework.dll");
        if (size_fn.address && buffer_handle) {
          using SizeFn = uint64_t (*)(const void*);
          size = static_cast<size_t>(reinterpret_cast<SizeFn>(size_fn.address)(buffer_handle));
        }
      } else {
        const auto width_fn = ResolveFunction("MaaImageBufferWidth", "MaaFramework.dll");
        const auto height_fn = ResolveFunction("MaaImageBufferHeight", "MaaFramework.dll");
        const auto channels_fn = ResolveFunction("MaaImageBufferChannels", "MaaFramework.dll");
        if (width_fn.address && height_fn.address && channels_fn.address && buffer_handle) {
          using IntFn = int32_t (*)(const void*);
          const int64_t width = reinterpret_cast<IntFn>(width_fn.address)(buffer_handle);
          const int64_t height = reinterpret_cast<IntFn>(height_fn.address)(buffer_handle);
          const int64_t channels = reinterpret_cast<IntFn>(channels_fn.address)(buffer_handle);
          if (width > 0 && height > 0 && channels > 0)
            size = static_cast<size_t>(width * height * channels);
        }
      }
      if (size == 0 || size > 24 * 1024 * 1024)
        return RuntimeError("result_too_large", "图像缓冲为空或超出 JSON 返回上限。");
      result = Val::CreateStringValue(ToH(Base64Encode(reinterpret_cast<const void*>(raw), size)));
    }
  } else if (result_kind == "handle") {
    if (!raw) {
      result = Val::CreateNullValue();
    } else {
      const std::string handle_type = ToUtf8(result_meta.GetNamedString(L"handleType"));
      const bool owned = name.ends_with("Create") || name.find("CreateV2") != std::string::npos ||
                         name.ends_with("CreateTcp") || name.ends_with("CreateFromLibrary") ||
                         name == "MaaContextClone";
      std::string parent;
      if (method.GetNamedBoolean(L"borrowedFromFirstParam", false)) parent = first_handle_id;
      const std::string id =
          RegisterHandle(reinterpret_cast<void*>(raw), handle_type, owned, parent);
      result = Val::CreateStringValue(ToH(id));
    }
  } else {
    return RuntimeError("unsupported_signature", "不支持的返回类型：" + result_kind);
  }

  if (method.GetNamedBoolean(L"destroysFirstHandle", false) && call_succeeded &&
      !first_handle_id.empty())
    ReleaseHandle(first_handle_id);
  if (pending_sink && (result_kind == "i64" || result_kind == "u64"))
    pending_sink->sinkId.store(static_cast<long long>(raw), std::memory_order_relaxed);

  Obj out = MakeOk();
  InsertStrUtf8(out, L"methodId", method_id);
  out.Insert(L"result", result);
  Obj outputs;
  for (const auto& field : out_fields) {
    if (field.type == "out-array") continue;
    if (!out_array_size_param.empty() && field.name == out_array_size_param) continue;
    const auto it = out_index.find(field.name);
    if (it == out_index.end() || it->second >= out_slots.size()) continue;
    const uint64_t value = out_slots[it->second];
    if (field.type == "out-bool") {
      outputs.Insert(ToH(field.name), Val::CreateBooleanValue((value & 0xFF) != 0));
    } else if (field.type == "out-i32") {
      const int32_t narrow = static_cast<int32_t>(value & 0xFFFFFFFFULL);
      outputs.Insert(ToH(field.name), Val::CreateNumberValue(static_cast<double>(narrow)));
    } else if (field.type == "out-u32") {
      const uint32_t narrow = static_cast<uint32_t>(value & 0xFFFFFFFFULL);
      outputs.Insert(ToH(field.name), Val::CreateNumberValue(static_cast<double>(narrow)));
    } else if (field.type == "out-u64") {
      if (value > 9007199254740991ULL)
        return RuntimeError("result_out_of_range", "输出整数超出 JSON 安全范围。");
      outputs.Insert(ToH(field.name), Val::CreateNumberValue(static_cast<double>(value)));
    } else if (field.type == "out-i64") {
      const int64_t narrow = static_cast<int64_t>(value);
      if (narrow < -9007199254740991LL || narrow > 9007199254740991LL)
        return RuntimeError("result_out_of_range", "输出整数超出 JSON 安全范围。");
      outputs.Insert(ToH(field.name), Val::CreateNumberValue(static_cast<double>(narrow)));
    }
  }
  if (out_array_index != SIZE_MAX && has_out_array_value)
    outputs.Insert(ToH(out_array_param), out_array_value);
  if (outputs.Size()) out.Insert(L"outputs", outputs);
  return out;
}

}  // namespace maaend::runtime
