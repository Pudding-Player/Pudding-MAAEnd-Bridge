# MaaEnd 本体插件

插件连接原版 MaaEnd，开放任务、选项及配置业务契约，并在连接时把原生本体桥注入正在运行的 MaaEnd 宿主进程，在进程内暴露宿主已加载的 MaaFramework 系列 C API 的登记函数；不要求宿主修改源码、增加接口或更换 EXE。目录发现不以现成 MCP 为范围。

用户启动 MaaEnd 并开启其本机服务后，在插件页连接。`connection.connect` 通过本机服务端口找到 x64 的 `MaaEnd.exe` 或 `mxu.exe` 宿主，把随插件提供的 `maaend_bridge.dll` 与 `maaend_injector.exe` 复制到插件数据目录的 `runtime/<摘要>/`，由注入器对宿主执行单次 `LoadLibraryW` 映射。桥的 `DllMain` 只拉起控制面 worker，经仅当前用户可访问的命名管道接收回环端口与随机令牌，然后监听 `127.0.0.1` 上的认证接口。用户开启「软件未运行时启动」后，插件可从常见安装位置或插件数据目录 host-directory.txt 指定的位置启动 MaaEnd，并等待本机服务就绪。后台启动使用软件自身的托盘模式。若配置了启动时执行的实例，或无法核实启动配置，插件会提示检查设置，不会为了连接而自动执行该实例。插件不自动重启软件，不修改宿主文件或 EXE，不创建 WebView2 调试端口、系统网络过滤规则或守护进程。宿主内载入的桥镜像或策略版本与当前插件不一致时，会提示关闭并重新打开 MaaEnd 后连接。

连接配置保存在插件数据目录的 `runtime-bridge.json`，包含回环端口、随机令牌、目标进程号和 DLL 摘要；`bridge.config.json` 的 `upstreamPort` 继续指定 MaaEnd 本机服务端口，默认 12701，仅访问回环地址。注入器核对控制面的服务器进程号等于目标 PID 后才发送配置，状态接口再核对宿主进程号、镜像摘要与策略版本。

`api.search`、`api.describe` 查看任务、选项、业务入口、`native.*` 桌面命令及 `maafw.*` 框架函数。`api.read` 查询只读业务接口或只读框架函数；`api.invoke` 携带当前 `catalogVersion` 执行标记为可调用的写入。业务能力经 MaaEnd 官方本机 HTTP 服务完成；框架函数在宿主进程内经已加载动态库的导出地址直接调用；其余桌面命令由注入桥在宿主进程内按 MXU 原语义适配。当前模块缺少对应导出或尚未建立注入连接时返回 `callable:false` 和原因。

当前本体命令依据 MXU v2.13.0-beta.3 的实际注册表生成，共 104 项。元数据位于 `direct/generated/` 与 `bridge/generated/host_commands.hpp`，通过主仓 `scripts/generate-maaend-native.mjs` 从既有只读源码更新；生产插件不读取或运行源码缓存。其中 47 项通过官方本机 HTTP 端点执行（包含 `register_log_secrets`、`maa_override_pipeline`、`push_log`、`run_pretask`、`set_pre_action_stop` 和 `restart_as_admin`），其余 57 项由注入桥的宿主命令适配层在宿主进程内实现并以 `native.*` 暴露。

## 宿主内 MaaFramework 接口

`group=runtime` 同时列出 MXU 桌面命令与注入桥的 `maafw.*` 目录。框架声明固定来自 `maa-framework-rs`（`a6fb8ccb`）动态绑定中的 264 项公开 C API，元数据位于 `bridge/generated/maafw-api.json` 与 `maafw_api.hpp`，由主仓 `scripts/generate-maaend-maafw.mjs` 生成。运行时解析宿主进程当前已加载模块（`MaaFramework.dll`、`MaaToolkit.dll`、`MaaAgentClient.dll`、`MaaAgentServer.dll`）中确实存在的导出；`maa_init`、重试加载与桥启动时会从框架目录补充加载同目录的 Toolkit/AgentClient/AgentServer 模块。目录版本会随可用导出集合变化。

`api.describe` 返回 `signature`、`inputSchema`、`resultContract`、`parameters` 和 `guide`。调用结果位于 `result`；带输出参数的函数在 `outputs` 返回具名字段，输出数组按声明的列表名返回。对象句柄是桥签发的 `h<N>` 字符串，只能用于当前注入桥会话：由 `Create` 或 `Clone` 返回的句柄归调用方所有，可由对应 `Destroy` 释放；由 `Get*`、`At` 等读取的句柄是宿主或父对象持有的借用句柄，桥拒绝销毁。字符串、整数、布尔、枚举和窗口句柄按 JSON 传入；选项值按布尔、字符串、int32、int32 数组或 `{type, value}` 标记编码；图像字节使用 Base64。`MaaTaskerAddSink` 等事件回调由桥接管，事件写入有上限的环形队列，可用 `runtime.events` 按序号增量读取；`runtime.handles` 列出当前仍有效的桥句柄。

自定义识别与自定义动作注册（`MaaResourceRegisterCustomRecognition/Action`、`MaaAgentServerRegisterCustomRecognition/Action`）和 `MaaCustomControllerCreate/V2` 通过额外的 `callback` 参数接入：`{"mode":"http","url":"http://127.0.0.1:端口/路径"}` 由桥把回调参数以 JSON POST 到调用方的本机回环 HTTP 端点并读取结果；识别/动作另支持 `{"mode":"fixed","return":true,"box":[x,y,w,h],"detail":"..."}` 直接返回固定结果。HTTP 回调仅接受回环地址。

`MaaAgentServer*` 函数在宿主加载 `MaaAgentServer.dll` 后可用（桥会从框架目录尝试加载）。部分桌面命令受宿主私有内存边界限制而采用桥侧等价状态：`maa_destroy_resource` 仅标记实例资源未加载；`maa_post_screencap` 经宿主截图端点完成一次截图并返回桥序号；`take_config_recovery_notice` 始终返回 null（启动期通知已由宿主前端取走）；`telemetry_init` 与 `telemetry_set_enabled` 仅维护桥侧状态，不改变宿主内部 Sentry 客户端。`export_logs` 生成存储格式分卷 zip，含脱敏文本与宿主图片/配置/MaaTrace 会话；`extract_zip` 使用系统 `tar.exe` 解压。`download_file` 与 `get_github_release_by_version` 的 `proxyUrl` 仅支持 http/https 代理，SOCKS5 代理会返回明确错误。

函数调用直接运行在 MaaEnd 宿主进程内，错误的参数、重复销毁或并发使用同一句柄可能导致宿主崩溃。桥会校验句柄类型与所有权、限制参数范围和响应体积，但不扫描 Rust 私有内存，不调用未登记的导出，也不替代用户对写入、销毁和控制器输入操作的授权。任务与控制器提交只返回编号，受理不等于执行完成；需要终态时继续查询状态或读取事件，`MaaTaskerWait` 等阻塞调用会占用当前请求直至返回。

配置修改带修订并完整回读，任务接纳、开始和业务完成分别判断；结果不明不自动重发。任务和选项的声明查询不会启动游戏。

默认或 `group=host` 直接检索软件当前的 ProjectInterface，包括控制器、资源、前置任务、任务和选项。已配置条目的选项使用 `setting.<键>.get/set`，要求实例和所选条目编号。全局设置使用 `global.<键>.get/set`，作用于所有实例。写入带读取时的修订，按定义生成开关、下拉框、多选、输入和热键的值契约。保存后检查新修订与实际配置。前置程序的参数不作为普通任务选项写入。

使用 `api.search` 按 `group=tasks` 读取当前任务启动入口。每个唯一任务的 `task.<任务名>.start` 绑定本次任务名和目录哈希，沿用原单项执行的实例检查、选中条目核对和回执。`task.<任务名>` 仍为只读声明。分组 `runtime` 可查版本登记表中的本体声明与注入桥框架目录。

在 `api.search` 指定 `group=tools` 可离线查看所有注册工具。`registered.*` 的详情返回原始工具名、使用说明、参数约束与执行策略，按 `tools/call` 直接调用。

本体命令的业务说明维护在 `direct/command-guides.json`。有本机服务映射的命令经 `api.read` 或 `api.invoke` 分派，其余桌面命令由注入桥适配层执行；任务、队列和配置保存仍经过现有的实例、版本及选项校验。使用 `inputSchema` 作为实际参数，`hostInputSchema` 仅用于对照桌面原签名。设备发现返回最多 50 项摘要，套接字只显示编号。实例管理只对已有配置和当前空闲实例开放，要求明确授权。注入桥未连接或框架导出缺失时才显示 `metadataOnly`。

应用及实例设置以 `app.settings.<字段>.get/set`、`instance.settings.<字段>.get/set` 开放，`group=settings` 统一检索。字段类型来自宿主配置源码，写入通过条件修订保存并完整回读；凭据读取隐藏，重启生效项返回 `requiresRestart`。实例身份只读，任务列表沿用专用业务工具。资源加载由已选资源与控制器的项目声明绑定路径，截图及订阅、空闲实例手动点击分别经正式服务执行。

构建入口为 `bridge/build.cmd --production`，同时生成 `maaend-bridge.exe`（原有 HTTP 诊断桥）、`maaend_bridge.dll`、`maaend_injector.exe` 并调用 `direct/build.cmd` 生成 stdio 提供者；标准输出可由 `PUDDING_BUILD_OUTPUT` 指定，默认位于 `target/bridge/maaend/`。
