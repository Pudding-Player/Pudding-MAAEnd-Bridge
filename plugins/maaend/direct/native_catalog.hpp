// 来自 MXU 命令注册表的签名与正式服务映射。请求地址只由固定操作和已验证的标识构成。
#pragma once
#include "../bridge/maaend_bridge_core.h"
#include "generated/native_commands.hpp"
#include <cmath>
#include <cstring>

namespace maaend::native {
using Obj = json::JsonObject;
using Arr = json::JsonArray;
using Val = json::JsonValue;

struct Host {
  std::string version = kMaaNativeVersion;
  Arr methods = Arr::Parse(ToH(kMaaNativeCommands));
};
inline Host Fetch(BridgeContext&) { return {}; }

inline Obj Result(const json::IJsonValue& value) {
  auto result = MakeOk();
  result.Insert(L"value", value);
  return result;
}

inline Obj BadReply() {
  return MakeError("invalid_host_response", "MaaEnd 未返回该命令所需的完整回执，不能推断结果。");
}

// 控制器缓存可能带有本机路径、配置和设备私有数据。与现有控制器预览保持相同字段范围。
inline Obj Devices(const Arr& items) {
  Arr visible;
  for (const auto& value : items) {
    if (visible.Size() == 50) break;
    if (value.ValueType() == json::JsonValueType::String) {
      Obj socket;
      InsertInt(socket, L"index", visible.Size());
      visible.Append(socket);
      continue;
    }
    if (value.ValueType() != json::JsonValueType::Object) return BadReply();
    auto device = value.GetObject();
    Obj item;
    for (const auto key : {L"handle", L"class_name", L"window_name", L"name", L"address", L"display_no",
        L"pipewire_node_id", L"screencap_methods", L"input_methods", L"device_name", L"model"})
      if (device.HasKey(key) && pudding::disclosure::SimpleJson(device.Lookup(key))) item.Insert(key,device.Lookup(key));
    visible.Append(item);
  }
  auto result = Result(visible);
  InsertInt(result, L"total", items.Size());
  InsertBool(result, L"truncated", items.Size() > visible.Size());
  return result;
}

inline Obj State(BridgeContext& ctx, const std::wstring& id, const Obj& args) {
  const auto state = FetchState(ctx);
  if (!state.ok) return state.error;
  if (id == L"native.maa_get_all_states") {
    Obj view;
    view.Insert(L"instances", state.instances);
    for (const auto key : {L"cached_adb_devices", L"cached_win32_windows", L"cached_wlroots_sockets", L"cached_gamescope_instances"}) {
      Arr items;
      if (TryGetArray(state.root, key, items)) view.Insert(key, Devices(items));
    }
    return Result(view);
  }
  if (id.starts_with(L"native.maa_get_cached_")) {
    const auto key = id.substr(std::wstring_view(L"native.maa_get_").size());
    Arr items;
    if (!TryGetArray(state.root, key, items)) return BadReply();
    return Devices(items);
  }
  const auto instanceId = ToUtf8(args.GetNamedString(L"instanceId", L""));
  Obj instance;
  if (!InstanceExists(state, instanceId, instance))
    return MakeError("unknown_instance", "目标实例尚未创建或已经释放。");
  if (id == L"native.maa_get_instance_state") return Result(instance);
  if (id == L"native.maa_get_task_status") {
    const auto number = args.GetNamedNumber(L"taskId", 0);
    if (!(number >= 1 && number <= 9007199254740991.0)) return MakeError("invalid_request", "请输入本次框架任务编号。");
    Obj run, mappings, statuses;
    std::wstring selected, status;
    if (!TryGetObject(instance, L"task_run_state", run) ||
        !TryGetObject(run, L"mappings", mappings) || !TryGetObject(run, L"statuses", statuses) ||
        !TryGetString(mappings, std::to_wstring(static_cast<int64_t>(number)), selected) ||
        !TryGetString(statuses, selected, status))
      return MakeError("task_not_tracked", "当前实例没有该框架任务的状态映射，请按本次运行记录核对。");
    auto result = Result(Val::CreateStringValue(status));
    InsertStr(result, L"selectedTaskId", selected);
    InsertStrUtf8(result, L"source", "/api/maa/state:task_run_state");
    return result;
  }
  const auto key = id == L"native.maa_is_running" ? L"is_running" :
      id == L"native.maa_is_resource_loaded" ? L"resource_loaded" : L"connected";
  bool flag = false;
  if (!TryGetBool(instance, key, flag)) return BadReply();
  if (id == L"native.maa_get_connection_status")
    return Result(Val::CreateStringValue(flag ? L"Connected" : L"Disconnected"));
  return Result(Val::CreateBooleanValue(flag));
}

inline Obj Focus(BridgeContext& ctx, const std::wstring& id, const Obj& args) {
  auto response = Upstream(ctx, {"GET", "/api/focus/pending", {}});
  Arr requests;
  if (!response.http_ok() || !Arr::TryParse(ToH(response.body), requests)) return BadReply();
  Arr displayed;
  bool found = false;
  const auto target = args.GetNamedString(L"requestId", L"");
  for (const auto& value : requests) {
    if (value.ValueType() != json::JsonValueType::Object) return BadReply();
    auto request = value.GetObject();
    std::wstring number, instance, message;
    if (!TryGetString(request, L"request_id", number) || !TryGetString(request, L"instance_id", instance) ||
        !TryGetString(request, L"message", message)) return BadReply();
    Obj item;
    InsertStr(item, L"requestId", number);
    InsertStr(item, L"instanceId", instance);
    InsertStr(item, L"message", message);
    displayed.Append(item);
    if (target == number) found = true;
  }
  if (id == L"native.pending_focus") return Result(displayed);
  if (!found || !ValidInstanceId(ToUtf8(target)))
    return MakeError("focus_not_pending", "确认编号已过期或不在等待列表中。");
  response = Upstream(ctx, {"POST", "/api/focus/" + ToUtf8(target) + "/ack", "{}"});
  Obj receipt;
  bool acknowledged = false;
  if (!response.http_ok() || !ParseJsonObject(response.body, receipt) ||
      !TryGetBool(receipt, L"acknowledged", acknowledged)) return BadReply();
  if (!acknowledged) return MakeError("focus_not_pending", "宿主未确认该请求，请读取当前等待列表。");
  return Result(Val::CreateBooleanValue(true));
}

inline Obj Manage(BridgeContext& ctx, const std::wstring& id, const std::string& instanceId) {
  const bool create = id == L"native.maa_create_instance";
  const bool destroy = id == L"native.maa_destroy_instance";
  const bool agent = id == L"native.maa_stop_agent";
  const bool logs = id == L"native.clear_instance_logs";
  const bool history = id == L"native.clear_run_history";
  if (!create && !destroy && !agent && !logs && !history) return MakeError("not_found", "没有该管理操作。");
  const auto before = FetchState(ctx);
  if (!before.ok) return before.error;
  Obj instance;
  const bool exists = InstanceExists(before, instanceId, instance);
  if (create) {
    auto snapshot = FetchSnapshot(ctx);
    if (!snapshot.ok) return snapshot.error;
    bool configured = false;
    for (auto value : snapshot.config.GetNamedArray(L"instances", Arr{}))
      if (value.ValueType() == json::JsonValueType::Object &&
          value.GetObject().GetNamedString(L"id", L"") == ToH(instanceId)) configured = true;
    if (!configured) return MakeError("unknown_instance", "只能为配置中已有的实例准备运行对象。");
    if (exists) return MakeOk();
  } else {
    if (!exists) return MakeError("unknown_instance", "当前没有该运行实例。");
    bool busy = false;
    if (!TryGetBool(instance, L"is_running", busy) || busy)
      return MakeError("instance_busy", "实例运行中或空闲状态未知，未执行管理操作。");
  }
  const std::string path = logs ? "/api/logs/" + instanceId : history ? "/api/history/" + instanceId :
    "/api/maa/instances/" + instanceId + (agent ? "/agent/stop" : "");
  const auto response = Upstream(ctx, {create ? "PUT" : agent ? "POST" : "DELETE", path, agent ? "{}" : ""});
  if (!response.http_ok()) return MakeError("outcome_unknown", "没有可靠管理回执，请核对现状，不要重复提交。");
  if (logs || history) {
    if (response.status != 204) return BadReply();
  } else {
    Obj receipt;
    bool ok = false;
    if (!ParseJsonObject(response.body, receipt) || !TryGetBool(receipt, L"ok", ok) || !ok) return BadReply();
  }
  if (create || destroy) {
    const auto after = FetchState(ctx);
    if (!after.ok || InstanceExists(after, instanceId, instance) != create)
      return MakeError("outcome_unknown", "实例状态回读未确认本次变更，不要重复提交。");
  }
  auto result = MakeOk();
  InsertStrUtf8(result, L"instanceId", instanceId);
  InsertStrUtf8(result, L"methodId", ToUtf8(id));
  InsertBool(result, L"accepted", true);
  return result;
}

inline Obj Logs(BridgeContext& ctx, const Obj& args) {
  const auto response = Upstream(ctx, {"GET", "/api/logs", {}});
  Obj all, output;
  if (!response.http_ok() || !ParseJsonObject(response.body, all)) return BadReply();
  const auto instance = args.GetNamedString(L"instanceId", L"");
  const auto limit = static_cast<uint32_t>(args.GetNamedNumber(L"limit", 20));
  for (const auto& entry : all) {
    if (!instance.empty() && instance != entry.Key()) continue;
    if (entry.Value().ValueType() != json::JsonValueType::Array) return BadReply();
    auto history = entry.Value().GetArray();
    Arr items;
    for (uint32_t i = history.Size() > limit ? history.Size()-limit : 0; i < history.Size(); ++i) {
      if (history.GetAt(i).ValueType() != json::JsonValueType::Object) return BadReply();
      auto record = history.GetAt(i).GetObject();
      Obj summary;
      for (auto key : {L"id", L"timestamp", L"type"}) {
        std::wstring value;
        if (!TryGetString(record,key,value)) return BadReply();
        InsertStr(summary,key,value);
      }
      items.Append(summary);
    }
    auto page = Result(items);
    InsertInt(page,L"total",history.Size());
    InsertBool(page,L"truncated",history.Size()>items.Size());
    output.Insert(entry.Key(),page);
  }
  auto result = Result(output);
  InsertBool(result,L"messagesOmitted",true);
  return result;
}

#include "business_api.hpp"

template <typename Reply>
inline bool HostErrorText(const Reply& reply, std::string& text) {
  Obj object;
  if (!ParseJsonObject(reply.body, object) || !object.HasKey(L"error")) return false;
  const auto value = object.Lookup(L"error");
  if (value.ValueType() == json::JsonValueType::String) {
    text = ToUtf8(value.GetString());
    return true;
  }
  return false;
}

inline Obj EnsureInstanceState(BridgeContext& ctx, const std::string& instanceId) {
  const auto state = FetchState(ctx);
  if (!state.ok) return state.error;
  Obj instance;
  if (!InstanceExists(state, instanceId, instance))
    return MakeError("unknown_instance", "当前没有此运行实例。");
  return MakeOk();
}

inline Obj MappedDesktop(BridgeContext& ctx, const std::wstring& id, const Obj& args,
                         const std::string& instanceId) {
  if (id == L"native.register_log_secrets") {
    Arr secrets;
    if (!TryGetArray(args, L"secrets", secrets)) return MakeError("invalid_request", "secrets 必须是字符串数组。");
    Obj body;
    body.Insert(L"secrets", secrets);
    const auto reply = Upstream(ctx, {"POST", "/api/log-secrets", ToUtf8(body.Stringify())});
    Obj receipt;
    bool ok = false;
    if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) || !TryGetBool(receipt, L"ok", ok) || !ok)
      return BadReply();
    maaend::direct::runtime::NotifyHost("/runtime/host/secrets", body);
    return Result(Val::CreateNullValue());
  }
  if (id == L"native.push_log") {
    Obj entry;
    if (!TryGetObject(args, L"entry", entry)) return MakeError("invalid_request", "entry 必须是对象。");
    const auto reply = Upstream(ctx, {"POST", "/api/logs/" + instanceId, ToUtf8(entry.Stringify())});
    if (!reply.http_ok()) return BadReply();
    if (reply.status != 204) return BadReply();
    return Result(Val::CreateNullValue());
  }
  if (id == L"native.set_pre_action_stop") {
    bool stop = false;
    if (!TryGetBool(args, L"stop", stop)) return MakeError("invalid_request", "stop 必须是布尔值。");
    Obj body;
    InsertBool(body, L"stop", stop);
    const auto reply = Upstream(ctx, {"POST", "/api/maa/instances/" + instanceId + "/pretask/stop", ToUtf8(body.Stringify())});
    Obj receipt;
    bool ok = false;
    if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) || !TryGetBool(receipt, L"ok", ok) || !ok)
      return BadReply();
    Obj sync;
    InsertStrUtf8(sync, L"instanceId", instanceId);
    InsertBool(sync, L"stop", stop);
    maaend::direct::runtime::NotifyHost("/runtime/host/prestop", sync);
    return Result(Val::CreateNullValue());
  }
  if (id == L"native.run_pretask") {
    if (auto checked = EnsureInstanceState(ctx, instanceId); checked.HasKey(L"error")) return checked;
    Obj body;
    if (args.HasKey(L"program")) body.Insert(L"program", args.Lookup(L"program"));
    if (args.HasKey(L"args")) body.Insert(L"args", args.Lookup(L"args"));
    if (args.HasKey(L"cwd") && args.Lookup(L"cwd").ValueType() == json::JsonValueType::String)
      body.Insert(L"cwd", args.Lookup(L"cwd"));
    submission_possible = true;
    const auto reply = Upstream(ctx, {"POST", "/api/maa/instances/" + instanceId + "/pretask", ToUtf8(body.Stringify())});
    Obj receipt;
    if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) || !receipt.HasKey(L"exitCode"))
      return MakeError("outcome_unknown", "前置程序未返回完整退出码，请核实现场，不要重复提交。");
    return Result(receipt.Lookup(L"exitCode"));
  }
  if (id == L"native.maa_override_pipeline") {
    if (auto checked = EnsureInstanceState(ctx, instanceId); checked.HasKey(L"error")) return checked;
    const auto number = args.GetNamedNumber(L"taskId", 0);
    if (!(number >= 1 && number <= 9007199254740991.0) || number != std::floor(number))
      return MakeError("invalid_request", "taskId 必须是非负任务编号。");
    Obj body;
    if (!args.HasKey(L"pipelineOverride") || args.Lookup(L"pipelineOverride").ValueType() != json::JsonValueType::String)
      return MakeError("invalid_request", "pipelineOverride 必须是 JSON 字符串。");
    body.Insert(L"pipelineOverride", args.Lookup(L"pipelineOverride"));
    submission_possible = true;
    const auto reply = Upstream(ctx, {"POST", "/api/maa/instances/" + instanceId + "/tasks/" +
                                              std::to_string(static_cast<long long>(number)) + "/pipeline",
                                      ToUtf8(body.Stringify())});
    Obj receipt;
    bool success = false;
    if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) ||
        !TryGetBool(receipt, L"success", success)) {
      std::string text;
      if (HostErrorText(reply, text)) return MakeError("host_rejected", text);
      return MakeError("outcome_unknown", "流程覆盖没有取得完整回执，请核实当前任务状态，不要重发。");
    }
    return Result(Val::CreateBooleanValue(success));
  }
  if (id == L"native.restart_as_admin") {
    submission_possible = true;
    const auto reply = Upstream(ctx, {"POST", "/api/system/restart-as-admin", "{}"});
    Obj receipt;
    bool ok = false;
    if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) || !TryGetBool(receipt, L"ok", ok) || !ok)
      return MakeError("outcome_unknown", "管理员重启请求未取得可靠回执；宿主连接可能中断，请核对进程。");
    return Result(Val::CreateNullValue());
  }
  return MakeError("not_found", "没有该桌面命令映射。");
}

inline Obj Invoke(BridgeContext& ctx, const Host& host, const CatalogFetch& catalog, const std::wstring& id, const Obj& args) {
  bool bound = false;
  for (auto v : host.methods) {
    auto entry = v.GetObject();
    if (entry.GetNamedString(L"methodId") == id && entry.GetNamedBoolean(L"callable", false)) bound = true;
  }
  if (!bound) return MakeError("desktop_only", "该命令只在桌面进程内注册，当前本机服务没有对应的执行契约。");
  const auto instanceId = ToUtf8(args.GetNamedString(L"instanceId", L""));
  if (args.HasKey(L"instanceId") && !ValidInstanceId(instanceId))
    return MakeError("invalid_request", "实例编号无效。");
  if (id == L"native.maa_load_resource" || id == L"native.maa_post_click" || id == L"native.maa_get_cached_image" ||
      id == L"native.maa_screenshot_subscribe" || id == L"native.maa_screenshot_unsubscribe" ||
      id == L"native.get_os" || id == L"native.get_exe_dir" || id == L"native.get_data_dir")
    return Business(ctx, catalog, id, args);
  if (id == L"native.register_log_secrets" || id == L"native.push_log" ||
      id == L"native.set_pre_action_stop" || id == L"native.run_pretask" ||
      id == L"native.maa_override_pipeline" || id == L"native.restart_as_admin")
    return MappedDesktop(ctx, id, args, instanceId);
  if (id == L"native.maa_stop_task") return Dispatch(ctx, "/task/stop", args);
  if (id == L"native.get_all_logs") return Logs(ctx,args);
  if (id == L"native.maa_connect_controller") {
    namespace d = pudding::disclosure;
    try {
      const auto plan = d::LoadReceipt(d::Text(args,L"planId"),"plan");
      if (d::Text(plan,L"target") != "backend" || d::Text(plan,L"member") != "handle_connect_controller")
        return MakeError("operation_mismatch","该计划不属于控制器连接。");
    } catch (...) {
      return MakeError("invalid_plan","控制器连接预览已过期或无效。");
    }
    return Dispatch(ctx,"/host/invoke",args);
  }
  if (id == L"native.maa_run_task") return Dispatch(ctx, "/invoke", args);
  if (id == L"native.maa_start_tasks") return Dispatch(ctx, "/queue/run", args);
  if (id == L"native.save_config_snapshot") return Dispatch(ctx, "/config/update", args);
  if (id == L"native.get_config_snapshot") return Dispatch(ctx, "/config/read", args);
  if (id == L"native.get_run_history") return Dispatch(ctx, "/task/history", args);
  if (id == L"native.pending_focus" || id == L"native.acknowledge_focus") return Focus(ctx, id, args);
  if (id == L"native.get_web_server_port") return Result(Val::CreateNumberValue(ctx.options->upstream_port));
  if (id.starts_with(L"native.maa_find_")) {
    static const std::map<std::wstring,std::string> routes = {
      {L"native.maa_find_adb_devices", "/api/maa/devices"},
      {L"native.maa_find_ios_devices", "/api/maa/ios-devices"},
      {L"native.maa_find_win32_windows", "/api/maa/windows"},
      {L"native.maa_find_wlroots_sockets", "/api/maa/wlroots-sockets"},
      {L"native.maa_find_gamescope_instances", "/api/maa/gamescope-instances"}
    };
    const auto route = routes.find(id);
    if (route == routes.end()) return MakeError("not_found","没有该设备发现入口。");
    submission_possible = true;
    const auto response = Upstream(ctx, {"GET", route->second, {}});
    Arr items;
    if (!response.http_ok() || !Arr::TryParse(ToH(response.body), items)) return BadReply();
    return Devices(items);
  }
  if (id == L"native.maa_get_version" || id == L"native.is_elevated") {
    const bool version = id == L"native.maa_get_version";
    auto response = Upstream(ctx, {"GET", version ? "/api/maa/initialized" : "/api/system/is-elevated", {}});
    Obj data;
    if (!response.http_ok() || !ParseJsonObject(response.body, data)) return BadReply();
    if (version) {
      std::wstring text;
      if (!TryGetString(data, L"version", text) || text.empty()) return BadReply();
      return Result(Val::CreateStringValue(text));
    }
    bool elevated = false;
    if (!TryGetBool(data, L"elevated", elevated)) return BadReply();
    return Result(Val::CreateBooleanValue(elevated));
  }
  if (id.starts_with(L"native.maa_get_") || id.starts_with(L"native.maa_is_"))
    return State(ctx, id, args);
  return Manage(ctx, id, instanceId);
}
}  // namespace maaend::native
