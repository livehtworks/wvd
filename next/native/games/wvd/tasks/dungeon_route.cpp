#include "dungeon_route.hpp"
#include "games/wvd/vision/location_probes.hpp"
#include "games/wvd/vision/chest_probes.hpp"
#include "games/wvd/combat/encounter.hpp"
#include "games/wvd/chest/chest.hpp"
#include "games/wvd/navigation/auto_route.hpp"
#include "games/wvd/navigation/map_route.hpp"
#include "games/wvd/navigation/wall_bypass.hpp"
#include "games/wvd/supply/dungeon_recover.hpp"
#include "games/wvd/recovery/boot.hpp"
#include "games/wvd/recovery/revival.hpp"
#include "games/wvd/vision/harken_probes.hpp"
#include "games/wvd/vision/boot_probes.hpp"

namespace wvd::games::tasks {
using J = nlohmann::json;
using C = PipelineCompiler;
namespace {
// 只在行程 7 的地图上查箱。自动找箱会改写目的地，继续寻路只沿用原目的地。
void snow_search(C &graph, const MapTarget &scan, const J &dungeon, const J &map, const J &encounter) {
    const auto floor = vision::resource("map.snow.r7", "zh-Hant");
    const auto here = C::all({map, floor});
    const auto close = vision::resource("dungeon.map.open", "zh-Hant");
    const auto post = C::any({dungeon, encounter});
    const auto no_route = vision::resource("navigation.no_route", "zh-Hant");
    const auto inactive = J{{"mode", "navigation_resume_unavailable"}};
    auto resume = C::image("resume");
    resume["roi"] = {680, 220, 135, 150};
    auto button = C::image("chest_auto");
    button["roi"] = {760, 280, 140, 140};
    auto minus = C::image("chest_auto_minus");
    minus.update({{"roi", button.at("roi")}, {"preprocess", {{"operation", "subtract"}, {"rgb", {90,90,90}}}}});
    const auto available = C::all({dungeon, button, minus});
    const auto first = C::business("/chest_search_attempts", 0);
    const auto retry = C::business("/chest_search_attempts", 1);
    const auto known = C::business("/chest_search_unknown", false);
    const auto stopped = J{{"mode", "movement_stopped"}, {"scope", "snow.search"}};
    const J baseline{{"mode", "region_changed"}, {"channel", "navigation"}, {"roi", {650,25,225,225}}, {"reset", true}};
    const J stalled{{"mode", "region_stalled"}, {"channel", "navigation"}, {"roi", {650,25,225,225}}};
    const J events{"Combat", "Chest", "Revive", "Blocked", "HealingPanel"};
    auto watch = events;
    for (const auto *node : {"SnowRecorded", "SnowNoRoute", "SnowStalled", "SnowResume", "SnowWait"})
        watch.push_back(node);

    graph.observe_business("Point0", C::business("/task_step", 0), {"SnowUnknown", "SnowFirst", "SnowMap", "SnowBaseline"});
    graph.observe_business("SnowUnknown", C::business("/chest_search_unknown", true), {"SnowUncertain"});
    graph.recovery("SnowUncertain", "navigation.chest_search_unconfirmed");
    graph.observe_business("SnowFirst", first, {"SnowContinue", "SnowInspect"});
    graph.observe("SnowContinue", C::all({dungeon, resume, C::absent(inactive)}), {"SnowBaseline"});
    graph.observe("SnowMap", map, {"SnowClosePending", "SnowWrongFloor"});
    graph.click("SnowClosePending", here, close, post, {"Combat", "Chest", "Revive", "SnowBaseline"});
    graph.observe("SnowBaseline", baseline, watch);
    graph.observe("SnowRecorded", {{"mode", "confirmed_input_result"}, {"classification", "navigation_no_route"},
        {"consume", true}}, {"SnowInspect"});
    graph.observe("SnowNoRoute", C::all({dungeon, no_route}), {"SnowInspect"});
    // 三秒停滞仅允许续走。禁用态还需连续 60 秒没有小地图进展才重新查箱。
    graph.observe("SnowStalled", C::all({dungeon, stalled, inactive, stopped}), {"SnowInspect"});
    graph.public_step("SnowResume", "navigation-resume", J::object(), watch, J::object(),
        C::all({dungeon, resume, C::absent(inactive), stopped}));
    graph.delay_after("SnowResume", 500);
    graph.poll("SnowWait", 500, watch, dungeon);

    graph.route("SnowInspect", {"Combat", "Chest", "Revive", "Blocked", "SnowWrongFloor", "SnowScan0", "SnowOpen"});
    graph.observe("SnowWrongFloor", C::all({map, C::absent(floor)}), {"SnowWrongExit"});
    graph.recovery("SnowWrongExit", "navigation.snow_floor_unconfirmed");
    graph.fixed_click("SnowOpen", dungeon, C::any({map, encounter}), {777,150}, {"SnowInspect"});
    graph.delay_after("SnowOpen", 600);
    auto icon = C::image("chest");
    icon["roi"] = scan.regions.at(0);
    icon["exclude"] = J::array();
    for (std::size_t i = 1; i < scan.regions.size(); ++i) icon["exclude"].push_back(scan.regions[i]);
    for (std::size_t i = 0; i < scan.swipes.size(); ++i) {
        const auto n = std::to_string(i);
        auto choices = events;
        choices.push_back("SnowWrongFloor");
        choices.push_back("SnowFound");
        choices.push_back("SnowMiss" + n);
        if (scan.swipes[i]) {
            const auto &s = *scan.swipes[i];
            graph.swipe("SnowScan" + n, here, C::any({map, encounter}),
                {s.from[0], s.from[1], s.to[0], s.to[1]}, choices);
            graph.delay_after("SnowScan" + n, 1200);
        } else graph.observe("SnowScan" + n, here, choices);
        graph.observe("SnowMiss" + n, C::all({here, C::absent(icon)}),
            {i + 1 < scan.swipes.size() ? "SnowScan" + std::to_string(i + 1) : "SnowEmpty"});
    }
    graph.click("SnowFound", C::all({here, icon}), close, post,
        {"Combat", "Chest", "Revive", "Blocked", "SnowNewTarget", "SnowRetryTarget", "SnowUncertain"});
    graph.delay_after("SnowFound", 600);
    // 业务条件只作分派与提交前的授权，坐标必须来自当前画面的按钮。
    graph.observe("SnowNewTarget", C::all({known, first}), {"Combat", "Chest", "Revive", "SnowChoose"});
    graph.observe("SnowRetryTarget", C::all({known, retry}), {"Combat", "Chest", "Revive", "SnowRetry"});
    for (const bool again : {false, true}) {
        const std::string name = again ? "SnowRetry" : "SnowChoose";
        graph.click(name, available, button, {{"mode", "auto_route_post"}},
            {"Combat", "Chest", "Revive", "SnowRecorded", "SnowBaseline"});
        graph.input_effect(name, again ? "WvdChestSearchRetry" : "WvdChestSearch");
        graph.hit_limit(name, 1);
    }
    // 无箱仅对本次查图有效。续路箭头在明确提示无路时也可能保持高亮。
    // 只在关图后停稳且旧提示消失时试续一次，遇敌或恢复移动即退出此分支。
    auto empty = events;
    for (const auto *node : {"SnowDone", "SnowEmptyResume", "SnowEmptyWait"}) empty.push_back(node);
    auto closed = events;
    closed.push_back("SnowEmptyBaseline");
    graph.click("SnowEmpty", C::all({here, C::absent(icon)}), close, post, closed);
    graph.observe("SnowEmptyBaseline", C::all({dungeon, baseline}), empty);
    graph.delay_after("SnowEmpty", 600);
    graph.confirm("SnowDone", "point.0", "target_completed", C::all({dungeon, inactive, known}), {"Dispatch"}, 0);
    graph.poll("SnowEmptyWait", 500, empty, dungeon);
    auto resumed = events;
    // 续路的首帧往往只有迷宫背景。等新提示或小地图移动，不能把首帧当成已移动。
    for (const auto *node : {"SnowEmptyRecorded", "SnowEmptyNoRoute", "SnowMoved", "SnowEmptyAwait"})
        resumed.push_back(node);
    auto moved = baseline;
    moved.erase("reset");
    graph.observe("SnowMoved", C::all({dungeon, moved}), {"SnowBaseline"});
    graph.poll("SnowEmptyAwait", 400, resumed, dungeon);
    graph.hit_limit("SnowEmptyAwait", 24);
    graph.public_step("SnowEmptyResume", "navigation-resume", J::object(), resumed, J::object(),
        C::all({dungeon, known, resume, C::absent(inactive), C::absent(no_route), stopped}));
    graph.observe("SnowEmptyRecorded", {{"mode", "confirmed_input_result"}, {"classification", "navigation_no_route"},
        {"consume", true}}, {"SnowExhausted", "Dispatch"});
    graph.observe("SnowEmptyNoRoute", C::all({dungeon, no_route}), {"SnowExhausted", "Dispatch"});
    graph.confirm("SnowExhausted", "point.0", "target_completed", C::all({dungeon, known, C::absent(encounter)}),
        {"Dispatch"}, 0);
}
bool automatic_target(const MapTarget &target) {
    return target.target == "stay" || target.target == "chest_auto" ||
           target.target == "mark_auto" || target.target == "dungFlag";
}
// 子图完成只是到达确认入口；仍用新帧复核任务点，而非按已发送的动作计数。
J point_confirmation(const MapTarget &target, const J &map) {
    if (automatic_target(target)) {
        if (target.harken_arrival)
            return vision::harken_floor_menu();
        const auto unavailable = C::any({C::image("NoChestCanBeFound"), C::image("theRouteToTheDestinationCannotBeFound")});
        if (target.target == "mark_auto" || target.target == "chest_auto") {
            auto focus = C::image(target.target);
            focus["mode"] = "focus_cursor";
            return C::any({unavailable, C::all({J{{"mode", "auto_route_moving"}},
                J{{"mode", "navigation_resume_unavailable"}}}),
                C::all({map, C::image(target.target), C::absent(focus)})});
        }
        return unavailable;
    }
    if (target.position) {
        J reached{{"mode", target.target == "position" ? "reached" : "through_stair"}, {"position", *target.position}};
        if (target.target != "position")
            reached["image"] = target.target;
        const auto on_map = C::all({map, reached});
        return target.harken_arrival ? C::any({on_map, vision::harken_floor_menu()}) : on_map;
    }
    auto image = C::image(target.target);
    if (!target.regions.empty()) {
        image["roi"] = target.regions.front();
        image["exclude"] = J::array();
        for (std::size_t i = 1; i < target.regions.size(); ++i)
            image["exclude"].push_back(target.regions[i]);
    }
    if (target.target == "chest")
        return C::all({map, C::absent(image)});
    auto focus = image;
    focus["mode"] = "focus_cursor";
    return C::all({map, image, C::absent(focus)});
}
}
std::string dungeon_task_stop_image(DungeonTaskStop stop) {
    switch (stop) {
    case DungeonTaskStop::None: return "";
    case DungeonTaskStop::CaveEna: return "COS/EnaTheAdventurer";
    case DungeonTaskStop::CaveRequest: return "COS/requestwasfor";
    }
    throw std::runtime_error("DUNGEON_TASK_STOP_INVALID");
}
CompiledWorkflow traverse_dungeon(const WvdTaskPlan &plan, const J &profile,
                                 const std::set<std::string> &available_images, bool allow_download,
                                 recovery::DialoguePolicy dialogue, DungeonTaskStop task_stop) {
    const auto stop_image = dungeon_task_stop_image(task_stop);
    const bool stopping = !stop_image.empty();
    const auto policy_stops = recovery::dialogue_task_stops(dialogue);
    if ((stopping && (policy_stops.size() != 1 || policy_stops.front() != stop_image)) ||
        (!stopping && !policy_stops.empty()))
        throw std::runtime_error("DUNGEON_TASK_STOP_POLICY_MISMATCH");
    const auto stop = stopping ? C::image(stop_image) : J{};
    const auto candidates = [&](J next) {
        if (stopping) next.insert(next.begin(), "TaskStop");
        return next;
    };
    if (plan.route().empty() || plan.route().size() > 64)
        throw std::runtime_error("DUNGEON_ROUTE_SIZE_INVALID");
    const auto chest_workflow = wvd::games::chest::open_chest(profile.at("WHO_WILL_OPEN_IT").get<int>(),
        profile.at("QUICK_DISARM_CHEST").get<bool>(), 0);
    // 父段需容纳完整的一次有界开箱，再保留路线/遭遇的原预算；旧 400 秒
    // 是无进展窗口，不能直接拿它截断可达 900 秒的有限子链。不是放宽帧 TTL。
    C graph("tasks.dungeon_route." + plan.definition().id, std::chrono::seconds{400} + chest_workflow.time_limit);
    graph.check_policy("navigation", {"wvd-network-retry", "wvd-pause", "wvd-download", "wvd-story", "wvd-blessing", "wvd-karma", "wvd-party-death", "wvd-party-defeat", "wvd-dialogue", "wvd-special-dialogue", "wvd-sandman"});
    graph.require_inherited_events({"wvd-party-death", "wvd-party-defeat"});
    const J combat{{"mode", "combat_active"}};
    const auto chest = vision::chest_page_condition();
    const auto revive = C::image("RiseAgain");
    const auto encounter = C::any({combat, chest, revive});
    const J input_clear{{"mode", "input_clear"}, {"phase", "navigation"}};
    const auto map = C::all({C::image("mapFlag"), C::absent(encounter), input_clear});
    const auto dungeon = C::all({J{{"mode", "auto_route_moving"}}, input_clear});
    const auto outside = C::all({C::any({C::image("Inn"), C::image("EdgeOfTown"), C::image("returntoTown"), C::image("returnText"),
                                        C::image("openworldmap"), C::image("worldmapflag")}),
                                 C::absent(C::image("mapFlag")), C::absent(encounter)});
    const auto inside = C::all({C::any({map, dungeon, encounter, vision::harken_floor_menu()}), input_clear});
    graph.route("Entry", candidates({"EnteredDungeon", "Outside", "Entered", "UnknownFrozen", "UnknownLeap", "UnknownTimeout", "UnknownLimit", "UnknownWait"}));
    // Materialize the default at finish across the caller's business body;
    // an Entry-only rule would disappear after inline append or a later step.
    // Existing explicit scopes still win and child factories receive this bool.
    recovery::preserve_download_permission(graph, allow_download);
    if (stopping) {
        graph.observe("TaskStop", stop, {"Terminal"});
    }
    graph.observe("UnknownFrozen", {{"mode", "unknown_frozen"}, {"classification", "scope_exhausted"}}, {"UnknownFrozenExit"});
    graph.recovery("UnknownFrozenExit", "dungeon.unknown_static_window");
    graph.unknown_leap("UnknownLeap", {"UnknownLeapExit"}, J::array(), true);
    graph.recovery("UnknownLeapExit", "leap.unknown");
    graph.observe("UnknownTimeout", C::business("/encounter_timed_out", true), {"UnknownTimeoutExit"});
    graph.recovery("UnknownTimeoutExit", "dungeon.encounter_timeout");
    graph.observe("UnknownLimit", {{"mode", "unknown_exhausted"}, {"classification", "scope_exhausted"}, {"max_tries", profile.at("MAX_TRY_LIMIT")}}, {"UnknownLimitExit"});
    graph.recovery("UnknownLimitExit", "dungeon.unknown_try_limit");
    // 所有已知候选均失败才等待；不在未知页点返回/1,1，也不让三秒候选超时替代十帧窗口。
    graph.poll("UnknownWait", 1000, {"Entry"});
    graph.hit_limit("UnknownWait", 128);
    graph.confirm("Entered", "dungeon.enter", "dungeon_entered", inside, {"Dispatch"});
    graph.confirm("EnteredDungeon", "dungeon.enter", "dungeon_entered", dungeon, {"EntryReady"});
    J entry_ready = J::array();
    // Resume this target's existing receipt before the normal navigation path;
    // restarting a game does not settle an interrupted target battle.
    for (std::size_t i = 0; i < plan.route().size(); ++i)
        if (plan.route()[i].shortcut_battle)
            entry_ready.push_back("ResumeTarget" + std::to_string(i));
    entry_ready.push_back("EntryNavigation");
    entry_ready.push_back("Dispatch");
    graph.route("EntryReady", std::move(entry_ready));
    graph.observe_business("EntryNavigation", C::business("/healing_required", false), {"SelectPoint"});
    J dispatch = J::array();
    if (plan.route().back().harken_arrival) dispatch.push_back("HarkenCompleted");
    for (std::size_t i = 0; i < plan.route().size(); ++i)
        if (plan.route()[i].shortcut_battle)
            dispatch.push_back("ResumeTarget" + std::to_string(i));
    for (const auto *name : {"Resume", "HealingPanel", "Map", "Combat", "Chest", "Revive", "Outside", "Blocked"})
        dispatch.push_back(name);
    if (plan.route().back().harken_arrival) dispatch.push_back("HarkenArrived");
    for (const auto *name : {"UnknownFrozen", "UnknownLeap", "UnknownTimeout", "UnknownLimit", "UnknownWait"})
        dispatch.push_back(name);
    graph.route("Dispatch", candidates(std::move(dispatch)));
    if (plan.route().back().harken_arrival) {
        // 最后一个地图点已由确认事件写入业务进度后，楼层菜单就是本段终点；
        // 不再回到需要迷宫/地图图标的 Dispatch 中等待到超时。
        graph.observe("HarkenCompleted", C::all({vision::harken_floor_menu(),
            C::business("/task_step", plan.route().size())}), {"Terminal"});
        // 地图子图可能先被随机加护打断；返回楼层菜单后仍需结合最后任务点
        // 的业务进度确认到达，不能把任意哈肯菜单直接算作完成。
        graph.observe("HarkenArrived", C::all({vision::harken_floor_menu(),
            C::business("/task_step", plan.route().size() - 1)}),
            {"Confirm" + std::to_string(plan.route().size() - 1)});
    }
    graph.observe("Blocked", C::absent(input_clear), {"ClearBlocking"});
    // 具体事件由已声明的处理器接管，没有对应处理器时保留明确失败。
    graph.recovery("ClearBlocking", "dungeon.local_overlay_unhandled");
    graph.diagnostic_candidate("Blocked");
    graph.hit_limit("Blocked", 32);
    graph.hit_limit("ClearBlocking", 32);
    graph.observe("Outside", outside, {"Terminal"});
    const auto resurrection = graph.define_child("Resurrection", recovery::revive_after_defeat(), {"BlockedExit"});
    graph.observe("Revive", revive, {"Resurrect"});
    graph.hit_limit("Revive", 32);
    graph.call_child("Resurrect", resurrection, {"Dispatch"});
    graph.hit_limit("Resurrect", 32);

    const auto battle = graph.define_child("Battle", wvd::games::combat::fight_encounter(
        profile, available_images, combat::EncounterEnd::Dungeon, plan.snow_search()));
    graph.observe("Combat", combat, {"Fight"});
    graph.call_child("Fight", battle, {"Dispatch"}, {{"blocked", {"Dispatch"}}, {"revive", {"Dispatch"}}, {"chest", {"Dispatch"}}});
    const auto box = graph.define_child("Box", chest_workflow);
    graph.observe("Chest", chest, {"OpenChest"});
    graph.call_child("OpenChest", box, {"Dispatch"}, {{"combat", {"Dispatch"}}, {"revive", {"Dispatch"}}, {"ambush", {"Dispatch"}}, {"blocked", {"Dispatch"}}, {"retry", {"Dispatch"}}});

    const auto heal = graph.define_child("Heal", supply::recover_in_dungeon());
    graph.observe("HealingPanel", C::all({C::any({C::image("trait"), C::image("recover")}),
        C::absent(encounter)}), {"Heal"});
    graph.confirm("Resume", "dungeon.resume", "dungeon_resumed", dungeon, {"Heal"});
    const bool bypass = profile.at("BYPASS_THE_WALL").get<bool>() && plan.definition().type == "dungeon";
    graph.call_child("Heal", heal, candidates({bypass ? "BypassWall" : "SelectPoint"}), {{"encounter", {"Dispatch"}}, {"blocked", {"Dispatch"}}});
    if (bypass) {
        const auto wall = graph.define_child("Wall", navigation::bypass_wall_after_restart(), {"InterruptedExit"});
        graph.call_child("BypassWall", wall, {"Blocked", "Combat", "Chest", "Revive", "Outside", "HealingPanel", "SelectPoint"});
    }
    // 与旧 StateDungeon 一致，仅 Dungeon 分支调度角色恢复；已打开地图时不新增关闭地图动作。
    graph.observe("Map", map, {"SelectPoint"});

    J points = J::array();
    for (std::size_t i = 0; i < plan.route().size(); ++i)
        points.push_back("Point" + std::to_string(i));
    points.push_back("Finished");
    graph.route("SelectPoint", candidates({"NavigationReady", "Blocked", "Combat", "Chest", "Revive", "Outside", "Finished"}));
    graph.observe("NavigationReady", automatic_target(plan.route().front()) ?
        C::any({J{{"mode", "auto_route_moving"}}, map}) : C::any({dungeon, map}), points);
    graph.observe_business("Finished", C::business("/task_step", plan.route().size()), {"Terminal"});
    for (std::size_t i = 0; i < plan.route().size(); ++i) {
        const auto &target = plan.route()[i];
        const auto suffix = std::to_string(i);
        if (plan.snow_search() && i == 0) {
            const auto scan = plan.with_route({{"chest"}});
            snow_search(graph, scan.route().front(), dungeon, map, encounter);
            continue;
        }
        const bool automatic = automatic_target(target);
        auto child = automatic ? navigation::auto_route(target.target, target.shortcut_battle)
                               : navigation::reach_map_target(target, plan.floor());
        J normal{{"encounter", {"Dispatch"}}, {"blocked", {"Dispatch"}}};
        if (automatic) {
            normal["stopped"] = {"Dispatch"};
            if (target.shortcut_battle) {
                // 此标记路线不靠地图坐标证明完成；目标战斗复用同一Battle定义，
                // 后续步骤由作者流程控制。普通停止不冒充击杀。
                const auto active = C::all({C::business("/target_encounter/active", true),
                    C::business("/target_encounter/unit_matches", true),
                    C::business("/target_encounter/point", i)});
                const auto authorized = C::business("/target_encounter/resume_authorized", true);
                graph.observe("ResumeTarget" + suffix, active, {"TargetDispatch" + suffix});
                graph.route("TargetEncounter" + suffix, {"TargetStart" + suffix, "Chest", "Revive", "Dispatch"});
                graph.confirm("TargetStart" + suffix, "target.begin." + suffix,
                    "target_encounter_started", combat, {"FightTarget" + suffix}, i);
                graph.observe("TargetCombat" + suffix, C::all({combat, active, authorized}), {"TargetStart" + suffix});
                graph.call_child("FightTarget" + suffix, battle, {"TargetDispatch" + suffix},
                    {{"blocked", {"TargetInterrupted" + suffix}}, {"revive", {"TargetInterrupted" + suffix}},
                     {"chest", {"TargetInterrupted" + suffix}}});
                graph.confirm("TargetInterrupted" + suffix, "target.interlude." + suffix,
                    "target_encounter_interrupted", active, {"TargetDispatch" + suffix}, i);
                graph.route("TargetDispatch" + suffix, {"TargetConfirmed" + suffix, "TargetRevive" + suffix,
                    "TargetChestEnd" + suffix, "TargetChest" + suffix, "TargetCombat" + suffix, "TargetResult" + suffix,
                    "TargetReacquire" + suffix, "TargetIdentityUnknown" + suffix, "TargetWait" + suffix});
                graph.observe("TargetConfirmed" + suffix, C::all({active, C::business("/target_encounter/phase", 3)}),
                    {"AfterTargetBattle" + suffix});
                // A chest UI after this attributed battle is an end boundary,
                // even when the short intervening dungeon frame was not captured.
                const J chest_end{{"mode", "target_chest_end"}};
                graph.observe("TargetChestEnd" + suffix, C::all({active, authorized, chest_end}),
                    {"ConfirmTargetChestEnd" + suffix});
                graph.confirm("ConfirmTargetChestEnd" + suffix, "target.chest-end." + suffix,
                    "target_encounter_chest_result", chest_end, {"AfterTargetBattle" + suffix}, i);
                graph.observe("TargetRevive" + suffix, C::all({active, revive}), {"ResurrectTarget" + suffix});
                graph.call_child("ResurrectTarget" + suffix, resurrection, {"TargetDispatch" + suffix});
                graph.observe("TargetChest" + suffix, C::all({active, chest}), {"OpenTargetChest" + suffix});
                graph.call_child("OpenTargetChest" + suffix, box, {"TargetDispatch" + suffix},
                    {{"combat", {"TargetContinuationLost" + suffix}}, {"revive", {"TargetDispatch" + suffix}},
                     {"ambush", {"TargetContinuationLost" + suffix}}, {"blocked", {"TargetDispatch" + suffix}},
                     {"retry", {"TargetDispatch" + suffix}}});
                graph.confirm("TargetContinuationLost" + suffix, "target.ambiguous." + suffix,
                    "target_continuation_lost", active, {"TargetDispatch" + suffix}, i);
                graph.confirm("TargetResult" + suffix, "target.result." + suffix, "target_encounter_result",
                    C::all({active, authorized, dungeon}), {"AfterTargetBattle" + suffix}, i);
                graph.observe("TargetReacquire" + suffix, C::all({active, C::absent(authorized), dungeon}),
                    {"TargetReacquirePrepared" + suffix});
                graph.observe("TargetIdentityUnknown" + suffix, C::all({active, C::absent(authorized), combat}),
                    {"FightUnattributed" + suffix});
                // A restored battle is playable, but is not proof of the old
                // target's identity. Finish it, then reacquire the route point.
                graph.call_child("FightUnattributed" + suffix, battle, {"TargetDispatch" + suffix},
                    {{"blocked", {"TargetDispatch" + suffix}}, {"revive", {"TargetDispatch" + suffix}},
                     {"chest", {"TargetDispatch" + suffix}}});
                graph.confirm("TargetReacquirePrepared" + suffix, "target.reacquire." + suffix,
                    "target_reacquire_prepared", C::all({active, C::absent(authorized), dungeon}), {"SelectPoint"}, i);
                graph.poll("TargetWait" + suffix, 250, {"TargetDispatch" + suffix});
                graph.public_step("AfterTargetBattle" + suffix, "after-target-battle", J::object(),
                    {"Confirm" + suffix, "AfterTargetResult" + suffix});
                // 战后可以立即出现宝箱或另一场遭遇；已成功的目标战斗不能因此
                // 丢回未完成的导航点。未知/加载页只重观测，事件仍由原处理器接管。
                graph.poll("AfterTargetResult" + suffix, 250,
                    {"Confirm" + suffix, "Outside", "AfterTargetResult" + suffix});
                normal["encounter"] = {"TargetEncounter" + suffix};
            } else if (target.target == "mark_auto" || target.target == "chest_auto") {
                // 旧 startAuto 在停止后仍会打开地图并执行 StateMapSearch。
                // 不能只回 Dispatch 再点同一自动按钮，否则到达标记后永远不推进。
                J exits{{"encounter", {"Dispatch"}}, {"blocked", {"Dispatch"}}};
                if (plan.floor())
                    exits["floor"] = {"Retreat"};
                const auto map_definition = graph.define_child("AutoMap" + suffix, navigation::reach_map_target(target, plan.floor()));
                const auto map_entry = "CallAutoMap" + suffix;
                graph.call_child(map_entry, map_definition, candidates({"Outside", "Confirm" + suffix}), exits);
                normal["stopped"] = {map_entry};
                if (target.target == "chest_auto")
                    normal["unavailable"] = {map_entry};
            }
        } else if (plan.floor())
            normal["floor"] = {"Retreat"};
        const auto route_definition = graph.define_child("Route" + suffix, child);
        const auto route = "CallRoute" + suffix;
        if (automatic && target.target != "dungFlag" && target.target != "stay") {
            if (target.shortcut_battle)
                normal["destination_finished"] = {"NavigationTerminated" + suffix};
            graph.confirm("NavigationTerminated" + suffix, "navigation.terminated." + suffix,
                "target_navigation_terminated", target.shortcut_battle ? input_clear : J{{"mode", "confirmed_input_result"},
                    {"classification", "navigation_no_route"}, {"consume", true}},
                {"ConfirmNavigation" + suffix}, i);
            graph.confirm("ConfirmNavigation" + suffix, "point." + suffix, "target_completed",
                C::all({input_clear, inside}), {"Dispatch"}, i);
        }
        J completed_route = {"Outside"};
        if (automatic && target.target != "dungFlag" && target.target != "stay" && !target.shortcut_battle)
            completed_route.push_back("NavigationTerminated" + suffix);
        completed_route.push_back("Confirm" + suffix);
        graph.call_child(route, route_definition,
            candidates(std::move(completed_route)), normal);
        graph.observe_business("Point" + suffix, C::business("/task_step", i), {route});
        graph.confirm("Confirm" + suffix, "point." + suffix, "target_completed",
            // Advancing an already settled target is bookkeeping, not an
            // input or proof of the next page. The next route admits its scene.
            target.shortcut_battle ?
                C::all({C::business("/target_encounter/active", true),
                    C::business("/target_encounter/unit_matches", true),
                    C::business("/target_encounter/point", i),
                    C::business("/target_encounter/phase", 3)}) :
                C::all({J{{"mode", "input_clear"}}, point_confirmation(target, map)}), {"Dispatch"}, i);
    }
    if (plan.floor()) {
        const auto retreat = graph.define_child("WrongFloor", navigation::auto_route("dungFlag"));
        graph.call_child("Retreat", retreat, {"Outside", "Dispatch"},
            {{"encounter", {"Dispatch"}}, {"stopped", {"Dispatch"}}, {"blocked", {"Dispatch"}}});
    }
    // 正面业务先分类；未知窗口和重启/转交判据只能在当前业务及事件均不符后检查。
    // 本次不削弱 UnknownWindow 的旧判据，只改变它被调用的位置。
    for (const auto *name : {"UnknownFrozen", "UnknownLeap", "UnknownTimeout", "UnknownLimit"})
        graph.diagnostic_candidate(name);
    // 分类成功显式打断连续未知窗口，避免挪到末尾后遗留上一段未知历史。
    for (const auto *name : {"Entered", "EnteredDungeon", "NavigationReady", "Outside", "Combat", "Chest", "Revive",
                             "HealingPanel", "Resume", "Map"})
        graph.mark_known_scene(name);
    if (stopping) graph.mark_known_scene("TaskStop");
    if (plan.route().back().harken_arrival) {
        graph.mark_known_scene("HarkenCompleted");
        graph.mark_known_scene("HarkenArrived");
    }
    return graph.finish();
}
}
