# 原版 MaaEnd 的插件侧运行时接入

此目录是正式插件的 stdio 提供者。它通过原版宿主的 WebView2/Tauri 运行时调用本体命令，既有 HTTP 能力用于状态、业务目录和兼容入口，不以 MCP 的已有工具列表为边界。

`native_runtime.hpp` 负责精确核对 MaaEnd 及其 WebView2 子进程、建立运行时连接、调用命令和保留异步结果。`native_guard.hpp` 仅保护本次本机通道，后台模式 `--native-guard` 监控真实进程身份并在宿主退出时回收对应资源，不接受外部命令或任意过滤规则。

`catalog.hpp` 把任务、选项、所有适配器契约及本体命令合并为版本化目录，读取和修改分别经 `api.read` 与 `api.invoke`。`generated/native-commands.json` 和头文件由只读宿主命令注册表产生，不改造、编译或分发宿主代码。

独立构建执行 `direct/build.cmd`。在主仓通过标准适配器组包入口交付，输出为 `dist/plugins/maaend/`。首次重连会启动原安装目录中的原版 MaaEnd，并跳过启动任务；不复制安装目录、用户数据或第三方软件。
