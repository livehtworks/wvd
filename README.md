# WVD：巫术 Daphne 自动化工具

这是个人维护的 WVD fork。当前产品位于 `next/`，使用 C++20/CMake、Vue、OpenCV 和 ONNX Runtime；唯一执行链为 Application → NativeRunCoordinator → NativeExecutionSession → FlowExecutor。Maa 不参与当前产品构建。

## 文档入口

按要解决的问题查阅，不需要先读完历史。三份设计正文分别维护架构、业务规则和数据契约；操作说明与当前状态单独维护。

| 要查什么 | 入口 |
| --- | --- |
| 目标、范围、组件分工与关键取舍 | [总体架构](next/docs/architecture.md) |
| 任务范围、执行、战斗、导航、异常与恢复 | [核心运行与业务约束](next/docs/core-contracts.md) |
| 配置、文件数据、接口、防重、资源与素材生命周期 | [数据与接口](next/docs/data-authority.md) |
| 页面操作、草稿、保存、取消与重试 | [工作台操作](next/docs/workbench.md) |
| 构建、启动、打包、部署与人工恢复 | [运行与交付](next/docs/windows-functional-delivery.md) |
| 当前版本、最后核实的现场、未结问题与证据 | [项目状态](docs/project-status.md) |
| 工具链、路径、编码、验证及资料收尾注意项 | [执行注意项](docs/execution-notes.md) |

从源码接手先读 [AGENTS.md](AGENTS.md) 和项目状态。执行命令不构成运行、部署或清理数据的授权；本项目不使用线上 CI。持久化使用文件，数据职责与环境直接在“数据与接口”说明，不另建空数据库手册。

## 旧版、问题与历史

旧 Python 的 `src/`、config、mod、根 dist 及用户资产仍保留，不参与当前原生链。旧使用、同步和迁移说明只供历史核对，不把其中版本、PID、安装位置或操作指令用于当前服务。

提交保存代码和已提交文档的历史；[GitHub Issues](https://github.com/livehtworks/wvd/issues) 用于问题讨论和跟踪。已有 #1–#10 的内容包含旧 Python 和早期原生阶段问题，不是今天的验收结论；不能仅凭旧正文将问题判为仍存在或已关闭。当前未结事实只在项目状态维护，不再逐次新增本地事故报告或另一套工作包。

已结束的使用说明、迁移、审计和验收资料按原路径查 [Git 历史](https://github.com/livehtworks/wvd/tree/e5ad8f554892c643881d607ed2ab876596683a66)。常用命令和保留条件见[执行注意项](docs/execution-notes.md#文档证据和临时产物)。

当前测试读取的两份迁移基线及作者来源见[数据与接口](next/docs/data-authority.md)。Maa 选型未通过，旧测量只解释当时的方案。当前用[堆分析器](next/tools/heap_analyzer/README.md)检查原生进程。`CHANGES_LOG.md` 仍被旧发布工作流复制，不承担当前版本记录。

## 来源与许可证

来源、署名和维护声明见 [FORK_NOTICE.md](FORK_NOTICE.md)，仓库许可证见 [LICENSE](LICENSE)。当前交付依赖的 [第三方声明](next/docs/third-party-notices.md) 由打包器读取，必须保留；各第三方原许可证不因文档收束改写。
