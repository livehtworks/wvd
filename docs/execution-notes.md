# 执行注意项

本页只保留可重复遇到的工具和环境问题。业务规则见[核心约束](../next/docs/core-contracts.md)，正常命令见[运行与交付](../next/docs/windows-functional-delivery.md)。旧 PID、测试次数和临时目录不作为操作参数；已结束的过程从项目入口的 Git 历史快照查询。

## Shell、路径与输出

- Windows 使用已核实的 PowerShell 7，中文源码/日志显式 UTF-8。命令先收敛字段和范围，长输出写项目内日志；出现截断须缩小读取范围，不能按残缺输出判断。
- `tool-paths.json` 约束子进程 TEMP/TMP、npm、Python、.NET/NuGet、符号缓存。构建和验证的临时目录随命令或隔离目录退出，PowerShell 透传本轮路径；主输出和 cwd 不能代替独立缓存设置。WPA 未设 `_NT_SYMCACHE_PATH` 会回退盘根 SymCache；现行分析器必须明确项目内缓存。不修改全局环境，不整清其它项目共享缓存。
- Windows PowerShell 5.1 的中文脚本解码、模块路径和 Start-Process 继承句柄问题已出现过。保留管理脚本的 UTF-8 BOM 与批处理的 ASCII 无 BOM 格式；后台由原生 `--launch` 及明确继承句柄启动，不改为无归属 Start-Process。
- 文件路径先核普通 DOS/UNC 祖先和重解析点，再在 Win32 I/O 边界加长路径前缀；不要让 `\\?\D:` 成为祖先路径，也不要将带 `/` 的相对成员直接拼到扩展路径。租约对外 root 与 Bundle.root 必须一致。
- Windows `DirEntry.stat()` 本机可能缺有效 FileID/链接数；使用 `os.stat()` 或 Win32 句柄验证。活跃日志的目录 Length 可能滞后；用共享文件句柄实际长度和内容核对。逻辑长度、FileID 去重内容量、实占和可回收量分开，同盘移动不释放空间。
- Python 3.14 本机路径 lstat 与句柄 fstat 的 ctime 可不同；文件不变检查仍须核 dev/ino/size/mtime 和实际句柄，不单凭 ctime 判断变更。精确恢复以原始字节 SHA 为准，Git autocrlf 可能改变补丁落盘行尾。
- `ast.unparse` 的展示文本不是跨 Python 版本稳定的序列化格式；旧盘点快照出现过仅 f-string 引号不同的误报。表达式按完整 AST 核对且须独立匹配固定 Git 源码，不能删除引号后比较、跳过参数或重写历史 JSON；非表达式元数据和历史源哈希仍严格比较。当前说明文档不属于必须与旧基线逐字相同的生产输入。
- 不对整个 `next/.local/` 递归枚举；按已知候选和 run 路径读取。Git 差异检查沿用仓库换行设置，不临时改 autocrlf 消除警告。

## 构建与候选

- 构建前先提交产品输入。资源同步若产生差异，核对后提交再构建。`begin_build` 冻结实际输入，前端和原生完成后 `finish_build` 核对产物。`stage` 复核来源与构建回执，不回写作者源。仅增量编译不能代替封存。
- `windows-x64` 是 configure preset，`windows-release` 是 build preset。正式编译的主服务在 `next/build/Release/`。合同测试以本轮输出下的 `build/` 为二进制根，主服务与 test_head_response 位于其 `Release/`，其它原生目标在 `native/Release/`。构建中不改输入，不在正在运行的同一路径 EXE 上重新链接。同一构建树中的服务和测试共用 `wvd_native_games.pdb`，分开的 MSBuild 进程并发写入会触发 C1041，按顺序构建。测试程序通过不保证已部署 EXE 含相同业务字段。遇到 `BUSINESS_CONDITION_FIELD_INVALID` 时核对实际服务二进制、发布图中的字段和 `business_condition.cpp` 的唯一注册表。
- OwnedWindowsJob 接收实际 EXE 绝对路径；命令名先经 PATH 解析。`cmd /d /s /c` 的最后参数按原始 shell 字符串处理，不套 CRT 反斜杠转义。进程退出码以原始 HANDLE 为准，父进程退出不等于持管道的后代退出；只回收本 Job 后代。
- MSVC 大型测试入口曾栈溢出；按真实栈将入口/大型局部拆分，不提高生产栈、删断言或将此误归因于游戏泄漏。大对象节数问题使用既有 `/bigobj` 与分文件组织；Windows 头先定义 NOMINMAX。
- C++ JSON 遍历先保存命名值再取 items，避免借用临时对象；单元素数组用 `J::array({condition})`。HANDLE 获取后立即由 RAII 接管，不能先分配缓冲再接管。
- 冻结成员建立硬链接须使用原冻结句柄/租约。原始 `0xC0000265/STATUS_TOO_MANY_LINKS` 才允许同租约流式复制；重启不会减少硬链接。真实拒删夹具先验证 DELETE-open 返回共享冲突，只有元数据读句柄不一定复现生产租约。
- 新生成语义探针的源 SHA 必须与作者源相符。模型/词表校验按锁定原字节；英文词表 CRLF 与 checkout LF 不同不能靠改锁“修复”。版本和第三方许可引用交付文档，不复制第二套锁值。
- `previous-*` 仅在目录切换事务内有效。切换失败核事务及目录身份，禁止换名绕过。已验证后移出失败时保留原事务，排除占用后经同一入口重试。身份变化、未知成员或旧标记缺失先查来源，不补造标记。

## 隔离验证与资料收尾

- 测试前核真实 data-root、端口、候选绑定及写入范围。`manage_service Start` 会写 CandidateRoot 的 service-launch.json，隔离测试不可复用正式候选目录。旧 Python import 可能初始化日志或保存配置，不用旧 utils/GUI 作 smoke。
- `run_contracts` 与 `source_identity` 排除 docs、next/docs 及各层 README/AGENTS；文档变化不要求重建产品。证据复用仍核产品输入、二进制、依赖和实际验收范围，未证明部分写未验。
- `--submission-history` 包含真实 65,536 记录容量夹具；只有相关容量/计量改动才运行。普通防重/回读用 `test_native_application --submission-readonly <隔离pack> <quests> <全新data-root>`。单独运行测试也必须自行完成产物收尾，不假定 runner 帮它移动大夹具。
- 原帧识别使用 manifest 闭合的隔离 pack 和锁定模型；源码 pack 中额外文件不能偷偷放入 BundleLease。`materialize_pack` 只复制清单内成员，模型按 `materialize_recorded_models` 核哈希。独立根应简短，但不能缩短夹具掩盖需要验证的长路径错误。
- `test_native_publication --recorded-admission <隔离目录>` 从 `next/` 执行。复制 `.local/rpt13/rework/fixtures` 的原流程、回执、清单及帧到独立目录。用 `bundle/publication-layout.json` 的 `resource_digest` 定位 `.asset-sets/<摘要>/manifest.json`。按清单逐项核大小和 SHA-256，仅将匹配成员写入该清单旁的 `payload/`。资源取自当前包的 `pack/`，其中 `parameters/semantic-assets.json` 用 `git show 23fd2528:next/packs/wvd/parameters/semantic-assets.json` 的原始字节，避免文本重编码。缺失或不符即停，回放后移出隔离目录。
- `test_native_author` 窄识图入口从 `next/` 运行；需要公共步骤的入口必须装配 PublicStepScope。优先用 `python -B tools/validate.py --case native-capture`（示例）或 `run_contracts.py`。两者在子进程设置 `WVD_CLOSURE_ROOT`，路径必须是 `next/.local/tmp/` 直接下属的全新独占目录。手动调用需先创建该目录并在子进程设置绝对路径，连同 TEMP、TMP、TMPDIR 一起隔离，结束后整批移入同盘 trash。战斗编辑器测试在该目录内新建 `combat-editor`。修改图后重新封存，不复用已移动出的 compiler。
- DeliveryUnknown 测试必须真实保留未决条件；受控 FlowPorts 默认 settle_observed_input=true，若要证明清理未确认则显式返回 false。故障注入须证明已到真实 HANDLE/输入/期限边界，不靠替身绕过本轮核心链路。
- 从 `next/` 执行 `python -B tools/validate.py --playwright --list` 只核用例发现。实测前先核隔离站点和用例前提，定向传文件名和 `--grep`。截图使用 `info.outputPath`，结果和日志跟随本轮目录退出。依赖 `closure-server.mjs` 的用例需要单独准备同一隔离目录中的 `candidate` 并显式共享 `WVD_CLOSURE_ROOT`，不由此命令启动服务。beforeunload 取消不能用等待已取消导航的 reload 超时来判丢草稿；正式草稿页不自动刷新。
- 本机文件 symlink 可因 WinError 1314 无法创建；保留未执行结论，junction 拒绝不能冒充所有 symlink 用例通过。构建/受控叶子/离线原帧/API 2xx 各有边界，不能当游戏成功。
- `run_contracts.py` 的原生、.NET、前端验证产物及日志只写本轮全新目录。成功或用例失败都按目录身份整批移出，命令输出给出结果及去向。回执写入、身份核对或移动失败时保留冲突现场，先处理首因再清理。单独运行测试也须核对实际写入目录。

## 服务、设备与观察

- Start/Deploy 要显式有效 data-root 或已验证绑定，没有 AppData 默认值；Validate 不操作旧服务。进程身份按 PID 加 `Get-Process.StartTime.ToFileTimeUtc()` 核对；CIM CreationDate 会丢 100ns 尾数。
- `runs/current` 的 coherent=false 是过渡快照，可能没有 repeat；等待连贯视图后核真实请求/终态。stop request_id 应取当前 submission，临时造 ID 会被拒绝。accepted 不等于已运行，停止后核 busy=false、quiescent 与 repeat，而非只看接口成功。
- 设备 connect/disconnect/capture 的 202 仅表示已接受；等 GET device 的 operation 完成再依赖它。capture 完成后才读 frame，否则可能是旧缓存。connected=true 仅说明 backend 存在；冷启动方向变化的 CAPTURE_METADATA_NOT_READY 不能单凭一次判卡死。
- MuMu 元数据从绑定目录 nx_main/MuMuManager.exe 的 `info -v <index>` 获取；MuMuNxDevice.exe 是启动入口，不能拿它做只读 info。共享 ADB 先核所有者/设备，不全局停止 daemon。
- MuMu CLI 明确 cwd 为安装目录 nx_main，TEMP/输出另指定；只设 TEMP 曾在仓库根生成 configs。原生导出超时可能仍继续写，等独占可读、7z 目录可读及完整 CRC 校验再判备份完成，不能重复导出/关管理器。VDI 校验应在首次开机前。
- MuMu nxmain/nemux/mumu15 模块包不是独立安装向导；UAC 后退出不证明安装。迁移应核原生事务及日志，不能直接复制带旧绝对路径的 .nemu、手工注册驱动或使用便携化旁路。
- 前台实际取 InputDispatcher/FocusedWindows display 0；不再调用已出现 system_server 崩溃栈的完整 dumpsys window。uiautomator 崩溃或窗口“未响应”不证明具体游戏根因。原 VPN、驱动、模拟器版本和资源配置不随诊断改变。
- 重启核对同时看 observation.recovery、recovery.plan 和 lifecycle 的真实 Stop/Start confirmed；generation 变化不是重启次数。API 事件 resync/磁盘流缺口要记录，未观察不能写无重启。result.events 是包装对象，数组在 result.events.events。
- 文字优先，日志按 instance/run/generation 和新增游标读取；具体像素疑点才看相应原帧，同 SHA 不重复打开。旧 inspect.ps1 会复制图片并重核全历史，不作为默认巡检入口。复制证据只取已发布图片，不取 .tmp；代理复制失败不等于业务失败。
- 历史转换 plan/status 也获取 service.lock。普通 trash 中恢复原件缺失的事实见项目状态，旧历史转换已经停止，不重建 owner 或伪造 FileID；新任务使用共享资源不依赖继续转换。

## 性能、内存与符号

- wall、exclusive 和 worker_exclusive 不可相加；ocr_calls 不等于实际模型推理次数，actual_matches 不是不同模板或测试数。比较同类节点/同阶段，不能用热缓存或无跟踪结果替代失败现场。
- 根 run 的对象配对归零、HeapOptimizeResources 成功或提交下降不证明分配全部归因。allocated、heap committed/reserved、PrivateUsage、系统提交分别报告；缺失/不完整写 unknown，不补零。
- 当前分析入口是 [heap_analyzer](../next/tools/heap_analyzer/README.md) 与 export 包装；TraceProcessor HeapSnapshots 会缓冲，不是流式常量内存。私有提交 Job、墙钟、输出字节和系统压力门禁各自生效，目录监测不是硬磁盘配额。
- NuGet 按工具 README 使用显式 nuget.org 源、locked-mode 和独立缓存；默认 VS Offline 会缺包，不改用户全局源。PowerShell 解析 JSON 日期可能已为 DateTime，比较 UTC 保留 Kind/Offset，不先字符串化丢偏移。
- PID/创建身份、EXE/PDB GUID/Age 和实际符号加载都要核。重建同名 PDB 不能解释旧 EXE；少系统符号单列 missing，不自动下载全系统符号或上传转储。
- 只比较同范围同阶段的完整快照；capture 部分失败只能显式 inspect-incomplete，分析器完成不能改写原采集失败。HeapSnapshots 仅覆盖启用后的堆栈，不覆盖 VirtualAlloc 和全部私有提交；历史 VirtualAlloc/rundown 超限、第二 join 缺失、超大 CSV 都仍是失败。
- CDB 空闲只读采集沿 capture_idle_heap.ps1 的 -pvr；-pv 曾遗留线程暂停，不用于产品现场。exit0 不证明附着、符号或表完整；本机 !heap -s 漏 Segment Heap，必须逐地址核对或使用产品 per_heap，不把缺表当零。整堆遍历曾超时，不原样重复长采集。
- `analyze_memory_owners.py` 比较同 PID/创建身份及同 heap_resources_optimized 边界，缺 batch_payloads_released 不补值；`analyze_run_timing.py` 只读日志并拒绝身份混用/截断。输出位于独立项目目录，不修改原结果。

## 文档、证据和临时产物

设计、状态和执行说明原位维护。用 `git log --all -- <路径>` 和 `git show <提交>:<路径>` 查历史。先核实最终内容已提交、有效行为与断言已承接，再移出旧工作包、代码导出、补丁和验证报告。暂存区用于准备提交，不另存中间版本。没有提交依据的用户修改须单独核实。

从现用入口追到实际文件。固定回归输入连同用例和断言交给 Git，制作源只保留实际裁切或重制需要的原件与参数。例行截图、拼图、重复裁片、录屏、日志和命令输出随任务退出。仅为未解问题留下能复现或区分首因的最小证据，替换或解决后移出。历史链接、旧实验互引、哈希不同和“以后可能有用”都不足以保留整套材料。

构建、验证进程退出并完成交付后，按本轮实际写入移出 `next/build/`、`next/web/dist/`、本轮安装的 `node_modules/`、配套构建与安装标记、日志、隔离目录和工具缓存。核对 `next/.local/tmp/` 及命令额外输出。锁定依赖、在用安装、事务锁、用户配置和业务数据按各自所有者处理，不能整删 `.local/`。部署脚本负责交接成功后移出旧安装及配对符号。

已确认退出的产物移动到来源盘已有 `trash`。先核绝对路径、链接、身份和占用，目标不覆盖，移动后核原位置退出与目标身份。沿用命令回执，不另建索引。回收区允许清空，不能作为运行依赖或版本来源。同盘移动不释放空间。

## Git 与交付

远端和提交范围见[项目规则](../AGENTS.md)。交付时分别核对本地提交、个人远端分支、包内 `DELIVERY_STATUS.json` 和运行进程。纯文档提交可晚于当前部署，不需要重新构建。

代理连接拒绝时先读 Git 配置来源和实际监听；旧全局代理可能盖过进程环境。不能沿用历史端口或自行改全局代理。提交/推送、候选验证、正式部署和实机验收分别说明，不把旧报告的许可延伸到新任务。
