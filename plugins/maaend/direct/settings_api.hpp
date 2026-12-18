// 应用与实例设置沿用宿主条件保存；字段与类型来自已提交的 MXU 配置声明。
#pragma once

inline Obj ConfigPatchShape(const Obj& schema) {
  auto out = Obj::Parse(schema.Stringify());
  if (out.GetNamedString(L"type", L"") == L"object" && out.HasKey(L"properties")) {
    out.Insert(L"required", Array{});
    out.Insert(L"minProperties", Val::CreateNumberValue(1));
    auto properties = out.GetNamedObject(L"properties");
    std::vector<std::wstring> keys;
    for (const auto& item : properties) keys.emplace_back(item.Key());
    for (const auto& key : keys) properties.Insert(key, ConfigPatchShape(properties.GetNamedObject(key)));
  }
  return out;
}

inline json::IJsonValue ConfigMerge(const json::IJsonValue& before, const json::IJsonValue& patch) {
  if (patch.ValueType() != mcp::Type::Object) return patch;
  auto out = before && before.ValueType() == mcp::Type::Object ? Obj::Parse(before.Stringify()) : Obj{};
  for (const auto& entry : patch.GetObject()) out.Insert(entry.Key(), ConfigMerge(out.TryLookup(entry.Key()), entry.Value()));
  return out;
}

inline Obj ConfigFieldSchema(const Obj& field, bool write) {
  Obj schema = Obj::Parse(LR"({"type":"object","properties":{},"required":[],"additionalProperties":false})");
  auto properties = schema.GetNamedObject(L"properties");
  auto required = schema.GetNamedArray(L"required");
  if (field.GetNamedString(L"scope") == L"instance") {
    properties.Insert(L"instanceId", Obj::Parse(LR"({"type":"string","pattern":"^[A-Za-z0-9_-]{1,128}$"})"));
    required.Append(Val::CreateStringValue(L"instanceId"));
  }
  if (write) {
    properties.Insert(L"baseRevision", Obj::Parse(LR"({"type":"string","minLength":1,"maxLength":128})"));
    properties.Insert(L"value", ConfigPatchShape(field.GetNamedObject(L"schema")));
    required.Append(Val::CreateStringValue(L"baseRevision"));
    required.Append(Val::CreateStringValue(L"value"));
  }
  return schema;
}

inline bool ConfigSensitive(std::wstring_view key) {
  auto name = Lower(std::wstring(key));
  for (const auto* part : {L"cdk", L"githubpat", L"password", L"passwd", L"secret", L"token", L"credential", L"cookie", L"authorization", L"apikey", L"api_key"})
    if (name.find(part) != std::wstring::npos) return true;
  return false;
}

inline json::IJsonValue ConfigVisible(const json::IJsonValue& value, unsigned depth = 0) {
  if (depth > 32) return Val::CreateStringValue(L"[内容过深]");
  if (value.ValueType() == mcp::Type::Object) {
    Obj out;
    for (const auto& entry : value.GetObject())
      out.Insert(entry.Key(), ConfigSensitive(entry.Key()) ? Val::CreateStringValue(L"[已隐藏]") : ConfigVisible(entry.Value(), depth + 1));
    return out;
  }
  if (value.ValueType() == mcp::Type::Array) {
    Array out;
    for (const auto& entry : value.GetArray()) out.Append(ConfigVisible(entry, depth + 1));
    return out;
  }
  if (value.ValueType() == mcp::Type::String) {
    std::wstring text(value.GetString());
    const auto scheme = text.find(L"://");
    const auto at = scheme == std::wstring::npos ? std::wstring::npos : text.find(L'@', scheme + 3);
    if (at != std::wstring::npos) return Val::CreateStringValue(text.substr(0, scheme + 3) + L"[已隐藏]" + text.substr(at));
  }
  return value;
}

inline bool ConfigHasRedaction(const json::IJsonValue& value, unsigned depth = 0) {
  if (depth > 32) return true;
  if (value.ValueType() == mcp::Type::String) return std::wstring_view(value.GetString()).find(L"[已隐藏]") != std::wstring_view::npos;
  if (value.ValueType() == mcp::Type::Object)
    for (const auto& item : value.GetObject()) if (ConfigHasRedaction(item.Value(), depth + 1)) return true;
  if (value.ValueType() == mcp::Type::Array)
    for (const auto& item : value.GetArray()) if (ConfigHasRedaction(item, depth + 1)) return true;
  return false;
}

inline Obj ConfigField(BridgeContext& ctx, const CatalogFetch& catalog, const Obj& field, const Obj& args, bool write) {
  const bool instanceScope = field.GetNamedString(L"scope") == L"instance";
  const auto key = field.GetNamedString(L"key");
  auto snapshot = FetchSnapshot(ctx);
  if (!snapshot.ok) return snapshot.error;
  auto next = Obj::Parse(snapshot.config.Stringify());
  Obj container;
  if (instanceScope) {
    const auto id = ToUtf8(args.GetNamedString(L"instanceId"));
    const auto instance = FindInstanceById(next.GetNamedArray(L"instances"), id);
    if (!instance) return MakeError("unknown_instance", "配置中没有该实例。");
    container = *instance;
  } else if (field.GetNamedString(L"scope") == L"project") {
    container = next;
  } else {
    if (!TryGetObject(next, L"settings", container)) return MakeError("structure_drift", "宿主应用设置结构已变化。");
  }
  auto result = MakeOk();
  InsertStr(result, L"scope", field.GetNamedString(L"scope"));
  InsertStr(result, L"field", key);
  InsertStr(result, L"revision", snapshot.revision);
  InsertBool(result, L"saved", container.HasKey(key));
  InsertBool(result, L"requiresRestart", field.GetNamedBoolean(L"requiresRestart", false));
  InsertStrUtf8(result, L"persistence", "officialVersionedSave");
  if (!write) {
    if (instanceScope && key == L"tasks") {
      Obj filter;
      filter.Insert(L"instanceId", args.Lookup(L"instanceId"));
      InsertBool(filter, L"includeOptions", true);
      return Dispatch(ctx, "/config/read", filter);
    }
    if (container.HasKey(key)) result.Insert(L"value", ConfigVisible(container.Lookup(key)));
    return result;
  }
  if (!field.GetNamedBoolean(L"writable", false)) return MakeError("field_readonly", "请使用此字段登记的专用业务入口。");
  if (snapshot.revision.empty() || snapshot.revision != args.GetNamedString(L"baseRevision"))
    return MakeError("revision_conflict", "配置修订已变化，未提交。");
  if (ConfigHasRedaction(args.Lookup(L"value")))
    return MakeError("redacted_value", "隐藏标记不能保存为实际设置值，请仅提交要更改的成员。");
  const auto merged = ConfigMerge(container.TryLookup(key), args.Lookup(L"value"));
  if (!Matches(merged, field.GetNamedObject(L"schema")))
    return MakeError("invalid_request", "设置值与当前字段契约不符。");
  if (!instanceScope && (key == L"autoStartInstanceId" || key == L"lastActiveInstanceId")) {
    const auto target = ToUtf8(merged.GetString());
    if (!target.empty() && !FindInstanceById(next.GetNamedArray(L"instances"), target))
      return MakeError("unknown_instance", "自动执行的实例不在当前保存配置中。");
  }
  if (instanceScope && (key == L"schedulePolicies" || key == L"preActions")) {
    std::set<std::wstring> ids;
    for (const auto& value : merged.GetArray()) {
      const std::wstring id(value.GetObject().GetNamedString(L"id"));
      if (!ValidInstanceId(ToUtf8(id)) || !ids.insert(id).second)
        return MakeError("invalid_request", "策略或动作编号无效或重复，未提交。");
    }
  }
  if (instanceScope) {
    auto state = FetchState(ctx);
    Obj runtime;
    bool running = false;
    if (!state.ok) return state.error;
    if (InstanceExists(state, ToUtf8(args.GetNamedString(L"instanceId")), runtime) &&
        (!TryGetBool(runtime, L"is_running", running) || running))
      return MakeError("instance_busy", "目标实例正在运行或空闲状态未知，未修改配置。");
    if ((key == L"controllerName" || key == L"resourceName") &&
        (!container.HasKey(key) || !DeepEqual(container.Lookup(key), merged))) {
      const auto group = key == L"controllerName" ? L"controller" : L"resource";
      const auto name = args.GetNamedString(L"value");
      bool found = false;
      for (const auto& item : catalog.iface.GetNamedArray(group, Array{}))
        if (item.GetObject().GetNamedString(L"name", L"") == name) found = true;
      if (!found) return MakeError("unknown_binding", "所选控制器或资源不在当前宿主声明中。");
      const auto idKey = key == L"controllerName" ? L"controllerId" : L"resourceId";
      if (container.HasKey(idKey)) container.Remove(idKey);
      // 旧设备属于旧控制器；切换控制器后交由宿主重新选择设备。
      if (key == L"controllerName" && container.HasKey(L"savedDevice")) container.Remove(L"savedDevice");
    }
  }
  container.Insert(key, merged);
  if (DeepEqual(next, snapshot.config)) {
    InsertBool(result, L"changed", false);
    InsertBool(result, L"verified", true);
    return result;
  }
  Obj request;
  request.Insert(L"config", next);
  InsertStr(request, L"revision", snapshot.revision);
  InsertStrUtf8(request, L"client_id", kClientId);
  const auto fingerprint = Sha256Hex(ToUtf8(snapshot.revision));
  std::unique_lock guard(ctx.config_rejection_mutex);
  if (std::find(ctx.rejected_config_requests.begin(), ctx.rejected_config_requests.end(), fingerprint) != ctx.rejected_config_requests.end())
    return MakeError("revision_conflict", "此配置修订已被宿主拒绝，未重复提交。");
  const auto response = Upstream(ctx, {"POST", "/api/config", ToUtf8(request.Stringify())});
  if (response.status == 409 || response.status == 412 || response.status == 428) {
    if (ctx.rejected_config_requests.size() >= 64) ctx.rejected_config_requests.erase(ctx.rejected_config_requests.begin());
    ctx.rejected_config_requests.push_back(fingerprint);
    return MakeError("revision_conflict", "宿主拒绝了此配置修订，未覆盖。");
  }
  guard.unlock();
  Obj receipt;
  std::wstring revision;
  if (!response.http_ok() || !ParseJsonObject(response.body, receipt) || !TryGetString(receipt, L"revision", revision) || revision.empty() || revision == snapshot.revision)
    return MakeError("outcome_unknown", "保存未取得新修订，请回读核对，不要重发。");
  const auto back = FetchSnapshot(ctx);
  if (!back.ok || back.revision != revision || !DeepEqual(next, back.config))
    return MakeError("outcome_unknown", "保存后完整配置回读不一致，请读取最新配置，不要重发。");
  InsertStr(result, L"revision", revision);
  InsertBool(result, L"saved", true);
  InsertBool(result, L"changed", true);
  InsertBool(result, L"verified", true);
  InsertStrUtf8(result, L"effectStatus", "saved");
  return result;
}
