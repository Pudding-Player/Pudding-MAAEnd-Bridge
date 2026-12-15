# MaaEnd

在 Pudding 中查看 MaaEnd 的任务、选项和实例配置，按已有配置执行任务并核对运行记录。插件使用 MaaEnd 本体的任务声明与本机服务。

## 连接

1. 在 Pudding 的「工具与扩展」中导入插件目录。插件更新可从[发布页](https://cnb.cool/pudding-player/Pudding/-/releases/tag/maaend-v0.4.0)获取。
2. 为 Pudding 和桥设置相同的进程环境变量 `MAAEND_BRIDGE_TOKEN`，令牌仅保存在本机。
3. 运行 MaaEnd，确认已启用本机 Web 服务，然后在插件目录运行 `./start-bridge.ps1`。端口与默认值 12701 不同时，加上 `-UpstreamPort` 和实际端口。
4. 启用插件并查看连接状态。需要执行任务时，在 MaaEnd 中选择实例、连接控制器并加载资源。

桥只在 `127.0.0.1:23121/mcp` 提供服务，核对请求的 Host、Origin 和令牌。实时模式仅访问指定的本机端口，不跟随重定向。

## 查阅任务和源码

如果只想查阅发布包里的任务，可用 `./start-bridge.ps1 -CatalogDirectory "已解压的 MaaEnd 路径"` 启动离线模式。指定包含 `interface.json` 的文件夹，桥会按声明加载任务、选项和中英文标签。离线模式不连接 MaaEnd，也不能查看实例、修改配置或运行任务。更新解压目录后需重启桥。

需要了解具体实现时，可在 Pudding 的插件详情中主动下载对应版本的官方源码。下载后，助手可查阅 `assets/interface.json`、`assets/tasks/` 以及各任务实现。源码不随插件分发，查看源码不会运行其中的程序或脚本。实际可调用的操作取决于当前插件契约和实例状态。

## 常用操作

以下名称使用 `plugin.maaend.` 前缀。

| 操作 | 用法 |
| --- | --- |
| `status`、`read` | 查看连接模式、目录版本、实例状态及执行中的队列。 |
| `catalog.search`、`catalog.describe` | 用空查询分页浏览，或按名称、显示文字和说明检索。任务与选项同名时指定 `kind`。详情可查看启用分支的子选项，候选较多时用 `nextOffset` 翻页。 |
| `config.read` | 读取经过脱敏的保存配置。只查实例、条目 ID、顺序与启用状态时，传 `includeOptions: false`。 |
| `config.update` | 使用目录指纹和配置修订号调整已有任务的顺序、启停及声明允许的选项，并回读核对。 |
| `invoke` | 提交已启用的任务。若实例中有同名条目，用 `selectedTaskId` 指定其中一条。 |
| `selection.add`、`selection.remove` | 在实例空闲时追加目录中的常规任务或按条目 ID 移除一项。新增时按默认值初始化嵌套选项，移除时保留同名的其他条目。每次操作后核对 `verified` 和新修订。 |
| `queue.run` | 用同一份配置中的条目 ID 按请求顺序提交，保留原配置顺序。各条目须属于同一实例，不能重复同一个 ID。 |
| `task.stop`、`task.history` | 请求停止并回读状态，或从新到旧查询桌面端保存的执行摘要。按实例、时间和任务 ID 对照本次回执。 |

提交使用已保存的选项与声明默认值，支持单选、开关、多选、输入和热键。选项取自任务、控制器、资源及其嵌套声明。桥不会按特定任务名推断用户想改的设置。全局选项参与执行，实例内的更新不改写全局设置。

若任务需要辅助进程，桥只采用实时声明与宿主提供的参数。模型不能指定外部命令、密码、路径、预执行程序、原始流程或辅助进程。收到接纳回执后可按任务 ID 查看后续结果。若回执缺失或异常，先读取运行状态，不重复提交。

## 版本与交付

本版对应 [MaaEnd v3.5.0](https://github.com/MaaEnd/MaaEnd/releases/tag/v3.5.0) 的 Windows x86_64 包。包内程序标明 MXU 版本为 [2.13.0-beta.3](https://github.com/MaaXYZ/MXU/tree/v2.13.0-beta.3)。任务声明、目录合并、配置修订和运行回执按这两份源码与发布包核对。

生产构建使用 `bridge/build.cmd --production`，输出为桥仓的 `target/bridge/maaend/`。独立插件目录包含本插件的清单、技能、原生桥、启动入口与文件校验信息。交付时不包含第三方程序、源码、编译器、令牌或用户配置。

操作指南见[任务与实例](skills/maaend-bridge/SKILL.md)和[操作手册](skills/maaend-operator/SKILL.md)。遇到已证实的契约缺口时，可按需查阅[缺口补足](skills/maaend-operator/references/gaps.md)。动态入口只允许已有受限操作，要求先确认目标、变更范围和一次性预览。
