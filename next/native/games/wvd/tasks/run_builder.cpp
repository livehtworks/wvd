#include "run_builder.hpp"
#include "bull_cave.hpp"
#include "dark_light.hpp"
#include "dungeon_iteration.hpp"
#include "fishing_supply.hpp"
#include "fortress_trap.hpp"
#include "giant.hpp"
#include "gold_income.hpp"
#include "golden_chest.hpp"
#include "handoff_provenance.hpp"
#include "manual_separation.hpp"
#include "mining.hpp"
#include "repel_forces.hpp"
#include "sandman.hpp"
#include "sleep_visits.hpp"
#include "steel_trial.hpp"
#include "task_plan.hpp"
#include "games/wvd/quests/repel_forces.hpp"
#include "games/wvd/quests/bounty_cycle.hpp"
#include "games/wvd/quests/sleep_visits.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace wvd::games::tasks {
using namespace std::chrono_literals;

bool is_bounty_cycle(const std::string &id) {
    return id == "Scorpionesses" || id == "Scorpionesses_plus_6_hands" || id == "jier" || id == "GiantBounty";
}

CompiledWorkflow build_task_workflow(const WvdQuestDefinition &task, const J &values,
    const std::set<std::string> &images, const BountyBuilder &bounty, const std::string &locale) {
    const auto &id = task.id;
    const auto plan = WvdTaskPlan::parse(task, locale);
    if (task.type == "dungeon") return dungeon_iteration(plan, values, images);
    if (is_bounty_cycle(id)) {
        if (!bounty) throw std::runtime_error("BOUNTY_PUBLIC_LIBRARY_MISSING");
        return bounty(task, values, images);
    }
    if (id == "fishing" || id == "fishing2") return fishing_cycle(task, values, images);
    if (id == "SSC-goldenchest") return golden_chest_cycle(task, values, images);
    if (id == "sandman") return sandman_cycle(task, values, images);
    if (id == "7000G") return gold_income_cycle(task);
    if (id == "LBC-oneGorgon") return bull_cave_cycle(task, values, images);
    if (id == "steeltrail") return steel_trial_cycle(task, values, images);
    if (id == "repelEnemyForces") return repel_forces_cycle(task, values, images);
    if (id == "lovesleep") return sleep_visits(task, values);
    if (id == "manualSepDemon") return manual_separation(task, values, images);
    if (id == "FFXI-Org") return mining_iteration(task, values);
    if (id == "darkLight") return dark_light(task, values, images);
    if (id == "gaintKiller") return giant_iteration(task, values, images);
    if (id == "fortress-B8F_trap") return fortress_trap_iteration(task, values, images);
    throw std::runtime_error("TASK_EXECUTION_NOT_IMPLEMENTED");
}

std::size_t task_unit_count(const std::string &id, const J &values) {
    if (id == "Scorpionesses_plus_6_hands") return 4;
    if (is_bounty_cycle(id)) return 3;
    if (id == "SSC-goldenchest" || id == "sandman" || id == "manualSepDemon") return 2;
    if (id == "LBC-oneGorgon") return values.at("ACTIVE_REST").get<bool>() ? 3 : 2;
    if (id == "repelEnemyForces") return quests::RepelForces::rounds(values) + 2;
    if (id == "lovesleep") return quests::SleepVisits::units;
    return 1;
}

bool task_cycle_settled(const std::string &id, const J &values, std::uint64_t units, const J &business) {
    // 一轮以装配时冻结的完整任务为准，不按战斗、宝箱或单个检查点累计。
    if (units == 0 || units != task_unit_count(id, values) || handoff_has_unconfirmed_effect(business))
        return false;
    for (const auto *key : {"pending_combat", "pending_chest", "chest_search_unknown",
             "revival_pending", "death_prompt_pending", "healing_delivery_unknown"})
        if (business.value(key, true)) return false;
    if (!is_bounty_cycle(id)) return true;
    const auto &cycle = business.at("bounty_cycle");
    return cycle.value("completed_cycles", 0) == 1 && cycle.value("reports_remaining", -1) == 0;
}

std::function<std::optional<devices::LifecyclePlan>(const contracts::SessionResult &,
    const contracts::BusinessRunState &, unsigned)> recovery_policy(devices::LifecycleTarget target, bool resume_bounty) {
    return [target = std::move(target), resume_bounty](const contracts::SessionResult &result,
        const contracts::BusinessRunState &business, unsigned attempt)
        -> std::optional<devices::LifecyclePlan> {
        if (result.end != contracts::SessionEnd::Failed || !result.quiescent ||
            attempt < 1) return std::nullopt;
        const auto facts = business.summary();
        const bool device_failure = result.reason == "device.instance_exited" ||
            result.reason == "device.instance_restarted" || result.reason == "device.disconnected" ||
            result.reason == "device.application_exited" || result.reason == "device.application_background";
        auto unresolved_effects = facts;
        if (resume_bounty && device_failure && result.unresolved_inputs.is_array() && result.unresolved_inputs.empty() &&
            (!facts.at("bounty_cycle").at("active").get<bool>() || facts.at("bounty_cycle").at("unit_matches").get<bool>())) {
            // Same-task recovery preserves these receipts for their existing
            // owners. It is not the cross-task handoff checked by the shared guard.
            // Any unresolved input still prevents this exception.
            unresolved_effects["bounty_report_pending"] = false;
            if (!facts.at("inn_payment").at("delivery_unknown").get<bool>())
                unresolved_effects["inn_payment_pending"] = false;
            const auto &bounty = facts.at("bounty_cycle");
            if (bounty.at("active").get<bool>() && bounty.at("unit_matches").get<bool>() &&
                bounty.at("phase") == static_cast<int>(quests::BountyCycle::Phase::Leap))
                unresolved_effects["bounty_cycle"]["transfer_pending"] = false;
        }
        if (handoff_has_unconfirmed_effect(unresolved_effects)) return std::nullopt;
        const auto leap = facts.value("handoff_intent", J(nullptr));
        const bool deferred_leap = result.reason == "leap.unknown" && attempt == 1 &&
            leap.is_object() && leap.value("kind", "") == "wait_7300" &&
            facts.at("leap_wait").value("active", false);
        const bool frozen_pause = result.reason == "pause.physics_frozen" &&
            !leap.is_object() && !facts.at("leap_wait").value("active", false);
        // 已由局部等待/同页重试确认的无进展才允许重启游戏；
        // 普通未识别、配置错误及未确认付款不因此扩大为重启理由。
        const bool stalled_game = (result.reason == "navigation.automove_physics_frozen" ||
            result.reason == "navigation.input_no_progress" ||
            result.reason == "navigation.harken_route_unavailable" ||
            result.reason == "combat.auto_progress_timeout") &&
            !leap.is_object() && !facts.at("leap_wait").value("active", false);
        // 设备故障由协调器在失败后查询绑定实例证实，不靠图片NoHit或异常字符串猜测。
        const bool instance_exited = result.reason == "device.instance_exited";
        const bool instance_restarted = result.reason == "device.instance_restarted";
        const bool disconnected = result.reason == "device.disconnected";
        const bool application_exited = result.reason == "device.application_exited";
        const bool application_background = result.reason == "device.application_background";
        if (!deferred_leap && !frozen_pause && !stalled_game &&
            !instance_exited && !instance_restarted && !disconnected && !application_exited && !application_background) return std::nullopt;
        devices::LifecyclePlan plan;
        plan.target = target;
        plan.attempt = attempt;
        if (deferred_leap) {
            const auto remaining = 7300000LL - facts.at("leap_wait").at("elapsed_ms").get<std::int64_t>();
            plan.defer_for = std::chrono::milliseconds{std::max(0LL, remaining)};
        }
        if (instance_exited) plan.operations.push_back(devices::LifecycleOperation::RestartInstance);
        if (disconnected) plan.operations.push_back(devices::LifecycleOperation::Reconnect);
        if (target.vpn_required) plan.operations.push_back(devices::LifecycleOperation::EnsureVpn);
        // 设备恢复或游戏已退出不再重复force-stop；保留仍在前台的正常游戏。
        if (!instance_exited && !instance_restarted && !disconnected && !application_exited && !application_background)
            plan.operations.push_back(devices::LifecycleOperation::StopApplication);
        plan.operations.push_back(devices::LifecycleOperation::StartApplication);
        return plan;
    };
}

bool handoff_ready(const contracts::SessionResult &last,
                   const contracts::BusinessRunState &state, const J &source) {
    if (last.reason != "leap.unknown" || !last.quiescent) return false;
    const auto facts = state.summary();
    const auto intent = facts.value("handoff_intent", J(nullptr));
    return intent.is_object() && intent.value("kind", "") == "turn_to_7000G" &&
        facts.at("handoff_source") == source &&
        intent.at("run_identity") == facts.at("run_identity") &&
        intent.at("generation") == facts.at("generation") &&
        intent.at("unknown_samples").get<std::uint64_t>() >= 5 &&
        !handoff_has_unconfirmed_effect(facts);
}
} // namespace wvd::games::tasks
