// 注入式本体桥共享策略常量。提供者与宿主内 DLL 使用同一份编译输入，
// 状态接口会返回 policyRevision 供提供者判断宿主内载入的是否为当前版本。
#pragma once

namespace maaend::runtime_policy {

inline constexpr const char* kPolicyRevision = "2026-12-18.2";
inline constexpr const char* kBridgeVersion = "0.6.0-injected";
inline constexpr int kDefaultPort = 23121;
inline constexpr const char* kTokenEnv = "MAAEND_BRIDGE_TOKEN";
inline constexpr const wchar_t* kPipePrefix = L"\\\\.\\pipe\\Pudding.MaaEndBridge.";
inline constexpr const wchar_t* kDllName = L"maaend_bridge.dll";
inline constexpr const wchar_t* kInjectorName = L"maaend_injector.exe";

// 注入器与控制面的真实结果码。
inline constexpr unsigned kResultOk = 0;
inline constexpr unsigned kResultInvalidRequest = 10;
inline constexpr unsigned kResultInvalidToken = 11;
inline constexpr unsigned kResultInvalidPort = 12;
inline constexpr unsigned kResultStartFailed = 30;
inline constexpr unsigned kResultStopFailed = 31;

// 注入器进程退出码。
inline constexpr int kExitOk = 0;
inline constexpr int kExitInvalidArgument = 101;
inline constexpr int kExitInvalidToken = 102;
inline constexpr int kExitInvalidPort = 103;
inline constexpr int kExitTargetNotFound = 110;
inline constexpr int kExitMultipleTargets = 111;
inline constexpr int kExitTargetRejected = 112;
inline constexpr int kExitAccessDenied = 113;
inline constexpr int kExitRemoteWriteFailed = 120;
inline constexpr int kExitRemoteThreadFailed = 121;
inline constexpr int kExitBridgeConflict = 122;
inline constexpr int kExitLoadLibraryFailed = 123;
inline constexpr int kExitInjectTimeout = 130;
inline constexpr int kExitControlUnavailable = 131;
inline constexpr int kExitControlRejected = 132;
inline constexpr int kExitStatusProbeFailed = 133;

}  // namespace maaend::runtime_policy
