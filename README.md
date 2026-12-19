<div align="center">

<img src="https://raw.githubusercontent.com/Pudding-Player/Pudding/main/assets/brand/avatar.png" width="72" alt="Pudding" />

# Pudding MaaEnd Bridge

[Pudding](https://github.com/Pudding-Player/Pudding) 接入 MaaEnd（明日方舟：终末地）的原生桥与插件。

[![License: GPL v3](https://img.shields.io/badge/License-GPL%20v3-blue.svg)](LICENSE) ![Platform](https://img.shields.io/badge/Platform-Windows-0078D6.svg) ![Language](https://img.shields.io/badge/Language-C%2B%2B%20%2F%20WinRT-blue.svg)

[Pudding 主仓](https://github.com/Pudding-Player/Pudding) · [MaaEnd](https://github.com/MaaEnd/MaaEnd) · [插件说明](plugins/maaend/README.md)

</div>

> 本仓库是 Pudding 的适配桥，不是 MaaEnd 本体；MaaEnd 由其原项目维护。

## 能力

- **注入式本体桥**：`maaend_injector.exe` 将 `maaend_bridge.dll` 映射进正在运行的 MaaEnd 宿主进程；宿主内的桥服务在回环端口上按认证契约暴露已加载的 MaaFramework、MaaToolkit、MaaAgentClient、MaaAgentServer 等模块的全部登记 C API（`maafw.*`），由固定签名元数据完成 JSON 参数与句柄映射；同时按 MXU 注册的原子语义适配其余 57 个桌面命令（`native.*`）。自定义识别/动作与自定义控制器通过桥侧回环 HTTP 或固定结果回调配置接入。桥不扫描 Rust 私有内存，不创建调试端口或系统过滤规则。
- **本机服务桥与提供者**：stdio 提供者继续经 MaaEnd 官方本机 HTTP 服务开放任务、选项、配置、实例与状态契约，并转发注入桥的框架函数调用。原有 HTTP 诊断桥 `maaend-bridge.exe` 保留用于独立排查。
- **插件**（`plugins/maaend/`）：工具清单与领域技能，Pudding 据此发现和调用 MaaEnd 的任务、选项、配置及宿主内框架接口。

## 接入

本仓独立包含桥源码、插件清单、技能和生成协议，不依赖主仓源码即可编译。主仓通过锁定提交获取并组装独立插件。实时模式连接用户启动的 MaaEnd，离线模式只查阅已解压的发布包。在连接设置中允许启动后，插件可以启动 MaaEnd 并等候服务就绪，不自动重启或执行任务。

## 构建

Windows 安装 Visual Studio 2022 C++ Build Tools 后：

```cmd
plugins\maaend\bridge\build.cmd --production
```

产物位于 `target/bridge/maaend/`：`maaend-bridge.exe`、`maaend_bridge.dll`、`maaend_injector.exe` 与 `pudding-maaend-direct.exe`。生成文件已纳入版本控制；契约或公共协议变化时由主仓的 `scripts/generate-adapter-disclosure.mjs` 与 `scripts/generate-maaend-maafw.mjs` 同步，并将结果提交本仓。

桥协议、连接边界与使用说明见[插件说明](plugins/maaend/README.md)。

## 许可

本仓库以 [GPL v3](LICENSE) 发布，Copyright © 2026 Pudding contributors。MaaEnd 与第三方依赖分别遵循其原许可与资源使用条件。
