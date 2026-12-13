# 运行与交付

本页说明本地交付链与维护步骤。当前候选、正式目录、端口、配对符号和最近验证时间只在[项目状态](../../docs/project-status.md)维护；操作前核实时现场。用户流程见[工作台](workbench.md)，文件权威见[数据与接口](data-authority.md)。

## 工具链与输出

Windows 使用已安装并核实的 PowerShell 7、Python、VS 2022/C++20 和 CMake。工具版本以 [dependencies.lock.json](../dependencies.lock.json) 为准，原生库/模型/输入服务以 [native-dependencies.lock.json](../native-dependencies.lock.json) 和 [OCR 锁](../resources/recognition/ocr-models.json) 为准，前端以 [package-lock.json](../web/package-lock.json) 为准；不在文档重复维护版本清单。

`next/build/` 用于增量构建，`next/dist/wvd-next-native/` 为默认冻结候选。工具缓存、TEMP 与独立诊断由 [tool-paths.json](../tools/tool-paths.json) 约束在项目路径内。测试必须另建可丢弃 data-root，不能共用正式配置、候选启动绑定或默认端口。开始大输出前明确预算与去向，完成后按[资料管理](../../docs/execution-notes.md)收尾。

## 构建与验证入口

以下从仓库根执行，只有完整交付需要构建；纯文档修改不执行这些命令。

```powershell
# 完整构建：依赖/资源同步、配置、冻结输入、前端/原生构建、封存并打包
python next/tools/build.py

# 只打包已完成且身份相符的构建；不是源码同步或重新编译
python next/tools/package_functional.py
```

切换正式服务前可用 `python next/tools/build.py --candidate wvd-next-example` 指定新的候选名（示例）。打包只生成一次，预检、隔离验证与部署使用同一份文件，隔离验证不得写入候选的启动绑定。测试按改动选择，不随部署自动执行。

首次准备按锁下载、解包。后续构建从实际文件计算依赖树摘要，核对锁中由固定归档产生的 `consumed_sha256`，不信任解包目录的标记。前端安装依赖输入或内容改变时执行 `npm ci`。构建结束封存编译输入和实际输出，打包检查源码、封存输出、原生归档、模型及交付文件，前后核对同一回执，不再次解包编译头文件。`--heap-analyzer` 单独构建离线分析器。

定向回归从 `next/` 执行。下面仅演示 runtime 模块选择，实际选本轮受影响模块，先检查用例规模；输出名必须全新且在本轮预算内。

```powershell
python tools/run_contracts.py --module runtime --plan
python tools/run_contracts.py --module runtime --output .local/<本轮全新隔离目录>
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
2. 核完整候选及 product_inputs 身份，保全用户配置、匹配 EXE/PDB 和可用旧候选。配置/数据变更须另核承接及人工恢复步骤，不能只换二进制。
3. 原入口先预检，再经管理锁请求已绑定服务退出，等待真实进程及数据锁释放。退出超时保留现场，不启动第二个后台。
4. 启动后核实际监听、instance/data-root/EXE、页面、Idle/静止及设备状态；任务启动还需单独授权和进展证据。

首次 Start/Deploy 必须明确 data-root；以后只复用仍有效的候选 `service-launch.json`，没有 AppData fallback。默认 Port 参数不代表正式端口，操作时显式给出。双击 `启动WVD原生版.bat` 复用候选绑定。隔离服务不可共用正式 CandidateRoot，否则可能改写后续双击入口。

关闭网页不关闭后台；工作台“退出工具”按当前实例身份请求退出。停止任务、退出服务、关闭模拟器是不同动作，不把其中一个当成另两个已经完成。

## 回滚与维护限制

回滚使用已核旧候选、对应配置/数据备份及相同实例管理入口：先停止新版本并核静止，再人工恢复已确认需要的配置/数据，Validate 旧候选后显式 Start，最后核身份和实际状态。没有热替换、双写或自动回退。

当前新执行槽位并未要求继续转换旧发布历史。旧维护器使用普通 trash 保存恢复原件的缺口尚未解决，相关原件已缺失；不得把旧 EXE 尚在误写为整体旧布局可以回滚。`--maintenance-publication plan/status` 也取得正式数据锁，不是无副作用查询。当前边界见[项目状态](../../docs/project-status.md)。

本项目不运行线上 CI。普通 push、构建或部署各自需要当前任务授权，不因本文提供命令而自动执行。
