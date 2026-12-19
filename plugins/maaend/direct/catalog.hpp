#pragma once

#include "../bridge/winhttp_transport.h"
#include "../bridge/generated/mcp_http.hpp"
#include "runtime_bridge.hpp"
#include "native_catalog.hpp"
#include "generated/config_fields.hpp"
#include <cmath>
#include <regex>

namespace maaend::direct {
using Obj = json::JsonObject;
using Array = json::JsonArray;
using Val = json::JsonValue;
namespace mcp = pudding::mcp;
namespace disclosure = pudding::disclosure;
#include "host_settings.hpp"

inline constexpr wchar_t kNoArgs[] = LR"({"type":"object","properties":{},"additionalProperties":false})";
inline constexpr wchar_t kSearchArgs[] = LR"({
  "type":"object","properties":{
    "query":{"type":"string","maxLength":200,"description":"按 ID、名称、说明或任务入口搜索"},
    "group":{"type":"string","maxLength":64,"description":"目录返回的分组 ID"},
    "offset":{"type":"integer","minimum":0,"maximum":1000000},
    "limit":{"type":"integer","minimum":1,"maximum":50}
  },"additionalProperties":false
})";
inline constexpr wchar_t kDescribeArgs[] = LR"({
  "type":"object","properties":{"methodId":{"type":"string","minLength":1,"maxLength":512}},
  "required":["methodId"],"additionalProperties":false
})";
inline constexpr wchar_t kReadArgs[] = LR"({
  "type":"object","properties":{
    "methodId":{"type":"string","minLength":1,"maxLength":512},
    "arguments":{"type":"object","description":"只接受该方法 inputSchema 声明的参数"}
  },"required":["methodId"],"additionalProperties":false
})";
inline constexpr wchar_t kInvokeArgs[] = LR"({"type":"object","properties":{"methodId":{"type":"string"},"catalogVersion":{"type":"string"},"arguments":{"type":"object"}},"required":["methodId","catalogVersion","arguments"],"additionalProperties":false})";

struct Tool {
  const char* name;
  const char* description;
  const wchar_t* schema;
};

inline constexpr Tool kTools[] = {
    {"connection.status", "核对本机 MaaEnd 项目、版本、心跳与宿主注入桥状态。", kNoArgs},
    {"connection.connect", "连接 MaaEnd，按连接设置决定是否启动软件并等待服务就绪。", LR"({"type":"object","properties":{"startIfNotRunning":{"type":"boolean","default":false},"launchSilently":{"type":"boolean","default":false}},"additionalProperties":false})"},
    {"connection.disconnect", "断开 MaaEnd 连接，保留已打开的软件。", kNoArgs},
    {"connection.catalog", "按分组分页查看 MaaEnd 实时任务、选项和适配器工具。", kSearchArgs},
    {"connection.describe", "查看指定方法的来源、参数与可用条件。", kDescribeArgs},
    {"api.search", "默认或 group=host 检索宿主本次声明及设置，tasks 查启动入口，settings 查全部设置，appSettings 与 instanceSettings 分别查应用及实例设置。runtime 查看 MXU 桌面命令与宿主内注入桥暴露的 MaaFramework C API，tools 查插件工具。", kSearchArgs},
    {"api.describe", "读取目录中的方法说明、参数及其声明来源。", kDescribeArgs},
    {"api.read", "只读查询 MaaEnd 状态、任务参数或选项声明。不能运行任务或更改配置。", kReadArgs},
    {"api.invoke", "按当前目录版本执行可调用的任务、配置或宿主管理操作。先读取单项参数及影响，明确授权后提交一次。", kInvokeArgs},
};

// 任务名和目录哈希由本次宿主声明绑定，实例与同名条目仍由调用方明确选择。
inline Obj TaskStartSchema() {
  for (const auto& value : Array::Parse(ToH(disclosure::kContracts))) {
    const auto definition = value.GetObject();
    if (definition.GetNamedString(L"id") != L"tool.invoke") continue;
    auto schema = definition.GetNamedObject(L"agentCall").GetNamedObject(L"inputSchema");
    auto fields = schema.GetNamedObject(L"properties");
    fields.Remove(L"taskName");
    fields.Remove(L"catalogHash");
    Array required;
    for (const auto& key : schema.GetNamedArray(L"required"))
      if (key.GetString() != L"taskName" && key.GetString() != L"catalogHash") required.Append(key);
    schema.Insert(L"required", required);
    return schema;
  }
  throw std::logic_error("缺少任务启动契约");
}

inline Obj InvokeSchema() {
  auto schema = Obj::Parse(kInvokeArgs);
  Array ids, conditions;
  for (const auto& value : Array::Parse(ToH(kMaaNativeCommands))) {
    const auto item = value.GetObject();
    if (!item.GetNamedBoolean(L"callable", false) || item.GetNamedString(L"effect") == L"readOnly") continue;
    ids.Append(item.Lookup(L"methodId"));
    auto condition = Obj::Parse(LR"({"if":{"properties":{"methodId":{}},"required":["methodId"]},"then":{"properties":{"arguments":{}}}})");
    condition.GetNamedObject(L"if").GetNamedObject(L"properties").GetNamedObject(L"methodId").Insert(L"const", item.Lookup(L"methodId"));
    condition.GetNamedObject(L"then").GetNamedObject(L"properties").Insert(L"arguments", item.Lookup(L"inputSchema"));
    conditions.Append(condition);
  }
  for (const auto& value : Array::Parse(ToH(disclosure::kContracts))) {
    const auto item = value.GetObject();
    const auto effect = item.GetNamedString(L"effect", L"");
    if (effect == L"readOnly" || effect == L"internalState") continue;
    ids.Append(item.Lookup(L"id"));
    auto condition = Obj::Parse(LR"({"if":{"properties":{"methodId":{}},"required":["methodId"]},"then":{"properties":{"arguments":{}}}})");
    condition.GetNamedObject(L"if").GetNamedObject(L"properties").GetNamedObject(L"methodId").Insert(L"const", item.Lookup(L"id"));
    condition.GetNamedObject(L"then").GetNamedObject(L"properties").Insert(L"arguments", item.GetNamedObject(L"agentCall").Lookup(L"inputSchema"));
    conditions.Append(condition);
  }
  auto selector = Obj::Parse(LR"({"anyOf":[{},{"pattern":"^task\\..+\\.start$"},{"pattern":"^setting\\..+\\.set$"},{"pattern":"^global\\..+\\.set$"},{"pattern":"^(app|instance|project)\\.settings\\..+\\.set$"}]})");
  auto choices = selector.GetNamedArray(L"anyOf");
  choices.GetAt(0).GetObject().Insert(L"enum", ids);
  schema.GetNamedObject(L"properties").GetNamedObject(L"methodId").Insert(L"anyOf", choices);
  auto task = Obj::Parse(LR"({"if":{"properties":{},"required":["methodId"]},"then":{"properties":{}}})");
  task.GetNamedObject(L"if").GetNamedObject(L"properties").Insert(L"methodId", choices.GetAt(1));
  task.GetNamedObject(L"then").GetNamedObject(L"properties").Insert(L"arguments", TaskStartSchema());
  conditions.Append(task);
  auto setting=Obj::Parse(task.Stringify());
  setting.GetNamedObject(L"if").GetNamedObject(L"properties").Insert(L"methodId", choices.GetAt(2));
  setting.GetNamedObject(L"then").GetNamedObject(L"properties").Insert(L"arguments", SettingSchema(true));
  conditions.Append(setting);
  auto global=Obj::Parse(task.Stringify());
  global.GetNamedObject(L"if").GetNamedObject(L"properties").Insert(L"methodId", choices.GetAt(3));
  global.GetNamedObject(L"then").GetNamedObject(L"properties").Insert(L"arguments", SettingSchema(true,true));
  conditions.Append(global);
  schema.Insert(L"allOf", conditions);
  return schema;
}

inline bool Matches(const json::IJsonValue& value, const Obj& schema, unsigned depth = 0) {
  if (depth > 32) return false;
  const auto equal = [](const json::IJsonValue& left, const json::IJsonValue& right) {
    return left.ValueType() == right.ValueType() &&
      (left.ValueType() == mcp::Type::Number ? left.GetNumber() == right.GetNumber() : left.Stringify() == right.Stringify());
  };
  for (const auto key : {L"oneOf", L"anyOf"}) {
    Array variants;
    if (TryGetArray(schema, key, variants)) {
      unsigned matches = 0;
      for (const auto& variant : variants) if (variant.ValueType() == mcp::Type::Object && Matches(value, variant.GetObject(), depth + 1)) ++matches;
      if (key == std::wstring_view(L"oneOf") ? matches != 1 : matches == 0) return false;
    }
  }
  for (const auto& variant : schema.GetNamedArray(L"allOf", Array{}))
    if (!Matches(value, variant.GetObject(), depth + 1)) return false;
  if (schema.HasKey(L"if")) {
    const auto branch = Matches(value, schema.GetNamedObject(L"if"), depth + 1) ? L"then" : L"else";
    if (schema.HasKey(branch) && !Matches(value, schema.GetNamedObject(branch), depth + 1)) return false;
  }
  if (schema.HasKey(L"const") && !equal(value, schema.Lookup(L"const"))) return false;
  Array choices;
  if (TryGetArray(schema, L"enum", choices)) {
    bool found = false;
    for (const auto& choice : choices) if (equal(value, choice)) found = true;
    if (!found) return false;
  }
  auto type = schema.GetNamedString(L"type", L"");
  const auto kind = value.ValueType();
  if ((!type.empty() && type != L"object" && type != L"array" && type != L"string" && type != L"boolean" && type != L"integer" && type != L"number" && type != L"null") ||
      (type == L"object" && kind != mcp::Type::Object) || (type == L"array" && kind != mcp::Type::Array) ||
      (type == L"string" && kind != mcp::Type::String) || (type == L"boolean" && kind != mcp::Type::Boolean) ||
      ((type == L"integer" || type == L"number") && kind != mcp::Type::Number) || (type == L"null" && kind != mcp::Type::Null)) return false;
  if (kind == mcp::Type::Number) {
    const auto number = value.GetNumber();
    if (!std::isfinite(number) || (type == L"integer" && number != std::floor(number)) ||
        (schema.HasKey(L"minimum") && number < schema.GetNamedNumber(L"minimum")) ||
        (schema.HasKey(L"maximum") && number > schema.GetNamedNumber(L"maximum"))) return false;
  }
  if (kind == mcp::Type::String) {
    const auto text = value.GetString();
    if ((schema.HasKey(L"minLength") && text.size() < schema.GetNamedNumber(L"minLength")) ||
        (schema.HasKey(L"maxLength") && text.size() > schema.GetNamedNumber(L"maxLength"))) return false;
    if (schema.HasKey(L"pattern")) {
      try { if (!std::regex_search(std::wstring(text), std::wregex(std::wstring(schema.GetNamedString(L"pattern"))))) return false; }
      catch (const std::regex_error&) { return false; }
    }
  }
  if (kind == mcp::Type::Array) {
    const auto values = value.GetArray();
    if ((schema.HasKey(L"minItems") && values.Size() < schema.GetNamedNumber(L"minItems")) ||
        (schema.HasKey(L"maxItems") && values.Size() > schema.GetNamedNumber(L"maxItems"))) return false;
    for (uint32_t i = 0; i < values.Size(); ++i) {
      if (schema.HasKey(L"items") && !Matches(values.GetAt(i), schema.GetNamedObject(L"items"), depth + 1)) return false;
      if (schema.GetNamedBoolean(L"uniqueItems", false)) for (uint32_t j = 0; j < i; ++j) if (equal(values.GetAt(i), values.GetAt(j))) return false;
    }
  }
  if (kind == mcp::Type::Object) {
    const auto object = value.GetObject();
    if ((schema.HasKey(L"minProperties") && object.Size() < schema.GetNamedNumber(L"minProperties")) ||
        (schema.HasKey(L"maxProperties") && object.Size() > schema.GetNamedNumber(L"maxProperties"))) return false;
    const auto properties = schema.GetNamedObject(L"properties", Obj{});
    for (const auto& key : schema.GetNamedArray(L"required", Array{})) if (!object.HasKey(key.GetString())) return false;
    for (const auto& entry : object) {
      if (properties.HasKey(entry.Key())) {
        if (!Matches(entry.Value(), properties.GetNamedObject(entry.Key()), depth + 1)) return false;
      } else if (schema.HasKey(L"additionalProperties")) {
        const auto additional = schema.Lookup(L"additionalProperties");
        if ((additional.ValueType() == mcp::Type::Boolean && !additional.GetBoolean()) ||
            (additional.ValueType() == mcp::Type::Object && !Matches(entry.Value(), additional.GetObject(), depth + 1))) return false;
      }
    }
  }
  return true;
}

inline bool KnownKeys(const Obj& args, const Obj& schema) { return Matches(args, schema); }

#include "settings_api.hpp"

inline std::wstring Field(const Obj& object, const wchar_t* key) {
  std::wstring value;
  TryGetString(object, key, value);
  return value;
}

inline std::wstring Label(const CatalogFetch& catalog, const Obj& object, const std::wstring& fallback) {
  auto name = ResolveLabel(catalog, Field(object, L"label"));
  return name.empty() || name[0] == L'$' ? fallback : name;
}

inline thread_local bool manually_disconnected = false;

inline Obj Connection(BridgeContext& ctx) {
  Obj result;
  const auto catalog = FetchCatalog(ctx);
  bool alive = false;
  if (catalog.ok) {
    const auto response = Upstream(ctx, HttpExchange{"GET", "/api/heartbeat", {}});
    Obj data;
    bool ok = false;
    alive = response.http_ok() && ParseJsonObject(response.body, data) &&
            TryGetBool(data, L"ok", ok) && ok;
    if (alive) {
      InsertStr(result, L"version", catalog.project_version);
      Array tasks;
      if (TryGetArray(catalog.iface, L"task", tasks)) InsertInt(result, L"taskCount", tasks.Size());
      Obj options;
      if (TryGetObject(catalog.iface, L"option", options)) InsertInt(result, L"optionCount", options.Size());
    }
  }
  InsertBool(result, L"serviceConnected", alive);
  if (alive) {
    const auto nativeHost=native::Fetch(ctx);
    unsigned mapped = 0;
    for (const auto& method : nativeHost.methods)
      if (method.GetObject().GetNamedBoolean(L"callable", false)) ++mapped;
    InsertInt(result,L"nativeCommandCount",nativeHost.methods.Size());
    InsertInt(result,L"nativeMappedCount",mapped);
    InsertBool(result,L"nativeMetadataOnly",mapped == 0);
    InsertBool(result,L"hostFilesChanged",false);
  }
  const auto injected = runtime::ProbeBridge();
  const bool injected_alive = injected.reachable && injected.policy_ok && injected.image_ok;
  InsertBool(result, L"connected", alive && injected_alive);
  if (manually_disconnected) InsertBool(result, L"enabled", false);
  if (alive && !injected_alive) InsertStrUtf8(result, L"reason", "MaaEnd 已打开，请点击连接。");
  InsertBool(result, L"nativeConnected", injected_alive);
  InsertBool(result, L"injected", injected_alive);
  if (injected.reachable) {
    InsertInt(result, L"injectedHostPid", static_cast<long long>(injected.connection.target_pid));
    InsertInt(result, L"injectedPort", injected.connection.port);
    if (injected.status.HasKey(L"frameworkVersion"))
      result.Insert(L"frameworkVersion", injected.status.Lookup(L"frameworkVersion"));
    if (injected.status.HasKey(L"methodCount"))
      result.Insert(L"runtimeMethodCount", injected.status.Lookup(L"methodCount"));
    if (injected.status.HasKey(L"callableCount"))
      result.Insert(L"runtimeCallableCount", injected.status.Lookup(L"callableCount"));
    if (injected.status.HasKey(L"catalogVersion"))
      result.Insert(L"runtimeCatalogVersion", injected.status.Lookup(L"catalogVersion"));
    InsertStrUtf8(result, L"bridgeVersion", runtime_policy::kBridgeVersion);
  }
  if (!injected.error.empty()) InsertStrUtf8(result, L"injectedError", injected.error);
  InsertStrUtf8(result, L"mode", injected_alive ? "injected-bridge" : "official-http");
  if (!alive) InsertStrUtf8(result, L"reason", "请启动 MaaEnd 并开启本机 Web 服务。");
  return result;
}

// 目标只从本次宿主声明绑定，参数不能替换选项名或底层地址。
enum class Reader { Health, Task, Start, Option, SettingRead, SettingWrite, ConfigRead, ConfigWrite, Definition, Status, Instances, Search, Describe, Tool, Native, Runtime, None };
struct Method {
  std::wstring id, title, group, summary;
  Reader reader;
  Obj declaration;
  std::wstring effect = L"readOnly";
  bool isRuntime = false;
  bool IsTool() const { return id.starts_with(L"tool."); }
  bool IsNative() const { return id.starts_with(L"native."); }
  bool IsRuntime() const { return isRuntime; }
  std::wstring Key() const {
    if (reader == Reader::SettingRead || reader == Reader::SettingWrite) {
      auto begin=id.find(L'.')+1;
      return id.substr(begin,id.size()-begin-4);
    }
    return id.substr(id.find(L'.') + 1);
  }
  std::wstring Source() const {
    if (reader == Reader::ConfigRead || reader == Reader::ConfigWrite) return Field(declaration, L"source");
    if (IsTool()) return L"adapter:tools/list";
    if (IsNative() || IsRuntime()) return Field(declaration, L"source");
    return reader == Reader::Health ? L"runtime:/api/interface + /api/heartbeat"
                                    : L"runtime:/api/interface";
  }
};

inline std::vector<Method> Methods(const CatalogFetch& catalog, const native::Host& host, const runtime::Host& injected) {
  std::vector<Method> methods;
  for (const auto& value : Array::Parse(ToH(kMaaConfigFields))) {
    const auto field = value.GetObject();
    const auto scope = Field(field, L"scope"), key = Field(field, L"key");
    const auto prefix = scope + L".settings." + key;
    const auto group = scope == L"app" ? L"appSettings" : scope == L"instance" ? L"instanceSettings" : L"projectSettings";
    const auto purpose = Field(field, L"description");
    methods.push_back({prefix + L".get", key, group, L"读取设置及保存修订。" + purpose, Reader::ConfigRead, field});
    if (field.GetNamedBoolean(L"writable", false))
      methods.push_back({prefix + L".set", key, group, L"按修订保存单项设置并完整回读。" + purpose, Reader::ConfigWrite, field, L"localWrite"});
  }
  std::set<std::wstring> owned;
  auto collect = [&](const Obj& definition) {
    for (const auto& key : StringArray(definition,L"option")) owned.insert(key);
  };
  for (const std::wstring kind : {L"controller",L"resource",L"pretask"}) {
    const std::wstring group=kind==L"controller"?L"控制器":kind==L"resource"?L"资源":L"前置任务";
    auto disclose = [&](const Obj& def) {
      const auto id=Field(def,L"name");
      if (id.empty()) return;
      if (kind!=L"pretask") collect(def);
      const auto title=Label(catalog,def,id);
      auto text=ResolveLabel(catalog,Field(def,L"description"));
      if (text.empty() || text.front()==L'$') text=title;
      methods.push_back({kind+L"."+id,title,group,L"查看"+group+L"的适用范围和选项。"+text,Reader::Definition,def});
    };
    Array definitions;
    Obj named;
    if (TryGetArray(catalog.iface,kind,definitions)) {
      for (const auto& v:definitions) if (v.ValueType()==mcp::Type::Object) disclose(v.GetObject());
    } else if (TryGetObject(catalog.iface,kind,named)) {
      for (const auto& v:named) if (v.Value().ValueType()==mcp::Type::Object) disclose(v.Value().GetObject());
    }
  }
  methods.push_back({L"connection.status", L"MaaEnd 连接状态", L"运行状态",
                     L"核对当前项目、版本及服务心跳，读取任务与选项数量。", Reader::Health, Obj{}});
  Array tasks;
  if (TryGetArray(catalog.iface, L"task", tasks)) {
    std::map<std::wstring, unsigned> names;
    for (const auto& value : tasks)
      if (value.ValueType() == mcp::Type::Object) ++names[Field(value.GetObject(), L"name")];
    for (const auto& value : tasks) {
      if (value.ValueType() != mcp::Type::Object) continue;
      const auto def = value.GetObject();
      const auto name = Field(def, L"name");
      if (name.empty()) continue;
      collect(def);
      const auto count = StringArray(def, L"option").size();
      auto purpose=ResolveLabel(catalog,Field(def,L"description"));
      if (purpose.empty() || purpose.front()==L'$') purpose=Label(catalog,def,name);
      methods.push_back({L"task." + name, Label(catalog, def, name), L"任务声明",
                         L"查看任务 " + name + L" 的适用范围和 " + std::to_wstring(count) +
                             L" 个直接选项，不启动任务。"+purpose, Reader::Task, def});
      if (name.size() <= 200 && names.at(name) == 1 && !names.contains(name + L".start")) {
        methods.push_back({L"task." + name + L".start", Label(catalog, def, name), L"tasks",
                           L"按实例已保存的配置启动单个任务 " + name + L"。同名选中条目须指定 selectedTaskId。"+purpose,
                           Reader::Start, def, L"gameWrite"});
      }
    }
  }
  Obj options;
  if (TryGetObject(catalog.iface, L"option", options)) {
    auto global=StringArray(catalog.iface,L"global_option");
    // 先沿声明的所有分支计算可达范围，再由读取或保存时的具体实例收窄。
    std::vector<std::wstring> pending(owned.begin(),owned.end());
    while (!pending.empty()) {
      auto key=std::move(pending.back()); pending.pop_back();
      Obj definition;
      if (!TryGetObject(options,key,definition)) continue;
      for (auto choice:definition.GetNamedArray(L"cases",Array{})) {
        if (choice.ValueType()!=mcp::Type::Object) continue;
        for (auto child:StringArray(choice.GetObject(),L"option"))
          if (owned.insert(child).second) pending.push_back(child);
      }
    }
    for (const auto& entry : options) {
      if (entry.Value().ValueType() != mcp::Type::Object || entry.Key().empty()) continue;
      const std::wstring key(entry.Key());
      const auto def = entry.Value().GetObject();
      const auto title=Label(catalog,def,key);
      auto purpose=ResolveLabel(catalog,Field(def,L"description"));
      if (purpose.empty() || purpose.front()==L'$') purpose=title;
      if (key.size()<=500 && std::find(global.begin(),global.end(),key)!=global.end()) {
        methods.push_back({L"global."+key+L".get",title,L"settings",
          L"读取适用于所有实例的「"+title+L"」与修订。"+purpose,Reader::SettingRead,def});
        if (OptionShape(def)) methods.push_back({L"global."+key+L".set",title,L"settings",
          L"更改所有实例共用的「"+title+L"」，按修订保存并回读。"+purpose,Reader::SettingWrite,def,L"localWrite"});
      }
      if (key.size()<=500 && owned.contains(key)) {
        methods.push_back({L"setting."+key+L".get",title,L"settings",
          L"读取所选任务条目中「"+title+L"」的已保存值和修订。"+purpose, Reader::SettingRead,def});
        if (OptionShape(def)) methods.push_back({L"setting."+key+L".set",title,L"settings",
          L"仅修改所选条目的「"+title+L"」，按当前修订保存并回读。"+purpose,Reader::SettingWrite,def,L"localWrite"});
      }
      methods.push_back({L"option." + key, Label(catalog, def, key), L"选项声明",
                         L"查看 " + key + L" 的 " + EffectiveOptionType(def) + L" 类型约束和关联任务。"+purpose,
                         Reader::Option, def});
    }
  }

  // 与 tools/list 同源的构建期契约包含业务工具的原始输入模式及权限类别。
  const auto contracts = Array::Parse(ToH(disclosure::kContracts));
  for (const auto& value : contracts) {
    const auto def = value.GetObject();
    const auto id = Field(def, L"id"), effect = Field(def, L"effect");
    if (!id.starts_with(L"tool.") || Field(def, L"kind") != L"tool") continue;
    Reader reader = Reader::Tool;
    methods.push_back({id, Field(def, L"title"), L"适配器工具", Field(def, L"summary"),
                       reader, def, effect});
  }
  std::set<std::wstring> injectedIds;
  for (const auto& value : injected.methods) {
    const auto method = value.GetObject();
    injectedIds.insert(Field(method, L"methodId"));
  }
  for (const auto& value : host.methods) {
    const auto method = value.GetObject();
    if (injectedIds.contains(Field(method, L"methodId"))) continue;
    methods.push_back({Field(method,L"methodId"),Field(method,L"displayName"),L"本体 · " + Field(method,L"group"),
      Field(method,L"summary"),method.GetNamedBoolean(L"callable",false) ? Reader::Native : Reader::None,
      method,Field(method,L"effect")});
  }
  for (const auto& value : injected.methods) {
    const auto method = value.GetObject();
    const bool callable = method.GetNamedBoolean(L"callable", false);
    Method entry{Field(method, L"methodId"), Field(method, L"displayName"), Field(method, L"group"),
                 Field(method, L"summary"), callable ? Reader::Runtime : Reader::None,
                 method, Field(method, L"effect")};
    entry.isRuntime = true;
    methods.push_back(std::move(entry));
  }
  return methods;
}

inline std::string ApiVersion(const CatalogFetch& catalog, const native::Host& host, const runtime::Host& injected) {
  return Sha256Hex(catalog.hash + disclosure::kContractVersion + host.version + kMaaConfigVersion + injected.catalogVersion);
}

inline Obj Summary(const Method& method, const CatalogFetch& catalog) {
  Obj item;
  InsertStr(item, L"methodId", method.id);
  InsertStr(item, L"displayName", method.title);
  InsertStr(item, L"group", method.group);
  InsertStr(item, L"summary", method.summary);
  InsertStr(item, L"effect", method.effect);
  InsertStr(item, L"source", method.Source());
  InsertStrUtf8(item, L"catalogVersion", catalog.hash);
  if (method.reader == Reader::ConfigRead || method.reader == Reader::ConfigWrite) {
    InsertBool(item, L"writable", method.declaration.GetNamedBoolean(L"writable", false));
    InsertBool(item, L"sensitive", method.declaration.GetNamedBoolean(L"sensitive", false));
    InsertBool(item, L"requiresRestart", method.declaration.GetNamedBoolean(L"requiresRestart", false));
    InsertStrUtf8(item, L"schemaSource", "MXU:配置类型声明");
    if (method.declaration.HasKey(L"writeTool")) item.Insert(L"writeTool", method.declaration.Lookup(L"writeTool"));
  }
  InsertBool(item, L"callable", method.reader != Reader::None);
  InsertStr(item, L"executionMode", method.reader == Reader::None ? L"metadata" :
      method.effect == L"readOnly" ? L"api.read" : L"api.invoke");
  if (method.IsNative() && method.reader == Reader::None) {
    InsertStr(item,L"unavailableReason",L"仅在桌面进程内注册，当前本机服务没有对应执行契约。");
    if (method.declaration.HasKey(L"relatedMethod")) item.Insert(L"relatedMethod",method.declaration.Lookup(L"relatedMethod"));
    InsertBool(item,L"metadataOnly",true);
  }
  if (method.reader == Reader::Native) {
    InsertStr(item,L"transport",L"official-http");
    InsertBool(item,L"metadataOnly",false);
    if (method.declaration.HasKey(L"relatedMethod")) item.Insert(L"relatedMethod",method.declaration.Lookup(L"relatedMethod"));
  }
  if (method.IsRuntime()) {
    InsertStr(item,L"transport",L"injected-bridge");
    InsertBool(item,L"metadataOnly",method.reader == Reader::None);
    if (method.reader == Reader::None)
      InsertStr(item,L"unavailableReason",Field(method.declaration,L"unavailableReason").empty() ?
          L"该本体接口当前不可调用。" : Field(method.declaration,L"unavailableReason"));
    if (method.declaration.HasKey(L"module")) item.Insert(L"module",method.declaration.Lookup(L"module"));
    if (method.declaration.HasKey(L"signature")) item.Insert(L"signature",method.declaration.Lookup(L"signature"));
  }
  if (method.IsTool()) {
    const auto tool = Field(method.declaration.GetNamedObject(L"agentCall"), L"tool");
    InsertStr(item, L"tool", tool);
    InsertStrUtf8(item, L"contractVersion", disclosure::kContractVersion);
    if (method.reader == Reader::None)
      InsertStr(item, L"unavailableReason", L"仅可按原权限和前置条件使用专用工具 " + tool + L"。");
  }
  return item;
}

inline Obj Search(const CatalogFetch& catalog, const Obj& args, const native::Host& host, const runtime::Host& injected) {
  CatalogPage page;
  std::wstring query, group;
  if ((args.HasKey(L"query") && (!TryGetString(args, L"query", query) || query.size() > 200)) ||
      (args.HasKey(L"group") && (!TryGetString(args, L"group", group) || group.size() > 64)) ||
      !page.Parse(args, 25)) return MakeError("invalid_request", "请检查关键字、分组与分页参数。");
  query = Lower(query);
  std::map<std::wstring, unsigned> counts;
  unsigned total = 0;
  Array items, groups;
  for (const auto& method : Methods(catalog, host, injected)) {
    const bool hostOnly=group.empty() || group==L"host";
    if (hostOnly && (method.IsTool() || method.IsNative() || method.IsRuntime() || method.reader==Reader::Health)) continue;
    if (!query.empty()) {
      auto text = method.id + L" " + method.title + L" " + method.summary + L" " + method.group;
      if (!method.IsTool()) {
        text += L" " + Field(method.declaration, L"entry") + L" " +
                ResolveLabel(catalog, Field(method.declaration, L"description"));
      }
      if (Lower(text).find(query) == std::wstring::npos) continue;
    }
    ++counts[method.group];
    if (!hostOnly && group != method.group && !(group == L"runtime" && (method.IsNative() || method.IsRuntime())) &&
        !(group == L"settings" && (method.reader == Reader::ConfigRead || method.reader == Reader::ConfigWrite))) continue;
    if (total++ < page.offset || items.Size() >= page.limit) continue;
    auto item=Summary(method,catalog); InsertStrUtf8(item,L"catalogVersion",ApiVersion(catalog,host,injected)); items.Append(item);
  }
  for (const auto& [name, count] : counts) {
    Obj entry;
    InsertStr(entry, L"id", name);
    InsertInt(entry, L"count", count);
    groups.Append(entry);
  }
  auto result = MakeOk();
  page.Describe(result, total, items.Size());
  result.Insert(L"groups", groups);
  result.Insert(L"items", items);
  InsertStrUtf8(result, L"catalogVersion", ApiVersion(catalog,host,injected));
  InsertStrUtf8(result, L"contractVersion", disclosure::kContractVersion);
  InsertStr(result, L"hostVersion", catalog.project_version);
  return result;
}

inline Obj Schema(const Method& method) {
  if (method.IsRuntime()) return method.declaration.GetNamedObject(L"inputSchema");
  if (method.reader == Reader::ConfigRead || method.reader == Reader::ConfigWrite)
    return ConfigFieldSchema(method.declaration, method.reader == Reader::ConfigWrite);
  if (method.reader == Reader::SettingRead) return SettingSchema(false,method.id.starts_with(L"global."));
  if (method.reader == Reader::SettingWrite) {
    auto schema=SettingSchema(true,method.id.starts_with(L"global."));
    schema.GetNamedObject(L"properties").Insert(L"value",OptionShape(method.declaration));
    return schema;
  }
  if (method.reader == Reader::Start) return TaskStartSchema();
  if (method.IsNative()) return method.declaration.GetNamedObject(L"inputSchema");
  if (method.IsTool()) return method.declaration.GetNamedObject(L"agentCall").GetNamedObject(L"inputSchema");
  if (method.reader == Reader::Option) {
    return Obj::Parse(LR"({"type":"object","properties":{
      "offset":{"type":"integer","minimum":0,"maximum":1000000,"description":"候选项起始位置，从 0 开始。"},
      "limit":{"type":"integer","minimum":1,"maximum":50,"description":"每页候选项数量，默认 30。"}
    },"additionalProperties":false})");
  }
  auto schema = Obj::Parse(kNoArgs);
  if (method.reader == Reader::Task) {
    Array keys;
    for (const auto& key : StringArray(method.declaration, L"option"))
      keys.Append(Val::CreateStringValue(key));
    if (keys.Size()) {
      Obj option;
      InsertStr(option, L"type", L"string");
      InsertStr(option, L"description", L"只查看指定的直接选项，省略时列出本任务的全部直接选项。");
      option.Insert(L"enum", keys);
      schema.GetNamedObject(L"properties").Insert(L"option", option);
    }
  }
  return schema;
}

inline Obj TaskParameters(const CatalogFetch& catalog, const Method& method, const Obj& args) {
  const auto name = method.Key();
  auto out = MakeOk();
  InsertStr(out, L"kind", L"task");
  InsertStr(out, L"name", name);
  InsertStr(out, L"label", method.title);
  InsertStrUtf8(out, L"catalogHash", catalog.hash);
  InsertStr(out, L"description", ResolveLabel(catalog, Field(method.declaration, L"description")));
  for (const auto field : {L"entry", L"group", L"controller", L"resource"}) {
    if (const auto value = method.declaration.TryLookup(field)) out.Insert(field, value);
  }
  Array options;
  const auto filter = Field(args, L"option");
  for (const auto& key : StringArray(method.declaration, L"option")) {
    if (args.HasKey(L"option") && filter != key) continue;
    Obj def;
    if (!GetOptionDef(catalog, key, def)) continue;
    Obj item;
    InsertStr(item, L"key", key);
    InsertStr(item, L"methodId", L"option." + key);
    InsertStr(item, L"type", EffectiveOptionType(def));
    InsertStr(item, L"label", Label(catalog, def, key));
    if (args.HasKey(L"option")) out.Insert(L"option", DescribeOption(catalog, key, def, CatalogPage{}));
    options.Append(item);
  }
  if (args.HasKey(L"option") && !options.Size())
    return MakeError("invalid_request", "指定选项不在本任务的直接选项中。");
  out.Insert(L"options", options);
  return out;
}

inline Array Lines(const std::wstring& line) {
  Array lines;
  lines.Append(Val::CreateStringValue(line));
  return lines;
}

inline Obj Describe(const CatalogFetch& catalog, const Method& method, const Obj& schema) {
  auto out = Summary(method, catalog);
  out.Insert(L"inputSchema", schema);
  if (method.IsNative()) {
    for (const auto key : {L"hostSummary",L"hostInputSchema",L"returnType"})
      if (method.declaration.HasKey(key)) out.Insert(key,method.declaration.Lookup(key));
  }
  InsertStr(out, L"hostVersion", catalog.project_version);
  const auto required = StringArray(schema, L"required");
  Array parameters;
  for (const auto& entry : schema.GetNamedObject(L"properties")) {
    const auto prop = entry.Value().GetObject();
    const std::wstring name(entry.Key());
    Obj parameter;
    InsertStr(parameter, L"name", name);
    InsertStr(parameter, L"type", Field(prop, L"type"));
    InsertStr(parameter, L"description", Field(prop, L"description"));
    InsertBool(parameter, L"required", std::find(required.begin(), required.end(), name) != required.end());
    parameters.Append(parameter);
  }
  out.Insert(L"parameters", parameters);
  if (method.reader == Reader::Task) out.Insert(L"declaration", TaskParameters(catalog, method, Obj{}));
  if (method.reader == Reader::Definition) {
    Obj declaration;
    for (auto key : {L"name",L"type",L"controller",L"resource",L"option",L"permission_required"})
      if (method.declaration.HasKey(key)) declaration.Insert(key,method.declaration.Lookup(key));
    out.Insert(L"declaration",declaration);
  }
  if (method.reader == Reader::Start) {
    InsertStr(out, L"taskName", Field(method.declaration, L"name"));
    InsertStr(out, L"declarationId", L"task." + Field(method.declaration, L"name"));
  }
  if (method.reader == Reader::Option || method.reader == Reader::SettingRead || method.reader == Reader::SettingWrite)
    out.Insert(L"declaration", DescribeOption(catalog, method.Key(), method.declaration, CatalogPage{}));

  Obj guide, output;
  InsertStr(guide, L"title", method.title);
  InsertStr(guide, L"purpose", method.summary);
  InsertStr(guide, L"documentationSource", method.reader == Reader::ConfigRead || method.reader == Reader::ConfigWrite ? L"MXU 配置类型声明与条件保存契约" : method.IsNative() ? L"MXU 桌面命令注册表与本机服务源码" :
      method.IsTool() ? L"MaaEnd 适配器工具契约" : L"MaaEnd 实时接口声明");
  InsertStr(guide, L"sourceReference", method.Source());
  const bool readable = method.reader != Reader::None;
  const bool writes = method.effect != L"readOnly";
  guide.Insert(L"whenToUse", Lines(method.IsTool() ? L"需要核对专用工具的参数和权限类别时。" : method.summary));
  guide.Insert(L"preconditions", Lines(readable ? L"MaaEnd 本机服务可用，方法 ID 来自当前目录。"
                                                : Field(out, L"unavailableReason")));
  guide.Insert(L"sideEffects", Lines(writes ? L"此专用工具可能改变状态，须按原工具的权限和参数执行。"
                                             : L"此查询不会修改配置或启动任务。"));
  InsertStr(guide, L"resultMeaning", readable ? (writes ? L"按该入口的回执范围核对，任务受理后还需关联本次运行记录。" : L"返回所查询的状态或声明，任务声明不代表任务已经运行。")
                                             : L"目录只展示契约，执行结果以专用工具的回执为准。");
  InsertStr(guide, L"verification", L"软件更新或选项发生变化后，重新读取目录核对版本和参数。");
  InsertStr(guide, L"rollback", writes ? L"更改前请核实原工具支持的恢复方式。" : L"无需恢复。");
  Array examples;
  if (readable && required.empty()) examples.Append(Obj{});
  guide.Insert(L"examples", examples);
  out.Insert(L"guide", guide);
  InsertStr(output, L"type", L"object");
  out.Insert(L"outputSchema", output);
  return out;
}

// 由与 tools/list 相同的声明生成，可以在未连接前发现并读取完整工具契约。
inline Obj Registered(const Obj& args, bool search) {
  CatalogPage page;
  if (search && !page.Parse(args, 25)) return MakeError("invalid_request", "请检查分页范围。");
  const auto query = Lower(Field(args, L"query"));
  const auto requested = Field(args, L"methodId");
  const auto policies = Obj::Parse(ToH(disclosure::kToolPolicies));
  unsigned total = 0;
  Array items;
  Obj detail{nullptr};
  auto append = [&](const std::wstring& name, const std::wstring& title, const std::wstring& description, const Obj& schema) {
    const auto id = L"registered." + name;
    if (search ? Lower(id + L" " + title + L" " + description).find(query) == std::wstring::npos : id != requested) return;
    if (search && (total++ < page.offset || items.Size() >= page.limit)) return;
    Obj entry;
    InsertStr(entry,L"methodId",id);
    InsertStr(entry,L"tool",name);
    InsertStr(entry,L"agentTool",L"plugin.maaend." + name);
    InsertStr(entry,L"summary",description);
    InsertStr(entry,L"displayName",title.empty() ? name : title);
    InsertStr(entry,L"group",L"tools");
    InsertStr(entry,L"source",L"tools/list");
    InsertStr(entry,L"executionMode",L"tools/call");
    InsertBool(entry,L"callable",true);
    const auto policy = policies.GetNamedObject(name);
    entry.Insert(L"effect",policy.Lookup(L"effect"));
    if (!search) {
      entry.Insert(L"policy",policy);
      entry.Insert(L"inputSchema",schema);
      Obj guide;
      InsertStr(guide,L"purpose",description);
      InsertStr(guide,L"sourceReference",L"tools/list");
      InsertStr(guide,L"verification",Field(policy,L"effect")==L"readOnly" ?
          L"查询仅证明当次读取的内容。用实例、修订和时间区分不同来源。" :
          L"按本次工具契约核对提交与回读，结果未知时禁止重发。");
      entry.Insert(L"guide",guide);
      detail=entry;
    } else items.Append(entry);
  };
  for (auto value : Array::Parse(ToH(disclosure::kMcpBindings))) {
    const auto tool = value.GetObject().GetNamedObject(L"tool");
    append(Field(tool,L"name"),Field(tool,L"title"),Field(tool,L"description"),tool.GetNamedObject(L"inputSchema"));
  }
  for (const auto& tool : kTools)
    append(ToW(tool.name),L"",ToW(tool.description),std::string_view(tool.name)=="api.invoke" ? InvokeSchema() : Obj::Parse(tool.schema));
  if (!search) return detail ? detail : MakeError("not_found","没有登记这个工具。");
  auto result=MakeOk();
  page.Describe(result,total,items.Size());
  result.Insert(L"items",items);
  return result;
}

}  // namespace maaend::direct
#include "desktop.hpp"
namespace maaend::direct {

inline Obj Invoke(BridgeContext& ctx, const std::string& name, const Obj& args) {
  if (name == "connection.status") return Connection(ctx);
  if (name == "connection.connect") {
    manually_disconnected = false;
    return ConnectDesktop(ctx, args);
  }
  if (name == "connection.disconnect") {
    manually_disconnected = true;
    auto probe = runtime::ProbeBridge();
    if (probe.reachable) {
      submission_possible = true;
      auto reply = runtime::BridgeRequest(probe.connection, "/bridge/stop", Obj{}, 5000, true);
      if (reply.HasKey(L"error")) return reply;
      for (int step=0; step<12 && runtime::ProbeBridge().reachable; ++step) Sleep(150);
      if (runtime::ProbeBridge().reachable) return MakeError("disconnect_pending", "MaaEnd 正在断开，请稍后查看连接状态。");
    }
    return Obj::Parse(LR"({"connected":false,"enabled":false})");
  }
  const bool search = name == "connection.catalog" || name == "api.search";
  const auto id = Field(args, L"methodId");
  if ((search && Field(args,L"group")==L"tools") ||
      ((name=="api.describe" || name=="connection.describe") && id.starts_with(L"registered.")))
    return Registered(args, search);
  if (!search && (id.empty() || id.size() > 512))
    return MakeError("invalid_request", "请输入当前目录中的方法 ID。");
  Obj input;
  if (args.HasKey(L"arguments") && !TryGetObject(args, L"arguments", input))
    return MakeError("invalid_request", "arguments 必须为对象。");
  if (name == "api.read" && id == L"connection.status" && !input.Size()) return Connection(ctx);
  const auto catalog = FetchCatalog(ctx);
  if (!catalog.ok) return catalog.error;
  const auto host = native::Fetch(ctx);
  const auto injected = runtime::Fetch(ctx);
  if (search) return Search(catalog, args, host, injected);
  for (const auto& method : Methods(catalog, host, injected)) {
    if (method.id != id) continue;
    const auto schema = Schema(method);
    if (method.IsRuntime() && (name == "api.describe" || name == "connection.describe")) {
      auto result = runtime::Describe(ctx, method.id, injected);
      if (result.HasKey(L"error")) return result;
      if (result.HasKey(L"ok")) result.Remove(L"ok");
      InsertStrUtf8(result, L"catalogVersion", ApiVersion(catalog,host,injected));
      InsertStr(result, L"hostVersion", catalog.project_version);
      return result;
    }
    if (name == "api.describe" || name == "connection.describe") {
      auto result=Describe(catalog,method,schema); InsertStrUtf8(result,L"catalogVersion",ApiVersion(catalog,host,injected)); return result;
    }
    if (name == "api.invoke" && Field(args,L"catalogVersion") != ToW(ApiVersion(catalog,host,injected))) return MakeError("catalog_conflict","本体或配置目录已变化，请重新读取契约。");
    if (name != "api.read" && name != "api.invoke") return MakeError("invalid_request","未知调用入口");
    if (name == "api.read" && method.effect != L"readOnly") return MakeError("write_requires_invoke","此接口属于写入，本次读取未执行。只查询参数或用法请使用 api.describe；用户明确要求执行时才使用 api.invoke。");
    if (name == "api.invoke" && method.effect == L"readOnly") return MakeError("read_requires_read","此接口只读，请使用 api.read；本次没有派发写入。");
    if (method.reader == Reader::None) {
      if (method.IsRuntime()) {
        const auto reason = Field(method.declaration, L"unavailableReason");
        return MakeError("not_callable", reason.empty() ? "该本体接口当前不可调用。" : ToUtf8(reason));
      }
      return MakeError("desktop_only","该命令没有对应的本机服务执行契约。");
    }
    if (!KnownKeys(input, schema)) return MakeError("invalid_request", "参数不在当前方法的输入契约内。");
    switch (method.reader) {
      case Reader::ConfigRead:
      case Reader::ConfigWrite:
        return ConfigField(ctx, catalog, method.declaration, input, method.reader == Reader::ConfigWrite);
      case Reader::SettingRead:
      case Reader::SettingWrite:
        if (method.id.starts_with(L"global.")) return GlobalSetting(ctx,catalog,method.Key(),method.declaration,input,method.reader==Reader::SettingWrite);
        return Setting(ctx,catalog,method.Key(),method.declaration,input,method.reader==Reader::SettingWrite);
      case Reader::Native: return native::Invoke(ctx,host,catalog,method.id,input);
      case Reader::Runtime: return runtime::Call(ctx,injected,method.id,method.effect,input,name=="api.invoke");
      case Reader::Tool: {
        auto bindings=Array::Parse(ToH(disclosure::kMcpBindings));
        for (auto value:bindings) {auto binding=value.GetObject();if(Field(binding.GetNamedObject(L"tool"),L"name")==method.Key())return Dispatch(ctx,ToUtf8(Field(binding,L"path")),input);}
        return MakeError("not_found","本接口没有登记原生调用入口");
      }
      case Reader::Start: {
        InsertStr(input, L"taskName", Field(method.declaration, L"name"));
        InsertStrUtf8(input, L"catalogHash", catalog.hash);
        return Dispatch(ctx, "/invoke", input);
      }
      case Reader::Task: return TaskParameters(catalog, method, input);
      case Reader::Definition: return Describe(catalog,method,schema).GetNamedObject(L"declaration");
      case Reader::Option: {
        CatalogPage page;
        if (!page.Parse(input, 30)) return MakeError("invalid_request", "请检查选项分页范围。");
        return DescribeOption(catalog, method.Key(), method.declaration, page);
      }
      case Reader::Status: return HandleStatus(ctx, input);
      case Reader::Instances: return HandleRead(ctx, input);
      case Reader::Search: return HandleCatalogSearch(ctx, input);
      case Reader::Describe: return HandleCatalogDescribe(ctx, input);
      default: return MakeError("invalid_request", "连接状态不接受参数。");
    }
  }
  return MakeError("not_found", "当前 MaaEnd 目录中没有该方法。");
}
}  // namespace maaend::direct
