# 总体架构

WVD 是个人维护的巫术 Daphne 自动化工作台，面向单机 Windows 和显式选定的 MuMu 实例。目标是让配置、作者流程、识别、输入、业务结算及故障恢复沿同一条可解释的执行链运行；不建设多租户调度、远程集群或第二套游戏执行器。

设计入口见[项目文档](../../README.md)。本页只定义组件边界与关键取舍；部署身份和验证完成情况由[项目状态](../../docs/project-status.md)维护。

## 技术底座与系统边界

后端使用 C++20/CMake，工作台使用 Vue，视觉使用 OpenCV 和 ONNX Runtime CPU。具体依赖版本及摘要由锁文件维护，见[运行与交付](windows-functional-delivery.md)。Maa SDK 不参与当前构建与运行；`next/archive/` 和旧 Python 源码仅保留各自历史/用户资产职责。

外部边界为 MuMu IPC 截图、指定设备的 Android Debug Bridge（ADB）元数据与生命周期命令，以及 scrcpy 输入通道。CaptureHost 隔离不可协作取消的厂商截图调用，不判断业务、不拥有流程，也不授权输入。指定设备的 ADB 截图是现有设备能力中的显式降级，不能扩大成自动选择设备或另一执行路径。

```mermaid
flowchart TD
    UI[Vue 工作台] --> API[同源 HTTP API]
    API --> APP[Application 装配与命令准入]
    APP --> STORE[ProfileStore / WorkflowRepository]
    STORE --> COMPILE[任务或作者流程编译 / NativePublisher]
    COMPILE --> COORD[NativeRunCoordinator]
    COORD --> SESSION[NativeExecutionSession]
    SESSION --> EXEC[FlowExecutor]
    EXEC --> VISION[RecognitionService / WVD 业务绑定]
    EXEC --> GATE[NativeInputGate]
    GATE --> DEVICE[DeviceSession]
    DEVICE --> CAP[CaptureHost / MuMu IPC]
    DEVICE --> ADB[指定设备 ADB]
    DEVICE --> INPUT[scrcpy 控制通道]
    COORD --> RUNS[RunStore 终态与诊断]
```

## 职责与生命周期

| 所有者 | 负责什么 | 不负责什么 |
| --- | --- | --- |
| `Application` | 命令串行准入、冻结配置/闭包、准备任务、批次续轮及转任务交接线程 | 不在 HTTP 线程推进游戏步骤 |
| `NativeRunCoordinator` | 一个根运行、设备租约、工作线程、停止和终态落盘 | 不把框架完成态改写为业务成功 |
| `NativeExecutionSession` | 为有限业务单元装配执行器、识别和操作端口 | 不另建循环或跨运行共享可变业务状态 |
| `FlowExecutor` | 唯一调用栈/事件栈、观察周期、输入回执及期限 | 不直接解释 WVD 技能/地图含义 |
| `games/wvd` | 任务编排、业务事实、策略和纯恢复决策，绑定中立操作 | 不绕过输入门禁或直接操纵宿主进程 |
| `DeviceSession` / 平台层 | 同一目标的截图、元数据、控制通道及 OS 资源回收 | 不推断任务完成或任意重开模拟器 |
| 存储仓库 | 配置 CAS、作者文档、请求防重、运行证据 | 不接管执行决策；详细职责见数据文档 |
| Vue 共享会话 | 展示同一运行/设备镜像，保存草稿和请求身份 | 不拥有设备或自动恢复线程 |

运行和资源对象使用明确所有权：发布图为 `shared_ptr<const FlowProgram>`，同一请求的重复单元共享不可变图；Session 的栈、事件、计数和回执独立。停止线程不能在 Session 使用期间释放图或识别对象。业务状态由当前执行链持有，截图与模型通过不可变租约消费，不复制出另一份可写权威。

## 正常调用与发布边界

1. API 先按请求身份查询已有意图，再检查新准入和配置/流程版本。
2. `Application` 冻结已保存配置、作者调用闭包、资源语言及模型依赖；任务工厂或作者编译器生成发布表示。
3. `native_program.cpp` 将发布期 JSON 图严格转换为强类型 `FlowProgram`；运行时不解释该 JSON。直接构造强类型任务工厂仍是实现差距，不能将现状当成已完成目标。
4. `NativePublisher` 和 `ExecutionPublication` 生成或复用派生执行包，Coordinator 在输入前绑定真实 RunStore，然后接管运行。
5. 执行器在同一业务单元中观察、授权输入、核对后置和结算。终态经 RunStore 保存后，Application 才判断是否续轮或交接。

作者数据、运行结果和执行包是不同职责：作者文档是可编辑源，发布图是冻结输入，结果是业务证据。文件格式、事务和包退出条件只在[数据与接口](data-authority.md)维护；节点、事件与业务恢复规则只在[核心运行规则](core-contracts.md)维护。

## 取消、恢复与取舍

停止先关闭新业务输入准入，再取消等待并回收自有通道；清理未证实完成时不能报告静止。HTTP 的接受回执、页面关闭和停止按钮响应都不能代替原生终态。

只读观察失败由执行器统一调度；游戏或实例恢复由原 Coordinator 经设备生命周期端口执行。普通 NoHit、短暂黑帧、慢动画或 ADB 断线不能直接推导实例已退出；Unknown 输入和未结业务效果也不能通过重启被清空。具体证据要求见核心运行规则。

正式任务复用单个执行槽。根请求回执负责防重和累计成功数，运行目录提供当轮详情。同一批次由应用层确认接管和结算后退出上轮临时明细。跨批残留受启动容量门槛约束，达到门槛时拒绝新增。具体保留条件见[存储额度与诊断](data-authority.md#存储额度与诊断)。

## 实现定位与限制

- [Application](../native/app/application.cpp)：产品入口、准备、批次和工作流装配。
- [运行层](../native/runtime/)：Coordinator、Session 和 FlowExecutor。
- [业务层](../native/games/wvd/)：工厂、业务状态、识别绑定与恢复策略。
- [设备层](../native/devices/)与[Windows平台层](../native/platform/windows/)：设备/宿主副作用边界。
- [工作台交互](workbench.md)：共享状态、草稿、保存、停止和重试。
- [公开任务范围](core-contracts.md)：有入口的任务与休眠工厂，源码支持不等于实机通过。

部分动态 Boot/地点配方仍未全部进入发布期依赖冻结；全任务长期运行、第三方设备最坏停止时间及内存净增归因也没有完整证明。这些差距集中列在[项目状态](../../docs/project-status.md)，不能用历史模块通过替代当前验收。
