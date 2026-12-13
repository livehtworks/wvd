#include "run_builder.hpp"
#include "games/wvd/vision/location_probes.hpp"
#include "games/wvd/vision/native_recognizers.hpp"
#include "platform/windows/bundle_lease.hpp"
#include "recognition/service.hpp"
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

namespace {
// Resolve the actual input -> await edge in the sealed program. A label,
// a task name or a matching screen alone cannot authorize abandonment.
enum class PriorAction { Protected, Navigation, Title };
PriorAction prior_action(const J &exec, const J &program) {
    const auto &edge = exec.at("last_selection");
    const auto &block = exec.at("current_block");
    const auto &steps = program.at("definitions").at(block.get<std::string>()).at("steps");
    const auto &from = steps.at(edge.at("from").get<std::string>());
    const auto &to = steps.at(exec.at("step_id").get<std::string>());
    const auto &input = from.at("data");
    if (edge.at("definition") != block || edge.at("to") != exec.at("step_id") ||
        edge.at("source_path") != exec.at("source_path") || from.at("source_path") != exec.at("source_path") ||
        to.at("source_path") != exec.at("source_path") || from.at("next") != J::array({exec.at("step_id")}) ||
        to.at("data").at("kind") != "await_result" || input.at("kind") != "input" ||
        !input.value("effect_binding", "").empty() || !input.value("interruption_reason", "").empty() ||
        (input.at("command").at("kind") != "Click" && input.at("command").at("kind") != "Swipe"))
        return PriorAction::Protected;
    const auto &scene = input.at("scene");
    if (scene.at("binding") != "WvdVision") return PriorAction::Protected;
    const auto &event = exec.at("active_event");
    if (event.is_object() && event.value("event_id", "") == "wvd-bound-device-restarted" &&
        event.at("handler_entry") == exec.at("step_id") &&
        scene.at("id") == "recovery.boot_ready" && input.at("target").at("parameters").value("image", "") == "boot_title_logo")
        return PriorAction::Title;
    if ((exec.at("phase") == "business" || exec.at("phase") == "navigation") && exec.at("active_event").is_null() &&
        exec.at("check_group") == "navigation" && from.at("check_group") == "navigation" &&
        (scene.at("id") == "navigation.dungeon_entry" || scene.at("id") == "navigation.auto_route" ||
         scene.at("id") == "navigation.map_target" || scene.at("id") == "navigation.enter_city" ||
         scene.at("id") == "navigation.city_to_city" || scene.at("id") == "navigation.world_travel"))
        return PriorAction::Navigation;
    return PriorAction::Protected;
}
bool valid_receipt(const J &pending, const J &exec, const J &definition) {
    const auto &tap = pending.front();
    if (tap.size() != 13 || tap.at("source_path") != exec.at("source_path") || tap.at("delivery_state") != "Sent" ||
        tap.at("delivery_unknown") != false || tap.at("attempts") != 1 ||
        tap.at("device_id") != definition.at("device_id")) return false;
    for (const auto *key : {"basis_frame", "basis_epoch", "action_epoch", "connection_generation",
                            "captured_at_ns", "submitted_at_ns"})
        if (!tap.at(key).is_number_unsigned()) return false;
    if (tap.at("basis_frame") == 0 || tap.at("connection_generation") == 0 ||
        tap.at("action_epoch") <= tap.at("basis_epoch") || tap.at("captured_at_ns") == 0 ||
        tap.at("submitted_at_ns") < tap.at("captured_at_ns")) return false;

    return true;
}
bool safe_screen(const std::shared_ptr<platform::BundleLease> &lease, const J &tap,
                 const std::function<devices::RawFrame()> &capture,
                 const std::shared_ptr<recognition::MatchBudget> &budget) {
    const auto &revision = lease->revision();
    recognition::Bundle bundle{lease->root(), revision, {}, {}, lease};
    for (const auto &[name, hash] : lease->manifest()) bundle.files.push_back({name, hash});
    recognition::Service service(std::move(bundle), vision::native_handlers(J::object(), "zh-Hant"), budget);
    const auto start = std::chrono::steady_clock::now();
    auto raw = capture();
    if (raw.captured_at < start || raw.capture_finished_at < raw.captured_at ||
        raw.capture_finished_at > std::chrono::steady_clock::now() || !raw.connection_generation ||
        raw.foreground_application != "jp.co.drecom.wizardry.daphne" || raw.device_id.empty() ||
        raw.instance_id.empty() || raw.instance_created_identity.empty() || tap.at("device_id") != raw.device_id ||
        tap.at("instance_id") != raw.instance_id || tap.at("instance_created_identity") != raw.instance_created_identity ||
        raw.viewport_id != "900x1600" || raw.size != contracts::Size{900, 1600}) return false;
    contracts::FrameEnvelope frame;
    frame.identity = {raw.device_id, "wvd", revision, raw.viewport_id, 1, 1, 0, raw.size, raw.size, raw.captured_at,
        "BGR8", raw.connection_generation, raw.backend, raw.foreground_application, raw.capture_finished_at,
        raw.display_rotation, raw.instance_id, raw.instance_created_identity};
    frame.raw_bgr = std::move(raw.raw_bgr);
    frame.encoded_image = std::move(raw.encoded);
    auto hit = [&](const char *name, contracts::Box roi, double threshold = 0.8) {
        recognition::Request request{name, "1", roi, recognition::TemplateParameters{name, threshold}};
        return service.evaluate(frame, frame.identity, request).outcome == contracts::RecognitionOutcome::Hit;
    };
    const auto available = [&](const std::string &name) { return lease->manifest().contains(std::string("image/") + name + ".png"); };
    if (available("dungFlag") && available("chest_auto") &&
        hit("dungFlag.png", {760, 220, 140, 115}) && hit("chest_auto.png", {760, 280, 140, 140})) return true;
    const auto recognized = [&](const J &condition) {
        return service.evaluate(frame, frame.identity, {"admission", "1", {0,0,900,1600},
            recognition::CustomParameters{"WvdVision", condition}}).outcome == contracts::RecognitionOutcome::Hit;
    };
    // Cities expose different facilities. Require two independent entry markers.
    unsigned markers = 0;
    for (const auto &probe : {vision::inn_button(), vision::temple_button(), vision::guild_button(),
                              vision::ruins_button(), vision::edge_of_town_button()})
        if (available(probe.at("image").get<std::string>()) && recognized(probe) &&
            ++markers == 2) return true;
    return available("boot_title_logo") && hit("boot_title_logo.png", {100,300,700,470}, .86);
}
} // namespace

ExecutionPublication::Admission run_admission(std::function<devices::RawFrame()> capture,
    std::shared_ptr<recognition::MatchBudget> budget) {
    return [capture = std::move(capture), budget = std::move(budget)](
        const J &run, const J &result, const std::filesystem::path &bundle, const std::string &next_revision, bool released) {
        using Release = ExecutionPublication::Release;
        const auto &facts = result.at("business");
        if (handoff_has_unconfirmed_effect(facts) || facts.value("healing_delivery_unknown", false) ||
            facts.value("chest_search_unknown", false))
            throw std::runtime_error("RUN_PREVIOUS_EFFECT_UNSETTLED");
        const bool interrupted = result.at("state") == "Interrupted";
        const bool navigation_stop = interrupted && result.value("outcome_category","") == "external_blocked" &&
            result.value("reason","") == "NAVIGATION_PAGE_UNCONFIRMED";
        if (interrupted && !navigation_stop) throw std::runtime_error("RUN_PREVIOUS_INPUT_PROTECTED");
        const auto pending = result.value("unresolved_inputs", J::array());
        const auto exec = result.value("execution", J::object());
        if (!pending.is_array() || (exec.is_object() && exec.contains("pending_inputs") && exec.at("pending_inputs") != pending))
            throw std::runtime_error("RUN_PREVIOUS_RECEIPT_INVALID");
        if (pending.empty()) {
            if (navigation_stop) throw std::runtime_error("RUN_PREVIOUS_RECEIPT_INVALID");
            return Release::Complete;
        }
        for (const auto &input : pending)
            if (input.value("delivery_unknown", true) || input.value("delivery_state", "") != "Sent")
                throw std::runtime_error("RUN_PREVIOUS_DELIVERY_UNKNOWN");
        if (pending.size() != 1 || result.value("reason", "") == "party.low_willpower_manual_required" ||
            (!navigation_stop && result.at("state") != "Failed" &&
            !(result.at("state") == "UserStopped" && result.value("reason", "") == "STOP_REQUESTED")))
            throw std::runtime_error("RUN_PREVIOUS_INPUT_PROTECTED");
        for (const auto *key : {"pending_combat", "pending_chest", "healing_active", "revival_pending", "death_prompt_pending"})
            if (facts.value(key, true)) throw std::runtime_error("RUN_PREVIOUS_INPUT_PROTECTED");
        const auto &definition = run.at("definition");
        if (definition.value("game_id","") != "wvd" || definition.value("viewport","") != "900x1600" ||
            facts.value("run_identity","") != run.at("instance").get<std::string>() + ":" +
                std::to_string(run.at("run_id").get<std::uint64_t>()) ||
            result.at("completed_business_units") != 0 || !result.at("secondary_errors").empty() ||
            exec.at("pending_inputs") != pending || exec.at("wait_state") != "input_result" ||
            !exec.at("observation_recovery").is_null() || !valid_receipt(pending, exec, definition))
            throw std::runtime_error("RUN_PREVIOUS_RECEIPT_INVALID");
        auto lease = platform::BundleLease::open_publication(bundle);
        if (released) {
            if (lease->revision() != next_revision) throw std::runtime_error("RUN_PREVIOUS_REVISION_MISMATCH");
        } else {
            if (definition.at("program_revision") != lease->revision() ||
                (result.at("state") == "Failed" && lease->revision() != next_revision))
                throw std::runtime_error("RUN_PREVIOUS_REVISION_MISMATCH");
            PriorAction action;
            try { action = prior_action(exec, J::parse(lease->bytes("program/flow.json"))); }
            catch (const J::exception &) { throw std::runtime_error("RUN_PREVIOUS_RECEIPT_INVALID"); }
            if (action == PriorAction::Title && result.at("state") == "UserStopped") return Release::Complete;
            if (action != PriorAction::Navigation || facts.value("lifecycle_recovery_active", true))
                throw std::runtime_error("RUN_PREVIOUS_INPUT_PROTECTED");
        }
        if (!capture || !safe_screen(lease, pending.front(), capture, budget))
            throw std::runtime_error("RUN_REOBSERVATION_REQUIRED");
        return Release::RecheckBeforeBind;
    };
}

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
