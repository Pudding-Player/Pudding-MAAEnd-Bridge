// 宿主进程内 MaaFramework 自定义回调适配层。
//
// MaaFramework 的 RegisterCustomRecognition/Action 与 MaaCustomControllerCreate
// 需要进程内函数指针。桥在这里提供固定回调入口，把回调参数作为 JSON 发往调用方
// 指定的回环 HTTP 端点（或按 fixed 配置直接返回），从而在不修改宿主与框架库的
// 前提下让外部调用方实现自定义识别、自定义动作与自定义控制器。
#pragma once

#include "host_runtime.hpp"

namespace callback {

using Obj = json::JsonObject;
using Arr = json::JsonArray;
using Val = json::JsonValue;
using host::NarrowPath;

constexpr uint8_t kBool = 1;
constexpr uint8_t kFalse = 0;

struct MaaRect {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 0;
  int32_t height = 0;
};

struct CallbackContext {
  std::string kind;  // recognition / action / controller
  bool http = false;
  std::string url;
  bool fixed_return = true;
  bool include_image = true;
  MaaRect box;
  std::string detail;
};

inline std::mutex& ContextMutex() {
  static std::mutex mutex;
  return mutex;
}

inline std::vector<std::shared_ptr<CallbackContext>>& ContextStore() {
  static std::vector<std::shared_ptr<CallbackContext>> store;
  return store;
}

inline bool IsLoopbackHttpUrl(const std::string& url, std::string& error) {
  if (url.empty() || url.size() > 4096 || url.find_first_of("\r\n") != std::string::npos) {
    error = "回调 URL 无效。";
    return false;
  }
  const std::wstring wide = host::Wide(url);
  URL_COMPONENTSW parts{};
  parts.dwStructSize = sizeof(parts);
  wchar_t host[512]{};
  parts.lpszHostName = host;
  parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
  if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts)) {
    error = "回调 URL 无法解析。";
    return false;
  }
  if (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) {
    error = "回调 URL 仅支持 http/https。";
    return false;
  }
  const std::string host_text = LowerAscii(host::U8(std::wstring(host, parts.dwHostNameLength)));
  if (host_text != "127.0.0.1" && host_text != "localhost" && host_text != "::1" &&
      host_text != "[::1]") {
    error = "回调 URL 必须是本机回环地址（127.0.0.1、localhost 或 ::1）。";
    return false;
  }
  return true;
}

inline bool ParseBoxValue(const json::IJsonValue& value, MaaRect& box) {
  if (value.ValueType() == JsonValueType::Array) {
    const auto array = value.GetArray();
    if (array.Size() != 4) return false;
    int64_t numbers[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
      if (!ReadSafeInteger(array.GetAt(i), numbers[i]) || numbers[i] < INT32_MIN ||
          numbers[i] > INT32_MAX)
        return false;
    }
    box = {static_cast<int32_t>(numbers[0]), static_cast<int32_t>(numbers[1]),
           static_cast<int32_t>(numbers[2]), static_cast<int32_t>(numbers[3])};
    return true;
  }
  if (value.ValueType() == JsonValueType::Object) {
    const auto obj = value.GetObject();
    auto read = [&](const wchar_t* key, int32_t& out) -> bool {
      int64_t number = 0;
      if (!obj.HasKey(key) || !ReadSafeInteger(obj.Lookup(key), number) || number < INT32_MIN ||
          number > INT32_MAX)
        return false;
      out = static_cast<int32_t>(number);
      return true;
    };
    int32_t w = 0, h = 0;
    if (!read(L"x", box.x) || !read(L"y", box.y)) return false;
    if (obj.HasKey(L"width")) {
      if (!read(L"width", w)) return false;
    } else if (!read(L"w", w)) {
      return false;
    }
    if (obj.HasKey(L"height")) {
      if (!read(L"height", h)) return false;
    } else if (!read(L"h", h)) {
      return false;
    }
    box.width = w;
    box.height = h;
    return true;
  }
  return false;
}

inline bool ParseCallbackSpec(const std::string& kind, const Obj& spec, CallbackContext& out,
                              std::string& error) {
  out.kind = kind;
  std::wstring mode;
  if (!spec.HasKey(L"mode") || !TryGetString(spec, L"mode", mode)) {
    error = "callback 需要 mode 字段（http 或 fixed）。";
    return false;
  }
  const std::string mode_text = LowerAscii(host::U8(mode));
  if (mode_text == "http") {
    std::wstring url;
    if (!TryGetString(spec, L"url", url) || url.empty()) {
      error = "callback.mode=http 需要 url。";
      return false;
    }
    out.url = host::U8(url);
    if (!IsLoopbackHttpUrl(out.url, error)) return false;
    out.http = true;
    out.include_image = spec.GetNamedBoolean(L"includeImage", true);
    return true;
  }
  if (mode_text == "fixed") {
    if (kind == "controller") {
      error = "自定义控制器回调仅支持 mode=http。";
      return false;
    }
    out.http = false;
    for (const wchar_t* key : {L"return", L"found", L"success"}) {
      if (spec.HasKey(key) && spec.Lookup(key).ValueType() == JsonValueType::Boolean) {
        out.fixed_return = spec.Lookup(key).GetBoolean();
        break;
      }
    }
    if (kind == "recognition") {
      if (spec.HasKey(L"box")) {
        MaaRect box;
        if (!ParseBoxValue(spec.Lookup(L"box"), box)) {
          error = "callback.box 必须是 [x, y, w, h] 或 {x,y,width,height}。";
          return false;
        }
        out.box = box;
      }
      if (spec.HasKey(L"detail")) {
        const auto value = spec.Lookup(L"detail");
        out.detail = value.ValueType() == JsonValueType::String
                         ? ToUtf8(value.GetString())
                         : ToUtf8(value.Stringify());
      }
    }
    return true;
  }
  error = "callback.mode 仅支持 http 或 fixed。";
  return false;
}

inline CallbackContext* CreateContext(const std::string& kind, const Obj& spec,
                                      std::string& error) {
  auto context = std::make_shared<CallbackContext>();
  if (!ParseCallbackSpec(kind, spec, *context, error)) return nullptr;
  std::lock_guard<std::mutex> lock(ContextMutex());
  ContextStore().push_back(context);
  return context.get();
}

struct HttpReply {
  bool ok = false;
  int status = 0;
  std::string body;
  std::string error;
};

inline HttpReply PostJsonToUrl(const std::string& url, const std::string& body) {
  HttpReply reply;
  const std::wstring wide = host::Wide(url);
  URL_COMPONENTSW parts{};
  parts.dwStructSize = sizeof(parts);
  wchar_t host[512]{};
  wchar_t path[8192]{};
  wchar_t extra[4096]{};
  parts.lpszHostName = host;
  parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
  parts.lpszUrlPath = path;
  parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
  parts.lpszExtraInfo = extra;
  parts.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
  if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts)) {
    reply.error = "回调 URL 无法解析";
    return reply;
  }
  HINTERNET session = WinHttpOpen(L"pudding-maaend-callback/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    reply.error = "WinHttpOpen 失败";
    return reply;
  }
  WinHttpSetTimeouts(session, 3000, 3000, 15000, 60000);
  HINTERNET connection =
      WinHttpConnect(session, std::wstring(host, parts.dwHostNameLength).c_str(),
                     parts.nPort ? parts.nPort : (parts.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80),
                     0);
  HINTERNET request = nullptr;
  if (connection) {
    const std::wstring request_path = std::wstring(path, parts.dwUrlPathLength) +
                                      std::wstring(extra, parts.dwExtraInfoLength);
    request = WinHttpOpenRequest(connection, L"POST", request_path.c_str(), nullptr,
                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  }
  if (!request) {
    reply.error = "无法连接回调端点";
  } else {
    const wchar_t* headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    DWORD body_len = static_cast<DWORD>(body.size());
    BOOL ok = WinHttpSendRequest(request, headers, static_cast<DWORD>(-1),
                                 body.empty() ? nullptr : const_cast<char*>(body.data()), body_len,
                                 body_len, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);
    if (!ok) {
      reply.error = "回调请求失败: " + host::WinError(GetLastError());
    } else {
      DWORD status = 0, size = sizeof(status);
      WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
      reply.status = static_cast<int>(status);
      std::string data;
      for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
          reply.error = "读取回调响应失败";
          break;
        }
        if (!available) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read)) {
          reply.error = "读取回调响应失败";
          break;
        }
        if (!read) break;
        if (data.size() + read > 16 * 1024 * 1024) {
          reply.error = "回调响应过大";
          break;
        }
        data.append(chunk.data(), read);
      }
      reply.body = std::move(data);
      reply.ok = reply.error.empty() && reply.status >= 200 && reply.status < 300;
      if (reply.error.empty() && !reply.ok)
        reply.error = "回调端点返回 HTTP " + std::to_string(reply.status);
    }
  }
  if (request) WinHttpCloseHandle(request);
  if (connection) WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
  return reply;
}

inline bool ReadBoolField(const Obj& object, const wchar_t* const* keys, bool fallback) {
  for (const wchar_t* const* key = keys; *key; ++key) {
    if (object.HasKey(*key) && object.Lookup(*key).ValueType() == JsonValueType::Boolean)
      return object.Lookup(*key).GetBoolean();
  }
  return fallback;
}

inline bool ResponseSuccess(const Obj& object, bool fallback = false) {
  static const wchar_t* keys[] = {L"success", L"return", L"found", L"ok", nullptr};
  return ReadBoolField(object, keys, fallback);
}

inline bool SetStringBuffer(void* buffer, const std::string& text) {
  if (!buffer) return false;
  auto fn = reinterpret_cast<uint8_t (*)(void*, const char*)>(
      host::FrameworkProc("MaaStringBufferSet"));
  if (!fn) return false;
  return fn(buffer, text.c_str()) != 0;
}

inline void FillImageObject(const void* image, Obj& request) {
  if (!image) return;
  auto width_fn = reinterpret_cast<int32_t (*)(const void*)>(
      host::FrameworkProc("MaaImageBufferWidth"));
  auto height_fn = reinterpret_cast<int32_t (*)(const void*)>(
      host::FrameworkProc("MaaImageBufferHeight"));
  auto channels_fn = reinterpret_cast<int32_t (*)(const void*)>(
      host::FrameworkProc("MaaImageBufferChannels"));
  auto type_fn = reinterpret_cast<int32_t (*)(const void*)>(
      host::FrameworkProc("MaaImageBufferType"));
  auto raw_fn = reinterpret_cast<void* (*)(const void*)>(
      host::FrameworkProc("MaaImageBufferGetRawData"));
  if (!width_fn || !height_fn || !channels_fn || !raw_fn) return;
  const int32_t width = width_fn(image);
  const int32_t height = height_fn(image);
  const int32_t channels = channels_fn(image);
  const int32_t type = type_fn ? type_fn(image) : 0;
  Obj obj;
  InsertInt(obj, L"width", width);
  InsertInt(obj, L"height", height);
  InsertInt(obj, L"channels", channels);
  InsertInt(obj, L"type", type);
  void* raw = raw_fn(image);
  if (raw && width > 0 && height > 0 && channels > 0) {
    const size_t size = static_cast<size_t>(width) * height * channels;
    if (size <= 64 * 1024 * 1024)
      InsertStrUtf8(obj, L"rawBase64", Base64Encode(raw, size));
  }
  request.Insert(L"image", obj);
}

inline void CopyBox(const MaaRect& box, MaaRect* out) {
  if (out) *out = box;
}

inline void CopyDetail(const std::string& detail, void* out_detail) {
  if (out_detail && !detail.empty()) SetStringBuffer(out_detail, detail);
}

inline uint8_t OnCustomRecognition(void* /*context*/, int64_t task_id, const char* node_name,
                                   const char* recognition_name, const char* recognition_param,
                                   const void* image, const MaaRect* roi, void* trans_arg,
                                   MaaRect* out_box, void* out_detail) {
  host::EnsureApartmentForCurrentThread();
  auto* context = static_cast<CallbackContext*>(trans_arg);
  if (!context || context->kind != "recognition") return kFalse;
  if (!context->http) {
    CopyBox(context->box, out_box);
    CopyDetail(context->detail, out_detail);
    return context->fixed_return ? kBool : kFalse;
  }
  Obj request;
  InsertStrUtf8(request, L"kind", "recognition");
  InsertInt(request, L"taskId", task_id);
  InsertStrUtf8(request, L"nodeName", node_name ? node_name : "");
  InsertStrUtf8(request, L"recognitionName", recognition_name ? recognition_name : "");
  InsertStrUtf8(request, L"recognitionParam", recognition_param ? recognition_param : "");
  if (roi) {
    Obj roi_obj;
    InsertInt(roi_obj, L"x", roi->x);
    InsertInt(roi_obj, L"y", roi->y);
    InsertInt(roi_obj, L"width", roi->width);
    InsertInt(roi_obj, L"height", roi->height);
    request.Insert(L"roi", roi_obj);
  }
  if (context->include_image) FillImageObject(image, request);
  const auto reply = PostJsonToUrl(context->url, Stringify(request));
  if (!reply.ok) return kFalse;
  Obj response;
  if (!ParseJsonObject(reply.body, response)) return kFalse;
  static const wchar_t* found_keys[] = {L"found", L"return", L"success", L"ok", nullptr};
  if (!ReadBoolField(response, found_keys, false)) return kFalse;
  if (response.HasKey(L"box")) {
    MaaRect box;
    if (ParseBoxValue(response.Lookup(L"box"), box)) CopyBox(box, out_box);
  }
  if (response.HasKey(L"detail")) {
    const auto detail = response.Lookup(L"detail");
    CopyDetail(detail.ValueType() == JsonValueType::String ? ToUtf8(detail.GetString())
                                                           : ToUtf8(detail.Stringify()),
               out_detail);
  }
  return kBool;
}

inline uint8_t OnCustomAction(void* /*context*/, int64_t task_id, const char* node_name,
                              const char* action_name, const char* action_param, int64_t reco_id,
                              const MaaRect* box, void* trans_arg) {
  host::EnsureApartmentForCurrentThread();
  auto* context = static_cast<CallbackContext*>(trans_arg);
  if (!context || context->kind != "action") return kFalse;
  if (!context->http) return context->fixed_return ? kBool : kFalse;
  Obj request;
  InsertStrUtf8(request, L"kind", "action");
  InsertInt(request, L"taskId", task_id);
  InsertStrUtf8(request, L"nodeName", node_name ? node_name : "");
  InsertStrUtf8(request, L"actionName", action_name ? action_name : "");
  InsertStrUtf8(request, L"actionParam", action_param ? action_param : "");
  InsertInt(request, L"recoId", reco_id);
  if (box) {
    Obj box_obj;
    InsertInt(box_obj, L"x", box->x);
    InsertInt(box_obj, L"y", box->y);
    InsertInt(box_obj, L"width", box->width);
    InsertInt(box_obj, L"height", box->height);
    request.Insert(L"box", box_obj);
  }
  const auto reply = PostJsonToUrl(context->url, Stringify(request));
  if (!reply.ok) return kFalse;
  Obj response;
  if (!ParseJsonObject(reply.body, response)) return kFalse;
  static const wchar_t* keys[] = {L"return", L"success", L"found", L"ok", nullptr};
  return ReadBoolField(response, keys, false) ? kBool : kFalse;
}

// ---------------------------------------------------------------------------
// 自定义控制器回调
// ---------------------------------------------------------------------------

inline bool ControllerPost(CallbackContext* context, const char* operation, const Obj& params,
                           Obj& response) {
  host::EnsureApartmentForCurrentThread();
  if (!context || context->kind != "controller" || !context->http) return false;
  try {
    Obj request;
    InsertStrUtf8(request, L"kind", "controller");
    InsertStrUtf8(request, L"operation", operation);
    for (const auto& entry : params) request.Insert(entry.Key(), entry.Value());
    const auto reply = PostJsonToUrl(context->url, Stringify(request));
    if (!reply.ok) return false;
    return ParseJsonObject(reply.body, response);
  } catch (...) {
    return false;
  }
}

inline uint8_t ControllerConnect(void* arg) {
  Obj params, response;
  return ControllerPost(static_cast<CallbackContext*>(arg), "connect", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerConnected(void* arg) {
  Obj params, response;
  return ControllerPost(static_cast<CallbackContext*>(arg), "connected", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerRequestUuid(void* arg, void* buffer) {
  Obj params, response;
  if (!ControllerPost(static_cast<CallbackContext*>(arg), "request_uuid", params, response))
    return kFalse;
  std::wstring uuid;
  if (TryGetString(response, L"uuid", uuid) && SetStringBuffer(buffer, host::U8(uuid)))
    return kBool;
  return kFalse;
}

inline uint64_t ControllerGetFeatures(void* arg) {
  Obj params, response;
  if (!ControllerPost(static_cast<CallbackContext*>(arg), "get_features", params, response))
    return 0;
  if (!response.HasKey(L"features")) return 0;
  uint64_t value = 0;
  if (!ReadUnsigned(response.Lookup(L"features"), value)) return 0;
  return value;
}

inline uint8_t ControllerStartApp(const char* intent, void* arg) {
  Obj params, response;
  InsertStrUtf8(params, L"intent", intent ? intent : "");
  return ControllerPost(static_cast<CallbackContext*>(arg), "start_app", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerStopApp(const char* intent, void* arg) {
  Obj params, response;
  InsertStrUtf8(params, L"intent", intent ? intent : "");
  return ControllerPost(static_cast<CallbackContext*>(arg), "stop_app", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerScreencap(void* arg, void* buffer) {
  Obj params, response;
  if (!ControllerPost(static_cast<CallbackContext*>(arg), "screencap", params, response))
    return kFalse;
  if (!ResponseSuccess(response)) return kFalse;
  if (response.HasKey(L"encoded")) {
    const auto value = response.Lookup(L"encoded");
    if (value.ValueType() != JsonValueType::String) return kFalse;
    std::vector<uint8_t> bytes;
    if (!Base64Decode(ToUtf8(value.GetString()), bytes) || bytes.empty()) return kFalse;
    auto fn = reinterpret_cast<uint8_t (*)(void*, void*, uint64_t)>(
        host::FrameworkProc("MaaImageBufferSetEncoded"));
    if (!fn) return kFalse;
    return fn(buffer, bytes.data(), bytes.size()) ? kBool : kFalse;
  }
  if (response.HasKey(L"raw")) {
    const auto value = response.Lookup(L"raw");
    if (value.ValueType() != JsonValueType::String) return kFalse;
    std::vector<uint8_t> bytes;
    if (!Base64Decode(ToUtf8(value.GetString()), bytes) || bytes.empty()) return kFalse;
    int64_t width = 0, height = 0, type = 0;
    if (!ReadSafeInteger(response.Lookup(L"width"), width) || width <= 0 ||
        !ReadSafeInteger(response.Lookup(L"height"), height) || height <= 0)
      return kFalse;
    if (response.HasKey(L"type")) ReadSafeInteger(response.Lookup(L"type"), type);
    auto fn = reinterpret_cast<uint8_t (*)(void*, void*, int32_t, int32_t, int32_t)>(
        host::FrameworkProc("MaaImageBufferSetRawData"));
    if (!fn) return kFalse;
    return fn(buffer, bytes.data(), static_cast<int32_t>(width), static_cast<int32_t>(height),
              static_cast<int32_t>(type))
               ? kBool
               : kFalse;
  }
  return kFalse;
}

inline uint8_t ControllerClick(int32_t x, int32_t y, void* arg) {
  Obj params, response;
  InsertInt(params, L"x", x);
  InsertInt(params, L"y", y);
  return ControllerPost(static_cast<CallbackContext*>(arg), "click", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerSwipe(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t duration,
                               void* arg) {
  Obj params, response;
  InsertInt(params, L"x1", x1);
  InsertInt(params, L"y1", y1);
  InsertInt(params, L"x2", x2);
  InsertInt(params, L"y2", y2);
  InsertInt(params, L"duration", duration);
  return ControllerPost(static_cast<CallbackContext*>(arg), "swipe", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerTouchDown(int32_t contact, int32_t x, int32_t y, int32_t pressure,
                                   void* arg) {
  Obj params, response;
  InsertInt(params, L"contact", contact);
  InsertInt(params, L"x", x);
  InsertInt(params, L"y", y);
  InsertInt(params, L"pressure", pressure);
  return ControllerPost(static_cast<CallbackContext*>(arg), "touch_down", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerTouchMove(int32_t contact, int32_t x, int32_t y, int32_t pressure,
                                   void* arg) {
  Obj params, response;
  InsertInt(params, L"contact", contact);
  InsertInt(params, L"x", x);
  InsertInt(params, L"y", y);
  InsertInt(params, L"pressure", pressure);
  return ControllerPost(static_cast<CallbackContext*>(arg), "touch_move", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerTouchUp(int32_t contact, void* arg) {
  Obj params, response;
  InsertInt(params, L"contact", contact);
  return ControllerPost(static_cast<CallbackContext*>(arg), "touch_up", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerClickKey(int32_t keycode, void* arg) {
  Obj params, response;
  InsertInt(params, L"keycode", keycode);
  return ControllerPost(static_cast<CallbackContext*>(arg), "click_key", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerInputText(const char* text, void* arg) {
  Obj params, response;
  InsertStrUtf8(params, L"text", text ? text : "");
  return ControllerPost(static_cast<CallbackContext*>(arg), "input_text", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerKeyDown(int32_t keycode, void* arg) {
  Obj params, response;
  InsertInt(params, L"keycode", keycode);
  return ControllerPost(static_cast<CallbackContext*>(arg), "key_down", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerKeyUp(int32_t keycode, void* arg) {
  Obj params, response;
  InsertInt(params, L"keycode", keycode);
  return ControllerPost(static_cast<CallbackContext*>(arg), "key_up", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerScroll(int32_t dx, int32_t dy, void* arg) {
  Obj params, response;
  InsertInt(params, L"dx", dx);
  InsertInt(params, L"dy", dy);
  return ControllerPost(static_cast<CallbackContext*>(arg), "scroll", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerRelativeMove(int32_t dx, int32_t dy, void* arg) {
  Obj params, response;
  InsertInt(params, L"dx", dx);
  InsertInt(params, L"dy", dy);
  return ControllerPost(static_cast<CallbackContext*>(arg), "relative_move", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerShell(const char* cmd, int64_t timeout, void* arg, void* buffer) {
  Obj params, response;
  InsertStrUtf8(params, L"cmd", cmd ? cmd : "");
  InsertInt(params, L"timeout", timeout);
  if (!ControllerPost(static_cast<CallbackContext*>(arg), "shell", params, response))
    return kFalse;
  if (!ResponseSuccess(response)) return kFalse;
  std::wstring output;
  if (!TryGetString(response, L"output", output)) return kFalse;
  return SetStringBuffer(buffer, host::U8(output)) ? kBool : kFalse;
}

inline uint8_t ControllerInactive(void* arg) {
  Obj params, response;
  return ControllerPost(static_cast<CallbackContext*>(arg), "inactive", params, response) &&
                 ResponseSuccess(response)
             ? kBool
             : kFalse;
}

inline uint8_t ControllerGetInfo(void* arg, void* buffer) {
  Obj params, response;
  if (!ControllerPost(static_cast<CallbackContext*>(arg), "get_info", params, response))
    return kFalse;
  if (!ResponseSuccess(response)) return kFalse;
  if (response.HasKey(L"info")) {
    const auto info = response.Lookup(L"info");
    const std::string text = info.ValueType() == JsonValueType::String
                                 ? ToUtf8(info.GetString())
                                 : ToUtf8(info.Stringify());
    return SetStringBuffer(buffer, text) ? kBool : kFalse;
  }
  if (response.HasKey(L"json")) {
    const auto info = response.Lookup(L"json");
    if (info.ValueType() == JsonValueType::String)
      return SetStringBuffer(buffer, ToUtf8(info.GetString())) ? kBool : kFalse;
  }
  return kFalse;
}

struct CustomControllerCallbacks {
  void* connect;
  void* connected;
  void* request_uuid;
  void* get_features;
  void* start_app;
  void* stop_app;
  void* screencap;
  void* click;
  void* swipe;
  void* touch_down;
  void* touch_move;
  void* touch_up;
  void* click_key;
  void* input_text;
  void* key_down;
  void* key_up;
  void* scroll;
  void* relative_move;
  void* shell;
  void* inactive;
  void* get_info;
};

inline CustomControllerCallbacks& ControllerCallbacks() {
  static CustomControllerCallbacks callbacks{
      reinterpret_cast<void*>(&ControllerConnect),
      reinterpret_cast<void*>(&ControllerConnected),
      reinterpret_cast<void*>(&ControllerRequestUuid),
      reinterpret_cast<void*>(&ControllerGetFeatures),
      reinterpret_cast<void*>(&ControllerStartApp),
      reinterpret_cast<void*>(&ControllerStopApp),
      reinterpret_cast<void*>(&ControllerScreencap),
      reinterpret_cast<void*>(&ControllerClick),
      reinterpret_cast<void*>(&ControllerSwipe),
      reinterpret_cast<void*>(&ControllerTouchDown),
      reinterpret_cast<void*>(&ControllerTouchMove),
      reinterpret_cast<void*>(&ControllerTouchUp),
      reinterpret_cast<void*>(&ControllerClickKey),
      reinterpret_cast<void*>(&ControllerInputText),
      reinterpret_cast<void*>(&ControllerKeyDown),
      reinterpret_cast<void*>(&ControllerKeyUp),
      reinterpret_cast<void*>(&ControllerScroll),
      reinterpret_cast<void*>(&ControllerRelativeMove),
      reinterpret_cast<void*>(&ControllerShell),
      reinterpret_cast<void*>(&ControllerInactive),
      reinterpret_cast<void*>(&ControllerGetInfo),
  };
  return callbacks;
}

inline const char* CallbackKindForMethod(const std::string& name) {
  if (name == "MaaResourceRegisterCustomRecognition" ||
      name == "MaaAgentServerRegisterCustomRecognition")
    return "recognition";
  if (name == "MaaResourceRegisterCustomAction" ||
      name == "MaaAgentServerRegisterCustomAction")
    return "action";
  if (name == "MaaCustomControllerCreate" || name == "MaaCustomControllerCreateV2")
    return "controller";
  return nullptr;
}

}  // namespace callback
