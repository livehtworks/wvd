#pragma once
#include "pipeline_compiler.hpp"
#include "execution_publication.hpp"
#include "quest_catalog.hpp"
#include "contracts/business_state.hpp"
#include "contracts/run.hpp"
#include "devices/backend.hpp"
#include <functional>
#include <set>

namespace wvd::recognition { class MatchBudget; }
namespace wvd::games::tasks {
using J = nlohmann::json;
ExecutionPublication::Admission run_admission(std::function<devices::RawFrame()> capture = {},
    std::shared_ptr<recognition::MatchBudget> budget = {});
using BountyBuilder = std::function<CompiledWorkflow(const WvdQuestDefinition &, const J &,
    const std::set<std::string> &)>;

// 任务选择和轮数属于 WVD 业务，Application 只冻结输入并装配运行所有者。
CompiledWorkflow build_task_workflow(const WvdQuestDefinition &task, const J &values,
    const std::set<std::string> &images, const BountyBuilder &bounty, const std::string &locale = {});
bool is_bounty_cycle(const std::string &task_id);
std::size_t task_unit_count(const std::string &task_id, const J &values);
bool task_cycle_settled(const std::string &id, const J &values, std::uint64_t units, const J &business);
std::function<std::optional<devices::LifecyclePlan>(const contracts::SessionResult &,
    const contracts::BusinessRunState &, unsigned)> recovery_policy(devices::LifecycleTarget target,
                                                                  bool resume_bounty = false);
bool handoff_ready(const contracts::SessionResult &last,
                   const contracts::BusinessRunState &state, const J &source);
} // namespace wvd::games::tasks
