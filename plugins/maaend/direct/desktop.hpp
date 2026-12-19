// 只由连接控制入口调用，状态查询与重连不会启动软件。
#pragma once
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")

namespace maaend::direct {
inline bool DesktopRunning() {
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return true;
  PROCESSENTRY32W item{};
  item.dwSize = sizeof(item);
  bool found = false;
  for (BOOL more = Process32FirstW(snapshot, &item); more; more = Process32NextW(snapshot, &item)) {
    if (!_wcsicmp(item.szExeFile, L"MaaEnd.exe") || !_wcsicmp(item.szExeFile, L"mxu.exe")) {
      found = true;
      break;
    }
  }
  CloseHandle(snapshot);
  return found;
}

inline std::filesystem::path DesktopProgram() {
  namespace fs = std::filesystem;
  std::vector<fs::path> folders;
  const auto data = runtime::DataDirectory();
  if (data.empty()) return {};
  const auto location = data / L"host-directory.txt";
  if (fs::is_regular_file(location)) {
    std::ifstream input(location, std::ios::binary);
    std::string line;
    std::getline(input, line);
    if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    folders.emplace_back(ToW(line));
  } else {
    for (wchar_t drive = L'C'; drive <= L'Z'; ++drive) {
      const fs::path root(std::wstring(1, drive) + L":\\");
      if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
      for (const auto* child : {L"Program Files\\MaaEnd", L"MaaEnd", L"Games\\MaaEnd", L"tools\\MaaEnd"})
        folders.push_back(root / child);
    }
  }
  for (const auto& folder : folders) {
    if (!folder.is_absolute() || folder.root_name().wstring().size() != 2 ||
        GetDriveTypeW(folder.root_path().c_str()) != DRIVE_FIXED) continue;
    std::error_code ec;
    const auto exe = folder / L"MaaEnd.exe";
    if (!fs::is_regular_file(exe, ec) || !fs::is_regular_file(folder / L"interface.json", ec) ||
        !fs::is_regular_file(folder / L"maafw" / L"MaaFramework.dll", ec)) continue;
    bool valid = true;
    for (auto p = exe; p != p.root_path(); p = p.parent_path()) {
      if (GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) {
        valid = false;
        break;
      }
    }
    if (valid) return exe;
  }
  return {};
}

// MXU 的托盘入口也会执行自动任务。只在能确认未指定启动实例时使用，
// 不改变用户的启动计划，也不在后台启动失败时改开前台。
inline bool CanStartInTray(const std::filesystem::path& directory) {
  const auto path = directory / L"config" / L"mxu-MaaEnd.json";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) ||
      std::filesystem::file_size(path, ec) > 16 * 1024 * 1024 || ec) return false;
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return false;
  std::string text((std::istreambuf_iterator<char>(stream)), {});
  if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
  Obj config, settings;
  if (!ParseJsonObject(text, config) || !TryGetObject(config, L"settings", settings)) return false;
  auto target = settings.TryLookup(L"autoStartInstanceId");
  return !target || target.ValueType() == mcp::Type::Null ||
         (target.ValueType() == mcp::Type::String && target.GetString().empty());
}

inline Obj ConnectDesktop(BridgeContext& ctx, const Obj& args) {
  const auto preferred = ctx.options->upstream_port;
  auto port = runtime::DiscoverUpstreamPort(preferred, true);
  bool launched = false;
  if (!port) {
    if (!DesktopRunning()) {
      if (!args.GetNamedBoolean(L"startIfNotRunning", false))
        return MakeError("not_running", "MaaEnd 尚未启动。请打开软件，或在连接设置中开启「软件未运行时启动」。");
      const auto exe = DesktopProgram();
      if (exe.empty()) return MakeError("not_installed", "未找到 MaaEnd 的安装目录，请先打开 MaaEnd 再连接。");
      const bool silent = args.GetNamedBoolean(L"launchSilently", false);
      if (silent && !CanStartInTray(exe.parent_path()))
        return MakeError("startup_tasks", "请检查 MaaEnd 的自动执行设置。为避免启动任务，本次没有打开软件。");
      const auto* mode = silent ? L"--autostart" : L"--skip-startup-tasks";
      if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(), mode,
          exe.parent_path().c_str(), silent ? SW_HIDE : SW_SHOWNORMAL)) <= 32)
        return MakeError("start_failed", "无法打开 MaaEnd，请检查安装位置和运行权限。");
      submission_possible = true;
      launched = true;
    }
    const auto deadline = GetTickCount64() + (launched ? 30000 : 6000);
    do {
      Sleep(400);
      port = runtime::DiscoverUpstreamPort(preferred, true);
    } while (!port && GetTickCount64() < deadline);
    if (!port) return MakeError("service_not_ready", DesktopRunning()
        ? "MaaEnd 已打开，本机 Web 服务未就绪。请确认已开启 Web 服务，且只运行了一个实例。"
        : "MaaEnd 启动后已退出，请检查软件能否单独打开。");
  }
  // 启动时服务可能顺延端口。握手和状态读取必须使用同一个真实地址。
  auto options = *ctx.options;
  options.upstream_port = port;
  WinHttpTransport transport(options);
  BridgeContext current{&transport, &options};
  auto attached = runtime::Connect(current);
  if (attached.HasKey(L"error")) return attached;
  auto result = Connection(current);
  InsertBool(result, L"launched", launched);
  return result;
}
}  // namespace maaend::direct
