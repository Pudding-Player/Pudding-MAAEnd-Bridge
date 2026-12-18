// maaend_bridge.dll - 注入宿主进程后的入口。
//
// 与 BGI/ZZZ 注入桥相同：注入器只做一次 CreateRemoteThread(LoadLibraryW)，
// DllMain 只禁用线程通知并拉起控制面 worker；本模块不导出任何供远程线程调用
// 的函数。worker 在加载器锁释放后运行，pin 本模块并建立仅当前用户可访问的
// 命名管道控制面，接收注入器的 START/STOP 配置并回执真实启动结果。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sddl.h>

#include "control_ipc.hpp"
#include "runtime_policy.hpp"
#include "runtime_server.hpp"

#include <string>

#pragma comment(lib, "advapi32.lib")

namespace {

bool BuildCurrentUserSecurity(SECURITY_ATTRIBUTES& attributes,
                              PSECURITY_DESCRIPTOR& descriptor) {
  HANDLE token = nullptr;
  if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  DWORD needed = 0;
  ::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
  if (needed == 0) {
    ::CloseHandle(token);
    return false;
  }
  std::string buffer(needed, '\0');
  const BOOL got = ::GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed);
  ::CloseHandle(token);
  if (!got) return false;
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  LPWSTR sid_text = nullptr;
  if (!::ConvertSidToStringSidW(user->User.Sid, &sid_text) || !sid_text) return false;
  const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid_text + L")";
  ::LocalFree(sid_text);
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
    return false;
  }
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  return true;
}

void HandlePipeClient(HANDLE pipe) {
  maaend::control::Request request{};
  DWORD read_bytes = 0;
  if (!::ReadFile(pipe, &request, sizeof(request), &read_bytes, nullptr) ||
      read_bytes != sizeof(request) ||
      request.magic != maaend::control::kMagicRequest ||
      request.abiVersion != maaend::control::kAbiVersion ||
      request.reserved != 0 ||
      (request.command != maaend::control::kCommandStart &&
       request.command != maaend::control::kCommandStop)) {
    return;
  }
  unsigned result = maaend::runtime_policy::kResultInvalidRequest;
  if (request.command == maaend::control::kCommandStart) {
    const size_t length =
        strnlen(request.token, maaend::control::kTokenMax);
    const std::string token(request.token, length);
    result = static_cast<unsigned>(maaend::runtime_server::StartRuntimeBridge(
        request.port, token, request.upstreamPort));
  } else {
    result = static_cast<unsigned>(maaend::runtime_server::StopRuntimeBridge());
  }
  SecureZeroMemory(request.token, sizeof(request.token));
  maaend::control::Reply reply{};
  reply.magic = maaend::control::kMagicReply;
  reply.abiVersion = maaend::control::kAbiVersion;
  reply.result = result;
  DWORD written = 0;
  ::WriteFile(pipe, &reply, sizeof(reply), &written, nullptr);
  ::FlushFileBuffers(pipe);
}

DWORD WINAPI ControlWorker(LPVOID) {
  try {
    HMODULE self = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN |
                             GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                         reinterpret_cast<LPCWSTR>(&ControlWorker), &self);
    SECURITY_ATTRIBUTES attributes{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!BuildCurrentUserSecurity(attributes, descriptor)) return 0;
    const std::wstring pipe_name =
        maaend::control::PipeName(::GetCurrentProcessId());
    for (;;) {
      HANDLE pipe = ::CreateNamedPipeW(
          pipe_name.c_str(),
          PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
          PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
          1, sizeof(maaend::control::Request), sizeof(maaend::control::Reply), 0,
          &attributes);
      if (pipe == INVALID_HANDLE_VALUE) break;
      if (::ConnectNamedPipe(pipe, nullptr) || ::GetLastError() == ERROR_PIPE_CONNECTED) {
        try {
          HandlePipeClient(pipe);
        } catch (...) {
        }
      }
      ::DisconnectNamedPipe(pipe);
      ::CloseHandle(pipe);
    }
    if (descriptor) ::LocalFree(descriptor);
  } catch (...) {
  }
  return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    ::DisableThreadLibraryCalls(module);
    HANDLE thread = ::CreateThread(nullptr, 0, ControlWorker, nullptr, 0, nullptr);
    if (thread) ::CloseHandle(thread);
  }
  return TRUE;
}
