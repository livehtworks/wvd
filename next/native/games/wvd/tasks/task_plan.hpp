#pragma once
#include "quest_catalog.hpp"
#include <array>
#include <optional>
#include <variant>

namespace wvd::games {
using TaskPoint = std::array<int, 2>;
struct TaskSwipe {
    TaskPoint from, to;
};
struct TaskPattern {
    std::string name;
};
// 旧 fallback 列表是顺序动作，不是 Maa next 的识别候选。
struct TaskAction {
    std::variant<std::monostate, TaskPoint, TaskSwipe, TaskPattern, std::vector<TaskAction>> value;
};
struct WorldDestination {
    std::string target;
    std::optional<TaskSwipe> swipe;
    TaskPoint dismiss{550, 1};
};
struct TaskTimeLeap {
    std::string target, chapter;
};
struct EntryStep {
    enum class Kind { FindAndPress, WorldMap, Event } kind;
    std::string target;
    TaskAction fallback;
    std::optional<WorldDestination> world;
    double interval_seconds;
    bool final_step;
};
struct MapTarget {
    std::string target;
    std::vector<std::optional<TaskSwipe>> swipes;
    // 第三个旧参数按目标类型解释，不能一概当 ROI。
    enum class Hint { None, Position, StairReference, Regions } hint;
    std::optional<TaskPoint> position;
    std::string stair_reference;
    std::vector<std::array<int, 4>> regions;
    bool harken_arrival = false;
    // 标记处只有目标遭遇的路线：不打开地图，成功战斗回执才推进此任务点。
    bool shortcut_battle{};
};

class WvdTaskPlan {
  public:
    static WvdTaskPlan parse(const WvdQuestDefinition &definition, const std::string &locale = {});
    bool snow_search() const { return snow_search_; }
    // 专项代码中的 StateDungeon([...]) 是局部路线，不改写目录中的原始任务树。
    WvdTaskPlan with_route(const nlohmann::json &targets) const;
    WvdTaskPlan with_last_harken_arrival() const;
    WvdTaskPlan with_entry(const nlohmann::json &steps) const;
    WvdTaskPlan with_floor(const std::string &image) const;
    WvdTaskPlan with_shortcut_battle() const;
    nlohmann::json inspect() const;
    const std::vector<EntryStep> &entry_steps() const { return entry_; }
    const std::vector<MapTarget> &route() const { return route_; }
    const std::optional<std::string> &pre_entry() const { return pre_entry_; }
    const std::optional<std::string> &floor() const { return floor_; }
    const std::optional<WorldDestination> &return_destination() const { return return_; }
    const std::optional<TaskTimeLeap> &time_leap() const { return time_leap_; }
    const WvdQuestDefinition &definition() const { return definition_; }

  private:
    bool snow_search_{};
    WvdQuestDefinition definition_;
    std::vector<EntryStep> entry_;
    std::vector<MapTarget> route_;
    std::optional<WorldDestination> return_;
    std::optional<std::string> pre_entry_, floor_;
    std::optional<TaskTimeLeap> time_leap_;
};
} // namespace wvd::games
