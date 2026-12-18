// 注入器与宿主内桥 DLL 的本地命名管道控制协议。
// 管道只接受当前用户，连接后先核对服务器进程号等于显式目标进程。
#pragma once

#include "runtime_policy.hpp"

#include <cstdint>
#include <string>

namespace maaend::control {

inline constexpr uint32_t kMagicRequest = 0x4D414531;  // MAE1
inline constexpr uint32_t kMagicReply = 0x4D414532;    // MAE2
inline constexpr uint32_t kAbiVersion = 2;
inline constexpr uint32_t kCommandStart = 1;
inline constexpr uint32_t kCommandStop = 2;
inline constexpr size_t kTokenMax = 128;

struct Request {
  uint32_t magic = kMagicRequest;
  uint32_t abiVersion = kAbiVersion;
  uint32_t command = 0;
  uint32_t reserved = 0;
  uint32_t port = 0;
  uint32_t upstreamPort = 0;
  char token[kTokenMax] = {};
};

struct Reply {
  uint32_t magic = kMagicReply;
  uint32_t abiVersion = kAbiVersion;
  uint32_t result = 0;
  uint32_t reserved = 0;
};

inline std::wstring PipeName(uint32_t pid) {
  return std::wstring(runtime_policy::kPipePrefix) + std::to_wstring(pid);
}

}  // namespace maaend::control
