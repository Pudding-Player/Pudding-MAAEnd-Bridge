// 按宿主的选项声明构造一项设置的调用契约，不维护任务或选项名单。
#pragma once

inline Obj SettingSchema(bool write, bool global=false) {
  auto schema=Obj::Parse(LR"({"type":"object","additionalProperties":false,"required":["instanceId","selectedTaskId"],"properties":{
    "instanceId":{"type":"string","pattern":"^[A-Za-z0-9_-]{1,128}$","description":"配置中的实例编号"},
    "selectedTaskId":{"type":"string","pattern":"^[A-Za-z0-9_-]{1,128}$","description":"该实例中所选的条目编号，与任务名称、框架任务编号分开"}}})");
  if (global) {
    schema.Insert(L"required",Array{});
    schema.Insert(L"properties",Obj{});
  }
  if (write) {
    auto props=schema.GetNamedObject(L"properties");
    props.Insert(L"baseRevision",Obj::Parse(LR"({"type":"string","minLength":1,"maxLength":128,"description":"读取本条配置时返回的 revision"})"));
    props.Insert(L"value",Obj::Parse(LR"({"type":"object","description":"以单项声明的类型和值为准"})"));
    for(auto key:{L"baseRevision",L"value"}) schema.GetNamedArray(L"required").Append(Val::CreateStringValue(key));
  }
  return schema;
}

inline Obj OptionShape(const Obj& def) {
  auto type=EffectiveOptionType(def);
  Obj value=Obj::Parse(LR"({"type":"object","properties":{"type":{}},"required":["type"],"additionalProperties":false})");
  auto fields=value.GetNamedObject(L"properties");
  InsertStr(fields.GetNamedObject(L"type"),L"const",type);
  std::wstring field;
  Obj body;
  if (type==L"switch") {
    field=L"value";
    InsertStr(body,L"type",L"boolean");
  } else if (type==L"select" || type==L"checkbox") {
    Array choices;
    for (auto candidate:def.GetNamedArray(L"cases",Array{})) {
      if (candidate.ValueType()!=mcp::Type::Object) continue;
      auto name=candidate.GetObject().GetNamedString(L"name",L"");
      if (!name.empty()) choices.Append(Val::CreateStringValue(name));
    }
    if (!choices.Size()) return nullptr;
    if (type==L"select") {
      field=L"caseName";
      InsertStr(body,L"type",L"string");
      body.Insert(L"enum",choices);
    } else {
      field=L"caseNames";
      body=Obj::Parse(LR"({"type":"array","uniqueItems":true,"items":{"type":"string"}})");
      body.GetNamedObject(L"items").Insert(L"enum",choices);
    }
  } else if (type==L"input" || type==L"hotkey") {
    const bool hotkey=type==L"hotkey";
    field=L"values";
    body=Obj::Parse(LR"({"type":"object","minProperties":1,"properties":{},"additionalProperties":false})");
    auto props=body.GetNamedObject(L"properties");
    for (auto input:def.GetNamedArray(hotkey?L"hotkeys":L"inputs",Array{})) {
      if (input.ValueType()!=mcp::Type::Object) continue;
      std::wstring name(input.GetObject().GetNamedString(L"name",L""));
      auto rules=FindInputRules(def,name,hotkey);
      if (name.empty()||!rules.found||rules.password||rules.is_path) continue;
      props.Insert(name,Obj::Parse(LR"({"type":"string"})"));
    }
    if (!props.Size()) return nullptr;
  } else return nullptr;
  fields.Insert(field,body);
  value.GetNamedArray(L"required").Append(Val::CreateStringValue(field));
  return value;
}

// 全局选项存于 globalOptionValues，不属于任一任务。仅保存一项且保留同组未提交的按键。
inline Obj GlobalSetting(BridgeContext& ctx,const CatalogFetch& catalog,const std::wstring& key,const Obj& def,const Obj& input,bool write) {
  auto snap=FetchSnapshot(ctx);
  if (!snap.ok) return snap.error;
  Obj values, previous;
  if (snap.config.HasKey(L"globalOptionValues") && !TryGetObject(snap.config,L"globalOptionValues",values))
    return MakeError("structure_drift","全局配置容器格式已变化。");
  if (values.HasKey(key) && !TryGetObject(values,key,previous))
    return MakeError("structure_drift","已保存的全局选项格式已变化。");
  auto type=EffectiveOptionType(def);
  auto out=MakeOk();
  InsertStr(out,L"scope",L"global");
  InsertStr(out,L"option",key);
  InsertStr(out,L"revision",snap.revision);
  if (!write) {
    InsertBool(out,L"saved",values.HasKey(key));
    InsertBool(out,L"writable",!!OptionShape(def));
    out.Insert(L"declaration",DescribeOption(catalog,key,def,CatalogPage{}));
    if (values.HasKey(key)) {
      auto checked=ValidateOptionValue(def,previous,L"",L"");
      if (checked.ok) out.Insert(L"value",checked.value);
      else InsertBool(out,L"redacted",true);
    }
    return out;
  }
  if (snap.revision.empty() || snap.revision!=input.GetNamedString(L"baseRevision"))
    return MakeError("revision_conflict","全局配置已变化，未提交。");
  auto checked=ValidateOptionValue(def,input.GetNamedObject(L"value"),L"",L"");
  if (!checked.ok) return MakeError(checked.code,checked.message);
  auto next=Obj::Parse(snap.config.Stringify());
  auto fields=next.GetNamedObject(L"globalOptionValues",Obj{});
  auto value=checked.value;
  if (type==L"hotkey" || type==L"input") {
    if (values.HasKey(key) && previous.GetNamedString(L"type",L"")!=type)
      return MakeError("structure_drift","全局输入类型已改变，未提交。");
    auto merged=Obj::Parse(previous.Stringify());
    auto current=merged.GetNamedObject(L"values",Obj{});
    if (merged.HasKey(L"values") && merged.Lookup(L"values").ValueType()!=mcp::Type::Object)
      return MakeError("structure_drift","全局输入结构已改变，未提交。");
    for(auto kv:value.GetNamedObject(L"values")) current.Insert(kv.Key(),kv.Value());
    InsertStr(merged,L"type",type);
    merged.Insert(L"values",current);
    value=merged;
  }
  fields.Insert(key,value);
  next.Insert(L"globalOptionValues",fields);
  if (DeepEqual(next,snap.config)) {
    InsertBool(out,L"changed",false);
    InsertBool(out,L"verified",true);
    return out;
  }
  Obj save;
  save.Insert(L"config",next);
  InsertStr(save,L"revision",snap.revision);
  InsertStrUtf8(save,L"client_id",kClientId);
  const auto fingerprint=Sha256Hex(ToUtf8(snap.revision));
  std::unique_lock guard(ctx.config_rejection_mutex);
  auto& rejected=ctx.rejected_config_requests;
  if (std::find(rejected.begin(),rejected.end(),fingerprint)!=rejected.end())
    return MakeError("revision_conflict","该配置版本已被拒绝，未重复提交。");
  const auto reply=Upstream(ctx,{"POST","/api/config",ToUtf8(save.Stringify())});
  if (reply.status==409 || reply.status==412) {
    if (rejected.size()>=64) rejected.erase(rejected.begin());
    rejected.push_back(fingerprint);
    auto conflict=MakeError("revision_conflict","宿主拒绝此配置修订，未覆盖。");
    InsertStrUtf8(conflict,L"submissionStatus","notSubmitted");
    return conflict;
  }
  guard.unlock();
  Obj receipt;
  std::wstring revision;
  if (!reply.http_ok() || !ParseJsonObject(reply.body,receipt) || !TryGetString(receipt,L"revision",revision)
      || revision.empty() || revision==snap.revision)
    return MakeError("outcome_unknown","保存未取得新修订，请回读全局选项，不要重发。");
  auto back=FetchSnapshot(ctx);
  if (!back.ok || back.revision!=revision || !DeepEqual(next,back.config))
    return MakeError("outcome_unknown","保存后的全局配置与本次提交不一致，请重新读取。");
  InsertStr(out,L"revision",revision);
  InsertBool(out,L"changed",true);
  InsertBool(out,L"verified",true);
  return out;
}

inline Obj Setting(BridgeContext& ctx,const CatalogFetch& catalog,const std::wstring& key,const Obj& def,const Obj& input,bool write) {
  const auto instanceId=input.GetNamedString(L"instanceId"), selected=input.GetNamedString(L"selectedTaskId");
  Obj filter;
  InsertStr(filter,L"instanceId",instanceId);
  InsertBool(filter,L"includeOptions",true);
  auto snapshot=Dispatch(ctx,"/config/read",filter);
  if (snapshot.HasKey(L"error")) return snapshot;
  if (snapshot.GetNamedString(L"catalogHash",L"")!=ToH(catalog.hash)) return MakeError("catalog_conflict","读取时选项目录已变化。");
  auto instance=FindInstanceById(snapshot.GetNamedObject(L"config").GetNamedArray(L"instances",Array{}),ToUtf8(instanceId));
  if (!instance) return MakeError("unknown_instance","配置中未找到该实例。");
  Obj task{nullptr};
  for (auto value:instance->GetNamedArray(L"selectedTasks",Array{})) {
    if (value.ValueType()!=mcp::Type::Object || value.GetObject().GetNamedString(L"id",L"")!=selected) continue;
    if (task) return MakeError("ambiguous_task","同一实例内的任务条目编号重复。");
    task=value.GetObject();
  }
  if (!task) return MakeError("unknown_task","目标实例中没有该选中条目。");
  auto declaration=FindTask(catalog,std::wstring(task.GetNamedString(L"taskName")));
  const std::wstring controller(instance->GetNamedString(L"controllerName",L"")),resource(instance->GetNamedString(L"resourceName",L""));
  if (!declaration.found || !ReachableOptionKeys(catalog,declaration,controller,resource).contains(key) ||
      !OptionAppliesTo(def,controller,resource))
    return MakeError("unknown_option","该条目、资源及控制器组合不支持此选项。");
  const auto revision=snapshot.GetNamedString(L"revision",L"");
  if (!write) {
    Obj out=MakeOk();
    InsertStr(out,L"instanceId",instanceId);
    InsertStr(out,L"selectedTaskId",selected);
    out.Insert(L"taskName",task.Lookup(L"taskName"));
    InsertStr(out,L"option",key);
    InsertStr(out,L"revision",revision);
    auto options=task.GetNamedObject(L"optionValues",Obj{});
    InsertBool(out,L"saved",options.HasKey(key));
    if (options.HasKey(key)) out.Insert(L"value",options.Lookup(key));
    InsertBool(out,L"writable",!revision.empty() && !!OptionShape(def));
    out.Insert(L"declaration",DescribeOption(catalog,key,def,CatalogPage{}));
    return out;
  }
  if (revision.empty() || revision!=input.GetNamedString(L"baseRevision"))
    return MakeError("revision_conflict","配置修订已变化或不可用，未保存。");
  Obj update,values,one;
  InsertStr(update,L"instanceId",instanceId);
  InsertStr(update,L"baseRevision",revision);
  InsertStrUtf8(update,L"catalogHash",catalog.hash);
  one.Insert(key,input.Lookup(L"value"));
  values.Insert(selected,one);
  update.Insert(L"optionValues",values);
  return Dispatch(ctx,"/config/update",update);
}
