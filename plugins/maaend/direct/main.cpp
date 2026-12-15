// Pudding 本机模式。只使用父进程传入的标准流，业务操作仍走正式桥的固定契约。
#include "../bridge/winhttp_transport.h"
#include "../bridge/generated/mcp_http.hpp"

#include <iostream>

namespace {
namespace mcp = pudding::mcp;
using Obj = maaend::json::JsonObject;

Obj Connection(maaend::BridgeContext& ctx) {
  Obj result;
  const auto catalog = maaend::FetchCatalog(ctx);
  bool alive = false;
  if (catalog.ok) {
    maaend::HttpExchange heartbeat;
    heartbeat.method = "GET";
    heartbeat.path = "/api/heartbeat";
    const auto response = maaend::Upstream(ctx, heartbeat);
    Obj data;
    bool ok = false;
    alive = response.http_ok() && maaend::ParseJsonObject(response.body, data) &&
            maaend::TryGetBool(data, L"ok", ok) && ok;
    if (alive) {
      maaend::InsertStr(result, L"version", catalog.project_version);
      maaend::json::JsonArray tasks;
      if (maaend::TryGetArray(catalog.iface, L"task", tasks)) {
        maaend::InsertInt(result, L"taskCount", tasks.Size());
      }
    }
  }
  maaend::InsertBool(result, L"connected", alive);
  maaend::InsertStrUtf8(result, L"mode", "official-http");
  if (!alive) maaend::InsertStrUtf8(result, L"reason", "请启动 MaaEnd 并开启本机 Web 服务。");
  return result;
}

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
    if (name == "connection.status" || name == "connection.connect") {
      if (mcp::Text(request, L"jsonrpc") != "2.0" || !id ||
          (id.ValueType() != mcp::Type::Number && id.ValueType() != mcp::Type::String)) {
        return mcp::Error(nullptr, 400, -32600, "无效请求");
      }
      Obj args;
      if (params.HasKey(L"arguments") &&
          (!maaend::TryGetObject(params, L"arguments", args) || args.Size() != 0)) {
        return mcp::Error(id, 200, -32602, "连接状态不接受参数");
      }
      return mcp::Result(id, mcp::ToolResult({200, maaend::Stringify(Connection(ctx))}));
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
      for (const auto name : {"connection.status", "connection.connect"}) {
        Obj tool;
        mcp::Text(tool, L"name", name);
        mcp::Text(tool, L"description", "核对本机 MaaEnd 项目、版本与心跳。");
        tool.Insert(L"inputSchema", Obj::Parse(LR"({"type":"object","properties":{},"additionalProperties":false})"));
        tools.Append(tool);
      }
      reply.body = maaend::Stringify(envelope);
    }
  }
  return reply;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 1) return 2;
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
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
