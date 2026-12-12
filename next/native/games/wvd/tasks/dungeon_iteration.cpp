#include "dungeon_iteration.hpp"
#include "departure.hpp"
#include "games/wvd/navigation/harken_exit.hpp"
#include "games/wvd/vision/location_probes.hpp"
#include "games/wvd/navigation/dungeon_entry.hpp"
#include "games/wvd/recovery/boot.hpp"

namespace wvd::games::tasks {
CompiledWorkflow dungeon_iteration(const WvdTaskPlan &plan, const nlohmann::json &profile,
                                    const std::set<std::string> &available_images, bool allow_download) {
    using C = PipelineCompiler;
    using J = nlohmann::json;
    if (plan.definition().type != "dungeon")
        throw std::runtime_error("DUNGEON_ITERATION_TYPE_INVALID");
    const auto dungeon_workflow = traverse_dungeon(plan, profile, available_images, allow_download);
    // 外层不能仍用旧 760 秒先截断已扩大但有限的路线。保留原有 360 秒
    // 入本/补给余量；加启动恢复后的最长定义仍在编译器 30 分钟硬上限内。
    C graph("tasks.dungeon_iteration." + plan.definition().id, dungeon_workflow.time_limit + std::chrono::seconds{360});
    auto reward = C::image("chest_reward_advance");
    reward["roi"] = {730, 1330, 170, 270};
    const auto inside = C::any({C::image("dungFlag"), C::image("mapFlag"), C::image("chestFlag"),
                                C::image("whowillopenit"), reward, C::image("RiseAgain"), J{{"mode", "combat_active"}}});
    const auto back = plan.snow_search() ? vision::resource("outskirts.return.village", "zh-Hant") : C::image("returntoTown");
    const auto outside = C::all({C::any({C::image("Inn"), C::image("EdgeOfTown"), back,
                                        C::image("openworldmap"), C::image("returnText"), C::image("worldmapflag")}),
                                 C::absent(inside)});
    const auto entrance = C::all({C::any({C::image("Inn"), C::image("EdgeOfTown"), back, C::image("openworldmap")}),
                                  C::absent(inside), C::absent(C::image("worldmapflag")), C::absent(C::image("returnText"))});
    graph.route("Entry", {"Blocked", "AlreadyInside", "Outside"});
    graph.hit_limit("Entry", 32);
    graph.observe("Blocked", {{"mode", "blocking_screen"}}, {"ClearBlocking"});
    graph.hit_limit("Blocked", 32);
    const auto common = graph.define_child("Common", recovery::clear_common_screens(allow_download, recovery::DialoguePolicy::Default, !plan.snow_search()));
    graph.call_child("ClearBlocking", common, {"Entry"});
    graph.hit_limit("ClearBlocking", 32);
    graph.observe("AlreadyInside", inside, {"Traverse"});
    graph.observe("Outside", outside, {"Prepare"});
    const auto prepare = graph.append("Departure", prepare_departure(plan, profile, false, allow_download), {"CountDeparture"},
        {{"InsideExit", {"AlreadyInside"}}});
    graph.route("Prepare", {prepare});
    // 与旧 DungeonFarm 一致，在 EOT 前结算上一轮；从本内启动不伪造一次 EOT 结算。
    graph.confirm("CountDeparture", "farm.departure", "dungeon_completed", entrance, {"EnterDungeon"});
    const auto enter = graph.append("Enter", navigation::enter_dungeon(plan, false, allow_download), {"Traverse"});
    graph.route("EnterDungeon", {enter});
    const auto route = graph.define_child("Dungeon", dungeon_workflow);
    if (plan.snow_search()) {
        const auto leave = graph.define_child("Leave", navigation::leave_harken(true));
        graph.call_child("Traverse", route, {"ReturnVillage"});
        graph.call_child("ReturnVillage", leave, {"SupplyDue", "SupplySkipped"});
        graph.observe_business("SupplyDue", C::business("/city_supply_due", true), {"PrepareSupply"});
        graph.observe_business("SupplySkipped", C::business("/city_supply_due", false), {"Terminal"});
        const auto supply = graph.define_child("Supply", prepare_departure(plan, profile, false, allow_download),
            {"InsideExit"});
        graph.call_child("PrepareSupply", supply, {"Terminal"});
    } else graph.call_child("Traverse", route, {"Terminal"});
    auto result = graph.finish();
    if (plan.snow_search()) {
        // 固定楼层复用悬赏的固定地图事件集，保留网络、剧情、加护及伤亡保护。
        result.random_maze_events = false;
        result.refresh_images();
    }
    return result;
}
}
