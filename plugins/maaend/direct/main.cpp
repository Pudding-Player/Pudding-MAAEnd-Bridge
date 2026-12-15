// Pudding 本机模式。只使用父进程传入的标准流，业务操作仍走正式桥的固定契约。
#include "catalog.hpp"

#include <iostream>

namespace {
namespace mcp = pudding::mcp;
using Obj = maaend::json::JsonObject;

mcp::HttpReply HandleLine(maaend::BridgeContext& ctx, const std::string& line) {
  Obj request;
  if (!maaend::ParseJsonObject(line, request)) {
    return mcp::Error(nullptr, 400, -32700, "无效请求");
  }
  const auto method = mcp::Text(request, L"method");
  const auto id = request.TryLookup(L"id");
  Obj params;
  if (method == "tools/call" && maaend::TryGetObject(request, L"params", params)) {
    const auto name = mcp::Text(params, L"name");
    for (const auto& tool : maaend::direct::kTools) {
      if (name != tool.name) continue;
      if (mcp::Text(request, L"jsonrpc") != "2.0" || !id ||
          (id.ValueType() != mcp::Type::Number && id.ValueType() != mcp::Type::String)) {
        return mcp::Error(nullptr, 400, -32600, "无效请求");
      }
      Obj args;
      if ((params.HasKey(L"arguments") && !maaend::TryGetObject(params, L"arguments", args)) ||
          !maaend::direct::KnownKeys(args, Obj::Parse(tool.schema))) {
        return mcp::Error(id, 200, -32602, "请检查工具的输入参数");
      }
      const auto result = maaend::direct::Invoke(ctx, name, args);
      return mcp::Result(id, mcp::ToolResult({200, maaend::SerializeResponse(result)}));
    }
  }
  auto reply = mcp::Handle(line, "", [&](const std::string& path, const std::string& body) {
    const auto args = Obj::Parse(winrt::to_hstring(body));
    return mcp::HttpReply{200, maaend::SerializeResponse(maaend::Dispatch(ctx, path, args))};
  });
  if (method == "tools/list" && reply.status == 200) {
    Obj envelope, result;
    maaend::json::JsonArray tools;
    if (maaend::ParseJsonObject(reply.body, envelope) &&
        maaend::TryGetObject(envelope, L"result", result) &&
        maaend::TryGetArray(result, L"tools", tools)) {
      for (const auto& extra : maaend::direct::kTools) {
        Obj tool;
        mcp::Text(tool, L"name", extra.name);
        mcp::Text(tool, L"description", extra.description);
        tool.Insert(L"inputSchema", Obj::Parse(extra.schema));
        tools.Append(tool);
      }
      reply.body = maaend::Stringify(envelope);
    }
  }
  return reply;
}
}  // namespace

int main(int argc, char** argv) {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  if(argc==2&&std::string(argv[1])=="--native-guard")return maaend::native_guard::Watch();
  if (argc != 1) return 2;
  maaend::native_guard::ResumeWatcher();
  maaend::BridgeOptions options;
  maaend::WinHttpTransport transport(options);
  maaend::BridgeContext ctx{&transport, &options};
  std::vector<char> buffer(maaend::kMaxInboundBody + 2);
  while (std::cin.getline(buffer.data(), buffer.size())) {
    try {
      const auto reply = HandleLine(ctx, buffer.data());
      if (!reply.body.empty()) std::cout << reply.body << std::endl;
    } catch (...) {
      std::cout << mcp::Error(nullptr, 500, -32603, "MaaEnd 响应处理失败").body << std::endl;
    }
    if (!std::cout) return 1;
  }
  return std::cin.eof() ? 0 : 2;
}
