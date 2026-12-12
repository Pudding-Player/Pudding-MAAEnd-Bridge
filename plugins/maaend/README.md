# MaaEnd 独立适配插件

C++ 原生桥包装 MaaEnd（MXU）已有本地 API，使用与 Tauri GUI 共享的 MaaState 和实时任务声明。它不是对 Rust 私有对象进行 CLR 反射，也不需要 Python、Node 或额外 .NET 运行时。桥、清单和技能仅属于本插件。

## 使用

在 Pudding 中通过「工具与扩展 → 插件 → 检查更新」打开[插件发布页](https://github.com/Pudding-Player/Pudding-MAAEnd-Bridge/releases)。
停用插件后导入新版交付目录，按下面的连接步骤重新启用。交付目录的 `bridge-package.json` 记录包内文件的大小和 SHA-256，原生文件另附校验值。

随包说明见[连接与任务](skills/maaend-bridge/SKILL.md)及[操作手册](skills/maaend-operator/SKILL.md)。

交付目录为 `dist/plugins/maaend/`，在 Pudding 中导入该目录，启动桥后启用插件。由用户手动启动 MaaEnd、启用本机 Web 服务，并准备实例、控制器和资源；桥不自动启动 GUI、不扫描端口或新建实例。

为桥和 Pudding 设置同一份进程环境变量 `MAAEND_BRIDGE_TOKEN`。在交付目录运行 `start-bridge.ps1`，后端端口不是默认 12701 时使用 `-UpstreamPort`。桥的 MCP 入口为 `http://127.0.0.1:23121/mcp`。令牌不进入插件清单或包体。

开发构建使用 `bridge/build.cmd`，输出在 `target/bridge/maaend/`；`--test` 只编译夹具，不运行。生产包无需源码和编译器，不依赖本机 `test/local-adapters/` 资料。

## 任务与选项

工具注册为 `plugin.maaend.*`：status、catalog.search、catalog.describe、read、invoke、task.stop、config.read、config.update。提供者把工具调用转交给现有 MaaEnd 本机 API。

- invoke 需要实时目录 hash、实例 ID 与任务名称，读取该实例既有 selectedTasks 和 optionValues；同名任务重复时必须给出 selectedTaskId，不猜第一条。停用、未绑定或不兼容的任务明确拒绝。
- 按 GUI 的顺序生成任务自身、全局、资源、控制器、任务及嵌套选项的 pipeline_override，处理 select、switch、checkbox、input 和 hotkey；未保存值使用声明默认值，未知类型在提交前拒绝。
- 热键映射数据依据 MXU 提交 d556cce 的键码表，区分 Win32、MacOS、Adb、Linux，并遵守 Linux 的 use_win32_vk_code 标记；支持主键、两枚修饰键与声明占位符。这里只生成数值参数，桥不发送键鼠输入。
- 若 interface.agent 有声明，使用现有 MaaEnd 后端的 tasks/start 路径准备必要 Agent 并提交任务；Agent 参数和 PI 环境来自实时声明及后端状态，模型不能提供任意命令、cwd、agent_configs 或原始 pipeline。无 Agent 声明使用 tasks/run。
- 只有与提交数量一致的 taskIds 回执才算 accepted。HTTP 2xx 但回执损坏、提交/停止响应丢失均记为结果未知，不自动重发；接纳不等于业务完成。
- 任务需要的密码若只保存为加密密文，桥不猜解密方式，也不按空值代替；此类声明会在提交前报告不支持。特殊前端内置任务及未知选项类型同样明确拒绝。

## 配置与连接边界

配置更新用 catalogHash 和 baseRevision 双证据，通过官方版本化保存 API 更新一个实例内既有任务的顺序、启停与已声明的安全选项。热键值按声明和键名集合校验；密码、文件路径、预执行程序、Agent 声明、原始 pipeline、计划等不开放给模型写入。其它实例、未知字段及凭据原样保留，并回读核验。

只读配置是经过筛选和脱敏的视图。敏感输入与密文不进入模型，正常热键只在声明与结构校验通过后展示。缺少 config/snapshot 时只读可明确回退，版本化写入与依赖保存配置的任务运行拒绝降级。

WinHTTP 仅连接指定回环端口，关闭代理和重定向；WinSock 仅绑定 127.0.0.1，检查 Host、Origin、令牌和请求大小，限制并发与读写等待。没有任意 URL、任意命令、预任务、提权重启、截图/点击或实例增删透传。

## 验证状态

契约依据为 MaaEnd v3.0.0 源码、官方 Windows 包，以及 MXU 源码提交 d556cce。包内 EXE 的静态路由标记与字段名已核对；这不能证明运行接口已经通过验收。

原生程序和纯夹具分别构建。`tests/plugins/run-native.ps1 -Plugin maaend` 检查夹具导入表，并在私有桌面、清空凭据环境、单进程 Job 中执行 FakeTransport 测试。测试包括选项实际进入请求、官方全局 Keymap 声明、重复任务精确选择、Agent 参数来源、坏回执 unknown、CAS、字段保留和实例隔离。

本次技能补全只做文档静态核对、生产桥构建与交付文件校验，没有编译或运行测试目标；未启动真实 MaaEnd、生产桥或游戏，不把既有夹具记录当作当前宿主、辅助组件或游戏执行已验收。交付包只含本插件清单、技能、原生桥与说明，不含第三方工具、源码、测试程序或用户配置。

## 技能与资料分层

技能沿用 BetterGI 的领域入口、操作知识及按需引用结构，解释 MaaEnd 的声明、实例和保存配置，而不是套用其他助手的配置组或账号模型。

| 层次 | 入口 | 职责 |
| --- | --- | --- |
| 领域约定 | [maaend](skills/maaend-bridge/SKILL.md) | 区分任务声明、实例选中条目、执行环境、保存选项与业务结果。 |
| 按需操作 | [maaend-operator](skills/maaend-operator/SKILL.md) | 按需解释能力发现、实例与重名条目、分支选项、有限更新、执行停止及结果核实。 |
| 专项说明 | 领域入口下的引用资料 | 说明版本化快照、就绪层次、辅助执行组件和快捷入口的稳定绑定边界。 |

技能不固化任务名、接口名、参数名、条目标识或底层流程。实例中的同名条目需要按实际身份区分；声明默认、保存值和本次运行值不同；控制器、资源、框架与游戏就绪也不能相互代替。

资料说明嵌套选项、热键只是参数、敏感值不可由占位值还原、只读回退不等于可版本化保存，以及接纳回执不能当作游戏完成。没有开放的实例创建、资源初始化或任务选择管理能力不会由文档虚构补齐。

## 渐进式披露与缺口补足

正常操作使用已有任务／应用目录、详情、配置与执行工具。新增能力摘要搜索和单项契约读取，区分清单登记与实时宿主声明，附来源、支持状态、契约或详情调用映射；搜索分页只给摘要，不展开所有结构。

运行时结构检查是独立的按需缺口入口，必须说明本轮常规接口的具体缺口证据；不随状态读取自动解锁，不作为常态操作或快捷任务准备。Python 桥只检查静态字典与参数元数据，MaaEnd 只检查已有后端 JSON 结构，不返回原始凭据、不执行未知方法或属性。

公共实现维护在 `packages/bridge-disclosure/`，从 `bridge/tools.json` 和插件清单生成本插件 `bridge/generated/`；独立拆仓构建使用随插件维护的生成文件。`bridge/build.cmd --production` 仅编译产品原生文件，不构建或运行夹具。构建与缺口结构检查不构成真实宿主或游戏执行验收。


动态补足还提供动作预览、一次性方法调用和已有字段修改。必须先取得桥根据真实目录缺口签发的凭据及现场成员凭据；预览不执行，执行只能提交绑定本次会话和参数的一次性计划，最长五分钟有效，重连清空。动态写工具保持按需、高风险、串行、禁止无人值守和自动重试，不进入常态流程或快捷任务。已有业务接口和明确限制继续生效，具体边界见源码公共模块说明。
