// maaend_injector.exe - 把 maaend_bridge.dll 映射进正在运行的 MaaEnd 宿主进程。
//
// 只附着、不启动或重启软件。注入链路与 BGI/ZZZ 注入器一致：只有一次
// CreateRemoteThread，且只指向系统 LoadLibraryW；等待远程线程退出后才释放
// 远程路径内存。真正的工作由 DLL 的 DllMain worker 与控制面命名管道完成，
// 注入器核对命名管道的服务器进程号等于显式目标后下发端口与随机令牌。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <tlhelp32.h>

#include "bridge_http_client.hpp"
#include "control_ipc.hpp"
#include "runtime_policy.hpp"

#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace {

constexpr DWORD kAccess = PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                          PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_OPERATION |
                          PROCESS_VM_WRITE | PROCESS_VM_READ;

void Say(const std::wstring& message) {
  std::fwprintf(stdout, L"%ls\n", message.c_str());
  std::fflush(stdout);
}

void Fail(const std::wstring& message) {
  std::fwprintf(stderr, L"%ls\n", message.c_str());
  std::fflush(stderr);
}

std::wstring DirectoryOf(const std::wstring& path) {
  const auto slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring BaseName(const std::wstring& path) {
  const auto slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::string Utf8Of(const std::wstring& text) {
  if (text.empty()) return {};
  const int count = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0,
                                          nullptr, nullptr);
  if (count <= 0) return {};
  std::string out(static_cast<size_t>(count), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), count, nullptr,
                        nullptr);
  return out;
}

bool IsAllowedHostName(const std::wstring& path) {
  std::wstring name = BaseName(path);
  for (auto& c : name) c = (wchar_t)towlower(c);
  return name == L"maaend.exe" || name == L"mxu.exe";
}

std::wstring ProcessImage(HANDLE process) {
  wchar_t buffer[32768]{};
  DWORD length = 32768;
  if (!::QueryFullProcessImageNameW(process, 0, buffer, &length)) return {};
  return std::wstring(buffer, length);
}

bool IsTargetArchitecture(HANDLE process) {
  USHORT process_machine = 0, native_machine = 0;
  if (!::IsWow64Process2(process, &process_machine, &native_machine)) return false;
  return process_machine == IMAGE_FILE_MACHINE_UNKNOWN &&
         native_machine == IMAGE_FILE_MACHINE_AMD64;
}

bool TokenFromEnvironment(std::string& token) {
  wchar_t buffer[512]{};
  const DWORD length = ::GetEnvironmentVariableW(
      maaend::http_client::WidenUtf8(maaend::runtime_policy::kTokenEnv).c_str(), buffer, 512);
  if (length == 0 || length >= 512) return false;
  token = Utf8Of(std::wstring(buffer, length));
  if (token.size() < 16 || token.size() >= maaend::control::kTokenMax) return false;
  for (unsigned char c : token)
    if (c < 33 || c > 126) return false;
  return true;
}

struct ModuleScan {
  bool bridge_loaded = false;
  bool bridge_conflict = false;
};

bool ScanModules(DWORD pid, const std::wstring& bridge_path, ModuleScan& out) {
  HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if (snapshot == INVALID_HANDLE_VALUE) return false;
  MODULEENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (::Module32FirstW(snapshot, &entry)) {
    do {
      const std::wstring name = BaseName(entry.szExePath);
      std::wstring lower = name;
      for (auto& c : lower) c = (wchar_t)towlower(c);
      if (lower != L"maaend_bridge.dll") continue;
      if (_wcsicmp(entry.szExePath, bridge_path.c_str()) == 0) {
        out.bridge_loaded = true;
      } else {
        out.bridge_conflict = true;
      }
    } while (::Module32NextW(snapshot, &entry));
  }
  ::CloseHandle(snapshot);
  return true;
}

bool ConnectControlPipe(DWORD pid, HANDLE& pipe, std::wstring& error) {
  const std::wstring pipe_name = maaend::control::PipeName(pid);
  const ULONGLONG deadline = ::GetTickCount64() + 15000;
  for (;;) {
    pipe = ::CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING, 0, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) break;
    const DWORD last = ::GetLastError();
    if (::GetTickCount64() >= deadline) {
      error = L"无法连接宿主内的桥控制面（错误 " + std::to_wstring(last) + L"）。";
      return false;
    }
    if (last == ERROR_PIPE_BUSY) {
      ::WaitNamedPipeW(pipe_name.c_str(), 200);
    } else {
      ::Sleep(100);
    }
  }
  ULONG server_pid = 0;
  if (!::GetNamedPipeServerProcessId(pipe, &server_pid) || server_pid != pid) {
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
    error = L"控制面的服务器进程核对失败，拒绝发送配置。";
    return false;
  }
  return true;
}

bool ProbeStatus(DWORD pid, int port, const std::string& token, std::wstring& error) {
  const auto reply = maaend::http_client::PostJson(port, "/status", "{}", token, 10000, 1024 * 1024);
  if (reply.network_error || reply.status != 200) {
    error = L"注入桥状态接口不可用（" + std::to_wstring(reply.status) + L" " +
            std::wstring(reply.reason.begin(), reply.reason.end()) + L"）。";
    return false;
  }
  const std::string pid_pattern = "\"hostPid\":" + std::to_string(pid);
  if (reply.body.find("\"ok\":true") == std::string::npos ||
      reply.body.find(pid_pattern) == std::string::npos) {
    error = L"注入桥状态接口没有返回目标进程的确认信息。";
    return false;
  }
  return true;
}

bool ParseNumber(const wchar_t* text, unsigned long& out) {
  if (!text || !*text) return false;
  wchar_t* end = nullptr;
  const unsigned long value = ::wcstoul(text, &end, 10);
  if (!end || *end != L'\0' || value == 0) return false;
  out = value;
  return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  DWORD requested_pid = 0;
  unsigned long port = static_cast<unsigned long>(maaend::runtime_policy::kDefaultPort);
  unsigned long upstream_port = 12701;
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    if (arg == L"--pid") {
      unsigned long value = 0;
      if (i + 1 >= argc || !ParseNumber(argv[++i], value) || value > 0xFFFFFFFFUL) {
        Fail(L"--pid 需要有效的进程号。");
        return maaend::runtime_policy::kExitInvalidArgument;
      }
      requested_pid = static_cast<DWORD>(value);
    } else if (arg == L"--port") {
      unsigned long value = 0;
      if (i + 1 >= argc || !ParseNumber(argv[++i], value) || value > 65535) {
        Fail(L"--port 需要 1 到 65535 的端口。");
        return maaend::runtime_policy::kExitInvalidPort;
      }
      port = value;
    } else if (arg == L"--upstream") {
      unsigned long value = 0;
      if (i + 1 >= argc || !ParseNumber(argv[++i], value) || value > 65535) {
        Fail(L"--upstream 需要 1 到 65535 的端口。");
        return maaend::runtime_policy::kExitInvalidPort;
      }
      upstream_port = value;
    } else {
      Fail(L"未知参数：" + arg);
      return maaend::runtime_policy::kExitInvalidArgument;
    }
  }
  std::string token;
  if (!TokenFromEnvironment(token)) {
    Fail(L"环境变量 " + maaend::http_client::WidenUtf8(maaend::runtime_policy::kTokenEnv) +
         L" 未设置或不是至少 16 位的可见 ASCII 令牌。");
    return maaend::runtime_policy::kExitInvalidToken;
  }

  wchar_t self_path_buffer[32768]{};
  const DWORD self_length = ::GetModuleFileNameW(nullptr, self_path_buffer, 32768);
  if (!self_length) {
    Fail(L"无法定位注入器路径。");
    return maaend::runtime_policy::kExitInvalidArgument;
  }
  const std::wstring self_path(self_path_buffer, self_length);
  const std::wstring bridge_path = DirectoryOf(self_path) + L"\\" + maaend::runtime_policy::kDllName;
  const DWORD attributes = ::GetFileAttributesW(bridge_path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
    Fail(L"注入器同目录缺少 " + std::wstring(maaend::runtime_policy::kDllName) + L"。");
    return maaend::runtime_policy::kExitBridgeConflict;
  }

  // 选择显式目标，未指定时只接受唯一的 MaaEnd/mxu 宿主进程。
  DWORD pid = requested_pid;
  HANDLE process = nullptr;
  if (pid) {
    process = ::OpenProcess(kAccess, FALSE, pid);
    if (!process) {
      const DWORD error = ::GetLastError();
      Fail(error == ERROR_ACCESS_DENIED
               ? L"无法以当前权限写入目标进程；请让注入器与 MaaEnd 使用相同运行权限。"
               : L"无法打开目标进程。");
      return error == ERROR_ACCESS_DENIED ? maaend::runtime_policy::kExitAccessDenied
                                          : maaend::runtime_policy::kExitTargetNotFound;
    }
    if (!IsAllowedHostName(ProcessImage(process)) || !IsTargetArchitecture(process)) {
      ::CloseHandle(process);
      Fail(L"目标进程不是 x64 的 MaaEnd.exe 或 mxu.exe。");
      return maaend::runtime_policy::kExitTargetRejected;
    }
  } else {
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
      Fail(L"无法枚举进程。");
      return maaend::runtime_policy::kExitTargetNotFound;
    }
    std::vector<DWORD> candidates;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (::Process32FirstW(snapshot, &entry)) {
      do {
        if (_wcsicmp(entry.szExeFile, L"MaaEnd.exe") != 0 &&
            _wcsicmp(entry.szExeFile, L"mxu.exe") != 0)
          continue;
        HANDLE candidate = ::OpenProcess(kAccess, FALSE, entry.th32ProcessID);
        if (!candidate) continue;
        if (IsTargetArchitecture(candidate)) candidates.push_back(entry.th32ProcessID);
        ::CloseHandle(candidate);
      } while (::Process32NextW(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    if (candidates.empty()) {
      Fail(L"没有找到可注入的 MaaEnd 宿主进程，或当前权限不足。");
      return maaend::runtime_policy::kExitTargetNotFound;
    }
    if (candidates.size() > 1) {
      Fail(L"找到多个 MaaEnd 宿主进程，请用 --pid 明确选择。");
      return maaend::runtime_policy::kExitMultipleTargets;
    }
    pid = candidates.front();
    process = ::OpenProcess(kAccess, FALSE, pid);
    if (!process) {
      Fail(L"无法打开目标进程。");
      return maaend::runtime_policy::kExitAccessDenied;
    }
  }

  ModuleScan scan;
  if (!ScanModules(pid, bridge_path, scan)) {
    ::CloseHandle(process);
    Fail(L"无法枚举目标进程模块。");
    return maaend::runtime_policy::kExitBridgeConflict;
  }
  if (scan.bridge_conflict) {
    ::CloseHandle(process);
    Fail(L"目标进程已加载另一份 " + std::wstring(maaend::runtime_policy::kDllName) +
         L"；请重新打开 MaaEnd 后再连接。");
    return maaend::runtime_policy::kExitBridgeConflict;
  }
  if (!scan.bridge_loaded) {
    const SIZE_T bytes = (bridge_path.size() + 1) * sizeof(wchar_t);
    void* remote = ::VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
                                    PAGE_READWRITE);
    if (!remote ||
        !::WriteProcessMemory(process, remote, bridge_path.c_str(), bytes, nullptr)) {
      if (remote) ::VirtualFreeEx(process, remote, 0, MEM_RELEASE);
      ::CloseHandle(process);
      Fail(L"无法向目标进程写入桥路径。");
      return maaend::runtime_policy::kExitRemoteWriteFailed;
    }
    HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
    auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        ::GetProcAddress(kernel, "LoadLibraryW"));
    if (!load_library) {
      ::VirtualFreeEx(process, remote, 0, MEM_RELEASE);
      ::CloseHandle(process);
      Fail(L"无法解析系统 LoadLibraryW。");
      return maaend::runtime_policy::kExitRemoteThreadFailed;
    }
    HANDLE thread = ::CreateRemoteThread(process, nullptr, 0, load_library, remote, 0, nullptr);
    if (!thread) {
      ::VirtualFreeEx(process, remote, 0, MEM_RELEASE);
      ::CloseHandle(process);
      Fail(L"创建远程加载线程失败；请核对运行权限。");
      return maaend::runtime_policy::kExitRemoteThreadFailed;
    }
    const DWORD waited = ::WaitForSingleObject(thread, 30000);
    DWORD exit_code = 0;
    ::GetExitCodeThread(thread, &exit_code);
    ::CloseHandle(thread);
    if (waited == WAIT_TIMEOUT) {
      // 远程线程可能仍在使用路径内存，保留分配直到宿主退出，不强制终止。
      ::CloseHandle(process);
      Fail(L"等待桥模块加载超时，宿主内结果未确认；请重新核对连接状态。");
      return maaend::runtime_policy::kExitInjectTimeout;
    }
    ::VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    if (exit_code == 0) {
      ::CloseHandle(process);
      Fail(L"目标进程中的 LoadLibraryW 没有返回模块句柄。");
      return maaend::runtime_policy::kExitLoadLibraryFailed;
    }
  }

  std::wstring error;
  HANDLE pipe = INVALID_HANDLE_VALUE;
  if (!ConnectControlPipe(pid, pipe, error)) {
    ::CloseHandle(process);
    Fail(error);
    return maaend::runtime_policy::kExitControlUnavailable;
  }
  maaend::control::Request request{};
  request.magic = maaend::control::kMagicRequest;
  request.abiVersion = maaend::control::kAbiVersion;
  request.command = maaend::control::kCommandStart;
  request.port = static_cast<uint32_t>(port);
  request.upstreamPort = static_cast<uint32_t>(upstream_port);
  if (token.size() + 1 > sizeof(request.token)) {
    ::CloseHandle(pipe);
    ::CloseHandle(process);
    Fail(L"访问令牌过长。");
    return maaend::runtime_policy::kExitInvalidToken;
  }
  std::memcpy(request.token, token.data(), token.size());
  DWORD written = 0, read_bytes = 0;
  maaend::control::Reply reply{};
  const bool exchanged =
      ::WriteFile(pipe, &request, sizeof(request), &written, nullptr) &&
      written == sizeof(request) &&
      ::ReadFile(pipe, &reply, sizeof(reply), &read_bytes, nullptr) &&
      read_bytes == sizeof(reply) && reply.magic == maaend::control::kMagicReply &&
      reply.abiVersion == maaend::control::kAbiVersion;
  SecureZeroMemory(request.token, sizeof(request.token));
  ::CloseHandle(pipe);
  ::CloseHandle(process);
  if (!exchanged) {
    Fail(L"桥控制面没有返回有效回执。");
    return maaend::runtime_policy::kExitControlRejected;
  }
  if (reply.result != maaend::runtime_policy::kResultOk) {
    Fail(L"宿主内桥启动被拒绝（结果码 " + std::to_wstring(reply.result) + L"）。");
    return maaend::runtime_policy::kExitControlRejected;
  }
  if (!ProbeStatus(pid, static_cast<int>(port), token, error)) {
    Fail(error);
    return maaend::runtime_policy::kExitStatusProbeFailed;
  }
  Say(L"MaaEnd 注入桥已启动：pid=" + std::to_wstring(pid) + L" port=" +
      std::to_wstring(port));
  return maaend::runtime_policy::kExitOk;
}
