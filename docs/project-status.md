# 项目当前事实

现场核对日期为 2026-12-13。设计与操作说明见[项目入口](../README.md)，未结问题集中在本页。

## 产品与交付

- 正式包基于个人 master 提交 `67aef753`，产品输入 SHA256 前缀 `34849a9a4053b74a`。工作台支持全局次数和一直循环，默认 1 次。
- 正式包 `next/dist/wvd-next-snow-menu/`，EXE SHA256 `32267514950ace3a653067efc0a78d06cb9d7bc97159f02f29a4b165a6979995`。产品输入及文件清单见包内 `DELIVERY_STATUS.json`。
- 正式 data-root：`D:/programcode/python/wvd/next/.local/c11-flow-product/data`；端口 17654。配置、用户流程、请求和运行事实的权威见[数据与接口](../next/docs/data-authority.md)。
- 运行实例、进程创建时间和可执行文件以 `GET /api/v1/service` 为准。深雪独立实测不计入巨人悬赏。

## 设备与批次

- MuMu 安装 `F:/Applications/MuMuPlayer`，版本 6.8.8.0；原 0/1/2 实例、名称和游戏数据保留。三盘首次开机前 SHA 相同，三实例启动、新建默认 F 盘、原实例 2 游戏页及 WVD IPC 取图已验证。
- 正式 EMU_PATH 已经 revision CAS 更新为 F 盘 Android 15 EXE；绑定实例 2、ADB `127.0.0.1:16448`、原 VPN 保持。迁移经过归入项目入口中的 Git 历史快照。
- 独立目标 `giant-200-20261030-a81556d0ff4449fea1fd1294c2779065`：**24/200，剩 176，暂停**。账本 `next/.local/giant-200-20261030/goal-ledger.json`；最后停止半轮不计成功，与其它根目标不合并。
- 行程 7 独立 100 次请求 `dh7-snow-100-aa9759ee8f33472fb93696fc4becc981` 在实例 `BC626221-1F2F-48C4-A589-0610D296CA5F` 的 run 4–13 成功 10 轮，run 14 超出整轮时限，未计入。实例 `BCD55146-E9BF-43AC-8EA1-E5BE82849EE3` 续段 run 1–4 成功 4 轮，根请求 `dh7-snow-remaining-27644c932de84c91ae6a999140b2b855`。续段 run 1 从迷宫现场开始，已实测两次停滞只补选一次，返程遇敌、治疗、回村住宿后结算 1 个业务单元，全程无重启。续跑基数为 14/100。工作台只显示当前请求。续段关联及回执哈希见 `next/.local/rpt13/timeout/continue-*.json`。
- 实例 `FEE3AB23-3C2B-4532-BCF0-56BF5FB6F806` 的 run 1 因系统提交余量不足中断，未计成功。实例 `A2E04E5B-48AA-40A3-8165-FA1DCBDFA025` 两次核验新帧后，续段 `dh7-snow-remaining-bceb45702e094924a1d5ff019250c879` 的 run 1–6 已成功。run 7 的奖励继续输入已确认，未观察到宝箱流程结束，恢复游戏时 ADB 超时，终态 `NATIVE_RECOVERY_UNCONFIRMED`，计 0 轮。核实游戏已回城后从 run 8 启动剩余 80 轮，根请求 `dh7-snow-remaining-066dfcdce9ba4f05b8d58d09c66322e4`。run 8 在等待入本页面结果时由用户停止，保留一条未确认的导航回执，未计成功。该目标 20/100，剩 80 轮，已停止。
- 新的繁中深雪行程 7 独立 50 轮根请求 `67e69486-70fb-4109-89cc-5b49b9bbd295`，实例 `C55544A9-A539-4F0B-8E39-36C95CF40F08`。run 1 已确认郊外选择、行程 7 入本、自动找箱、战斗、拆锁、奖励继续和治疗输入。进度按当前请求及保存的成功回执核对。此前启动被拒未创建运行，另两次入本前停止均已静止、无未决输入，计 0 轮。

## 已交付与限制

- 已部署提交与运行分离、导航回执核验、输入时效和宝箱阶段修复。实机暴露的郊外菜单识别超时与启动就绪缺口已修正。完整启动检查与菜单原帧回放通过，批次长期稳定性仍待验证。

- 繁中深雪行程 7 `DH-7f-auto` 使用已保存的任务覆盖。实测回执 `runs/BC626221-1F2F-48C4-A589-0610D296CA5F/3/result.json` 已核对完整单轮，从城镇直达行程 7，结算 7 战、3 箱、1 次复起，确认无路后返村并完成旅店补给。无开图、无重启。独立无箱提示文字仍待实机命中。
- 正式版限制倍速模板范围、调整 OCR 临时内存管理并分条匹配。故障尺寸工作空间估算约 43 MiB，159 MiB 提交余量模拟、转场等待不补发、原帧核验和拒绝条件已通过隔离验证。持续系统提交不足、实际分配失败或 MuMu 元数据查询超时仍可能中断批次。与其他高负载进程长时间共存待验证。
- 本版打包 8.6 秒，服务切换 2.7 秒，均不含依赖核验及编译。部署回执和切换前配置快照在 `next/.local/rpt13/rework/deploy73/`，前一可用包保留在 `next/dist/wvd-next-snow-pressure/`。

- 新任务、工作流和续轮已统一到单个派生执行槽位；同 revision 复用，退出版本前核终态、未结副作用和租约。requests/runs 仍是原权威，旧 published 未因新修复自动清理。最小回执：`next/.local/retained-evidence/publication-lifecycle.json`。
- 战斗攻击菜单缺失的停滞检测、选人网格、迟到奖励和同 owner Boot 接续已有修复；下方战斗证据只证明其明确范围，不证明全部故障或长期稳定性已解决。
- 旧历史转换已停止：原生 journal 最后为 494 committed / 2 rolled_back，无 pending。恢复原件曾误置普通 trash 并已缺失，整体旧布局回滚不保证；存储生命周期 T0 仍 OPEN。具体差距见下方未结问题，不继续批量转换。
- 线上 CI 保持停用，验证留在本地；旧发布工作流仍有手动入口，不执行。资料收尾规则见[执行注意项](execution-notes.md)。

## 当前恢复材料

- 正式符号 `next/.local/deployment-recovery/snow-pressure/automationd.pdb`，GUID `92997ab5-efb2-4e86-a59a-520d07dca97c`，Age 19。上一包 `next/dist/wvd-next-snow-stall/`，符号位于 `next/.local/deployment-recovery/snow-stall/`，Age 18。已核对的配置快照为 `next/.local/deployment-recovery/snow-search/pre-deploy.zip`。自动战斗和无路证据见 `next/.local/dh7-zh-261213/`。
- 较早的回滚包 `next/dist/wvd-next-native/` 的 EXE SHA256 为 `8203a84e45c921d5f20630f87f5875f85f787aa56d7c96f68e44feba4a9c0753`。对应符号在 `next/.local/deployment-recovery/execution-publication/current-symbols/automationd.pdb`（同 GUID，Age 8），该恢复目录另有旧配置快照。保留 `next/dist/.wvd-next-native.transactions/previous-172152ed442943549bea59583029b8c5` 和原 49ad/284e 必要材料。

## 未结问题

| 优先级 / 问题 | 已确认事实与影响 | 继续条件 |
| --- | --- | --- |
| P0 存储生命周期 T0 | 逐轮整包已改为单执行槽位；跨批次 requests/runs 的长期保留、归档后读取/防重及退出条件仍未完整交付。旧维护器将恢复原件放普通 trash 的缺口仍在，原件已缺失。 | 先确定有边界的业务历史保留设计及受保护恢复位置，验证真实读取/防重/失败恢复，再按独立授权实施；不继续旧目录转换，不宣称整体回滚可用。 |
| P1 游戏停滞与模拟器崩溃 | 12 月 13 日 01:58:05、07 出现 nvlddmkm 153，01:58:10 实例 2 在 libRenderer.dll+0x92c299 致命退出。驱动与渲染库的因果关系、历史故障及游戏冻结原因仍未确认。 | 以本次转储和模块版本对照复发现场，不套用旧库偏移。 |
| P1 内存归因 | 入本中断实例 `FEE3AB23…` 的 run 1 在故障采样时系统提交余量约 159 MiB，匹配工作空间估算约 170 MiB。早期故障的 8.7 MiB 记录见 `586f9642`。首段百轮批次 run 4–11 清理后堆已分配量在 13.3–18.7 MiB 间波动，核心对象存活数均为零，未见连续增长。 | 对比同实例 `memory-lifecycle.json` 的同阶段样本。历史 5 轮 377,114 字节差额与失败采集仍未归因。 |
| P2 设计承接与验收缺口 | 动态 Boot 的资源依赖冻结、业务工厂直接生成强类型程序尚未完整承接；当前仍经已验证的 JSON 编译入口。全任务长期运行及全部第三方最坏停止时间没有证明。 | 按真实调用链限定改动与验收，保持现入口唯一所有者；未接入的新设计不能冒称可用。 |
| P2 素材与历史恢复限制 | 部分随机/维护/特殊页面缺原帧；旧工作区 17 处修改有 49 份原始版本及补丁，但忽略材料整树恢复不可保证，部分旧 EXE 无匹配 PDB。 | 保留现有证据和用户资产；明确缺失范围，不猜素材、补造记录或恢复保证，不阻塞无关正常开发。 |

本次 MuMu 转储位于 `%LOCALAPPDATA%/CrashDumps/MuMuNxDevice.exe.31584.dmp`，SHA256 `33147803cf2d28b59a49005f301daaf2c287474c051d4785e6827686381f7362`。本机调试摘要在 `next/.local/dh7-zh-261213/mumu-31584.log`。异常为 `0xc0000409 / FAST_FAIL_FATAL_APP_EXIT`，渲染库 SHA256 `2bb79db501af4c0e2160636be66fc2198e84eb3cb7cfa3fb283719ac8aef2dc0`，仅有导出符号。

旧盘点比较误报已修复：四处 `ast.unparse` 表达式仅引号展示不同，改为完整 AST 比较并独立对照固定 Git 源码；其它元数据、调用顺序、业务归属变更范围和资产断言保持。历史源哈希仍逐项核验，工作树的生产源码、构建配置及许可证仍作完整 blob 比较，允许当前变更记录和 Fork 声明正常更新。`test_inventory.py` 全部 13 项通过，含真实参数/运算符/格式/位置篡改及两份快照同时篡改的反例；两份历史 JSON 未改。不以此离线通过宣称游戏验收。

单执行槽位的隔离验证覆盖准备所有权、版本退出/重开、历史请求回读、绑定撤回双错误和实际续轮计量；真实定义进入第二轮后受控停止，成功数仍为 1、设备输入 0。这证明离线生命周期行为，不冒充游戏成功。预算按文件句柄实际长度计量，未放宽容量门禁。

旧转换并非工具正常使用的前置条件。将仍需恢复的原件放入普通 trash 是执行与维护器设计错误，责任不在用户清空垃圾；已停止转换，不能以完成目录数量代替业务价值。硬链接耗尽已有针对修复，不代表存储生命周期 T0 整体关闭。

## 必要证据入口

- 存储事故与责任、缺失范围：[原事故记录](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/t0-storage-lifecycle-20261026.md)；已结束的硬链接修复过程从统一历史快照查询。
- 游戏停滞与渲染：[战斗修复](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/combat-animation-stall-20261030.md)、[崩溃证据](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/incidents/mumu-renderer-crash-20261009.md)。战斗原帧及 SHA 位于 [回归素材](../next/tests/fixtures/combat-progress/cases.json)，有限原帧回放不能证明全部故障已解决。
- 内存：[修复与未归因范围](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews/runtime/memory-resolution-20261007.md)。历史采集失败、缺第二 join 和未覆盖分配仍是限制，不用后续分析工具成功改写原结论。
- 必要本地旧证据：[真实轮次内存观察](reviews/runtime/giant50-log-memory-20261006.json)保留未归因及失败半轮区别，[导航失败原帧](reviews/evidence/giant116-navigation-stall-20261006.png)保留唯一像素证据；它们不是当前进程测量。旧 Maa 的[失败内存样本](../validation/maafw-windows-20260913/reports/memory_samples.json)仅解释已否决选型，不能用于当前原生进程归因，历史环境与验收界限从原 Git 记录读取。
- 旧巡检已归并到 `next/.local/retained-evidence/inspection-issues/` 的 10 个必要文件，保留结果路径/SHA、历史停点完整 pending 和四张原帧；发布生命周期最小回执见上文。这些不随报告正文退出而移动。

历史正文已由本地 Git 和个人远端保存，本页引用固定版本，不依赖普通 trash 恢复事故经过。2026-11-01 只读查询确认个人仓库已有 [启动链事故 #10](https://github.com/livehtworks/wvd/issues/10) 等记录；其正文是旧阶段快照，本次未更新或关闭远端 Issue，也不据此改写上表结论。

Unknown、未结付款/报告、低意志力、多人死亡及人工停止保留原现场和保护；不能为关闭问题而确认、取消或重放。
