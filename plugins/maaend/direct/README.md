# MaaEnd 本机服务提供者

此目录维护 stdio 提供者 `pudding-maaend-direct.exe`。它连接 MaaEnd 官方本机服务，提供任务、配置、状态及桌面命令接口，并在 `connection.connect` 时调用随插件提供的注入器把 `maaend_bridge.dll` 附着到正在运行的 MaaEnd 宿主进程，经宿主内的认证回环接口调用已加载的 MaaFramework 系列 C API 导出函数及由宿主命令适配层实现的桌面命令。

注入链路只使用一次 `CreateRemoteThread(LoadLibraryW)` 映射 DLL，DLL 入口在 `DllMain` 的 worker 线程，控制面命名管道只允许当前用户并要求核对目标进程号。提供者仅在连接参数 startIfNotRunning 为真且软件未运行时启动 MaaEnd，launchSilently 为真时请求最小化。软件启动和本机服务就绪分别核对，断开时只停止本体连接。提供者不自动重启软件，不创建 WebView2 调试端口、系统网络过滤规则或守护进程；注入运行文件放在插件数据目录中按 DLL 摘要寻址的目录，不写宿主安装目录。连接文件为插件数据目录下的 `runtime-bridge.json`，`bridge.config.json` 的 `upstreamPort` 仍指定 MaaEnd 本机 Web 服务端口。

使用 `direct/build.cmd` 只构建提供者；完整产品由 `bridge/build.cmd --production` 构建，产物包含 `pudding-maaend-direct.exe`、`maaend_bridge.dll` 与 `maaend_injector.exe`，主仓通过标准适配器组包入口生成 `dist/plugins/maaend/`。104 项桌面命令全部有执行路径：47 项走官方本机服务，57 项走注入桥宿主命令适配层；注入桥不可用或框架模块未加载时相应声明显示为 `metadataOnly`。

注入桥接口（仅 `127.0.0.1`，要求 `X-Pudding-Token`）：

| 路径 | 用途 |
| --- | --- |
| `POST /status` | 返回宿主进程号、可执行文件、DLL 摘要、策略版本、框架版本、已加载 MAA 模块和目录版本。 |
| `POST /runtime/catalog` | 分页检索 `maafw.*` 框架函数与 `runtime.events`、`runtime.handles` 辅助入口，返回当前可用性。 |
| `POST /runtime/describe` | 读取框架函数或宿主命令适配项的签名、输入模式、返回值契约与回调说明。 |
| `POST /runtime/read` | 调用只读框架函数。 |
| `POST /runtime/invoke` | 携带 `catalogVersion` 调用写入框架函数。 |
| `POST /bridge/stop` | 停止当前宿主的注入桥监听；DLL 本身随宿主退出回收。 |

提供者的 `connection.connect` 在已有连接仍返回匹配当前镜像与策略的 `/status` 时复用；否则按本机服务端口找到 x64 的 `MaaEnd.exe`/`mxu.exe` 宿主，准备运行文件、选择回环端口与随机令牌、启动注入器并核对注入后的状态。宿主内已载入另一份或旧版本桥时，提示重新打开 MaaEnd 后连接；不强制结束或重启宿主。

宿主因端口占用而自动顺延时，提供者从真实 x64 宿主拥有的回环监听中识别官方心跳，自动使用唯一可用的本机服务。配置端口仍可用时优先复用；多个宿主存在且配置端口不可用时不猜选目标。每次请求重新核对，宿主重启后无需重启 Pudding。

应用与实例配置的字段契约从 MXU 的 `AppSettings`、`SavedInstance` 及其引用类型生成，使用 `app.settings.<字段>.get/set` 和 `instance.settings.<字段>.get/set`。根对象中的自定义主题和最后活动实例使用 `project.settings.<字段>.get/set`。分组为 `appSettings`、`instanceSettings` 和 `projectSettings`，`settings` 可统一检索。对象字段按提交的成员合并，保留未提交的成员；数组按本次完整值替换。实例身份字段只读，任务列表通过现有任务条目工具调整。

写入必须携带读取所得的 `baseRevision` 和当前目录的 `catalogVersion`，通过官方条件保存取得新修订，再完整回读。配置冲突不重复提交。敏感成员只显示隐藏标记；重启生效的设置明确返回 `requiresRestart`，保存不等于本次进程已应用。

资源加载绑定实例已选资源及控制器的项目声明，不接受调用方替换资源路径。手动点击要求实例已连接且空闲。截图返回宿主截图端点的 PNG Base64，缓存为空时宿主可能补拍；不推断截图时间。截图订阅使用 `pudding-` 前缀，调用方结束查看后须用相同订阅编号取消。
