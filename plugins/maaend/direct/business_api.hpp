// 已有本机服务的业务操作；目标绑定当前实例，资源路径来自当前项目声明。
#pragma once

inline Obj Capture(BridgeContext& ctx, const std::string& instanceId) {
  const auto reply = Upstream(ctx, {"GET", "/api/maa/instances/" + instanceId + "/screenshot", {}});
  if (!reply.http_ok()) return MakeError("capture_failed", "宿主没有返回截图，请核对控制器连接和截图状态。");
  const auto& bytes = reply.body;
  const unsigned char signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
  if (bytes.size() < sizeof(signature) || std::memcmp(bytes.data(), signature, sizeof(signature)) != 0)
    return MakeError("invalid_image", "宿主截图不是预期的 PNG，未作为图像返回。");
  if (bytes.size() > 2 * 1024 * 1024) return MakeError("image_too_large", "截图超过 2 MB，请在宿主调整截图尺寸后重试读取。");
  constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  encoded.reserve((bytes.size() + 2) / 3 * 4);
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const auto count = (std::min)(size_t{3}, bytes.size() - i);
    const auto bits = (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
        (count > 1 ? static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8 : 0) |
        (count > 2 ? static_cast<unsigned char>(bytes[i + 2]) : 0);
    encoded += alphabet[(bits >> 18) & 63]; encoded += alphabet[(bits >> 12) & 63];
    encoded += count > 1 ? alphabet[(bits >> 6) & 63] : '=';
    encoded += count > 2 ? alphabet[bits & 63] : '=';
  }
  auto result = MakeOk();
  InsertStrUtf8(result, L"image", encoded);
  InsertStrUtf8(result, L"mimeType", "image/png");
  InsertStrUtf8(result, L"instanceId", instanceId);
  InsertStrUtf8(result, L"source", "official-http:screenshot");
  InsertBool(result, L"freshnessVerified", false);
  return result;
}

inline Obj Business(BridgeContext& ctx, const CatalogFetch& catalog, const std::wstring& id, const Obj& args) {
  if (id == L"native.get_os" || id == L"native.get_exe_dir" || id == L"native.get_data_dir") {
    const auto key = id == L"native.get_os" ? L"backendOS" : id == L"native.get_exe_dir" ? L"basePath" : L"dataPath";
    std::wstring value;
    if (!TryGetString(catalog.root, key, value) || value.empty()) return BadReply();
    return Result(Val::CreateStringValue(value));
  }
  const auto instanceId = ToUtf8(args.GetNamedString(L"instanceId"));
  const auto state = FetchState(ctx);
  if (!state.ok) return state.error;
  Obj instance;
  if (!InstanceExists(state, instanceId, instance)) return MakeError("unknown_instance", "当前没有此运行实例。");
  if (id == L"native.maa_get_cached_image") return Capture(ctx, instanceId);
  const bool subscribe = id == L"native.maa_screenshot_subscribe";
  const bool unsubscribe = id == L"native.maa_screenshot_unsubscribe";
  const bool click = id == L"native.maa_post_click";
  const bool load = id == L"native.maa_load_resource";
  Obj body;
  std::string suffix;
  if (subscribe || unsubscribe) {
    InsertStr(body, L"subscriber_id", L"pudding-" + args.GetNamedString(L"subscriberId"));
    if (subscribe) body.Insert(L"interval_ms", args.Lookup(L"intervalMs"));
    suffix = subscribe ? "/screenshot/subscribe" : "/screenshot/unsubscribe";
  } else if (click) {
    bool running = false;
    if (!TryGetBool(instance, L"is_running", running) || running || !InstanceBool(instance, L"connected"))
      return MakeError("instance_unavailable", "只向已连接且空闲的实例提交手动点击。");
    body.Insert(L"x", args.Lookup(L"x")); body.Insert(L"y", args.Lookup(L"y"));
    suffix = "/click";
  } else if (load) {
    bool running = false;
    if (!TryGetBool(instance, L"is_running", running) || running) return MakeError("instance_busy", "实例正在运行或空闲状态未知，未加载资源。");
    const auto snapshot = FetchSnapshot(ctx);
    if (!snapshot.ok) return snapshot.error;
    const auto saved = FindInstanceById(snapshot.config.GetNamedArray(L"instances"), instanceId);
    if (!saved) return MakeError("unknown_instance", "保存配置中没有此实例。");
    const auto resource = saved->GetNamedString(L"resourceName", L"");
    const auto controller = saved->GetNamedString(L"controllerName", L"");
    const auto base = catalog.root.GetNamedString(L"basePath", L"");
    if (base.empty()) return MakeError("base_path_missing", "宿主未声明项目目录，无法绑定资源。");
    Arr paths;
    bool found = false;
    for (const auto& group : {L"resource", L"controller"}) {
      for (const auto& value : catalog.iface.GetNamedArray(group, Arr{})) {
        const auto declaration = value.GetObject();
        if (declaration.GetNamedString(L"name", L"") != (group == std::wstring_view(L"resource") ? resource : controller)) continue;
        if (group == std::wstring_view(L"resource")) found = true;
        for (auto path : StringArray(declaration, group == std::wstring_view(L"resource") ? L"path" : L"attach_resource_path")) {
          if (path.starts_with(L"./") || path.starts_with(L".\\")) path.erase(0, 2);
          paths.Append(Val::CreateStringValue(base + L"/" + path));
        }
      }
    }
    if (!found || !paths.Size()) return MakeError("resource_not_declared", "所选资源不在当前项目声明中或没有加载路径。");
    body.Insert(L"paths", paths);
    suffix = "/resource/load";
  } else return MakeError("not_found", "没有此业务映射。");
  submission_possible = true;
  const auto reply = Upstream(ctx, {"POST", "/api/maa/instances/" + instanceId + suffix, ToUtf8(body.Stringify())});
  Obj receipt;
  if (!reply.http_ok() || !ParseJsonObject(reply.body, receipt) || receipt.HasKey(L"error"))
    return MakeError("outcome_unknown", "未取得可靠业务回执，请核对当前状态，不要重复提交。");
  if (load) {
    Arr ids;
    if (!TryGetArray(receipt, L"resIds", ids) || ids.Size() != body.GetNamedArray(L"paths").Size())
      return MakeError("outcome_unknown", "资源加载回执缺少部分请求编号，请读取资源状态，不要重发。");
  } else if (click) {
    const auto number = receipt.GetNamedNumber(L"clickId", 0);
    if (number < 1 || number != std::floor(number)) return BadReply();
  } else if (!receipt.GetNamedBoolean(L"ok", false)) return BadReply();
  auto result = Result(receipt);
  InsertStrUtf8(result, L"instanceId", instanceId);
  InsertBool(result, L"accepted", true);
  InsertBool(result, L"completed", false);
  return result;
}
