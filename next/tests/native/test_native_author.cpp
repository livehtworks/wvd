#include "games/wvd/tasks/author_workflow.hpp"
#include "games/wvd/tasks/native_program.hpp"
#include "workflow/serialization.hpp"
#include "platform/execution_timing.hpp"
#include "games/wvd/vision/supply_scene_plan.hpp"
#include "games/wvd/tasks/public_flow_library.hpp"
#include "games/wvd/tasks/public_step_scope.hpp"
#include "games/wvd/tasks/bounty_visit.hpp"
#include "games/wvd/tasks/bounty_cycle.hpp"
#include "games/wvd/tasks/run_builder.hpp"
#include "games/wvd/tasks/bull_cave.hpp"
#include "games/wvd/tasks/cave_of_separation.hpp"
#include "games/wvd/tasks/sandman.hpp"
#include "games/wvd/tasks/gold_income.hpp"
#include "games/wvd/tasks/locale_assets.hpp"
#include "games/wvd/tasks/native_publisher.hpp"
#include "games/wvd/navigation/time_leap.hpp"
#include "games/wvd/navigation/map_route.hpp"
#include "games/wvd/navigation/harken_exit.hpp"
#include "games/wvd/navigation/return_city.hpp"
#include "games/wvd/navigation/world_travel.hpp"
#include "games/wvd/navigation/dungeon_entry.hpp"
#include "games/wvd/navigation/auto_route.hpp"
#include "games/wvd/combat/auto_combat.hpp"
#include "games/wvd/combat/encounter.hpp"
#include "games/wvd/chest/chest.hpp"
#include "games/wvd/combat/strategy.hpp"
#include "games/wvd/combat/turn.hpp"
#include "games/wvd/supply/inn.hpp"
#include "games/wvd/recovery/boot.hpp"
#include "games/wvd/recovery/party_death.hpp"
#include "games/wvd/recovery/revival.hpp"
#include "games/wvd/vision/boot_probes.hpp"
#include "games/wvd/vision/native_recognizers.hpp"
#include "games/wvd/vision/native_asset_resolver.hpp"
#include "games/wvd/vision/template_language.hpp"
#include "recognition/service.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include "platform/windows/file_digest.hpp"
#include "platform/windows/path_utf8.hpp"
#include "platform/windows/runtime_files.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include "runtime/flow_executor.hpp"
#include "games/wvd/state.hpp"
#include "games/wvd/business_condition.hpp"
#include "games/wvd/native_operations.hpp"
#include "games/wvd/vision/dialogue_probes.hpp"
#include "games/wvd/vision/network_probes.hpp"
#include "games/wvd/supply/dungeon_recover.hpp"
#include "games/wvd/vision/inn_leave_probes.hpp"
#include "games/wvd/vision/combat_phase_probes.hpp"
#include "storage/legacy_import.hpp"
#include "storage/run_store.hpp"

namespace audit_allocation {
inline std::atomic<bool> enabled{};
inline std::atomic<std::uint64_t> count{}, bytes{};
}
void *operator new(std::size_t size) {
    auto *value=std::malloc(size ? size : 1);
    if(!value) throw std::bad_alloc();
    if(audit_allocation::enabled) { ++audit_allocation::count; audit_allocation::bytes+=size; }
    return value;
}
void operator delete(void *value) noexcept { std::free(value); }
void operator delete(void *value,std::size_t) noexcept { std::free(value); }
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void *value) noexcept { std::free(value); }
void operator delete[](void *value,std::size_t) noexcept { std::free(value); }

namespace closure {
using namespace wvd;
using namespace std::chrono_literals;
using J = nlohmann::json;
using C = games::tasks::PipelineCompiler;
void check(bool value, const std::string &code) { if (!value) throw std::runtime_error(code); }
J read(const char *path) { std::ifstream in(path); return J::parse(in); }

// 只替换帧与叶子识别结果。业务图、执行器、业务条件和住宿账目使用生产实现。
struct Ports final : runtime::FlowPorts {
    games::WvdRunState business;
    games::NativeOperations operations;
    contracts::FrameIdentity current;
    std::set<std::string> images;
    std::map<std::string, bool> conditions;
    std::function<void(const std::string &)> after_input;
    std::function<void()> before_capture;
    std::function<contracts::ObservationRecovery(bool)> observation_recovery;
    std::function<std::optional<bool>(const J &)> semantic_leaf;
    runtime::SubmissionState submission_state{runtime::SubmissionState::Accepted};
    std::vector<std::string> inputs;
    std::vector<contracts::Command> commands;
    std::uint64_t epoch{}, captures{}, recognitions{};
    std::uint64_t generation{1};
    bool stop{}, combat{}, blocker{}, ready{}, network{}, quiet{true}, observed_cleanup{true};
    explicit Ports(J profile = J::object()) : business(profile.empty()
            ? storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values : std::move(profile),
            {"closure-transitions", 1, std::make_shared<contracts::SteadyClock>()}),
        operations(business, {[this] { return capture(); },
            [this](const auto &frame, const auto &request) { return recognize(frame, request); },
            [this] { return current; }, [this] { return stop; }, [](auto &, auto &) {}, [](auto &) {}}) {
        business.enter_segment(contracts::SegmentBoundary::Initial, 1, 0);
    }
    contracts::FrameEnvelope capture() override {
        if (before_capture) before_capture();
        contracts::FrameEnvelope frame;
        frame.identity.device_id = "closure"; frame.identity.game_id = "wvd";
        frame.identity.pack_revision = "closure"; frame.identity.viewport_id = "900x1600";
        frame.identity.generation = generation; frame.identity.connection_generation = 1;
        frame.identity.action_epoch = epoch; frame.identity.frame_id = ++captures;
        frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
        frame.identity.captured_at = std::chrono::steady_clock::now(); current = frame.identity;
        return frame;
    }
    contracts::ObservationRecovery recover_observation(bool restart_application = false) override {
        return observation_recovery ? observation_recovery(restart_application) : contracts::ObservationRecovery{};
    }
    bool evaluate(const J &p) {
        if (const auto it = conditions.find(p.dump()); it != conditions.end()) return it->second;
        const auto mode = p.value("mode", "");
        if (mode == "any" || mode == "all" || mode == "not") {
            bool all = true, any = false;
            for (const auto &child : p.at("conditions")) { const bool hit = evaluate(child); all &= hit; any |= hit; }
            return mode == "any" ? any : mode == "all" ? all : !any;
        }
        if (mode == "supply_context") return games::vision::supply_phase_matches(
            games::vision::classify_supply_page([&](const J &probe){return evaluate(probe);}),
            p.at("phase").get<std::string>());
        if (mode == "business") return games::business_condition(business.summary(), p);
        if (semantic_leaf) if (const auto supplied = semantic_leaf(p)) return *supplied;
        if (mode == "chest_phase") {
            const auto phase = p.at("phase").get<std::string>();
            const bool open = images.contains("chestFlag"), choose = images.contains("whowillopenit");
            const bool opening = images.contains("chestOpening"), reward = images.contains("chest_reward_advance");
            if (phase == "choose") return choose;
            if (phase == "opening") return opening;
            if (phase == "reward") return reward;
            if (phase == "disarm") return choose || opening;
            if (phase == "active") return open || choose || opening;
            if (phase == "post") return open || choose || opening || reward || combat ||
                images.contains("dungFlag") || images.contains("RiseAgain") || images.contains("ambush");
            if (phase == "opened") return choose || opening || reward || combat || images.contains("dungFlag") || images.contains("RiseAgain");
            if (phase == "handoff") return reward || combat || images.contains("RiseAgain") || images.contains("dungFlag");
            if (phase == "choose_handoff") return opening || reward || combat || images.contains("RiseAgain") || images.contains("dungFlag");
            if (open || choose || opening || reward) return false;
            if (phase == "combat") return combat;
            if (phase == "dungeon") return !combat && images.contains("dungFlag");
            if (phase == "revival") return !combat && images.contains("RiseAgain");
            if (phase == "ambush") return !combat && images.contains("ambush");
            return false;
        }
        if (mode == "combat_phase") {
            const auto phase = p.at("phase").get<std::string>();
            const auto detail = [&] {
                return images.contains("combat_skill_detail") || images.contains("spellskill/skillDetail") ||
                    evaluate(games::vision::resource("combat.skill.detail", "zh-Hant"));
            };
            bool ended = false;
            for (const auto &probe : games::vision::combat_end_probes()) ended |= evaluate(probe);
            if (phase == "dungeon") return !combat && images.contains("dungFlag");
            if (phase == "chest") return !combat && (images.contains("chestFlag") || images.contains("whowillopenit") ||
                images.contains("chestOpening") || images.contains("chest_reward_advance"));
            if (phase == "revival") return !combat && images.contains("RiseAgain");
            if (phase == "ended") return !combat && ended;
            if (phase == "detail_handoff") return combat ?
                detail() ||
                !evaluate(J{{"mode", "prepared_actor"}}) : ended;
            if (phase == "target_handoff" && combat && detail() &&
                evaluate(J{{"mode", "prepared_actor"}})) return true;
            if (phase == "target_handoff" && (images.contains("notenoughsp") || images.contains("notenoughmp"))) return true;
            bool popup = detail() || evaluate(games::vision::resource("combat.skill.confirm", "zh-Hant"));
            for (const auto &probe : games::vision::combat_popup_probes()) popup |= evaluate(probe);
            if (phase == "menu") return combat && !popup && (images.contains("flee") ||
                evaluate(games::vision::resource("combat.menu.flee", "zh-Hant")));
            if (phase == "clear") return combat && !popup;
            return (combat || ended) && !popup && !images.contains("notenoughsp") && !images.contains("notenoughmp");
        }
        if (mode == "template") return images.contains(p.at("image").get<std::string>());
        if (mode == "combat_active") return combat;
        if (mode == "blocking_screen") return blocker || network;
        if (mode == "boot_ready" || mode == "boot_post") return ready;
        if (mode == "input_clear") return !blocker && !network;
        if (mode == "region_quiet") return quiet;
        return false;
    }
    contracts::Observation recognize(const contracts::FrameEnvelope &frame, const recognition::Request &request) override {
        ++recognitions;
        contracts::Observation result; result.basis = frame.identity;
        const auto &parameters = std::get<recognition::CustomParameters>(request.parameters).parameters;
        result.outcome = evaluate(parameters) ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit;
        result.box = contracts::Box{400, 800, 50, 50}; result.center = contracts::Point{425, 825};
        result.action_eligible = parameters.value("mode", "") != "business";
        if (parameters.value("mode", "") == "portrait")
            result.evidence = {{"evidence", {{"best_score", result.outcome == contracts::RecognitionOutcome::Hit ? .95 : .10},
                {"best_box", {0, 0, 80, 80}}, {"identity_basis", "controlled_full_portrait"}}}};
        return result;
    }
    runtime::Submission submit(const contracts::Command &command, const contracts::Observation &, const contracts::Observation &,
                               contracts::Box, const std::string &path) override {
        inputs.push_back(path); commands.push_back(command); ++epoch;
        if (after_input) after_input(path);
        return {submission_state, epoch, std::chrono::steady_clock::now(), {}};
    }
    runtime::OperationResult operate(const std::string &binding, const J &p,
        const std::optional<contracts::FrameEnvelope> &frame, const std::optional<contracts::Observation> &observation,
        const std::string &path) override {
        if (binding == "BeginObservationPhase" || binding == "EndObservationPhase") return {runtime::OperationState::Done};
        return operations.execute(binding, p, frame, observation, path);
    }
    bool cancelled() const override { return stop; }
    bool settle_observed_input() override { return observed_cleanup; }
    void scene(const std::string &name) {
        images.clear(); conditions.clear(); combat = blocker = ready = network = false;
        const bool city = name == "city";
        conditions[games::vision::royal_city().dump()] = city;
        conditions[games::vision::city_screen().dump()] = city;
        conditions[games::vision::inn_button().dump()] = city;
        conditions[games::vision::edge_of_town_button().dump()] = city;
        conditions[games::vision::ordinary_story_page().dump()] = name == "story";
        // 剧情/补给共用继续箭头；非剧情不能把其它信息页的同一形状强制置为NoHit。
        if (name == "story") conditions[games::vision::story_advance_arrow().dump()] = true;
        conditions[games::vision::character_page().dump()] = false;
        conditions[games::vision::network_retry_prompt().dump()] = name == "network";
        conditions[games::vision::network_prompt_zh_hant().dump()] = name == "network";
        conditions[games::vision::network_retry_button_zh_hant().dump()] = name == "network";
        ready = city || name == "outskirts" || name == "harken" || name == "select";
        network = name == "network";
        if (name == "select") images = {"cursedWheelTitle", "BeautifulOre"};
        if (name == "leap" || name == "remnant") images = {"cursedWheelTitle", "leap"};
        if (name == "map" || name == "stale-map") images = {"mapFlag"};
        if (name == "map") images.insert("AutoMove");
        if (name == "moving" || name == "ended") images = {"dungFlag"};
        if (name == "popup") { combat = true; images = {"combat_skill_detail"}; }
        if (name == "harken") images = {"harken_floor_move_zh_hant", "harken_floor_return_zh_hant"};
        if (name == "outskirts") images = {"outskirts_return_to_town_zh_hant"};
        if (name == "confirmation") images = {"inn_confirm_zh_hant"};
        if (name == "stayed") {
            images = {"Stay"};
            conditions[games::vision::inn_leave_zh().dump()] = true;
        }
    }
};
struct Driver {
    workflow::FlowProgram program;
    Ports ports;
    runtime::FlowExecutor executor;
    runtime::TickResult last{runtime::TickState::Progress};
    std::vector<std::string> trace;
    explicit Driver(const games::tasks::CompiledWorkflow &graph, J profile = J::object())
      : program(games::tasks::compile_native_program(graph, J::object(), "closure-transitions")),
        ports(std::move(profile)),
        executor(program, ports, 30s) {}
    bool terminal() const { return last.state != runtime::TickState::Progress && last.state != runtime::TickState::Waiting; }
    void until(const std::function<bool()> &done, std::chrono::milliseconds budget = 12s) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (!done() && !terminal() && std::chrono::steady_clock::now() < deadline) {
            trace.push_back(executor.current_step_id()); last = executor.tick();
            if (last.state == runtime::TickState::Waiting) std::this_thread::sleep_until(
                std::min(last.wake_at, std::chrono::steady_clock::now() + 30ms));
        }
        check(done(), "TRANSITION_ASSERTION:" + last.code + ":" + executor.current_step_id());
    }
    void observe(const std::string &scene) {
        ports.scene(scene); const auto before = ports.recognitions;
        until([&] { return ports.recognitions > before; });
    }
    void finish() { until([&] { return terminal(); }); }
    void evidence(const char *id) {
        const auto *root = std::getenv("WVD_CLOSURE_ROOT"); check(root && *root, "WVD_CLOSURE_ROOT_REQUIRED");
        std::ofstream(std::filesystem::path(root) / (std::string(id) + ".json")) << J{
            {"scope", "formal factory + FlowExecutor; controlled semantic observations; no real images/device"},
            {"inputs", ports.inputs}, {"trace", trace}, {"progress", executor.progress_snapshot()},
            {"business", ports.business.summary()}, {"terminal_code", last.code}, {"terminal_state", int(last.state)}}.dump(2);
        std::cout << id << " PASS\n";
    }
};
void healing_close_contract(const J &profile) {
    J documents = J::object();
    for (const auto &document : read("resources/authoring/public-flows.json"))
        documents[document.at("flow").at("id").get<std::string>()] = document;
    const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
    const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &arguments) {
        return library.compile_step(id, arguments, "zh-Hant");
    });
    const auto graph = games::supply::recover_in_dungeon();
    C root("healing-close-contract");
    const auto child = root.define_child("Heal", graph);
    root.route("Entry", {"Run"});
    root.call_child("Run", child, {"Terminal"}, {{"encounter", {"Terminal"}}, {"blocked", {"Terminal"}}});
    const auto compiled = root.finish();
    // Model the game's pages; execute the real recovery factory and executor.
    for (const auto &scenario : {"two-back-close", "auto-dismiss", "notice-dismiss", "close-retry",
            "battle-after-recover", "battle-after-back", "battle-before-close", "battle-after-close"}) {
        auto d = std::make_unique<Driver>(compiled, profile);
        d->ports.business.enter_dungeon();
        d->ports.images = {"recover"};
        unsigned backs{}, closes{};
        std::optional<std::chrono::steady_clock::time_point> notice_until;
        const std::string name = scenario;
        d->ports.before_capture = [&] {
            if (notice_until && std::chrono::steady_clock::now() >= *notice_until) {
                d->ports.images = {"trait"}; notice_until.reset();
            }
        };
        d->ports.after_input = [&](const std::string &path) {
            if (path.find("CloseCharacter") != std::string::npos) {
                ++closes;
                const auto &command = d->ports.commands.back();
                check(command.x == 66 && command.y == 1500, "HEAL_CLOSE_NOT_SHARED_BOTTOM_LEFT_X");
                if (name == "close-retry" && closes == 1) return;
                d->ports.images = {"dungFlag"};
                if (name == "battle-after-close") { d->ports.images.clear(); d->ports.combat = true; }
            } else if (d->ports.commands.back().key == 4) {
                ++backs;
                if (name == "auto-dismiss") d->ports.images = {"dungFlag"};
                if ((name == "battle-after-back" && backs == 1) ||
                    (name == "battle-before-close" && backs == 2)) {
                    d->ports.images.clear(); d->ports.combat = true;
                }
            } else {
                d->ports.images = {"trait"};
                if (name == "battle-after-recover") { d->ports.images.clear(); d->ports.combat = true; }
                if (name == "notice-dismiss") {
                    d->ports.images.clear();
                    notice_until = std::chrono::steady_clock::now() + 1300ms;
                }
            }
        };
        d->finish();
        const bool battle = name.starts_with("battle-");
        const unsigned expected_backs = name == "battle-after-recover" ? 0U :
            (name == "auto-dismiss" || name == "battle-after-back") ? 1U : 2U;
        const unsigned expected_closes = name == "close-retry" ? 2U :
            (name == "auto-dismiss" || (battle && name != "battle-after-close")) ? 0U : 1U;
        check(d->last.state == runtime::TickState::Completed && backs == expected_backs &&
            closes == expected_closes, "HEAL_CLOSE_OR_INTERRUPT_FAILED:" + name + ":" + d->last.code);
        check(d->ports.business.summary().at("healing_effect_status") == "not_verified",
            "HEAL_CLOSE_INVENTED_HEALING_EFFECT:" + name);
        if (!battle) check(d->ports.business.summary().at("healing_attempt_finished").get<bool>(),
            "HEAL_CLOSED_WITHOUT_FINISHING_ATTEMPT:" + name);
    }
    auto unknown = std::make_unique<Driver>(compiled, profile);
    unknown->ports.business.enter_dungeon(); unknown->ports.images = {"recover"};
    unknown->ports.after_input = [&](const std::string &path) {
        if (path.find("CloseCharacter") == std::string::npos) unknown->ports.images = {"trait"};
    };
    unknown->until([&] { return unknown->ports.commands.size() == 3; });
    unknown->ports.submission_state = runtime::SubmissionState::Unresolved;
    unknown->until([&] { return unknown->ports.commands.size() == 4; });
    const auto started = std::chrono::steady_clock::now();
    unknown->until([&] { return std::chrono::steady_clock::now() - started >= 3300ms; }, 4s);
    check(unknown->ports.commands.size() == 4 &&
        !unknown->executor.progress_snapshot().at("pending_inputs").empty(), "HEAL_UNKNOWN_CLOSE_REPLAYED");
    for (const bool recovery_panel : {false, true}) {
        auto no_heal_profile = profile;
        no_heal_profile["RECOVER_WHEN_BEGINNING"] = false;
        auto d = std::make_unique<Driver>(compiled, no_heal_profile);
        d->ports.business.enter_dungeon();
        check(!d->ports.business.summary().at("healing_required").get<bool>(), "NO_HEAL_FIXTURE_REQUIRED");
        d->ports.images = {recovery_panel ? "recover" : "trait"};
        d->ports.after_input = [&](const std::string &path) {
            if (path.find("CloseCharacter") != std::string::npos) d->ports.images = {"dungFlag"};
            else if (d->ports.commands.back().key == 4) d->ports.images = {"trait"};
            else throw std::runtime_error("UNNEEDED_PANEL_REPEATED_HEAL");
        };
        d->finish();
        check(d->last.state == runtime::TickState::Completed &&
            d->ports.commands.size() == (recovery_panel ? 3U : 1U) &&
            !d->ports.business.summary().at("healing_active").get<bool>(), "UNNEEDED_PANEL_NOT_CLOSED");
    }
    C chain("heal-navigation-panel-return");
    const auto heal = chain.define_child("FirstHeal", graph);
    const auto route = chain.define_child("ReturnRoute", games::navigation::auto_route("dungFlag"));
    chain.route("Entry", {"Heal"});
    chain.call_child("Heal", heal, {"Go"}, {{"encounter", {"Terminal"}}, {"blocked", {"Terminal"}}});
    chain.call_child("Go", route, {"Terminal"},
        {{"blocked", {"Go"}}, {"encounter", {"Terminal"}}, {"stopped", {"Go"}}});
    const auto composed = chain.finish();
    for (const std::string scenario : {"panel-return", "encounter", "unknown-navigation"}) {
        auto d = std::make_unique<Driver>(composed, profile);
        d->ports.business.enter_dungeon(); d->ports.images = {"recover"};
        unsigned navigations{}, closes{}, heals{};
        d->ports.semantic_leaf = [&](const J &probe) -> std::optional<bool> {
            if (probe.value("mode", "") == "auto_route_moving")
                return d->ports.images.contains("dungFlag") && !d->ports.images.contains("trait");
            if (probe.value("mode", "") == "auto_route_post")
                return !d->ports.images.empty() || d->ports.combat;
            return std::nullopt;
        };
        d->ports.after_input = [&](const std::string &path) {
            if (path.find("CloseCharacter") != std::string::npos) {
                ++closes; d->ports.images = {"dungFlag"};
            } else if (path.find("Choose") != std::string::npos) {
                ++navigations;
                if (navigations == 1) {
                    d->ports.images = {"trait"};
                    if (scenario == "encounter") { d->ports.images.clear(); d->ports.combat = true; }
                    if (scenario == "unknown-navigation") {
                        d->ports.submission_state = runtime::SubmissionState::Unresolved;
                        d->ports.observed_cleanup = false;
                    }
                } else d->ports.images = {"harken_floor_move_zh_hant", "harken_floor_return_zh_hant"};
            } else {
                ++heals; d->ports.images = {"dungFlag"};
            }
        };
        if (scenario == "unknown-navigation") {
            d->finish();
            check(navigations == 1 && closes == 0 && d->last.state == runtime::TickState::ExternalBlocked &&
                d->last.code == "OBSERVED_RESULT_INPUT_CLEANUP_UNCONFIRMED" &&
                !d->executor.progress_snapshot().at("pending_inputs").empty(),
                "UNKNOWN_NAVIGATION_ALLOWED_PANEL_INPUT");
        } else {
            d->finish();
            check(d->last.state == runtime::TickState::Completed && heals == 1 &&
                navigations == (scenario == "encounter" ? 1U : 2U) &&
                closes == (scenario == "encounter" ? 0U : 1U), "HEAL_NAVIGATION_PANEL_HANDOFF_FAILED");
        }
    }
    std::cout << "PASS healing close and navigation: shared panel owner without new heal, interrupted navigation retries, encounters and unknown input protected\n";
}
int low_willpower_contract() {
    games::WvdQuestCatalog quests(read("packs/wvd/parameters/legacy-quests.json"));
    const auto graph = games::navigation::enter_dungeon(games::tasks::giant_bounty_plan(quests.at("GiantBounty")), true);
    const auto warning = games::vision::low_willpower_warning();
    for (const auto state : {runtime::SubmissionState::Accepted, runtime::SubmissionState::Unresolved}) {
        Driver d(graph);
        d.ports.images = {"fortressb10f"};
        d.ports.submission_state = state;
        d.until([&] { return !d.ports.inputs.empty(); });
        const auto pending = d.executor.progress_snapshot().at("pending_inputs");
        check(pending.size() == 1, "LOW_WILLPOWER_PENDING_NOT_ESTABLISHED");
        d.ports.images.clear();
        d.ports.conditions[warning.dump()] = true;
        d.finish();
        check(d.last.state == runtime::TickState::ExternalBlocked &&
            d.last.code == "party.low_willpower_manual_required" && d.ports.inputs.size() == 1 &&
            d.executor.progress_snapshot().at("pending_inputs") == pending,
            "LOW_WILLPOWER_AWAIT_MUST_STOP_AND_RETAIN_RECEIPT");
    }
    Driver at_entry(graph);
    at_entry.ports.conditions[warning.dump()] = true;
    at_entry.finish();
    check(at_entry.last.state == runtime::TickState::ExternalBlocked && at_entry.ports.inputs.empty(),
        "LOW_WILLPOWER_INITIAL_PAGE_MUST_STOP_WITHOUT_INPUT");
    Driver normal(graph);
    normal.ports.images = {"dungFlag"};
    normal.finish();
    check(normal.last.state == runtime::TickState::Completed && normal.ports.inputs.empty(),
        "LOW_WILLPOWER_NORMAL_ENTRY_REGRESSION");
    for (const auto &boot : {games::recovery::wait_boot_ready(true), games::recovery::clear_common_screens(true)}) {
        Driver d(boot);
        d.ports.conditions[warning.dump()] = true;
        d.finish();
        check(d.last.state == runtime::TickState::ExternalBlocked && d.ports.inputs.empty() &&
            d.last.code == "party.low_willpower_manual_required", "LOW_WILLPOWER_BOOT_MUST_NOT_RESTART");
    }
    std::cout << "PASS low-willpower entry/Await direct stop; full Sent/Unknown receipt retained; normal entry unchanged\n";
    return 0;
}
int inn_transitions() {
    {
        Driver d(games::supply::rest_at_inn(false, true));
        d.ports.business.confirm_event("inn.prepare", "inn_payment_prepared", 1, 1);
        d.ports.business.inn_payment_submitted(false);
        d.observe("black"); check(!d.terminal() && d.ports.business.summary().at("inn_payment_pending") == true, "INN_LOADING_LOST_PENDING");
        d.ports.scene("stayed"); d.ports.after_input = [&](const auto &) { d.ports.scene("city"); };
        d.finish(); check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == 1 &&
            d.ports.business.summary().at("inn_rest_completed") == true, "INN_PENDING_RECOVERY_FAILED"); d.evidence("TRANS-06");
    }
    {
        Driver d(games::supply::rest_at_inn(false, true)); d.observe("city");
        check(d.ports.business.summary().at("inn_rest_completed") == false && d.ports.inputs.empty(), "INN_CITY_FALSE_PAID");
        d.ports.stop = true; d.finish(); d.evidence("TRANS-07");
    }
    for (const bool previously_submitted : {false, true}) {
        // 即使金币已提交但结果漏识别，也允许从正常房型菜单重新办理。
        Driver d(games::supply::rest_at_inn(false, true));
        d.ports.business.confirm_event("inn.prepare", "inn_payment_prepared", 1, 1);
        if (previously_submitted) d.ports.business.inn_payment_submitted(false);
        d.ports.scene("black"); d.ports.images.insert("Economy");
        d.ports.after_input = [&](const std::string &path) {
            if (path.find("Economy") != std::string::npos) d.ports.scene("confirmation");
            else if (path.find("ConfirmZh") != std::string::npos) d.ports.scene("stayed");
            else if (path.find("BackFromStayZh") != std::string::npos) d.ports.scene("city");
            else throw std::runtime_error("INN_UNEXPECTED_INPUT:" + path);
        };
        d.finish(); check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == 3 &&
            d.ports.business.summary().at("inn_payment").at("submissions") == (previously_submitted ? 2 : 1) &&
            d.ports.business.summary().at("inn_rest_completed") == true, "INN_UNPAID_MENU_RECOVERY_FAILED");
        d.evidence(previously_submitted ? "INN-gold-repeated-menu" : "INN-unpaid-menu");
    }
    return 0;
}
void leap_transitions() {
    const auto leap = games::navigation::time_leap_without_causality("BeautifulOre", "cursedwheel_dhi", true);
    for (const bool network : {false, true}) {
        Driver d(network ? games::recovery::with_boot_recovery(leap, true) : leap);
        d.ports.scene("select");
        d.ports.after_input = [&](const std::string &path) {
            if (path.find("QuickSelect") != std::string::npos) d.ports.scene("leap");
            else if (path.find("QuickLeap") != std::string::npos) d.ports.scene(network ? "network" : "remnant");
            else if (path.find("Retry") != std::string::npos) d.ports.scene("city");
            else throw std::runtime_error("LEAP_UNEXPECTED_INPUT:" + path);
        };
        d.until([&] { return d.ports.inputs.size() == 2; });
        if (!network) {
            const auto pending = d.executor.progress_snapshot().at("pending_inputs");
            d.observe("remnant"); check(!d.terminal(), "LEAP_REMNANT_COMPLETED");
            d.observe("black"); check(!d.terminal() && d.ports.inputs.size() == 2, "LEAP_BLACK_REPLAY");
            check(d.executor.progress_snapshot().at("pending_inputs") == pending, "LEAP_PENDING_REPLACED");
            d.ports.scene("city");
        }
        d.finish(); check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == (network ? 3 : 2), "LEAP_REPLAY_OR_INCOMPLETE");
        d.evidence(network ? "TRANS-02" : "TRANS-01");
    }
    {
        Driver d(leap); d.observe("city"); check(!d.terminal() && d.ports.inputs.empty(), "LEAP_PRE_SUBMIT_FALSE_COMPLETION");
        d.ports.stop = true; d.finish(); d.evidence("TRANS-03");
    }
}
int transitions() {
    leap_transitions();
    for (bool accepts : {true, false}) {
        games::MapTarget target{}; target.target = "position"; target.position = games::TaskPoint{505, 760};
        target.swipes.push_back(std::nullopt); target.harken_arrival = accepts;
        Driver d(games::navigation::reach_map_target(target, std::nullopt)); d.ports.scene("map");
        d.ports.after_input = [&](const std::string &path) {
            if (path.find("Select0") != std::string::npos) return;
            if (path.find("AutoMove") != std::string::npos) d.ports.scene("stale-map");
            else if (path.find("CloseStaleMap") != std::string::npos) d.ports.scene("moving");
            else throw std::runtime_error("MAP_UNEXPECTED_INPUT:" + path);
        };
        d.until([&] { return d.executor.current_step_id() == "Moving"; });
        d.observe("harken");
        if (accepts) { d.finish(); check(d.last.state == runtime::TickState::Completed, "LATE_HARKEN_MISSED"); }
        else { check(!d.terminal(), "UNDECLARED_HARKEN_COMPLETED"); d.ports.stop = true; d.finish(); }
        check(d.ports.inputs.size() == 3, "MAP_EXTRA_INPUT"); d.evidence(accepts ? "TRANS-04" : "TRANS-04-negative");
    }
    {
        Driver d(games::combat::enable_auto()); d.ports.scene("popup");
        d.ports.after_input = [&](const auto &) { d.ports.scene("ended"); };
        d.finish(); check(d.ports.inputs.size() == 1 && d.last.code == "combat.auto_not_confirmed_before_battle_end", "COMBAT_EXTRA_INPUT_OR_FALSE_AUTO"); d.evidence("TRANS-05");
    }
    inn_transitions();
    const auto assets = read("resources/authoring/semantic-assets.json"), flows = read("resources/authoring/public-flows.json");
    J documents = J::object(); for (const auto &doc : flows) documents[doc.at("flow").at("id").get<std::string>()] = doc;
    const games::tasks::PublicFlowLibrary library(documents, assets);
    {
        Driver d(games::tasks::leave_bounty_board(library, "zh-Hant"));
        d.ports.scene("black");
        for (const auto *id : {"guild.bounties.page", "guild.list.back"})
            d.ports.conditions[library.resource_condition(id, "zh-Hant", std::string(id).ends_with("back") ?
                authoring::ResourceUse::Position : authoring::ResourceUse::Observation).dump()] = true;
        d.ports.after_input = [&](const std::string &path) {
            if (path.find("ListBack") != std::string::npos) {
                d.ports.scene("black"); d.ports.conditions[library.resource_condition("guild.bounty.reveal.close", "zh-Hant", authoring::ResourceUse::Position).dump()] = true;
            } else if (path.find("CloseReveal") != std::string::npos) d.ports.scene("story");
            else if (path.find("Story") != std::string::npos) d.ports.scene("city");
            else throw std::runtime_error("GUILD_UNEXPECTED_INPUT:" + path);
        };
        d.finish(); check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == 3, "GUILD_LATE_REVEAL_EXIT"); d.evidence("TRANS-08");
    }
    for (const auto *scene : {"outskirts", "harken"}) {
        Driver d(games::recovery::wait_boot_ready(true)); d.ports.scene(scene);
        d.ports.blocker = true;
        const auto before = d.ports.recognitions; d.until([&] { return d.ports.recognitions > before; });
        check(!d.terminal() && d.ports.inputs.empty(), "BOOT_OVERLAY_FALSE_READY");
        d.ports.blocker = false; d.finish(); check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty(), "BOOT_STABLE_HANDOFF_MISSED");
        d.evidence((std::string("TRANS-09-") + scene).c_str());
    }
    return 0;
}
}

#include "giant_linkage_cases.hpp"
#include "memory_owner_cases.hpp"
#include "combat_diagnostic_drive.hpp"
#include "download_retry_cases.hpp"
#include "event_stop_contract_cases.hpp"
#include "shared_page_actions_cases.hpp"
#include "skill_level_cases.hpp"
#if defined(_MSC_VER)
__declspec(noinline)
#endif
int run_author_cases(int argc, char **argv);

#if defined(_MSC_VER)
__declspec(noinline)
#endif
int snow_route_contract(int argc, char **argv) {
    using namespace closure;
    games::WvdQuestCatalog quests(read("packs/wvd/parameters/legacy-quests.json"));
    const auto &task = quests.at("DH-7f-auto");
    const auto plan = games::WvdTaskPlan::parse(task, "zh-Hant");
    check(plan.snow_search() && plan.entry_steps().at(1).target == "outskirts_snow_r7_zh_hant" &&
        plan.route().front().target == "chest_auto" && plan.route().back().harken_arrival &&
        games::WvdTaskPlan::parse(task, "en").entry_steps().at(1).target == "DH-R7", "SNOW_PLAN");
    J documents = J::object();
    for (const auto &entry : read("resources/authoring/public-flows.json"))
        documents[entry.at("flow").at("id").get<std::string>()] = entry;
    const auto catalogue = read("resources/authoring/semantic-assets.json");
    const games::tasks::PublicFlowLibrary library(documents, catalogue);
    const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
        return library.compile_step(id, arguments, "zh-Hant");
    });
    const auto profile = read(argv[2]).at("values");
    std::set<std::string> images;
    const auto manifest = read("packs/wvd/manifest.json");
    for (const auto &file : manifest.at("files")) {
        const auto path = file.at("path").get<std::string>();
        if (path.starts_with("image/")) images.insert(path.substr(6));
    }
    auto flow = games::tasks::build_task_workflow(task, profile, images, {}, "zh-Hant");
    const auto &nodes = flow.nodes;
    check(nodes.contains("Dungeon_Battle_Actor_BasicAttack") &&
        !nodes.contains("Dungeon_Battle_Actor_CharAuto_Pulse") &&
        nodes.at("Dungeon_Battle_Actor_NoSelection").at("next").at(0) == "Dungeon_Battle_Actor_BasicAttack" &&
        nodes.at("Dungeon_Battle_Actor_Prepare").at("operation_args").at("direct_attack") == true,
        "SNOW_AUTO_MAY_STEAL_NEXT_TURN");
    for (const std::string name : {"Dungeon_SnowChoose", "Dungeon_SnowRetry"}) {
        const auto &args = nodes.at(name).at("operation_args");
        check(!args.contains("retry") && args.contains("effect_binding") &&
            nodes.at(name).at("max_hit") == 1, "SNOW_INPUT_REPLAY");
    }
    check(!nodes.contains("Dungeon_CallAutoMap0") && !nodes.contains("Enter_EnterNow") &&
        !nodes.contains("Dungeon_SnowOpen") && !nodes.contains("Dungeon_SnowScan0") &&
        nodes.at("Dungeon_SnowResume").dump().find("movement_stopped") != std::string::npos &&
        nodes.at("Dungeon_SnowWait").dump().find("SnowChoose") == std::string::npos &&
        nodes.at("Dungeon_SnowUnavailable").dump().find("navigation_resume_unavailable") != std::string::npos &&
        nodes.at("Dungeon_SnowStalled").dump().find("region_stalled") != std::string::npos,
        "SNOW_SEARCH_GUARD");
    auto route = games::tasks::traverse_dungeon(plan, profile, images);
    route.entry = "Point0";
    // One search, only a resume after a pause. A fresh no-route result
    // allows one retry even when the arrow remains bright.
    for (const int toast_delay : {-1, 0, 4}) {
        auto trial = std::make_unique<Driver>(route, profile);
        auto &p = trial->ports;
        p.business.enter_dungeon();
        p.images = {"dungFlag", "chest_auto", "chest_auto_minus", "resume"};
        bool paused = false;
        std::size_t resume_frame = 0, retry_frame = 0;
        p.semantic_leaf = [&](const J &v) -> std::optional<bool> {
            const auto mode = v.value("mode", "");
            if (mode == "auto_route_moving" || mode == "auto_route_post") return true;
            if (mode == "navigation_resume_unavailable" || mode == "region_stalled") return false;
            if (mode == "movement_stopped") return paused;
            if (mode == "region_changed") return v.value("reset", false) || toast_delay < 0;
            if (mode == "ocr") return false;
            if (mode == "template" && v.value("image", "") == "navigation_no_route_zh_hant") {
                if (retry_frame) return p.captures >= retry_frame + 2;
                return toast_delay >= 0 && resume_frame && p.captures >= resume_frame + toast_delay &&
                    p.captures < resume_frame + toast_delay + 6;
            }
            return std::nullopt;
        };
        p.after_input = [&](const std::string &path) {
            if (path.find("SnowRetry") != std::string::npos) retry_frame = p.captures;
            else if (paused) { paused = false; resume_frame = p.captures; }
        };
        trial->until([&] { return trial->executor.current_step_id() == "SnowWait"; });
        check(p.inputs.size() == 1 && p.inputs.front().find("SnowChoose") != std::string::npos, "SNOW_FIRST_SEARCH");
        auto before = p.captures;
        trial->until([&] { return p.captures > before + 3; });
        check(p.inputs.size() == 1, "SNOW_MOVING_RESELECTED");
        paused = true;
        trial->until([&] { return toast_delay < 0 ? resume_frame && p.captures > resume_frame + 6 :
            p.business.field("/task_step") == 1; }, 20s);
        check(resume_frame && p.inputs[1].find("SnowChoose") == std::string::npos &&
            (toast_delay < 0 ? p.inputs.size() == 2 && p.business.field("/task_step") == 0 :
             p.inputs.size() == 3 && p.inputs[2].find("SnowRetry") != std::string::npos &&
             retry_frame >= resume_frame + toast_delay + 6), "SNOW_RESUME_BEFORE_RETRY");
    }
    // A transient dungeon frame can be followed by the character panel again.
    // Close it without another heal or search, then require both stall and stop.
    {
        auto trial = std::make_unique<Driver>(route, profile);
        auto &p = trial->ports;
        p.business.enter_dungeon();
        const auto corridor = [&] { p.images = {"dungFlag", "chest_auto", "chest_auto_minus"}; };
        corridor();
        bool stalled = false, stopped = false;
        p.semantic_leaf = [&](const J &v) -> std::optional<bool> {
            const auto mode = v.value("mode", "");
            if (mode == "auto_route_moving" || mode == "auto_route_post") return p.images.contains("dungFlag");
            if (mode == "region_changed") return v.value("reset", false);
            if (mode == "region_stalled") return stalled;
            if (mode == "movement_stopped") return stopped;
            if (mode == "ocr") return false;
            return std::nullopt;
        };
        p.after_input = [&](const std::string &path) {
            if (path.find("CloseCharacter") != std::string::npos) corridor();
        };
        trial->until([&] { return trial->executor.current_step_id() == "SnowWait"; });
        p.images = {"trait"};
        trial->until([&] { return p.inputs.size() >= 2 && trial->executor.current_step_id() == "SnowWait"; });
        check(p.inputs.size() == 2 && p.inputs[1].find("CloseCharacter") != std::string::npos &&
            p.business.field("/chest_search_attempts") == 1, "SNOW_PANEL_REPLAYED_SEARCH");
        stalled = true;
        const auto before = p.captures;
        trial->until([&] { return p.captures > before + 3; });
        check(p.inputs.size() == 2, "SNOW_STALL_WHILE_MOVING");
        stopped = true;
        trial->until([&] { return p.business.field("/task_step") == 1; }, 20s);
        check(p.inputs.size() == 3 && p.inputs.back().find("SnowRetry") != std::string::npos,
            "SNOW_STALL_RETRY_LIMIT");
    }
    auto empty = std::make_unique<Driver>(route, profile);
    auto &ep = empty->ports;
    ep.business.enter_dungeon();
    ep.images = {"mapFlag", "trait"};
    check(!ep.evaluate(nodes.at("Dungeon_HealingPanel").at("observation_args")) &&
        !ep.evaluate({{"mode","supply_context"},{"phase","panel"}}), "SNOW_MAP_MISREAD_AS_PANEL");
    ep.images = {"dungFlag", "chest_auto", "chest_auto_minus"};
    ep.semantic_leaf = [&](const J &v) -> std::optional<bool> {
        const auto mode = v.value("mode", "");
        if (mode == "auto_route_moving" || mode == "auto_route_post") return true;
        if (mode == "ocr") return !ep.inputs.empty() && v.dump().find("找不到寶箱") != std::string::npos;
        return std::nullopt;
    };
    empty->until([&] { return ep.business.field("/task_step") == 1; }, 20s);
    check(ep.inputs.size() == 1 && ep.inputs.front().find("SnowChoose") != std::string::npos, "SNOW_EMPTY_RETURN");
    auto production = games::recovery::with_boot_recovery(flow, true);
    games::tasks::localize_task_assets(production, catalogue, "zh-Hant");
    std::cout << games::tasks::locale_asset_coverage(production, "zh-Hant").dump() << std::endl;
    games::tasks::require_locale_asset_coverage(production, "zh-Hant");
    auto program = games::tasks::compile_native_program(production, J::object(), "snow-route");
    program.validate();
    const auto &steps = program.definitions.at(program.root_definition).steps;
    for (const auto *id : {"Task_Enter_Step0Fallback0Present","Task_Enter_Step0Found","Task_Enter_Step1Found"}) {
        const auto &step = steps.at(id);
        check(!step.guard && std::holds_alternative<workflow::Input>(step.data) &&
            std::get<recognition::CustomParameters>(std::get<workflow::Input>(step.data).scene.parameters)
                .parameters.dump().find("input_clear") != std::string::npos, "SNOW_DUPLICATE_OR_MISSING_GUARD");
    }
    {
        auto guarded = production;
        guarded.nodes.at("Task_Enter_Step1Found")["observation_args"] = C::image("dungFlag");
        auto different = games::tasks::compile_native_program(guarded,J::object(),"different-guard");
        check(different.definitions.at(different.root_definition).steps.at("Task_Enter_Step1Found").guard.has_value(),
            "AUTHOR_GUARD_LOST");
    }
    const auto depth_check = [&](auto &&self, const J &value, int depth) -> void {
        check(depth <= 8, "SNOW_CONDITION_DEPTH");
        if (value.is_object()) {
            for (const auto &[key, child] : value.items())
                self(self, child, key == "conditions" ? depth + 1 : 0);
        } else if (value.is_array()) for (const auto &child : value) self(self, child, depth);
    };
    depth_check(depth_check, workflow::serialize(program), 0);
    production.nodes.at("Task_Dungeon_SnowFirst").at("observation_args")["field"] = "/invalid_snow_condition";
    bool bad_field = false;
    try { (void)games::tasks::compile_native_program(production, J::object(), "snow-invalid"); }
    catch (const std::exception &e) { bad_field = std::string(e.what()) == "BUSINESS_CONDITION_FIELD_INVALID"; }
    check(bad_field, "SNOW_INVALID_FIELD_PUBLISHED");
    check(std::find(production.images.begin(), production.images.end(),
        "spellskill/char/P 爱丽丝_alt.png") != production.images.end(), "SNOW_NO_ACTOR");
    games::WvdRunState state(profile, {"snow", 1, std::make_shared<contracts::SteadyClock>()});
    state.enter_dungeon();
    state.chest_search_submitted(false);
    state.observe_combat();
    state.prepare_skill({{"P 爱丽丝_alt", .974}}, J::array(), true);
    check(state.field("/attack_portrait") == "P 爱丽丝_alt" &&
        games::business_condition(state.field("/chest_search_attempts"), games::tasks::PipelineCompiler::business("/chest_search_attempts", 1), true) &&
        games::business_condition(state.field("/chest_search_unknown"), games::tasks::PipelineCompiler::business("/chest_search_unknown", false), true),
        "SNOW_SCALAR_RUNTIME_FIELDS");
    check(state.summary().at("combat_actor_recognized") && !state.summary().at("has_prepared_skill").get<bool>(),
        "SNOW_ACTIONLESS_ACTOR");
    state.prepare_skill({{"P 爱丽丝_alt", .79}}, J::array(), true);
    check(state.field("/attack_portrait") == "", "SNOW_STALE_ATTACK_PORTRAIT");
    check(state.summary().at("combat_actor_recognized") == false, "SNOW_UNKNOWN_ACTOR");
    state.resume_dungeon();
    check(state.summary().at("chest_search_attempts") == 1, "SNOW_COMBAT_LOST_DESTINATION");
    state.chest_search_submitted(false);
    bool rejected = false;
    try { state.chest_search_submitted(false); }
    catch (const std::exception &e) { rejected = std::string(e.what()) == "CHEST_SEARCH_UNCONFIRMED"; }
    check(rejected, "SNOW_UNBOUNDED_RETRY");
    state.observe_chest();
    state.resume_dungeon();
    check(state.summary().at("chest_search_attempts") == 0, "SNOW_CHEST_NOT_SETTLED");
    state.chest_search_submitted(true);
    state.observe_combat();
    state.resume_dungeon();
    check(state.summary().at("chest_search_unknown") == true, "SNOW_UNKNOWN_REPLAY");
    std::cout << "snow-route passed" << std::endl;
    return 0;
}

#if defined(_MSC_VER)
__declspec(noinline)
#endif
int giant_bounty_contract(int argc, char **argv) {
    using namespace closure;
    games::WvdQuestCatalog quests(read("packs/wvd/parameters/legacy-quests.json"));
    const auto &task = quests.at("GiantBounty");
    check(task.source.at("questName") == "[悬赏]巨人" &&
        task.source.at("questCategory") == "主线前三章", "GIANT_BOUNTY_CATALOG");
    const auto plan = games::tasks::giant_bounty_plan(task);
    check(plan.entry_steps()[0].target == "impregnableFortress" &&
        plan.entry_steps()[1].target == "fortressb10f" &&
        plan.route()[0].target == "mark_auto" && plan.route()[0].shortcut_battle &&
        plan.route()[1].target == "dungFlag" && plan.route()[1].harken_arrival,
        "GIANT_BOUNTY_ROUTE");
    J documents = J::object();
    for (const auto &entry : read("resources/authoring/public-flows.json"))
        documents[entry.at("flow").at("id").get<std::string>()] = entry;
    const auto catalogue = read("resources/authoring/semantic-assets.json");
    const games::tasks::PublicFlowLibrary library(documents, catalogue);
    const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
        return library.compile_step(id, arguments, "zh-Hant");
    });
    auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
        .parse({{"GENERAL", J::object()}}).values;
    if (argc == 3) profile = read(argv[2]).at("values");
    profile["FARM_TARGET"] = "GiantBounty";
    for (const bool ore : {false, true}) for (const bool triumph : {false, true}) {
        profile["ACTIVE_BEAUTIFUL_ORE"] = ore;
        profile["ACTIVE_TRIUMPH"] = triumph;
        const auto before = profile;
        const auto leap = games::tasks::bounty_time_leap(plan, profile);
        check(leap.target == "Triumph" && leap.chapter == "cursedwheel_impregnableFortress" &&
            profile == before, "TASK_LEAP_MUST_OVERRIDE_DEFAULT_WITHOUT_WRITING_PROFILE");
        auto flow = games::tasks::build_task_workflow(task, profile, {}, [&](const auto &selected,
            const auto &values, const auto &images) {
            return games::tasks::bounty_cycle(selected, values, images, library,
                documents.at("guild-open-bounty-page"), "zh-Hant");
        });
        games::tasks::localize_task_assets(flow, catalogue, "zh-Hant");
        std::cout << "giant compiled nodes: " << flow.nodes.size() << '\n';
        const auto compiled = games::tasks::compile_native_program(flow, J::object(), "giant-bounty");
        compiled.validate();
        for (const auto &[definition_id, definition] : compiled.definitions)
            for (const auto &[node_id, node] : definition.steps) {
                if (!flow.nodes.contains(node_id)) continue;
                const auto &source = flow.nodes.at(node_id);
                if (source.value("operation", "") == "Route" && source.contains("observation_args") &&
                    source.at("observation_args").value("mode", "") == "business" &&
                    !source.value("unexpected_only", false))
                    check(node.business_guard && !node.guard && std::holds_alternative<workflow::Route>(node.data),
                        "PURE_BUSINESS_ROUTE_STILL_REQUIRES_IMAGE:" + node_id);
            }
        if (!ore && !triumph) {
            auto production = games::recovery::with_boot_recovery(flow, true);
            games::tasks::localize_task_assets(production, catalogue, "zh-Hant");
            const auto coverage = games::tasks::locale_asset_coverage(production, "zh-Hant");
            std::cout << "production locale coverage: " << coverage.dump() << '\n';
            games::tasks::require_locale_asset_coverage(production, "zh-Hant");
        }
        check(games::tasks::task_unit_count(task.id, profile) == 3 &&
            flow.nodes.at("Start").dump().find("giant_bounty_started") != std::string::npos &&
            flow.nodes.at("Start").dump().find("fortress_city_background") != std::string::npos &&
            flow.nodes.at("ReturnGuild_Done").dump().find("fortress_city_background") != std::string::npos &&
            !flow.nodes.contains("GoRoyalCity") && !flow.nodes.contains("FirstDungeon_CallAutoMap0"),
            "GIANT_BOUNTY_MUST_STAY_IN_CHAPTER_THREE_WITHOUT_MAP_NAVIGATION");
        const auto &route = flow.nodes.at("FirstDungeon_CallRoute0");
        check(flow.nodes.at("ReturnGuild_Entry").at("next").front() == "ReturnGuild_Done" &&
            flow.nodes.at("ReturnGuild_Done").dump().find("combat_active") == std::string::npos &&
            flow.nodes.at("ReturnGuild_Dungeon").at("observation_args").at("mode") == "auto_route_moving",
            "RETURN_CITY_CHECKS_ENCOUNTER_BEFORE_CURRENT_PAGE");
        check(route.at("next").dump().find("Confirm0") != std::string::npos &&
            flow.nodes.at("FirstDungeon_Route0_Entry").at("next").dump().find("Arrived") == std::string::npos &&
            route.dump().find("TargetEncounter0") != std::string::npos &&
            flow.nodes.at("FirstDungeon_FightTarget0").at("next") == J{"FirstDungeon_TargetDispatch0"} &&
            flow.nodes.at("FirstDungeon_TargetResult0").at("next") == J{"FirstDungeon_AfterTargetBattle0"} &&
            flow.nodes.at("FirstDungeon_TargetResult0").at("operation_args").at("event") == "target_encounter_result" &&
            flow.nodes.at("FirstDungeon_AfterTargetBattle0").at("binding") == "Call" &&
            flow.nodes.at("FirstDungeon_AfterTargetBattle0").at("next") ==
                J{"FirstDungeon_Confirm0", "FirstDungeon_AfterTargetResult0"},
            "GIANT_MARK_STOP_IS_NOT_A_KILL_OR_AN_EXTRA_MAP_CLICK");
        const auto serialized = flow.nodes.dump();
        check(serialized.find("outskirts_fortress_zone10_zh_hant") != std::string::npos &&
            serialized.find("Triumph_zh_hant") != std::string::npos &&
            serialized.find("BeautifulOre_zh_hant") == std::string::npos,
            "GIANT_ROUTE_ASSETS_AND_EXPLICIT_LEAP");
    }
    // 同一生产账目接受新悬赏开始/跳轮回执，即使外部矿石选项关闭仍可在要塞原地续段。
    profile["ACTIVE_BEAUTIFUL_ORE"] = false;
    games::WvdRunState state(profile, {"giant-bounty", 1, std::make_shared<contracts::SteadyClock>()});
    state.enter_segment(contracts::SegmentBoundary::Initial, 1, 0);
    std::uint64_t receipt{};
    for (const auto *event : {"giant_bounty_started", "bounty_leap_prepared", "bounty_leap_completed",
                             "bounty_travel_skipped"})
        check(state.confirm_event(event, event, 1, ++receipt), "GIANT_BOUNTY_BUSINESS_RECEIPT");
    check(state.summary().at("bounty_cycle").at("phase") == int(games::quests::BountyCycle::Phase::Reveal),
        "GIANT_BOUNTY_REVEAL_PHASE");
    auto after_battle = games::tasks::traverse_dungeon(plan, profile, {});
    after_battle.entry = "AfterTargetBattle0";
    for (const auto *scene : {"dungFlag", "chestFlag"}) {
        Driver wait(after_battle);
        const auto waited_from = std::chrono::steady_clock::now();
        wait.until([&] { return wait.executor.current_step_id() == "AfterTargetResult0"; }, 5s);
        check(wait.ports.business.summary().at("task_step") == 0 && wait.ports.inputs.empty(),
            "GIANT_UNKNOWN_POST_BATTLE_FRAME_MUST_NOT_CONFIRM_OR_RENAVIGATE");
        wait.ports.images = {scene};
        const auto captures = wait.ports.captures;
        wait.until([&] { return wait.ports.captures >= captures + 3; }, 2s);
        check(wait.ports.business.summary().at("task_step") == 0 && wait.ports.inputs.empty(),
            "GIANT_PAGE_ALONE_MUST_NOT_CONFIRM_UNATTRIBUTED_TARGET");
        wait.ports.business.enter_dungeon();
        wait.ports.business.confirm_event("late-target", "target_encounter_started", 1, 1, 0);
        wait.ports.business.observe_combat();
        wait.ports.business.confirm_event("late-result", "target_encounter_result", 1, 2, 0);
        wait.until([&] { return wait.ports.business.summary().at("task_step") == 1; }, 2s);
        check(std::chrono::steady_clock::now() - waited_from < 3s && wait.ports.inputs.empty(),
            "GIANT_POST_BATTLE_RESULT_MUST_KEEP_SUCCESS_THROUGH_CHEST_OR_LOADING");
    }
    Driver arrived(games::navigation::auto_route("mark_auto"));
    arrived.ports.images = {"dungFlag", "mark_auto"};
    arrived.ports.conditions[J{{"mode", "auto_route_moving"}}.dump()] = true;
    arrived.ports.conditions[J{{"mode", "auto_route_post"}}.dump()] = true;
    arrived.ports.conditions[J{{"mode", "navigation_resume_unavailable"}}.dump()] = true;
    arrived.ports.after_input = [&](const auto &) {
        arrived.ports.conditions[J{{"mode", "movement_stopped"}, {"scope", "auto_route.mark_auto"}}.dump()] = true;
    };
    arrived.finish();
    check(arrived.last.state == runtime::TickState::Completed && arrived.ports.inputs.size() == 1 &&
        arrived.ports.inputs.front().find("Choose") != std::string::npos,
        "BLACK_RESUME_MUST_COMPLETE_AFTER_NAVIGATION_NOT_SKIP_INITIAL_INPUT_OR_REQUIRE_TEXT");
    // 与巨人同一共享调用出口修复须保护默认非矿石蝎女编译，不扩大为实机通过。
    profile["FARM_TARGET"] = "Scorpionesses";
    auto scorpion = games::tasks::bounty_cycle(quests.at("Scorpionesses"), profile, {}, library,
        documents.at("guild-open-bounty-page"), "zh-Hant");
    games::tasks::compile_native_program(scorpion, J::object(), "scorpion-regression").validate();
    check(scorpion.nodes.contains("GoRoyalCity") &&
        !scorpion.nodes.contains("FirstDungeon_FightTarget0"), "SCORPION_ROUTE_MUST_REMAIN_UNCHANGED");
    std::cout << "giant bounty: catalogue, four default override combinations, localized native graph, shortcut battle/wait/return and business receipts PASS; no device input\n";
    return 0;
}

// Keep real OCR calls off the stack frame containing unrelated author cases.
int main(int argc, char **argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--snow-route") return snow_route_contract(argc, argv);
        if ((argc == 2 || argc == 3) && std::string(argv[1]) == "--giant-bounty") return giant_bounty_contract(argc, argv);
        // Keep complete-chain checks out of the large legacy test dispatcher
        // stack frame; production graph compilation needs its normal stack.
        if (argc == 3 && std::string(argv[1]) == "--giant-linkage") return closure::giant_linkage(argv[2]);
        if (argc == 4 && std::string(argv[1]) == "--giant-linkage") return closure::giant_linkage(argv[2], argv[3]);
        if (argc == 4 && std::string(argv[1]) == "--giant-recovery-chain") return closure::giant_linkage(argv[2], argv[3], true);
        if (argc == 4 && std::string(argv[1]) == "--skill-level-contract")
            return skill_level_contract_test::run(std::filesystem::absolute(argv[2]),
                std::filesystem::absolute(argv[3]));
        if (argc == 2 && std::string(argv[1]) == "--low-willpower-contract")
            return closure::low_willpower_contract();
        if (argc == 2 && std::string(argv[1]) == "--event-stop-contract")
            return event_stop_contract::run();
        if (argc == 3 && std::string(argv[1]) == "--shared-page-actions")
            return shared_page_actions_contract_test::run(std::filesystem::current_path(),
                std::filesystem::absolute(argv[2]));
        if (argc == 3 && std::string(argv[1]) == "--public-download-retry")
            return download_contract_test::run(std::filesystem::current_path(),
                std::filesystem::absolute(argv[2]), true);
        if((argc==4 || argc==5 || argc==6) && std::string(argv[1])=="--supply-plan-contract") {
            using namespace closure;
            std::vector<std::string> visited;
            const auto normal_page = games::vision::classify_supply_page([&](const J &probe) {
                const auto name = probe.value("image", probe.at("mode").get<std::string>());
                visited.push_back(name);
                check(name == "trait" || name == "recover" || name == "dungFlag" || name == "mapFlag",
                    "NORMAL_DUNGEON_CHECKED_UNRELATED_PHASE:" + name);
                return name == "dungFlag";
            });
            check(normal_page == games::vision::SupplyPage::Dungeon && visited.size() == 4,
                "NORMAL_DUNGEON_NOT_DIRECTLY_CLASSIFIED");
            for (const auto *anchor : {"trait", "recover"}) {
                std::vector<std::string> checked;
                const auto panel_page = games::vision::classify_supply_page([&](const J &probe) {
                    checked.push_back(probe.value("image", probe.at("mode").get<std::string>()));
                    return checked.back() == anchor;
                });
                const auto expected = std::string(anchor) == "trait"
                    ? std::vector<std::string>{"trait","mapFlag"}
                    : std::vector<std::string>{"trait","recover","mapFlag"};
                check(checked == expected, "PANEL_CHECKED_UNRELATED_PHASE");
                check(panel_page == games::vision::SupplyPage::Panel, "NORMAL_PANEL_NOT_DIRECTLY_CLASSIFIED");
                const auto map = games::vision::classify_supply_page([&](const J &probe) {
                    const auto name = probe.value("image", "");
                    return name == anchor || name == "mapFlag";
                });
                check(map == games::vision::SupplyPage::Unknown, "MAP_WITH_PANEL_ANCHOR_NOT_EXCLUDED");
            }
            const auto reward_page = games::vision::classify_supply_page([](const J &probe) {
                return probe.value("mode", "") == "chest_phase" && probe.value("phase", "") == "reward";
            });
            check(reward_page == games::vision::SupplyPage::Interrupted &&
                games::vision::supply_phase_matches(reward_page, "post") &&
                !games::vision::supply_phase_matches(reward_page, "context"),
                "REWARD_NOT_HANDED_TO_EXISTING_ENCOUNTER");
            check(games::vision::classify_supply_page([](const J &) { return false; }) ==
                games::vision::SupplyPage::Unknown, "UNKNOWN_SUPPLY_PAGE_WAS_ACCEPTED");
            const auto root=std::filesystem::absolute(argv[3]);
            check(!std::filesystem::exists(root),"NEW_ISOLATED_ROOT_REQUIRED");
            std::filesystem::create_directories(root);
            const auto pack=std::filesystem::absolute(argv[2]);
            const auto manifest=J::parse(std::ifstream(pack/"manifest.json"));
            recognition::Bundle bundle{root/"bundle","supply-plan-fixture",{}};
            for(const auto &row:manifest.at("files")) {
                const auto relative=platform::BundleLease::checked_relative(row.at("path").get<std::string>());
                const auto destination=bundle.root/relative;
                std::filesystem::create_directories(destination.parent_path());
                std::filesystem::copy_file(pack/relative,destination);
                bundle.files.push_back({row.at("path"),row.at("sha256")});
            }
            const auto model=read("resources/recognition/ocr-models.json").at("models").at("zh-Hant");
            for(const auto &[name,spec]:model.at("files").items()) {
                const auto source=platform::path_from_utf8(spec.at("source").get<std::string>());
                check(platform::file_sha256(source)==spec.at("sha256").get<std::string>(),"SUPPLY_OCR_MODEL_CHANGED");
                const auto relative=model.at("bundle_directory").get<std::string>()+"/"+name;
                const auto destination=bundle.root/platform::BundleLease::checked_relative(relative);
                std::filesystem::create_directories(destination.parent_path());
                std::filesystem::copy_file(source,destination);
                bundle.files.push_back({relative,spec.at("sha256")});
            }
            const auto trait=cv::imread((pack/"image/trait.png").string());
            check(!trait.empty(),"REAL_TRAIT_TEMPLATE_MISSING");
            cv::Mat image(1600,900,CV_8UC3,cv::Scalar(34,47,63));
            check(trait.cols<900 && trait.rows<1600,"TRAIT_TEMPLATE_TOO_LARGE");
            trait.copyTo(image(cv::Rect(10,1100,trait.cols,trait.rows)));
            contracts::FrameEnvelope frame;
            frame.identity.device_id="fixture"; frame.identity.game_id="wvd";
            frame.identity.pack_revision=bundle.revision; frame.identity.viewport_id="900x1600";
            frame.identity.generation=frame.identity.connection_generation=frame.identity.frame_id=1;
            frame.identity.raw_size=frame.identity.recognition_size={900,1600};
            frame.raw_bgr=std::make_shared<const std::vector<std::uint8_t>>(image.data,image.data+image.total()*3);
            const auto &p=games::vision::supply_scene_probes();
            const auto interrupted=C::any({p[0],C::any({p[1],p[2],p[3]}),p[4]});
            const auto dungeon=C::all({p[7],C::absent(p[8]),C::absent(p[5]),C::absent(p[6]),C::absent(interrupted)});
            const auto panel=C::all({C::any({p[5],p[6]}),C::absent(interrupted)});
            const auto context=C::any({dungeon,panel});
            const std::vector<J> old{context,panel,C::any({context,interrupted}),context};
            const std::vector<J> planned{{{"mode","supply_context"},{"phase","context"}},
                {{"mode","supply_context"},{"phase","panel"}},{{"mode","supply_context"},{"phase","post"}},
                {{"mode","supply_context"},{"phase","context"}}};
            auto measure=[&](const std::vector<J> &conditions) {
                recognition::Service service(bundle,games::vision::native_handlers(manifest.value("aliases",J::object()),"en"));
                platform::timing::Totals totals; platform::timing::Bind bind(&totals);
                frame.identity.captured_at=frame.identity.capture_finished_at=std::chrono::steady_clock::now();
                const auto began=std::chrono::steady_clock::now();
                audit_allocation::count=0; audit_allocation::bytes=0; audit_allocation::enabled=true;
                try {
                    for(const auto &condition:conditions) {
                        const auto result=service.evaluate(frame,frame.identity,{"supply-plan","1",{0,0,900,1600},
                            recognition::CustomParameters{"WvdVision",condition}});
                        check(result.outcome==contracts::RecognitionOutcome::Hit,"SUPPLY_PLAN_RESULT_CHANGED");
                    }
                } catch(...) { audit_allocation::enabled=false; throw; }
                audit_allocation::enabled=false;
                const auto count=audit_allocation::count.load(),bytes=audit_allocation::bytes.load();
                auto result=platform::timing::report(totals.sample(),std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now()-began).count());
                result["cpp_new_calls"]=count; result["cpp_new_bytes"]=bytes;
                return result;
            };
            const auto before=measure(old),after=measure(planned);
            check(after.at("counts").at("condition_visits")<before.at("counts").at("condition_visits"),"STAGE_PLAN_REPEATS_CONDITIONS");
            check(after.at("cpp_new_bytes")<before.at("cpp_new_bytes"),"STAGE_PLAN_ALLOCATION_NOT_REDUCED");
            J revival = J::array();
            for (const auto *name : {"dungFlag", "character_panel_zh_hant", "recovery_panel_zh_hant",
                "chest_open_zh_hant", "chest_choose_zh_hant", "chestOpening"}) {
                const auto leaf = cv::imread((pack / "image" / (std::string(name) + ".png")).string());
                check(!leaf.empty(), "REVIVAL_NORMAL_TEMPLATE_MISSING");
                cv::Mat normal(1600,900,CV_8UC3,cv::Scalar(34,47,63));
                const auto position = std::string(name) == "character_panel_zh_hant" ? cv::Point(90,1400) :
                    std::string(name) == "recovery_panel_zh_hant" ? cv::Point(250,300) :
                    std::string(name) == "chest_open_zh_hant" ? cv::Point(360,1220) :
                    std::string(name) == "chest_choose_zh_hant" ? cv::Point(300,900) : cv::Point(10,10);
                leaf.copyTo(normal(cv::Rect(position,leaf.size())));
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(normal.data,normal.data+normal.total()*3);
                recognition::Service service(bundle,games::vision::native_handlers(manifest.value("aliases",J::object()),"zh-Hant"));
                if (std::string(name) == "dungFlag") {
                    platform::timing::Totals totals; platform::timing::Bind bind(&totals);
                    for (const auto &condition : std::vector<J>{J{{"mode", "auto_route_moving"}},
                            J{{"mode", "supply_context"}, {"phase", "dungeon"}}}) {
                        ++frame.identity.frame_id;
                        frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                        const auto result = service.evaluate(frame, frame.identity,
                            {"normal-dungeon", "1", {0,0,900,1600}, recognition::CustomParameters{"WvdVision", condition}});
                        check(result.outcome == contracts::RecognitionOutcome::Hit,
                            "NORMAL_DUNGEON_PRIORITY_CHANGED:" + result.error_code + ":" + result.evidence.dump());
                    }
                    const auto counts = platform::timing::report(totals.sample(), 0).at("counts");
                    check(counts.at("ocr_calls") == 0 && counts.at("actual_matches") <= 8,
                        "NORMAL_DUNGEON_SCANNED_OTHER_FLOWS:" + counts.dump());
                }
                const auto evaluate = [&](const J &condition) {
                    ++frame.identity.frame_id;
                    frame.identity.captured_at=frame.identity.capture_finished_at=std::chrono::steady_clock::now();
                    platform::timing::Totals totals; platform::timing::Bind bind(&totals);
                    const auto started=std::chrono::steady_clock::now();
                    const auto result=service.evaluate(frame,frame.identity,{"revival-normal","1",{0,0,900,1600},
                        recognition::CustomParameters{"WvdVision",condition}});
                    check(result.outcome==contracts::RecognitionOutcome::NoHit,
                        std::string("NORMAL_PAGE_BECAME_REVIVAL:")+name+":"+result.error_code+":"+result.evidence.dump());
                    return platform::timing::report(totals.sample(),std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now()-started).count());
                };
                const auto guarded=evaluate(J{{"mode","revival_prompt"}});
                check(guarded.at("counts").at("ocr_calls")==0,"NORMAL_PAGE_STILL_CALLS_REVIVAL_OCR");
                const auto direct=evaluate(games::vision::resource("party.revival.action","zh-Hant"));
                check(direct.at("counts").at("ocr_calls")==1,"DIRECT_REVIVAL_OCR_NOT_MEASURED");
                // Absence of a normal anchor must keep the OCR path, not an unconditional negative.
                cv::Mat unknown(1600,900,CV_8UC3,cv::Scalar(34,47,63));
                frame.raw_bgr=std::make_shared<const std::vector<std::uint8_t>>(unknown.data,unknown.data+unknown.total()*3);
                const auto fallback=evaluate(J{{"mode","revival_prompt"}});
                check(fallback.at("counts").at("ocr_calls")==1,"UNKNOWN_PAGE_LOST_REVIVAL_OCR");
                revival.push_back({{"anchor",name},{"guarded",guarded},{"direct_ocr",direct},{"unknown",fallback}});
            }
            J chest_frame = nullptr;
            if (argc >= 5) {
                const auto path = std::filesystem::absolute(argv[4]);
                const auto pixels = cv::imread(path.string());
                check(!pixels.empty() && pixels.size() == cv::Size(900,1600), "CHEST_RECORDED_FRAME_INVALID");
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data,pixels.data+pixels.total()*3);
                recognition::Service service(bundle,games::vision::native_handlers(manifest.value("aliases",J::object()),"zh-Hant"));
                platform::timing::Totals totals; platform::timing::Bind bind(&totals);
                const auto began = std::chrono::steady_clock::now();
                const bool reward_frame = argc == 6 && std::string(argv[5]) == "reward";
                const std::vector<const char *> phases = reward_frame ?
                    std::vector<const char *>{"reward", "handoff", "post"} :
                    std::vector<const char *>{"opening", "active", "disarm", "post"};
                for (const auto *phase : phases) {
                    ++frame.identity.frame_id;
                    frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                    const auto observed = service.evaluate(frame,frame.identity,{"chest-phase-frame","1",{0,0,900,1600},
                        recognition::CustomParameters{"WvdVision",games::vision::chest_phase(phase)}});
                    check(observed.outcome == contracts::RecognitionOutcome::Hit, std::string("CHEST_PHASE_FRAME_FAILED:")+phase+":"+observed.error_code);
                }
                if (reward_frame) for (const auto *phase : {"active", "disarm", "opening"}) {
                    ++frame.identity.frame_id;
                    frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                    const auto observed = service.evaluate(frame,frame.identity,{"chest-negative-frame","1",{0,0,900,1600},
                        recognition::CustomParameters{"WvdVision",games::vision::chest_phase(phase)}});
                    check(observed.outcome == contracts::RecognitionOutcome::NoHit, "REWARD_FRAME_STILL_AUTHORIZES_DISARM");
                }
                chest_frame = platform::timing::report(totals.sample(),std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now()-began).count());
                check(chest_frame.at("counts").at("ocr_calls") == 0, "CHEST_PHASE_STILL_CALLS_UNRELATED_OCR");
                chest_frame["source_sha256"] = platform::file_sha256(path);
                chest_frame["kind"] = reward_frame ? "recorded reward frame; Service only, no device or input" :
                    "recorded opening frame; Service only, no device or input";
            }
            std::ofstream report(root/"metrics.json");
            report<<J{{"passed",true},{"frame_kind","synthetic 900x1600 containing real English trait template, not live capture"},
                {"template_sha256",platform::file_sha256(pack/"image/trait.png")},
                {"revival_normal_pages",revival}, {"recorded_chest_frame",chest_frame},
                {"baseline_kind","former context/panel/post recipes through current production Service; not a pre-fix binary"},
                {"allocation_scope","C++ new/new[] all evaluation threads; excludes malloc/OpenCV/ORT internal allocation"},
                {"before",before},{"after",after},{"progress_events",0},{"stage_ocr_expected",0}}.dump(2);
            report.close(); check(bool(report),"METRIC_WRITE_FAILED");
            std::cout<<"PASS supply stage plan: fixed synthetic frame, actual Service, same four positive stages, metrics saved\n";
            return 0;
        }
        return run_author_cases(argc, argv);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#if defined(_MSC_VER)
__declspec(noinline)
#endif
int run_author_cases(int argc, char **argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--leaf-plan-contract") {
            using J = nlohmann::json;
            const auto root = std::filesystem::absolute(argv[2]);
            closure::check(!std::filesystem::exists(root), "NEW_ISOLATED_ROOT_REQUIRED");
            std::filesystem::create_directories(root / "image");
            cv::Mat marker(12, 12, CV_8UC3);
            cv::RNG random(42); random.fill(marker, cv::RNG::UNIFORM, 0, 255);
            closure::check(cv::imwrite((root / "image/probe.png").string(), marker), "FIXTURE_WRITE_FAILED");
            recognition::Bundle bundle{root, "leaf-contract", {{"image/probe.png", platform::file_sha256(root / "image/probe.png")}}};
            recognition::MatchBudget::Headroom available{true,true,1ULL<<30,1ULL<<30};
            auto admission = std::make_shared<recognition::MatchBudget>(128ULL<<20,[&]{return available;});
            recognition::Service service(bundle, games::vision::native_handlers(J::object(), "en"),admission);
            cv::Mat image(1600, 900, CV_8UC3, cv::Scalar(34, 47, 63));
            marker.copyTo(image(cv::Rect(10, 10, 12, 12)));
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "fixture"; frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
            frame.identity.generation = frame.identity.connection_generation = frame.identity.frame_id = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(image.data, image.data + image.total()*3);
            const J leaf{{"mode","template"},{"image","probe"},{"roi",{0,0,60,60}},{"threshold",.9}};
            const auto evaluate = [&](const J &condition, contracts::Box allowed = {0,0,900,1600}) {
                return service.evaluate(frame, frame.identity, {"leaf-plan", "1", allowed,
                    recognition::CustomParameters{"WvdVision", condition}});
            };
            platform::timing::Totals totals; platform::timing::Bind bind(&totals);
            J repeated=J::array(); for(unsigned i=0;i<16;++i) repeated.push_back(leaf);
            auto composite=J{{"mode","all"},{"conditions",repeated}};
            closure::check(evaluate(composite).outcome==contracts::RecognitionOutcome::Hit, "LEAF_PLAN_RESULT_CHANGED");
            closure::check(totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==1,
                "PARALLEL_DUPLICATE_LEAF_MATCHED_MORE_THAN_ONCE");
            closure::check(evaluate(composite).outcome==contracts::RecognitionOutcome::Hit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==1,
                "SAME_FRAME_STAGE_LEAF_NOT_SHARED");
            ++frame.identity.action_epoch;
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            closure::check(evaluate(composite).outcome==contracts::RecognitionOutcome::Hit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==2,
                "ACTION_EPOCH_CACHE_NOT_INVALIDATED");
            auto changed_roi=leaf; changed_roi["roi"]={0,0,70,70};
            closure::check(evaluate(changed_roi).outcome==contracts::RecognitionOutcome::Hit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==3,
                "ROI_CACHE_NOT_INVALIDATED");
            ++frame.identity.frame_id;
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            closure::check(evaluate(leaf).outcome==contracts::RecognitionOutcome::Hit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==4,
                "NEW_FRAME_CACHE_NOT_INVALIDATED");
            closure::check(evaluate(leaf,{0,0,30,30}).outcome==contracts::RecognitionOutcome::Error,
                "SHARED_LEAF_BYPASSED_NEW_SCOPE");
            auto masked=leaf; masked["mode"]="bright_mask";
            J masks=J::array(); for(unsigned i=0;i<16;++i) masks.push_back(masked);
            closure::check(evaluate(J{{"mode","all"},{"conditions",masks}}).outcome==contracts::RecognitionOutcome::Hit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)]==5,
                "MASKED_LEAF_NOT_SHARED");
            auto missing=leaf; missing["image"]="missing";
            const auto prior = totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)];
            auto unrelated = leaf; unrelated["roi"] = {0,0,65,65};
            const J absent{{"mode","not"},{"conditions",J::array({leaf})}};
            const auto shorted = evaluate(J{{"mode","all"},{"conditions",J::array({absent,unrelated})}});
            closure::check(shorted.outcome == contracts::RecognitionOutcome::NoHit &&
                totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::Matches)] == prior &&
                shorted.evidence.at("evidence").at("conditions").size() == 1,
                "FAILED_CONJUNCTION_EVALUATED_UNRELATED_IMAGE");
            closure::check(evaluate(J{{"mode","all"},{"conditions",J::array({leaf,missing})}}).outcome ==
                contracts::RecognitionOutcome::Error, "REACHED_CONJUNCTION_ERROR_HIDDEN");
            const J rejected{{"mode","all"},{"conditions",J::array({absent,missing})}};
            closure::check(evaluate(J{{"mode","not"},{"conditions",J::array({rejected})}}).outcome ==
                contracts::RecognitionOutcome::Error, "NEGATED_CONJUNCTION_BYPASSED_INPUT_QUALIFICATION");
            closure::check(evaluate(J{{"mode","any"},{"conditions",J::array({leaf,rejected})}}).outcome ==
                contracts::RecognitionOutcome::Error, "ALTERNATIVE_BYPASSED_NESTED_INPUT_QUALIFICATION");
            closure::check(evaluate(J{{"mode","any"},{"conditions",J::array({leaf,missing})}}).outcome==
                contracts::RecognitionOutcome::Error, "LEAF_ERROR_HIDDEN_BY_HIT");
            available.system_bytes = 9ULL<<20;
            ++frame.identity.frame_id;
            const auto low = evaluate(leaf);
            closure::check(low.outcome==contracts::RecognitionOutcome::Error &&
                low.error_code=="RECOGNITION_RESOURCE_PRESSURE" &&
                low.evidence.at("pressure_reason")=="SYSTEM_COMMIT_PRESSURE" &&
                admission->stats().active_matches==0, "LOW_COMMIT_CLASSIFICATION_FAILED");
            available.system_bytes = 1ULL<<30;
            ++frame.identity.frame_id;
            closure::check(evaluate(leaf).outcome==contracts::RecognitionOutcome::Hit,
                "FRESH_FRAME_AFTER_COMMIT_PRESSURE_FAILED");
            available.system_bytes = 159ULL<<20;
            ++frame.identity.frame_id;
            auto full = leaf; full["roi"] = {0,0,900,1600};
            closure::check(evaluate(full).outcome==contracts::RecognitionOutcome::Hit &&
                admission->stats().active_matches==0, "FULL_FRAME_AT_INCIDENT_HEADROOM_FAILED");
            const auto peak = recognition::estimate_match_workspace({900,1600},{48,49},3,false,false,false);
            closure::check(peak < (60ULL<<20), "MATCH_STRIP_WORKSPACE_REGRESSION");
            for (int channels : {1,3}) for (bool masked : {false,true}) {
                cv::Mat source(1600,900,CV_MAKETYPE(CV_8U,channels)), mask;
                random.fill(source,cv::RNG::UNIFORM,0,255);
                auto probe = source(cv::Rect(112,319,48,49)).clone();
                for (auto pt : {cv::Point(0,320),cv::Point(852,1551)})
                    probe.copyTo(source(cv::Rect(pt,probe.size())));
                if (masked) {
                    mask = cv::Mat(probe.size(),CV_8U,cv::Scalar(255));
                    mask.row(0).setTo(0);
                }
                cv::Mat reference, scores;
                cv::matchTemplate(source,probe,reference,masked?cv::TM_CCORR_NORMED:cv::TM_CCOEFF_NORMED,mask);
                std::atomic<bool> stop{false};
                recognition::match_strips(source,probe,scores,stop,mask);
                closure::check(scores.size()==reference.size() && cv::checkRange(scores) &&
                    cv::norm(scores,reference,cv::NORM_INF)<1e-4 &&
                    scores.at<float>(319,112)>.9999 && scores.at<float>(320,0)>.9999 &&
                    scores.at<float>(1551,852)>.9999, "MATCH_STRIP_SEAM_OR_MASK_CHANGED");
            }
            std::cout << "strip workspace bytes=" << peak << " at 159 MiB headroom" << std::endl;
            service.cancel();
            closure::check(evaluate(leaf).outcome==contracts::RecognitionOutcome::Error, "CANCELLED_CACHE_RETURNED_HIT");
            std::cout << "PASS production leaf plan: 16 duplicate parallel leaves -> one match, cross-stage sharing, ROI/frame/epoch invalidation, Error and cancellation\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--pressure-contract") {
            using namespace recognition;
            std::atomic<bool> cancelled{false};
            MatchBudget::Headroom headroom{true,true,1024ULL*1024*1024,1024ULL*1024*1024};
            auto budget = std::make_shared<MatchBudget>(128ULL*1024*1024,[&]{return headroom;});
            {
                auto ticket = budget->acquire(4*1024*1024,cancelled);
                if (budget->stats().estimated_workspace_bytes != 4*1024*1024)
                    throw std::runtime_error("PRESSURE_TICKET_NOT_ACCOUNTED");
            }
            if (budget->stats().estimated_workspace_bytes || budget->stats().active_matches)
                throw std::runtime_error("PRESSURE_TICKET_NOT_RELEASED");
            for (unsigned mode=0; mode<3; ++mode) {
                headroom={true,true,1024ULL*1024*1024,1024ULL*1024*1024};
                if (mode==0) headroom.system_bytes=1;
                if (mode==1) headroom.process_bytes=1;
                if (mode==2) headroom.system_known=false;
                unsigned decoded{};
                auto cache=std::make_shared<DecodedAssetCache>(8*1024*1024,budget);
                bool rejected{};
                try { (void)cache->load("image",[&]{++decoded;return cv::Mat(32,32,CV_8UC3);},&cancelled); }
                catch(const ResourcePressure &) { rejected=true; }
                if(!rejected || decoded || budget->stats().active_matches)
                    throw std::runtime_error("PRESSURE_ADMISSION_AFTER_DECODE");
            }
            cancelled=true;
            bool cancelled_rejected{};
            try { (void)budget->acquire(1,cancelled); }
            catch(const std::exception &e) {cancelled_rejected=std::string(e.what())=="RECOGNITION_CANCELLED";}
            if(!cancelled_rejected) throw std::runtime_error("PRESSURE_CANCEL_IGNORED");
            std::cout << "PASS actual decode admission: system/process/unknown pressure before allocation; exact ticket release and cancellation\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--builtin-resource-closure") {
            using namespace closure;
            C graph("builtin-closure");
            graph.observe("Entry", C::any({J{{"mode","fast_forward_off"}},J{{"mode","target_marker"}},
                J{{"mode","next_low_confidence"}},J{{"mode","movement_stopped"}},
                J{{"mode","combat_resource_error"}}}),{"Terminal"});
            const auto compiled=graph.finish();
            for (const auto *image : {"fastforward_off","combatTarget","next","dungFlag","mapFlag"})
                if (std::find(compiled.images.begin(),compiled.images.end(),std::string(image)+".png")==compiled.images.end())
                    throw std::runtime_error(std::string("BUILTIN_IMAGE_MISSING:")+image);
            const auto manifest=read("packs/wvd/manifest.json");
            recognition::Bundle bundle{std::filesystem::absolute("packs/wvd"),"no-model-fixture",{}};
            for(const auto &file:manifest.at("files")) bundle.files.push_back({file.at("path"),file.at("sha256")});
            C ocr_graph("implicit-ocr-closure");
            ocr_graph.observe("Entry",J{{"mode","combat_resource_error"}},{"Terminal"});
            const auto ocr_compiled=ocr_graph.finish();
            bool missing=false;
            try { (void)games::tasks::publish_native(ocr_compiled,bundle,std::filesystem::absolute(".local")/
                ("implicit-model-reject-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())),J::object(),J::object()); }
            catch(const std::exception &error) {
                missing=std::string(error.what()).starts_with("NATIVE_OCR_MODEL_MISSING_OR_UNLOCKED:");
                if(!missing) std::cerr << "publication rejection=" << error.what() << '\n';
            }
            if(!missing) throw std::runtime_error("IMPLICIT_OCR_MODEL_NOT_ENFORCED");
            std::cout << "PASS builtin closure: runtime recipes included, implicit OCR missing model rejected before publication\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--healing-effect-contract") {
            using namespace closure;
            const auto graph=games::supply::recover_in_dungeon();
            graph.validate();
            check(!graph.nodes.contains("Requested") &&
                graph.nodes.at("Begin").at("operation_args").dump().find("healing_required")!=std::string::npos,
                "HEAL_ADMISSION_NOT_CONSOLIDATED");
            check(graph.nodes.at("Begin").at("next").front() == "Open0" &&
                graph.nodes.at("Open0").at("post_delay") == 100 &&
                graph.nodes.at("Open0").at("operation_args").at("postcondition").dump().find("\"phase\":\"post\"") == std::string::npos,
                "HEAL_OPEN_STILL_SLEEPS_OR_ACCEPTS_UNCHANGED_DUNGEON");
            for (const auto *phase : {"dungeon","panel","context","post"}) {
                const auto page=games::vision::classify_supply_page([](const J &probe) {
                    return probe.value("image","")=="recover";
                });
                const bool hit=games::vision::supply_phase_matches(page,phase);
                check(hit==(std::string(phase)!="dungeon"),"SUPPLY_PHASE_DISPATCH_CHANGED");
            }
            const auto &handoff=graph.nodes.at("Recovered");
            if(handoff.value("action","")=="Custom" && handoff.dump().find("healing_completed")!=std::string::npos)
                throw std::runtime_error("HEAL_PAGE_HANDOFF_CLEARS_DEMAND");
            check(handoff.dump().find("healing_attempt_finished") != std::string::npos,
                "HEAL_BEST_EFFORT_EXIT_MISSING");
            auto profile=storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL",J::object()}}).values;
            profile["RECOVER_WHEN_BEGINNING"]=true;
            healing_close_contract(profile);
            Driver driver(graph,profile);
            driver.ports.business.enter_dungeon();
            driver.ports.images={"recover"};
            driver.ports.after_input=[&](const auto &){driver.ports.images={"dungFlag"};};
            driver.until([&]{return driver.terminal();},4s);
            const auto before=driver.ports.business.summary();
            check(driver.ports.commands.size()==1 && driver.last.state==runtime::TickState::Completed &&
                !before.at("healing_required").get<bool>() && before.at("healing_attempt_finished").get<bool>() &&
                before.at("healing_effect_status") == "not_verified", "HEAL_NO_OP_FALSE_EFFECT_OR_BLOCKING:commands=" +
                std::to_string(driver.ports.commands.size()) + ":code=" + driver.last.code + ":finished=" +
                before.at("healing_attempt_finished").dump() + ":required=" + before.at("healing_required").dump());
            check(!driver.ports.business.confirm_event(driver.ports.business.confirmation_id("heal.attempt.closed", "healing_attempt_finished"),
                "healing_attempt_finished", 1, 898), "HEAL_ATTEMPT_REPLAY_NOT_IDEMPOTENT");
            Driver opening(graph, profile);
            opening.ports.business.enter_dungeon();
            opening.ports.images = {"dungFlag"};
            opening.ports.after_input = [&](const auto &) {
                if (opening.ports.commands.size() == 2) opening.ports.images = {"recover"};
                if (opening.ports.commands.size() == 3) opening.ports.images = {"dungFlag"};
            };
            opening.finish();
            check(opening.last.state == runtime::TickState::Completed &&
                opening.ports.commands.size() == 3 &&
                opening.ports.commands[0].x == opening.ports.commands[1].x &&
                opening.ports.commands[0].y == opening.ports.commands[1].y &&
                opening.ports.business.summary().at("healing_attempt_finished").get<bool>(),
                "HEAL_OPEN_MISSED_CLICK_NOT_RETRIED_ON_SAME_CHARACTER");
            driver.ports.business.enter_dungeon();
            driver.ports.business.confirm_event("heal-next-request", "healing_requested", 1, 899);
            bool forged_completed{};
            try { driver.ports.business.confirm_event("heal-forged", "healing_completed", 1, 900); }
            catch(const std::exception &e) { forged_completed=std::string(e.what())=="HEALING_EFFECT_PROOF_REQUIRED"; }
            if(!forged_completed || !driver.ports.business.summary().at("healing_required").get<bool>())
                throw std::runtime_error("HEAL_GENERIC_COMPLETION_BYPASS");
            bool unsent_rejected{};
            try { driver.ports.business.confirm_event("heal-unsent-close", "healing_attempt_finished", 1, 901); }
            catch(const std::exception &e) { unsent_rejected=std::string(e.what())=="HEALING_ATTEMPT_NOT_CONFIRMED"; }
            check(unsent_rejected, "HEAL_UNSENT_ATTEMPT_ACCEPTED");
            driver.ports.business.enter_dungeon();
            driver.ports.business.confirm_event("heal-unknown-request", "healing_requested", 1, 903);
            driver.ports.business.healing_input_submitted(true);
            check(driver.ports.business.confirm_event("heal-unknown-close", "healing_attempt_finished", 1, 904),
                "HEAL_UNKNOWN_ATTEMPT_BLOCKS_NAVIGATION");
            const auto uncertain = driver.ports.business.summary();
            check(!uncertain.at("healing_required").get<bool>() && uncertain.at("healing_delivery_unknown").get<bool>() &&
                uncertain.at("healing_effect_status") == "not_verified", "HEAL_UNKNOWN_DELIVERY_WASHED_AWAY");
            std::cout << "PASS legacy best-effort heal: attempt continues without false effect, replay stable, unknown delivery retained, unsent rejected\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--inn-exit-contract") {
            using namespace closure;
            const auto inn = games::supply::rest_at_inn(false, true);
            check(inn.nodes.at("Leave").at("next") == nlohmann::json({"BackFromStayZh", "BackFromStay",
                "AtCity", "ContinueStory", "ContinueSupply", "CloseCharacter"}), "INN_NORMAL_EXIT_NOT_FIRST");
            const auto paid = [](Ports &ports) {
                ports.business.confirm_event("inn.prepare", "inn_payment_prepared", 1, 1);
                ports.business.inn_payment_submitted(false);
            };
            for (const bool notice : {false, true}) {
                Driver d(games::supply::rest_at_inn(false, true));
                paid(d.ports);
                if (notice) { d.ports.scene("black"); d.ports.images.insert("chest_reward_advance"); }
                else d.ports.scene("stayed");
                d.ports.after_input = [&](const auto &path) {
                    if (path.find("ContinueSupply") != std::string::npos) d.ports.scene("stayed");
                    else if (path.find("BackFromStay") != std::string::npos) d.ports.scene("black");
                    else throw std::runtime_error("INN_EXIT_UNEXPECTED_INPUT:" + path);
                };
                d.finish();
                check(d.last.state == runtime::TickState::Completed && d.ports.commands.size() == (notice ? 2 : 1) &&
                    d.ports.commands.back().kind == contracts::ActionKind::ClickKey && d.ports.commands.back().key == 4 &&
                    !d.executor.has_unresolved_input() && d.ports.business.summary().at("inn_rest_completed") == true,
                    "INN_EXIT_REQUIRES_OPTIONAL_NOTICE_OR_CITY");
            }
            auto task = games::supply::rest_at_inn(false, true);
            task.nodes.at("Leave")["timeout"] = 20;
            Driver d(games::recovery::with_boot_recovery(task, true));
            paid(d.ports);
            d.ports.business.confirm_event("inn.paid", "inn_rest_completed", 1, 2);
            d.ports.scene("black"); d.ports.ready = true;
            bool fault{};
            int recoveries{};
            const auto started = std::chrono::steady_clock::now();
            d.ports.before_capture = [&] {
                if (!fault && d.executor.current_step_id() == "Task_Leave" &&
                    std::chrono::steady_clock::now() - started > 30ms) {
                    fault = true;
                    throw contracts::ObservationUnavailable({contracts::ReadFaultKind::TransportUnavailable,
                        contracts::ReadFaultStage::Capture, "ADB_OFFLINE", "test.inn.capture", {}, {}});
                }
            };
            d.ports.observation_recovery = [&](bool) {
                check(++recoveries == 1, "INN_RESTART_LOOP");
                ++d.ports.generation;
                d.ports.business.enter_segment(contracts::SegmentBoundary::LifecycleRecovery, d.ports.generation, 0);
                d.ports.scene("city");
                return contracts::ObservationRecovery{{}, true, true};
            };
            d.finish();
            check(fault && recoveries == 1 && d.last.state == runtime::TickState::Completed && d.ports.inputs.empty() &&
                !d.executor.has_unresolved_input(), "INN_EXPIRED_NODE_REJECTS_RECOVERED_CITY:" + d.last.code);
            std::cout << "PASS optional notice/no notice, BACK exit without city wait, recovered city after expired inn node without restart/replay\n";
            return 0;
        }
        if (argc >= 4 && (std::string(argv[1]) == "--combat-phase-frames" ||
            std::string(argv[1]) == "--revival-cancel-revoked")) {
            using namespace closure;
            const auto root = std::filesystem::absolute(argv[2]);
            const auto lease = platform::BundleLease::open_publication(root);
            const auto identity = J::parse(lease->bytes("program/identity.json"));
            recognition::Bundle bundle{root, lease->revision(), {}};
            bundle.lease = lease;
            for (const auto &[path, hash] : lease->manifest()) bundle.files.push_back({path, hash});
            bundle.snapshot_parent = std::filesystem::temp_directory_path() / ("wvd-combat-phase-" + platform::unique_id());
            recognition::Service service(bundle, games::vision::native_handlers(identity.at("aliases"), "zh-Hant",
                games::recovery::DialoguePolicy::Default, false));
            if (std::string(argv[1]) == "--revival-cancel-revoked") {
                const auto pixels = cv::imread(argv[3]);
                check(pixels.size() == cv::Size(900,1600), "RESCUE_INCIDENT_FRAME_INVALID");
                contracts::FrameEnvelope frame;
                frame.identity.device_id = "recorded"; frame.identity.game_id = "wvd";
                frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
                frame.identity.generation = 1; frame.identity.frame_id = 1;
                frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total()*pixels.elemSize());
                const auto rejected = service.evaluate(frame, frame.identity, {"revoked", "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", J{{"mode", "hp_overlay"}}}});
                check(rejected.outcome == contracts::RecognitionOutcome::Error && !rejected.box.has_value(),
                    "REVOKED_RESCUE_CANCEL_STILL_AUTHORIZED");
                for (const auto &flow : {games::recovery::wait_boot_ready(true), games::supply::recover_in_dungeon()}) {
                    flow.validate();
                    check(flow.nodes.dump().find("CloseHpOverlay") == std::string::npos &&
                        flow.nodes.dump().find("hp_overlay") == std::string::npos, "REVOKED_RESCUE_CANCEL_IN_GRAPH");
                }
                const auto rescue = games::recovery::dismiss_party_death();
                const auto &command = rescue.nodes.at("Dismiss").at("operation_args").at("command");
                check(command.at("x") == 450 && command.at("y") == 800, "RESCUE_CENTER_CLICK_CHANGED");
                std::cout << "PASS revoked recognizer rejects incident frame; no cancel in boot/supply; existing rescue center retained\n";
                return 0;
            }
            const J active{{"mode", "combat_active"}};
            Ports business;
            const auto popups = C::any(games::vision::combat_popup_probes());
            const auto ended = C::all({C::absent(active), C::any(games::vision::combat_end_probes())});
            const auto clear = C::all({active, C::absent(popups)});
            const auto errors = C::any({C::image("notenoughsp"), C::image("notenoughmp")});
            const std::map<std::string, J> references{
                {"ended", ended}, {"clear", clear},
                {"menu", C::all({clear, J{{"mode", "template"}, {"image", "flee"}, {"threshold", .8}, {"roi", {660,1080,240,220}}}})},
                {"finished", C::all({C::any({clear, ended}), C::absent(errors), C::absent(popups)})},
                {"dungeon", C::all({C::absent(active), C::image("dungFlag")})},
                {"chest", C::all({C::absent(active), games::vision::chest_page_condition()})},
                {"revival", C::all({C::absent(active), C::image("RiseAgain")})},
                {"detail_handoff", C::any({ended, C::all({active, C::any({C::image("combat_skill_detail"),
                    C::absent(J{{"mode", "prepared_actor"}}), errors})})})},
                {"target_handoff", C::any({C::all({active, J{{"mode", "prepared_actor"}}, C::image("combat_skill_detail")}),
                    C::all({C::any({clear, ended}), C::absent(errors), C::absent(popups)}), errors})}};
            std::uint64_t frame_id{};
            for (int i = 3; i < argc; ++i) {
                const auto pixels = cv::imread(argv[i]);
                check(pixels.size() == cv::Size(900,1600), "COMBAT_PHASE_FRAME_INVALID");
                for (const auto &[phase, reference] : references) {
                    contracts::FrameEnvelope frame;
                    frame.identity.device_id = "recorded"; frame.identity.game_id = "wvd";
                    frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
                    frame.identity.generation = 1; frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
                    frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total()*pixels.elemSize());
                    const auto observe = [&](const J &condition, platform::timing::Totals &totals) {
                        frame.identity.frame_id = ++frame_id;
                        frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                        platform::timing::Bind bind(&totals);
                        return service.evaluate(frame, frame.identity, {"phase", "1", {0,0,900,1600},
                            recognition::CustomParameters{"WvdVision", condition}}, &business.business);
                    };
                    platform::timing::Totals old_cost, new_cost;
                    const auto old = observe(reference, old_cost);
                    const auto result = observe(games::vision::combat_phase(phase.c_str()), new_cost);
                    check(old.outcome != contracts::RecognitionOutcome::Error && result.outcome == old.outcome,
                        "COMBAT_PHASE_SEMANTICS_CHANGED:" + phase + ":" + old.error_code + ":" + result.error_code);
                    check(result.outcome != contracts::RecognitionOutcome::Hit || !result.action_eligible || old.action_eligible,
                        "COMBAT_PHASE_AUTHORITY_RAISED:" + phase);
                    const auto index = static_cast<std::size_t>(platform::timing::Counter::Matches);
                    const auto before = old_cost.sample().counts[index], after = new_cost.sample().counts[index];
                    check(after <= before, "COMBAT_PHASE_MATCH_COST_INCREASED:" + phase);
                    if (i == 3 && phase == "ended") {
                        platform::timing::Totals ignored;
                        const auto missing = observe(C::all({active, C::image("missing-required-phase-fixture")}), ignored);
                        check(missing.outcome == contracts::RecognitionOutcome::Error, "GENERIC_ALL_ERROR_HIDDEN");
                        const auto invalid = observe(games::vision::combat_phase("invalid"), ignored);
                        check(invalid.outcome == contracts::RecognitionOutcome::Error, "INVALID_COMBAT_PHASE_ACCEPTED");
                    }
                    std::cout << J{{"frame", i-3}, {"phase", phase}, {"outcome", int(result.outcome)},
                        {"old_matches", before}, {"new_matches", after}, {"evidence", result.evidence}}.dump() << '\n';
                }
            }
            C phase_graph("test.combat.phase");
            phase_graph.route("Entry", {"Check"});
            phase_graph.observe("Check", games::vision::combat_phase("finished"), {"Terminal"});
            auto phase_flow = phase_graph.finish();
            games::tasks::localize_task_assets(phase_flow, read("resources/authoring/semantic-assets.json"), "zh-Hant");
            auto no_models = bundle;
            std::erase_if(no_models.files, [](const auto &file) { return file.relative_path.ends_with(".onnx"); });
            const auto destination = std::filesystem::temp_directory_path() / ("wvd-phase-missing-model-" + platform::unique_id());
            bool rejected{};
            try { games::tasks::publish_native(phase_flow, no_models, destination, identity.at("aliases"), J::object()); }
            catch (const std::exception &error) {
                rejected = std::string(error.what()).starts_with("NATIVE_OCR_MODEL_MISSING_OR_UNLOCKED:");
                check(rejected, "PHASE_MODEL_REJECT_WRONG_REASON:" + std::string(error.what()));
            }
            check(rejected && !std::filesystem::exists(destination), "PHASE_UNREACHABLE_OCR_MODEL_NOT_REQUIRED");
            std::cout << "PASS generic all errors, invalid phase, implicit OCR publication closure\n";
            return 0;
        }
        if (argc == 5 && std::string(argv[1]) == "--inn-exit-frames") {
            using namespace closure;
            const auto root = std::filesystem::absolute(argv[2]);
            const auto lease = platform::BundleLease::open_publication(root);
            const auto identity = J::parse(lease->bytes("program/identity.json"));
            recognition::Bundle bundle{root, lease->revision(), {}};
            bundle.lease = lease;
            for (const auto &[path, hash] : lease->manifest()) bundle.files.push_back({path, hash});
            bundle.snapshot_parent = std::filesystem::temp_directory_path() / ("wvd-inn-exit-" + platform::unique_id());
            recognition::Service service(bundle, games::vision::native_handlers(identity.at("aliases"), "zh-Hant",
                games::recovery::DialoguePolicy::Default, false));
            const auto inn = games::supply::rest_at_inn(false, true);
            const auto boot = games::recovery::wait_boot_ready(true);
            for (int i = 3; i <= 4; ++i) {
                const auto pixels = cv::imread(argv[i]);
                check(pixels.size() == cv::Size(900,1600), "INN_EXIT_FRAME_INVALID");
                contracts::FrameEnvelope frame;
                frame.identity.device_id = "recorded"; frame.identity.game_id = "wvd";
                frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
                frame.identity.generation = 1; frame.identity.frame_id = i;
                frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total()*pixels.elemSize());
                const auto observe = [&](const std::string &id, const J &condition) {
                    const auto result = service.evaluate(frame, frame.identity, {id, "1", {0,0,900,1600},
                        recognition::CustomParameters{"WvdVision", condition}});
                    std::cout << J{{"frame", i == 3 ? "notice" : "city"}, {"probe", id},
                        {"outcome", int(result.outcome)}, {"error", result.error_code}, {"evidence", result.evidence}}.dump() << '\n';
                    check(result.outcome != contracts::RecognitionOutcome::Error, "INN_EXIT_PROBE_ERROR:" + id + ":" + result.error_code);
                    return result;
                };
                for (const auto *id : {"AtCity", "ContinueSupply", "ContinueStory", "Rested"}) {
                    const auto observed = observe(id, inn.nodes.at(id).at("observation_args"));
                    if (std::string(id) == "ContinueSupply")
                        check(observed.outcome == (i == 3 ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit),
                            "NOTICE_OPTIONAL_DISPATCH_INVALID");
                }
                const auto notice = observe("notice-target", games::vision::notice_advance_arrow());
                check(notice.outcome == (i == 3 ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit),
                    "NOTICE_ARROW_SCOPE_INVALID");
                const auto boot_notice = observe("boot-notice", boot.nodes.at("ContinueNotice").at("observation_args"));
                check(boot_notice.outcome == (i == 3 ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit),
                    "BOOT_NOTICE_DISPATCH_INVALID");
                observe("boot-ready", {{"mode", "boot_ready"}});
                observe("blocking", {{"mode", "blocking_screen"}});
                const auto ready = observe("boot-ready-guarded", boot.nodes.at("Ready").at("observation_args"));
                check(ready.outcome == (i == 3 ? contracts::RecognitionOutcome::NoHit : contracts::RecognitionOutcome::Hit),
                    "CITY_READY_DISPATCH_INVALID");
            }
            return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--condition-depth-frame") {
            using namespace closure;
            using O = contracts::RecognitionOutcome;
            const auto root = std::filesystem::absolute(argv[2]);
            const auto lease = platform::BundleLease::open_publication(root);
            const auto identity = J::parse(lease->bytes("program/identity.json"));
            const auto program = J::parse(lease->bytes("program/flow.json"));
            recognition::Bundle bundle{root, lease->revision(), {}};
            bundle.lease = lease;
            for (const auto &[path, hash] : lease->manifest()) bundle.files.push_back({path, hash});
            bundle.snapshot_parent = std::filesystem::temp_directory_path() / ("wvd-condition-depth-" + platform::unique_id());
            recognition::Service service(bundle, games::vision::native_handlers(identity.at("aliases"), "zh-Hant",
                games::recovery::DialoguePolicy::Default, false));
            const auto pixels = cv::imread(argv[3]);
            check(pixels.size() == cv::Size(900,1600), "CONDITION_FRAME_INVALID");
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded"; frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
            frame.identity.generation = frame.identity.frame_id = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total()*pixels.elemSize());
            const auto evaluate = [&](const J &condition, const std::string &id) {
                return service.evaluate(frame, frame.identity, {id, "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", condition}});
            };
            const auto &original = program.at("definitions").at("Task_FirstDungeon_Box_SharedStep1_Entry")
                .at("steps").at("Task_FirstDungeon_Box_SharedStep1_Author_choose@await").at("data")
                .at("condition").at("parameters");
            const auto result = evaluate(original, "recorded-choose-result");
            check(result.outcome != O::Error, "RECORDED_CHOOSE_RESULT:" + result.error_code);
            J documents = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
            const auto choose = library.compile_step("chest-choose-character", J::object(), "zh-Hant");
            const auto &input = choose.nodes.at("Author_choose").at("operation_args");
            for (const auto *key : {"scene_recognition", "target_recognition", "postcondition"}) {
                const auto current = service.evaluate(frame, frame.identity, recognition::parse_request(input.at(key)));
                check(current.outcome != O::Error, std::string("COMPILED_CHOOSE_") + key + ":" + current.error_code);
            }
            const auto retry = service.evaluate(frame, frame.identity, recognition::parse_request(input.at("retry").at("ready")));
            check(retry.outcome != O::Error, "COMPILED_CHOOSE_RETRY:" + retry.error_code);
            auto boundary = J{{"mode", "revival_prompt"}};
            for (unsigned i = 0; i < 8; ++i) boundary = C::absent(std::move(boundary));
            const auto permitted = evaluate(boundary, "eight-condition-levels");
            check(permitted.outcome != O::Error, "LEGAL_CONDITION_RECIPE_DEPTH:" + permitted.error_code);
            const auto excessive = evaluate(C::absent(boundary), "nine-condition-levels");
            check(excessive.outcome == O::Error && excessive.error_code == "WVD_CONDITION_DEPTH",
                "CONDITION_STRUCTURE_LIMIT_LOST");
            const auto missing = evaluate(C::any({J{{"mode", "template"}, {"image", "missing-condition-asset"}}, original}), "missing-leaf");
            check(missing.outcome == O::Error && missing.error_code != "WVD_CONDITION_DEPTH", "CONDITION_ASSET_ERROR_HIDDEN");
            std::cout << "PASS recorded choose postcondition, eight-level builtin expansion, nine-level rejection, missing-asset error propagation\n";
            return 0;
        }
        if (argc == 6 && std::string(argv[1]) == "--reentry-frames") {
            using namespace closure;
            using O = contracts::RecognitionOutcome;
            const auto metadata = read((std::filesystem::path(argv[2]) / "manifest.json").string().c_str());
            recognition::Bundle bundle{platform::extended_path(argv[5]), metadata.at("revision"), {}};
            bundle.snapshot_parent = std::filesystem::temp_directory_path() / ("wvd-reentry-frames-" + platform::unique_id());
            for (const auto &row : metadata.at("files")) bundle.files.push_back({row.at("path"), row.at("sha256")});
            recognition::Service service(bundle, games::vision::native_handlers(metadata.value("aliases", J::object()), "zh-Hant"));
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded"; frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1; frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            for (int i = 3; i <= 4; ++i) {
                const auto pixels = cv::imread(argv[i]);
                check(pixels.size() == cv::Size(900,1600), "REENTRY_FRAME_INVALID");
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total()*pixels.elemSize());
                const auto combat = service.evaluate(frame, frame.identity, {"battle", "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", {{"mode", "combat_active"}}}});
                const auto reward = service.evaluate(frame, frame.identity, {"reward", "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", {{"mode", "template"}, {"image", "chest_reward_advance"},
                        {"roi", {730,1330,170,270}}, {"threshold", .8}}}});
                const auto target_end = service.evaluate(frame, frame.identity, {"target-end", "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", {{"mode", "target_chest_end"}}}});
                check(combat.outcome == (i == 4 ? O::Hit : O::NoHit), "REAL_REENTRY_BATTLE:" + combat.error_code + ":" + combat.evidence.dump());
                check(reward.outcome == (i == 3 ? O::Hit : O::NoHit), "REAL_REENTRY_REWARD:" + reward.error_code);
                check(target_end.outcome == (i == 3 ? O::Hit : O::NoHit), "REAL_TARGET_CHEST_END:" + target_end.error_code);
                std::cout << (i == 3 ? "reward:Hit,battle:NoHit" : "reward:NoHit,battle:Hit") << '\n';
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--reentry-closure") {
            using namespace closure;
            J docs = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json")) docs[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(docs, read("resources/authoring/semantic-assets.json"));
            const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            profile["STRATEGY"] = J::array({{{"group_name", "reentry"}, {"skill_settings", J::array({{
                {"role_var", "0 面具"}, {"skill_var", "左上技能"}, {"skill_lvl", 1},
                {"target_var", "左上角色"}, {"freq_var", "重复"}}})}}});
            profile["DEFAULT_OVERALL_STRATEGY"] = "reentry";
            Driver popup(games::combat::take_turn(profile, {}));
            popup.ports.scene("popup");
            popup.ports.after_input = [&](const auto &) { popup.ports.scene("ended"); };
            popup.finish();
            check(popup.last.state == runtime::TickState::Completed && popup.ports.commands.size() == 1 &&
                popup.ports.commands.front().key == 4, "REENTRY_DETAIL_NOT_CANCELLED_WITHOUT_CAST_OR_AUTO");

            const auto disarm = library.compile_step("chest-disarm", J::object(), "zh-Hant");
            const auto reward = library.resource_condition("chest.reward.page", "zh-Hant", authoring::ResourceUse::Observation);
            C parent("reentry.chest");
            const auto child = parent.define_child("Disarm", disarm);
            parent.route("Entry", {"First"}); parent.call_child("First", child, {"Second"});
            parent.call_child("Second", child, {"Terminal"});
            Driver transitioned(parent.finish());
            transitioned.ports.images = {"chestOpening"};
            transitioned.ports.after_input = [&](const auto &) {
                transitioned.ports.images.clear();
                transitioned.ports.conditions.clear();
                transitioned.ports.conditions[reward.dump()] = true;
            };
            transitioned.finish();
            check(transitioned.last.state == runtime::TickState::Completed && transitioned.ports.commands.size() == 1,
                "DISARM_CALLED_AGAIN_ON_REWARD_PAGE");
            Driver already_advanced(disarm);
            already_advanced.ports.conditions[reward.dump()] = true;
            already_advanced.finish();
            check(already_advanced.last.state == runtime::TickState::Completed && already_advanced.ports.inputs.empty(),
                "REWARD_ENTRY_DID_NOT_RETURN_WITHOUT_INPUT");
            std::cout << "PASS skill-detail cancel and disarm-to-reward reentry without Auto or duplicate disarm\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--target-chest-completion") {
            using namespace closure;
            {
                C deep("linear-validation");
                deep.route("Entry", {"Step0"});
                for (int i = 0; i < 2000; ++i)
                    deep.route("Step" + std::to_string(i), {i == 1999 ? "Terminal" : "Step" + std::to_string(i + 1)});
                const auto linear = deep.finish();
                games::tasks::compile_native_program(linear, J::object(), "linear-validation").validate();
            }
            J docs = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json")) docs[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(docs, read("resources/authoring/semantic-assets.json"));
            const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            profile["STRATEGY"] = J::array({{{"group_name", "target-end"}, {"skill_settings", J::array({{
                {"role_var", "0 面具"}, {"skill_var", "左上技能"}, {"skill_lvl", 1},
                {"target_var", "左上角色"}, {"freq_var", "重复"}}})}}});
            profile["DEFAULT_OVERALL_STRATEGY"] = "target-end";
            const games::WvdQuestCatalog quests(read("packs/wvd/parameters/legacy-quests.json"));
            auto graph = games::tasks::traverse_dungeon(games::tasks::giant_bounty_plan(quests.at("GiantBounty")), profile, {});
            check(graph.nodes.at("Entry").at("next").front() == "EnteredDungeon" &&
                graph.nodes.at("SelectPoint").at("next").front() == "NavigationReady",
                "DUNGEON_ENTRY_STILL_SCANS_UNRELATED_BRANCHES_FIRST");
            auto transitioning_graph = graph;
            transitioning_graph.entry = "AfterTargetBattle0";
            Driver transitioning(transitioning_graph, profile);
            transitioning.ports.business.enter_dungeon();
            transitioning.ports.business.confirm_event("transition-target", "target_encounter_started", 1, 1, 0);
            transitioning.ports.business.observe_combat();
            transitioning.ports.business.confirm_event("transition-result", "target_encounter_result", 1, 2, 0);
            const auto transition_at = std::chrono::steady_clock::now();
            transitioning.until([&] { return transitioning.ports.business.summary().at("task_step") == 1; }, 4s);
            check(transitioning.ports.inputs.empty() &&
                std::chrono::steady_clock::now() - transition_at < 1s &&
                transitioning.ports.business.summary().at("combats") == 1,
                "SETTLED_TARGET_WAITS_FOR_ANOTHER_PAGE_OR_INPUT");
            {
                auto configured_docs = docs;
                auto &hook = configured_docs.at("after-target-battle");
                hook["nodes"].push_back({{"id", "ConfiguredWait"}, {"type", "wait"},
                    {"name", "Configured wait"}, {"parameters", {{"duration_ms", 250}}}});
                hook["layout"]["nodes"].push_back({{"node_id", "ConfiguredWait"}, {"x", 150}, {"y", 180}});
                hook["edges"][0]["to"] = "ConfiguredWait";
                hook["edges"].push_back({{"id", "after-wait"}, {"from", "ConfiguredWait"},
                    {"to", "Done"}, {"outcome", "success"}, {"order", 0}});
                const games::tasks::PublicFlowLibrary configured(configured_docs, read("resources/authoring/semantic-assets.json"));
                const games::tasks::PublicStepScope configured_steps([&](const auto &id, const auto &args) {
                    return configured.compile_step(id, args, "zh-Hant");
                });
                auto waiting_graph = games::tasks::traverse_dungeon(
                    games::tasks::giant_bounty_plan(quests.at("GiantBounty")), profile, {});
                waiting_graph.entry = "AfterTargetBattle0";
                Driver waiting(waiting_graph, profile);
                waiting.ports.business.enter_dungeon();
                waiting.ports.business.confirm_event("wait-target", "target_encounter_started", 1, 1, 0);
                waiting.ports.business.observe_combat();
                waiting.ports.business.confirm_event("wait-result", "target_encounter_result", 1, 2, 0);
                const auto started = std::chrono::steady_clock::now();
                waiting.until([&] { return waiting.ports.business.summary().at("task_step") == 1; }, 2s);
                check(waiting.ports.inputs.empty() && std::chrono::steady_clock::now() - started >= 250ms &&
                    std::chrono::steady_clock::now() - started < 1s, "AUTHORED_WAIT_IGNORED_OR_FIXED_BATTLE_DELAY");
            }
            graph.entry = "TargetDispatch0";
            Driver ended_at_chest(graph, profile);
            auto &state = ended_at_chest.ports.business;
            state.enter_dungeon();
            check(state.confirm_event("target.begin", "target_encounter_started", 1, 1, 0), "TARGET_BEGIN_FAILED");
            state.observe_combat();
            ended_at_chest.ports.images = {"chestFlag"};
            ended_at_chest.ports.conditions[J{{"mode", "target_chest_end"}}.dump()] = true;
            const auto before = std::chrono::steady_clock::now();
            ended_at_chest.until([&] { return state.summary().at("task_step") == 1; }, 5s);
            check(ended_at_chest.ports.inputs.empty() && std::chrono::steady_clock::now() - before < 1s &&
                state.summary().at("target_encounter").at("completion_reason") == "target_battle_ended_at_chest" &&
                state.summary().at("combats") == 1 && state.summary().at("chests") == 0 &&
                !state.summary().at("pending_combat").get<bool>(),
                "TARGET_CHEST_END_MUST_ADVANCE_POINT_WITHOUT_FAKE_DUNGEON_RETURN");
            state.observe_chest();
            state.observe_combat();
            check(state.summary().at("combat_sequence") == 2 && state.summary().at("chests") == 1 &&
                !state.summary().at("pending_chest").get<bool>() && state.summary().at("pending_combat").get<bool>(),
                "NEXT_BATTLE_MUST_NOT_INHERIT_ENDED_ENCOUNTER");
            state.resume_dungeon(); state.resume_dungeon();
            check(state.summary().at("combats") == 2 && state.summary().at("chests") == 1,
                "HANDOFF_COUNTS_MUST_NOT_REPEAT_ON_DUNGEON_RETURN");

            for (const bool via_chest : {false, true}) {
                Driver already_settled(graph, profile);
                auto &settled = already_settled.ports.business;
                settled.enter_dungeon();
                settled.confirm_event("target.begin", "target_encounter_started", 1, 1, 0);
                settled.observe_combat();
                if (via_chest) settled.observe_chest();
                else settled.resume_dungeon();
                already_settled.ports.images = {"chestFlag"};
                already_settled.ports.conditions[J{{"mode", "target_chest_end"}}.dump()] = true;
                already_settled.until([&] { return settled.summary().at("task_step") == 1; }, 5s);
                check(already_settled.ports.inputs.empty() && settled.summary().at("combats") == 1 &&
                    settled.summary().at("chests") == 0 &&
                    settled.summary().at("pending_chest").get<bool>() == via_chest &&
                    settled.summary().at("target_encounter").at("completion_reason") == "target_battle_ended_at_chest",
                    "SETTLED_TARGET_MUST_SURVIVE_DUNGEON_TO_CHEST_WITHOUT_DOUBLE_COUNT");
                settled.resume_dungeon(); settled.resume_dungeon();
                check(settled.summary().at("combats") == 1 && settled.summary().at("chests") == (via_chest ? 1 : 0),
                    "SETTLED_TARGET_RECEIPT_MUST_NOT_REPEAT_ENCOUNTER_COUNTS");
            }

            auto handoff_root = [](const games::tasks::CompiledWorkflow &child) {
                C root("handoff-check");
                J exits = J::object();
                for (const auto &port : child.handoffs) exits[port] = {"Terminal"};
                const auto definition = root.define_child("Child", child);
                root.route("Entry", {"Call"}); root.call_child("Call", definition, {"Terminal"}, exits);
                return root.finish();
            };
            for (const bool quick : {true, false}) {
                Driver resumed(handoff_root(games::chest::open_chest(4, quick, 1)), profile);
                resumed.ports.images = {"chest_reward_advance"};
                resumed.until([&] { return !resumed.ports.inputs.empty(); });
                resumed.ports.images = {"chestOpening"};
                resumed.until([&] { return resumed.ports.inputs.size() >= 2; }, 12s);
                check(resumed.ports.inputs.size() == 2 &&
                    resumed.ports.commands.back().x == 515 && resumed.ports.commands.back().y == 934 &&
                    resumed.ports.inputs.back() != resumed.ports.inputs.front(),
                    "REWARD_TO_DISARM_NOT_RECLASSIFIED:" + J(resumed.ports.inputs).dump());
            }
            Driver chest_to_battle(handoff_root(games::chest::open_chest(4, true, 1)), profile);
            chest_to_battle.ports.combat = true;
            chest_to_battle.finish();
            check(chest_to_battle.last.state == runtime::TickState::Completed &&
                chest_to_battle.ports.inputs.empty(), "CHEST_ENTRY_MUST_YIELD_TO_BATTLE_WITHOUT_OPENING_RESULT");
            Driver battle_to_reward(handoff_root(games::combat::fight_encounter(profile, {})), profile);
            battle_to_reward.ports.images = {"chest_reward_advance"};
            battle_to_reward.finish();
            check(battle_to_reward.last.state == runtime::TickState::Completed &&
                battle_to_reward.ports.inputs.empty(), "BATTLE_MUST_YIELD_TO_DIRECT_REWARD_WITHOUT_DUNGEON_FRAME");
            for (const std::string id : {"chest-choose-character", "chest-reward-continue", "combat-open-detail", "combat-select-target"}) {
                Driver advanced(handoff_root(library.compile_step(id, J::object(), "zh-Hant")), profile);
                advanced.ports.combat = true;
                advanced.finish();
                check(advanced.last.state == runtime::TickState::Completed && advanced.ports.inputs.empty(),
                    "ADVANCED_PUBLIC_ENTRY_MUST_NOT_CLICK_OLD_PAGE:" + id);
            }

            for (const std::string kind : {"no-target", "restart", "other-battle", "revived", "never-observed"}) {
                games::WvdRunState invalid(profile, {"invalid-target-" + kind, 1, std::make_shared<contracts::SteadyClock>()});
                invalid.enter_segment(contracts::SegmentBoundary::Initial, 1, 0); invalid.enter_dungeon();
                if (kind != "no-target") {
                    invalid.confirm_event("begin", "target_encounter_started", 1, 1, 0);
                    if (kind != "never-observed") invalid.observe_combat();
                    if (kind == "restart") invalid.restart_game();
                    else if (kind == "revived") invalid.resurrected();
                    else if (kind == "other-battle") { invalid.resume_dungeon(); invalid.observe_combat(); }
                }
                bool rejected = false;
                try { invalid.confirm_event("bad", "target_encounter_chest_result", 1, 2, 0); }
                catch (const std::runtime_error &e) { rejected = std::string(e.what()) == "TARGET_ENCOUNTER_RESULT_UNCONFIRMED"; }
                check(rejected && invalid.summary().at("task_step") == 0, "UNATTRIBUTED_CHEST_COUNTED_TARGET:" + kind);
            }
            auto returning = games::tasks::bounty_cycle(quests.at("GiantBounty"), profile, {}, library,
                docs.at("guild-open-bounty-page"), "zh-Hant");
            returning.entry = "ReturnForInspection";
            for (const std::string scene : {"combat", "chestFlag", "chest_reward_advance", "RiseAgain"}) {
                Driver interlude(returning, profile);
                interlude.ports.combat = scene == "combat";
                if (scene != "combat") interlude.ports.images = {scene};
                interlude.until([&] { return interlude.executor.current_step_id() == "RecoverReturn"; }, 2s);
                check(interlude.ports.inputs.empty(), "RETURN_ENTRY_MUST_HAND_OFF_LATE_ENCOUNTER_WITHOUT_INPUT:" + scene);
            }
            Driver no_route(games::navigation::auto_route("mark_auto"));
            no_route.ports.images = {"theRouteToTheDestinationCannotBeFound"};
            no_route.finish();
            check(no_route.last.state == runtime::TickState::Completed && no_route.ports.inputs.empty(),
                "KNOWN_NO_ROUTE_MUST_END_MARK_NAVIGATION_WITHOUT_MORE_INPUT");
            std::cout << "PASS battle/chest handoffs, direct reward, encounter identity/counts, authored wait and immediate settled-target boundary, no-route stop\n";
            return 0;
        }
        if (argc == 6 && std::string(argv[1]) == "--healing-frames") {
            using namespace wvd;
            using J = nlohmann::json;
            using O = contracts::RecognitionOutcome;
            const auto root = std::filesystem::absolute(argv[2]);
            const auto manifest_path = root / "manifest.json";
            std::ifstream manifest_input(manifest_path);
            const auto manifest = J::parse(manifest_input);
            // Use the actual frozen, manifest-only cache. The authoring pack
            // also has manifest.json, which is deliberately outside the lease.
            recognition::Bundle bundle{platform::extended_path(argv[5]), manifest.at("revision"), {}};
            for (const auto &member : manifest.at("files")) bundle.files.push_back({member.at("path"), member.at("sha256")});
            recognition::Service service(bundle, games::vision::native_handlers(manifest.value("aliases", J::object()), "zh-Hant"));
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-healing"; frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1; frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
            for (const auto &[file, kind, expected] : std::vector<std::tuple<std::string,std::string,O>>{
                {argv[3], "dungeon", O::Hit}, {argv[4], "panel", O::Hit},
                {argv[3], "panel", O::NoHit}, {argv[4], "dungeon", O::NoHit}}) {
                const auto image = cv::imread(file);
                closure::check(!image.empty() && image.cols == 900 && image.rows == 1600, "HEAL_FRAME_INVALID");
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(image.data,image.data+image.total()*image.elemSize());
                const recognition::Request request{"healing-frame","1",{0,0,900,1600},
                    recognition::CustomParameters{"WvdVision",{{"mode","supply_context"},{"phase",kind}}}};
                platform::timing::Totals totals; platform::timing::Bind timing(&totals);
                const auto started = std::chrono::steady_clock::now();
                const auto observed = service.evaluate(frame,frame.identity,request);
                closure::check(observed.outcome == expected, "HEAL_FRAME_RESULT:"+file+":"+kind+":"+observed.error_code+":"+observed.evidence.dump());
                std::cout << kind << ':' << (expected == O::Hit ? "Hit" : "NoHit") << ':' << observed.evidence.dump() << '\n';
                std::cout << "timing:" << platform::timing::report(totals.sample(),
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count()).dump() << '\n';
                if (kind == "dungeon") {
                    const auto moving = service.evaluate(frame,frame.identity,
                        {"healing-frame-moving","1",{0,0,900,1600},
                            recognition::CustomParameters{"WvdVision",J{{"mode","auto_route_moving"}}}});
                    closure::check(moving.outcome == expected,
                        "NAVIGATION_PANEL_EXCLUSION:" + file + ":" + moving.error_code + ":" + moving.evidence.dump());
                }
            }
            std::cout << "PASS real captured recovery panel and dungeon return; each rejects the other phase\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--combat-diagnostic-drive") {
            const auto *root = std::getenv("WVD_CLOSURE_ROOT");
            closure::check(root && *root, "WVD_CLOSURE_ROOT_REQUIRED");
            return combat_diagnostic_drive(std::filesystem::path(root) / "combat-drive");
        }
        if (argc == 3 && std::string(argv[1]) == "--combat-animation-wait") {
            using namespace closure;
            const auto profile = read(argv[2]).at("values");
            J documents = J::object();
            for (const auto &document : read("resources/authoring/public-flows.json"))
                documents[document.at("flow").at("id").get<std::string>()] = document;
            const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
            const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            Driver d(games::combat::take_turn(profile, {}), profile);
            d.ports.combat = true;
            d.ports.images = {"spellskill/CombatAutoDisable", "combat_speed_on_zh_hant"};
            d.until([&] { return d.executor.current_step_id() == "AnimationWait"; });
            const auto began = std::chrono::steady_clock::now();
            d.until([&] { return std::chrono::steady_clock::now() - began >= 1200ms; }, 2s);
            check(!d.terminal() && d.ports.inputs.empty() &&
                d.executor.progress_snapshot().at("wait_state") == "normal" &&
                !d.executor.progress_snapshot().at("continuous_exception").at("active").get<bool>(),
                "KNOWN_BATTLE_ANIMATION_MUST_NOT_ARM_UNKNOWN_RESTART");
            d.ports.scene("ended");
            d.finish();
            check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty(),
                "ANIMATION_END_MUST_RETURN_WITHOUT_AUTO");
            d.evidence("combat-animation-wait");
            auto bounded = games::combat::take_turn(profile, {});
            check(bounded.nodes.at("AnimationWait").at("timeout") == 60000 &&
                bounded.nodes.at("AnimationWait").at("operation_args").at("progress").at("parameters").at("mode") == "combat_progress",
                "ANIMATION_PROGRESS_MUST_USE_SEMANTIC_EVIDENCE_AND_ORIGINAL_DEADLINE");
            // Exercise the real configurable FlowExecutor deadline without a60s
            // sleep here; the Service contract separately verifies the real60s clock.
            bounded.nodes.at("AnimationWait")["timeout"] = 400;
            Driver stalled(bounded, profile);
            stalled.ports.combat = true;
            stalled.ports.images = {"spellskill/CombatAutoDisable", "combat_speed_on_zh_hant"};
            stalled.ports.semantic_leaf = [](const J &probe) -> std::optional<bool> {
                if (probe.value("mode", "") == "region_changed") return true; // cosmetic-only pixels
                if (probe.value("mode", "") == "combat_progress") return false;
                return std::nullopt;
            };
            stalled.finish();
            check(stalled.last.state == runtime::TickState::Failed &&
                stalled.last.code == "combat.auto_progress_timeout" && stalled.ports.inputs.empty(),
                "ANIMATION_STALL_MUST_REACH_EXISTING_RECOVERY_WITHOUT_INPUT");
            contracts::SessionResult failure;
            failure.end = contracts::SessionEnd::Failed;
            failure.reason = stalled.last.code;
            failure.quiescent = true;
            failure.unresolved_inputs = J::array();
            const auto before_policy = stalled.ports.business.summary();
            const auto policy = games::tasks::recovery_policy({"closure", "2", "game", "", false}, true);
            const auto plan = policy(failure, stalled.ports.business, 1);
            check(plan.has_value(), "COMBAT_STALL_MUST_REQUEST_EXISTING_GAME_RECOVERY");
            check(plan->operations == std::vector<devices::LifecycleOperation>{
                devices::LifecycleOperation::StopApplication, devices::LifecycleOperation::StartApplication},
                "COMBAT_STALL_MUST_NOT_RESTART_EMULATOR_OR_VPN");
            const auto after_policy = stalled.ports.business.summary();
            // summary() also reports live elapsed time; compare business facts,
            // not the wall clock that necessarily advances across these reads.
            for (const auto *field : {"pending_combat", "bounty_cycle", "bounty_report_pending",
                    "inn_payment_pending", "last_confirmation", "unit_index", "strategy"})
                check(after_policy.at(field) == before_policy.at(field),
                    "COMBAT_RECOVERY_MUST_PRESERVE_BUSINESS:" + std::string(field));
            stalled.evidence("combat-animation-stalled");
            Driver advancing(bounded, profile);
            advancing.ports.combat = true;
            advancing.ports.images = {"spellskill/CombatAutoDisable", "combat_speed_on_zh_hant"};
            advancing.ports.semantic_leaf = [](const J &probe) -> std::optional<bool> {
                if (probe.value("mode", "") == "combat_progress") return true;
                return std::nullopt;
            };
            advancing.until([&] { return advancing.executor.current_step_id() == "AnimationWait"; });
            const auto moving_since = std::chrono::steady_clock::now();
            advancing.until([&] { return std::chrono::steady_clock::now() - moving_since >= 1200ms; }, 2s);
            check(!advancing.terminal(), "REAL_TURN_PROGRESS_MUST_KEEP_NORMAL_WAIT_ALIVE");
            advancing.ports.scene("ended");
            advancing.finish();
            check(advancing.last.state == runtime::TickState::Completed && advancing.ports.inputs.empty(),
                "PROGRESS_WAIT_MUST_KEEP_BATTLE_END_EXIT");
            advancing.evidence("combat-animation-progress");
            Driver menu_returned(bounded, profile);
            menu_returned.ports.combat = true;
            menu_returned.ports.images = {"spellskill/CombatAutoDisable", "combat_speed_on_zh_hant"};
            menu_returned.until([&] { return menu_returned.executor.current_step_id() == "AnimationWait"; });
            menu_returned.ports.images.insert("flee");
            menu_returned.until([&] { return menu_returned.executor.current_step_id() == "Prepare"; });
            check(menu_returned.ports.inputs.empty(), "RETURNED_MENU_MUST_RESELECT_STRATEGY_WITHOUT_AUTO");
            menu_returned.ports.scene("ended");
            menu_returned.finish();
            check(menu_returned.last.state == runtime::TickState::Completed && menu_returned.ports.inputs.empty(),
                "RETURNED_MENU_MUST_KEEP_FRESH_BATTLE_END_EXIT");
            menu_returned.evidence("combat-animation-menu-returned");
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--menu-retry-closure") {
            using namespace closure;
            for (const bool ignore_first : {true, false}) {
                Driver d(games::navigation::leave_harken());
                d.ports.scene("harken");
                unsigned floor_taps{}, town_taps{};
                d.ports.after_input = [&](const std::string &path) {
                    if (path.find("Floor") != std::string::npos) {
                        if (++floor_taps == (ignore_first ? 2u : 1u)) d.ports.scene("outskirts");
                    } else if (path.find("Outskirts") != std::string::npos) {
                        if (++town_taps == (ignore_first ? 2u : 1u)) d.ports.scene("city");
                    } else throw std::runtime_error("HARKEN_EXIT_UNEXPECTED_INPUT:" + path);
                };
                d.finish();
                check(d.last.state == runtime::TickState::Completed &&
                    floor_taps == (ignore_first ? 2u : 1u) && town_taps == (ignore_first ? 2u : 1u),
                    "HARKEN_EXIT_LOST_TAP_OR_REPEATED_AFTER_TRANSITION");
                d.evidence(ignore_first ? "harken-exit-lost-taps" : "harken-exit-immediate-transition");
            }
            for (const bool ignore_first : {true, false}) {
                Driver d(games::recovery::handle_download_prompt(true));
                const auto prompt = games::vision::download_button_zh_hant();
                d.ports.conditions[prompt.dump()] = true;
                d.ports.after_input = [&](const auto &) {
                    if (d.ports.inputs.size() == (ignore_first ? 2u : 1u))
                        d.ports.conditions[prompt.dump()] = false;
                };
                d.finish();
                check(d.last.state == runtime::TickState::Completed &&
                    d.ports.inputs.size() == (ignore_first ? 2u : 1u), "DOWNLOAD_RETRY_OR_EXIT_FAILED");
                d.evidence(ignore_first ? "download-lost-tap" : "download-immediate-transition");
            }
            J documents = J::object();
            for (const auto &document : read("resources/authoring/public-flows.json"))
                documents[document.at("flow").at("id").get<std::string>()] = document;
            const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
            for (const bool ignore_first : {true, false}) {
                Driver d(library.compile_step("navigation-resume", J::object(), "zh-Hant"));
                bool arrived = false;
                d.ports.scene("moving");
                d.ports.images.insert("resume");
                d.ports.semantic_leaf = [&](const J &probe) -> std::optional<bool> {
                    if (probe.value("mode", "") == "auto_route_moving") return !arrived;
                    if (probe.value("mode", "") == "auto_route_post") return arrived;
                    return std::nullopt;
                };
                d.ports.after_input = [&](const auto &) {
                    arrived = d.ports.inputs.size() == (ignore_first ? 2u : 1u);
                };
                if (ignore_first) {
                    d.until([&] { return d.ports.inputs.size() == 1; });
                    d.ports.blocker = true;
                    const auto blocked_at = std::chrono::steady_clock::now();
                    d.until([&] { return std::chrono::steady_clock::now() - blocked_at >= 3200ms; }, 4s);
                    check(d.ports.inputs.size() == 1, "MENU_RETRY_CLICKED_THROUGH_BLOCKER");
                    d.ports.blocker = false;
                }
                d.finish();
                check(d.last.state == runtime::TickState::Completed &&
                    d.ports.inputs.size() == (ignore_first ? 2u : 1u), "PUBLIC_NAVIGATION_RETRY_OR_EXIT_FAILED");
                d.evidence(ignore_first ? "public-navigation-blocked-retry" : "public-navigation-immediate-transition");
            }
            return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--memory-owners") return closure::memory_owner_census(argv[2], argv[3]);
        using J = nlohmann::json;
        if (argc == 2 && std::string(argv[1]) == "--death-transition") {
            using namespace closure;
            auto graph = games::recovery::dismiss_party_death();
            games::tasks::localize_task_assets(graph, read("resources/authoring/semantic-assets.json"), "zh-Hant");
            for (const auto &outcome : {std::string("revival"), std::string("battle"), std::string("cancel")}) {
                Driver d(graph);
                d.ports.conditions[J{{"mode", "party_death"}}.dump()] = true;
                d.ports.conditions[J{{"mode", "party_death_post"}}.dump()] = true;
                d.ports.after_input = [&](const auto &) {
                    d.ports.conditions[J{{"mode", "party_death"}}.dump()] = false;
                    d.ports.blocker = true; // Actual notice frame was misclassified as Pause.
                };
                d.until([&] { return d.executor.current_step_id() == "OtherBlocking"; });
                const auto reads = d.ports.recognitions;
                d.until([&] { return d.ports.recognitions >= reads + 3; });
                check(!d.terminal() && d.ports.commands.size() == 1 &&
                    d.ports.business.summary().at("death_prompt_pending") == true,
                    "DEATH_NOTICE_FAILED_OR_AUTHORIZED_EXTRA_INPUT");
                if (outcome == "cancel") {
                    d.ports.stop = true;
                    d.finish();
                    check(d.last.state == runtime::TickState::Cancelled && d.ports.commands.size() == 1,
                        "DEATH_NOTICE_IGNORED_CANCEL");
                } else {
                    d.ports.blocker = false;
                    d.ports.combat = outcome == "battle";
                    d.ports.conditions[J{{"mode", "revival_prompt"}}.dump()] = outcome == "revival";
                    d.finish();
                    check(d.last.state == runtime::TickState::Completed && d.ports.commands.size() == 1 &&
                        !d.executor.has_unresolved_input() &&
                        d.ports.business.summary().at("death_prompt_pending") == false &&
                        d.ports.business.summary().at("revivals") == 0,
                        "DEATH_NOTICE_DID_NOT_HAND_BACK_OR_FALSE_REVIVAL");
                }
                d.evidence(("death-transition-" + outcome).c_str());
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--locale-coverage") {
            using namespace closure;
            using C = games::tasks::PipelineCompiler;
            C direct("closure.locale.direct");
            direct.observe("Entry", C::image("theRouteToTheDestinationCannotBeFound"), {"Terminal"});
            auto graph = direct.finish();
            const auto missing = games::tasks::locale_asset_coverage(graph, "zh-Hant");
            check(!missing.at("complete").get<bool>() &&
                missing.at("unresolved_foreign").get<std::vector<std::string>>() ==
                    std::vector<std::string>{"theRouteToTheDestinationCannotBeFound"}, "LOCALE_DIRECT_FOREIGN_NOT_REJECTED");
            bool rejected = false;
            try { games::tasks::require_locale_asset_coverage(graph, "zh-Hant"); }
            catch (const std::runtime_error &error) {
                rejected = std::string(error.what()).starts_with("LOCALE_ASSET_COVERAGE_INCOMPLETE:");
            }
            check(rejected, "LOCALE_GATE_NOT_ENFORCED");
            games::tasks::require_locale_asset_coverage(graph, "en");
            C implicit("closure.locale.implicit");
            implicit.observe("Entry", {{"mode", "auto_route_post"}}, {"Terminal"});
            auto localized = implicit.finish();
            const auto dependencies = games::tasks::locale_asset_coverage(localized, "zh-Hant");
            check(!dependencies.at("complete").get<bool>() &&
                dependencies.at("unresolved_foreign").dump().find("theRouteToTheDestinationCannotBeFound") != std::string::npos,
                "LOCALE_IMPLICIT_FOREIGN_NOT_REJECTED");
            localized.random_maze_events = false;
            games::tasks::localize_task_assets(localized, read("resources/authoring/semantic-assets.json"), "zh-Hant");
            check(std::find(localized.images.begin(), localized.images.end(), "navigation_no_route_zh_hant.png") != localized.images.end() &&
                std::find(localized.images.begin(), localized.images.end(), "theRouteToTheDestinationCannotBeFound.png") == localized.images.end(),
                "LOCALE_IMPLICIT_NAVIGATION_NOT_LOCALIZED");
            games::tasks::require_locale_asset_coverage(localized, "zh-Hant");
            C shared("closure.locale.shared");
            shared.observe("Entry", C::image("next"), {"Terminal"});
            games::tasks::require_locale_asset_coverage(shared.finish(), "zh-Hant");
            C unclassified("closure.locale.unclassified");
            unclassified.observe("Entry", C::image("unregistered-local-template"), {"Terminal"});
            const auto unknown = games::tasks::locale_asset_coverage(unclassified.finish(), "zh-Hant");
            check(!unknown.at("complete").get<bool>() && unknown.at("unclassified").size() == 1,
                "LOCALE_UNCLASSIFIED_NOT_REJECTED");
            Driver manual(games::recovery::acknowledge_party_defeat());
            manual.ports.conditions[J{{"mode", "party_defeat"}}.dump()] = true;
            manual.finish();
            check(manual.last.state == runtime::TickState::ExternalBlocked && manual.ports.inputs.empty() &&
                manual.last.code.find("party.multiple_deaths_manual_required") != std::string::npos,
                "MULTIPLE_DEATH_MUST_STOP_WITHOUT_INPUT");
            J documents = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
            std::vector<games::tasks::CompiledWorkflow> children{
                games::combat::single_actor_auto(), games::combat::enable_auto()};
            for (const auto &[id, doc] : documents.items())
                if (doc.value("execution", J::object()).value("checks", J::object()).value("phase", "") == "combat")
                    children.push_back(library.compile_step(id, J::object(), "zh-Hant"));
            for (const auto &child : children) {
                C root("closure.multiple_death_nested");
                root.check_policy("combat", {"wvd-party-defeat"});
                const auto action = root.define_child("Action", child);
                const auto handler = root.define_child("Defeat", games::recovery::acknowledge_party_defeat());
                root.route("Entry", {"Call"});
                J handoffs = J::object();
                for (const auto &port : child.handoffs) handoffs[port] = J::array({"Terminal"});
                root.call_child("Call", action, {"Terminal"}, handoffs);
                root.event_scope("Entry", J::array({{
                    {"id", "wvd-party-defeat"}, {"class", "exception"}, {"priority", 690},
                    {"detect", J{{"mode", "party_defeat"}}}, {"source_node", "Entry"},
                    {"entry", handler}, {"resume", {{"mode", "reobserve"}}}
                }}));
                Driver nested(root.finish());
                nested.until([&] { return nested.executor.current_step_id() == action; });
                nested.ports.conditions[J{{"mode", "party_defeat"}}.dump()] = true;
                nested.finish();
                check(nested.last.state == runtime::TickState::ExternalBlocked && nested.ports.inputs.empty(),
                    "INNER_COMBAT_FILTERED_MULTIPLE_DEATH_STOP:" + child.kind);
            }
            std::cout << "locale coverage: direct/implicit foreign and unclassified inputs blocked; shared and correct language accepted\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--harken-no-route") {
            using namespace closure;
            const auto assets = read("resources/authoring/semantic-assets.json");
            J documents = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, assets);
            const games::tasks::PublicStepScope scope([&](const auto &id, const auto &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            for (const std::string mode : {"stale-clears", "persistent", "after-input"}) {
                Driver d(games::navigation::auto_route("dungFlag"));
                d.ports.conditions[J{{"mode", "auto_route_moving"}}.dump()] = true;
                d.ports.conditions[J{{"mode", "auto_route_post"}}.dump()] = true;
                d.ports.images.insert("dungFlag");
                if (mode != "after-input") d.ports.images.insert("theRouteToTheDestinationCannotBeFound");
                const auto start = std::chrono::steady_clock::now();
                d.ports.before_capture = [&] {
                    if (mode == "stale-clears" && std::chrono::steady_clock::now() - start > 1s)
                        d.ports.images.erase("theRouteToTheDestinationCannotBeFound");
                };
                d.ports.after_input = [&](const auto &) {
                    if (mode == "stale-clears") d.ports.images.insert("EdgeOfTown");
                    else d.ports.images.insert("theRouteToTheDestinationCannotBeFound");
                };
                d.finish();
                check(d.ports.inputs.size() == (mode == "persistent" ? 0 : 1), "HARKEN_INPUT_LOOP:" + mode);
                check(mode == "stale-clears" ? d.last.state == runtime::TickState::Completed :
                    d.last.state == runtime::TickState::Failed && d.last.code == "navigation.harken_route_unavailable",
                    "HARKEN_NO_ROUTE_WRONG_EXIT:" + mode + ":" + d.last.code);
                if (mode != "stale-clears") {
                    contracts::SessionResult result; result.end = contracts::SessionEnd::Failed;
                    result.reason = d.last.code; result.quiescent = true;
                    const auto policy = games::tasks::recovery_policy({"closure", "2", "game", "", false});
                    const auto plan = policy(result, d.ports.business, 1);
                    check(plan && plan->operations == std::vector<devices::LifecycleOperation>{
                        devices::LifecycleOperation::StopApplication, devices::LifecycleOperation::StartApplication},
                        "HARKEN_RECOVERY_NOT_SELECTED");
                }
            }
            for (const bool arrives : {false, true}) {
                Driver d(games::navigation::auto_route("dungFlag"));
                d.ports.conditions[J{{"mode", "auto_route_moving"}}.dump()] = true;
                d.ports.conditions[J{{"mode", "auto_route_post"}}.dump()] = true;
                d.ports.conditions[J{{"mode", "movement_stopped"}, {"scope", "auto_route.dungFlag"}}.dump()] = true;
                d.ports.images.insert("dungFlag");
                d.until([&] { return d.executor.current_step_id() == "Moving"; });
                check(d.program.definitions.at(d.program.root_definition).steps.at("Moving").time_limit == 60s,
                    "HARKEN_STALL_PRODUCTION_WINDOW_CHANGED");
                d.program.definitions.at(d.program.root_definition).steps.at("Moving").time_limit = 1500ms;
                const auto entered = std::chrono::steady_clock::now();
                d.ports.before_capture = [&] {
                    if (arrives && std::chrono::steady_clock::now() - entered > 500ms)
                        d.ports.scene("harken");
                };
                d.finish();
                check(d.ports.inputs.size() == 1,
                    "HARKEN_STALL_RETRY_CONTRACT");
                check(arrives ? d.last.state == runtime::TickState::Completed :
                    d.last.state == runtime::TickState::Failed && d.last.code == "navigation.input_no_progress",
                    "HARKEN_STATIONARY_HANDOFF_LOOP:" + d.last.code);
            }
            for (const bool during_selection : {false, true}) {
                Driver d(library.compile_step("navigation-resume", J::object(), "zh-Hant"));
                d.ports.conditions[J{{"mode","auto_route_post"}}.dump()] = true;
                d.ports.conditions[J{{"mode","auto_route_moving"}}.dump()] = during_selection;
                d.ports.images.insert("resume");
                if (during_selection) {
                    d.until([&] { return d.executor.current_step_id().find("_resume") != std::string::npos; });
                    d.ports.conditions[J{{"mode","auto_route_moving"}}.dump()] = false;
                    std::this_thread::sleep_for(110ms);
                }
                d.finish();
                check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty(),
                    "RESUME_MENU_HANDOFF_CLICKED_OR_STUCK");
            }
            std::cout << "Harken: old toast clears before input; persistent/new no-route recovers without repeated handoffs\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--post-leap-ready") {
            using namespace closure;
            J documents = J::object();
            for (const auto &entry : read("resources/authoring/public-flows.json"))
                documents[entry.at("flow").at("id").get<std::string>()] = entry;
            const auto catalogue = read("resources/authoring/semantic-assets.json");
            games::tasks::PublicFlowLibrary library(documents, catalogue);
            const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            // 当前蝎女链使用矿石跳轮；不扩展成其它任务路线的全量验收。
            profile["ACTIVE_BEAUTIFUL_ORE"] = true;
            const auto assert_ready = [](const games::tasks::CompiledWorkflow &flow, const std::string &node) {
                std::cout << "checking " << flow.kind << ":" << node << '\n';
                check(flow.nodes.at(node).value("post_delay", 0) == 0, "POST_LEAP_FIXED_DELAY:" + flow.kind);
                const auto program = games::tasks::compile_native_program(flow, J::object(), "post-leap-ready");
                program.validate();
                const auto &step = program.definitions.at(program.root_definition).steps.at(node);
                check(step.delay_after == 0ms && step.guard.has_value(), "POST_LEAP_READY_GUARD_LOST:" + flow.kind);
                check(!step.next.empty(), "POST_LEAP_NEXT_LOST:" + flow.kind);
            };
            assert_ready(games::tasks::bounty_cycle({"Scorpionesses", "quest", J::object()}, profile, {},
                library, documents.at("guild-open-bounty-page"), "zh-Hant", true), "Leaped");
            assert_ready(games::tasks::bull_cave_cycle({"LBC-oneGorgon", "quest", J::object()}, profile, {}), "Leaped");
            assert_ready(games::tasks::cave_of_separation_segment({"CaveOfSeperation", "quest", J::object()},
                profile, {}, games::tasks::CaveOfSeparationSegment::Preparation), "Leaped");
            assert_ready(games::tasks::sandman_cycle({"sandman", "quest", J::object()}, profile, {}), "DukeLeaped");
            assert_ready(games::tasks::gold_income_cycle({"7000G", "quest", J::object()}, true), "Confirmed0");
            leap_transitions();
            std::cout << "post-leap: five production confirmations have no extra delay; loading/remnant/network checks retained; no game input\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--combat-open-repair") {
            using namespace closure;
            const auto assets = read("resources/authoring/semantic-assets.json");
            J documents = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, assets);
            const auto graph = library.compile_step("combat-open-detail", {{"x", 640}, {"y", 965}}, "zh-Hant");
            std::string open_node;
            for (const auto &[id, node] : graph.nodes.items())
                if (node.contains("operation_args") && node.at("operation_args").contains("retry")) {
                    check(open_node.empty(), "OPEN_INPUT_AMBIGUOUS");
                    open_node = id;
                }
            check(!open_node.empty(), "OPEN_INPUT_MISSING");
            const auto &args = graph.nodes.at(open_node).at("operation_args");
            check(args.at("retry").at("interval_ms") == 1500, "OPEN_RETRY_NOT_COMPILED");
            check(args.at("retry").at("max_submissions") == 3 &&
                args.at("postcondition_timeout_ms") == 5000,
                "OPEN_SKILL_STILL_SPAMS_UNRESPONSIVE_MENU");
            const auto flee = library.resource_condition("combat.menu.flee", "zh-Hant", authoring::ResourceUse::Observation);
            const auto detail = library.resource_condition("combat.skill.detail", "zh-Hant", authoring::ResourceUse::Observation);
            const auto setup = [&](Ports &ports) {
                ports.combat = true;
                ports.conditions[J{{"mode", "prepared_actor"}}.dump()] = true;
                ports.conditions[flee.dump()] = true;
            };
            const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            profile["STRATEGY"] = J::array({{{"group_name", "disabled-check"}, {"skill_settings", J::array({{
                {"role_var", "0 面具"}, {"skill_var", "左上技能"}, {"skill_lvl", 2},
                {"target_var", "左上角色"}, {"freq_var", "重复"}}})}}});
            profile["DEFAULT_OVERALL_STRATEGY"] = "disabled-check";
            const auto turn = games::combat::take_turn(profile, {});
            check(turn.nodes.at("Skill0Open0").at("next").at(0) == "Skill0Try0Disabled" &&
                turn.nodes.at("Skill0Try0Disabled").at("post_delay") == 250 &&
                turn.nodes.at("Skill0Try0DisabledAgain").at("next").at(0) == "Skill0UnavailableAttack" &&
                turn.nodes.at("Skill0AttackFallbackDone").at("operation_args").at("operation") == "attack_fallback_confirmed",
                "DISABLED_SKILL_NOT_CONNECTED_TO_UNCONSUMED_ATTACK");
            for (unsigned role = 0; role < 6; ++role) {
                auto six = profile;
                J rows = J::array();
                std::set<std::string> portraits;
                for (unsigned i = 0; i < 6; ++i) {
                    const auto name = "actor" + std::to_string(i);
                    rows.push_back({{"role_var", name}, {"skill_var", "左上技能"}, {"skill_lvl", 1},
                        {"target_var", "左上角色"}, {"freq_var", "用完后移除"}});
                    portraits.insert("spellskill/char/" + name + ".png");
                }
                six["STRATEGY"][0]["skill_settings"] = rows;
                Driver exhausted(games::combat::take_turn(six, portraits), six);
                exhausted.ports.combat = true;
                exhausted.ports.images.insert("flee");
                const auto name = "actor" + std::to_string(role);
                bool acted = false;
                exhausted.ports.semantic_leaf = [&](const J &p) -> std::optional<bool> {
                    const auto mode = p.value("mode", "");
                    if (mode == "portrait") return !acted && p.at("image") == "spellskill/char/" + name;
                    if (mode == "prepared_actor") return !acted;
                    if (mode == "combat_skill_disabled") return true;
                    if (mode == "skill_target") return !acted;
                    if (mode == "support_selection") return p.value("expect", "") == "absent";
                    return std::nullopt;
                };
                exhausted.ports.after_input = [&](const std::string &path) {
                    if (path.find("Author_target") != std::string::npos) acted = true;
                };
                exhausted.finish();
                check(exhausted.last.state == runtime::TickState::Completed && acted &&
                    exhausted.ports.commands.size() == 2 && exhausted.ports.commands[0].x == 66 &&
                    exhausted.ports.commands[0].y == 1200 && exhausted.ports.commands[1].y < 900,
                    "NO_SP_ACTOR_DID_NOT_MANUALLY_ATTACK");
                check(exhausted.ports.business.summary().at("strategy").at("current").at("skill_settings") == rows,
                    "ATTACK_CONSUMED_UNCAST_SKILLS");
                for (const auto &command : exhausted.ports.commands)
                    check(command.x != 513 && command.x != 850 && command.click_pair_interval_ms == 0,
                        "NO_SP_ACTOR_DEFENDED_OR_ENABLED_AUTO");
            }
            // 帧语义由受控端口提供；公共定义、重试门禁和回执来自生产执行器。
            Driver d(graph);
            setup(d.ports);
            d.ports.after_input = [&](const auto &) {
                if (d.ports.inputs.size() == 2) d.ports.conditions[detail.dump()] = true;
            };
            d.until([&] { return d.ports.inputs.size() == 1; });
            check(!d.terminal(), "UNCHANGED_MENU_CONFIRMED");
            d.finish();
            check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == 2,
                  "OPEN_DID_NOT_RETRY_AND_CONFIRM");

            Driver changed(graph);
            setup(changed.ports);
            changed.ports.after_input = [&](const auto &) {
                changed.ports.conditions[J{{"mode", "prepared_actor"}}.dump()] = false;
            };
            changed.finish();
            check(changed.ports.inputs.size() == 1, "OPEN_CLICKED_AFTER_SCENE_CHANGED");

            C failed_open("closure.unavailable_skill");
            const auto child = failed_open.define_child("Open", graph);
            failed_open.route("Entry", {"Call"});
            failed_open.call_child("Call", child, {"Terminal"},
                {{"UnavailableExit", {"Attack"}}, {"AdvancedExit", {"Terminal"}}});
            const auto same_menu = args.at("scene_recognition").at("parameters");
            failed_open.fixed_click("Attack", same_menu, C::absent(J{{"mode", "prepared_actor"}}),
                {66, 1200}, {"Terminal"});
            Driver unavailable(failed_open.finish());
            setup(unavailable.ports);
            // Only the test clock is compressed; failure routing/input receipts are production code.
            for (auto &[id, definition] : unavailable.program.definitions)
                for (auto &[name, step] : definition.steps) {
                    if (auto *await = std::get_if<workflow::AwaitResult>(&step.data)) {
                        await->budget = 80ms; await->initial_delay = 0ms;
                    }
                    if (auto *input = std::get_if<workflow::Input>(&step.data); input && input->retry)
                        input->retry->interval = 1ms;
                }
            unavailable.ports.after_input = [&](const auto &) {
                if (unavailable.ports.commands.back().x == 66)
                    unavailable.ports.conditions[J{{"mode", "prepared_actor"}}.dump()] = false;
            };
            unavailable.finish();
            check(unavailable.last.state == runtime::TickState::Completed && unavailable.ports.commands.size() > 2 &&
                unavailable.ports.commands.back().x == 66, "UNCHANGED_MENU_DID_NOT_HANDOFF_MANUAL_ATTACK");
            for (const auto &command : unavailable.ports.commands)
                check(command.x != 850 && command.click_pair_interval_ms == 0, "UNAVAILABLE_SKILL_ENABLED_AUTO");

            const auto root = std::filesystem::absolute(".local") /
                ("combat-action-frames-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            storage::RunStore store(root / "runs", "isolated", 1, J{{"engine_kind", "wvd_native"}});
            contracts::FrameEnvelope frame;
            frame.identity.generation = 1; frame.identity.frame_id = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(900 * 1600 * 3, 81);
            check(store.save_recent_frame(frame), "PERIODIC_FRAME_NOT_QUEUED");
            ++frame.identity.frame_id;
            check(store.save_recent_frame(frame, true), "ACTION_FRAME_THROTTLED");
            check(store.save_recent_frame(frame, true), "DUPLICATE_ACTION_NOT_REUSED");
            store.finish_recent_frames();
            unsigned png = 0, jpg = 0;
            for (const auto &file : std::filesystem::directory_iterator(root / "recent-frames")) {
                png += file.path().extension() == ".png";
                jpg += file.path().extension() == ".jpg";
                if (file.path().extension() == ".png") {
                    const auto image = cv::imread(file.path().string());
                    check(!image.empty() && cv::norm(image, cv::Mat(1600, 900, CV_8UC3, cv::Scalar(81,81,81)), cv::NORM_INF) == 0,
                          "ACTION_FRAME_NOT_LOSSLESS");
                }
            }
            check(png == 1 && jpg == 1 && store.diagnostic_summary().at("recent_frames").at("failed") == 0,
                  "ACTION_FRAME_ARCHIVE_INVALID");
            std::cout << "PASS: unchanged-menu retry, changed-scene no repeat, lossless action frame bypass/flush/dedup. No device input.\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--single-auto-progress") {
            using namespace closure;
            for (const bool initially_enabled : {false, true}) {
                Driver d(games::combat::single_actor_auto());
                d.ports.combat = true;
                d.ports.images = {"flee", initially_enabled ? "spellskill/CombatAutoEnable" : "spellskill/CombatAutoDisable"};
                d.ports.after_input = [&](const auto &) {
                    check(d.ports.commands.back().click_pair_interval_ms == (initially_enabled ? 0 : 100),
                          "SINGLE_AUTO_PULSE_CONTRACT_LOST");
                    d.ports.images.erase("spellskill/CombatAutoEnable");
                    d.ports.images.insert("spellskill/CombatAutoDisable");
                };
                // The instruction menu deliberately remains visible. It must not gate OFF.
                d.finish();
                check(d.last.state == runtime::TickState::Completed &&
                      d.ports.inputs.size() == 1, "SINGLE_AUTO_WAITED_FOR_MENU_DISAPPEARANCE");
            }
            Driver ended(games::combat::single_actor_auto());
            ended.ports.scene("ended");
            ended.finish();
            check(ended.last.state == runtime::TickState::Completed && ended.ports.inputs.empty(),
                  "SINGLE_AUTO_CLICK_AFTER_BATTLE_END");
            Driver still_on(games::combat::single_actor_auto());
            still_on.ports.combat = true;
            still_on.ports.images = {"flee", "spellskill/CombatAutoDisable"};
            still_on.ports.after_input = [&](const auto &) {
                const auto count = still_on.ports.commands.size();
                check(still_on.ports.commands.back().click_pair_interval_ms == (count == 1 ? 100 : 0),
                      "YELLOW_STATE_REPLAYED_OPEN_PULSE");
                still_on.ports.images.erase(count == 1 ? "spellskill/CombatAutoDisable" : "spellskill/CombatAutoEnable");
                still_on.ports.images.insert(count == 1 ? "spellskill/CombatAutoEnable" : "spellskill/CombatAutoDisable");
            };
            bool checked_immediate_color = false;
            for (const auto &[id, definition] : still_on.program.definitions)
                for (const auto &[step_id, step] : definition.steps)
                    if (step_id == "Pulse@await") {
                        const auto &await = std::get<workflow::AwaitResult>(step.data);
                        check(await.initial_delay.count() == 0, "AUTO_COLOR_CHECK_DELAYED");
                        checked_immediate_color = true;
                    }
            check(checked_immediate_color, "AUTO_COLOR_CHECK_MISSING");
            still_on.finish();
            check(still_on.ports.commands.size() == 2, "YELLOW_STATE_NOT_CLOSED");
            auto profile = storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            profile["DEFAULT_OVERALL_STRATEGY"] = "test";
            profile["TASK_SPECIFIC_CONFIG"] = false;
            profile["STRATEGY"] = J::array({{{"group_name", "test"}, {"skill_settings", J::array({
                {{"role_var", "test"}, {"skill_var", "左下技能"}, {"skill_lvl", 1}, {"target_var", "左上角色"}}
            })}}});
            const auto assets = read("resources/authoring/semantic-assets.json");
            J documents = J::object();
            for (const auto &doc : read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, assets);
            const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            auto localized_rescue = games::recovery::dismiss_party_death();
            games::tasks::localize_task_assets(localized_rescue, assets, "zh-Hant");
            const auto &rescue_post = localized_rescue.nodes.at("Cleared").at("observation_args");
            check(rescue_post.dump().find("revival_prompt") != std::string::npos &&
                rescue_post.dump().find("RiseAgain") == std::string::npos,
                "RESCUE_REVIVAL_LANGUAGE_NOT_LOCALIZED");
            auto turn = games::combat::take_turn(profile, {"spellskill/char/test.png"});
            games::tasks::localize_task_assets(turn, assets, "zh-Hant");
            (void)games::tasks::compile_native_program(turn, J::object(), "single-auto-integration");
            check(turn.nodes.contains("CharAuto_Pulse") &&
                  !turn.nodes.contains("Skill0Auto_Pulse") &&
                  !turn.nodes.contains("DisableCharAuto"), "SINGLE_AUTO_CALLERS_NOT_MIGRATED");
            check(turn.nodes.at("CharAuto_Pulse").at("operation_args").at("command").at("click_pair_interval_ms") == 100,
                  "SINGLE_AUTO_PAIR_NOT_COMPILED");
            check(turn.nodes.at("CharAuto_Pulse").at("operation_args").at("use_target_center") == true,
                  "SINGLE_AUTO_FIXED_POINT");
            check(turn.nodes.contains("Skill0Try0Enemy23") && !turn.nodes.contains("Skill0Try0Missing"),
                  "ENEMY_SCAN_NOT_CONNECTED");
            check(turn.nodes.at("Skill0AttackFallbackDone").at("operation_args").at("operation") == "attack_fallback_confirmed",
                "UNAVAILABLE_SKILL_FALSE_SUCCESS");
            check(turn.nodes.at("Skill0Try0StillDetail").at("next").dump().find("Auto") == std::string::npos,
                  "FAILED_SKILL_SWITCHED_AUTO");
            const auto &unknown = turn.nodes.at("UnknownActor");
            check(unknown.at("next") == J::array({"Entry", "Interrupt"}) &&
                  unknown.at("observation_args").dump().find("combat_actor_recognized") != std::string::npos,
                  "UNKNOWN_ACTOR_NOT_REOBSERVED");
            check(turn.nodes.at("NoSelection").at("observation_args").dump().find("combat_actor_recognized") != std::string::npos,
                  "UNRECOGNIZED_ACTOR_AUTHORIZED_AUTO");
            for (const auto &child : {turn, games::combat::single_actor_auto(),
                                     library.compile_step("combat-confirm-result", J::object(), "zh-Hant")}) {
                for (const auto &[entry, policy] : child.definition_checks.items()) {
                    (void)entry;
                    if (policy.at("phase") == "combat")
                        check(std::find(policy.at("inherit").begin(), policy.at("inherit").end(),
                            "wvd-party-death") != policy.at("inherit").end(),
                            "INNER_COMBAT_FILTERED_PARTY_DEATH");
                }
                C root("closure.death_dispatch");
                root.check_policy("combat", {"wvd-party-death"});
                const auto action = root.define_child("Action", child, child.nodes.contains("BlockedExit")
                    ? std::vector<std::string>{"BlockedExit"} : std::vector<std::string>{});
                const auto death = root.define_child("Death", games::recovery::dismiss_party_death());
                root.route("Entry", {"Call"});
                root.call_child("Call", action, {"Terminal"});
                root.event_scope("Entry", J::array({{
                    {"id", "wvd-party-death"}, {"class", "exception"}, {"priority", 700},
                    {"detect", J{{"mode", "party_death"}}}, {"source_node", "Entry"},
                    {"entry", death}, {"resume", {{"mode", "reobserve"}}}
                }}));
                Driver rescue(root.finish());
                rescue.until([&] { return rescue.executor.current_step_id() == action; });
                rescue.ports.conditions[J{{"mode", "party_death"}}.dump()] = true;
                rescue.ports.conditions[J{{"mode", "party_death_post"}}.dump()] = true;
                rescue.ports.after_input = [&](const auto &) {
                    if (rescue.ports.commands.size() >= 8) {
                        rescue.ports.conditions[J{{"mode", "party_death"}}.dump()] = false;
                        if (child.kind == turn.kind) rescue.ports.combat = true;
                        else rescue.ports.images.insert("RiseAgain");
                    }
                };
                rescue.until([&] {
                    const auto facts = rescue.ports.business.summary();
                    return facts.at("death_prompt_sequence") == 1 && !facts.at("death_prompt_pending").get<bool>();
                });
                check(rescue.ports.commands.size() == 8 &&
                    std::all_of(rescue.ports.commands.begin(), rescue.ports.commands.end(), [](const auto &command) {
                        return command.x == 450 && command.y == 800;
                    }), "DEATH_CENTER_LOOP_STOPPED_EARLY_OR_CLICKED_NEW_SCENE");
            }
            std::cout << "Single auto center pair, already-enabled off, battle-end, enemy scan and no skill-to-Auto passed\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--recognition-language") {
            using namespace wvd;
            using O = contracts::RecognitionOutcome;
            const auto manifest = closure::read("packs/wvd/manifest.json");
            recognition::Bundle source_bundle{std::filesystem::absolute("packs/wvd"), manifest.at("revision"), {}};
            for (const auto &row : manifest.at("files")) source_bundle.files.push_back({row.at("path"), row.at("sha256")});
            const auto aliases = manifest.value("aliases", J::object());
            // 源目录还含清单/说明，不是发布快照；复制实际所需素材到独立且可丢弃的目录。
            recognition::Bundle bundle{std::filesystem::absolute(".local") /
                ("language-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())),
                source_bundle.revision, {}};
            for (const auto *name : {"retry", "network_retry_zh_hant", "next"}) {
                const auto selected = games::vision::resolve_image_source(source_bundle, aliases, name);
                const auto target = bundle.root / selected.relative_path;
                std::filesystem::create_directories(target.parent_path());
                if (source_bundle.lease) source_bundle.lease->copy_member(selected.relative_path, target);
                else std::filesystem::copy_file(source_bundle.root / selected.relative_path, target);
                bundle.files.push_back({selected.relative_path, platform::file_sha256(target)});
            }
            for (const auto *locale : {"zh-Hant", "en"}) {
                recognition::Service service(bundle, games::vision::native_handlers(aliases, locale));
                contracts::FrameEnvelope frame;
                frame.identity.device_id = "offline-language"; frame.identity.game_id = "wvd";
                frame.identity.pack_revision = bundle.revision; frame.identity.viewport_id = "900x1600";
                frame.identity.generation = 1;
                frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
                const auto evaluate = [&](const cv::Mat &pixels, const J &condition, bool fresh_frame = true) {
                    if (fresh_frame) {
                        ++frame.identity.frame_id;
                        frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                        frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                            pixels.data, pixels.data + pixels.total() * pixels.elemSize());
                    }
                    return service.evaluate(frame, frame.identity, {"language", "1", {0, 0, 900, 1600},
                        recognition::CustomParameters{"WvdVision", condition}});
                };
                // 使用仓库真实模板拼成受控图，不冒充游戏现场；调用正式Service及OpenCV。
                for (const auto *name : {"retry", "retry.png", "network_retry_zh_hant", "next"}) {
                    const auto source = games::vision::resolve_image_source(bundle, aliases, name);
                    const auto templ = cv::imread((source.bundle->root / source.relative_path).string());
                    closure::check(!templ.empty(), "LANGUAGE_SAMPLE_MISSING");
                    cv::Mat pixels = cv::Mat::zeros(1600, 900, CV_8UC3);
                    templ.copyTo(pixels(cv::Rect(300, 700, templ.cols, templ.rows)));
                    const auto before = service.resource_stats().decode_count;
                    const bool allowed = std::string(name) == "next" ||
                        (std::string(locale) == "en" ? std::string(name).starts_with("retry") : std::string(name) == "network_retry_zh_hant");
                    const auto result = evaluate(pixels, {{"mode", "template"}, {"image", name}});
                    closure::check(result.outcome == (allowed ? O::Hit : O::NoHit), "LANGUAGE_WRONG_RESULT:" + std::string(name));
                    if (!allowed) {
                        closure::check(service.resource_stats().decode_count == before &&
                            result.evidence.dump().find("template_language_excluded") != std::string::npos,
                            "EXCLUDED_TEMPLATE_WAS_DECODED");
                        const auto repeated = evaluate(pixels, {{"mode", "template"}, {"image", name}, {"threshold", .01}}, false);
                        closure::check(repeated.outcome == O::NoHit && service.resource_stats().decode_count == before &&
                            repeated.evidence.dump().find("template_language_excluded") != std::string::npos &&
                            repeated.evidence.dump().find("best_score") == std::string::npos,
                            "LANGUAGE_EXCLUSION_LOST_ON_SAME_FRAME_THRESHOLD_CHANGE");
                    }
                }
                cv::Mat blank = cv::Mat::zeros(1600, 900, CV_8UC3);
                if (std::string(locale) == "zh-Hant") {
                    const auto before = service.resource_stats().decode_count;
                    const auto result = evaluate(blank, {{"mode", "default_dialogue"}});
                    closure::check(result.outcome == O::NoHit && service.resource_stats().decode_count == before,
                        "ENGLISH_DIALOGUE_SCANNED_IN_ZH");
                }
                closure::check(evaluate(blank, {{"mode", "template"}, {"image", "missing_language_test_asset"}}).outcome == O::Error,
                    "LANGUAGE_FILTER_HID_MISSING_ASSET");
                for (const auto *name : {"pause", "combatTarget", "combat_active_zh_hant", "premium_purchase_green", "retry_blank", "resume"})
                    closure::check(games::vision::template_language_enabled(name, locale), "SHARED_TEMPLATE_DISABLED");
            }
            std::cout << "language: EN/ZH exclusive real template matches; shared NEXT preserved; excluded decode=0; missing asset remains Error\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--critical-input-protection") {
            using namespace wvd;
            using C = games::tasks::PipelineCompiler;
            const std::string reason = "combat.skill_outcome_unconfirmed";
            const auto require = [](bool value, const char *message) {
                if (!value) throw std::runtime_error(message);
            };
            const auto make = [&](bool protect) {
                C graph(protect ? "critical.protected" : "critical.menu");
                const auto scene = C::image("combatActive");
                graph.route("Entry", {"Confirm"});
                graph.click("Confirm", scene, scene, scene, {"Done"});
                graph.retry_menu_input("Confirm", scene, 5000);
                if (protect) graph.stop_if_interrupted_after("Confirm", reason);
                graph.observe("Done", scene, {"Terminal"});
                graph.interrupt_on(C::absent(scene), "combat.common_screen_requires_dispatch");
                return graph.finish();
            };
            const auto check_program = [&](const games::tasks::CompiledWorkflow &source,
                                           const std::string &node, bool protected_input) {
                const auto &args = source.nodes.at(node).at("operation_args");
                require(args.value("interruption_reason", std::string{}) == (protected_input ? reason : std::string{}),
                    "CRITICAL_COMPILER_PROTECTION_LOST");
                const auto program = games::tasks::compile_native_program(source, J::object(), "critical-protection");
                const workflow::Input *input = nullptr;
                std::string owner;
                for (const auto &[id, definition] : program.definitions) {
                    const auto found = definition.steps.find(node);
                    if (found == definition.steps.end()) continue;
                    require(input == nullptr, "CRITICAL_INPUT_MULTIPLE_OWNERS");
                    input = std::get_if<workflow::Input>(&found->second.data);
                    require(input != nullptr, "CRITICAL_INPUT_KIND_CHANGED");
                    owner = id;
                }
                require(input && input->interruption_reason == (protected_input ? reason : std::string{}) && input->retry.has_value(),
                    "CRITICAL_LOWERING_PROTECTION_OR_MENU_RETRY_LOST");
                const auto encoded = workflow::serialize(program);
                const auto &data = encoded.at("definitions").at(owner).at("steps").at(node).at("data");
                require(protected_input ? data.at("interruption_reason").get<std::string>() == reason : !data.contains("interruption_reason"),
                    "CRITICAL_SERIALIZED_PROTECTION_LOST");
            };
            const auto protected_source = make(true);
            check_program(protected_source, "Confirm", true);
            check_program(make(false), "Confirm", false);
            C parent("critical.parent");
            const auto child_entry = parent.append("Skill", protected_source, {"Terminal"});
            parent.route("Entry", {child_entry});
            check_program(parent.finish(), "Skill_Confirm", true);
            // 使用真实工厂和正式公共步骤装配，不能以简化图代替施放链接线验证。
            const auto assets = closure::read("resources/authoring/semantic-assets.json");
            const auto flows = closure::read("resources/authoring/public-flows.json");
            J documents = J::object();
            for (const auto &doc : flows) documents[doc.at("flow").at("id").get<std::string>()] = doc;
            games::tasks::PublicFlowLibrary library(documents, assets);
            games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            auto profile = storage::LegacyConfigImporter(
                closure::read("packs/wvd/parameters/legacy-config-fields.json"))
                .parse({{"GENERAL", J::object()}}).values;
            profile["DEFAULT_OVERALL_STRATEGY"] = "input-protection";
            profile["STRATEGY"] = J::array({J{{"group_name", "input-protection"}, {"skill_settings", J::array({
                J{{"role_var", ""}, {"skill_var", "Top-Left Skill"}, {"skill_lvl", 1}, {"target_var", "左上角色"}},
                J{{"role_var", ""}, {"skill_var", "defend"}, {"skill_lvl", 1}, {"target_var", "左上角色"}},
                J{{"role_var", ""}, {"skill_var", "Bottom-Left Skill"}, {"skill_lvl", 1}, {"target_var", "左上角色"}}
            })}}});
            const auto turn = games::combat::take_turn(profile, {});
            const auto native_turn = games::tasks::compile_native_program(turn, J::object(), "critical-real-turn");
            const auto serialized_turn = workflow::serialize(native_turn);
            std::size_t protected_count{};
            for (const auto &[definition_id, definition] : native_turn.definitions)
                for (const auto &[id, node] : definition.steps) {
                    const auto *input = std::get_if<workflow::Input>(&node.data);
                    if (!input) continue;
                    const auto original = turn.nodes.at(id).at("operation_args").value("interruption_reason", std::string{});
                    require(input->interruption_reason == original, "REAL_TURN_PROTECTION_LOST");
                    const auto &encoded = serialized_turn.at("definitions").at(definition_id).at("steps").at(id).at("data");
                    require(original.empty() ? !encoded.contains("interruption_reason") : encoded.at("interruption_reason").get<std::string>() == original,
                        "REAL_TURN_SERIALIZATION_LOST");
                    if (!original.empty()) ++protected_count;
                }
            for (const auto *id : {"Skill0Try0Confirm", "Skill1Defend", "Skill1DefendConfirm", "Skill2Try0Support", "Skill2Try0Confirm"})
                require(turn.nodes.at(id).at("operation_args").at("interruption_reason") == "combat.skill_outcome_unconfirmed",
                    "REAL_TURN_DECLARATION_MISSING");
            const auto source_protected = std::count_if(turn.nodes.begin(), turn.nodes.end(), [](const J &node) {
                return node.value("binding", "") == "Input" &&
                    !node.at("operation_args").value("interruption_reason", std::string{}).empty();
            });
            require(protected_count == static_cast<std::size_t>(source_protected), "REAL_TURN_PROTECTED_COUNT");
            std::cout << "critical input protection: source, lowering, append, serialization; ordinary menu retry retained\n";
            std::cout << "real take_turn: five direct confirm/defend/friendly-target inputs plus public-step protections; total="
                      << protected_count << "; ordinary inputs unmarked\n";
            return 0;
        }
        if (argc == 5 && std::string(argv[1]) == "--network-layouts") {
            using namespace wvd;
            const auto manifest = closure::read("packs/wvd/manifest.json");
            recognition::Bundle source{std::filesystem::absolute("packs/wvd"), manifest.at("revision"), {}};
            for (const auto &row : manifest.at("files")) source.files.push_back({row.at("path"), row.at("sha256")});
            recognition::Bundle sample{std::filesystem::absolute(".local") /
                ("network-layouts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())), source.revision, {}};
            for (const auto *name : {"network_error_zh_hant", "network_retry_zh_hant", "retry"}) {
                const auto selected = games::vision::resolve_image_source(source, manifest.value("aliases", J::object()), name);
                const auto target = sample.root / selected.relative_path;
                std::filesystem::create_directories(target.parent_path());
                std::filesystem::copy_file(source.root / selected.relative_path, target);
                sample.files.push_back({selected.relative_path, platform::file_sha256(target)});
            }
            const auto catalogue = closure::read("resources/authoring/semantic-assets.json");
            const auto recipe = [&](const char *id) { return catalogue.at("resources").at(id).at("variants").at("zh-Hant").at("condition"); };
            closure::check(recipe("event.network.prompt") == games::vision::network_prompt_zh_hant() &&
                recipe("event.network.retry.action") == games::vision::network_retry_button_zh_hant(), "NETWORK_AUTHOR_NATIVE_MISMATCH");
            recognition::Service service(sample, games::vision::native_handlers(manifest.value("aliases", J::object()), "zh-Hant"));
            for (int i = 2; i < 5; ++i) {
                const auto pixels = cv::imread(argv[i], cv::IMREAD_COLOR);
                closure::check(!pixels.empty() && pixels.cols == 900 && pixels.rows == 1600, "NETWORK_FRAME_INVALID");
                contracts::FrameEnvelope frame;
                frame.identity.device_id = "recorded-network"; frame.identity.game_id = "wvd";
                frame.identity.pack_revision = sample.revision; frame.identity.viewport_id = "900x1600";
                frame.identity.generation = 1; frame.identity.frame_id = i;
                frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total() * pixels.elemSize());
                const auto evaluate = [&](const J &condition) {
                    return service.evaluate(frame, frame.identity, {"network-layout", "1", {0, 0, 900, 1600},
                        recognition::CustomParameters{"WvdVision", condition}});
                };
                const auto expected = i == 4 ? contracts::RecognitionOutcome::NoHit : contracts::RecognitionOutcome::Hit;
                for (const auto &condition : {games::vision::network_prompt_zh_hant(), games::vision::network_retry_prompt(),
                                              games::vision::network_retry_button_zh_hant()}) {
                    const auto result = evaluate(condition);
                    closure::check(result.outcome == expected, "NETWORK_LAYOUT_RECOGNITION:" + std::to_string(i) + ":" + result.error_code);
                }
                if (i != 4) {
                    const auto result = evaluate(games::vision::network_retry_button_zh_hant());
                    closure::check(result.center && result.center->y > 850 && result.center->y < 960 &&
                        (i == 2 ? result.center->x > 400 && result.center->x < 500 : result.center->x > 580 && result.center->x < 700),
                        "NETWORK_RETRY_WRONG_BUTTON");
                    std::cout << (i == 2 ? "single" : "double") << " retry center=" << result.center->x << "," << result.center->y << " PASS\n";
                } else std::cout << "inn confirmation negative PASS\n";
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--inn-transitions") return closure::inn_transitions();
        if (argc == 2 && std::string(argv[1]) == "--boot-revival") {
            using namespace wvd;
            using closure::Driver;
            using closure::check;
            using C = games::tasks::PipelineCompiler;
            const auto assets = closure::read("resources/authoring/semantic-assets.json");
            const auto flows = closure::read("resources/authoring/public-flows.json");
            J documents = J::object();
            for (const auto &doc : flows) documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, assets);
            const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            const auto localized = [&](games::tasks::CompiledWorkflow flow) {
                games::tasks::localize_task_assets(flow, assets, "zh-Hant");
                return flow;
            };
            const auto show_revival = [](closure::Ports &ports) {
                ports.scene("black");
                ports.conditions[J{{"mode", "revival_prompt"}}.dump()] = true;
            };
            const auto begin_recovery = [](closure::Ports &ports) {
                ++ports.generation;
                ports.business.enter_segment(contracts::SegmentBoundary::LifecycleRecovery,
                    ports.generation, 0);
            };
            const auto saw = [](const Driver &d, const std::string &prefix) {
                return std::any_of(d.trace.begin(), d.trace.end(), [&](const auto &step) {
                    return step.starts_with(prefix);
                });
            };
            {
                Driver d(localized(games::recovery::wait_boot_ready(true)));
                show_revival(d.ports); d.finish();
                check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty(),
                    "BOOT_REVIVAL_NOT_HANDED_TO_CALLER");
                d.evidence("BOOT-revival-handoff");
            }
            // The caller only observes the returned page. No test-only revival input
            // replaces the real wrapper, restart confirmation or reconnect handler.
            C caller("closure.boot_revival_caller");
            caller.route("Entry", {"Revival"});
            caller.observe("Revival", C::image("RiseAgain"), {"Terminal"});
            const auto wrapped = localized(games::recovery::with_boot_recovery(caller.finish(), true));
            for (const bool recovering : {false, true}) {
                Driver d(wrapped); show_revival(d.ports);
                if (recovering)
                    begin_recovery(d.ports);
                d.finish();
                const auto facts = d.ports.business.summary();
                check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty() &&
                    !d.executor.has_unresolved_input() && saw(d, "Task_Revival") &&
                    saw(d, "RestartConfirmed") == recovering &&
                    facts.at("lifecycle_recovery_active") == false && facts.at("revivals") == 0 &&
                    facts.at("lifecycle_recovery_sequence") == (recovering ? 1 : 0),
                    "BOOT_WRAPPER_REVIVAL_HANDOFF_OR_FALSE_RECOVERY");
                d.evidence(recovering ? "BOOT-wrapper-revival-recovery" : "BOOT-wrapper-revival-initial");
            }
            // The page may change after inner Boot returns. Recheck the complete
            // guarded readiness at the outer confirmation, not only in inner Ready.
            for (const std::string scene : {"unknown", "blocker", "story", "error"}) {
                Driver d(wrapped); show_revival(d.ports);
                begin_recovery(d.ports);
                d.until([&] { return d.executor.current_step_id() == "RecoveredBoot"; });
                if (scene == "unknown") d.ports.scene("black");
                else if (scene == "blocker") d.ports.blocker = true;
                else if (scene == "story")
                    d.ports.conditions[games::vision::ordinary_story_page().dump()] = true;
                else {
                    d.ports.ready = true;
                    d.ports.conditions.erase(J{{"mode", "revival_prompt"}}.dump());
                    d.ports.semantic_leaf = [](const J &p) -> std::optional<bool> {
                        if (p.value("mode", "") == "revival_prompt")
                            throw std::runtime_error("TEST_REVIVAL_RECOGNITION_ERROR");
                        return std::nullopt;
                    };
                }
                if (scene == "error") {
                    d.finish();
                    check(d.last.state == runtime::TickState::Failed &&
                        d.last.code == "TEST_REVIVAL_RECOGNITION_ERROR", "BOOT_READY_SWALLOWED_REVIVAL_ERROR");
                } else {
                    const auto reads = d.ports.recognitions;
                    d.until([&] { return d.ports.recognitions >= reads + 8; });
                    check(!d.terminal(), "BOOT_WRAPPER_UNSAFE_SCENE_COMPLETED");
                    d.ports.stop = true; d.finish();
                    check(d.last.state == runtime::TickState::Cancelled, "BOOT_WRAPPER_IGNORED_STOP");
                }
                check(!saw(d, "Task_Entry") && d.ports.inputs.empty() &&
                    d.ports.business.summary().at("lifecycle_recovery_active") == true &&
                    d.ports.business.summary().at("revivals") == 0, "BOOT_WRAPPER_FALSE_READY_CONFIRMATION");
                d.evidence(("BOOT-wrapper-revival-negative-" + scene).c_str());
            }
            for (const std::string gate : {"ready", "blocker", "story", "unknown"}) {
                Driver d(wrapped); d.ports.scene("city");
                d.until([&] { return d.executor.current_step_id() == "Task_Entry"; });
                bool fault = true;
                int recoveries = 0;
                d.ports.before_capture = [&] {
                    if (!fault) return;
                    fault = false;
                    throw contracts::ObservationUnavailable({contracts::ReadFaultKind::TransportUnavailable,
                        contracts::ReadFaultStage::Capture, "ADB_OFFLINE", "test.revival.capture", {}, {}});
                };
                d.ports.observation_recovery = [&](bool) {
                    check(++recoveries == 1, "BOOT_REVIVAL_RESTART_LOOP");
                    begin_recovery(d.ports);
                    show_revival(d.ports);
                    return contracts::ObservationRecovery{{}, true, true};
                };
                // Stop after the actual ReconnectBoot handler returns, before its
                // replan guard consumes the next frame. Keep the full production graph.
                d.until([&] { return recoveries == 1 && saw(d, "ReconnectBoot_") &&
                    d.executor.progress_snapshot().at("active_event").is_null(); });
                const auto root_entries = std::count(d.trace.begin(), d.trace.end(), "Entry");
                if (gate == "blocker") d.ports.blocker = true;
                else if (gate == "story")
                    d.ports.conditions[games::vision::ordinary_story_page().dump()] = true;
                else if (gate == "unknown") d.ports.scene("black");
                if (gate != "ready") {
                    const auto reads = d.ports.recognitions;
                    d.until([&] { return d.ports.recognitions >= reads + 8; });
                    check(!d.terminal() && std::count(d.trace.begin(), d.trace.end(), "Entry") == root_entries &&
                        !saw(d, "RestartConfirmed") && d.ports.inputs.empty(), "BOOT_RECONNECT_UNSAFE_REPLAN");
                    show_revival(d.ports);
                }
                d.finish();
                check(d.last.state == runtime::TickState::Completed && recoveries == 1 &&
                    d.ports.inputs.empty() && !d.executor.has_unresolved_input() && saw(d, "RestartConfirmed") &&
                    d.ports.business.summary().at("lifecycle_recovery_active") == false &&
                    d.ports.business.summary().at("revivals") == 0, "BOOT_RECONNECT_REVIVAL_HANDOFF_FAILED");
                d.evidence(("BOOT-reconnect-revival-" + gate).c_str());
            }
            // A recognized post-restart revival page must never settle/replay an
            // already submitted Accept, including unknown delivery. Exercise the
            // real revival factory and its protected input within the full wrapper.
            const auto revival = localized(games::recovery::with_boot_recovery(
                games::recovery::revive_after_defeat(), true));
            for (const bool unknown : {false, true}) {
                Driver d(revival); show_revival(d.ports);
                d.ports.conditions[library.resource_condition("party.revival.action", "zh-Hant",
                    authoring::ResourceUse::Position).dump()] = true;
                d.ports.submission_state = unknown ? runtime::SubmissionState::Unresolved : runtime::SubmissionState::Accepted;
                bool fault = false;
                int recoveries = 0;
                d.ports.after_input = [&](const auto &) { d.ports.scene("black"); fault = true; };
                d.ports.before_capture = [&] {
                    if (!fault) return;
                    fault = false;
                    throw contracts::ObservationUnavailable({contracts::ReadFaultKind::ApplicationUnavailable,
                        contracts::ReadFaultStage::Capture, "GAME_NOT_FOREGROUND", "test.revival.capture", {}, {}});
                };
                d.ports.observation_recovery = [&](bool) {
                    check(++recoveries == 1, "BOOT_PROTECTED_REVIVAL_RESTART_LOOP");
                    begin_recovery(d.ports);
                    show_revival(d.ports);
                    return contracts::ObservationRecovery{{}, true, true};
                };
                d.until([&] { return d.ports.inputs.size() == 1; });
                const auto pending = d.executor.progress_snapshot().at("pending_inputs");
                d.finish();
                check(d.last.state == runtime::TickState::ExternalBlocked &&
                    d.last.code == "revival.outcome_unconfirmed" && recoveries == 1 &&
                    d.ports.inputs.size() == 1 && !saw(d, "ReconnectBoot_") &&
                    d.executor.progress_snapshot().at("pending_inputs") == pending &&
                    pending.size() == 1 && pending.at(0).at("delivery_unknown") == unknown &&
                    d.ports.business.summary().at("revival_pending") == true &&
                    d.ports.business.summary().at("revivals") == 0, "BOOT_PROTECTED_REVIVAL_INPUT_REPLAYED_OR_CLEARED");
                d.evidence(unknown ? "BOOT-revival-unknown-protected" : "BOOT-revival-accepted-protected");
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--boot-progress") {
            using namespace wvd;
            using namespace std::chrono_literals;
            const auto assets = closure::read("resources/authoring/semantic-assets.json");
            J documents = J::object();
            for (const auto &doc : closure::read("resources/authoring/public-flows.json"))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const games::tasks::PublicFlowLibrary library(documents, assets);
            const games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            auto flow = games::recovery::wait_boot_ready(true);
            {
                // Only the real wrapper enables the continuous-exception restart clock.
                games::tasks::PipelineCompiler task("boot.title", 30s);
                task.route("Entry", {"Terminal"});
                auto d = std::make_unique<closure::Driver>(games::recovery::with_boot_recovery(task.finish(), true));
                d->ports.scene("black");
                auto active = [&] { return d->executor.progress_snapshot().at("continuous_exception").at("active").get<bool>(); };
                d->until(active);
                d->ports.images.insert("boot_title_logo");
                d->until([&] { return d->executor.current_step_id() == "Boot_TitleObservationEnd"; });
                closure::check(!active() && d->ports.inputs.empty(), "BOOT_TITLE_INHERITED_BLACK_SCREEN_CLOCK");
                d->until([&] { return d->ports.inputs.size() == 1 && active(); });
                d->until([&] { return d->ports.inputs.size() == 2; });
                closure::check(active(), "BOOT_TITLE_RETRY_RESET_EXCEPTION_CLOCK");
                d->ports.scene("city");
                d->until([&] { return d->executor.current_step_id() == "Boot_TitleObservationResume"; });
                closure::check(!active(), "BOOT_TITLE_RESULT_NOT_CONFIRMED");
            }
            closure::check(!flow.declared_budget, "BOOT_CUMULATIVE_BUDGET_REMAINS");
            closure::check(flow.nodes.at("TitleObservationEnd").at("observation_args") ==
                flow.nodes.at("Title").at("observation_args"), "BOOT_ACTION_GUARD_LOST");
            {
                // 三次独立网络错误均已确认消失，仍需能返回同一启动分支。
                // 场景叶子隔离网络服务；启动图与执行器使用生产实现。
                closure::Driver d(flow); d.ports.scene("network");
                d.ports.after_input = [&](const auto &) { d.ports.scene("black"); };
                for (unsigned attempt = 1; attempt <= 3; ++attempt) {
                    d.until([&] { return d.ports.inputs.size() == attempt; });
                    d.until([&] { return d.executor.current_step_id() == "HandleNetworkObservationResume"; });
                    d.ports.scene(attempt == 3 ? "city" : "network");
                }
                d.finish();
                closure::check(d.last.state == runtime::TickState::Completed,
                    "BOOT_SUCCESSFUL_NETWORK_RECOVERY_COUNTED_AS_FAILURE");
                d.evidence("BOOT-repeated-network");
            }
            {
                // 错误页仍在、背景持续运动时，正式输入回执等待必须继续补试。
                closure::Driver d(flow); d.ports.scene("network"); d.ports.quiet = false;
                d.ports.after_input = [&](const auto &) {
                    if (d.ports.inputs.size() == 3) d.ports.scene("city");
                };
                d.finish();
                closure::check(d.last.state == runtime::TickState::Completed && d.ports.inputs.size() == 3,
                    "NETWORK_BACKGROUND_MOTION_BLOCKS_RETRY");
                d.evidence("BOOT-network-moving-background");
            }
            // 仅缩短无进展时钟，正式图、执行器和输入后置不替换。
            for (auto &node : flow.nodes) if (node.value("binding", "") == "BeginObservationPhase")
                node["operation_args"]["budget_ms"] = 80;
            {
                closure::Driver d(flow); d.ports.scene("black");
                d.ports.images.insert("boot_title_logo");
                d.ports.after_input = [&](const auto &) { d.ports.scene("black"); };
                d.until([&] { return d.ports.inputs.size() == 1; });
                std::this_thread::sleep_for(120ms);
                d.ports.scene("city"); d.finish();
                closure::check(d.last.state == runtime::TickState::Completed, "BOOT_KNOWN_ACTION_USES_UNKNOWN_BUDGET");
                d.evidence("BOOT-known-action");
            }
            {
                closure::Driver d(flow); d.ports.scene("black");
                d.ports.images.insert("boot_title_logo");
                d.until([&] { return d.executor.current_step_id() == "TitleObservationEnd"; });
                d.ports.scene("city");
                d.finish();
                closure::check(d.last.state == runtime::TickState::Completed && d.ports.inputs.empty(),
                    "BOOT_LATE_TRANSITION_INPUT_REPLAYED");
                d.evidence("BOOT-late-transition");
            }
            {
                closure::Driver d(flow); d.ports.scene("black"); d.finish();
                closure::check(d.last.code == "OBSERVATION_PHASE_TIMEOUT:wvd.boot" && d.ports.inputs.empty(),
                    "BOOT_UNKNOWN_POLL_RESET_BUDGET");
                d.evidence("BOOT-unknown-timeout");
            }
            return 0;
        }
        if (argc == 3 && std::string(argv[1]) == "--inn-frame") {
            // 使用真实失败帧走正式识别器，覆盖住宿观察、后置和重试条件的完整嵌套。
            // 仅复制本流程依赖到独立目录，不连接设备、不写正式配置。
            using namespace wvd;
            const auto flow = games::supply::rest_at_inn(false, true);
            games::tasks::compile_native_program(flow, J::object(), "inn-frame").validate();
            const auto pixels = cv::imread(argv[2], cv::IMREAD_COLOR);
            closure::check(!pixels.empty() && pixels.cols == 900 && pixels.rows == 1600, "INN_FRAME_INVALID");
            const auto manifest = closure::read("packs/wvd/manifest.json");
            recognition::Bundle source{std::filesystem::absolute("packs/wvd"), manifest.at("revision"), {}};
            for (const auto &member : manifest.at("files")) source.files.push_back({member.at("path"), member.at("sha256")});
            const auto root = std::filesystem::absolute(".local") /
                ("inn-frame-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            recognition::Bundle sample{root, source.revision, {}};
            std::set<std::string> copied;
            for (const auto &name : flow.images) {
                const auto selected = games::vision::resolve_image_source(source, manifest.value("aliases", J::object()), name);
                if (!copied.insert(selected.relative_path).second) continue;
                const auto target = root / selected.relative_path;
                std::filesystem::create_directories(target.parent_path());
                std::filesystem::copy_file(source.root / selected.relative_path, target);
                sample.files.push_back({selected.relative_path, platform::file_sha256(target)});
            }
            recognition::Service service(sample, games::vision::native_handlers(manifest.value("aliases", J::object()), "zh-Hant"));
            closure::Ports state;
            state.business.confirm_event("inn.prepare", "inn_payment_prepared", 1, 1);
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-inn"; frame.identity.game_id = "wvd";
            frame.identity.pack_revision = source.revision; frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1; frame.identity.frame_id = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(pixels.data, pixels.data + pixels.total() * pixels.elemSize());
            const auto evaluate = [&](const J &condition) {
                return service.evaluate(frame, frame.identity,
                    {"inn-frame", "1", {0, 0, 900, 1600}, recognition::CustomParameters{"WvdVision", condition}}, &state.business);
            };
            std::size_t count{};
            std::function<void(const J &, const std::string &)> scan = [&](const J &value, const std::string &path) {
                if (value.is_object() && value.contains("mode")) {
                    const auto observed = evaluate(value);
                    closure::check(observed.outcome != contracts::RecognitionOutcome::Error, path + ":" + observed.error_code);
                    ++count;
                    return;
                }
                if (value.is_structured()) for (auto it = value.begin(); it != value.end(); ++it)
                    scan(it.value(), path + "/" + (value.is_object() ? it.key() : std::to_string(it - value.begin())));
            };
            scan(flow.nodes, "inn");
            for (const auto *name : {"ConfirmZh", "ResumeConfirmation"})
                closure::check(evaluate(flow.nodes.at(name).at("observation_args")).outcome == contracts::RecognitionOutcome::Hit,
                    std::string("INN_EXPECT_HIT:") + name);
            for (const auto *name : {"PendingPaid", "PremiumBlocked", "AtCity", "Paid"})
                closure::check(evaluate(flow.nodes.at(name).at("observation_args")).outcome == contracts::RecognitionOutcome::NoHit,
                    std::string("INN_EXPECT_NO_HIT:") + name);
            state.business.inn_payment_submitted(false);
            closure::check(evaluate(flow.nodes.at("PendingPaid").at("observation_args")).outcome == contracts::RecognitionOutcome::NoHit,
                "INN_CONFIRMATION_IS_NOT_RECEIPT");
            std::cout << "inn real failure frame: " << count << " production conditions without Error; confirmation Hit; receipt/city/premium NoHit\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--closure-transitions") return closure::transitions();
        if (argc == 2 && std::string(argv[1]) == "--transition-contracts") {
            // 本轮只核对正式工厂的结果条件及可达分支，不连接设备、不执行旧全量矩阵。
            const auto require = [](bool ok, const char *message) {
                if (!ok) throw std::runtime_error(message);
            };
            const auto has = [](const J &values, const std::string &value) {
                return std::find(values.begin(), values.end(), J(value)) != values.end();
            };
            const auto validate = [](const wvd::games::tasks::CompiledWorkflow &flow) {
                wvd::games::tasks::compile_native_program(flow, J::object(), "transition-contracts").validate();
            };
            const auto leap = wvd::games::navigation::time_leap_without_causality("BeautifulOre", "cursedwheel_dhi", true);
            validate(leap);
            for (const auto *name : {"QuickLeapEn", "QuickLeapZhHant", "LeapEn", "LeapZhHant"}) {
                const auto &node = leap.nodes.at(name);
                require(node.at("next") == J{"Done"} &&
                    node.at("operation_args").at("postcondition").at("parameters") == leap.nodes.at("Done").at("observation_args") &&
                    node.at("operation_args").at("retry").at("restart_from") == "Entry" &&
                    node.at("operation_args").at("retry").at("interval_ms") >= 5000,
                    "LEAP_RETRY_MUST_REOBSERVE_AND_CONFIRM_RETURN");
            }
            require(!has(leap.nodes.at("LeapRoute").at("next"), "Done"), "LEAP_PRE_SUBMIT_MUST_NOT_COMPLETE");
            const auto inn = wvd::games::supply::rest_at_inn(false, true);
            validate(inn);
            validate(wvd::games::supply::rest_at_inn(true, false));
            require(inn.nodes.at("SelectConfirm").at("next").front() == "PendingPaid", "INN_PENDING_RESULT_MUST_REMAIN_REACHABLE");
            require(inn.nodes.at("PendingPaid").at("observation_args").dump().find("/inn_payment/submitted") != std::string::npos,
                "INN_PENDING_MUST_REQUIRE_ACTUAL_SUBMISSION");
            {
                struct Clock final : wvd::contracts::MonotonicClock {
                    TimePoint value{};
                    TimePoint now() const noexcept override { return value; }
                };
                auto clock = std::make_shared<Clock>();
                auto profile = wvd::storage::LegacyConfigImporter(closure::read("packs/wvd/parameters/legacy-config-fields.json"))
                    .parse({{"GENERAL", J::object()}}).values;
                wvd::games::WvdRunState state(std::move(profile), {"gold-retry", 1, clock});
                state.enter_segment(wvd::contracts::SegmentBoundary::Initial, 1, 0);
                state.confirm_event("inn.prepare", "inn_payment_prepared", 1, 1);
                for (int i = 0; i < 4; ++i) {
                    require(state.inn_payment_ready(), "GOLD_RETRY_BLOCKED_BY_CUMULATIVE_COUNT");
                    state.inn_payment_submitted(false);
                    require(!state.inn_payment_ready(), "GOLD_RETRY_INTERVAL_MISSING");
                    clock->value += std::chrono::seconds{5};
                }
                require(state.summary().at("inn_payment").at("submissions") == 4 &&
                    state.summary().at("inn_payment_pending") == true,
                    "GOLD_RETRY_LOST_LEDGER_OR_FALSE_COMPLETION");
            }
            const auto combat = wvd::games::combat::enable_auto();
            validate(combat);
            require(combat.nodes.at("BackPopup").at("next") == combat.nodes.at("Entry").at("next") &&
                has(combat.nodes.at("Unknown0").at("next"), "BattleEnded") &&
                has(combat.nodes.at("Unknown1").at("next"), "BattleEnded"), "AUTO_COMBAT_TRANSITION_EXIT_MISSING");
            wvd::games::WorldDestination destination{"City_RoyalCityLuknalia", std::nullopt};
            const auto world = wvd::games::navigation::travel_world(destination, wvd::games::navigation::WorldArrival::City);
            validate(world);
            require(has(world.nodes.at("Locate").at("next"), "Story"), "WORLD_LOCATE_STORY_EXIT_MISSING");
            for (int i = 0; i < 5; ++i)
                require(has(world.nodes.at("Click" + std::to_string(i)).at("next"), "Story"), "WORLD_CLICK_STORY_EXIT_MISSING");
            wvd::games::MapTarget target{};
            target.target = "position";
            target.position = wvd::games::TaskPoint{505, 760};
            target.swipes.push_back(std::nullopt);
            target.harken_arrival = true;
            const auto map = wvd::games::navigation::reach_map_target(target, std::nullopt);
            validate(map);
            require(has(map.nodes.at("Moving").at("next"), "HarkenArrived") &&
                has(map.nodes.at("CloseStaleMap").at("next"), "HarkenArrived"), "MAP_LATE_HARKEN_EXIT_MISSING");
            const auto boot = wvd::games::vision::boot_probes(false);
            require(std::find(boot.begin(), boot.end(), wvd::games::vision::outskirts_return_button()) != boot.end(),
                "BOOT_OUTSKIRTS_HANDOFF_MISSING");
            std::ifstream assets_file("resources/authoring/semantic-assets.json"), flows_file("resources/authoring/public-flows.json");
            const auto assets = J::parse(assets_file), flows = J::parse(flows_file);
            J documents = J::object();
            for (const auto &doc : flows) documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const wvd::games::tasks::PublicFlowLibrary library(documents, assets);
            const wvd::games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            validate(wvd::games::navigation::auto_route("dungFlag"));
            for (const auto *locale : {"zh-Hant", "en"}) {
                validate(wvd::games::tasks::leave_bounty_board(library, locale));
                validate(wvd::games::tasks::visit_bounty_board(wvd::games::tasks::BountyVisit::Report,
                    library, documents.at("guild-open-bounty-page"), locale));
            }
            for (const auto &node : documents.at("wheel-open").at("nodes"))
                if (node.at("id") == "Download")
                    require(node.at("parameters").at("postcondition").at("mode") == "not", "DOWNLOAD_SOURCE_IS_NOT_COMPLETION");
            std::cout << "transition contracts: leap, world, map, auto-combat, inn, bounty, boot; no device input\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--fortress-assets") {
            std::ifstream input("resources/authoring/semantic-assets.json");
            const auto catalogue = J::parse(input);
            wvd::authoring::SemanticAssets resources(catalogue);
            using C = wvd::games::tasks::PipelineCompiler;
            for (const auto &[legacy, id] : std::map<std::string, std::string>{
                {"impregnableFortress", "outskirts.fortress"}, {"fortressb1f", "outskirts.fortress.zone1"},
                {"fortressb3f", "outskirts.fortress.zone3"}, {"fortressb7f", "outskirts.fortress.zone7"},
                {"fortressb10f", "outskirts.fortress.zone10"}}) {
                C graph("test.fortress_assets");
                graph.click("Entry", C::image(legacy), C::image(legacy), C::image(legacy), {"Terminal"});
                auto zh = graph.finish(), en = zh;
                wvd::games::tasks::localize_task_assets(zh, catalogue, "zh-Hant");
                wvd::games::tasks::localize_task_assets(en, catalogue, "en");
                const auto image = resources.condition(id, "zh-Hant").at("image").get<std::string>() + ".png";
                if (std::find(zh.images.begin(), zh.images.end(), image) == zh.images.end() ||
                    std::find(zh.images.begin(), zh.images.end(), legacy + ".png") != zh.images.end() ||
                    std::find(en.images.begin(), en.images.end(), legacy + ".png") == en.images.end())
                    throw std::runtime_error("FORTRESS_LOCALE_MAPPING:" + legacy);
            }
            const auto identity = resources.resolve(J{{"mode", "location"}, {"id", 3}}, "zh-Hant");
            std::ifstream flows("resources/authoring/public-flows.json");
            J documents = J::object();
            for (const auto &doc : J::parse(flows))
                documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const wvd::games::tasks::PublicFlowLibrary library(documents, catalogue);
            const wvd::games::tasks::PublicStepScope public_steps([&](const std::string &id, const J &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            const auto back = wvd::games::navigation::return_to_fortress();
            if (identity != wvd::games::vision::fortress_city() ||
                back.nodes.at("Done").dump().find("fortress_city_background") == std::string::npos)
                throw std::runtime_error("FORTRESS_ARRIVAL_MUST_REQUIRE_IDENTITY");
            std::cout << "fortress locale mappings and arrival identity: PASS; no device input\n";
            return 0;
        }
        if (argc == 3 && std::string(argv[1]) == "--roi-review") {
            // 有限的已有现场帧回放；仅走正式识别Service，绝不连接设备或发输入。
            const auto require = [](bool ok, const std::string &message) {
                if (!ok) throw std::runtime_error(message);
            };
            const auto read = [](const char *path) { std::ifstream input(path); return J::parse(input); };
            const auto plan = read(argv[2]);
            const auto catalogue = read("resources/authoring/semantic-assets.json");
            wvd::authoring::SemanticAssets resources(catalogue);
            const auto manifest = read("packs/wvd/manifest.json");
            wvd::recognition::Bundle source{std::filesystem::absolute("packs/wvd"), "roi-review", {}};
            for (const auto &member : manifest.at("files"))
                source.files.push_back({member.at("path").get<std::string>(), member.at("sha256").get<std::string>()});
            // 源包目录还含manifest；识别服务只接受闭合成员集合，按实际配方复制到隔离目录。
            wvd::recognition::Bundle bundle{std::filesystem::absolute(".local") /
                ("roi-recorded-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())), source.revision, {}};
            std::set<std::string> copied;
            std::function<void(const J &)> collect = [&](const J &value) {
                if (value.is_object()) {
                    if (value.contains("image") && value.at("image").is_string()) {
                        const auto selected = wvd::games::vision::resolve_image_source(
                            source, manifest.at("aliases"), value.at("image").get<std::string>());
                        if (copied.insert(selected.relative_path).second) {
                            const auto relative = wvd::platform::path_from_utf8(selected.relative_path);
                            const auto target = bundle.root / relative;
                            std::filesystem::create_directories(target.parent_path());
                            std::filesystem::copy_file(source.root / relative, target);
                            bundle.files.push_back({selected.relative_path, wvd::platform::file_sha256(target)});
                        }
                    }
                    for (const auto &child : value) collect(child);
                } else if (value.is_array()) {
                    for (const auto &child : value) collect(child);
                }
            };
            for (const auto &item : plan) {
                const auto condition = item.contains("resource")
                    ? resources.condition(item.at("resource").get<std::string>(), "zh-Hant") : item.at("condition");
                collect(condition);
                // Composite probes load implicit dependencies too; use the production index.
                wvd::games::tasks::PipelineCompiler compiler("closure.recorded_probe");
                compiler.observe("Entry", condition, {"Terminal"});
                auto graph = compiler.finish();
                wvd::games::tasks::localize_task_assets(graph, catalogue, "zh-Hant");
                for (const auto &image : graph.images) collect(J{{"image", image}});
            }
            wvd::recognition::Service service(bundle, wvd::games::vision::native_handlers(
                manifest.at("aliases"), "zh-Hant"));
            wvd::contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-roi";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision;
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            require(plan.is_array() && plan.size() <= 24, "ROI_REVIEW_PLAN_INVALID");
            for (const auto &item : plan) {
                auto image = cv::imread(item.at("frame").get<std::string>());
                require(!image.empty() && image.cols == 900 && image.rows == 1600, "ROI_REVIEW_FRAME_INVALID");
                if (item.contains("translate")) {
                    const auto delta = item.at("translate");
                    const cv::Mat transform = (cv::Mat_<double>(2, 3) << 1, 0,
                        delta.at(0).get<int>(), 0, 1, delta.at(1).get<int>());
                    cv::Mat shifted;
                    cv::warpAffine(image, shifted, transform, image.size());
                    image = std::move(shifted); // 明确为合成位移，不能声称设备实际发生过。
                }
                if (item.value("erase_actor", false)) image(cv::Rect(0, 0, 250, 155)).setTo(0);
                const auto condition = item.contains("resource")
                    ? resources.condition(item.at("resource").get<std::string>(), "zh-Hant")
                    : item.at("condition");
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                    image.data, image.data + image.total() * image.elemSize());
                wvd::recognition::Request request{"roi.review", "1", {0, 0, 900, 1600},
                    wvd::recognition::CustomParameters{"WvdVision", condition}};
                const auto result = service.evaluate(frame, frame.identity, request);
                const auto expected = item.at("hit").get<bool>()
                    ? wvd::contracts::RecognitionOutcome::Hit : wvd::contracts::RecognitionOutcome::NoHit;
                std::cout << item.at("name").get<std::string>() << ": "
                          << (result.outcome == expected ? "PASS" : "FAIL") << "\n";
                require(result.outcome == expected,
                    "ROI_REVIEW_RESULT:" + result.error_code + ":" + result.evidence.dump());
                if (item.contains("stage"))
                    require(result.evidence.at("evidence").value("stage", std::string{}) == item.at("stage").get<std::string>(),
                        "ROI_REVIEW_STAGE:" + result.evidence.dump());
            }
            return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--bounty") {
            // 只检查本次真实悬赏/委托帧和当前公会编译链，不执行旧全量矩阵。
            const auto read_json = [](const char *path) { std::ifstream in(path); return J::parse(in); };
            const auto catalogue = read_json("resources/authoring/semantic-assets.json");
            const auto documents = read_json("resources/authoring/public-flows.json");
            J library_documents = J::object();
            for (const auto &doc : documents) library_documents[doc.at("flow").at("id").get<std::string>()] = doc;
            const wvd::games::tasks::PublicFlowLibrary library(library_documents, catalogue);
            const auto board = library_documents.at("guild-open-bounty-page");
            const auto report = wvd::games::tasks::visit_bounty_board(
                wvd::games::tasks::BountyVisit::Report, library, board, "zh-Hant");
            wvd::games::tasks::compile_native_program(report, J::object(), "bounty-focused").validate();
            const auto reveal = wvd::games::tasks::visit_bounty_board(
                wvd::games::tasks::BountyVisit::Reveal, library, board, "zh-Hant");
            wvd::games::tasks::compile_native_program(reveal, J::object(), "bounty-reveal-focused").validate();
            if (!report.nodes.contains("RecheckEmpty") || report.nodes.at("PrepareReport")
                    .at("observation_args").dump().find("guild_bounty_card_header") == std::string::npos)
                throw std::runtime_error("BOUNTY_LOADED_PAGE_GUARD_MISSING");
            const auto page = library.resource_condition("guild.bounties.page", "zh-Hant",
                wvd::authoring::ResourceUse::Observation);
            const auto probe_root = std::filesystem::absolute(".local") /
                ("bounty-probe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            std::filesystem::create_directories(probe_root / "image");
            wvd::recognition::Bundle bundle{probe_root, "bounty-focused", {}};
            for (const auto *name : {"guild_bounties_page_zh_hant", "guild_bounty_selected_zh_hant",
                                     "guild_bounty_card_header", "guild_commissions_page_zh_hant"}) {
                const auto member = std::string("image/") + name + ".png";
                std::filesystem::copy_file(std::filesystem::path("packs/wvd") / member, bundle.root / member);
                bundle.files.push_back({member, wvd::platform::file_sha256(bundle.root / member)});
            }
            wvd::recognition::Service service(bundle, wvd::games::vision::native_handlers(J::object(), "zh-Hant"));
            wvd::contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-bounty";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision;
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            const auto evaluate = [&](const cv::Mat &image, wvd::contracts::RecognitionOutcome expected) {
                if (image.empty() || image.cols != 900 || image.rows != 1600) throw std::runtime_error("BOUNTY_FRAME_INVALID");
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                    image.data, image.data + image.total() * image.elemSize());
                wvd::recognition::Request request{"bounty.page", "1", {0, 0, 900, 1600},
                    wvd::recognition::CustomParameters{"WvdVision", page}};
                const auto result = service.evaluate(frame, frame.identity, request);
                if (result.outcome != expected) throw std::runtime_error("BOUNTY_PAGE_RESULT:" + result.error_code + ":" + result.evidence.dump());
            };
            const auto bounty = cv::imread(argv[2]);
            evaluate(bounty, wvd::contracts::RecognitionOutcome::Hit);
            evaluate(cv::imread(argv[3]), wvd::contracts::RecognitionOutcome::NoHit);
            // 显式构造“仅标题存在、列表未加载”的负例，不能冒充现场复现。
            cv::Mat header_only = cv::Mat::zeros(bounty.size(), bounty.type());
            bounty(cv::Rect(0, 0, 900, 200)).copyTo(header_only(cv::Rect(0, 0, 900, 200)));
            evaluate(header_only, wvd::contracts::RecognitionOutcome::NoHit);
            std::cout << "bounty: real wanted Hit, real commissions NoHit, title-only NoHit; report/reveal graphs valid\n";
            return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--movement-frame") {
            using namespace wvd;
            using namespace std::chrono_literals;
            using C = games::tasks::PipelineCompiler;
            using O = contracts::RecognitionOutcome;
            auto image = cv::imread(argv[2], cv::IMREAD_COLOR);
            if (image.empty() || image.cols != 900 || image.rows != 1600)
                throw std::runtime_error("MOVEMENT_FRAME_INVALID");
            const auto manifest = closure::read("packs/wvd/manifest.json");
            recognition::Bundle source{std::filesystem::absolute(argv[3]), "movement-recorded", {}};
            for (const auto &file : std::filesystem::recursive_directory_iterator(source.root)) {
                if (!file.is_regular_file()) continue;
                const auto relative = std::filesystem::relative(file.path(), source.root).generic_u8string();
                source.files.push_back({std::string(reinterpret_cast<const char *>(relative.data()), relative.size()),
                    platform::file_sha256(file.path())});
            }
            const auto aliases = manifest.value("aliases", J::object());
            recognition::Bundle bundle{std::filesystem::absolute(".local") /
                ("movement-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())), source.revision, {}};
            for (const auto &selected : source.files) {
                const auto relative = platform::path_from_utf8(selected.relative_path);
                const auto target = bundle.root / relative;
                std::filesystem::create_directories(target.parent_path());
                std::filesystem::copy_file(source.root / relative, target);
                bundle.files.push_back({selected.relative_path, platform::file_sha256(target)});
            }
            recognition::Service service(bundle, games::vision::native_handlers(aliases, "zh-Hant"));
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-movement";
            frame.identity.foreground_application = "jp.co.drecom.wizardry.daphne";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision;
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            const auto fresh = [&] {
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                    image.data, image.data + image.total() * image.elemSize());
            };
            const auto evaluate = [&](const J &p, O expected) {
                recognition::Request request{"movement", "1", {0, 0, 900, 1600},
                    recognition::CustomParameters{"WvdVision", p}};
                const auto result = service.evaluate(frame, frame.identity, request);
                if (result.outcome != expected)
                    throw std::runtime_error("MOVEMENT_CONTRACT:frame=" + std::to_string(frame.identity.frame_id) + ":" +
                        p.dump() + ":" + result.error_code + ":" + result.evidence.dump());
                return result;
            };
            const J stopped{{"mode", "movement_stopped"}};
            // The false arrival branch still evaluates its movement child, as production all does.
            const J arrival{{"mode", "all"}, {"conditions", J::array({
                stopped, J{{"mode", "template"}, {"image", "mapFlag"}}})}};
            fresh();
            evaluate(stopped, O::NoHit);
            std::this_thread::sleep_for(3100ms);
            evaluate(arrival, O::NoHit);
            evaluate(stopped, O::NoHit); // Waiting on an old frame cannot prove a stop.
            fresh();
            evaluate(arrival, O::NoHit);
            const auto stopped_result = evaluate(stopped, O::Hit);
            service.note_known_scene(stopped_result); // Bust outer result cache, preserve frame evidence.
            evaluate(stopped, O::Hit);
            fresh();
            evaluate(stopped, O::Hit); // A completed stop survives an unchanged fresh frame.
            evaluate(arrival, O::NoHit); // Reverse condition order has the same result.
            image(cv::Rect(650, 25, 225, 225)).setTo(cv::Scalar(255, 255, 255));
            fresh();
            evaluate(arrival, O::NoHit);
            evaluate(stopped, O::NoHit); // Changed minimap is not stopped.
            image = cv::imread(argv[2], cv::IMREAD_COLOR);
            ++frame.identity.action_epoch;
            fresh(); evaluate(stopped, O::NoHit);
            ++frame.identity.connection_generation;
            fresh(); evaluate(stopped, O::NoHit);
            ++frame.identity.generation;
            fresh(); evaluate(stopped, O::NoHit);
            std::this_thread::sleep_for(3100ms);
            fresh(); evaluate(stopped, O::Hit);
            const auto completed_sample = [&] {
                std::this_thread::sleep_for(3100ms);
                fresh(); evaluate(stopped, O::Hit);
            };
            frame.identity.device_id = "recorded-other-device";
            fresh(); evaluate(stopped, O::NoHit);
            completed_sample();
            frame.identity.viewport_id = "900x1600-other-viewport";
            fresh(); evaluate(stopped, O::NoHit);
            completed_sample();
            const auto map_probe = games::vision::resource("dungeon.map.open", "zh-Hant");
            const auto map_source = games::vision::resolve_image_source(source, aliases, map_probe.at("image").get<std::string>());
            const auto map_icon = cv::imread((source.root / map_source.relative_path).string());
            map_icon.copyTo(image(cv::Rect(400, 1480, map_icon.cols, map_icon.rows)));
            fresh(); evaluate(stopped, O::NoHit);
            image = cv::imread(argv[2], cv::IMREAD_COLOR);
            fresh(); evaluate(stopped, O::NoHit); // Closing a map starts a new sampling window.
            // Synthetic overlays use real recorded template pixels; they are not game frames.
            const auto overlay = [&](const char *name, int x, int y) {
                const auto asset = games::vision::resolve_image_source(source, aliases, name);
                const auto pixels = cv::imread((source.root / asset.relative_path).string());
                closure::check(!pixels.empty(), "MOVEMENT_OVERLAY_ASSET_MISSING");
                pixels.copyTo(image(cv::Rect(x, y, pixels.cols, pixels.rows)));
            };
            completed_sample();
            overlay("network_error_zh_hant", 230, 670);
            overlay("network_retry_zh_hant", 320, 850);
            fresh(); evaluate(stopped, O::NoHit);
            image = cv::imread(argv[2], cv::IMREAD_COLOR);
            fresh(); evaluate(stopped, O::NoHit);
            completed_sample();
            overlay("combat_active_zh_hant", 20, 10);
            fresh(); evaluate(stopped, O::NoHit);
            image = cv::imread(argv[2], cv::IMREAD_COLOR);
            fresh(); evaluate(stopped, O::NoHit);
            frame.identity.foreground_application = "launcher";
            fresh(); evaluate(stopped, O::NoHit);
            frame.identity.foreground_application = "jp.co.drecom.wizardry.daphne";
            fresh(); evaluate(stopped, O::NoHit);
            evaluate({{"mode", "movement_stopped"}, {"scope", "other-navigation"}}, O::NoHit);
            struct MovementPorts final : runtime::FlowPorts {
                recognition::Service &service;
                contracts::FrameEnvelope frame;
                std::shared_ptr<const std::vector<std::uint8_t>> pixels;
                unsigned inputs{};
                std::uint64_t recognition_ns{}, recognition_calls{};
                J last_stopped = nullptr;
                MovementPorts(recognition::Service &s, const cv::Mat &image, const std::string &revision)
                    : service(s), pixels(std::make_shared<const std::vector<std::uint8_t>>(
                        image.data, image.data + image.total() * image.elemSize())) {
                    frame.identity = {"recorded-auto-route", "wvd", revision, "900x1600", 1, 0, 0,
                        {900, 1600}, {900, 1600}, {}, "BGR8", 1, "replay", "jp.co.drecom.wizardry.daphne"};
                }
                contracts::FrameEnvelope capture() override {
                    ++frame.identity.frame_id;
                    frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                    frame.raw_bgr = pixels;
                    return frame;
                }
                contracts::Observation recognize(const contracts::FrameEnvelope &f, const recognition::Request &r) override {
                    const auto began = std::chrono::steady_clock::now();
                    auto result = service.evaluate(f, f.identity, r);
                    recognition_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count();
                    ++recognition_calls;
                    if (std::get<recognition::CustomParameters>(r.parameters).parameters.dump().find("movement_stopped") != std::string::npos)
                        last_stopped = {{"frame", f.identity.frame_id}, {"outcome", int(result.outcome)},
                            {"parameters", std::get<recognition::CustomParameters>(r.parameters).parameters},
                            {"evidence", result.evidence}};
                    return result;
                }
                runtime::Submission submit(const contracts::Command &, const contracts::Observation &,
                    const contracts::Observation &, contracts::Box, const std::string &) override {
                    ++inputs;
                    return {runtime::SubmissionState::Accepted, ++frame.identity.action_epoch, std::chrono::steady_clock::now(), {}};
                }
                runtime::OperationResult operate(const std::string &, const J &, const std::optional<contracts::FrameEnvelope> &,
                    const std::optional<contracts::Observation> &, const std::string &) override { return {runtime::OperationState::Done}; }
                bool cancelled() const override { return false; }
            } ports(service, image, bundle.revision);
            J documents = J::object();
            for (const auto &entry : closure::read("resources/authoring/public-flows.json"))
                documents[entry.at("flow").at("id").get<std::string>()] = entry;
            const games::tasks::PublicFlowLibrary library(documents, closure::read("resources/authoring/semantic-assets.json"));
            const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &args) {
                return library.compile_step(id, args, "zh-Hant");
            });
            C graph("movement.recorded");
            const auto route = graph.define_child("Route", games::navigation::auto_route("mark_auto"));
            graph.call_child("Entry", route, {"Done"}, {{"stopped", {"Done"}},
                {"encounter", {"Unexpected"}}, {"blocked", {"Unexpected"}}});
            graph.recovery("Unexpected", "MOVEMENT_RECORDING_UNEXPECTED_ENCOUNTER");
            graph.route("Done", {"Terminal"});
            auto program = games::tasks::compile_native_program(graph.finish(), J::object(), "movement-recorded");
            // Real OCR-backed guards consumed almost all of the former 15s harness
            // window before the first stop sample. Production budgets are unchanged.
            runtime::FlowExecutor executor(program, ports, 35s);
            runtime::TickResult outcome;
            do {
                outcome = executor.tick();
                if (outcome.state == runtime::TickState::Waiting) std::this_thread::sleep_until(outcome.wake_at);
            } while (outcome.state == runtime::TickState::Progress || outcome.state == runtime::TickState::Waiting);
            closure::check(outcome.state == runtime::TickState::Completed && ports.inputs >= 1 && ports.inputs <= 2,
                "MOVEMENT_REAL_ROUTE:" + outcome.code + ":" + executor.progress_snapshot().dump() +
                ":inputs=" + std::to_string(ports.inputs) + ":stopped=" + ports.last_stopped.dump());
            std::cout << "movement: real frame and auto-route executor, cross-composite/cross-frame stop, motion/device/viewport/context/map/network/combat negatives PASS; device transport isolated; recognition_calls="
                << ports.recognition_calls << "; recognition_ms=" << ports.recognition_ns / 1000000 << '\n';
            return 0;
        }
        if ((argc == 6 || argc == 7) && std::string(argv[1]) == "--combat-progress-contract") {
            using namespace closure;
            const auto cases = read("tests/fixtures/combat-progress/cases.json");
            for (int i = 0; i < 3; ++i)
                check(platform::file_sha256(argv[i + 2]) == cases.at(i).at("sha256").get<std::string>(), "PROGRESS_FIXTURE_CHANGED");
            const auto first = cv::imread(argv[2], cv::IMREAD_COLOR);
            const auto idle = cv::imread(argv[3], cv::IMREAD_COLOR);
            const auto advanced = cv::imread(argv[4], cv::IMREAD_COLOR);
            std::vector<cv::Mat> glow_frames;
            for (std::size_t i = 3; i < cases.size(); ++i) {
                const auto path = cases.at(i).at("frame").get<std::string>();
                check(platform::file_sha256(path) == cases.at(i).at("sha256").get<std::string>(), "PROGRESS_GLOW_FIXTURE_CHANGED");
                auto pixels = cv::imread(path, cv::IMREAD_COLOR);
                check(!pixels.empty() && pixels.size() == cv::Size(900,1600), "PROGRESS_GLOW_FRAME_INVALID");
                glow_frames.push_back(std::move(pixels));
            }
            check(glow_frames.size() == 2, "PROGRESS_GLOW_PAIR_REQUIRED");
            for (const auto *pixels : {&first, &idle, &advanced})
                check(!pixels->empty() && pixels->size() == cv::Size(900, 1600), "PROGRESS_FRAME_INVALID");
            const auto profile = argc == 7 ? read(argv[6]).at("values") :
                storage::LegacyConfigImporter(read("packs/wvd/parameters/legacy-config-fields.json"))
                    .parse({{"GENERAL", J::object()}}).values;
            J documents = J::object();
            for (const auto &document : read("resources/authoring/public-flows.json"))
                documents[document.at("flow").at("id").get<std::string>()] = document;
            const games::tasks::PublicFlowLibrary library(documents, read("resources/authoring/semantic-assets.json"));
            const games::tasks::PublicStepScope public_steps([&](const auto &id, const auto &arguments) {
                return library.compile_step(id, arguments, "zh-Hant");
            });
            const auto graph = games::combat::take_turn(profile, {});
            auto probe = graph.nodes.at("AnimationWait").at("operation_args").at("progress").at("parameters");
            const auto owned = std::filesystem::absolute(argv[5]);
            const auto root = owned / "progress-service";
            check(!std::filesystem::exists(root), "PROGRESS_TEST_ROOT_MUST_BE_NEW");
            std::filesystem::create_directories(root / "image");
            recognition::Bundle bundle{root, "combat-progress-test", {}};
            for (const std::string member : {"image/inn_leave_zh_hant.png", "image/combatSpd.png",
                                             "image/combatSpd_DHI.png", "image/combat_speed_on_zh_hant.png"}) {
                std::filesystem::copy_file(std::filesystem::path("packs/wvd") / member, root / member);
                bundle.files.push_back({member, platform::file_sha256(root / member)});
            }
            recognition::Service service(bundle, games::vision::native_handlers(J::object(), "zh-Hant"));
            contracts::FrameEnvelope frame;
            frame.identity.device_id = "isolated-combat-progress";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = "combat-progress-test";
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = frame.identity.connection_generation = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900,1600};
            const auto fresh = [&](const cv::Mat &pixels) {
                ++frame.identity.frame_id;
                frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                    pixels.data, pixels.data + pixels.total() * pixels.elemSize());
            };
            const auto evaluate = [&](const J &parameters) {
                recognition::Request request{"combat-progress", "1", {0,0,900,1600},
                    recognition::CustomParameters{"WvdVision", parameters}};
                return service.evaluate(frame, frame.identity, request);
            };
            using O = contracts::RecognitionOutcome;
            // Verify the compiled probes through the real recognizer, including an
            // identical icon outside the control strip which cannot authorize a tap.
            for (const auto *name : {"Speed","SpeedAlt"}) {
                std::set<std::string> found;
                auto inspect = [&](auto &&self, const J &v) -> void {
                    if (v.is_object() && v.value("mode","")=="template") {
                        const auto image=v.value("image","");
                        if (image=="combatSpd" || image=="combatSpd_DHI") {
                            check(v.at("roi")==J::array({0,930,120,210}) && v.at("threshold")==.8,
                                  "COMBAT_SPEED_ROI_OR_THRESHOLD");
                            found.insert(image);
                        }
                    }
                    if(v.is_structured()) for(const auto &child:v) self(self,child);
                };
                inspect(inspect,graph.nodes.at(name));
                check(found.size()==2,"COMBAT_SPEED_PROBES_MISSING");
                const auto &params = graph.nodes.at(name).at("operation_args").at("target_recognition").at("parameters");
                const auto icon = cv::imread((root / "image" / (params.at("image").get<std::string>() + ".png")).string());
                check(!icon.empty(), "SPEED_ICON_MISSING");
                auto scene = first.clone();
                icon.copyTo(scene(cv::Rect{420, 600, icon.cols, icon.rows}));
                fresh(scene);
                check(evaluate(params).outcome == O::NoHit, "SPEED_OUTSIDE_STRIP_ACCEPTED");
                icon.copyTo(scene(cv::Rect{21, 1010, icon.cols, icon.rows}));
                fresh(scene);
                const auto recognized = evaluate(params);
                check(recognized.outcome == O::Hit && recognized.box && recognized.box->x == 21 &&
                    recognized.box->y == 1010, "SPEED_BUTTON_NOT_LOCATED");
                check(recognized.evidence.at("evidence").at("resources")
                          .at("estimated_workspace_bytes").get<std::uint64_t>() < (3ULL << 20),
                      "SPEED_MATCH_FULL_FRAME_WORKSPACE");
            }
            const auto &speed_on = graph.nodes.at("SpeedZh").at("operation_args").at("postcondition")
                .at("parameters").at("conditions").at(0).at("conditions").at(1);
            for (const auto *pixels : std::initializer_list<const cv::Mat *>{&first, &idle, &advanced, &glow_frames.front(), &glow_frames.back()}) {
                fresh(*pixels);
                check(evaluate(speed_on).outcome == O::Hit, "RECORDED_SPEED_BUTTON_MISSING");
            }
            auto baseline = probe; baseline["reset"] = true;
            fresh(first);
            check(evaluate(baseline).outcome == O::Hit, "PROGRESS_BASELINE");
            std::this_thread::sleep_for(1100ms); fresh(idle);
            const auto unchanged = evaluate(probe);
            check(unchanged.outcome == O::NoHit,
                "IDLE_GLOW_MUST_NOT_RENEW_BATTLE_PROGRESS:" + unchanged.evidence.dump());
            fresh(glow_frames.front()); check(evaluate(baseline).outcome == O::Hit, "HUD_GLOW_BASELINE");
            std::this_thread::sleep_for(1100ms); fresh(glow_frames.back());
            const auto hud_glow = evaluate(probe);
            check(hud_glow.outcome == O::NoHit,
                "HUD_HIGHLIGHT_MUST_NOT_RENEW_PROGRESS:" + hud_glow.evidence.dump());
            std::this_thread::sleep_for(1100ms);
            check(evaluate(probe).outcome == O::NoHit, "OLD_FRAME_MUST_NOT_GAIN_PROGRESS");
            fresh(advanced);
            check(evaluate(probe).outcome == O::Hit, "REAL_PARTY_CHANGE_MUST_RENEW_PROGRESS");
            std::this_thread::sleep_for(1100ms); fresh(first);
            check(evaluate(baseline).outcome == O::Hit, "PROGRESS_RESET");
            auto actor_changed = first.clone();
            first(cv::Rect{40,165,48,48}).copyTo(actor_changed(cv::Rect{45,60,48,48}));
            std::this_thread::sleep_for(1100ms); fresh(actor_changed);
            check(evaluate(probe).outcome == O::Hit, "ACTOR_CHANGE_MUST_RENEW_PROGRESS");
            fresh(first); check(evaluate(baseline).outcome == O::Hit, "COSMETIC_BASELINE");
            auto queue_animation = first.clone();
            cv::RNG random(42);
            random.fill(queue_animation(cv::Rect{15,155,145,690}), cv::RNG::UNIFORM, 0, 256);
            std::this_thread::sleep_for(1100ms); fresh(queue_animation);
            check(evaluate(probe).outcome == O::NoHit, "FUTURE_QUEUE_ANIMATION_IS_NOT_TURN_PROGRESS");
            cv::Mat brightness;
            first.convertTo(brightness, CV_8UC3, .9, 8);
            std::this_thread::sleep_for(1100ms); fresh(brightness);
            check(evaluate(probe).outcome == O::NoHit, "UNIFORM_LIGHT_CHANGE_IS_NOT_TURN_PROGRESS");
            recognition::Request restricted{"combat-progress", "1", {15,40,145,800},
                recognition::CustomParameters{"WvdVision", probe}};
            const auto outside = service.evaluate(frame, frame.identity, restricted);
            check(outside.outcome == O::Error && outside.error_code.find("WVD_ROI_OUTSIDE_SCOPE") != std::string::npos,
                "COMBAT_PROGRESS_MUST_NOT_READ_OUTSIDE_SCOPE");
            fresh(first); check(evaluate(baseline).outcome == O::Hit, "STALLED_BASELINE");
            const auto began = std::chrono::steady_clock::now();
            const J stalled{{"mode", "combat_stalled"}};
            unsigned samples{};
            while (std::chrono::steady_clock::now() - began < 61s) {
                std::this_thread::sleep_for(1050ms); ++samples;
                fresh(samples % 4 == 0 ? first : samples % 4 == 1 ? idle : glow_frames.at(samples % 4 - 2));
                check(evaluate(probe).outcome == O::NoHit, "COSMETIC_ANIMATION_RENEWED_TIMEOUT");
                const auto result = evaluate(stalled);
                check(result.outcome != O::Error, "STALLED_PROBE_ERROR");
                if (std::chrono::steady_clock::now() - began < 59s)
                    check(result.outcome == O::NoHit, "PREMATURE_COMBAT_STALL");
            }
            check(evaluate(stalled).outcome == O::Hit, "SIXTY_SECOND_STALL_NOT_OBSERVED");
            std::ofstream(owned / "combat-progress.json") << J{
                {"scope","production combat factory + real Service + recorded idle/changed frames; no device"},
                {"samples",samples}, {"idle_glow_rejected",true}, {"hud_highlight_rejected",true}, {"party_change_observed",true},
                {"actor_change_observed",true}, {"sixty_second_stall_observed",true}}.dump(2);
            std::cout << "combat progress: recorded idle glow ignored, actor/stats change accepted, real60s deadline PASS\n";
            return 0;
        }
        if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--temporal") {
            // 只复核本次时序探针的正式Service契约，不运行历史作者图矩阵。
            const auto image = cv::imread(argv[2], cv::IMREAD_COLOR);
            if (image.empty() || image.cols != 900 || image.rows != 1600)
                throw std::runtime_error("TEMPORAL_FRAME_INVALID");
            const auto root = std::filesystem::absolute(".local") /
                ("temporal-probe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            const std::string member = "image/inn_leave_zh_hant.png";
            std::filesystem::create_directories(root / "image");
            std::filesystem::copy_file(std::filesystem::path("packs/wvd") / member, root / member);
            wvd::recognition::Service service({root, "temporal", {{member, wvd::platform::file_sha256(root / member)}}},
                wvd::games::vision::native_handlers(J::object(), "zh-Hant"));
            wvd::contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-temporal";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = "temporal";
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = frame.identity.frame_id = 1;
            frame.identity.raw_size = frame.identity.recognition_size = {900, 1600};
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                image.data, image.data + image.total() * image.elemSize());
            using O = wvd::contracts::RecognitionOutcome;
            const auto check_probe = [&](const J &p, O expected) {
                wvd::recognition::Request request{"temporal", "1", {0, 0, 900, 1600},
                    wvd::recognition::CustomParameters{"WvdVision", p}};
                const auto observed = service.evaluate(frame, frame.identity, request);
                if (observed.outcome != expected)
                    throw std::runtime_error("TEMPORAL_CONTRACT:" + observed.error_code + ":" + p.dump());
            };
            J progress{{"mode", "region_changed"}, {"channel", "combat"},
                {"roi", {15, 40, 145, 800}}, {"reset", true}};
            check_probe(progress, O::Hit);
            progress.erase("reset");
            check_probe(progress, O::NoHit);
            const J quiet{{"mode", "region_quiet"}, {"roi", {695, 930, 100, 65}}, {"settle_ms", 250}};
            check_probe(quiet, O::NoHit);
            std::this_thread::sleep_for(std::chrono::milliseconds{300});
            check_probe(quiet, O::NoHit); // 同一旧帧等待不能变成静止证据。
            ++frame.identity.frame_id;
            frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
            check_probe(quiet, O::Hit);
            check_probe(quiet, O::Hit); // 输入前复核保持一致。
            if (argc == 4) {
                // Two recorded views at the same position under different illumination.
                const auto lit = cv::imread(argv[3], cv::IMREAD_COLOR);
                const cv::Rect map(650, 25, 225, 225);
                if (lit.size() != image.size() || cv::norm(image(map), lit(map), cv::NORM_L1) < map.area() * 15)
                    throw std::runtime_error("TEMPORAL_LIGHTING_PAIR_INVALID");
                const auto publish_frame = [&](const cv::Mat &pixels) {
                    ++frame.identity.frame_id;
                    frame.identity.captured_at = frame.identity.capture_finished_at = std::chrono::steady_clock::now();
                    frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                        pixels.data, pixels.data + pixels.total() * pixels.elemSize());
                };
                J sample{{"mode", "region_changed"}, {"channel", "navigation"},
                    {"roi", {650,25,225,225}}, {"reset", true}};
                publish_frame(image);
                check_probe(sample, O::Hit);
                sample.erase("reset");
                sample["mode"] = "region_stalled";
                for (int i = 1; i <= 12; ++i) {
                    std::this_thread::sleep_for(std::chrono::seconds{5});
                    publish_frame(i % 2 ? lit : image);
                    check_probe(sample, i < 12 ? O::NoHit : O::Hit);
                }
                auto moved = image.clone();
                image(cv::Rect(642,25,225,225)).copyTo(moved(map));
                std::this_thread::sleep_for(std::chrono::milliseconds{1100});
                publish_frame(moved);
                check_probe(sample, O::NoHit);
                std::cout << "minimap: 60s lighting-only stall and displacement reset passed\n";
            }
            std::cout << "temporal: baseline box, fresh-frame settling and same-frame recheck passed\n";
            return 0;
        }
        for (const auto &point : {wvd::games::TaskPoint{505, 760},
                                  wvd::games::TaskPoint{506, 821}}) {
            wvd::games::MapTarget target;
            target.target = "position";
            target.hint = wvd::games::MapTarget::Hint::Position;
            target.position = point;
            target.swipes = {wvd::games::TaskSwipe{{100, 1200}, {700, 250}}};
            target.harken_arrival = point[1] == 821;
            const auto map = wvd::games::navigation::reach_map_target(target, "B2FTemple");
            const auto &move = map.nodes.at("AutoMove").at("operation_args");
            const auto recognition = move.at("target_recognition").dump();
            if (!move.at("use_target_center").get<bool>() ||
                move.at("command").contains("x") ||
                recognition.find("AutoMove") == std::string::npos ||
                recognition.find("\"threshold\":0.8") == std::string::npos ||
                recognition.find("\"roi\":[" + std::to_string(point[0] - 116) + "," +
                                 std::to_string(point[1] - 200)) == std::string::npos ||
                move.at("postcondition").dump().find("combat_active") == std::string::npos ||
                map.nodes.contains("HarkenArrived") != target.harken_arrival ||
                (target.harken_arrival && move.at("postcondition").dump().find("harken_floor_return_zh_hant") == std::string::npos))
                throw std::runtime_error("MAP_AUTOMOVE_POPUP_GUARD_INVALID");
        }
        const wvd::games::WvdQuestDefinition scorpion{"Scorpionesses", "quest", J::object()};
        const auto scorpion_route = wvd::games::tasks::scorpion_plan(scorpion, false, "zh-Hant");
        const auto &scorpion_exit = scorpion_route.route().back();
        if (scorpion_route.route().size() != 2 || scorpion_exit.target != "dungFlag" ||
            scorpion_exit.position || !scorpion_exit.harken_arrival)
            throw std::runtime_error("SCORPION_EXIT_MUST_USE_SHORTCUT");
        const J route_profile{{"WHO_WILL_OPEN_IT", 0}, {"QUICK_DISARM_CHEST", false},
            {"MAX_TRY_LIMIT", 10}, {"BYPASS_THE_WALL", false},
            {"TASK_POINT_STRATEGY", J::object()}, {"STRATEGY", J::array()}};
        const auto scorpion_dungeon = wvd::games::tasks::traverse_dungeon(
            scorpion_route, route_profile, {}, false);
        if (!scorpion_dungeon.nodes.contains("Route1_Choose") ||
            scorpion_dungeon.nodes.contains("Route1_Search0") ||
            scorpion_dungeon.nodes.at("Route1_Choose").at("operation_args")
                .at("target_recognition").dump().find("dungFlag") == std::string::npos ||
            scorpion_dungeon.nodes.at("Confirm1").at("observation_args").dump()
                .find("harken_floor_return_zh_hant") == std::string::npos)
            throw std::runtime_error("SCORPION_EXIT_GRAPH_NOT_SHORTCUT_TO_HARKEN");
        scorpion_dungeon.validate();
        const auto harken_exit = wvd::games::navigation::leave_harken();
        const auto &return_post = harken_exit.nodes.at("Outskirts").at("operation_args").at("postcondition");
        if (harken_exit.nodes.at("Entry").at("next").front() != "Story" ||
            return_post.dump().find("story_auto_control") == std::string::npos ||
            return_post.dump().find("chest_reward_advance") == std::string::npos ||
            !harken_exit.nodes.at("Story").at("operation_args").at("use_target_center").get<bool>() ||
            harken_exit.nodes.at("Story").at("next").back() != "Entry")
            throw std::runtime_error("HARKEN_RETURN_STORY_HANDOFF_MISSING");
        harken_exit.validate();
        wvd::games::tasks::PipelineCompiler network_parent("network-parent");
        network_parent.fixed_click("Entry", {{"mode", "template"}, {"image", "ruins"}},
            {{"mode", "template"}, {"image", "cursedWheel"}}, {450, 600}, {"Terminal"});
        const auto with_network = wvd::games::recovery::with_boot_recovery(network_parent.finish(), false);
        const auto network_program = wvd::games::tasks::compile_native_program(with_network, J::object(), "network-test");
        const auto &parent_await = network_program.definitions.at("Entry").steps.at("Task_Entry@await");
        if (parent_await.event_policy.size() != 3 || parent_await.event_policy.front().id != "wvd-network-retry" ||
            parent_await.event_policy.front().category != wvd::workflow::EventClass::Exception ||
            parent_await.event_policy.front().resume != wvd::workflow::ResumeMode::Reobserve ||
            parent_await.event_policy.back().category != wvd::workflow::EventClass::Special)
            throw std::runtime_error("NETWORK_EVENT_AWAIT_NOT_CONNECTED");
        if (argc == 2 && std::string(argv[1]) == "--dispatch") {
            std::cout << "deferred network observer compiled\n";
            auto turn_profile = route_profile;
            turn_profile["STRATEGY"] = J::array({J{{"group_name", "技能检查"}, {"skill_settings", J::array({
                J{{"role_var", ""}, {"skill_var", "左上技能"}, {"skill_lvl", 5}, {"target_var", "next"}}
            })}}});
            const auto turn = wvd::games::combat::take_turn(turn_profile, {});
            turn.validate();
            std::cout << "normal combat turn compiled\n";
            if (turn.nodes.at("Prepare").at("observation_args").dump().find("blocking_screen") != std::string::npos ||
                !turn.nodes.at("Interrupt").value("unexpected_only", false) ||
                turn.nodes.at("Prepare").at("check_group") != "combat")
                throw std::runtime_error("NORMAL_TURN_STILL_SCANS_BLOCKING_SCREENS");
            for (const auto &[name, node] : turn.nodes.items()) {
                if (node.value("unexpected_only", false) || node.value("binding", "") == "RequireRecovery") continue;
                for (const auto *field : {"observation_args", "operation_args"})
                    if (node.contains(field) && node.at(field).dump().find("blocking_screen") != std::string::npos)
                        throw std::runtime_error("NORMAL_SKILL_PHASE_STILL_SCANS_EXCEPTIONS:" + name);
            }
            const auto compiled = wvd::games::tasks::compile_native_program(
                wvd::games::recovery::with_boot_recovery(scorpion_dungeon, false), J::object(), "dispatch-test");
            compiled.validate();
            for (const auto &[id, definition] : compiled.definitions)
                for (const auto &[name, node] : definition.steps)
                    if (name.starts_with("Task_") && (node.check_group == "combat" || node.check_group == "chest")) {
                        for (const auto &rule : node.event_policy)
                            if (rule.id.starts_with("wvd-") && rule.category == wvd::workflow::EventClass::Overlay)
                                throw std::runtime_error("BUSINESS_DOMAIN_HAS_PROACTIVE_EXCEPTION_SCAN:" + name);
                    }
            std::cout << "production compiler: combat/chest groups, deferred handlers and await scopes passed\n";
            return 0;
        }
        const bool network_sample = argc == 3 && std::string(argv[1]) == "--network";
        const bool skill_sample = argc == 3 && std::string(argv[1]) == "--skill";
        wvd::games::tasks::PipelineCompiler skill_probes("skill-probes");
        skill_probes.observe("Entry", {{"mode", "any"}, {"conditions", {
            {{"mode", "skill_level"}, {"level", 1}},
            {{"mode", "skill_level"}, {"level", 3}, {"selected", true}},
            {{"mode", "skill_level"}, {"level", 5}, {"selected", true}}}}}, {"Terminal"});
        const auto skill_samples = skill_probes.finish();
        // 可选现场帧验证只读正式资源包，不需要设备输入或改写用户数据。
        if (argc == 2 || network_sample || skill_sample) {
            const auto image = cv::imread(argv[network_sample || skill_sample ? 2 : 1], cv::IMREAD_COLOR);
            if (image.empty() || image.cols != 900 || image.rows != 1600)
                throw std::runtime_error("HARKEN_STORY_SAMPLE_INVALID");
            std::ifstream input("packs/wvd/manifest.json");
            J manifest;
            input >> manifest;
            wvd::recognition::Bundle bundle{std::filesystem::absolute("packs/wvd"),
                manifest.at("revision"), {}};
            for (const auto &member : manifest.at("files"))
                bundle.files.push_back({member.at("path"), member.at("sha256")});
            const auto sample_root = std::filesystem::absolute(".local") /
                ("test-harken-story-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            wvd::recognition::Bundle sample_bundle{sample_root, bundle.revision, {}};
            std::set<std::string> copied;
            for (const auto &name : skill_sample ? skill_samples.images : network_sample ? with_network.images : harken_exit.images) {
                const auto selected = wvd::games::vision::resolve_image_source(
                    bundle, manifest.value("aliases", J::object()), name);
                if (!copied.insert(selected.relative_path).second) continue;
                const auto target = sample_root / selected.relative_path;
                std::filesystem::create_directories(target.parent_path());
                if (bundle.lease) bundle.lease->copy_member(selected.relative_path, target);
                else std::filesystem::copy_file(bundle.root / selected.relative_path, target);
                sample_bundle.files.push_back({selected.relative_path, wvd::platform::file_sha256(target)});
            }
            auto service = std::make_unique<wvd::recognition::Service>(sample_bundle,
                wvd::games::vision::native_handlers(manifest.value("aliases", J::object()), "zh-Hant"));
            wvd::contracts::FrameEnvelope frame;
            frame.identity.device_id = "recorded-harken-story";
            frame.identity.game_id = "wvd";
            frame.identity.pack_revision = bundle.revision;
            frame.identity.viewport_id = "900x1600";
            frame.identity.generation = 1;
            frame.identity.frame_id = 1;
            frame.identity.raw_size = {900, 1600};
            frame.identity.recognition_size = frame.identity.raw_size;
            frame.identity.captured_at = std::chrono::steady_clock::now();
            frame.identity.capture_finished_at = frame.identity.captured_at;
            frame.raw_bgr = std::make_shared<const std::vector<std::uint8_t>>(
                image.data, image.data + image.total() * image.elemSize());
            const auto checks = skill_sample ? std::vector<std::pair<J, wvd::contracts::RecognitionOutcome>>{
                {J{{"mode", "skill_level"}, {"level", 1}}, wvd::contracts::RecognitionOutcome::Hit},
                {J{{"mode", "skill_level"}, {"level", 5}}, wvd::contracts::RecognitionOutcome::Hit},
                {J{{"mode", "skill_level"}, {"level", 3}, {"selected", true}}, wvd::contracts::RecognitionOutcome::Hit},
                {J{{"mode", "skill_level"}, {"level", 5}, {"selected", true}}, wvd::contracts::RecognitionOutcome::NoHit}}
                : network_sample ? std::vector<std::pair<J, wvd::contracts::RecognitionOutcome>>{
                {wvd::games::vision::network_prompt_zh_hant(), wvd::contracts::RecognitionOutcome::Hit},
                {wvd::games::vision::network_retry_prompt(), wvd::contracts::RecognitionOutcome::Hit},
                {wvd::games::vision::network_retry_button_zh_hant(), wvd::contracts::RecognitionOutcome::Hit}}
                : std::vector<std::pair<J, wvd::contracts::RecognitionOutcome>>{
                {harken_exit.nodes.at("Story").at("observation_args"), wvd::contracts::RecognitionOutcome::Hit},
                {harken_exit.nodes.at("City").at("observation_args"), wvd::contracts::RecognitionOutcome::NoHit},
                {return_post.at("parameters"), wvd::contracts::RecognitionOutcome::Hit}};
            for (const auto &[condition, expected] : checks) {
                const wvd::recognition::Request request{"custom", "recorded-harken-story", {0, 0, 900, 1600},
                    wvd::recognition::CustomParameters{"WvdVision", condition}};
                const auto observed = service->evaluate(frame, frame.identity, request);
                if (observed.outcome != expected)
                    throw std::runtime_error("HARKEN_STORY_SAMPLE_MISMATCH:" + observed.error_code);
            }
            service.reset();
            std::cout << (skill_sample ? "recorded skill detail: level 1/5 Hit, selected 3 Hit, selected 5 NoHit\n"
                          : network_sample ? "recorded network popup: prompt Hit, retry Hit, await event connected\n"
                                        : "recorded harken story: story Hit, city NoHit, return post Hit\n");
            if (sample_root.parent_path() != std::filesystem::absolute(".local"))
                throw std::runtime_error("HARKEN_STORY_TEST_PATH_INVALID");
            std::filesystem::remove_all(sample_root);
        }
        J special_profile{{"LANGUAGE", "zh_CN"}, {"TASK_SPECIFIC_CONFIG", false},
            {"DEFAULT_OVERALL_STRATEGY", "普通方案"},
            {"STRATEGY", J::array({J{{"group_name", "普通方案"}, {"skill_settings", J::array()}},
                                   J{{"group_name", "特殊方案"}, {"skill_settings", J::array()}}})},
            {"TASK_POINT_STRATEGY", {{"special_combat", {{"skull", true}, {"portrait", true},
                {"portrait_image", "combat_scorpion_portrait"}, {"normal_strategy", "普通方案"},
                {"special_strategy", "特殊方案"}}}}}};
        wvd::games::CombatStrategy selected(special_profile);
        selected.reload(0);
        selected.begin_encounter(false);
        if (selected.summary().at("current").at("group_name") != "普通方案")
            throw std::runtime_error("SPECIAL_COMBAT_NORMAL_STRATEGY_INVALID");
        selected.begin_encounter(true);
        if (selected.summary().at("current").at("group_name") != "特殊方案")
            throw std::runtime_error("SPECIAL_COMBAT_BOSS_STRATEGY_INVALID");
        const auto both = wvd::games::combat::fight_encounter(special_profile, {});
        const auto special_condition = both.nodes.at("Special").at("observation_args").dump();
        if (!both.nodes.contains("WaitingForMenu") ||
            special_condition.find("combat_special_skull") == std::string::npos ||
            special_condition.find("combat_scorpion_portrait") == std::string::npos ||
            special_condition.find("\"mode\":\"any\"") == std::string::npos)
            throw std::runtime_error("SPECIAL_COMBAT_OR_BRANCH_INVALID");
        special_profile["TASK_POINT_STRATEGY"]["special_combat"]["portrait"] = false;
        const auto skull_only = wvd::games::combat::fight_encounter(special_profile, {});
        if (skull_only.nodes.at("Special").at("observation_args").dump().find("combat_scorpion_portrait") != std::string::npos)
            throw std::runtime_error("SPECIAL_COMBAT_SKULL_ONLY_INVALID");
        special_profile["TASK_POINT_STRATEGY"]["special_combat"]["portrait"] = true;
        special_profile["TASK_POINT_STRATEGY"]["special_combat"]["skull"] = false;
        const auto portrait_only = wvd::games::combat::fight_encounter(special_profile, {});
        if (portrait_only.nodes.at("Special").at("observation_args").dump().find("combat_special_skull") != std::string::npos)
            throw std::runtime_error("SPECIAL_COMBAT_PORTRAIT_ONLY_INVALID");
        special_profile["TASK_POINT_STRATEGY"]["special_combat"]["portrait"] = false;
        const auto legacy = wvd::games::combat::fight_encounter(special_profile, {});
        if (legacy.nodes.contains("Special") || !legacy.nodes.contains("Observed"))
            throw std::runtime_error("SPECIAL_COMBAT_DISABLED_CHANGED_ENTRY");
        J document{{"schema", 1},
            {"flow", {{"id", "slot-six"}, {"name", "Slot six"}, {"description", ""}}},
            {"entry", "Slot"},
            {"nodes", J::array({
                J{{"id", "Slot"}, {"type", "slot"}, {"name", "Slot"},
                  {"parameters", {{"name", "extra"}, {"calls", J::array({
                      J{{"flow_id", "shared"}}, J{{"flow_id", "shared"}}})}}},
                  {"repeat_limit", 6}},
                J{{"id", "Done"}, {"type", "end"}, {"name", "Done"},
                  {"parameters", {{"outcome", "success"}}}}})},
            {"edges", J::array({J{{"id", "slot_done"}, {"from", "Slot"},
                {"to", "Done"}, {"outcome", "success"}, {"order", 0}}})},
            {"layout", {{"nodes", J::array({J{{"node_id", "Slot"}, {"x", 40}, {"y", 100}},
                J{{"node_id", "Done"}, {"x", 300}, {"y", 100}}})},
                {"viewport", {{"x", 0}, {"y", 0}, {"zoom", 1}}}}},
            {"execution", {{"time_limit_ms", 30000}}}};
        int resolutions = 0;
        const auto compiled = wvd::games::tasks::compile_author_workflow(
            document, {}, [&](const J &) {
                ++resolutions;
                wvd::games::tasks::PipelineCompiler child("test.shared");
                child.route("Entry", {"Terminal"});
                return wvd::games::tasks::AuthorWorkflowCompilation{child.finish()};
            });
        auto program = wvd::games::tasks::compile_native_program(
            compiled.workflow, compiled.source_paths, "slot-six-native");
        program.validate();
        const auto &root = program.definitions.at(program.root_definition);
        if (resolutions != 2 || root.steps.at("Author_Slot").max_hit != 6 ||
            root.steps.at("Author_Slot_Call0").max_hit != 6 ||
            root.steps.at("Author_Slot_Call1").max_hit != 6 ||
            program.definitions.size() != 3)
            throw std::runtime_error("NATIVE_SLOT_CALL_SCOPE_INVALID");
        const auto &first = std::get<wvd::workflow::Call>(
            root.steps.at("Author_Slot_Call0").data);
        const auto &second = std::get<wvd::workflow::Call>(
            root.steps.at("Author_Slot_Call1").data);
        if (first.definition == second.definition ||
            !program.definitions.contains(first.definition) ||
            !program.definitions.contains(second.definition))
            throw std::runtime_error("NATIVE_SLOT_CALL_SHARED_COUNTERS");
        std::ifstream flows("resources/authoring/public-flows.json");
        std::ifstream resources("resources/authoring/semantic-assets.json");
        if (!flows || !resources) throw std::runtime_error("AUTHOR_RESOURCE_SOURCE_MISSING");
        J documents = J::object(), entries, catalogue;
        flows >> entries;
        resources >> catalogue;
        wvd::authoring::SemanticAssets semantic(catalogue);
        const auto open = wvd::games::vision::chest_open_probes();
        const auto stages = wvd::games::vision::chest_stage_probes();
        const auto boot = wvd::games::vision::boot_probes(false);
        if (open.at(1) != semantic.condition("chest.open.option", "zh-Hant") ||
            stages.back() != semantic.condition("chest.reward.page", "") ||
            std::find(boot.begin(), boot.end(), semantic.condition("guild.commissions.page", "zh-Hant")) == boot.end() ||
            std::find(boot.begin(), boot.end(), semantic.condition("guild.bounties.page", "zh-Hant")) == boot.end())
            throw std::runtime_error("NATIVE_SEMANTIC_PROBES_DIVERGED");
        for (const auto &entry : entries)
            documents[entry.at("flow").at("id").get<std::string>()] = entry;
        const auto &wheel = documents.at("wheel-select-target");
        const auto &wheel_nodes = wheel.at("nodes");
        const auto &wheel_edges = wheel.at("edges");
        auto author_node = [&](const std::string &id) -> J {
            for (const auto &node : wheel_nodes)
                if (node.at("id") == id) return node;
            throw std::runtime_error("WHEEL_AUTHOR_NODE_MISSING:" + id);
        };
        auto author_edge = [&](const std::string &from, const std::string &to) {
            for (const auto &edge : wheel_edges)
                if (edge.at("from") == from && edge.at("to") == to) return true;
            return false;
        };
        if (!author_edge("Entry", "QuickSelect") || !author_edge("Entry", "FindChapter") ||
            !author_edge("Scroll0", "FindTarget") || author_edge("Scroll0", "Scroll1") ||
            author_node("NextFromAbyss").at("parameters").at("postcondition").at("id") != "wheel.chapter.waterway" ||
            author_node("NextFromWaterway").at("parameters").at("postcondition").at("id") != "wheel.chapter.fortress" ||
            author_node("NextFromFortress").at("parameters").at("postcondition").at("id") != "wheel.chapter.dhi")
            throw std::runtime_error("WHEEL_AUTHOR_DIRECTION_OR_TARGET_RECHECK_INVALID");
        const auto ore_leap = wvd::games::navigation::time_leap_without_causality(
            "BeautifulOre", "cursedwheel_dhi", true);
        const auto fortress_leap = wvd::games::navigation::time_leap_without_causality(
            "GhostsOfYore", "cursedwheel_impregnableFortress", true);
        if (ore_leap.nodes.contains("Reset0") || ore_leap.nodes.contains("Scroll1") ||
            ore_leap.nodes.at("MoveFrom0").at("operation_args").at("target_recognition").dump().find("cursedWheelTapRight") == std::string::npos ||
            fortress_leap.nodes.at("MoveFrom3").at("operation_args").at("target_recognition").dump().find("cursedWheelTapLeft") == std::string::npos ||
            ore_leap.nodes.at("QuickLeapZhHant").at("next") != J{"Done"} ||
            ore_leap.nodes.at("LeapZhHant").at("next") != J{"Done"} ||
            ore_leap.nodes.at("Scroll0").at("next").at(0) != "FindTarget" ||
            ore_leap.nodes.at("Scroll0").at("max_hit") != 6)
            throw std::runtime_error("WHEEL_NATIVE_DIRECTION_OR_TARGET_RECHECK_INVALID");
        wvd::games::tasks::PublicFlowLibrary library(documents, catalogue);
        const auto &board = documents.at("guild-open-bounty-page");
        auto reveal = wvd::games::tasks::visit_bounty_board(
            wvd::games::tasks::BountyVisit::Reveal, library, board, "zh-Hant");
        auto reveal_program = wvd::games::tasks::compile_native_program(
            reveal, reveal.authoring.value("source_paths", J::object()), "bounty-reveal");
        reveal_program.validate();
        if (!reveal.authoring.contains("public_definitions") ||
            !reveal.authoring.at("public_definitions").contains("guild-open-bounty-page") ||
            !reveal.nodes.contains("CloseReveal") ||
            reveal.nodes.at("CloseReveal").at("operation_args").at("target_recognition")
                .at("parameters").at("image") != "guild_reveal_close_zh_hant")
            throw std::runtime_error("BOUNTY_PUBLIC_DEFINITION_NOT_FROZEN");
        wvd::games::tasks::PipelineCompiler map_graph("test.worldmap");
        map_graph.observe("Entry", wvd::games::tasks::PipelineCompiler::image("worldmapflag"), {"Terminal"});
        auto map_workflow = map_graph.finish();
        wvd::games::tasks::localize_task_assets(map_workflow, catalogue, "zh-Hant");
        const auto map_program = wvd::games::tasks::compile_native_program(
            map_workflow, J::object(), "zh-worldmap");
        map_program.validate();
        bool map_composite = false;
        for (const auto &[id, node] : map_workflow.nodes.items()) {
            (void)id;
            if (node.value("observation", "") == "Registered" &&
                node.value("recognizer", "") == "WvdVision")
                map_composite = node.at("observation_args").value("mode", "") == "all";
        }
        if (!map_composite) throw std::runtime_error("ZH_WORLDMAP_COMPOSITE_MISSING");
        wvd::games::tasks::PipelineCompiler entry_graph("test.zh-abyss-entry");
        entry_graph.observe("Entry", wvd::games::tasks::PipelineCompiler::any({
            wvd::games::tasks::PipelineCompiler::image("outskirts_abyss_zh_hant"),
            wvd::games::tasks::PipelineCompiler::image("outskirts_abyss_b2f_zh_hant"),
            wvd::games::tasks::PipelineCompiler::image("map_abyss_b2f_zh_hant"),
            wvd::games::tasks::PipelineCompiler::image("AutoMove"),
            wvd::games::tasks::PipelineCompiler::image("mapFlag")}), {"Terminal"});
        auto entry_workflow = entry_graph.finish();
        wvd::games::tasks::localize_task_assets(entry_workflow, catalogue, "zh-Hant");
        const auto entry_conditions = entry_workflow.nodes.at("Entry").at("observation_args").dump();
        if (entry_conditions.find("outskirts_abyss_zh_hant") == std::string::npos ||
            entry_conditions.find("outskirts_abyss_b2f_zh_hant") == std::string::npos ||
            entry_conditions.find("map_abyss_b2f_zh_hant") == std::string::npos ||
            entry_conditions.find("map_auto_move_zh_hant") == std::string::npos ||
            entry_conditions.find("dungeon_map_close_zh_hant") == std::string::npos)
            throw std::runtime_error("ZH_ABYSS_ENTRY_ASSETS_MISSING");
        wvd::games::tasks::PipelineCompiler combat_graph("test.combat-locale");
        combat_graph.observe("Entry", wvd::games::tasks::PipelineCompiler::any({
            wvd::games::tasks::PipelineCompiler::image("combat_skill_detail"),
            wvd::games::tasks::PipelineCompiler::image("combat_skill_confirm")}), {"Terminal"});
        auto zh_combat = combat_graph.finish();
        auto en_combat = zh_combat;
        wvd::games::tasks::localize_task_assets(zh_combat, catalogue, "zh-Hant");
        wvd::games::tasks::localize_task_assets(en_combat, catalogue, "en");
        const auto zh_conditions = zh_combat.nodes.at("Entry").at("observation_args").dump();
        const auto en_conditions = en_combat.nodes.at("Entry").at("observation_args").dump();
        if (zh_conditions.find("combat_skill_detail_zh_hant") == std::string::npos ||
            zh_conditions.find("combat_skill_confirm_zh_hant") == std::string::npos ||
            en_conditions.find("spellskill/skillDetail") == std::string::npos ||
            en_conditions.find("\"image\":\"OK\"") == std::string::npos)
            throw std::runtime_error("COMBAT_LOCALE_ASSETS_MISSING");
        wvd::games::tasks::PipelineCompiler healing_graph("test.healing-locale");
        healing_graph.observe("Entry", wvd::games::tasks::PipelineCompiler::any({
            wvd::games::tasks::PipelineCompiler::image("trait"),
            wvd::games::tasks::PipelineCompiler::image("recover")}), {"Terminal"});
        auto zh_healing = healing_graph.finish();
        auto en_healing = zh_healing;
        wvd::games::tasks::localize_task_assets(zh_healing, catalogue, "zh-Hant");
        wvd::games::tasks::localize_task_assets(en_healing, catalogue, "en");
        const auto zh_healing_conditions = zh_healing.nodes.at("Entry").at("observation_args").dump();
        const auto en_healing_conditions = en_healing.nodes.at("Entry").at("observation_args").dump();
        if (zh_healing_conditions.find("character_panel_zh_hant") == std::string::npos ||
            zh_healing_conditions.find("recovery_panel_zh_hant") == std::string::npos ||
            en_healing_conditions.find("\"image\":\"trait\"") == std::string::npos ||
            en_healing_conditions.find("\"image\":\"recover\"") == std::string::npos)
            throw std::runtime_error("HEALING_LOCALE_ASSETS_MISSING");
        const auto common = wvd::games::recovery::clear_common_screens(false);
        const auto common_ready = common.nodes.at("Ready").at("observation_args").dump();
        if (common_ready.find("harken_floor_move_zh_hant") == std::string::npos ||
            common_ready.find("harken_floor_return_zh_hant") == std::string::npos)
            throw std::runtime_error("HARKEN_COMMON_HANDOFF_MISSING");
        const auto original = std::filesystem::absolute("packs/wvd");
        const auto test_root = std::filesystem::absolute(".local") /
            ("test-worldmap-publication-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto source = test_root / "source";
        const auto published_path = test_root / "published";
        std::filesystem::create_directories(source / "image");
        wvd::recognition::Bundle map_bundle{source, "test-worldmap", {}};
        for (const auto &name : map_workflow.images) {
            const auto relative = std::string("image/") + name;
            std::filesystem::create_directories((source / relative).parent_path());
            std::filesystem::copy_file(original / relative, source / relative);
            map_bundle.files.push_back({relative,
                wvd::platform::file_sha256(source / relative)});
        }
        {
            auto publication = wvd::games::tasks::publish_native(
                map_workflow, map_bundle, published_path, J::object());
            if (publication.program.revision.empty() ||
                !publication.identity.at("image_sources").contains("worldmap_close_zh_hant.png") ||
                !publication.identity.at("image_sources").contains("worldmap_zoom_plus_zh_hant.png"))
                throw std::runtime_error("ZH_WORLDMAP_PUBLICATION_INVALID");
        }
        if (std::filesystem::weakly_canonical(test_root.parent_path()) !=
            std::filesystem::weakly_canonical(std::filesystem::absolute(".local")))
            throw std::runtime_error("ZH_WORLDMAP_TEST_PATH_INVALID");
        std::filesystem::remove_all(test_root);
        auto report = wvd::games::tasks::visit_bounty_board(
            wvd::games::tasks::BountyVisit::Report, library, board, "en");
        auto report_program = wvd::games::tasks::compile_native_program(
            report, J::object(), "bounty-report-en");
        report_program.validate();
        if (!report.nodes.contains("Report"))
            throw std::runtime_error("EN_BOUNTY_REPORT_LOST");
        auto zh_report = wvd::games::tasks::visit_bounty_board(
            wvd::games::tasks::BountyVisit::Report, library, board, "zh-Hant");
        auto zh_report_program = wvd::games::tasks::compile_native_program(
            zh_report, J::object(), "bounty-report-zh-Hant");
        zh_report_program.validate();
        if (!zh_report.nodes.contains("CloseReceipt") ||
            !zh_report.nodes.contains("ReportConfirmed") ||
            !zh_report.nodes.contains("NoMoreReports") ||
            zh_report.nodes.at("Report").at("next").front() != "ReportConfirmed" ||
            zh_report.nodes.at("ReportConfirmed").at("next").front() != "CloseReceipt" ||
            zh_report.nodes.at("CloseReceipt").at("next").front() != "CheckReports" ||
            zh_report.nodes.at("ReportConfirmed").at("observation_args") !=
                library.resource_condition("guild.report.receipt", "zh-Hant", authoring::ResourceUse::Observation) ||
            !zh_report.nodes.contains("RecheckEmpty") ||
            zh_report.nodes.at("PrepareReport").at("observation_args").dump()
                .find("guild_bounty_card_header") == std::string::npos)
            throw std::runtime_error("ZH_BOUNTY_REPORT_RECEIPT_FLOW_MISSING");
        const auto inn = wvd::games::supply::rest_at_inn(false, true);
        const auto inn_program = wvd::games::tasks::compile_native_program(inn, J::object(), "inn-zh-Hant");
        inn_program.validate();
        if (!inn.nodes.contains("ConfirmZh") || !inn.nodes.contains("ConfirmEn") ||
            inn.nodes.at("ConfirmZh").at("operation_args").at("target_recognition")
                .at("parameters").at("image") != "inn_confirm_zh_hant" ||
            inn.nodes.at("PreparePayment").at("next").at(0) != "SelectConfirm")
            throw std::runtime_error("ZH_INN_PAYMENT_CONFIRM_MISSING");
        std::cout << "native author slot six and independent calls passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
