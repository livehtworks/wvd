#include "business_condition.hpp"
#include <set>
#include <stdexcept>

namespace wvd::games {
const std::string &checked_business_field(const nlohmann::json &parameters) {
    static const std::set<std::string> fields{
        "/task_step", "/pending_combat", "/pending_chest", "/need_initial_recover",
        "/lifecycle_recovery_active", "/chest_search_attempts", "/chest_search_unknown",
        "/target_encounter/active", "/target_encounter/phase", "/target_encounter/unit_matches",
        "/target_encounter/point", "/target_encounter/resume_authorized",
        "/recover_after_rez", "/met_encounter", "/dungeons", "/combats", "/chests", "/strategy/automatic",
        "/has_prepared_skill", "/combat_actor_recognized", "/prepared_skill_index", "/healing_required", "/healing_active", "/healing_submissions", "/chest_has_character", "/chest_character",
        "/ordinary_rest_due", "/party_refresh_due", "/city_supply_due", "/inn_rest_completed", "/inn_payment_pending", "/inn_payment/submitted", "/death_prompt_pending", "/wall_bypass_step",
        "/giant_route_completed", "/giant_rest_due", "/giant_cycle_active",
        "/dark_light_active", "/encounter_timed_out", "/unit_index",
        "/manual_separation/phase", "/manual_separation/transfer_pending",
        "/bounty_report_pending",
        "/special_dialogue_pending",
        "/featured_visit/pending", "/featured_visit/active",
        "/golden_chest/phase", "/golden_chest/active", "/golden_chest/unit_matches", "/golden_chest/leap_pending",
        "/sandman/phase", "/sandman/active", "/sandman/unit_matches", "/sandman/leap_pending", "/sandman/bondmate_confirmed",
        "/sandman/completed_unit_matches",
        "/gold_income/phase", "/gold_income/active", "/gold_income/unit_matches", "/gold_income/pending",
        "/bull_cave/phase", "/bull_cave/active", "/bull_cave/unit_matches", "/bull_cave/leap_pending",
        "/steel_trial/phase", "/steel_trial/active", "/steel_trial/unit_matches", "/steel_trial/pending", "/steel_trial/rest_due",
        "/repel_forces/phase", "/repel_forces/active", "/repel_forces/unit_matches", "/repel_forces/pending", "/repel_forces/battles_in_pair",
        "/fordraig/active", "/fordraig/phase", "/fordraig/pending", "/fordraig/unit_matches",
        "/cave_of_separation/phase", "/cave_of_separation/active", "/cave_of_separation/pending",
        "/cave_of_separation/request_seen", "/cave_of_separation/unit_matches", "/cave_of_separation/segment_complete",
        "/fishing/reward_pending",
        "/fishing/waiting", "/fishing/timed_out",
        "/fishing/casting_pending",
        "/fishing/refill_phase", "/fishing/transfer_inputs_confirmed", "/fishing/transfer_pending",
        "/sleep/batch_complete", "/sleep/visit_active",
        "/bounty_cycle/active", "/bounty_cycle/phase", "/bounty_cycle/unit_matches", "/bounty_cycle/segment_complete",
        "/bounty_cycle/rest_due", "/bounty_cycle/transfer_pending", "/bounty_cycle/reports_remaining",
        "/mining/refill_pending", "/mining/party_ready", "/mining/reward_visible",
        "/karma_ambush", "/karma_pending"};
    const auto &path = parameters.at("field").get_ref<const std::string &>();
    if (!fields.contains(path))
        throw std::runtime_error("BUSINESS_CONDITION_FIELD_INVALID");
    return path;
}
bool business_condition(const nlohmann::json &summary, const nlohmann::json &parameters, bool scalar_value) {
    const auto &path = checked_business_field(parameters);
    const auto &actual = scalar_value ? summary : summary.at(nlohmann::json::json_pointer(path));
    const auto &expected = parameters.at("value");
    const auto comparison = parameters.value("comparison", "eq");
    if ((path == "/prepared_skill_index" || path == "/chest_character") && actual.is_null())
        return false;
    if (actual.is_boolean()) {
        if (!expected.is_boolean() || comparison != "eq")
            throw std::runtime_error("BUSINESS_CONDITION_TYPE_INVALID");
        return actual == expected;
    }
    if (!actual.is_number_integer() || !expected.is_number_integer() || expected < 0 ||
        (comparison != "eq" && comparison != "gte"))
        throw std::runtime_error("BUSINESS_CONDITION_TYPE_INVALID");
    return comparison == "eq" ? actual == expected : actual >= expected;
}
}
