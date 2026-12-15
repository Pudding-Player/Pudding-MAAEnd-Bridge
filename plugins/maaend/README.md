# MaaEnd 本体插件

插件连接原版 MaaEnd 的 WebView2/Tauri 运行时，按宿主实际登记表提供完整本体命令；不要求宿主修改源码、增加接口或更换 EXE。现成 MCP 不决定开放范围。

启用后在插件页连接。首次建立本体通道时，插件确认 MaaEnd 空闲，再通过正常退出与重新启动设置仅该进程使用的运行时参数；配置和宿主文件保持原样，启动时跳过自动任务。连接需要与 MaaEnd 相同的运行权限。`connection.attach` 可先用 `restart:false` 读取是否需要重连，只有明确允许重连时使用 `restart:true`。

`api.search`、`api.describe` 查看任务、选项、适配器入口及 `native.*` 本体命令。`api.read` 调用读取接口；`api.invoke` 携带当前 `catalogVersion` 和原生参数执行修改。参数与宿主 Tauri 命令保持一致，复杂参数按 `x-rust-type` 和源码位置核对。没有按旧的几个只读工具限制调用。

当前本体命令依据 MXU v2.13.0-beta.3 的实际注册表生成。元数据位于 `direct/generated/`，通过主仓 `scripts/generate-maaend-native.mjs` 从既有只读源码更新；生产插件不读取或运行源码缓存。

会改变状态的本体调用返回任务编号，使用 `native.job.get` 回读结果，结束后可用 `native.job.release` 释放记录。受理、调用返回和业务完成分别判断；结果不明不自动重发。任务和选项的声明查询不会启动游戏。

运行时通道只绑定本机，接入规则限定当前 Windows 用户与本插件程序。辅助进程随 MaaEnd 的实际进程退出回收对应规则；插件数据目录的 `native-channel.json` 保存本次连接及资源标识。不会把本体通道开放成任意客户端可访问的调试入口。

构建入口为 `direct/build.cmd`，标准输出可由 `PUDDING_BUILD_OUTPUT` 指定。原有 HTTP 诊断桥源码保留，正式插件使用自身的 stdio 提供者。
