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

旧 Python 的 `src/`、config、mod、根 dist 及用户资产仍保留，未因文档整理删除或退役功能。它们不参与当前原生链；旧安装、界面和更新方法只供核对旧版：[原使用说明](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/README.md)、[上游同步说明](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/upstream-sync-2.8.7.md)。不要把旧版本、PID、安装位置或操作指令用于当前服务。

提交保存代码和已提交文档的历史；[GitHub Issues](https://github.com/livehtworks/wvd/issues) 用于问题讨论和跟踪。已有 #1–#10 的内容包含旧 Python 和早期原生阶段问题，不是今天的验收结论；不能仅凭旧正文将问题判为仍存在或已关闭。当前未结事实只在项目状态维护，不再逐次新增本地事故报告或另一套工作包。

已结束过程按需查 [事故与运行报告的 Git 历史](https://github.com/livehtworks/wvd/tree/e5ad8f554892c643881d607ed2ab876596683a66/docs/reviews)、[工程历史摘要](https://github.com/livehtworks/wvd/blob/e5ad8f554892c643881d607ed2ab876596683a66/docs/history/engineering-summary.md)。更早阶段在 [f4bc8f9 的文档](https://github.com/livehtworks/wvd/tree/f4bc8f9e0d94035d1ed906516b7e37c30378581c/docs)。本地可用 `git log --all -- <原路径>` 和 `git show <提交>:<原路径>` 查原文；无需在工作目录另存一套历史树。Git 能恢复已提交文本，不能替代未入库的用户数据、原帧、配置或设备备份。

测试实际读取的两份迁移基线、素材来源、未解故障证据及恢复材料保留原位，具体用途见数据与接口和项目状态。旧 Maa 选型探针、脚本和合成输入已退出工作目录：其内部互相引用不构成当前用途，当前原生构建和测试均不调用它们。[原验证记录](https://github.com/livehtworks/wvd/tree/e5ad8f554892c643881d607ed2ab876596683a66/validation/maafw-windows-20260913)仍为 NO_GO，未验项不改为通过；本地只保留[失败内存原始样本](validation/maafw-windows-20260913/reports/memory_samples.json)及原许可证。[堆分析器说明](next/tools/heap_analyzer/README.md)维护当前分析工具的输入输出合同。`CHANGES_LOG.md` 仍被旧发布工作流复制，保留为旧版工具依赖，不是当前产品更新说明；本轮不修改或执行该工作流。

## 来源与许可证

来源、署名和维护声明见 [FORK_NOTICE.md](FORK_NOTICE.md)，仓库许可证见 [LICENSE](LICENSE)。当前交付依赖的 [第三方声明](next/docs/third-party-notices.md) 由打包器读取，必须保留；各第三方原许可证不因文档收束改写。
