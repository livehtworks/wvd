# 运行与交付

本页说明本地交付链与维护步骤。当前候选、正式目录、端口、配对符号和最近验证时间只在[项目状态](../../docs/project-status.md)维护；操作前核实时现场。用户流程见[工作台](workbench.md)，文件权威见[数据与接口](data-authority.md)。

## 工具链与输出

Windows 使用已安装并核实的 PowerShell 7、Python、VS 2022/C++20 和 CMake。工具版本以 [dependencies.lock.json](../dependencies.lock.json) 为准，原生库/模型/输入服务以 [native-dependencies.lock.json](../native-dependencies.lock.json) 和 [OCR 锁](../resources/recognition/ocr-models.json) 为准，前端以 [package-lock.json](../web/package-lock.json) 为准；不在文档重复维护版本清单。

发布编译只使用 `next/build/` 做增量构建。验证使用随本轮退出的构建目录，首次编译时间另计。缓存、TEMP 与诊断路径由 [tool-paths.json](../tools/tool-paths.json) 约束。测试必须使用独立 data-root、端口和临时目录，不改正式启动绑定。结束后按[执行注意项](../../docs/execution-notes.md)收尾。

## 构建与验证入口

以下从仓库根执行，只有完整交付需要构建；纯文档修改不执行这些命令。

```powershell
# 完整构建：依赖/资源同步、配置、冻结输入、前端/原生构建、封存并打包
python next/tools/build.py

# 只打包已完成且身份相符的构建；不是源码同步或重新编译
python next/tools/package_functional.py
```

版本以 Git 提交和项目锁文件为准。`next/dist/` 只维护已绑定安装和正在交付的一份候选。打包自动选择未绑定路径（`wvd-next-native` 或 `wvd-next-stage`），重复打包替换该候选。多份绑定或来源不明的目录会阻止打包。以命令打印的候选路径预检、部署，不按任务起名。单纯验证不生成发布包，验证确需封包时结束即移出。

同步前验证资源清单和作者输入，内容相同直接结束，不复制整个资源包。首次准备按锁下载、解包。后续构建从实际文件计算依赖树摘要，核对锁中由固定归档产生的 `consumed_sha256`，不信任解包目录的标记。前端安装依赖输入或内容改变时执行 `npm ci`。构建结束封存编译输入和实际输出，打包检查源码、封存输出、原生归档、模型及交付文件，前后核对同一回执，不再次解包编译头文件。`--heap-analyzer` 单独构建离线分析器。

定向回归从 `next/` 执行。下面仅演示 runtime 模块选择，实际选本轮受影响模块，先检查用例规模；输出名必须全新且在本轮预算内。

```powershell
python tools/run_contracts.py --module runtime --plan
python tools/run_contracts.py --module runtime --output .local/tmp/<本轮全新隔离目录>
```

可用模块由脚本 argparse 决定，包括 runtime、devices、recognition、app、tools、web。容量边界用例会生成大量文件，不因“回归”二字默认重跑。源码支持、离线通过、构建、打包、部署、游戏正常路径和异常恢复分别记录，不外推全任务通过。

## 启动、部署和退出

唯一管理入口是 [manage_service.ps1](../tools/manage_service.ps1)。以下参数是占位示例，必须换成核实后的路径/端口；Validate 不启动服务，Deploy 会请求旧实例退出并启动候选。

```powershell
pwsh -File next/tools/manage_service.ps1 -Action Validate -CandidateRoot '<候选目录>'
pwsh -File next/tools/manage_service.ps1 -Action Deploy -CandidateRoot '<候选目录>' -DataRoot '<正式数据目录>' -Port <已核端口>
pwsh -File next/tools/manage_service.ps1 -Action Stop -CandidateRoot '<当前候选目录>' -DataRoot '<同一数据目录>' -Port <同一端口>
```

1. 先核当前 instance、PID/创建时间、EXE、data-root、请求/输入/业务状态与真实静止；未决副作用不得强杀或清账。
2. 核候选清单、产品输入、提交与锁定依赖。只有实际更改不可重建的配置或数据时才核实其恢复点。版本恢复与数据恢复分开。
3. 原入口先预检，再经管理锁请求已绑定服务退出，等待真实进程及数据锁释放。退出超时保留现场，不启动第二个后台。
4. 在仓库内经 Deploy 交接。管理脚本先核原安装的清单、绑定与归属，新实例运行且绑定提交成功后，将已退出的原安装移到同盘 trash。若清理失败，先核新实例及两处绑定，排除占用和未知文件，避免重复启动。换版时仅将与退出程序匹配的调试符号（PDB）一并移出，身份不符时报错并保留现场。再核实际监听、实例、数据目录、程序、页面、静止与设备状态。任务启动需单独授权。

首次 Start/Deploy 必须明确 data-root；以后只复用仍有效的候选 `service-launch.json`，没有 AppData fallback。默认 Port 参数不代表正式端口，操作时显式给出。双击 `启动WVD原生版.bat` 复用候选绑定。隔离服务不可共用正式 CandidateRoot，否则可能改写后续双击入口。

关闭网页不关闭后台；工作台“退出工具”按当前实例身份请求退出。停止任务、退出服务、关闭模拟器是不同动作，不把其中一个当成另两个已经完成。

## 从 Git 重建与维护限制

需要历史版本时，在干净工作区核实目标提交和依赖锁，按对应提交构建，经预检和授权交接。核对实际运行身份与数据兼容性。无自动降级，不从回收区启动程序，也不留另一份安装、工作树或源码包。

当前新执行槽位并未要求继续转换旧发布历史。旧维护器使用普通 trash 保存恢复原件的缺口尚未解决，相关原件已缺失；不得把旧 EXE 尚在误写为整体旧布局可以回滚。`--maintenance-publication plan/status` 也取得正式数据锁，不是无副作用查询。当前边界见[项目状态](../../docs/project-status.md)。

本项目不运行线上 CI。普通 push、构建或部署各自需要当前任务授权，不因本文提供命令而自动执行。
