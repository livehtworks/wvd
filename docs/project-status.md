# 项目当前事实

文档核对：2026-11-01；下述运行现场最后核实于 **2026-10-31**，本次仅整理文档，没有重新启动或探测服务/设备。设计与操作说明见[项目入口](../README.md)，未结问题集中在本页。

## 产品与交付

- 当前产品为 next 原生链，运行程序修复提交 `3dd90b5`，交付记录在 `e5ad8f5`，已合入个人 master 并推送 fork。本次收束修改文档和离线盘点测试，不重建或部署运行程序；提交与推送状态以 Git 为准。
- 正式候选：`next/dist/wvd-next-native/`；EXE SHA256 `8203a84e45c921d5f20630f87f5875f85f787aa56d7c96f68e44feba4a9c0753`，产品输入 `214fbb20c16b029f1310e762c56acef333e68992e1646cf02c38ad380cf404d1`，1357 个输入、619 个交付成员。本地构建、打包、预检和空闲部署通过，未进行该版本的游戏验收。
- 正式 data-root：`D:/programcode/python/wvd/next/.local/c11-flow-product/data`；端口 17654。配置、用户流程、请求和运行事实的权威见[数据与接口](../next/docs/data-authority.md)。
- 最后现场：实例 `74FB6855-B6FB-4301-B82D-87413693AEC5`，Idle/run0/busy=false/quiescent=true/repeat=null，页面 HTTP 200、设备未连接，原模拟器实例关闭；监控 PAUSED。它是最后观察记录，不保证此刻进程仍存在。

## 设备与批次

- MuMu 安装 `F:/Applications/MuMuPlayer`，版本 6.8.8.0；原 0/1/2 实例、名称和游戏数据保留。三盘首次开机前 SHA 相同，三实例启动、新建默认 F 盘、原实例 2 游戏页及 WVD IPC 取图已验证。
- 正式 EMU_PATH 已经 revision CAS 更新为 F 盘 Android 15 EXE；绑定实例 2、ADB `127.0.0.1:16448`、原 VPN 保持。迁移核验范围见[Git 原记录](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/engineering/mumu-f-migration-20261030.md)。
- 独立目标 `giant-200-20261030-a81556d0ff4449fea1fd1294c2779065`：**24/200，剩 176，暂停**。账本 `next/.local/giant-200-20261030/goal-ledger.json`；最后停止半轮不计成功，与其它根目标不合并。该目标不在本轮文档工作范围。

## 已交付与限制

- 新任务、工作流和续轮已统一到单个派生执行槽位；同 revision 复用，退出版本前核终态、未结副作用和租约。requests/runs 仍是原权威，旧 published 未因新修复自动清理。最小回执：`next/.local/retained-evidence/publication-lifecycle.json`。
- 战斗攻击菜单缺失的停滞检测、选人网格、迟到奖励和同 owner Boot 接续已有修复；[最近战斗记录](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/combat-animation-stall-20261030.md)只证明其明确范围，不证明全部故障或长期稳定性已解决。
- 旧历史转换已停止：原生 journal 最后为 494 committed / 2 rolled_back，无 pending。恢复原件曾误置普通 trash 并已缺失，整体旧布局回滚不保证；存储生命周期 T0 仍 OPEN。具体差距见下方未结问题，不继续批量转换。
- 线上 CI 保持停用，验证留在本地；旧发布工作流仍有手动入口，不执行。资料收尾规则见[执行注意项](execution-notes.md)。

## 当前恢复材料

`next/.local/deployment-recovery/execution-publication/` 保存 41 份配置快照（172,341 字节）和 `current-symbols/automationd.pdb`（GUID `92997ab5-efb2-4e86-a59a-520d07dca97c` / Age 8，已与当前 EXE 配对）。本次旧正式候选位于 `next/dist/.wvd-next-native.transactions/previous-172152ed442943549bea59583029b8c5`；原 49ad/284e 必要材料继续保护。这些有明确恢复职责，不能进入普通 trash；它们也不能补齐已经丢失的旧历史原件。

## 未结问题

| 优先级 / 问题 | 已确认事实与影响 | 继续条件 |
| --- | --- | --- |
| P0 存储生命周期 T0 | 逐轮整包已改为单执行槽位；跨批次 requests/runs 的长期保留、归档后读取/防重及退出条件仍未完整交付。旧维护器将恢复原件放普通 trash 的缺口仍在，原件已缺失。 | 先确定有边界的业务历史保留设计及受保护恢复位置，验证真实读取/防重/失败恢复，再按独立授权实施；不继续旧目录转换，不宣称整体回滚可用。 |
| P1 游戏停滞与模拟器崩溃 | 停滞检测/恢复链有针对修复，但游戏冻结触发原因、历史 nvoglv64/libRenderer 崩溃未归因；当前渲染库与旧栈的 SHA 不同。 | 有对应版本/身份的自然故障证据再诊断；不据旧偏移定位新库，不因有限 IPC 取图成功宣布长期稳定。 |
| P1 内存归因 | 同进程 5 个 Completed 样本的 Session/OCR/Recognizer live=0、句柄稳定，但 HeapSummary allocated 仍有 377,114 字节差额未归因；停止半轮不参与完整轮比较。 | 同阶段且身份完整的最小分配证据；历史采集超限/缺第二 join 保持失败，不能重复大采集碰成功。 |
| P2 设计承接与验收缺口 | 动态 Boot 的资源依赖冻结、业务工厂直接生成强类型程序尚未完整承接；当前仍经已验证的 JSON 编译入口。全任务长期运行及全部第三方最坏停止时间没有证明。 | 按真实调用链限定改动与验收，保持现入口唯一所有者；未接入的新设计不能冒称可用。 |
| P2 素材与历史恢复限制 | 部分随机/维护/特殊页面缺原帧；旧工作区 17 处修改有 49 份原始版本及补丁，但忽略材料整树恢复不可保证，部分旧 EXE 无匹配 PDB。 | 保留现有证据和用户资产；明确缺失范围，不猜素材、补造记录或恢复保证，不阻塞无关正常开发。 |

以上按证据保持开放，不因为资料收束而改成已完成。[旧审计结果](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/architecture-audit-20261010/ISSUES.json)中的编号和部分验收状态仅是当时快照，不套用为当前待办或当前全通过。旧审计批次、重复 JSON 报告与日志、无当前消费者的 Maa 验证工程已移到 D 盘 trash；Git 保存其完整历史。现行测试、必要原始证据、素材来源及许可证继续保留，本次未改变当前产品代码或运行状态。

旧盘点比较误报已修复：四处 `ast.unparse` 表达式仅引号展示不同，改为完整 AST 比较并独立对照固定 Git 源码；其它元数据、调用顺序、业务归属变更范围和资产断言保持。历史源哈希仍逐项核验，工作树的生产源码、构建配置及许可证仍作完整 blob 比较，允许当前变更记录和 Fork 声明正常更新。`test_inventory.py` 全部 13 项通过，含真实参数/运算符/格式/位置篡改及两份快照同时篡改的反例；两份历史 JSON 未改。不以此离线通过宣称游戏验收。

单执行槽位的隔离验证覆盖准备所有权、版本退出/重开、历史请求回读、绑定撤回双错误和实际续轮计量；真实定义进入第二轮后受控停止，成功数仍为 1、设备输入 0。这证明离线生命周期行为，不冒充游戏成功。预算按文件句柄实际长度计量，未放宽容量门禁。

旧转换并非工具正常使用的前置条件。将仍需恢复的原件放入普通 trash 是执行与维护器设计错误，责任不在用户清空垃圾；已停止转换，不能以完成目录数量代替业务价值。硬链接耗尽已有针对修复，不代表存储生命周期 T0 整体关闭。

## 必要证据入口

- 存储事故与责任、缺失范围：[原事故记录](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/t0-storage-lifecycle-20261026.md)；硬链接失败与修复：[诊断](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/t0-bundle-link-exhaustion-20261025.md)、[验证](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/t0-lifecycle-repair-20261025.md)。
- 游戏停滞与渲染：[战斗修复](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/combat-animation-stall-20261030.md)、[崩溃证据](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/mumu-renderer-crash-20261009.md)、[救人停点](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/rescue-recovery-stop-20261020.md)。战斗原帧及 SHA 位于 [回归素材](../next/tests/fixtures/combat-progress/cases.json)，有限原帧回放不能证明全部故障已解决。
- 内存：[修复与未归因范围](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/memory-resolution-20261007.md)。历史采集失败、缺第二 join 和未覆盖分配仍是限制，不用后续分析工具成功改写原结论。
- 必要本地旧证据：[真实轮次内存观察](reviews/runtime/giant50-log-memory-20261006.json)保留未归因及失败半轮区别，[导航失败原帧](reviews/evidence/giant116-navigation-stall-20261006.png)保留唯一像素证据；它们不是当前进程测量。旧 Maa 的[失败内存样本](../validation/maafw-windows-20260913/reports/memory_samples.json)仅解释已否决选型，不能用于当前原生进程归因，历史环境与验收界限从原 Git 记录读取。
- 旧巡检已归并到 `next/.local/retained-evidence/inspection-issues/` 的 10 个必要文件，保留结果路径/SHA、历史停点完整 pending 和四张原帧；发布生命周期最小回执见上文。这些不随报告正文退出而移动。

历史正文已由本地 Git 和个人远端保存，本页引用固定版本，不依赖普通 trash 恢复事故经过。2026-11-01 只读查询确认个人仓库已有 [启动链事故 #10](https://github.com/livehtworks/wvd/issues/10) 等记录；其正文是旧阶段快照，本次未更新或关闭远端 Issue，也不据此改写上表结论。

Unknown、未结付款/报告、低意志力、多人死亡及人工停止保留原现场和保护；不能为关闭问题而确认、取消或重放。本次只收束资料并修复离线验证，未操作正式服务或设备，未启动循环、监控或线上 CI。
