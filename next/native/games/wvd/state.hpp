#pragma once
#include "combat/strategy.hpp"
#include "chest/selection.hpp"
#include "contracts/business_state.hpp"
#include "supply/policy.hpp"
#include "karma.hpp"
#include "mining/progress.hpp"
#include "quests/manual_separation.hpp"
#include "quests/sleep_visits.hpp"
#include "quests/bounty_cycle.hpp"
#include "quests/featured_visit.hpp"
#include "quests/golden_chest.hpp"
#include "quests/sandman.hpp"
#include "quests/gold_income.hpp"
#include "quests/bull_cave.hpp"
#include "quests/steel_trial.hpp"
#include "quests/repel_forces.hpp"
#include "quests/fordraig.hpp"
#include "quests/cave_of_separation.hpp"
#include "fishing/progress.hpp"
#include "recovery/leap_wait.hpp"
#include <map>

namespace wvd::games {
// 游戏层仅存业务事实，不保存 Controller、图像、坐标或识别结果。
class WvdRunState final : public contracts::BusinessRunState {
  public:
    WvdRunState(nlohmann::json profile, const contracts::StateCreationContext &creation,
                std::unique_ptr<KarmaCommitPort> karma_writer = {},
                nlohmann::json handoff_source = nullptr);
    bool observe_unknown_leap(std::uint64_t unknown_samples, std::uint64_t generation,
                              std::uint64_t frame_id);
    bool poll_leap_wait();
    bool inn_payment_ready() const;
    void inn_payment_submitted(bool delivery_unknown);
    void enter_dungeon();
    void target_point_completed();
    void observe_combat(bool special = false, const std::string &enemy_rule = {});
    void observe_chest();
    void chest_search_submitted(bool delivery_unknown);
    void prepare_chest_character(const std::array<bool, 6> &fear, int preferred, std::uint32_t seed);
    void resume_dungeon();
    bool healing_required() const;
    bool healing_input_ready() const;
    void healing_input_submitted(bool delivery_unknown);
    void resurrected();
    void restart_game();
    void dungeon_completed();
    void bag_clear_completed();
    supply::RestDecision rest_decision(bool pickaxes_exhausted = false) const;
    std::optional<SkillSelection> select_skill(const std::vector<PortraitScore> &scores) const;
    bool confirm_skill(const SkillSelection &, SkillOutcome);
    void prepare_skill(const std::vector<PortraitScore> &, const nlohmann::json &catalog, bool direct_attack = false);
    bool finish_prepared_skill(std::size_t index, SkillOutcome);
    std::string confirmation_id(const std::string &operation, const std::string &event) const;
    // 回放同一操作不重复修改业务；相同 ID 的不同效果拒绝。观察仍须来自当前代次。
    bool confirm_event(const std::string &operation, const std::string &event,
                       std::uint64_t generation, std::uint64_t frame_id,
                       std::optional<std::size_t> expected_step = {},
                       std::optional<std::size_t> reward_index = {}, const std::string &enemy_rule = {});

  protected:
    void on_segment(contracts::SegmentBoundary, std::uint64_t, std::size_t) override;
    nlohmann::json summarize() const override;
    nlohmann::json summarize_field(const std::string &) const override;

  private:
    using TimePoint = contracts::MonotonicClock::TimePoint;
    const nlohmann::json profile_;
    const std::string identity_;
    const std::shared_ptr<const contracts::MonotonicClock> clock_;
    const nlohmann::json handoff_source_;
    nlohmann::json handoff_intent_;
    recovery::LeapWait leap_wait_;
    std::size_t leap_sequence_{};
    CombatStrategy strategy_;
    std::uint64_t generation_{};
    std::size_t unit_index_{}, task_step_{}, dungeons_{}, combats_{}, chests_{}, crashes_{},
        last_bag_clear_{};
    TimePoint started_;
    std::optional<TimePoint> combat_started_, chest_started_, lap_started_;
    std::optional<double> last_lap_seconds_;
    void settle_legacy_lap(TimePoint now);
    void settle_encounter_handoff(bool combat);
    double combat_seconds_{}, chest_seconds_{}, total_seconds_{};
    unsigned chest_search_attempts_{};
    bool chest_search_unknown_{};
    bool pending_combat_{}, pending_chest_{}, need_initial_recover_{true}, recover_after_rez_{},
        met_encounter_{}, combat_speed_{}, zoom_world_map_{};
    // One target attempt belongs to this Run, route and point, across recovery generations.
    struct TargetEncounter {
        std::size_t unit{}, route{}, point{}, attempt{}, combat{};
        int phase{}; // 0 idle, 1 fighting, 2 interlude, 3 confirmed, 4 settled/retired; reason distinguishes them.
        bool resume_authorized{};
        std::string completion_reason;
        bool identity_lost{};
    } target_encounter_;
    std::size_t target_attempt_sequence_{};
    std::size_t wall_bypass_step_{3}, wall_bypass_sequence_{};
    std::size_t trap_cycles_completed_{};
    std::optional<std::size_t> trap_unit_;
    std::optional<std::size_t> giant_unit_;
    bool giant_route_completed_{};
    std::size_t giant_cycles_completed_{};
    bool giant_rest_due() const;
    bool encounter_timed_out() const;
    bool dark_light_active_{};
    mining::Progress mining_;
    fishing::Progress fishing_;
    quests::ManualSeparation manual_separation_;
    quests::SleepVisits sleep_;
    quests::BountyCycle bounty_cycle_;
    std::size_t bounty_reports_{};
    std::size_t bounty_reveals_{};
    bool bounty_report_pending_{};
    bool special_dialogue_pending_{};
    std::size_t special_dialogue_sequence_{}, special_dialogues_completed_{};
    quests::FeaturedVisit featured_visit_;
    quests::GoldenChestCycle golden_chest_;
    quests::SandmanCycle sandman_;
    quests::GoldIncomeCycle gold_income_;
    quests::BullCaveCycle bull_cave_;
    quests::SteelTrial steel_trial_;
    quests::RepelForces repel_forces_;
    quests::FordraigCycle fordraig_;
    quests::CaveOfSeparation cave_of_separation_;
    bool setting_is(const char *name, const char *zh, const char *en) const;
    std::map<std::string, nlohmann::json> confirmations_;
    nlohmann::json last_confirmation_;
    std::optional<SkillSelection> prepared_;
    std::size_t prepared_index_{};
    std::string prepared_portrait_;
    std::string attack_portrait_;
    void clear_prepared();
    bool combat_actor_recognized_{};
    bool lifecycle_recovery_active_{};
    std::size_t lifecycle_recovery_sequence_{};
    bool healing_pending_{}, healing_active_{};
    std::size_t healing_sequence_{};
    bool healing_attempt_finished_{};
    unsigned healing_submissions_{};
    bool healing_delivery_unknown_{};
    bool inn_rest_completed_{}, inn_payment_pending_{};
    std::size_t supply_cycle_{}, inn_rests_{};
    std::optional<std::size_t> inn_payment_cycle_;
    unsigned inn_payment_submissions_{};
    bool inn_payment_delivery_unknown_{};
    std::optional<TimePoint> inn_payment_last_submit_;
    enum class Encounter { None, Combat, Chest } last_encounter_{Encounter::None};
    // 遭遇编号不等于成功次数：复活取消一次待计数事件后仍不能重用其幂等 ID。
    std::size_t combat_sequence_{}, chest_sequence_{}, revival_sequence_{}, revivals_{};
    // Retain the ended fight's identity across a brief dungeon-to-chest transition.
    std::size_t settled_combat_sequence_{};
    bool revival_pending_{};
    // 队友死亡提示不等于全队复活：只重置策略，不撤销遭遇计数或设置战后恢复。
    std::size_t death_prompt_sequence_{};
    bool death_prompt_pending_{};
    bool suicide_requested_{};
    std::size_t party_defeat_sequence_{};
    chest::Selection chest_selection_;
    std::unique_ptr<KarmaCommitPort> karma_writer_;
    std::string karma_value_;
    std::optional<KarmaChoice> karma_choice_;
    std::size_t karma_sequence_{};
    nlohmann::json karma_effect_;
};
} // namespace wvd::games
