// Pudding 本机模式。只使用父进程传入的标准流，业务操作仍走正式桥的固定契约。
#include "catalog.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <limits>

namespace {
namespace mcp = pudding::mcp;
using Obj = maaend::json::JsonObject;

mcp::HttpReply HandleLine(maaend::BridgeContext& ctx, const std::string& line) {
  maaend::submission_possible = false;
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
          !maaend::direct::KnownKeys(args, name == "api.invoke" ? maaend::direct::InvokeSchema() : Obj::Parse(tool.schema))) {
        return mcp::Error(id, 200, -32602, "请检查工具的输入参数");
      }
      const auto result = maaend::SubmissionResult(maaend::direct::Invoke(ctx, name, args));
      return mcp::Result(id, mcp::ToolResult({200, maaend::SerializeResponse(result)}));
    }
    for (const auto& value : maaend::json::JsonArray::Parse(maaend::ToH(pudding::disclosure::kMcpBindings))) {
      const auto tool = value.GetObject().GetNamedObject(L"tool");
      if (name != mcp::Text(tool, L"name")) continue;
      Obj args;
      if ((params.HasKey(L"arguments") && !maaend::TryGetObject(params, L"arguments", args)) ||
          !maaend::direct::KnownKeys(args, tool.GetNamedObject(L"inputSchema"))) {
        return mcp::Error(id, 200, -32602, "请检查工具的输入参数");
      }
      break;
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
        tool.Insert(L"inputSchema", std::string_view(extra.name) == "api.invoke" ? maaend::direct::InvokeSchema() : Obj::Parse(extra.schema));
        tools.Append(tool);
      }
      reply.body = maaend::Stringify(envelope);
    }
  }
  return reply;
}
}  // namespace

int main(int argc, char**) {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  if (argc != 1) return 2;
  maaend::BridgeOptions options;
  // 与插件安装器提供的配置一致；只改变固定回环端口，不接受 URL。
  std::wstring directory(32768, L'\0');
  const auto directorySize = GetEnvironmentVariableW(L"PUDDING_PLUGIN_DATA_DIR", directory.data(), static_cast<DWORD>(directory.size()));
  if (directorySize >= directory.size()) return 2;
  if (directorySize) {
    directory.resize(directorySize);
    const auto config = std::filesystem::path(directory) / L"bridge.config.json";
    if (std::filesystem::exists(config)) {
      if (std::filesystem::file_size(config) > 16384) return 2;
      std::ifstream file(config, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(file)), {});
      Obj value;
      if (text.size() > 16384 || !maaend::ParseJsonObject(text, value)) return 2;
      const auto port = value.GetNamedNumber(L"upstreamPort", 12701);
      if (!(port >= 1 && port <= 65535) || port != static_cast<int>(port)) return 2;
      options.upstream_port = static_cast<int>(port);
    }
  }
  maaend::BridgeContext ctx{nullptr, &options};
  std::vector<char> buffer(maaend::kMaxInboundBody + 2);
  while (true) {
    std::cin.getline(buffer.data(), buffer.size());
    if (!std::cin && !std::cin.eof()) {
      std::cin.clear();
      std::cin.ignore((std::numeric_limits<std::streamsize>::max)(), '\n');
      std::cout << mcp::Error(nullptr, 200, -32600, "请求过大").body << std::endl;
      continue;
    }
    if (!std::cin && std::cin.gcount() == 0) break;
    try {
      options.upstream_port = maaend::direct::runtime::DiscoverUpstreamPort(options.upstream_port);
      maaend::WinHttpTransport transport(options);
      ctx.transport = &transport;
      const auto reply = HandleLine(ctx, buffer.data());
      if (!reply.body.empty()) std::cout << reply.body << std::endl;
    } catch (...) {
      std::cout << mcp::Error(nullptr, 500, -32603, "MaaEnd 响应处理失败").body << std::endl;
    }
    if (!std::cout) return 1;
  }
  return std::cin.eof() ? 0 : 2;
}
