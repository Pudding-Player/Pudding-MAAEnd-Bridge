// 插件侧 WebView2/Tauri 运行时接入；宿主源码、EXE 和数据格式保持原样。
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <restartmanager.h>
#include <iphlpapi.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include "../bridge/winhttp_transport.h"
#include "generated/native_commands.hpp"
#include "native_guard.hpp"
#pragma comment(lib,"iphlpapi.lib")
#pragma comment(lib,"ws2_32.lib")
#pragma comment(lib,"rstrtmgr.lib")

namespace maaend::desktop {
using Obj=json::JsonObject; using Array=json::JsonArray; using Val=json::JsonValue;
struct Host {
 bool connected=false; DWORD pid=0; unsigned debug_port=0; std::filesystem::path executable; std::wstring socket_path; std::string version=kMaaDesktopVersion; Array methods=Array::Parse(ToH(kMaaDesktopCommands));
 Host(){methods.Append(Obj::Parse(LR"({"methodId":"native.job.get","displayName":"读取本体调用结果","group":"运行任务","effect":"readOnly","callable":true,"source":"plugin:WebView2 runtime","inputSchema":{"type":"object","properties":{"jobId":{"type":"string"}},"required":["jobId"],"additionalProperties":false}})"));methods.Append(Obj::Parse(LR"({"methodId":"native.job.release","displayName":"释放已结束的调用结果","group":"运行任务","effect":"hostCommand","callable":true,"source":"plugin:WebView2 runtime","inputSchema":{"type":"object","properties":{"jobId":{"type":"string"}},"required":["jobId"],"additionalProperties":false}})"));}
};
inline DWORD TcpOwner(unsigned port) {
 DWORD bytes=0; GetExtendedTcpTable(nullptr,&bytes,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0);
 std::vector<unsigned char> data(bytes); if(GetExtendedTcpTable(data.data(),&bytes,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0)!=NO_ERROR)return 0;
 auto* rows=reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(data.data());for(DWORD i=0;i<rows->dwNumEntries;++i)if(ntohs(static_cast<u_short>(rows->table[i].dwLocalPort))==port)return rows->table[i].dwOwningPid;return 0;
}
inline bool Descendant(DWORD child,DWORD parent) {
 HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(snapshot==INVALID_HANDLE_VALUE)return false;
 std::map<DWORD,DWORD> parents;PROCESSENTRY32W entry{};entry.dwSize=sizeof(entry);
 for(BOOL next=Process32FirstW(snapshot,&entry);next;next=Process32NextW(snapshot,&entry))parents[entry.th32ProcessID]=entry.th32ParentProcessID;
 CloseHandle(snapshot);for(int n=0;child&&n<16;++n){if(child==parent)return true;auto found=parents.find(child);if(found==parents.end())return false;child=found->second;}return false;
}
inline std::filesystem::path Image(DWORD pid) {
 HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!process)return {};
 wchar_t value[32768];DWORD length=32768;bool ok=QueryFullProcessImageNameW(process,0,value,&length);CloseHandle(process);
 return ok?std::filesystem::path(std::wstring(value,length)):std::filesystem::path{};
}
struct Socket {
 HINTERNET session=nullptr,connection=nullptr,request=nullptr,socket=nullptr;
 ~Socket(){if(socket){WinHttpWebSocketClose(socket,WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,nullptr,0);WinHttpCloseHandle(socket);}if(request)WinHttpCloseHandle(request);if(connection)WinHttpCloseHandle(connection);if(session)WinHttpCloseHandle(session);}
 bool Open(const Host& host,int timeout=30000){
  session=WinHttpOpen(L"Pudding MaaEnd Native",WINHTTP_ACCESS_TYPE_NO_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0);if(!session)return false;
  WinHttpSetTimeouts(session,3000,3000,3000,timeout);connection=WinHttpConnect(session,L"127.0.0.1",static_cast<INTERNET_PORT>(host.debug_port),0);if(!connection)return false;
  request=WinHttpOpenRequest(connection,L"GET",host.socket_path.c_str(),nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,0);if(!request)return false;
  DWORD disabled=WINHTTP_DISABLE_REDIRECTS;WinHttpSetOption(request,WINHTTP_OPTION_DISABLE_FEATURE,&disabled,sizeof(disabled));
  if(!WinHttpSetOption(request,WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET,nullptr,0)||!WinHttpSendRequest(request,WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0)||!WinHttpReceiveResponse(request,nullptr))return false;
  socket=WinHttpWebSocketCompleteUpgrade(request,0);return socket!=nullptr;
 }
 Obj Request(const Obj& command){
  auto text=Stringify(command);if(WinHttpWebSocketSend(socket,WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,text.data(),static_cast<DWORD>(text.size()))!=NO_ERROR)return MakeError("runtime_unreachable","本体通道没有接收请求");
  std::string message;char data[32768];auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
  while(std::chrono::steady_clock::now()<deadline){DWORD count=0;WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
   auto status=WinHttpWebSocketReceive(socket,data,sizeof(data),&count,&type);if(status!=NO_ERROR)return MakeError("outcome_unknown","本体通道未返回完整结果，请核实状态，不自动重放");
   if(type==WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)return MakeError("outcome_unknown","宿主关闭了本体通道");
   if(message.size()+count>16*1024*1024)return MakeError("result_too_large","宿主返回值超过本体通道上限");message.append(data,count);
   if(type==WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE)continue;
   Obj reply;if(ParseJsonObject(message,reply)&&reply.HasKey(L"id")&&reply.GetNamedNumber(L"id",0)==1)return reply;message.clear();
  }return MakeError("outcome_unknown","本体调用超时，请核实当前状态");
 }
};
inline Obj Evaluate(const Host& host,const std::string& expression){
 Socket socket;if(!socket.Open(host))return MakeError("runtime_unreachable","无法连接该 MaaEnd 进程的本体通道");
 Obj params,command;InsertStrUtf8(params,L"expression",expression);InsertBool(params,L"awaitPromise",true);InsertBool(params,L"returnByValue",true);
 command.Insert(L"id",Val::CreateNumberValue(1));InsertStrUtf8(command,L"method","Runtime.evaluate");command.Insert(L"params",params);
 auto reply=socket.Request(command);Obj result,remote;
 if(reply.HasKey(L"error"))return reply;
 if(!TryGetObject(reply,L"result",result))return MakeError("runtime_response_invalid","本体通道响应无效");
 if(result.HasKey(L"exceptionDetails"))return MakeError("host_exception","宿主本体返回异常，请核对参数并回读现场");
 if(!TryGetObject(result,L"result",remote))return MakeError("runtime_response_invalid","本体通道缺少返回值");
 Obj out;InsertBool(out,L"returned",true);out.Insert(L"result",remote.HasKey(L"value")?remote.Lookup(L"value"):Val::CreateNullValue());return out;
}
inline Host Fetch(BridgeContext& ctx){
 Host host;host.pid=TcpOwner(ctx.options->upstream_port);if(!host.pid)return host;host.executable=Image(host.pid);
 auto filename=host.executable.filename().wstring();std::transform(filename.begin(),filename.end(),filename.begin(),::towlower);
 if(filename!=L"maaend.exe"&&filename!=L"mxu.exe")return host;
 auto state=native_guard::Read();
 if(!state.GetNamedBoolean(L"protected",false)||static_cast<DWORD>(state.GetNamedNumber(L"pid",0))!=host.pid)return host;
 HANDLE owner=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,host.pid);bool valid=owner&&native_guard::SameProcess(owner,state);if(owner)CloseHandle(owner);if(!valid)return host;
 host.version += ":" + std::to_string(static_cast<DWORD>(state.GetNamedNumber(L"createdHigh",0))) + ":" + std::to_string(static_cast<DWORD>(state.GetNamedNumber(L"createdLow",0)));
 host.debug_port=static_cast<unsigned>(state.GetNamedNumber(L"port",0));if(host.debug_port==0||host.debug_port>65535)return host;
 if(!Descendant(TcpOwner(host.debug_port),host.pid)){host.debug_port=0;return host;}
 BridgeOptions options=*ctx.options;options.upstream_port=static_cast<int>(host.debug_port);options.upstream_receive_timeout_ms=3000;WinHttpTransport client(options);
 auto listing=client.Request(HttpExchange{"GET","/json/list",{}});if(listing.status!=200)return host;
 try{for(auto value:Array::Parse(ToH(listing.body))){auto page=value.GetObject();std::wstring url,endpoint;if(!TryGetString(page,L"url",url)||!TryGetString(page,L"webSocketDebuggerUrl",endpoint))continue;
  if(url!=L"http://tauri.localhost"&&!url.starts_with(L"http://tauri.localhost/")&&!url.starts_with(L"tauri://localhost/"))continue;
  auto first=L"ws://127.0.0.1:"+std::to_wstring(host.debug_port),second=L"ws://localhost:"+std::to_wstring(host.debug_port);
  auto prefix=endpoint.starts_with(first)?first:endpoint.starts_with(second)?second:L"";if(prefix.empty())continue;
  auto path=endpoint.substr(prefix.size());if(!path.starts_with(L"/devtools/page/")||path.find_first_of(L"?#\\")!=std::wstring::npos)continue;
  host.socket_path=path;auto probe=Evaluate(host,"typeof window.__TAURI_INTERNALS__?.invoke === 'function'");
  if(probe.GetNamedBoolean(L"returned",false)&&probe.HasKey(L"result")&&probe.Lookup(L"result").ValueType()==json::JsonValueType::Boolean&&probe.GetNamedBoolean(L"result")){host.connected=true;break;}
 }}catch(...){host.connected=false;}return host;
}
inline Obj Invoke(BridgeContext&,const Host& host,const std::wstring& method,const Obj& args){
 if(!host.connected)return MakeError("native_attach_required","该进程尚未建立插件本体通道；由插件重新连接宿主后即可使用。");
 if(!method.starts_with(L"desktop."))return MakeError("invalid_method","不是本体命令");
 bool found=false,readOnly=false;for(auto entry:host.methods)if(entry.GetObject().GetNamedString(L"methodId",L"")==method){found=true;readOnly=entry.GetObject().GetNamedString(L"effect",L"")==L"readOnly";break;}if(!found)return MakeError("not_found","当前本体命令目录没有此接口");
 Obj payload;InsertStr(payload,L"command",method.substr(8));payload.Insert(L"arguments",args);
 auto literal=Val::CreateStringValue(ToH(Stringify(payload)));
 const auto encoded=ToUtf8(literal.Stringify());std::string expression;
 if(method==L"desktop.job.get")expression="(()=>{const p=JSON.parse("+encoded+");const j=window.__PUDDING_NATIVE_BRIDGE__?.jobs[p.arguments.jobId];if(!j)throw Error('调用记录不存在');return j})()";
 else if(method==L"desktop.job.release")expression="(()=>{const p=JSON.parse("+encoded+");const r=window.__PUDDING_NATIVE_BRIDGE__;const j=r?.jobs[p.arguments.jobId];if(!j)throw Error('调用记录不存在');if(j.state==='running')throw Error('调用仍在执行');delete r.jobs[p.arguments.jobId];return {released:true}})()";
 else if(readOnly)expression="(async()=>{const p=JSON.parse("+encoded+");return await window.__TAURI_INTERNALS__.invoke(p.command,p.arguments)})()";
 else expression="(()=>{const p=JSON.parse("+encoded+");const r=window.__PUDDING_NATIVE_BRIDGE__??={jobs:Object.create(null),seq:0};const id=Date.now().toString(36)+'-'+(++r.seq).toString(36);const j=r.jobs[id]={jobId:id,method:p.command,state:'running'};Promise.resolve().then(()=>window.__TAURI_INTERNALS__.invoke(p.command,p.arguments)).then(value=>{j.result=value;j.state='completed'}).catch(error=>{j.error=String(error);j.state='failed'});return {accepted:true,jobId:id,state:'running',next:{methodId:'desktop.job.get',arguments:{jobId:id}}}})()";
 if (!readOnly) submission_possible=true;
 auto result=Evaluate(host,expression);InsertStr(result,L"methodId",method);return result;
}
inline bool RunningValue(const json::IJsonValue& value){
 if(value.ValueType()==json::JsonValueType::Object){for(auto field:value.GetObject()){if((field.Key()==L"is_running"||field.Key()==L"isRunning")&&field.Value().ValueType()==json::JsonValueType::Boolean&&field.Value().GetBoolean())return true;if(RunningValue(field.Value()))return true;}}
 if(value.ValueType()==json::JsonValueType::Array)for(auto item:value.GetArray())if(RunningValue(item))return true;return false;
}
inline Obj Attach(BridgeContext& ctx,bool restart,bool force=false){
 auto host=Fetch(ctx);if(host.connected){auto out=MakeOk();InsertBool(out,L"connected",true);return out;}
 if(!host.pid||host.executable.empty())return MakeError("host_not_running","没有找到当前 MaaEnd 本体进程");
 if(!restart){auto out=MakeOk();InsertBool(out,L"connected",false);InsertBool(out,L"requiresRestart",true);InsertStrUtf8(out,L"reason","需要由插件重启 MaaEnd 一次以建立本体通道；不修改宿主文件。");return out;}
 auto snapshot=ctx.transport->Request(HttpExchange{"GET","/api/maa/state",{}});Obj states;if(snapshot.status!=200||!ParseJsonObject(snapshot.body,states)||RunningValue(states))return MakeError("host_busy","无法确认 MaaEnd 空闲，未重启");
 HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE|(force?PROCESS_TERMINATE:0),FALSE,host.pid);if(!process)return MakeError("access_denied","无法核对 MaaEnd 进程权限");
 FILETIME created,exited,kernel,user;if(!GetProcessTimes(process,&created,&exited,&kernel,&user)){CloseHandle(process);return MakeError("access_denied","无法核对宿主进程身份");}
 WSADATA winsock{};if(WSAStartup(MAKEWORD(2,2),&winsock)!=0){CloseHandle(process);return MakeError("native_prepare_failed","未能准备私有本体通道");}
 SOCKET reservation=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=0;int length=sizeof(address);
 if(reservation==INVALID_SOCKET||bind(reservation,reinterpret_cast<sockaddr*>(&address),sizeof(address))!=0||getsockname(reservation,reinterpret_cast<sockaddr*>(&address),&length)!=0){if(reservation!=INVALID_SOCKET)closesocket(reservation);WSACleanup();CloseHandle(process);return MakeError("native_prepare_failed","没有可用的私有本体端口");}
 unsigned port=ntohs(address.sin_port);Obj lease;
 if(!native_guard::Protect(port,lease)||!native_guard::Write(lease)){native_guard::Remove(lease);closesocket(reservation);WSACleanup();CloseHandle(process);return MakeError("native_protection_failed","未能建立仅限插件访问的本体通道，宿主保持原样");}
 submission_possible=true;
 DWORD session=0;wchar_t key[CCH_RM_SESSION_KEY+1]{};auto result=RmStartSession(&session,0,key);
 if(result==ERROR_SUCCESS){RM_UNIQUE_PROCESS identity{host.pid,created};result=RmRegisterResources(session,0,nullptr,1,&identity,0,nullptr);if(result==ERROR_SUCCESS)result=RmShutdown(session,RmShutdownOnlyRegistered,nullptr);RmEndSession(session);}
 bool closed=result==ERROR_SUCCESS && WaitForSingleObject(process,15000)==WAIT_OBJECT_0;
 if(!closed && force){
  const auto current=FetchState(ctx);bool idle=current.ok;
  for(const auto& value:current.instances){bool running=true;if(value.Value().ValueType()!=json::JsonValueType::Object||!TryGetBool(value.Value().GetObject(),L"is_running",running)||running)idle=false;}
  if(idle && TerminateProcess(process,0))closed=WaitForSingleObject(process,15000)==WAIT_OBJECT_0;
 }
 if(!closed){CloseHandle(process);native_guard::Remove(lease);InsertBool(lease,L"protected",false);native_guard::Write(lease);closesocket(reservation);WSACleanup();auto error=MakeError("host_close_unconfirmed","MaaEnd 没有确认退出，未启动第二个实例；可先自行退出宿主，或明确允许 force 重启。");InsertInt(error,L"restartManagerCode",result);return error;}CloseHandle(process);
 std::vector<std::wstring> environment;auto raw=GetEnvironmentStringsW();std::wstring previous;
 if(raw){for(auto entry=raw;*entry;entry+=wcslen(entry)+1){std::wstring item(entry),name=item.substr(0,item.find(L'='));std::transform(name.begin(),name.end(),name.begin(),::towupper);const std::wstring prefix=L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=";if(name==L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS")previous=item.substr(prefix.size());else if(name!=L"TEMP"&&name!=L"TMP"&&name!=L"TMPDIR")environment.push_back(item);}FreeEnvironmentStringsW(raw);}
 auto temporary=native_guard::StatePath().parent_path()/L"runtime-tmp";std::filesystem::create_directories(temporary);for(const auto* key:{L"TEMP=",L"TMP=",L"TMPDIR="})environment.push_back(std::wstring(key)+temporary.wstring());
 environment.push_back(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS="+previous+L" --remote-debugging-port="+std::to_wstring(port)+L" --remote-debugging-address=127.0.0.1");std::sort(environment.begin(),environment.end(),[](const auto& left,const auto& right){return CompareStringOrdinal(left.c_str(),-1,right.c_str(),-1,TRUE)==CSTR_LESS_THAN;});
 std::wstring block;for(const auto& item:environment){block+=item;block.push_back(0);}block.push_back(0);
 auto command=L"\""+host.executable.wstring()+L"\" --skip-startup-tasks --edge-webview-switches=\"--remote-debugging-port="+std::to_wstring(port)+L" --remote-debugging-address=127.0.0.1\"";STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};
 closesocket(reservation);WSACleanup();
 if(!CreateProcessW(host.executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT,block.data(),host.executable.parent_path().c_str(),&startup,&child)){native_guard::Remove(lease);InsertBool(lease,L"protected",false);native_guard::Write(lease);return MakeError("host_start_failed","未能重新启动 MaaEnd");}
 FILETIME start,ended,cpu,userCpu;GetProcessTimes(child.hProcess,&start,&ended,&cpu,&userCpu);InsertInt(lease,L"pid",child.dwProcessId);InsertInt(lease,L"createdLow",start.dwLowDateTime);InsertInt(lease,L"createdHigh",start.dwHighDateTime);InsertBool(lease,L"active",true);
 if(!native_guard::Write(lease)||!native_guard::SpawnWatcher(lease)){TerminateProcess(child.hProcess,1);WaitForSingleObject(child.hProcess,15000);native_guard::Remove(lease);InsertBool(lease,L"protected",false);InsertBool(lease,L"active",false);native_guard::Write(lease);CloseHandle(child.hThread);CloseHandle(child.hProcess);return MakeError("native_protection_failed","本体通道监视未建立，已停止本次新建宿主并回收通道");}CloseHandle(child.hThread);CloseHandle(child.hProcess);
 for(int n=0;n<30;++n){std::this_thread::sleep_for(std::chrono::milliseconds(500));auto ready=Fetch(ctx);if(ready.connected){auto out=MakeOk();InsertBool(out,L"connected",true);InsertInt(out,L"pid",ready.pid);InsertBool(out,L"hostFilesChanged",false);return out;}}
 return MakeError("native_attach_unconfirmed","宿主已启动，本体通道尚未就绪；请先读取状态，不重复重启");
}
} // namespace maaend::desktop
