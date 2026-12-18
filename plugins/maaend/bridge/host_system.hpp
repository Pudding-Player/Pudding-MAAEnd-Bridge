// host_runtime.hpp 的框架、系统、托盘、通知与遥测命令实现。
#pragma once

// ---------------------------------------------------------------------------
// 宿主实例状态与 MaaFramework 辅助
// ---------------------------------------------------------------------------

inline bool FetchInstanceState(const std::string& instance_id, bool& exists, bool& resource_loaded,
                               bool& connected, std::string& error) {
  exists = resource_loaded = connected = false;
  const auto reply = UpstreamRequest("GET", "/api/maa/state", {}, 10000);
  if (reply.network_error) {
    error = reply.error;
    return false;
  }
  if (reply.status != 200) {
    error = "读取实例状态失败: HTTP " + std::to_string(reply.status);
    return false;
  }
  Obj root;
  if (!ParseJsonObject(reply.body, root)) {
    error = "读取实例状态失败: 响应不是 JSON 对象";
    return false;
  }
  Obj instances;
  if (!TryGetObject(root, L"instances", instances)) {
    error = "读取实例状态失败: 缺少 instances";
    return false;
  }
  if (!instances.HasKey(ToH(instance_id))) return true;
  exists = true;
  const auto value = instances.Lookup(ToH(instance_id));
  if (value.ValueType() == JsonValueType::Object) {
    const auto instance = value.GetObject();
    TryGetBool(instance, L"resource_loaded", resource_loaded);
    TryGetBool(instance, L"connected", connected);
  }
  return true;
}

inline bool FetchConfigObject(Obj& config, std::string& error) {
  const auto reply = UpstreamRequest("GET", "/api/config/snapshot", {}, 10000);
  if (reply.network_error) {
    error = reply.error;
    return false;
  }
  if (reply.status != 200) {
    error = "读取配置快照失败: HTTP " + std::to_string(reply.status);
    return false;
  }
  Obj root;
  if (!ParseJsonObject(reply.body, root) || !TryGetObject(root, L"config", config)) {
    error = "读取配置快照失败";
    return false;
  }
  return true;
}

inline Obj HandleMaaInit(const Obj& args) {
  std::optional<std::string> lib_dir;
  std::string error;
  if (!ArgOptString(args, L"libDir", lib_dir, error)) return Invalid(error);
  path lib;
  if (lib_dir && !lib_dir->empty())
    lib = NarrowPath(*lib_dir);
  else
    lib = ExeDir() / L"maafw";
  const DWORD attributes = GetFileAttributesW(lib.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES)
    return HostFail("MaaFramework library directory not found: " + U8(lib));
  const bool is_file = (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
  std::string version;
  if (!LoadFrameworkAt(lib, is_file, version, error)) return HostFail(error);
  const path effective = is_file ? lib.parent_path() : lib;
  {
    auto& state = Shared();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.libDir = effective.wstring();
  }
  return ValueString(version);
}

inline Obj HandleMaaSetResourceDir(const Obj& args) {
  std::string directory;
  if (!ArgString(args, L"resourceDir", directory, true))
    return Invalid("resourceDir 必须是字符串。");
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.resourceDir = directory;
  return ValueNull();
}

inline Obj HandleMaaCheckVersion() {
  auto& state = Shared();
  std::wstring lib_dir;
  {
    std::lock_guard<std::mutex> lock(state.mutex);
    lib_dir = state.libDir;
  }
  if (!lib_dir.empty() && !GetModuleHandleW(L"MaaFramework.dll")) {
    std::string version, error;
    if (!LoadFrameworkAt(path(lib_dir), false, version, error))
      return HostFail("MaaFramework library failed to load: " + error);
  }
  const std::string current = FrameworkVersionText();
  if (current.empty() || current == "unknown") return HostFail("MaaFramework not initialized");
  Semver parsed, minimum;
  const bool parse_ok = ParseSemver(current, parsed);
  ParseSemver("5.12.1", minimum);
  const bool compatible = parse_ok && CompareSemver(parsed, minimum) >= 0;
  Obj out;
  InsertStrUtf8(out, L"current", current);
  InsertStrUtf8(out, L"minimum", "v5.12.1");
  InsertBool(out, L"is_compatible", compatible);
  return Value(out);
}

inline bool BuildInstanceResourcePaths(const std::string& instance_id,
                                       std::vector<std::string>& paths, std::string& error,
                                       bool& missing) {
  missing = false;
  Obj config;
  if (!FetchConfigObject(config, error)) return false;
  Arr instances;
  Obj saved;
  bool found = false;
  if (TryGetArray(config, L"instances", instances)) {
    for (const auto& value : instances) {
      if (value.ValueType() != JsonValueType::Object) continue;
      const auto item = value.GetObject();
      std::wstring id;
      if (TryGetString(item, L"id", id) && ToUtf8(id) == instance_id) {
        saved = item;
        found = true;
        break;
      }
    }
  }
  if (!found) {
    missing = true;
    return true;
  }
  std::wstring resource_name, controller_name;
  TryGetString(saved, L"resourceName", resource_name);
  TryGetString(saved, L"controllerName", controller_name);
  const auto info = LoadInterfaceInfo();
  if (!info.ok) {
    error = "无法读取 interface.json";
    return false;
  }
  Arr resources;
  Obj resource_def;
  bool resource_found = false;
  if (TryGetArray(info.interfaceObj, L"resource", resources)) {
    for (const auto& value : resources) {
      if (value.ValueType() != JsonValueType::Object) continue;
      const auto item = value.GetObject();
      std::wstring name;
      if (TryGetString(item, L"name", name) &&
          (resource_name.empty() || ToUtf8(name) == ToUtf8(resource_name))) {
        resource_def = item;
        resource_found = true;
        break;
      }
    }
  }
  if (!resource_found || info.basePath.empty()) {
    missing = true;
    return true;
  }
  const path base = NarrowPath(info.basePath);
  auto append_paths = [&](const Arr& list) {
    for (const auto& value : list) {
      if (value.ValueType() != JsonValueType::String) continue;
      std::string relative = ToUtf8(value.GetString());
      for (;;) {
        if (relative.rfind("./", 0) == 0)
          relative.erase(0, 2);
        else if (relative.rfind(".\\", 0) == 0)
          relative.erase(0, 2);
        else
          break;
      }
      paths.push_back(U8(base / Wide(relative)));
    }
  };
  Arr resource_paths;
  if (TryGetArray(resource_def, L"path", resource_paths)) append_paths(resource_paths);
  if (!controller_name.empty()) {
    Arr controllers;
    if (TryGetArray(info.interfaceObj, L"controller", controllers)) {
      for (const auto& value : controllers) {
        if (value.ValueType() != JsonValueType::Object) continue;
        const auto item = value.GetObject();
        std::wstring name;
        if (!TryGetString(item, L"name", name) || name != controller_name) continue;
        Arr attach;
        if (TryGetArray(item, L"attach_resource_path", attach)) append_paths(attach);
        break;
      }
    }
  }
  return true;
}

inline Obj HandleMaaGetResourceHash(const Obj& args) {
  std::string instance_id;
  if (!ArgString(args, L"instanceId", instance_id, true, 128) || instance_id.empty())
    return Invalid("instanceId 必须是非空字符串。");
  bool exists = false, loaded = false, connected = false;
  std::string error;
  if (!FetchInstanceState(instance_id, exists, loaded, connected, error)) return HostFail(error);
  if (!exists) return HostFail("Instance not found");
  {
    auto& state = Shared();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!loaded) state.destroyedResources.erase(instance_id);
    if (state.destroyedResources.contains(instance_id)) return ValueNull();
  }
  if (!loaded) return ValueNull();
  std::vector<std::string> paths;
  bool missing = false;
  if (!BuildInstanceResourcePaths(instance_id, paths, error, missing))
    return HostFail(error);
  if (missing || paths.empty()) return ValueNull();
  auto create_fn = reinterpret_cast<void* (*)()>(FrameworkProc("MaaResourceCreate"));
  auto destroy_fn = reinterpret_cast<void (*)(void*)>(FrameworkProc("MaaResourceDestroy"));
  auto post_fn = reinterpret_cast<int64_t (*)(void*, const char*)>(
      FrameworkProc("MaaResourcePostBundle"));
  auto wait_fn =
      reinterpret_cast<int32_t (*)(void*, int64_t)>(FrameworkProc("MaaResourceWait"));
  auto loaded_fn = reinterpret_cast<bool (*)(void*)>(FrameworkProc("MaaResourceLoaded"));
  auto get_hash_fn =
      reinterpret_cast<bool (*)(void*, void*)>(FrameworkProc("MaaResourceGetHash"));
  auto sb_create_fn = reinterpret_cast<void* (*)()>(FrameworkProc("MaaStringBufferCreate"));
  auto sb_destroy_fn = reinterpret_cast<void (*)(void*)>(FrameworkProc("MaaStringBufferDestroy"));
  auto sb_get_fn = reinterpret_cast<const char* (*)(void*)>(FrameworkProc("MaaStringBufferGet"));
  if (!create_fn || !destroy_fn || !post_fn || !wait_fn || !loaded_fn || !get_hash_fn ||
      !sb_create_fn || !sb_destroy_fn || !sb_get_fn)
    return HostFail("MaaFramework library not loaded");
  void* resource = create_fn();
  if (!resource) return HostFail("Failed to create MaaResource");
  for (const auto& bundle : paths) {
    const int64_t id = post_fn(resource, bundle.c_str());
    if (id > 0) wait_fn(resource, id);
  }
  Obj result = ValueNull();
  if (loaded_fn(resource)) {
    void* buffer = sb_create_fn();
    if (buffer) {
      if (get_hash_fn(resource, buffer)) {
        const char* hash = sb_get_fn(buffer);
        if (hash) {
          const std::string text = CopyCString(hash, 4096);
          if (!text.empty()) result = ValueString(text);
        }
      }
      sb_destroy_fn(buffer);
    }
  }
  destroy_fn(resource);
  return result;
}

inline Obj HandleMaaDestroyResource(const Obj& args) {
  std::string instance_id;
  if (!ArgString(args, L"instanceId", instance_id, true, 128) || instance_id.empty())
    return Invalid("instanceId 必须是非空字符串。");
  bool exists = false, loaded = false, connected = false;
  std::string error;
  if (!FetchInstanceState(instance_id, exists, loaded, connected, error)) return HostFail(error);
  if (!exists) return HostFail("Instance not found");
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.destroyedResources.insert(instance_id);
  return ValueNull();
}

inline Obj HandleMaaPostScreencap(const Obj& args) {
  std::string instance_id;
  if (!ArgString(args, L"instanceId", instance_id, true, 128) || instance_id.empty())
    return Invalid("instanceId 必须是非空字符串。");
  bool exists = false, loaded = false, connected = false;
  std::string error;
  if (!FetchInstanceState(instance_id, exists, loaded, connected, error)) return HostFail(error);
  if (!exists) return HostFail("Instance not found");
  if (!connected) return HostFail("Controller not connected");
  const auto reply = UpstreamRequest("GET", "/api/maa/instances/" + instance_id + "/screenshot", {},
                                     15000, 32 * 1024 * 1024);
  if (reply.network_error) return HostFail(reply.error);
  if (reply.status != 200) {
    std::string message = "截图请求失败: HTTP " + std::to_string(reply.status);
    Obj body;
    if (ParseJsonObject(reply.body, body)) {
      std::wstring text;
      if (TryGetString(body, L"error", text)) message = ToUtf8(text);
    }
    return HostFail(message);
  }
  const uint64_t id = Shared().screencapSequence.fetch_add(1) + 1;
  return ValueInt(static_cast<long long>(id));
}

// ---------------------------------------------------------------------------
// 系统命令
// ---------------------------------------------------------------------------

inline Obj HandleIsWorkstationLocked() {
  HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (desktop) {
    CloseDesktop(desktop);
    return ValueBool(false);
  }
  return ValueBool(true);
}

inline Obj HandleMaaSetSaveDraw(const Obj& args) {
  bool enabled = false;
  if (!ArgBool(args, L"enabled", enabled)) return Invalid("enabled 必须是布尔值。");
  auto setter = reinterpret_cast<bool (*)(int32_t, void*, uint64_t)>(
      FrameworkProc("MaaGlobalSetOption"));
  if (!setter) return HostFail("设置保存调试图像失败: MaaFramework 未加载");
  bool value = enabled;
  if (!setter(2, &value, sizeof(value))) return HostFail("设置保存调试图像失败");
  return ValueBool(true);
}

inline Obj HandleOpenFile(const Obj& args) {
  std::string file_path;
  if (!ArgString(args, L"filePath", file_path, true))
    return Invalid("filePath 必须是字符串。");
  const auto spawned = SpawnProcess(SystemTool(L"cmd.exe"),
                                    {L"/c", L"start", L"", Wide(file_path)}, nullptr,
                                    CREATE_NO_WINDOW);
  if (!spawned.started) return HostFail("Failed to open file: " + spawned.error);
  if (spawned.process) CloseHandle(spawned.process);
  return ValueNull();
}

inline Obj HandleRunAndWait(const Obj& args) {
  std::string file_path;
  if (!ArgString(args, L"filePath", file_path, true))
    return Invalid("filePath 必须是字符串。");
  const auto spawned = SpawnProcess(Wide(file_path), {}, nullptr, CREATE_NO_WINDOW);
  if (!spawned.started) return HostFail("Failed to run file: " + spawned.error);
  WaitForSingleObject(spawned.process, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(spawned.process, &code);
  CloseHandle(spawned.process);
  return ValueInt(static_cast<int32_t>(code));
}

inline Obj HandleRunAction(const Obj& args) {
  std::string instance_id, program, raw_args;
  bool wait_for_exit = false;
  std::optional<std::string> cwd;
  std::optional<bool> use_cmd;
  std::string error;
  if (!ArgString(args, L"instanceId", instance_id, true, 128)) return Invalid("instanceId 必须是字符串。");
  if (!ArgString(args, L"program", program, true, 32768)) return Invalid("program 必须是字符串。");
  if (!ArgString(args, L"args", raw_args, true, 1024 * 1024)) return Invalid("args 必须是字符串。");
  if (!ArgBool(args, L"waitForExit", wait_for_exit)) return Invalid("waitForExit 必须是布尔值。");
  if (!ArgOptString(args, L"cwd", cwd, error)) return Invalid(error);
  if (!ArgOptBool(args, L"useCmd", use_cmd, error)) return Invalid(error);
  std::vector<std::wstring> parsed_args;
  if (!raw_args.empty()) {
    if (!SplitShellWords(raw_args, parsed_args, error)) return HostFail(error);
  }
  const bool cmd_mode = use_cmd.value_or(false);
  std::wstring app = cmd_mode ? SystemTool(L"cmd.exe") : Wide(program);
  std::vector<std::wstring> spawn_args;
  DWORD flags = 0;
  if (cmd_mode) {
    spawn_args.push_back(L"/c");
    spawn_args.push_back(Wide(program));
    for (auto& item : parsed_args) spawn_args.push_back(item);
    flags = CREATE_NO_WINDOW;
  } else {
    spawn_args = parsed_args;
  }
  path work_dir;
  bool has_cwd = false;
  if (cwd && !cwd->empty()) {
    work_dir = NarrowPath(*cwd);
    has_cwd = true;
  } else {
    const path parent = path(Wide(program)).parent_path();
    if (!parent.empty() && AnyExists(parent)) {
      work_dir = parent;
      has_cwd = true;
    }
  }
  if (wait_for_exit && GetPreActionStop(instance_id)) return HostFail("MXU_PRE_ACTION_CANCELLED");
  const auto spawned =
      SpawnProcess(app, spawn_args, has_cwd ? &work_dir : nullptr, flags);
  if (!spawned.started)
    return HostFail(std::string(wait_for_exit ? "Failed to run action: " : "Failed to spawn action: ") +
                    program + " - " + spawned.error);
  if (!wait_for_exit) {
    if (spawned.process) CloseHandle(spawned.process);
    return ValueInt(0);
  }
  bool cancelled = false;
  const bool finished = WaitWithStop(spawned.process, instance_id, cancelled);
  if (cancelled) {
    if (spawned.process) CloseHandle(spawned.process);
    return HostFail("MXU_PRE_ACTION_CANCELLED");
  }
  if (!finished) {
    if (spawned.process) CloseHandle(spawned.process);
    return HostFail("Failed to wait action: " + program + " - " + WinError(GetLastError()));
  }
  DWORD code = 0;
  GetExitCodeProcess(spawned.process, &code);
  CloseHandle(spawned.process);
  return ValueInt(static_cast<int32_t>(code));
}

inline std::wstring CanonicalComparePath(const std::wstring& input) {
  const path normalized = NormalizePath(path(input));
  HANDLE file = CreateFileW(normalized.c_str(), 0,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    wchar_t buffer[32768]{};
    const DWORD length =
        GetFinalPathNameByHandleW(file, buffer, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(file);
    if (length && length < 32768) {
      std::wstring text(buffer, length);
      if (text.rfind(L"\\\\?\\", 0) == 0) text.erase(0, 4);
      else if (text.rfind(L"\\\\?\\UNC\\", 0) == 0) text = L"\\\\" + text.substr(8);
      return LowerWide(text);
    }
  }
  return LowerWide(normalized.wstring());
}

inline Obj HandleIsProcessRunning(const Obj& args) {
  std::string program;
  if (!ArgString(args, L"program", program, true)) return Invalid("program 必须是字符串。");
  const std::wstring target_wide = Wide(program);
  const auto file_name = path(target_wide).filename().wstring();
  if (file_name.empty()) return ValueBool(false);
  const std::wstring target = CanonicalComparePath(target_wide);
  const std::wstring lower_name = LowerWide(file_name);
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return ValueBool(false);
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  bool running = false;
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (LowerWide(entry.szExeFile) != lower_name) continue;
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
      if (!process) continue;
      wchar_t buffer[32768]{};
      DWORD length = 32768;
      if (QueryFullProcessImageNameW(process, 0, buffer, &length)) {
        const std::wstring running_path(buffer, length);
        if (CanonicalComparePath(running_path) == target) running = true;
      }
      CloseHandle(process);
      if (running) break;
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return ValueBool(running);
}

inline Obj HandleGetProcessPathFromHwnd(const Obj& args) {
  int64_t raw = 0;
  if (!ArgI64(args, L"hwnd", raw) || raw < 0) return Invalid("hwnd 必须是非负整数。");
  const uintptr_t value = static_cast<uintptr_t>(static_cast<uint64_t>(raw));
  if (!value) return HostFail("Invalid window handle (null)");
  DWORD pid = 0;
  GetWindowThreadProcessId(reinterpret_cast<HWND>(value), &pid);
  if (!pid) return HostFail("PID is 0");
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return HostFail("OpenProcess failed: " + WinError(GetLastError()));
  wchar_t buffer[32768]{};
  DWORD length = 32768;
  const bool ok = QueryFullProcessImageNameW(process, 0, buffer, &length);
  const DWORD last = GetLastError();
  CloseHandle(process);
  if (!ok) return HostFail("QueryFullProcessImageName failed: " + WinError(last));
  return ValueString(U8(std::wstring(buffer, length)));
}

inline Obj HandleRetryLoadMaaLibrary() {
  const path dir = ExeDir() / L"maafw";
  if (!AnyExists(dir)) return HostFail("MaaFramework directory not found");
  std::string version, error;
  if (!LoadFrameworkAt(dir, false, version, error)) return HostFail(error);
  {
    auto& state = Shared();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.libDir = dir.wstring();
  }
  return ValueString(version);
}

inline Obj HandleCheckVcredistMissing() {
  auto& state = Shared();
  int expected = 0;
  if (state.vcredistCheck.compare_exchange_strong(expected, -1)) {
    const bool missing = FileExists(ExeDir() / L"maafw" / L"MaaFramework.dll") &&
                         GetModuleHandleW(L"MaaFramework.dll") == nullptr;
    return ValueBool(missing);
  }
  return ValueBool(false);
}

inline Obj HandleAutostartEnable() {
  const auto info = LoadInterfaceInfo();
  const std::string task = AutostartTaskName(&info);
  const std::string error = CreateSchtaskAutostart(task);
  if (!error.empty()) return HostFail(error);
  RemoveLegacyRegistryAutostart();
  return ValueNull();
}

inline Obj HandleAutostartDisable() {
  const auto info = LoadInterfaceInfo();
  DeleteSchtask(AutostartTaskName(&info));
  RemoveLegacyRegistryAutostart();
  return ValueNull();
}

inline Obj HandleAutostartIsEnabled() {
  const auto info = LoadInterfaceInfo();
  const std::wstring command = L"\"" + SystemTool(L"schtasks.exe") + L"\" /query /tn " +
                               QuoteArg(Wide(AutostartTaskName(&info)));
  const auto result = RunCapture(command, nullptr, true);
  const bool schtask = result.started && result.exit_code == 0;
  return ValueBool(schtask || LegacyRegistryAutostart());
}

inline Obj HandleGetSystemInfo() {
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll) {
    auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (fn) fn(&version);
  }
  if (!version.dwMajorVersion) {
    version.dwMajorVersion = 10;
    version.dwMinorVersion = 0;
    version.dwBuildNumber = 0;
  }
  Obj out;
  InsertStrUtf8(out, L"os", "windows");
  InsertStrUtf8(out, L"os_version", "Windows " + std::to_string(version.dwMajorVersion) + "." +
                                        std::to_string(version.dwMinorVersion) + "." +
                                        std::to_string(version.dwBuildNumber));
  InsertStrUtf8(out, L"arch", "x86_64");
  InsertStrUtf8(out, L"tauri_version", "2.9.5");
  return Value(out);
}

inline Obj HandleGetLocalLanIp() {
  SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock == INVALID_SOCKET) return ValueNull();
  sockaddr_in target{};
  target.sin_family = AF_INET;
  target.sin_port = htons(80);
  inet_pton(AF_INET, "223.5.5.5", &target.sin_addr);
  if (connect(sock, reinterpret_cast<sockaddr*>(&target), sizeof(target)) != 0) {
    closesocket(sock);
    return ValueNull();
  }
  sockaddr_in local{};
  int length = sizeof(local);
  char text[INET_ADDRSTRLEN]{};
  bool ok = getsockname(sock, reinterpret_cast<sockaddr*>(&local), &length) == 0 &&
            inet_ntop(AF_INET, &local.sin_addr, text, sizeof(text)) != nullptr;
  closesocket(sock);
  return ok ? ValueString(text) : ValueNull();
}

inline Obj HandleGetWebview2Dir() {
  wchar_t buffer[32768]{};
  const DWORD length = GetEnvironmentVariableW(L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", buffer, 32768);
  Obj out;
  if (length && length < 32768) {
    InsertStrUtf8(out, L"path", U8(std::wstring(buffer, length)));
    InsertBool(out, L"system", false);
  } else {
    InsertStrUtf8(out, L"path", "");
    InsertBool(out, L"system", true);
  }
  return Value(out);
}

// ---------------------------------------------------------------------------
// 托盘、通知与配置恢复
// ---------------------------------------------------------------------------

inline Obj HandleSetMinimizeToTray(const Obj& args) {
  bool enabled = false;
  if (!ArgBool(args, L"enabled", enabled)) return Invalid("enabled 必须是布尔值。");
  auto& state = Shared();
  state.minimizeExplicit.store(true);
  state.minimizeToTray.store(enabled);
  if (enabled) EnsureMainWindowSubclass();
  return ValueNull();
}

inline Obj HandleGetMinimizeToTray() {
  auto& state = Shared();
  if (state.minimizeExplicit.load()) return ValueBool(state.minimizeToTray.load());
  Obj config;
  std::string error;
  if (FetchConfigObject(config, error)) {
    Obj settings;
    bool enabled = false;
    if (TryGetObject(config, L"settings", settings) &&
        TryGetBool(settings, L"minimizeToTray", enabled))
      return ValueBool(enabled);
  }
  return ValueBool(false);
}

inline Obj HandleUpdateTrayIcon(const Obj& args) {
  std::string icon_path;
  if (!ArgString(args, L"iconPath", icon_path, true, 4096))
    return Invalid("iconPath 必须是字符串。");
  if (icon_path.find("..") != std::string::npos)
    return HostFail("Invalid icon path: path traversal not allowed");
  const path exe_dir = NormalizePath(ExeDir());
  const path full = NormalizePath(exe_dir / Wide(icon_path));
  if (!PathStartsWith(full, exe_dir))
    return HostFail("Invalid icon path: must be within application directory");
  if (!FileExists(full)) return HostFail("Failed to resolve icon path: 文件不存在");
  std::string error;
  HICON icon = IconFromFile(full, error);
  if (!icon) return HostFail(error);
  HWND tray = FindTrayWindow();
  if (!tray) {
    DestroyIcon(icon);
    return HostFail("Tray icon not initialized");
  }
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.trayMutex);
  if (!IsTrayModifyOk(tray, NIF_ICON, icon, nullptr)) {
    const std::string message = "Failed to set tray icon: " + WinError(GetLastError());
    DestroyIcon(icon);
    return HostFail(message);
  }
  if (state.trayIcon && state.trayIcon != icon) DestroyIcon(state.trayIcon);
  state.trayIcon = icon;
  return ValueNull();
}

inline Obj HandleUpdateTrayTooltip(const Obj& args) {
  std::string tooltip;
  if (!ArgString(args, L"tooltip", tooltip, true, 4096))
    return Invalid("tooltip 必须是字符串。");
  HWND tray = FindTrayWindow();
  if (!tray) return HostFail("Tray icon not initialized");
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.trayMutex);
  const std::wstring tip = Wide(tooltip);
  if (!IsTrayModifyOk(tray, NIF_TIP, nullptr, tip.c_str()))
    return HostFail("Failed to set tray tooltip: " + WinError(GetLastError()));
  return ValueNull();
}

inline Obj HandleTakeConfigRecoveryNotice() {
  // 宿主在启动时已把恢复通知交给前端 WebView；注入桥无法读取已被取走的内存标记。
  return ValueNull();
}

inline Obj HandleSendSystemNotification(const Obj& args) {
  std::string title, body;
  if (!ArgString(args, L"title", title, true, 65536))
    return Invalid("title 必须是字符串。");
  if (!ArgString(args, L"body", body, true, 65536)) return Invalid("body 必须是字符串。");
  return ShowToastNotification(title, body);
}

// ---------------------------------------------------------------------------
// 遥测桥侧状态（不改变宿主内部 Sentry 客户端）
// ---------------------------------------------------------------------------

inline Obj HandleTelemetryInit(const Obj& args) {
  Obj config;
  if (!TryGetObject(args, L"config", config)) return Invalid("config 必须是对象。");
  bool enabled = false;
  std::wstring dsn;
  TryGetBool(config, L"enabled", enabled);
  TryGetString(config, L"dsn", dsn);
  auto& state = Shared();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.telemetryConfig = ToUtf8(config.Stringify());
  state.telemetryEnabled.store(enabled && !TrimAscii(ToUtf8(dsn)).empty());
  return ValueNull();
}

inline Obj HandleTelemetrySetEnabled(const Obj& args) {
  bool enabled = false;
  if (!ArgBool(args, L"enabled", enabled)) return Invalid("enabled 必须是布尔值。");
  Shared().telemetryEnabled.store(enabled);
  return ValueNull();
}
