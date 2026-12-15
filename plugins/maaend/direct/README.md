# MaaEnd 本机直连

此入口由 Pudding 通过标准输入输出启动。它复用 MaaEnd 桥的正式工具契约和 WinHTTP 传输，直接访问运行中的 MaaEnd 本机服务，无需另开桥的 HTTP 监听。

1. 打开 MaaEnd，在设置中启用本机 Web 服务，端口使用 12701。
2. 在桥仓根目录运行 `plugins\maaend\direct\build.cmd`。产物在 `target/direct/pudding-maaend-direct.exe`。
3. 在 Pudding 主仓运行 `pnpm exec node scripts/package-direct-plugin.mjs maaend`，从「工具与扩展」导入生成的插件目录。与独立 HTTP 模式使用相同 ID，同一时间只启用一种模式。

连接卡片同时核对官方接口报告的 MaaEnd 项目名、版本和心跳。目录加载失败或应用关闭后会显示未连接。实例、控制器、资源和任务运行状态沿用各自的判断，已连接不代表任务已经启动。
