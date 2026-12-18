# MaaEnd 本机服务提供者

此目录维护现有的 stdio 提供者，连接 MaaEnd 官方本机服务，提供任务、配置、状态及已适配命令的接口。它不注入 DLL，也不代表已开放宿主的全部内部函数。

已撤销通过 WebView2 调试端口调用 Tauri 命令的接入方案。提供者不启动或重启宿主，不创建调试端口、网络过滤规则或守护进程。

使用 `direct/build.cmd` 构建，主仓通过标准适配器组包入口生成 `dist/plugins/maaend/`。命令登记表仍用于接口盘点，标记为 `metadataOnly` 的声明不能直接执行。

应用与实例配置的字段契约从 MXU 的 `AppSettings`、`SavedInstance` 及其引用类型生成，使用 `app.settings.<字段>.get/set` 和 `instance.settings.<字段>.get/set`。根对象中的自定义主题和最后活动实例使用 `project.settings.<字段>.get/set`。分组为 `appSettings`、`instanceSettings` 和 `projectSettings`，`settings` 可统一检索。对象字段按提交的成员合并，保留未提交的成员；数组按本次完整值替换。实例身份字段只读，任务列表通过现有任务条目工具调整。

写入必须携带读取所得的 `baseRevision` 和当前目录的 `catalogVersion`，通过官方条件保存取得新修订，再完整回读。配置冲突不重复提交。敏感成员只显示隐藏标记；重启生效的设置明确返回 `requiresRestart`，保存不等于本次进程已应用。

资源加载绑定实例已选资源及控制器的项目声明，不接受调用方替换资源路径。手动点击要求实例已连接且空闲。截图返回宿主截图端点的 PNG Base64，缓存为空时宿主可能补拍；不推断截图时间。截图订阅使用 `pudding-` 前缀，调用方结束查看后须用相同订阅编号取消。
