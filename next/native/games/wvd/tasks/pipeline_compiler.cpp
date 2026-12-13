#include "pipeline_compiler.hpp"
#include "public_step_scope.hpp"
#include "locale_assets.hpp"
#include "games/wvd/vision/boot_probes.hpp"
#include "games/wvd/vision/navigation_probes.hpp"
#include "games/wvd/vision/builtin_probes.hpp"
#include "games/wvd/vision/combat_phase_probes.hpp"
#include "games/wvd/vision/dialogue_probes.hpp"
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

namespace wvd::games::tasks {
using J = nlohmann::json;
namespace {
void require(bool value, const char *code) {
    if (!value)
        throw std::runtime_error(code);
}
J compact_condition(const J &condition) {
    const auto mode = condition.value("mode", "");
    if (mode != "all" && mode != "any" && mode != "not") return condition;
    auto result = condition;
    J children = J::array();
    for (const auto &child : condition.at("conditions")) {
        auto nested = compact_condition(child);
        // 只合并同类布尔包装，保留叶子顺序、错误与输入授权；不短路/去重。
        if (mode != "not" && nested.size() == 2 && nested.value("mode", "") == mode &&
            nested.at("conditions").size() + children.size() <= 16) {
            for (auto &leaf : nested.at("conditions")) children.push_back(std::move(leaf));
        } else children.push_back(std::move(nested));
    }
    // 若合并后的整层超限，保留原结构，而不是扩大运行合同。
    if (children.size() <= 16) result["conditions"] = std::move(children);
    return result;
}
// Routing-only business predicates never authorize input. Keep the full
// predicate in scene/guard; fixed input gets a separate visual region proof.
std::optional<J> visual_authority(const J &condition) {
    const auto mode = condition.value("mode", "");
    if (mode == "business") return std::nullopt;
    if (mode != "all" && mode != "any" && mode != "not") return condition;
    J children = J::array();
    for (const auto &child : condition.at("conditions"))
        if (auto visual = visual_authority(child)) children.push_back(std::move(*visual));
    if (children.empty()) return std::nullopt;
    auto result = condition;
    result["conditions"] = std::move(children);
    return result;
}
J fixed_authority(const J &scene) {
    auto visual = visual_authority(scene);
    require(visual.has_value(), "COMPILE_INPUT_VISUAL_AUTHORITY_REQUIRED");
    return std::move(*visual);
}
const J &scope_rules(const J &scope) {
    if (!scope.is_array()) {
        require(scope.is_object() && scope.contains("rules") && scope.at("rules").is_array() &&
            scope.contains("disabled") && scope.at("disabled").is_array(),
            "COMPILE_EVENT_SCOPE_INVALID");
        for (const auto &id : scope.at("disabled"))
            require(id.is_string() && !id.get<std::string>().empty(),
                "COMPILE_EVENT_SCOPE_INVALID");
    }
    const auto &rules = scope.is_array() ? scope : scope.at("rules");
    for (const auto &rule : rules) {
        if (rule.value("disposition", "handled") != "external_blocked") continue;
        const auto invalid = [&](const char *field) {
            throw std::runtime_error("COMPILE_EVENT_STOP_INVALID:" + rule.value("source_node", "") +
                ":" + rule.value("id", "") + ":" + field);
        };
        // Native lowering does not consume handler or continuation metadata for
        // a direct stop. Reject it here rather than silently changing semantics.
        for (const auto *field : {"entry", "local_counters", "resume"})
            if (rule.contains(field)) invalid(field);
        if (rule.value("on_device_restart", false)) invalid("on_device_restart");
        if (!rule.contains("reason") || !rule.at("reason").is_string() ||
            rule.at("reason").get_ref<const std::string &>().empty()) invalid("reason");
    }
    return rules;
}
struct ImageCollector {
std::string locale;
bool random_maze_events{true};
void add_image(std::string name, std::set<std::string> &images, std::set<std::string> &expanded_modes) {
    if (name.ends_with(".png")) name.resize(name.size() - 4);
    const auto probe = localize_implicit_probe(J{{"mode", "template"}, {"image", name}}, locale);
    if (probe && (probe->value("mode", "") != "template" || probe->value("image", "") != name)) {
        collect_images(*probe, images, expanded_modes);
        return;
    }
    images.insert(name + ".png");
}
void collect_images(const J &value, std::set<std::string> &images, std::set<std::string> &expanded_modes) {
    if (value.is_object()) {
        if (!locale.empty() && value.contains("locale_only") && value.at("locale_only") != locale) return;
        if (!random_maze_events && random_maze_probe(value)) return;
        const auto mode = value.value("mode", "");
        // Only templates can be localized. Copying every parent subtree here
        // repeats allocations for all descendants before the recursive scan.
        if (mode == "template") {
            const auto localized = localize_implicit_probe(value, locale);
            if (localized && *localized != value) {
                collect_images(*localized, images, expanded_modes);
                return;
            }
        }
        // 专用识别器内部加载的资源也必须进入发布清单，不能等运行才发现缺图。
        // 常量隐式依赖在本次收集内只展开一次；显式 image/动态参数仍逐项收集。
        // 不缓存整份图或跨编译共享结果，validate 仍独立重算完整资源集合。
        const bool expand = expanded_modes.insert(mode + ":" + value.value("classification", "legacy") + ":" + value.value("phase", "")).second;
        if (expand) {
            if (mode == "combat_phase") collect_images(vision::combat_phase_dependencies(value.at("phase").get<std::string>()), images, expanded_modes);
            if (mode == "chest_phase") collect_images(vision::chest_phase_dependencies(), images, expanded_modes);
            if (auto probe = vision::builtin_template_probe(mode)) collect_images(*probe, images, expanded_modes);
            collect_images(vision::implicit_ocr_probes(mode), images, expanded_modes);
            if (mode == "movement_stopped") collect_images(vision::movement_page_probes(locale), images, expanded_modes);
        }
        if (expand && mode == "featured_request_accepted") add_image("request_accepted.png", images, expanded_modes);
        if (expand && mode == "fishing_bait_empty") {
            add_image("fishing/nobait.png", images, expanded_modes);
            add_image("fishing/8bait.png", images, expanded_modes);
        }
        if (expand && mode == "fishing_reward") {
            for (auto name : {"CloseFishInfo", "size_small", "size_average", "size_large", "鲈鱼", "雅罗", "鲶鱼", "鳟鱼", "鳗鱼", "三文鱼", "杂鱼"})
                add_image(std::string("fishing/") + name + ".png", images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
        }
        if (expand && mode == "fishing_bobber") add_image("fishing/bobber.png", images, expanded_modes);
        if (expand && mode == "fishing_unknown") {
            for (auto name : {"fishing/cast", "fishing/striking", "fishing/CloseFishInfo", "dungFlag"})
                add_image(std::string(name) + ".png", images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
        }
        if (expand && mode == "mining_reward") {
            for (auto name : {"receive", "org_fine", "org_high", "org_mid", "org_low", "org_refine", "org_alter",
                              "org_sliver", "org_ouro", "org_lesser_full", "org_full"})
                add_image(std::string("FFXI/") + name + ".png", images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
        }
        if (expand && mode == "dark_light_clear") {
            for (auto name : {"darklight", "darklight_lightIt", "dungFlag", "mapFlag", "trait", "recover",
                              "character_panel_zh_hant", "recovery_panel_zh_hant",
                              "RiseAgain"})
                add_image(std::string(name) + ".png", images, expanded_modes);
            collect_images(vision::chest_stage_probes(), images, expanded_modes);
            collect_images(J{{"mode", "combat_active"}}, images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
        }
        if (expand && mode == "dark_light_post") {
            add_image("darklight_lightIt.png", images, expanded_modes);
            collect_images(J{{"mode", "boot_ready"}}, images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
        }
        if (expand && (mode == "unknown_frozen" || mode == "unknown_exhausted") &&
            value.value("classification", "legacy") != "scope_exhausted") {
            collect_images(J{{"mode", "boot_ready"}}, images, expanded_modes);
            collect_images(J{{"mode", "blocking_screen"}}, images, expanded_modes);
            collect_images(vision::harken_floor_menu(), images, expanded_modes);
            for (const auto *name : {"trait", "recover", "character_panel_zh_hant", "recovery_panel_zh_hant",
                "spellskill/skillDetail", "combat_skill_detail_zh_hant"})
                add_image(std::string(name) + ".png", images, expanded_modes);
        }
        if (expand && (mode == "boot_ready" || mode == "boot_post"))
            collect_images(vision::boot_probes(mode == "boot_post", locale, random_maze_events), images, expanded_modes);
        if (expand && mode == "blocking_screen")
            collect_images(vision::blocking_probes(true, locale, random_maze_events), images, expanded_modes);
        if (expand && mode == "input_clear")
            collect_images(vision::input_blockers(value.value("phase", ""), locale, random_maze_events), images, expanded_modes);
        if (expand && mode == "target_chest_end") {
            collect_images(J{{"mode", "combat_active"}}, images, expanded_modes);
            collect_images(vision::task_probes(vision::chest_stage_probes(), locale, random_maze_events), images, expanded_modes);
            collect_images(J{{"mode", "input_clear"}, {"phase", "combat"}}, images, expanded_modes);
            collect_images(J{{"mode", "revival_prompt"}}, images, expanded_modes);
            add_image("RiseAgain.png", images, expanded_modes);
        }
        if (expand && mode == "exception_screen")
            collect_images(vision::exception_probes(locale), images, expanded_modes);
        if (expand && mode == "special_screen") {
            collect_images(vision::special_screen_probes(locale, random_maze_events), images, expanded_modes);
            collect_images(vision::ordinary_story_page(), images, expanded_modes);
        }
        if (expand && (mode == "dialogue_post" || mode == "special_dialogue_post")) {
            collect_images(J{{"mode", "default_dialogue"}}, images, expanded_modes);
            collect_images(vision::boot_probes(true, locale, random_maze_events), images, expanded_modes);
        }
        if (expand && mode == "default_dialogue") {
            collect_images(vision::default_dialogue_probes(), images, expanded_modes);
            collect_images(vision::default_dialogue_normal_probes(), images, expanded_modes);
            collect_images(vision::blocking_probes(false, locale, random_maze_events), images, expanded_modes);
            collect_images(J{{"mode", "party_death"}}, images, expanded_modes);
        }
        if (expand && mode == "auto_route_moving")
            collect_images(vision::auto_route_moving_probes(), images, expanded_modes);
        if (expand && mode == "map_route_post")
            collect_images(vision::map_route_post_probes(), images, expanded_modes);
        if (expand && mode == "auto_route_post") {
            add_image("mapFlag.png", images, expanded_modes);
            add_image("dungFlag.png", images, expanded_modes);
            collect_images(vision::auto_route_probes(locale), images, expanded_modes);
            collect_images(vision::auto_route_outside_probes(), images, expanded_modes);
        }
        if (expand && (mode == "party_death" || mode == "party_defeat")) {
            collect_images(vision::resource("party.rescue.marker"), images, expanded_modes);
            if (mode == "party_defeat")
                add_image(locale == "zh-Hant" ? "skull.png" : "multipeopledead.png", images, expanded_modes);
            collect_images(vision::boot_probes(false, locale, random_maze_events), images, expanded_modes);
            collect_images(J{{"mode", "pause"}}, images, expanded_modes);
            collect_images(vision::blocking_probes(false, locale, random_maze_events), images, expanded_modes);
        }
        if (expand && mode == "party_death_post") {
            collect_images(J{{"mode", "party_death"}}, images, expanded_modes);
            collect_images(J{{"mode", "party_defeat"}}, images, expanded_modes);
            collect_images(J{{"mode", "template"}, {"image", "RiseAgain"}}, images, expanded_modes);
            collect_images(vision::boot_probes(true, locale, random_maze_events), images, expanded_modes);
        }
        if (mode == "pause" || mode == "pause_negative")
            for (const auto *name : {"trait", "recover", "character_panel_zh_hant", "recovery_panel_zh_hant",
                "spellskill/skillDetail", "combat_skill_detail_zh_hant", "close"})
                add_image(std::string(name) + ".png", images, expanded_modes);
        if (mode == "reached")
            for (int i = 0; i < 4; ++i)
                add_image("cursor_" + std::to_string(i) + ".png", images, expanded_modes);
        if (expand && mode == "revival_prompt") {
            collect_images(J{{"mode", "combat_active"}}, images, expanded_modes);
            collect_images(vision::revival_normal_page_probes(locale), images, expanded_modes);
            collect_images(J{{"mode", "party_death"}}, images, expanded_modes);
            collect_images(J{{"mode", "party_defeat"}}, images, expanded_modes);
        }
        if (expand && mode == "combat_resource_error") {
            collect_images(J{{"mode", "combat_active"}}, images, expanded_modes);
            add_image("combat_skill_detail_zh_hant.png", images, expanded_modes);
            add_image("combat_flee_zh_hant.png", images, expanded_modes);
            add_image("next.png", images, expanded_modes);
        }
        if (expand && mode == "supply_context")
            for (const auto &probe : vision::supply_scene_probes()) collect_images(probe, images, expanded_modes);
        if (mode == "combat_active")
            for (const auto *name : {"combat_active_zh_hant", "combatActive", "combatActive_2", "combatActive_3", "combatActive_4",
                                    "combat_speed_off_zh_hant", "combat_speed_on_zh_hant", "combat_skill_detail_zh_hant", "combat_flee_zh_hant"})
                add_image(std::string(name) + ".png", images, expanded_modes);
        if (mode == "movement_stopped")
            for (const auto *name : {"dungFlag", "mapFlag"})
                add_image(std::string(name) + ".png", images, expanded_modes);
        if (mode == "navigation_resume_unavailable")
            add_image("resume.png", images, expanded_modes);
        if (mode == "harken_stair" && value.contains("stair"))
            add_image(value.at("stair").get<std::string>() + ".png", images, expanded_modes);
        if (mode == "skill_level") {
            const int level = value.at("level");
            if (level <= 7) add_image("combat_level" + std::to_string(level) + "_label.png", images, expanded_modes);
            for (const auto *prefix : {"lv", "s_lv"})
                add_image(std::string("spellskill/skillLvl/") + prefix + std::to_string(value.at("level").get<int>()) + ".png", images, expanded_modes);
        }
        if (mode == "support_selection")
            for (const auto *name : {"spellskill/skillDetail", "combat_skill_detail_zh_hant", "close"})
                add_image(std::string(name) + ".png", images, expanded_modes);
        if (mode == "skill_target") {
            collect_images(J{{"mode", "support_selection"}}, images, expanded_modes);
            collect_images(vision::combat_phase_dependencies("menu"), images, expanded_modes);
            for (const auto *name : {"next", "combatTarget", "spellskill/skillDetail", "combat_skill_detail_zh_hant",
                    "OK", "combat_skill_confirm_zh_hant"})
                if (locale != "zh-Hant" || std::string_view(name) != "OK")
                    add_image(std::string(name) + ".png", images, expanded_modes);
        }
        for (const auto &[key, child] : value.items()) {
            if (key == "image") {
                const auto path = child.get<std::string>();
                require(!path.empty() && path.front() != '/' &&
                            path.find(':') == std::string::npos &&
                            path.find('\\') == std::string::npos &&
                            path.find("..") == std::string::npos,
                        "COMPILE_IMAGE_PATH_INVALID");
                add_image(path.ends_with(".png") ? path : path + ".png", images, expanded_modes);
            } else
                collect_images(child, images, expanded_modes);
        }
    } else if (value.is_array())
        for (const auto &child : value)
            collect_images(child, images, expanded_modes);
}
void collect_images(const J &value, std::set<std::string> &images) {
    std::set<std::string> expanded_modes;
    collect_images(value, images, expanded_modes);
    // 原生复合识别器按语言选地图锚点，两张图都属于该识别能力的静态依赖。
    if (images.contains("mapFlag.png"))
        add_image("dungeon_map_close_zh_hant.png", images, expanded_modes);
}
};
std::set<std::string> collect_actions(const J &nodes) {
    std::set<std::string> actions;
    for (const auto &node : nodes) {
        if (node.value("binding", "") != "Input")
            continue;
        const auto &parameters = node.at("operation_args");
        const auto command = parameters.at("command").at("kind").get<std::string>();
        require(command == "Click" || command == "ClickKey" || command == "Swipe",
                "COMPILE_ACTION_PERMISSION_INVALID");
        for (auto name : {"scene_recognition", "target_recognition", "postcondition"}) {
            const auto &request = parameters.at(name);
            require(request.at("type") == "custom" && request.at("binding") == "WvdVision",
                    "COMPILE_RECOGNITION_UNKNOWN");
        }
        actions.insert(command);
    }
    return actions;
}
} // namespace
void CompiledWorkflow::validate() const {
    (void)recovery::dialogue_policy_name(dialogue_policy);
    require(time_limit > std::chrono::milliseconds::zero() && time_limit <= std::chrono::minutes{30},
            "COMPILE_SESSION_BUDGET_INVALID");
    require(!kind.empty() && nodes.is_object() && nodes.contains(entry) && nodes.contains(terminal),
            "COMPILE_ENTRY_INVALID");
    require(event_scopes.is_object(), "COMPILE_EVENT_SCOPE_INVALID");
    require(event_responsibilities.is_object(), "COMPILE_EVENT_RESPONSIBILITY_INVALID");
    for (const auto &[name, duties] : event_responsibilities.items()) {
        require(nodes.contains(name) && duties.is_array() && !duties.empty(),
                "COMPILE_EVENT_RESPONSIBILITY_INVALID");
        std::set<std::string> seen;
        for (const auto &id : duties)
            require(id.is_string() && !id.get_ref<const std::string &>().empty() &&
                    seen.insert(id.get<std::string>()).second, "COMPILE_EVENT_RESPONSIBILITY_INVALID");
    }
    for (const auto &[entry, budget] : definition_budgets)
        require(nodes.contains(entry) && budget.count() > 0 && budget <= std::chrono::minutes{30},
                "COMPILE_DEFINITION_BUDGET_INVALID");
    for (const auto &[name, scope] : event_scopes.items()) {
        require(nodes.contains(name), "COMPILE_EVENT_SCOPE_INVALID");
        (void)scope_rules(scope);
    }
    // 最大的旧任务图约 4,037 个节点；生产恢复必须再封入约百个 Boot 节点。
    // 保留明确的 4,608 硬上限，不为任意作者输入取消有界校验。
    require(nodes.size() <= 4608, "COMPILE_NODE_LIMIT");
    std::set<std::string> reached;
    std::vector<std::string> pending{entry};
    while (!pending.empty()) {
        const auto name = std::move(pending.back());
        pending.pop_back();
        require(nodes.contains(name), "COMPILE_NEXT_UNKNOWN");
        if (!reached.insert(name).second)
            continue;
        const auto &node = nodes.at(name);
        std::vector<std::string> successors;
        if (node.value("pure_business_guard", false))
            require(node.value("operation", "Route") == "Route" &&
                node.value("observation", "") == "Registered" &&
                node.at("observation_args").value("mode", "") == "business",
                "COMPILE_BUSINESS_GUARD_INVALID");
        const auto action = node.value("operation", "Route");
        const int hit_limit = node.value("max_hit", 0);
        require((hit_limit >= 1 && hit_limit <= 256) ||
                (hit_limit == 0 && node.value("binding", "") != "Input"),
                "COMPILE_UNBOUNDED_NODE");
        require(action == "Route" ||
                    (action == "Registered" && (node.value("binding", "") == "Input" ||
                                            node.value("binding", "") == "Finish" ||
                                            node.value("binding", "") == "Call" ||
                                            node.value("binding", "") == "Handoff" ||
                                            node.value("binding", "") == "WvdConfirm" ||
                                            node.value("binding", "") == "WvdCombat" ||
                                            node.value("binding", "") == "WvdChest" ||
                                            node.value("binding", "") == "WvdUnknownLeap" ||
                                            node.value("binding", "") == "CancelableWait" ||
                                            node.value("binding", "") == "Poll" ||
                                            node.value("binding", "") == "BeginObservationPhase" ||
                                            node.value("binding", "") == "EndObservationPhase" ||
                                            node.value("binding", "") == "BusinessCheckpoint" ||
                                            node.value("binding", "") == "AuthorBusinessFailure" ||
                                            node.value("binding", "") == "RequireRecovery")),
                "COMPILE_UNGUARDED_ACTION");
        require(node.value("observation", "Always") == "Always" ||
                    (node.value("observation", "") == "OCR" && node.contains("expected") &&
                     node.at("expected").is_array() && !node.at("expected").empty()) ||
                    (node.value("observation", "") == "Registered" &&
                     node.value("recognizer", "") == "WvdVision"),
                "COMPILE_RECOGNITION_UNKNOWN");
        if (node.value("binding", "") == "Poll") {
            const auto &p = node.at("operation_args");
            require(node.value("observation", "Always") == "Always" &&
                !node.value("unexpected_only", false) && !node.value("pure_business_guard", false) &&
                p.at("interval_ms").is_number_integer() && p.at("interval_ms") >= 1 &&
                p.at("interval_ms") <= 10000 && node.value("post_delay", 0) == 0 &&
                !node.value("next", J::array()).empty(), "COMPILE_POLL_INVALID");
        }
        if (node.value("marks_known_scene", false))
            require(!node.value("unexpected_only", false) &&
                node.value("observation", "Always") == "Registered" &&
                node.at("observation_args").value("mode", "") != "business",
                "COMPILE_KNOWN_SCENE_INVALID");
        if (node.value("binding", "") == "Finish")
            require(name == terminal && node.value("next", J::array()).empty(),
                    "COMPILE_TERMINAL_INVALID");
        if (node.value("binding", "") == "Call") {
            const auto &p = node.at("operation_args");
            require(p.is_object() && p.size() == 4 && p.contains("entry") && p.at("entry").is_string() &&
                        p.contains("clone") && p.at("clone") == false && p.contains("local_counters") &&
                        p.at("local_counters").is_array(), "COMPILE_CHILD_PARAMETERS_INVALID");
            successors.push_back(p.at("entry").get<std::string>());
            for (const auto &targets : p.at("handoffs"))
                for (const auto &target : targets) successors.push_back(target.get<std::string>());
        }
        if (event_scopes.contains(name))
            for (const auto &rule : scope_rules(event_scopes.at(name))) {
                require(rule.at("source_node") == name, "COMPILE_EVENT_SOURCE_INVALID");
                if (rule.contains("entry")) successors.push_back(rule.at("entry").get<std::string>());
                if (rule.contains("resume") && rule.at("resume").value("mode", "") == "replan")
                    require(nodes.contains(rule.at("resume").at("node_id").get<std::string>()),
                            "COMPILE_EVENT_REPLAN_INVALID");
            }
        for (const auto &next : node.value("next", J::array()))
            successors.push_back(next.get<std::string>());
        for (const auto &next : node.value("on_error", J::array()))
            successors.push_back(next.get<std::string>());
        pending.insert(pending.end(), successors.rbegin(), successors.rend());
    }
    require(reached.contains(terminal), "COMPILE_TERMINAL_UNREACHABLE");
    if (reached.size() != nodes.size())
        for (const auto &[name, node] : nodes.items()) {
            (void)node;
            if (!reached.contains(name)) throw std::runtime_error("COMPILE_ORPHAN_NODE:" + name);
        }
    require(nodes.at(terminal).value("binding", "") == "Finish",
            "COMPILE_TERMINAL_INVALID");
    // next/on_error 不能越过子任务边界；只有 RunChild 可进入子任务，只有根图可到根终点。
    // 每个作用域独立检查，图循环由声明的业务循环上限/Session预算约束；递归直接拒绝。
    std::map<std::string, std::string> owners;
    std::map<std::string, unsigned> scope_heights;
    std::set<std::string> checked_scopes, active_scopes;
    std::function<void(const std::string &)> check_scope = [&](const std::string &scope) {
        require(!active_scopes.contains(scope), "COMPILE_CHILD_RECURSIVE");
        if (checked_scopes.contains(scope))
            return;
        require(active_scopes.size() < 8, "COMPILE_CHILD_DEPTH_LIMIT");
        active_scopes.insert(scope);
        std::set<std::string> local;
        bool has_terminal = false;
        unsigned height = 1;
        std::vector<std::string> scope_pending{scope};
        while (!scope_pending.empty()) {
            const auto name = std::move(scope_pending.back());
            scope_pending.pop_back();
            if (!local.insert(name).second)
                continue;
            const auto &node = nodes.at(name);
            const auto action = node.value("binding", "");
            // Only unconditional terminal failures may be shared across scopes.
            if (action == "RequireRecovery" && node.value("next", J::array()).empty())
                continue;
            std::vector<std::string> successors;
            const auto [owner, inserted] = owners.emplace(name, scope);
            require(inserted || owner->second == scope, "COMPILE_CHILD_BOUNDARY_CROSSED");
            if (action == "Finish")
                require(scope == entry, "COMPILE_CHILD_ROOT_TERMINAL");
            if (action == "Call") {
                const auto target = node.at("operation_args").at("entry").get<std::string>();
                check_scope(target);
                height = std::max(height, 1 + scope_heights.at(target));
                for (const auto &targets : node.at("operation_args").at("handoffs"))
                    for (const auto &target : targets) successors.push_back(target.get<std::string>());
            }
            if (event_scopes.contains(name))
                for (const auto &rule : scope_rules(event_scopes.at(name)))
                    if (rule.contains("entry")) {
                        const auto target = rule.at("entry").get<std::string>();
                        check_scope(target);
                        height = std::max(height, 1 + scope_heights.at(target));
                    }
            const auto next = node.value("next", J::array());
            if (next.empty() && (action == "Finish" || action == "Handoff" || node.value("operation", "Route") == "Route"))
                has_terminal = true;
            for (const auto *key : {"next", "on_error"})
                for (const auto &edge : node.value(key, J::array()))
                    successors.push_back(edge.get<std::string>());
            scope_pending.insert(scope_pending.end(), successors.rbegin(), successors.rend());
        }
        require(has_terminal, "COMPILE_CHILD_TERMINAL_MISSING");
        // 已从浅层验证过的共享子图，也要计入当前调用链的最长深度。
        require(height <= 8, "COMPILE_CHILD_DEPTH_LIMIT");
        scope_heights.emplace(scope, height);
        active_scopes.erase(scope);
        checked_scopes.insert(scope);
    };
    check_scope(entry);
    for (const auto &node : nodes) {
        if (node.value("binding", "") != "Call")
            continue;
        const auto &p = node.at("operation_args");
        const auto &child_entry = p.at("entry").get_ref<const std::string &>();
        std::vector<std::string> expected;
        for (const auto &[name, scope] : owners)
            if (scope == child_entry)
                expected.push_back(name);
        require(p.at("local_counters") == expected, "COMPILE_CHILD_RESET_SCOPE_INVALID");
    }
    if (!checkpoint.empty())
        require(nodes.contains(checkpoint) && nodes.at(checkpoint).value("binding", "") == "BusinessCheckpoint",
                "COMPILE_CHECKPOINT_INVALID");
    std::set<std::string> actual_images;
    ImageCollector collector{authoring.value("resource_locale", std::string{}), random_maze_events};
    collector.collect_images(nodes, actual_images);
    collector.collect_images(event_scopes, actual_images);
    if (dialogue_policy != recovery::DialoguePolicy::Default) {
        for (const auto name : recovery::special_dialogue_options(dialogue_policy)) actual_images.insert(std::string(name) + ".png");
        for (const auto name : recovery::dialogue_task_stops(dialogue_policy)) actual_images.insert(std::string(name) + ".png");
        actual_images.insert("bondmate_close.png");
    }
    require(std::vector<std::string>(actual_images.begin(), actual_images.end()) == images,
            "COMPILE_RESOURCE_INDEX_STALE");
    const auto actions = collect_actions(nodes);
    require(std::vector<std::string>(actions.begin(), actions.end()) == required_actions,
            "COMPILE_PERMISSION_INDEX_STALE");
}
void CompiledWorkflow::refresh_images() {
    std::set<std::string> indexed;
    std::set<std::string> expanded;
    ImageCollector collector{authoring.value("resource_locale", std::string{}), random_maze_events};
    for (const auto &[name, node] : nodes.items()) {
        try { collector.collect_images(node, indexed, expanded); }
        catch (const std::exception &error) {
            throw std::runtime_error("COMPILE_IMAGE_SCAN:" + name + ":" + error.what());
        }
    }
    collector.collect_images(event_scopes, indexed);
    if (dialogue_policy != recovery::DialoguePolicy::Default) {
        for (const auto name : recovery::special_dialogue_options(dialogue_policy)) indexed.insert(std::string(name) + ".png");
        for (const auto name : recovery::dialogue_task_stops(dialogue_policy)) indexed.insert(std::string(name) + ".png");
        indexed.insert("bondmate_close.png");
    }
    images.assign(indexed.begin(), indexed.end());
    validate();
}
PipelineCompiler::PipelineCompiler(std::string kind, std::chrono::milliseconds time_limit) {
    workflow_.kind = std::move(kind);
    workflow_.time_limit = time_limit;
    workflow_.declared_budget = time_limit;
}
PipelineCompiler::PipelineCompiler(std::string kind)
    : PipelineCompiler(std::move(kind), std::chrono::milliseconds{60000}) {
    workflow_.declared_budget.reset();
}
J PipelineCompiler::image(const std::string &name) {
    // 保留旧普通模板默认 0.8，不以降低阈值代替导航界面确认。
    return {{"mode", "template"}, {"image", name}, {"threshold", 0.8}};
}
J PipelineCompiler::any(J c) { return {{"mode", "any"}, {"conditions", std::move(c)}}; }
J PipelineCompiler::all(J c) { return {{"mode", "all"}, {"conditions", std::move(c)}}; }
J PipelineCompiler::absent(J c) {
    return {{"mode", "not"}, {"conditions", J::array({std::move(c)})}};
}
J PipelineCompiler::business(const std::string &field, J value, const std::string &comparison) {
    return {{"mode", "business"}, {"field", field}, {"value", std::move(value)}, {"comparison", comparison}};
}
J PipelineCompiler::request(const J &condition) const {
    return {{"id", workflow_.kind},   {"revision", "1"},          {"type", "custom"},
            {"binding", condition.value("mode", "") == "confirmed_input_result" ? "ConfirmedInputResult" : "WvdVision"},
            {"roi", {0, 0, 900, 1600}}, {"parameters", compact_condition(condition)}};
}
void PipelineCompiler::add(const std::string &name, J node) {
    require(!workflow_.nodes.contains(name), "COMPILE_NODE_DUPLICATE");
    // 子图 append 保留自己的组；只有本构建器创建的节点按业务职责归组。
    node["check_group"] = workflow_.definition_checks.contains(workflow_.entry)
        ? workflow_.definition_checks.at(workflow_.entry).at("phase") : J("business");
    node.update({{"pre_delay", 0},
                 {"post_delay", 0},
                 {"rate_limit", 50},
                 // 下一页面的等待属于该业务图预算，不是统一三秒页面跳转事务。
                 {"timeout", workflow_.time_limit.count()},
                 // 正常经过不等于失败重试。仅输入默认计连续尝试，其余节点无隐式次数。
                 {"max_hit", node.value("binding", "") == "Input" ? 5 : 0},
                 {"consecutive_input_limit", node.value("binding", "") == "Input"}});
    if (name != "Terminal" && name != "RecoveryRequired")
        node["on_error"] = {"RecoveryRequired"};
    workflow_.nodes[name] = std::move(node);
    local_nodes_.push_back(name);
}
void PipelineCompiler::route(const std::string &name, J next) {
    add(name, {{"operation", "Route"}, {"next", std::move(next)}});
}
void PipelineCompiler::check_policy(const std::string &phase, J inherit, int debounce_ms, int interval_ms, bool protect_input) {
    require(!phase.empty() && inherit.is_array() && debounce_ms >= 0 && interval_ms > 0,
            "COMPILE_CHECK_POLICY_INVALID");
    workflow_.definition_checks[workflow_.entry] = {{"phase", phase}, {"inherit", inherit},
        {"debounce_ms", debounce_ms}, {"interval_ms", interval_ms}, {"protect_input", protect_input}};
}
void PipelineCompiler::handoff(const std::string &name, const std::string &port) {
    require(!port.empty() && port != "completed" && port != "failure", "COMPILE_HANDOFF_INVALID");
    workflow_.handoffs.insert(port);
    add(name, {{"operation", "Registered"}, {"binding", "Handoff"},
        {"operation_args", {{"port", port}}}, {"next", J::array()}});
}
void PipelineCompiler::wait(const std::string &name, int milliseconds, J next) {
    require(milliseconds >= 1 && milliseconds <= 10000, "COMPILE_WAIT_INVALID");
    add(name, {{"operation", "Registered"}, {"binding", "CancelableWait"},
               {"operation_args", {{"duration_ms", milliseconds}}},
               {"next", std::move(next)}});
    // CancelableWait 的 duration 只控制延迟；后继识别等待继续使用业务图预算。
    workflow_.nodes.at(name)["timeout"] = workflow_.time_limit.count();
}
void PipelineCompiler::poll(const std::string &name, int milliseconds, J next, J ongoing, J progress) {
    require(milliseconds >= 1 && milliseconds <= 10000 && next.is_array() && !next.empty(),
            "COMPILE_POLL_INVALID");
    require(ongoing.is_null() || ongoing.is_object(), "COMPILE_POLL_ONGOING_INVALID");
    J parameters{{"interval_ms", milliseconds}};
    require(progress.is_null() || (!ongoing.is_null() && progress.is_object()), "COMPILE_POLL_PROGRESS_INVALID");
    if (!progress.is_null()) parameters["progress"] = request(progress);
    if (!ongoing.is_null()) {
        const bool guard = workflow_.definition_checks.contains(workflow_.entry) &&
            workflow_.definition_checks.at(workflow_.entry).value("protect_input", true);
        const auto phase = guard ? workflow_.definition_checks.at(workflow_.entry).value("phase", "") : "";
        parameters["ongoing"] = request(guard ? all({ongoing, J{{"mode", "input_clear"}, {"phase", phase}}}) : ongoing);
    }
    add(name, {{"operation", "Registered"}, {"binding", "Poll"},
               {"operation_args", std::move(parameters)}, {"next", std::move(next)}});
}
void PipelineCompiler::diagnostic_candidate(const std::string &name) {
    require(workflow_.nodes.contains(name), "COMPILE_DIAGNOSTIC_NODE_MISSING");
    auto &node = workflow_.nodes.at(name);
    require(node.value("observation", "Always") == "Registered" &&
        (node.value("operation", "Route") == "Route" ||
         node.value("binding", "") == "WvdUnknownLeap"), "COMPILE_DIAGNOSTIC_NODE_INVALID");
    node["unexpected_only"] = true;
    node.erase("pure_business_guard");
    node["check_group"] = "exception";
}
void PipelineCompiler::mark_known_scene(const std::string &name) {
    require(workflow_.nodes.contains(name), "COMPILE_KNOWN_SCENE_NODE_MISSING");
    auto &node = workflow_.nodes.at(name);
    require(node.value("observation", "Always") == "Registered" &&
        !node.value("unexpected_only", false) &&
        node.at("observation_args").value("mode", "") != "business", "COMPILE_KNOWN_SCENE_INVALID");
    node["marks_known_scene"] = true;
}
void PipelineCompiler::observe(const std::string &name, const J &condition, J next) {
    add(name, {{"observation", "Registered"},
               {"recognizer", "WvdVision"},
               {"observation_args", condition},
               {"roi", {0, 0, 900, 1600}},
               {"operation", "Route"},
               {"next", std::move(next)}});
    if (condition.value("mode", "") == "business")
        workflow_.nodes.at(name)["pure_business_guard"] = true;
}
void PipelineCompiler::observe_business(const std::string &name, const J &condition, J next) {
    require(condition.is_object() && condition.value("mode", "") == "business", "COMPILE_BUSINESS_GUARD_INVALID");
    observe(name, condition, std::move(next));
    workflow_.nodes.at(name)["pure_business_guard"] = true;
}
void PipelineCompiler::observe_ocr(const std::string &name,
                                   const std::vector<std::string> &expected, J roi, J next) {
    require(!expected.empty() && expected.size() <= 32 && roi.is_array() && roi.size() == 4,
            "COMPILE_OCR_INVALID");
    for (const auto &text : expected)
        require(!text.empty() && text.size() <= 128, "COMPILE_OCR_INVALID");
    add(name, {{"observation", "OCR"}, {"expected", expected}, {"roi", std::move(roi)},
               {"operation", "Route"}, {"next", std::move(next)}});
}
void PipelineCompiler::action(const std::string &name, const J &scene, const J &target,
                              const J &post, J command, J next, J offset) {
    const auto &policy = workflow_.definition_checks;
    const auto guarded_scene = policy.contains(workflow_.entry) &&
        policy.at(workflow_.entry).value("protect_input", true)
        ? all({scene, J{{"mode", "input_clear"}, {"phase", policy.at(workflow_.entry).value("phase", "")}}}) : scene;
    J params{{"scene", "wvd"},
             {"scene_recognition", request(guarded_scene)},
             {"target_recognition", request(target)},
             {"postcondition", request(post)},
             {"command", std::move(command)},
             {"allowed_area", {1, 1, 898, 1598}},
             // 显式声明该条件供独立观察节点消费，不再隐含三秒网络期限。
             {"postcondition_timeout_ms", workflow_.time_limit.count()},
             {"use_target_center", !offset.is_null()}};
    if (!offset.is_null())
        params.update({{"target_offset", offset}, {"clip_target_to_area", true}});
    add(name, {{"observation", "Registered"},
               {"recognizer", "WvdVision"},
               // Share the normalized condition. The native compiler retains
               // distinct author guards, but evaluates this scene only once.
               {"observation_args", params.at("scene_recognition").at("parameters")},
               {"roi", {0, 0, 900, 1600}},
               {"operation", "Registered"},
               {"binding", "Input"},
               {"operation_args", std::move(params)},
               {"next", std::move(next)}});
}
void PipelineCompiler::click(const std::string &name, const J &scene, const J &target,
                             const J &post, J next, J offset) {
    action(name, scene, target, post, {{"kind", "Click"}}, std::move(next), std::move(offset));
}
void PipelineCompiler::back(const std::string &name, const J &scene, const J &post, J next) {
    action(name, scene, fixed_authority(scene), post, {{"kind", "ClickKey"}, {"key", 4}}, std::move(next), nullptr);
}
void PipelineCompiler::fixed_click(const std::string &name, const J &scene, const J &post,
                                   J position, J next) {
    require(position.is_array() && position.size() == 2 && position[0].is_number_integer() &&
                position[1].is_number_integer(),
            "COMPILE_POSITION_INVALID");
    require(position[0] >= 1 && position[0] <= 898 && position[1] >= 1 && position[1] <= 1598,
            "COMPILE_POSITION_INVALID");
    action(name, scene, fixed_authority(scene), post, {{"kind", "Click"}, {"x", position[0]}, {"y", position[1]}},
           std::move(next), nullptr);
}
void PipelineCompiler::click_pair(const std::string &name, const J &scene, const J &target,
                                 const J &post, J next) {
    click(name, scene, target, post, std::move(next));
    workflow_.nodes[name]["operation_args"]["command"]["click_pair_interval_ms"] = 100;
}
void PipelineCompiler::hit_limit(const std::string &name, int limit, bool invocation_count) {
    require(workflow_.nodes.contains(name) && limit >= 1 && limit <= 256,
            "COMPILE_HIT_LIMIT_INVALID");
    workflow_.nodes[name]["max_hit"] = limit;
    workflow_.nodes[name]["consecutive_input_limit"] =
        !invocation_count && workflow_.nodes.at(name).value("binding", "") == "Input";
}
void PipelineCompiler::event_scope(const std::string &name, J rules) {
    require(workflow_.nodes.contains(name), "COMPILE_EVENT_SCOPE_INVALID");
    (void)scope_rules(rules);
    workflow_.event_scopes[name] = std::move(rules);
}
void PipelineCompiler::require_inherited_events(J events) {
    require(events.is_array() && !events.empty(), "COMPILE_EVENT_RESPONSIBILITY_INVALID");
    std::set<std::string> seen;
    for (const auto &event : events) {
        require(event.is_string() && !event.get_ref<const std::string &>().empty(),
                "COMPILE_EVENT_RESPONSIBILITY_INVALID");
        require(seen.insert(event.get<std::string>()).second, "COMPILE_EVENT_RESPONSIBILITY_DUPLICATE");
    }
    workflow_.event_responsibilities[workflow_.entry] = std::move(events);
}
void PipelineCompiler::default_body_event(J rule) {
    require(rule.is_object() && rule.contains("id") && rule.at("id").is_string() &&
        !rule.at("id").get_ref<const std::string &>().empty(), "COMPILE_DEFAULT_EVENT_INVALID");
    (void)scope_rules(J::array({rule}));
    for (const auto &existing : default_body_events_)
        require(existing.at("id") != rule.at("id"), "COMPILE_DEFAULT_EVENT_DUPLICATE");
    default_body_events_.push_back(std::move(rule));
}
void PipelineCompiler::compile_default_body_events() {
    if (default_body_events_.empty()) return;
    // Match native definition ownership: inline nodes and caller return/handoff
    // targets belong to this body; Call targets and event handlers do not.
    const auto body_of = [&](const std::string &entry) {
        std::set<std::string> seen;
        std::function<void(const std::string &)> visit = [&](const std::string &name) {
            if (!seen.insert(name).second) return;
            const auto &node = workflow_.nodes.at(name);
            for (const auto *key : {"next", "on_error"})
                for (const auto &next : node.value(key, J::array())) visit(next.get<std::string>());
            if (node.value("binding", "") == "Call")
                for (const auto &targets : node.at("operation_args").at("handoffs"))
                    for (const auto &target : targets) visit(target.get<std::string>());
        };
        visit(entry);
        return seen;
    };
    std::set<std::string> roots{workflow_.entry};
    for (const auto &node : workflow_.nodes)
        if (node.value("binding", "") == "Call") roots.insert(node.at("operation_args").at("entry").get<std::string>());
    for (const auto &scope : workflow_.event_scopes)
        for (const auto &rule : scope_rules(scope))
            if (rule.contains("entry")) roots.insert(rule.at("entry").get<std::string>());
    for (const auto &rule : default_body_events_)
        if (rule.contains("entry")) roots.insert(rule.at("entry").get<std::string>());
    std::map<std::string, unsigned> terminal_failure_owners;
    const auto body = body_of(workflow_.entry);
    for (const auto &root : roots)
        for (const auto &name : body_of(root)) {
            const auto &node = workflow_.nodes.at(name);
            if (body.contains(name) && node.value("binding", "") == "RequireRecovery" &&
                node.value("next", J::array()).empty()) ++terminal_failure_owners[name];
        }
    for (const auto &name : body) {
        auto &scope = workflow_.event_scopes[name];
        if (scope.is_null()) scope = J::array();
        for (auto rule : default_body_events_) {
            const auto &id = rule.at("id");
            const auto &existing = scope_rules(scope);
            const bool explicit_rule = std::any_of(existing.begin(), existing.end(),
                [&](const auto &entry) { return entry.at("id") == id; });
            const bool disabled = scope.is_object() &&
                std::find(scope.at("disabled").begin(), scope.at("disabled").end(), id) != scope.at("disabled").end();
            if (explicit_rule || disabled) continue;
            // Native ownership deliberately shares bare terminal failures. An
            // appended handler's Terminal.on_error may reach one too. Giving
            // that shared failure a handler rule would create a call cycle.
            // Disable just this ID there; preserve the failure and other rules.
            if (terminal_failure_owners[name] > 1) {
                if (scope.is_array()) scope = J{{"rules", scope}, {"disabled", J::array()}};
                scope["disabled"].push_back(id);
            } else {
                rule["source_node"] = name;
                auto &entries = scope.is_array() ? scope : scope.at("rules");
                entries.push_back(std::move(rule));
            }
        }
    }
}
void PipelineCompiler::delay_after(const std::string &name, int milliseconds) {
    require(workflow_.nodes.contains(name) && milliseconds >= 0 && milliseconds <= 10000,
            "COMPILE_DELAY_INVALID");
    workflow_.nodes[name]["post_delay"] = milliseconds;
}
void PipelineCompiler::postcondition_budget(const std::string &name, int milliseconds) {
    require(workflow_.nodes.contains(name) && milliseconds >= 1 &&
                milliseconds <= workflow_.time_limit.count() &&
                workflow_.nodes.at(name).value("binding", "") == "Input",
            "COMPILE_POSTCONDITION_BUDGET_INVALID");
    // 保留旧字段用于数据回显；只有这一显式调用签发独立转场预算。
    workflow_.nodes[name]["operation_args"]["postcondition_timeout_ms"] = milliseconds;
    workflow_.nodes[name]["operation_args"]["transition_timeout_ms"] = milliseconds;
}
void PipelineCompiler::allowed_area(const std::string &name, J area) {
    require(workflow_.nodes.contains(name) && workflow_.nodes.at(name).value("binding", "") == "Input",
            "COMPILE_ACTION_AREA_INVALID");
    require(area.is_array() && area.size() == 4, "COMPILE_ACTION_AREA_INVALID");
    for (const auto &part : area)
        require(part.is_number_integer(), "COMPILE_ACTION_AREA_INVALID");
    require(area[0] >= 0 && area[1] >= 0 && area[2] > 0 && area[3] > 0 &&
                area[0].get<int>() <= 900 - area[2].get<int>() &&
                area[1].get<int>() <= 1600 - area[3].get<int>(), "COMPILE_ACTION_AREA_INVALID");
    workflow_.nodes[name]["operation_args"]["allowed_area"] = std::move(area);
}
void PipelineCompiler::retry_menu_input(const std::string &name, const J &ready, int interval_ms,
    unsigned max_submissions, const std::string &restart_from) {
    require(workflow_.nodes.contains(name) &&
        workflow_.nodes.at(name).value("binding", "") == "Input" &&
        (workflow_.nodes.at(name).at("operation_args").at("command").at("kind") == "Click" ||
         (workflow_.nodes.at(name).at("operation_args").at("command").at("kind") == "ClickKey" &&
          workflow_.nodes.at(name).at("operation_args").at("command").at("key") == 4)) &&
        interval_ms >= 1000 && interval_ms <= 60000, "COMPILE_INPUT_RETRY_INVALID");
    workflow_.nodes[name]["operation_args"]["retry"] = {
        {"ready", request(ready)}, {"interval_ms", interval_ms}, {"max_submissions", max_submissions}};
    if (!restart_from.empty()) {
        require(workflow_.nodes.contains(restart_from) &&
            workflow_.nodes.at(restart_from).value("operation", "Route") == "Route" &&
            !workflow_.nodes.at(restart_from).contains("binding"), "COMPILE_INPUT_RESTART_ROUTE_INVALID");
        workflow_.nodes[name]["operation_args"]["retry"]["restart_from"] = restart_from;
    }
}
void PipelineCompiler::input_effect(const std::string &name, const std::string &binding) {
    require(workflow_.nodes.at(name).value("binding", "") == "Input" && !binding.empty(),
        "COMPILE_INPUT_EFFECT_INVALID");
    workflow_.nodes[name]["operation_args"]["effect_binding"] = binding;
}
void PipelineCompiler::interrupt_on(J condition, std::string reason, std::string port) {
    require(interruption_.is_null() && condition.is_object() && !reason.empty(), "COMPILE_INTERRUPTION_INVALID");
    interruption_ = std::move(condition);
    interruption_reason_ = std::move(reason);
    interruption_port_ = std::move(port);
}
void PipelineCompiler::stop_if_interrupted_after(const std::string &name, std::string reason,
                                                bool instance_exit_discardable) {
    require(workflow_.nodes.contains(name) &&
                std::find(local_nodes_.begin(), local_nodes_.end(), name) != local_nodes_.end() &&
                workflow_.nodes.at(name).value("binding", "") == "Input" && !reason.empty(),
            "COMPILE_UNCERTAIN_ACTION_INVALID");
    require(uncertain_actions_.emplace(name, std::move(reason)).second, "COMPILE_UNCERTAIN_ACTION_DUPLICATE");
    // 同一声明同时约束正常中断出口和应用重启入口，不能从 retry 反推重做授权。
    workflow_.nodes.at(name).at("operation_args")["interruption_reason"] = uncertain_actions_.at(name);
    if (instance_exit_discardable)
        workflow_.nodes.at(name).at("operation_args")["instance_exit_discardable"] = true;
}
void PipelineCompiler::compile_interruption() {
    if (interruption_.is_null()) {
        require(uncertain_actions_.empty(), "COMPILE_INTERRUPTION_REQUIRED");
        return;
    }
    require(!workflow_.nodes.contains("Interrupt") && !workflow_.nodes.contains("BlockedExit"),
            "COMPILE_INTERRUPTION_NAME_CONFLICT");
    // 不再给正常识别、输入前置和后置套全量 !blocking_screen。
    // 业务结果不符时由执行器先调异常/特殊处理器；本地出口仅在没有处理器接住时使用。
    for (const auto &name : local_nodes_) {
        auto &node = workflow_.nodes[name];
        const auto action = node.value("binding", "");
        if (action == "RequireRecovery")
            continue;
        if (node.contains("next") && !node.at("next").empty()) {
            if (!node.at("next").is_array())
                throw std::runtime_error("COMPILE_INTERRUPTION_NEXT_NOT_ARRAY:" + name);
            // 已点出技能/恢复等动作时，不把覆盖层当成可重新入场的普通中断。
            // 专属出口保留动作事件和未消费状态；调用者不会将它绑定为正常子返回。
            node["next"].push_back(
                uncertain_actions_.contains(name) ? name + "OutcomeBlocked" : "Interrupt");
        }
        // on_error 不作正常返回：原生输入拒绝、识别 Error 和预算失败仍须失败/恢复。
    }
    for (const auto &[name, reason] : uncertain_actions_) {
        observe(name + "OutcomeBlocked", interruption_, {name + "OutcomeUnconfirmed"});
        workflow_.nodes[name + "OutcomeBlocked"]["unexpected_only"] = true;
        workflow_.nodes[name + "OutcomeBlocked"]["check_group"] = "exception";
        hit_limit(name + "OutcomeBlocked", 128);
        recovery(name + "OutcomeUnconfirmed", reason);
    }
    observe("Interrupt", interruption_, {"BlockedExit"});
    workflow_.nodes["Interrupt"]["unexpected_only"] = true;
    workflow_.nodes["Interrupt"]["check_group"] = "exception";
    hit_limit("Interrupt", 128);
    if (interruption_port_.empty()) recovery("BlockedExit", interruption_reason_);
    else handoff("BlockedExit", interruption_port_);
}
void PipelineCompiler::combat_step(const std::string &name, const J &condition, J parameters, J next) {
    require(parameters.is_object(), "COMPILE_COMBAT_PARAMETERS_INVALID");
    parameters["confirmation"] = request(condition);
    add(name, {{"observation", "Registered"}, {"recognizer", "WvdVision"},
               {"observation_args", condition}, {"roi", {0, 0, 900, 1600}},
               {"operation", "Registered"}, {"binding", "WvdCombat"},
               {"operation_args", std::move(parameters)}, {"next", std::move(next)}});
}
void PipelineCompiler::chest_selection(const std::string &name, const J &condition,
                                      int preferred, unsigned seed, J next) {
    require(preferred >= 0 && preferred <= 6, "CHEST_CHARACTER_INVALID");
    add(name, {{"observation", "Registered"}, {"recognizer", "WvdVision"},
        {"observation_args", condition}, {"roi", {0, 0, 900, 1600}},
        {"operation", "Registered"}, {"binding", "WvdChest"},
        {"operation_args", {{"confirmation", request(condition)}, {"preferred", preferred},
                                 {"seed", seed}, {"image", "chestfear"}}}, {"next", std::move(next)}});
}
void PipelineCompiler::swipe(const std::string &name, const J &scene, const J &post,
                             J coordinates, J next, int duration) {
    require(duration >= 1 && duration <= 60000, "COMPILE_SWIPE_DURATION_INVALID");
    require(coordinates.is_array() && coordinates.size() == 4, "COMPILE_SWIPE_INVALID");
    for (std::size_t i = 0; i < 4; ++i)
        require(coordinates[i].is_number_integer() && coordinates[i] >= 1 &&
                    coordinates[i] <= (i % 2 == 0 ? 898 : 1598), "COMPILE_SWIPE_INVALID");
    action(name, scene, fixed_authority(scene), post,
           {{"kind", "Swipe"}, {"x", coordinates[0]}, {"y", coordinates[1]},
            {"x2", coordinates[2]}, {"y2", coordinates[3]}, {"duration", duration}},
           std::move(next), nullptr);
}
std::string PipelineCompiler::append(const std::string &prefix, const CompiledWorkflow &child,
                                    J next, const J &normal_exits) {
    require(!prefix.empty() && prefix.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos,
            "COMPILE_PREFIX_INVALID");
    child.validate();
    if (child.authoring.contains("source_paths")) {
        if (!workflow_.authoring.contains("source_paths"))
            workflow_.authoring["source_paths"] = J::object();
        for (const auto &[node, path] : child.authoring.at("source_paths").items())
            workflow_.authoring["source_paths"][prefix + "_" + node] = path;
    }
    if (child.authoring.contains("documents")) {
        if (!workflow_.authoring.contains("public_definitions"))
            workflow_.authoring["public_definitions"] = J::object();
        for (const auto &[id, document] : child.authoring.at("documents").items()) {
            const auto revision = document.value("revision", std::string{});
            if (workflow_.authoring["public_definitions"].contains(id) &&
                workflow_.authoring["public_definitions"].at(id) != revision)
                throw std::runtime_error("COMPILE_PUBLIC_DEFINITION_CONFLICT:" + id);
            workflow_.authoring["public_definitions"][id] = revision;
        }
    }
    use_dialogue(child.dialogue_policy);
    if (child.declared_budget)
        workflow_.definition_budgets.insert_or_assign(prefix + "_" + child.entry, *child.declared_budget);
    for (const auto &[entry, budget] : child.definition_budgets)
        workflow_.definition_budgets.emplace(prefix + "_" + entry, budget);
    for (const auto &[entry, checks] : child.definition_checks.items())
        workflow_.definition_checks[prefix + "_" + entry] = checks;
    for (const auto &[entry, duties] : child.event_responsibilities.items())
        workflow_.event_responsibilities[prefix + "_" + entry] = duties;
    for (const auto &[entry, names] : child.event_responsibility_nodes) {
        auto &copied = workflow_.event_responsibility_nodes[prefix + "_" + entry];
        for (const auto &name : names) copied.insert(prefix + "_" + name);
    }
    require(normal_exits.is_object(), "COMPILE_EXIT_BINDINGS_INVALID");
    for (const auto &[name, successors] : normal_exits.items())
        require(child.nodes.contains(name) && child.nodes.at(name).value("binding", "") == "RequireRecovery" &&
                    successors.is_array() && !successors.empty(), "COMPILE_EXIT_BINDING_INVALID");
    for (const auto &[name, node] : child.nodes.items()) {
        (void)node;
        require(!workflow_.nodes.contains(prefix + "_" + name), "COMPILE_NODE_DUPLICATE");
    }
    for (const auto &[name, original] : child.nodes.items()) {
        auto node = original;
        if (node.value("binding", "") == "WvdConfirm") {
            auto &operation = node["operation_args"]["operation"];
            operation = prefix + ":" + operation.get<std::string>();
            require(operation.get<std::string>().size() <= 128, "COMPILE_BUSINESS_EVENT_INVALID");
        }
        if (node.value("binding", "") == "Call") {
            auto &entry = node["operation_args"]["entry"];
            entry = prefix + "_" + entry.get<std::string>();
            for (auto &reset_name : node["operation_args"]["local_counters"])
                reset_name = prefix + "_" + reset_name.get<std::string>();
            for (auto &targets : node["operation_args"]["handoffs"])
                for (auto &target : targets) target = prefix + "_" + target.get<std::string>();
        }
        if (node.value("binding", "") == "Input" && node.at("operation_args").contains("retry")) {
            auto &retry = node["operation_args"]["retry"];
            if (retry.contains("restart_from"))
                retry["restart_from"] = prefix + "_" + retry.at("restart_from").get<std::string>();
        }
        for (const auto *key : {"next", "on_error"})
            if (node.contains(key))
                for (auto &edge : node[key])
                    edge = prefix + "_" + edge.get<std::string>();
        if (name == child.terminal) {
            node.erase("binding");
            node.erase("operation_args");
            node["operation"] = "Route";
            node["next"] = next;
            node["on_error"] = {"RecoveryRequired"};
        }
        if (normal_exits.contains(name)) {
            // 只有调用者显式绑定的普通插入出口改为外层后继；真正恢复出口仍保持 RequireRecovery。
            node.erase("binding");
            node.erase("operation_args");
            node["operation"] = "Route";
            node["next"] = normal_exits.at(name);
            node["on_error"] = {"RecoveryRequired"};
        }
        workflow_.nodes[prefix + "_" + name] = std::move(node);
    }
    for (const auto &[name, original_rules] : child.event_scopes.items()) {
        auto rules = original_rules;
        auto &entries = rules.is_array() ? rules : rules.at("rules");
        for (auto &rule : entries) {
            rule["source_node"] = prefix + "_" + rule.at("source_node").get<std::string>();
            if (rule.contains("entry")) rule["entry"] = prefix + "_" + rule.at("entry").get<std::string>();
            if (rule.contains("local_counters"))
                for (auto &reset : rule["local_counters"])
                    reset = prefix + "_" + reset.get<std::string>();
            if (rule.contains("resume") && rule.at("resume").value("mode", "") == "replan")
                rule["resume"]["node_id"] = prefix + "_" + rule.at("resume").at("node_id").get<std::string>();
        }
        workflow_.event_scopes[prefix + "_" + name] = std::move(rules);
    }
    if (child.authoring.contains("documents")) {
        if (!workflow_.authoring.contains("documents")) workflow_.authoring["documents"] = J::object();
        for (const auto &[id, document] : child.authoring.at("documents").items()) {
            require(!workflow_.authoring["documents"].contains(id) ||
                    workflow_.authoring["documents"].at(id) == document, "COMPILE_PUBLIC_SOURCE_CONFLICT");
            workflow_.authoring["documents"][id] = document;
        }
    }
    if (child.authoring.contains("resources")) {
        if (!workflow_.authoring.contains("resources")) workflow_.authoring["resources"] = J::object();
        for (const auto &[id, resource] : child.authoring.at("resources").items()) {
            require(!workflow_.authoring["resources"].contains(id) ||
                workflow_.authoring["resources"].at(id) == resource, "COMPILE_PUBLIC_RESOURCE_CONFLICT");
            workflow_.authoring["resources"][id] = resource;
        }
    }
    if (child.authoring.contains("source_paths")) {
        if (!workflow_.authoring.contains("source_paths")) workflow_.authoring["source_paths"] = J::object();
        for (const auto &[name, path] : child.authoring.at("source_paths").items())
            workflow_.authoring["source_paths"][prefix + "_" + name] = path;
    }
    return prefix + "_" + child.entry;
}
std::string PipelineCompiler::define_child(const std::string &prefix, const CompiledWorkflow &child,
                                          const std::vector<std::string> &normal_returns) {
    J returns = J::object();
    for (const auto &name : normal_returns) {
        // 普通插入出口只能显式列出，不能把通用错误出口整体改成成功。
        require(name != "RecoveryRequired" && !returns.contains(name), "COMPILE_CHILD_RETURN_INVALID");
        returns[name] = {prefix + "_" + child.terminal};
    }
    const auto entry = append(prefix, child, J::array(), returns);
    if (child.declared_budget) workflow_.definition_budgets.insert_or_assign(entry, *child.declared_budget);
    return entry;
}
void PipelineCompiler::call_child(const std::string &name, const std::string &entry, J next, J handoffs, J condition) {
    require(!entry.empty(), "COMPILE_CHILD_ENTRY_INVALID");
    std::set<std::string> local;
    std::vector<std::string> pending{entry};
    while (!pending.empty()) {
        const auto n = std::move(pending.back());
        pending.pop_back();
        if (n == "RecoveryRequired")
            continue;
        require(workflow_.nodes.contains(n), "COMPILE_CHILD_ENTRY_INVALID");
        const auto &node = workflow_.nodes.at(n);
        if ((node.value("binding", "") == "RequireRecovery" && node.value("next", J::array()).empty()) || !local.insert(n).second)
            continue;
        std::vector<std::string> successors;
        for (const auto *key : {"next", "on_error"})
            for (const auto &edge : node.value(key, J::array()))
                successors.push_back(edge.get<std::string>());
        if (node.value("binding", "") == "Call")
            for (const auto &targets : node.at("operation_args").at("handoffs"))
                for (const auto &target : targets) successors.push_back(target.get<std::string>());
        pending.insert(pending.end(), successors.rbegin(), successors.rend());
    }
    add(name, {{"operation", "Registered"}, {"binding", "Call"},
               {"operation_args", {{"entry", entry}, {"clone", false}, {"local_counters", local}, {"handoffs", handoffs}}},
               {"next", std::move(next)}});
    if (!condition.is_null()) {
        workflow_.nodes.at(name).update({{"observation", "Registered"}, {"recognizer", "WvdVision"},
            {"observation_args", std::move(condition)}, {"roi", {0, 0, 900, 1600}}});
    }
}
void PipelineCompiler::recovery(const std::string &name, const std::string &reason,
                                J still_present, J cleared_next) {
    require(!reason.empty(), "COMPILE_RECOVERY_REASON_EMPTY");
    require(cleared_next.is_array() && (still_present.is_null() == cleared_next.empty()),
            "COMPILE_RECOVERY_RECHECK_INVALID");
    J node{{"operation", "Registered"}, {"binding", "RequireRecovery"},
           {"operation_args", {{"reason", reason}}}};
    if (!still_present.is_null()) {
        node.update({{"observation", "Registered"}, {"recognizer", "WvdVision"},
            {"observation_args", std::move(still_present)}, {"roi", {0, 0, 900, 1600}},
            {"next", std::move(cleared_next)}});
    }
    add(name, std::move(node));
}
void PipelineCompiler::public_step(const std::string &name, const std::string &flow_id,
                                  const J &arguments, J next, J handoffs, J condition) {
    const auto key = J{{"flow_id", flow_id}, {"arguments", arguments}}.dump();
    auto found = public_steps_.find(key);
    if (found == public_steps_.end()) {
        const auto entry = define_child("SharedStep" + std::to_string(public_steps_.size()),
            PublicStepScope::compile(flow_id, arguments));
        found = public_steps_.emplace(key, entry).first;
    }
    const auto &entry = found->second;
    call_child(name, entry, std::move(next), std::move(handoffs));
    if (!condition.is_null()) {
        workflow_.nodes[name]["observation"] = "Registered";
        workflow_.nodes[name]["recognizer"] = "WvdVision";
        workflow_.nodes[name]["observation_args"] = std::move(condition);
        workflow_.nodes[name]["roi"] = {0, 0, 900, 1600};
    }
}
void PipelineCompiler::business_failure(const std::string &name, const std::string &reason) {
    require(!reason.empty(), "COMPILE_BUSINESS_FAILURE_REASON_EMPTY");
    add(name, {{"operation", "Registered"}, {"binding", "AuthorBusinessFailure"},
               {"operation_args", {{"reason", reason}}}});
}
void PipelineCompiler::unknown_leap(const std::string &name, J next, J extra_known, bool classified) {
    require(extra_known.is_array(), "COMPILE_UNKNOWN_KNOWN_INVALID");
    J unknown{{"mode", "unknown_exhausted"}, {"max_tries", 4}};
    J parameters = J::object();
    if (classified) {
        unknown["classification"] = "scope_exhausted";
        parameters["classification"] = "scope_exhausted";
    }
    if (!extra_known.empty()) {
        unknown["extra_known"] = extra_known;
        parameters["extra_known"] = std::move(extra_known);
    }
    const auto condition = all({unknown, image("cursedWheel_timeLeap")});
    add(name, {{"observation", "Registered"}, {"recognizer", "WvdVision"},
        {"observation_args", condition}, {"roi", {0, 0, 900, 1600}},
        {"operation", "Registered"}, {"binding", "WvdUnknownLeap"},
        {"operation_args", std::move(parameters)}, {"next", std::move(next)}});
}
void PipelineCompiler::failure_route(const std::string &name, J next) {
    require(workflow_.nodes.contains(name) && next.is_array() && !next.empty(), "COMPILE_ERROR_ROUTE_INVALID");
    if (workflow_.nodes[name].value("binding", "") == "Call")
        workflow_.nodes[name]["business_failure_route"] = true;
    workflow_.nodes[name]["on_error"] = std::move(next);
}
void PipelineCompiler::confirm(const std::string &name, const std::string &operation,
                               const std::string &event, const J &condition, J next, J step, const std::string &enemy_rule) {
    const std::set<std::string> events{"target_completed", "dungeon_entered", "combat_observed", "combat_special_observed",
                                      "chest_observed", "dungeon_resumed", "dungeon_completed", "revival_observed", "resurrected", "game_restarted",
                                      "healing_requested", "healing_completed", "healing_attempt_finished", "inn_payment_prepared", "inn_rest_completed", "party_reassembled", "chest_character_attempted",
                                      "party_death_observed", "party_death_cleared", "party_defeat_observed",
                                      "wall_turn_completed", "wall_left_completed", "wall_right_completed",
                                      "karma_observed", "karma_completed", "trap_cycle_started", "trap_cycle_completed",
                                      "giant_cycle_started", "giant_route_completed", "giant_cycle_completed",
                                      "bounty_revealed", "bounty_report_prepared", "bounty_report_completed",
                                      "special_dialogue_prepared", "special_dialogue_completed",
                                      "featured_request_prepared", "featured_request_completed",
                                      "featured_visit_started", "featured_visit_completed",
                                      "golden_started", "golden_leap_prepared", "golden_leaped", "golden_travelled", "golden_requested",
                                      "golden_entered", "golden_trap_completed", "golden_route_completed", "golden_completed",
                                      "sandman_started", "sandman_entered", "sandman_routed", "sandman_exited", "sandman_decided",
                                      "sandman_duke_rested", "sandman_duke_prepared", "sandman_duke_leaped", "sandman_triumph_rested",
                                      "sandman_triumph_prepared", "sandman_completed", "sandman_bondmate_completed",
                                      "gold_income_started", "gold_income_prepared", "gold_income_advanced",
                                      "steel_trial_started", "steel_trial_prepared", "steel_trial_entered", "steel_trial_routed", "steel_trial_returned", "steel_trial_completed",
                                      "repel_started", "repel_rested", "repel_arrived", "repel_battle_prepared", "repel_battle_observed", "repel_battle_completed", "repel_pair_completed", "repel_exited", "repel_completed",
                                      "fordraig_started", "fordraig_leap_prepared", "fordraig_leaped", "fordraig_requested",
                                      "fordraig_entered", "fordraig_trap1_routed", "fordraig_trap1_prepared", "fordraig_trap1_completed",
                                      "fordraig_trap2_routed", "fordraig_trap2_prepared", "fordraig_trap2_completed", "fordraig_trap3_completed",
                                      "fordraig_preboss_completed", "fordraig_boss_completed", "fordraig_exited", "fordraig_completed",
                                      "cos_started", "cos_leap_prepared", "cos_leaped", "cos_fortress", "cos_royal",
                                      "cos_request_observed", "cos_request_prepared", "cos_requested", "cos_rested", "cos_entered",
                                      "cos_b1_completed", "cos_ena_confirmed", "cos_request_confirmed", "cos_back_completed",
                                      "cos_guild_prepared", "cos_guild_entered", "cos_completed",
                                      "bull_cave_started", "bull_cave_started_rest", "bull_cave_leap_prepared", "bull_cave_leaped",
                                      "bull_cave_fortress", "bull_cave_royal", "bull_cave_requested", "bull_cave_first_entered",
                                      "bull_cave_first_routed", "bull_cave_first_exited", "bull_cave_rested", "bull_cave_second_entered",
                                      "bull_cave_second_routed", "bull_cave_completed",
                                      "fishing_reward_prepared", "fishing_reward_completed",
                                      "fishing_wait_started", "fishing_wait_failed",
                                      "fishing_cast_prepared", "fishing_cast_completed",
                                      "fishing_bait_requested", "fishing_supplies_entered", "fishing_transfer_prepared", "fishing_transferred",
                                      "fishing_supplies_finished", "fishing_supplies_returned", "fishing_refilled",
                                      "sleep_visit_started", "sleep_visit_completed",
                                      "scorpion_started", "scorpion_hands_started", "bounty_leap_prepared", "bounty_leap_completed",
                                      "jier_started", "giant_bounty_started",
                                      "bounty_travel_prepared", "bounty_travel_completed", "bounty_cycle_revealed", "bounty_route_completed",
                                      "bounty_travel_skipped",
                                      "bounty_return_completed", "bounty_cycle_reported", "bounty_cycle_completed",
                                      "manual_started_in_city", "manual_route_completed", "manual_rest_completed", "manual_first_back_prepared", "manual_first_back_completed",
                                      "manual_second_back_prepared", "manual_second_back_completed", "manual_leap_prepared", "manual_leap_completed",
                                      "mining_reward_observed", "mining_reward_dismissed", "mining_refill_requested",
                                      "mining_party_assembled", "mining_refill_completed", "mining_cycle_completed",
                                      "dark_light_entered", "dark_light_completed"};
    require((events.contains(event) || event == "target_encounter_started" ||
        event == "target_encounter_interrupted" || event == "target_encounter_result" || event == "target_encounter_chest_result" ||
        event == "target_navigation_terminated" || event == "target_continuation_lost" ||
        event == "target_reacquire_prepared") &&
        !operation.empty() && operation.size() <= 128,
            "COMPILE_BUSINESS_EVENT_INVALID");
    require(step.is_null() || (step.is_number_integer() && step >= 0 && step <= 4096),
            "COMPILE_TASK_STEP_INVALID");
    require(event != "target_completed" || !step.is_null(), "COMPILE_TASK_STEP_REQUIRED");
    require(event != "mining_reward_observed" || (condition.value("mode", "") == "mining_reward" && step.is_null()),
            "COMPILE_MINING_REWARD_RECOGNITION_REQUIRED");
    require(event != "fishing_reward_prepared" || (condition.value("mode", "") == "fishing_reward" && step.is_null()),
            "COMPILE_FISHING_REWARD_RECOGNITION_REQUIRED");
    J parameters{{"event", event}, {"operation", operation}, {"confirmation", request(condition)}};
    if (!enemy_rule.empty()) {
        require(event == "combat_special_observed", "COMPILE_ENEMY_RULE_EVENT_INVALID");
        parameters["enemy_rule"] = enemy_rule;
    }
    if (!step.is_null())
        parameters["expected_step"] = step;
    add(name, {{"observation", "Registered"}, {"recognizer", "WvdVision"},
               {"observation_args", condition}, {"roi", {0, 0, 900, 1600}},
               {"operation", "Registered"}, {"binding", "WvdConfirm"},
               {"operation_args", parameters}, {"next", std::move(next)}});
}
void PipelineCompiler::use_dialogue(recovery::DialoguePolicy policy) {
    (void)recovery::dialogue_policy_name(policy);
    require(workflow_.dialogue_policy == recovery::DialoguePolicy::Default ||
        policy == recovery::DialoguePolicy::Default || workflow_.dialogue_policy == policy, "COMPILE_DIALOGUE_POLICY_CONFLICT");
    if (policy != recovery::DialoguePolicy::Default) workflow_.dialogue_policy = policy;
}
CompiledWorkflow PipelineCompiler::finish() {
    compile_interruption();
    bool business = false;
    for (const auto &node : workflow_.nodes)
        business = business || node.value("binding", "") == "WvdConfirm" || node.value("binding", "") == "WvdCombat" ||
                   node.value("binding", "") == "WvdChest";
    if (business) {
        workflow_.checkpoint = "Checkpoint";
        for (auto &node : workflow_.nodes)
            for (const auto *key : {"next", "on_error"})
                if (node.contains(key))
                    for (auto &edge : node[key])
                        if (edge == "Terminal")
                            edge = workflow_.checkpoint;
        add(workflow_.checkpoint, {{"operation", "Registered"}, {"binding", "BusinessCheckpoint"},
                                   {"next", {"Terminal"}}});
    }
    add("Terminal", {{"operation", "Registered"}, {"binding", "Finish"}});
    add("RecoveryRequired",
        {{"operation", "Registered"},
         {"binding", "RequireRecovery"},
         {"operation_args", {{"reason", workflow_.kind + ".budget_exhausted"}}}});
    compile_default_body_events();
    // Freeze the original body before append can wire its exits into a caller.
    // Call and event-handler targets remain independent responsibility scopes.
    if (workflow_.event_responsibilities.contains(workflow_.entry)) {
        auto &body = workflow_.event_responsibility_nodes[workflow_.entry];
        const auto visit = [&](auto &&self, const std::string &name) -> void {
            if (!body.insert(name).second) return;
            const auto &node = workflow_.nodes.at(name);
            for (const auto *key : {"next", "on_error"})
                for (const auto &next : node.value(key,J::array())) self(self,next.get<std::string>());
            if (node.value("binding", "") == "Call")
                for (const auto &targets : node.at("operation_args").at("handoffs"))
                    for (const auto &next : targets) self(self,next.get<std::string>());
        };
        visit(visit,workflow_.entry);
    }
    const auto actions = collect_actions(workflow_.nodes);
    workflow_.required_actions.assign(actions.begin(), actions.end());
    workflow_.refresh_images();
    return std::move(workflow_);
}
} // namespace wvd::games::tasks
