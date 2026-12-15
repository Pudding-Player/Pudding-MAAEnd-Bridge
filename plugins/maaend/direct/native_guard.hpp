// 只保护插件使用的本机调试端口；规则限定当前 Windows 用户和插件程序。
#pragma once
#include <winsock2.h>
#include <windows.h>
#include <objbase.h>
#include <fwpmu.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include "../bridge/maaend_bridge_core.h"
#pragma comment(lib,"fwpuclnt.lib")
#pragma comment(lib,"advapi32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")

namespace maaend::native_guard {
using Obj=json::JsonObject;using Array=json::JsonArray;using Val=json::JsonValue;
inline constexpr wchar_t kName[]=L"Pudding MaaEnd native channel";
inline std::filesystem::path StatePath(){wchar_t root[32768]{};auto n=GetEnvironmentVariableW(L"PUDDING_PLUGIN_DATA_DIR",root,32768);if(!n||n>=32768)return {};auto path=std::filesystem::path(root);return path.is_absolute()?path/L"native-channel.json":std::filesystem::path{};}
inline Obj Read(){auto path=StatePath();if(path.empty())return {};std::ifstream file(path,std::ios::binary);std::string bytes((std::istreambuf_iterator<char>(file)),{});Obj out;if(bytes.size()>32768||!ParseJsonObject(bytes,out))return {};return out;}
inline bool Write(const Obj& state){auto path=StatePath();if(path.empty())return false;std::filesystem::create_directories(path.parent_path());auto pending=path;pending+=L".pending";{std::ofstream file(pending,std::ios::binary|std::ios::trunc);file<<Stringify(state);if(!file.good())return false;}return MoveFileExW(pending.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;}
inline std::wstring GuidText(const GUID& guid){wchar_t text[64]{};StringFromGUID2(guid,text,64);return text;}
inline bool GuidOf(const std::wstring& text,GUID& guid){return SUCCEEDED(CLSIDFromString(text.c_str(),&guid));}
inline std::wstring UserSid(){HANDLE token=nullptr;if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return {};DWORD bytes=0;GetTokenInformation(token,TokenUser,nullptr,0,&bytes);std::vector<unsigned char> buffer(bytes);bool ok=GetTokenInformation(token,TokenUser,buffer.data(),bytes,&bytes);CloseHandle(token);if(!ok)return {};LPWSTR text=nullptr;if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid,&text))return {};std::wstring out(text);LocalFree(text);return out;}
inline std::wstring SelfImage(){wchar_t file[32768]{};GetModuleFileNameW(nullptr,file,32768);return file;}
inline bool Protect(unsigned port,Obj& state){
 HANDLE engine=nullptr;if(FwpmEngineOpen0(nullptr,RPC_C_AUTHN_WINNT,nullptr,nullptr,&engine)!=ERROR_SUCCESS)return false;
 GUID layerKey{};CoCreateGuid(&layerKey);FWPM_SUBLAYER0 layer{};layer.subLayerKey=layerKey;layer.displayData.name=const_cast<wchar_t*>(kName);layer.weight=0x7fff;
 auto status=FwpmTransactionBegin0(engine,0);if(status==ERROR_SUCCESS)status=FwpmSubLayerAdd0(engine,&layer,nullptr);
 FWP_BYTE_BLOB* app=nullptr;PSECURITY_DESCRIPTOR user=nullptr;DWORD sdBytes=0;auto sid=UserSid();auto sddl=L"D:(A;;CC;;;"+sid+L")";
 if(status==ERROR_SUCCESS)status=FwpmGetAppIdFromFileName0(SelfImage().c_str(),&app);
 if(status==ERROR_SUCCESS&&!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&user,&sdBytes))status=GetLastError();
 FWP_BYTE_BLOB userBlob{sdBytes,reinterpret_cast<UINT8*>(user)};Array keys;
 for(const auto* target:{&FWPM_LAYER_ALE_AUTH_CONNECT_V4,&FWPM_LAYER_ALE_AUTH_CONNECT_V6})for(bool permit:{false,true})if(status==ERROR_SUCCESS){
  FWPM_FILTER_CONDITION0 conditions[5]{};
  conditions[0].fieldKey=FWPM_CONDITION_FLAGS;conditions[0].matchType=FWP_MATCH_FLAGS_ALL_SET;conditions[0].conditionValue.type=FWP_UINT32;conditions[0].conditionValue.uint32=FWP_CONDITION_FLAG_IS_LOOPBACK;
  conditions[1].fieldKey=FWPM_CONDITION_IP_REMOTE_PORT;conditions[1].matchType=FWP_MATCH_EQUAL;conditions[1].conditionValue.type=FWP_UINT16;conditions[1].conditionValue.uint16=static_cast<UINT16>(port);
  conditions[2].fieldKey=FWPM_CONDITION_IP_PROTOCOL;conditions[2].matchType=FWP_MATCH_EQUAL;conditions[2].conditionValue.type=FWP_UINT8;conditions[2].conditionValue.uint8=IPPROTO_TCP;
  conditions[3].fieldKey=FWPM_CONDITION_ALE_APP_ID;conditions[3].matchType=FWP_MATCH_EQUAL;conditions[3].conditionValue.type=FWP_BYTE_BLOB_TYPE;conditions[3].conditionValue.byteBlob=app;
  conditions[4].fieldKey=FWPM_CONDITION_ALE_USER_ID;conditions[4].matchType=FWP_MATCH_EQUAL;conditions[4].conditionValue.type=FWP_SECURITY_DESCRIPTOR_TYPE;conditions[4].conditionValue.sd=&userBlob;
  FWPM_FILTER0 filter{};CoCreateGuid(&filter.filterKey);filter.displayData.name=const_cast<wchar_t*>(kName);filter.layerKey=*target;filter.subLayerKey=layerKey;filter.action.type=permit?FWP_ACTION_PERMIT:FWP_ACTION_BLOCK;
  UINT64 weight=permit?0xf000000000000000ULL:0xe000000000000000ULL;filter.weight.type=FWP_UINT64;filter.weight.uint64=&weight;filter.numFilterConditions=permit?5:3;filter.filterCondition=conditions;
  status=FwpmFilterAdd0(engine,&filter,nullptr,nullptr);if(status==ERROR_SUCCESS)keys.Append(Val::CreateStringValue(GuidText(filter.filterKey)));
 }
 for(const auto* target:{&FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4,&FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6})if(status==ERROR_SUCCESS){
  FWPM_FILTER_CONDITION0 conditions[3]{};conditions[0].fieldKey=FWPM_CONDITION_FLAGS;conditions[0].matchType=FWP_MATCH_FLAGS_NONE_SET;conditions[0].conditionValue.type=FWP_UINT32;conditions[0].conditionValue.uint32=FWP_CONDITION_FLAG_IS_LOOPBACK;
  conditions[1].fieldKey=FWPM_CONDITION_IP_LOCAL_PORT;conditions[1].matchType=FWP_MATCH_EQUAL;conditions[1].conditionValue.type=FWP_UINT16;conditions[1].conditionValue.uint16=static_cast<UINT16>(port);
  conditions[2].fieldKey=FWPM_CONDITION_IP_PROTOCOL;conditions[2].matchType=FWP_MATCH_EQUAL;conditions[2].conditionValue.type=FWP_UINT8;conditions[2].conditionValue.uint8=IPPROTO_TCP;
  FWPM_FILTER0 filter{};CoCreateGuid(&filter.filterKey);filter.displayData.name=const_cast<wchar_t*>(kName);filter.layerKey=*target;filter.subLayerKey=layerKey;filter.action.type=FWP_ACTION_BLOCK;filter.weight.type=FWP_UINT8;filter.weight.uint8=15;filter.numFilterConditions=3;filter.filterCondition=conditions;
  status=FwpmFilterAdd0(engine,&filter,nullptr,nullptr);if(status==ERROR_SUCCESS)keys.Append(Val::CreateStringValue(GuidText(filter.filterKey)));
 }
 if(status==ERROR_SUCCESS)status=FwpmTransactionCommit0(engine);else FwpmTransactionAbort0(engine);
 if(app)FwpmFreeMemory0(reinterpret_cast<void**>(&app));if(user)LocalFree(user);FwpmEngineClose0(engine);
 if(status!=ERROR_SUCCESS)return false;
 InsertStr(state,L"scope",GuidText(layerKey));state.Insert(L"filters",keys);InsertStr(state,L"ownerSid",sid);InsertInt(state,L"port",port);InsertBool(state,L"protected",true);InsertStr(state,L"provider",SelfImage());return true;
}
inline bool Remove(const Obj& state){
 std::wstring sid;if(!TryGetString(state,L"ownerSid",sid)||sid!=UserSid())return false;
 HANDLE engine=nullptr;if(FwpmEngineOpen0(nullptr,RPC_C_AUTHN_WINNT,nullptr,nullptr,&engine)!=ERROR_SUCCESS)return false;bool ok=true;
 Array filters;if(TryGetArray(state,L"filters",filters))for(auto item:filters){GUID key{};if(!GuidOf(std::wstring(item.GetString()),key)){ok=false;continue;}FWPM_FILTER0* filter=nullptr;auto result=FwpmFilterGetByKey0(engine,&key,&filter);
  if(result==FWP_E_FILTER_NOT_FOUND)continue;if(result!=ERROR_SUCCESS){ok=false;continue;}bool ours=filter->displayData.name&&std::wstring(filter->displayData.name)==kName;FwpmFreeMemory0(reinterpret_cast<void**>(&filter));if(!ours){ok=false;continue;}result=FwpmFilterDeleteByKey0(engine,&key);if(result!=ERROR_SUCCESS)ok=false;
 }
 std::wstring scope;GUID key{};if(TryGetString(state,L"scope",scope)&&GuidOf(scope,key)){FWPM_SUBLAYER0* layer=nullptr;auto status=FwpmSubLayerGetByKey0(engine,&key,&layer);if(status==ERROR_SUCCESS){bool ours=layer->displayData.name&&std::wstring(layer->displayData.name)==kName;FwpmFreeMemory0(reinterpret_cast<void**>(&layer));if(ours&&FwpmSubLayerDeleteByKey0(engine,&key)!=ERROR_SUCCESS)ok=false;}}
 FwpmEngineClose0(engine);return ok;
}
inline bool SameProcess(HANDLE process,const Obj& state){FILETIME created,exited,kernel,user;if(!GetProcessTimes(process,&created,&exited,&kernel,&user))return false;return created.dwLowDateTime==static_cast<DWORD>(state.GetNamedNumber(L"createdLow",0))&&created.dwHighDateTime==static_cast<DWORD>(state.GetNamedNumber(L"createdHigh",0));}
inline int Watch(){auto state=Read();auto pid=static_cast<DWORD>(state.GetNamedNumber(L"pid",0));HANDLE process=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(process&&SameProcess(process,state))WaitForSingleObject(process,INFINITE);if(process)CloseHandle(process);if(!Remove(state))return 3;auto current=Read();if(current.GetNamedString(L"scope",L"")==state.GetNamedString(L"scope",L"")){InsertBool(state,L"protected",false);InsertBool(state,L"active",false);Write(state);}return 0;}
inline bool SpawnWatcher(Obj& state){auto current=Read();auto watcherPid=static_cast<DWORD>(current.GetNamedNumber(L"watcherPid",0));if(watcherPid){HANDLE running=OpenProcess(SYNCHRONIZE,FALSE,watcherPid);if(running){auto wait=WaitForSingleObject(running,0);CloseHandle(running);if(wait==WAIT_TIMEOUT)return true;}}
 auto executable=SelfImage();auto command=L"\""+executable+L"\" --native-guard";STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
 if(!CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW|CREATE_NEW_PROCESS_GROUP,nullptr,std::filesystem::path(executable).parent_path().c_str(),&startup,&process))return false;
 InsertInt(state,L"watcherPid",process.dwProcessId);CloseHandle(process.hThread);CloseHandle(process.hProcess);return Write(state);
}
inline void ResumeWatcher(){auto state=Read();if(!state.GetNamedBoolean(L"protected",false))return;auto pid=static_cast<DWORD>(state.GetNamedNumber(L"pid",0));if(!pid)return;HANDLE process=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);bool alive=process&&SameProcess(process,state)&&WaitForSingleObject(process,0)==WAIT_TIMEOUT;if(process)CloseHandle(process);if(alive)SpawnWatcher(state);else{if(!Remove(state)){InsertBool(state,L"cleanupPending",true);Write(state);return;}InsertBool(state,L"protected",false);InsertBool(state,L"active",false);Write(state);}}
} // namespace maaend::native_guard
