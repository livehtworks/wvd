# 数据权威、接口与持久化

本项目没有正式关系数据库。配置、作者文档、请求意图、运行结果和维护事务分别由文件仓库持有；不能因为都是 JSON 就合并为一套可互相覆盖的数据。以下运行路径均相对于显式绑定的 data-root；源码、候选和独立证据另行注明。实际绑定只在[项目状态](../../docs/project-status.md)维护。

## 配置与作者文档

| 数据 | 唯一写入者 | 用途与消费者 |
| --- | --- | --- |
| `profile.json` | `ProfileStore` 经 Application | 设备、任务覆盖、战斗策略、日志及 revision；工作台保存、编译冻结 |
| `workflows/<id>.json` | `WorkflowRepository` | 用户作者流程与公共定义正文；编辑、调用闭包和执行 |
| `workflows/.builtin/` | 内置同步事务 | 来源、本地版本和同步回执；不是第二份可执行文档 |
| `.builtin-backups/`、`.builtin-transactions/`（位于 workflows 内） | 同一仓库事务 | 同步前准确备份、前后版本/哈希及 pending/completed 意图；人工恢复和启动核对 |
| `legacy-import/` | 显式初次导入 | 旧配置的私有副本；不回写旧 `config.json` |

配置保存使用比较并交换（CAS）：携带读取时的 revision，由服务端拒绝过期写入。分区保存只修改 catalog 声明的字段，未提交区不被隐式合并。配置旧字段 passthrough、任务覆盖、SKIP 等存储语义继续保留；浏览器不是第二写入权威。

特殊怪物规则位于 `TASK_POINT_STRATEGY.special_combat.rules`，包含策略关联、名称及用户导入的头像数据；配置内嵌 PNG 是运行规则的权威输入，由发布器冻结。源码头像目录只是可导入素材，不自动注册/替换用户规则，导入素材及来源见下方“素材来源与保留”。

作者文档的 `execution.checks.required` 声明业务职责，`inherit` 声明允许继承的事件；不能从继承白名单倒推出职责。固定 `expected_revision` 引用不会自动改成最新版本。内置同步须显式提交本地/内置 revision，在仓库锁内核引用并备份、提交正文与元数据；GET 不修补，无来源证明的同 ID 文档不能被当作未修改。未完成事务按保存的版本和哈希核验，未知本地修改保留；备份没有自动过期授权。

## 素材来源与保留

源码素材不承担用户运行配置的写入权威。`resources/images/monster-portraits/`（相对 `next/`）是可导入头像集合；工作台“战斗方案→怪物配置→添加怪物→选择图片”导入 PNG 后，由用户选择方案并保存常用参数。它不是内置下拉注册表，也不会自动绑定或替换已有规则。

| 文件 | 用途与限制 |
| --- | --- |
| `scorpion.png` | 蝎女外观；与已有 combat_scorpion_portrait 像素相同，但保留各自资源用途，换皮怪可能复用 |
| `cyclops.png` | 要塞独眼巨人外观；正式怪物名待确认，不当作任务名称 |
| `red_hair_serpent.png` | 要塞红发蛇身随从外观；正式怪物名待确认 |
| `dark_enemy_candidate.png` | 身份未确认，跨帧匹配贴近门槛；仅保留候选，不建议绑定方案 |

前三项只有有限跨帧质量证据，不代表全游戏误判率或实战分流验收。原图内部裁切保持像素和尺寸，不带名字、等级、邻头像和高亮框；裁切坐标不是运行时固定点击/识别位置，原生入口仍搜索行动条。成品、裁切矩形、原帧路径与 SHA、匹配结果统一见[来源记录](monster-portraits-20261004.json)，不在正文再维护一份测试流水。

`inn_icon`、`guild_icon`、`edge_of_town_icon`、`ruins_icon` 的替代证据不足以证明已退出旧工程、用户扩展、manifest 和测试；`supportSkillCheck.png` 仍有旧 Python 消费者，原图与包副本保持。未入包头像仍承担导入和来源职责。同像素图片可以具有不同语言别名或测试身份，不能按重复 SHA 合并；空 source_refs 也不能证明无用途。

[历史逐图引用证据](../../docs/reviews/evidence/asset-reference-closure-20261026.json)仅代表当时静态扫描；其中错误来源元数据已通过原生成器修正，图片字节未改，不能继续列作待修。处置前还须核作者配方、隐式资源登记、冻结清单、测试、旧功能与用户扩展消费者；动态名称及缺失引用标为未确认。用途已退出且功能/验证已承接后，才在明确范围内移至来源盘 trash。唯一原帧、失败证据和用户素材不随文档收束移动。

## 导入与 Schema 的适用范围

旧配置导入先读取 GENERAL，再按 TASK_SPECIFIC_CONFIG 和目标是否存在选择任务区段或 DEFAULT；只在导入缺字段时使用核实默认值，不能以默认值补齐一次缺字段的 CAS 保存。未知原值留在 legacy_document/legacy_passthrough，不自动成为运行参数；兼容导出保留其它原区段，原 config/mod 不回写。任务 mod 按显式顺序补入，基表优先、冲突名称追加 _mod，不能用后加载项覆盖基表。

`next/schemas/author-workflow.schema.json` 是作者结构说明，实际保存/编译仍以 WorkflowRepository 和编译器校验为准；`wvd-profile.schema.json` 描述离线迁移副本，不代表整个当前 ProfileStore 接口。此次引用核对未发现生产链或现行测试直接加载这两份 Schema，保留说明性 JSON，不把它们称为运行验证器。API v1、作者 schema 1、FlowProgram schema 7 与盘点 schema 各有适用范围。

`tests/test_inventory.py` 直接读取 [feature_inventory.json](archive/migration-baseline-ddc3366/feature_inventory.json) 和 [asset_case_report.json](archive/migration-baseline-ddc3366/asset_case_report.json)，用于对照固定 Git 源码的功能覆盖、资源大小写和归属断言。调用参数以完整语法树与原 Git 源码独立核验，展示引号不承担业务语义；其它元数据及历史源哈希严格比较。它们是只读测试基线，不是当前实现进度或业务数据；旧实现映射和阶段报告不随这两份输入整套保留。素材的来源文件另有实际职责：[要塞裁切来源](../../docs/reviews/runtime/fortress-crops-20261002.json)与 [Arianoth 头像来源](arianoth-portrait-20261018.json)保留原帧/成品关联，后者还被当前资源 manifest 引用。

## 请求、运行与业务事实

| 数据 | 生产者与消费者 | 权威边界 |
| --- | --- | --- |
| `requests/<request-id-sha256>.json` | `SubmissionStore` / Application；请求重试与查询 | 原始意图、run 关联、接受/终态回执，负责持久防重 |
| `runs/<instance>/<run>/run.json` | Coordinator / RunStore；历史读取 | 本次冻结定义、请求和程序版本 |
| `events.json`、`execution-events.jsonl` | EventJournal / RunStore；界面与分析器 | 活动事件快照与逐项事件，不是完成账本 |
| `result.json` | RunStore；查询、续轮、恢复核对 | 根运行终态、业务账目、未决输入、静止和明细完整性 |

同一请求 ID 先核原始意图再返回原回执，不能因配置后来变化就重新执行。进程退出留下的 preparing 意图表示已接受但结果未知；不得生成新 ID 绕过防重。内部 repeat ID 不是独立根请求，运行半轮、失败和停止不记成功。

`SubmissionStore` 目前限制每条 1MiB、总量 256MiB、65,536 条，内部 SHA/UUID 临时文件也参与计量。未知材料、未完成记录和超额不是“没有历史”；可信目录可以拒绝新写入而继续按需核验旧 ID。容量拒绝不是历史回收机制。

循环成功后，Application 在工作线程退出、终态落盘、无未决输入且任务结算通过时，用原子替换更新同一根请求的 `completed_cycles` 和 `last_completed_run`（实例、运行号、轮次请求 ID）。计数写入失败即阻止续轮。重放同一意图可读累计值，不自动恢复进程中断的半轮。旧回执缺少计数字段时不能推定为零。

`result.json` 中的 `result_saved`、`quiescent`、`details_complete`、`storage_error`、业务计数和 `unresolved_inputs` 必须分别解释。旧结果缺字段时显示未知，不重写历史或补造成功。普通图片不完整可保留警告，关键输入、事件、日志和终态缺失不能由图片告警掩盖；业务续轮判据见[核心运行规则](core-contracts.md)。

## 资源租约与派生执行包

作者源、发布包和运行数据的职责如下：

| 位置 | 权威与消费关系 |
| --- | --- |
| `resources/authoring/` | 人工语义配方和公共流程源；生成与编译读取 |
| `resources/recognition/ocr-models.json` | 模型来源、语言、SHA256 和包路径锁；准备、编译、发布和识别读取 |
| `packs/wvd/parameters/legacy-quests.json` | 公开任务目录与路线声明；任务编译器和工作台读取 |
| 源码 `packs/wvd/` | manifest 管理的包输入；已有作者源的生成副本不替代作者源 |
| 候选 `pack/`、`data/quest.json`、`web/` | 构建生成的只读输入；不能用运行数据覆盖 |
| `execution-publication/current/` | 当前一个程序版本的派生槽位，包含 bundle 与资源集合 |
| `execution-publication/state.json` | 槽位阶段、目录 FileID、最近 run/request/revision，跨版本导航重新核验期间保留 `release_digest` |
| 旧 `published/<request>/` | 旧执行程序和资源副本。历史查询、计数和防重读取上节的业务记录。新任务只使用当前槽位 |
| `published/.asset-sets/`、`published/asset-objects/` | 旧共享资源与缓存，存在时计入启动存储预算。先核剩余副本的依赖，不能随单个请求一起移出 |
| `asset-cache/`、`active-snapshots/`、`probe-snapshots/` | 派生资源/自定义头像/观察快照；活动租约和引用关系仍保护其内容 |

`NativePublisher` 是唯一发布器；`ExecutionPublication` 只管理一个派生槽位的复用和退出。相同 revision 核验原包身份后复用真实文件，不按请求新增整包。Coordinator 在 worker 输入前把槽位绑定到实际 RunStore；接管前失败撤回绑定及本次未接管目录，接管后不能因响应异常或快速完成撤包。

准备和绑定时，`ExecutionPublication` 核对原 run/result 的请求、程序版本、终态保存、静止、明细完整性和存储错误。文件损坏、活动租约或未静止时禁止替换。退出意图先持久化并绑定目录 FileID，再由原 Windows 句柄删除该派生槽位。部分失败只重试已登记的槽位。

`run_admission` 负责游戏侧准入。送达未知、未结业务、保护性中断或回执冲突均阻止接管。若仍有输入等待结果，要求零结算、无次级错误、两处明细一致、唯一一条完整且仅提交一次的 `Sent` 回执。根据原封包的输入与等待边核对选择、来源、动作和副作用。手动停止时，重连事件与标题页输入一致可释放槽位。其他输入只接受下述导航核验。

人工停止或 `NAVIGATION_PAGE_UNCONFIRMED` 中断后，无副作用的页面导航可由新请求重新核验。失败终态还要求程序版本相同。准备和绑定分别在原设备、同一模拟器创建身份的前台游戏取新帧，须确认城镇的两个独立入口、迷宫标识与自动找箱按钮，或标题标识。未知页返回 `RUN_REOBSERVATION_REQUIRED`。更换封包时用原 run/result 规范序列化内容的 SHA-256 绑定已核验的来源，绑定前复核摘要并用新包复查页面。绑定成功后退出该证明，接管前回滚恢复前序记录。原终态和输入保持原样，不重放、不续跑、不补计成功。

`BundleLease` 冻结程序侧和资源侧成员、内容哈希与目录身份，识别、OCR 和 Session 共用同一租约。布局 marker 损坏必须拒绝；当前槽位出错不能到旧目录找替代包。既有无 marker 完整历史包仍按其严格格式只读解释，这不是新入口自动回退。可变作者原件不得直接作为可变运行输入。

只有原始 `STATUS_TOO_MANY_LINKS` 允许从同一冻结句柄作 64KiB 流式复制，其余硬链接错误保留。发布准入按逻辑别名最坏复制量、缺失内容和事务余量预留；计量失败/溢出在创建 staging 前拒绝。`.cleanup-pending-*` 记录准备/撤回故障，必须同时保留 primary/cleanup 错误，不能批量清空解除门禁。

源码资源同步与候选打包是两个显式事务。`sync_authoring_resources()` 在冻结构建输入前生成包副本；`stage()` 只校验并写入本次拥有的空候选。候选旁 `.<current>.transactions/` 及 `.local/resource-generation/<pack>/` 保存 writer.lock、journal、prepared/previous 身份；持锁恢复上一笔，历史残留仍参与计量。保留 previous 不表示已实现长期上限。

旧发布副本退出时，核对请求与运行身份、已落盘终态、未结输入、租约、事务及恢复依赖。已确认无用途的副本可以单独移出，无需旧布局转换。该操作不处理请求、运行记录、维护记录或当前槽位。

## 存储额度与诊断

源码中的 RunStore 在提交终态时保留业务、输入、诊断计数和末序号。正常完成不复制事件环，异常最多附最后五条非终态事件。当前轮仍可分析完整明细。协调器在上轮工作线程退出、下次启动前回收已落盘轮次的事件、耗时及日志，成功轮次同时回收已核对的临时图片。异常图和未提交现场保留。回执中的采集计数描述当时的写入，不能证明明细仍在线。历史分析需要原明细，已退出时不能用事件尾窗推算全轮。

下一轮成功接管并提交静止终态后，Application 仅对同进程上一成功轮调用 `RunStore::retire_recorded_cycle`。核验目录身份、文件摘要、单链接及内容范围后退出该轮临时定义和结果。最近一轮、存在告警或未决事项的现场及非循环运行不由此路径清理。替换前的中断不会触发历史扫描删除。

新请求及内部续轮准备时，`runs/` 达到 1 GiB 或超过 4096 个目录及文件条目即拒绝新增（`RUN_HISTORY_LIMIT`）。这是启动门槛，当前轮仍有自己的写入额度。跨进程残留和异常现场都参与计量。达到门槛须核实未结业务、执行槽及证据依赖，移出已退出的材料；不能自动挤掉未决记录。

旧 `published/.asset-sets` 仅计量存储。校验清单摘要、成员集合与实际长度，不为启动任务读取历史资源内容。当前执行包仍按冻结清单校验内容并持有租约。

Application 对新准备核数据盘可用空间，发布核最坏物化量并留卷 2GiB 余量。整批实际保留预算上限 16GiB，续轮门禁 14GiB；`retained_budget_basis=bounded_execution_slot_and_run_v2` 表示槽位计一次、该批运行事实分别计量，已退出轮次从实占预算扣除。`retained_reference_bytes` 按每轮逻辑引用累计，不能当物理占用。Windows 长度从文件句柄读取，避免仍打开事件文件的目录缓存漏计。额度不是磁盘预分配，也没有覆盖所有跨批历史或整个工作区。

RunStore 诊断均绑定 instance/run/generation（及具体操作/帧身份）；失败像素只有诊断用途，没有输入许可。

| 数据 | 当前边界 | 生产者 / 消费者 |
| --- | --- | --- |
| `execution-events.jsonl` | 每轮 64MiB，先落盘再进入有界 UI 事件环 | EventJournal 唯一写入回调 / 时序分析 |
| `action-timing.jsonl`、`diagnostics.jsonl` | 分别 64MiB、16MiB，冻结行数与失败计数 | RunStore / 只读分析器 |
| `diagnostics/*.png` 与结果索引 | 运行故障证据，不参与最近帧淘汰 | Coordinator/RunStore / 故障复核 |
| `recent-frames/` | 全局 240 张/128MiB，单张 8MiB，pending 4、in-flight 1 | RunStore 唯一最近帧线程 / 查看 |
| `memory-lifecycle.json` | 最多四个具名收尾快照，不改业务终态 | Coordinator、Application 经 RunStore / 归因工具 |
| `recognition-memory.log` | 按既有 memory/debug 开关与采样限制记录 | 识别/内存诊断 / 只读归因 |

普通最近帧周期采样，动作关键帧无损保存并同帧去重；目录身份、临时文件和回收余量共同计量，失败后阻止新增直到显式重验。生产者不等待磁盘编码，终态前关闭接收并 join；关键业务回执和必要失败 PNG 不进入可丢弃队列。

技能详情无进展与随后手动攻击保底的独立失败图按 operation_id 关联，核原帧、generation、action_epoch 和连接；缺图或跨连接标不完整。失败共享 32 张/单帧 8MiB 额度，两张各计一次，context 不超过 16KiB；独立操作不能因去重被吞。图与配置技能都不能证明释放成功。

收尾内存阶段为 `worker_definition_released`、`worker_joined`、`heap_resources_optimized`、`batch_payloads_released`。采样受 memory/info 控制，空闲堆页维护本身不因日志关闭而取消。HeapSummary 和逐堆最多 64 项记录可用性、失败与耗时；未知字节为 null，堆提交不是进程 PrivateUsage。同进程地址也可能复用，不等于同一对象所有者。

现有取帧回调在启用内存记录时按间隔采进程/系统量；首次、压力和失败快照可附有限进程排行，不采命令行或额外截图。准备性能分段只进入既有诊断/固定大小 operation 摘要，不进入程序 identity 或用户配置。普通性能采样丢弃必须报告，关键输入遗漏仍阻断；被丢弃时报告 `sampling_complete=false`，不假造完整采样。

ETL、ProcDump、CDB、堆分析 CSV/字典及回执只允许写到正式 data-root 外的显式证据目录。原 ETL/profile/receipt 只读；部分窗口、缺栈和超限不补成完整归因，不上传转储。工具字段和期限由[堆分析器说明](../tools/heap_analyzer/README.md)维护，执行陷阱见[执行注意项](../../docs/execution-notes.md)。这些材料不是正式业务表或自动恢复依据。

## HTTP 接口与并发

下表所有路径均以 `/api/v1` 为前缀。接口由 Application 路由，类型见 [client.ts](../web/src/api/client.ts) 与 [types.ts](../web/src/api/types.ts)。下面列语义族，不再复制一套字段 schema。

| 接口族 | 关键语义 |
| --- | --- |
| `/service`、`/service/shutdown` | 读取真实实例；关闭携带 instance ID，旧页面不能误关新服务 |
| `/profile`、`/profile/effective` | 持久配置 CAS 与任务有效值计算分开，后者不是保存基线 |
| `/workflows`、`/workflows/{id}/builtin`、`/workflows/{id}/run` | 作者 CRUD、显式内置同步、运行已保存版本；删除保留引用保护 |
| `/runs/start`、`/runs/current/stop` | 幂等启动意图、异步准备与停止；accepted 不等于执行成功 |
| `/runs/current`、`/runs/current/events/{after}` | coherent 快照、真实运行身份与增量事件；缺口显式 resync |
| `/device/*`、`/recognition/probe` | 显式目标的异步设备操作与只读试识别；试识别不授予输入 |

HTTP 错误保留 `error_code`、message 和可用 details；网络失败可能无法判断命令是否已送达。配置冲突保留草稿，未知启动保留原请求 ID，输入送达未知保留原 pending。不同类型的重试不能互相代替。服务持有同一 data-root 的 OS 独占锁，业务命令和运行线程仍按各自所有权串行化；停止准入不能被界面写锁阻挡。

候选 `service-launch.json` 保存已核验的 data-root/端口绑定。管理器只有在新进程及 owner 核实后才原子提交，失败保留旧绑定并报告真实进程；首次无显式路径或有效绑定即拒绝，没有 AppData 默认目录。部署与恢复命令见[运行与交付](windows-functional-delivery.md)。

## 历史维护与未实现边界

`.publication-maintenance.json` 和 `.publication-maintenance-journal.json` 是正式维护门禁/事务权威，后者最多 2048 笔/16MiB。维护器独占原 service.lock；源 FileID、原始控制/历史哈希、资格及阶段不能伪造。未完成、损坏或未知事务不能通过删除门禁跳过，finish/rollback 都须核真实证据；它不替代 requests/runs。

现有维护代码把原树放进普通盘根 `trash/wvd-publication-history`，这与恢复材料必须受保护的约束冲突，且已发生原件缺失。因此旧批量转换保持停止，不以布局统一作为新任务可用前提。故障与缺失范围见[项目状态](../../docs/project-status.md)；本次只明确差距，不修改维护代码或继续转换。

历史回执退出后不能再按原路径读取，根请求防重与未结事实独立保护。未确认送达的输入、仍被引用的诊断索引、测试输入和当前恢复材料不得按日期淘汰。旧 Python config/mod/logs/dist 和用户文件仍归原所有者，不作为新版双读双写链。

## 实现定位

[ProfileStore](../native/storage/profile_store.cpp)、[WorkflowRepository](../native/storage/workflow_repository.cpp)、[SubmissionStore](../native/storage/submission_store.hpp)、[RunStore](../native/storage/run_store.cpp)分别对应上述四类权威；[ExecutionPublication](../native/games/wvd/tasks/execution_publication.cpp)及[BundleLease](../native/platform/windows/bundle_lease.cpp)管理派生包和冻结句柄。未知数据对象先核生产者、消费者及恢复关系，不据文档缺项自动认定有效或可删。
