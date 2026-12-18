// host_runtime.hpp 的目录元数据、契约描述与调用分发。
#pragma once

inline const std::vector<Obj>& HostMetadata() {
  static const std::vector<Obj> methods = [] {
    std::vector<Obj> out;
    for (const auto& item : Arr::Parse(ToH(kMaaHostCommands))) out.push_back(item.GetObject());
    return out;
  }();
  return methods;
}

inline const std::map<std::string, Obj>& HostMethodIndex() {
  static const std::map<std::string, Obj> index = [] {
    std::map<std::string, Obj> out;
    for (const auto& method : HostMetadata())
      out.emplace(ToUtf8(method.GetNamedString(L"methodId")), method);
    return out;
  }();
  return index;
}

inline bool IsHostMethodId(const std::string& method_id) {
  return HostMethodIndex().contains(method_id);
}

inline std::string HostSourceText(const Obj& method) {
  std::wstring source;
  if (TryGetString(method, L"source", source) && !source.empty()) return ToUtf8(source);
  return "MXU 桌面命令注册表";
}

inline Obj HostCatalogItem(const Obj& method, bool include_schema) {
  Obj item;
  item.Insert(L"methodId", method.Lookup(L"methodId"));
  item.Insert(L"displayName", method.Lookup(L"displayName"));
  std::wstring raw_group;
  TryGetString(method, L"group", raw_group);
  InsertStrUtf8(item, L"group", "本体 · " + ToUtf8(raw_group));
  item.Insert(L"summary", method.Lookup(L"summary"));
  item.Insert(L"effect", method.Lookup(L"effect"));
  InsertStrUtf8(item, L"category", "native");
  InsertStrUtf8(item, L"module", "host-bridge");
  InsertStrUtf8(item, L"source", HostSourceText(method));
  InsertStrUtf8(item, L"transport", "injected-bridge");
  InsertBool(item, L"callable", true);
  InsertBool(item, L"metadataOnly", false);
  if (method.HasKey(L"returnType")) item.Insert(L"returnType", method.Lookup(L"returnType"));
  if (include_schema) item.Insert(L"inputSchema", method.Lookup(L"inputSchema"));
  return item;
}

inline Obj HostDescribe(const Obj& method) {
  Obj out = HostCatalogItem(method, true);
  InsertStrUtf8(out, L"signature", "MXU desktop command (host bridge adapter)");
  Obj contract;
  InsertStrUtf8(contract, L"kind", "object");
  InsertStrUtf8(contract, L"description",
                "由宿主进程内的注入桥按 MXU 桌面命令原语义执行；写入类命令返回桥侧回执。");
  out.Insert(L"resultContract", contract);
  Obj declaration;
  InsertStrUtf8(declaration, L"type", "mxu-desktop-command");
  InsertStrUtf8(declaration, L"source", HostSourceText(method));
  InsertBool(declaration, L"bridgeRuntime", true);
  out.Insert(L"sourceDeclaration", declaration);
  Arr parameters;
  const auto schema = method.GetNamedObject(L"inputSchema", Obj{});
  Obj properties;
  TryGetObject(schema, L"properties", properties);
  std::set<std::string> required;
  Arr required_array;
  if (TryGetArray(schema, L"required", required_array)) {
    for (const auto& value : required_array)
      if (value.ValueType() == JsonValueType::String) required.insert(ToUtf8(value.GetString()));
  }
  for (const auto& entry : properties) {
    const std::string name = ToUtf8(entry.Key());
    if (entry.Value().ValueType() != JsonValueType::Object) continue;
    const auto prop = entry.Value().GetObject();
    Obj parameter;
    InsertStr(parameter, L"name", entry.Key());
    std::wstring type;
    if (TryGetString(prop, L"type", type)) {
      InsertStr(parameter, L"type", type);
    } else if (prop.HasKey(L"anyOf")) {
      InsertStrUtf8(parameter, L"type", "string|null");
    } else if (prop.HasKey(L"x-rust-type")) {
      InsertStrUtf8(parameter, L"type", "json");
    } else {
      InsertStrUtf8(parameter, L"type", "json");
    }
    if (const auto value = prop.TryLookup(L"description")) parameter.Insert(L"description", value);
    InsertBool(parameter, L"required", required.contains(name));
    parameters.Append(parameter);
  }
  out.Insert(L"parameters", parameters);
  Obj guide;
  InsertStr(guide, L"purpose", method.GetNamedString(L"summary"));
  InsertStrUtf8(guide, L"sourceReference", HostSourceText(method));
  InsertStrUtf8(guide, L"verification",
                "注入桥在宿主进程内按 MXU 桌面命令语义执行；返回值为桥侧等价实现结果，"
                "涉及任务或控制器的效果仍需结合实例状态核实。");
  guide.Insert(L"parameters", parameters);
  out.Insert(L"guide", guide);
  return out;
}

inline bool HostArgsKnown(const Obj& method, const Obj& args, std::string& error) {
  Obj schema = method.GetNamedObject(L"inputSchema", Obj{});
  Obj properties;
  TryGetObject(schema, L"properties", properties);
  for (const auto& entry : args) {
    if (!properties.HasKey(entry.Key())) {
      error = "参数不在当前方法契约内：" + ToUtf8(entry.Key());
      return false;
    }
  }
  Arr required;
  if (TryGetArray(schema, L"required", required)) {
    for (const auto& value : required) {
      if (value.ValueType() != JsonValueType::String) continue;
      const auto key = value.GetString();
      if (!args.HasKey(key)) {
        error = "缺少必填参数：" + U8(std::wstring(key));
        return false;
      }
    }
  }
  return true;
}

inline Obj HostInvoke(const std::string& method_id, const Obj& args) {
  const auto index = HostMethodIndex().find(method_id);
  if (index == HostMethodIndex().end())
    return RuntimeError("method_not_found", "当前宿主命令目录中没有该方法。");
  std::string validation_error;
  if (!HostArgsKnown(index->second, args, validation_error))
    return RuntimeError("invalid_argument", validation_error);
  std::string name = method_id;
  if (name.rfind("native.", 0) == 0) name = name.substr(7);
  if (name == "maa_init") return HandleMaaInit(args);
  if (name == "maa_set_resource_dir") return HandleMaaSetResourceDir(args);
  if (name == "maa_check_version") return HandleMaaCheckVersion();
  if (name == "maa_get_resource_hash") return HandleMaaGetResourceHash(args);
  if (name == "maa_destroy_resource") return HandleMaaDestroyResource(args);
  if (name == "maa_post_screencap") return HandleMaaPostScreencap(args);
  if (name == "read_local_file") return HandleReadLocalFile(args, false);
  if (name == "read_local_file_base64") return HandleReadLocalFile(args, true);
  if (name == "local_file_exists") return HandleLocalFileExists(args);
  if (name == "clear_log_files") return HandleClearLogFiles(args);
  if (name == "get_cwd") return HandleGetCwd();
  if (name == "check_exe_path") return HandleCheckExePath();
  if (name == "set_executable") {
    std::string file_path;
    if (!ArgString(args, L"filePath", file_path, true)) return Invalid("filePath 必须是字符串。");
    (void)file_path;
    return ValueNull();
  }
  if (name == "export_logs") return HandleExportLogs(args);
  if (name == "log_to_stdout") return HandleLogToStdout(args);
  if (name == "save_run_history") return HandleSaveRunHistory(args);
  if (name == "extract_zip") return HandleExtractZip(args);
  if (name == "validate_update_target") return HandleValidateUpdateTarget(args);
  if (name == "check_changes_json") return HandleCheckChangesJson(args);
  if (name == "apply_incremental_update") return HandleApplyIncrementalUpdate(args);
  if (name == "apply_full_update") return HandleApplyFullUpdate(args);
  if (name == "cleanup_extract_dir") return HandleCleanupExtractDir(args);
  if (name == "fallback_update") return HandleFallbackUpdate(args);
  if (name == "move_update_package_to_old") return HandleMoveUpdatePackageToOld(args);
  if (name == "cleanup_update_artifacts") return HandleCleanupUpdateArtifacts(args);
  if (name == "current_exe_exists") return HandleCurrentExeExists();
  if (name == "get_github_release_by_version") return HandleGithubRelease(args);
  if (name == "download_file") return HandleDownloadFile(args);
  if (name == "cancel_download") return HandleCancelDownload(args);
  if (name == "is_workstation_locked") return HandleIsWorkstationLocked();
  if (name == "is_autostart") {
    const auto& cli = CommandLineFlags();
    return ValueBool(cli.autostart && !cli.skip_startup_tasks);
  }
  if (name == "get_start_instance") {
    const auto& cli = CommandLineFlags();
    if (!cli.has_instance) return ValueNull();
    return ValueString(cli.instance);
  }
  if (name == "has_quit_after_run_flag") return ValueBool(CommandLineFlags().quit_after_run);
  if (name == "should_skip_startup_tasks")
    return ValueBool(CommandLineFlags().skip_startup_tasks);
  if (name == "maa_set_save_draw") return HandleMaaSetSaveDraw(args);
  if (name == "open_file") return HandleOpenFile(args);
  if (name == "run_and_wait") return HandleRunAndWait(args);
  if (name == "run_action") return HandleRunAction(args);
  if (name == "is_process_running") return HandleIsProcessRunning(args);
  if (name == "get_process_path_from_hwnd") return HandleGetProcessPathFromHwnd(args);
  if (name == "retry_load_maa_library") return HandleRetryLoadMaaLibrary();
  if (name == "check_vcredist_missing") return HandleCheckVcredistMissing();
  if (name == "autostart_enable") return HandleAutostartEnable();
  if (name == "autostart_disable") return HandleAutostartDisable();
  if (name == "autostart_is_enabled") return HandleAutostartIsEnabled();
  if (name == "get_arch") return ValueString("x86_64");
  if (name == "get_system_info") return HandleGetSystemInfo();
  if (name == "get_local_lan_ip") return HandleGetLocalLanIp();
  if (name == "get_webview2_dir") return HandleGetWebview2Dir();
  if (name == "set_minimize_to_tray") return HandleSetMinimizeToTray(args);
  if (name == "get_minimize_to_tray") return HandleGetMinimizeToTray();
  if (name == "update_tray_icon") return HandleUpdateTrayIcon(args);
  if (name == "update_tray_tooltip") return HandleUpdateTrayTooltip(args);
  if (name == "take_config_recovery_notice") return HandleTakeConfigRecoveryNotice();
  if (name == "send_system_notification") return HandleSendSystemNotification(args);
  if (name == "telemetry_init") return HandleTelemetryInit(args);
  if (name == "telemetry_set_enabled") return HandleTelemetrySetEnabled(args);
  return HostFail("该宿主命令尚未适配。");
}
