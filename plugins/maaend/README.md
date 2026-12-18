# MaaEnd 本体插件

插件连接原版 MaaEnd，开放任务、选项及配置业务契约，并提供本体声明目录；不要求宿主修改源码、增加接口或更换 EXE。目录发现不以现成 MCP 为范围。

用户启动 MaaEnd 并开启其本机服务后，在插件页连接。连接仅检查项目、版本和心跳，不重启宿主。插件数据目录的 `bridge.config.json` 通过 `upstreamPort` 指定服务端口，默认 12701，仅访问回环地址。

`api.search`、`api.describe` 查看任务、选项、业务入口及 `native.*` 本体声明。`api.read` 查询只读业务接口；`api.invoke` 携带当前 `catalogVersion` 执行标记为可调用的业务契约。仅供发现的本体声明返回 `callable:false`，不会经原始命令网关执行。

当前本体命令依据 MXU v2.13.0-beta.3 的实际注册表生成。元数据位于 `direct/generated/`，通过主仓 `scripts/generate-maaend-native.mjs` 从既有只读源码更新；生产插件不读取或运行源码缓存。

配置修改带修订并完整回读，任务接纳、开始和业务完成分别判断；结果不明不自动重发。任务和选项的声明查询不会启动游戏。

默认或 `group=host` 直接检索软件当前的 ProjectInterface，包括控制器、资源、前置任务、任务和选项。已配置条目的选项使用 `setting.<键>.get/set`，要求实例和所选条目编号。全局设置使用 `global.<键>.get/set`，作用于所有实例。写入带读取时的修订，按定义生成开关、下拉框、多选、输入和热键的值契约。保存后检查新修订与实际配置。前置程序的参数不作为普通任务选项写入。

使用 `api.search` 按 `group=tasks` 读取当前任务启动入口。每个唯一任务的 `task.<任务名>.start` 绑定本次任务名和目录哈希，沿用原单项执行的实例检查、选中条目核对和回执。`task.<任务名>` 仍为只读声明。分组 `runtime` 可查版本登记表中的本体声明。

在 `api.search` 指定 `group=tools` 可离线查看所有注册工具。`registered.*` 的详情返回原始工具名、使用说明、参数约束与执行策略，按 `tools/call` 直接调用。

本体命令的业务说明维护在 `direct/command-guides.json`。有本机服务映射的命令经 `api.read` 或 `api.invoke` 分派，任务、队列和配置保存仍经过现有的实例、版本及选项校验。使用 `inputSchema` 作为实际参数，`hostInputSchema` 仅用于对照桌面原签名。设备发现返回最多 50 项摘要，套接字只显示编号。实例管理只对已有配置和当前空闲实例开放，要求明确授权。未映射的声明标为 `metadataOnly`。

生产提供者不创建调试端口、系统网络规则或宿主监视进程。

应用及实例设置以 `app.settings.<字段>.get/set`、`instance.settings.<字段>.get/set` 开放，`group=settings` 统一检索。字段类型来自宿主配置源码，写入通过条件修订保存并完整回读；凭据读取隐藏，重启生效项返回 `requiresRestart`。实例身份只读，任务列表沿用专用业务工具。资源加载由已选资源与控制器的项目声明绑定路径，截图及订阅、空闲实例手动点击分别经正式服务执行。

构建入口为 `direct/build.cmd`，标准输出可由 `PUDDING_BUILD_OUTPUT` 指定。原有 HTTP 诊断桥源码保留，正式插件使用自身的 stdio 提供者。
