// 本体声明只供发现；生产执行使用已核对的业务契约。
#pragma once
#include "../bridge/maaend_bridge_core.h"
#include "generated/native_commands.hpp"

namespace maaend::native {
struct Host {
  bool connected = false;
  std::string version = kMaaNativeVersion;
  json::JsonArray methods = json::JsonArray::Parse(ToH(kMaaNativeCommands));
};
inline Host Fetch(BridgeContext&) { return {}; }
inline json::JsonObject Invoke(BridgeContext&, const Host&, const std::wstring&,
                               const json::JsonObject&) {
  auto result = MakeError("business_contract_required", "该本体成员仅供发现，请使用对应业务接口。");
  InsertStrUtf8(result, L"submissionStatus", "notSubmitted");
  return result;
}
}  // namespace maaend::native
