#include "native_program.hpp"
#include "games/wvd/business_condition.hpp"
#include <algorithm>
#include <functional>
#include <set>
#include <stdexcept>

namespace wvd::games::tasks {
namespace {
using J = nlohmann::json;
using workflow::Step;

std::vector<std::string> edges(const J &node, const char *field) {
    std::vector<std::string> result;
    for (const auto &edge : node.value(field, J::array()))
        result.push_back(edge.get<std::string>());
    return result;
}

recognition::Request request(const J &value) {
    return recognition::parse_request(value);
}

std::optional<recognition::Request> guard(const J &node, const std::string &id) {
    const auto kind = node.value("observation", "Always");
    if (kind == "Always") return std::nullopt;
    const auto roi = node.value("roi", J::array({0, 0, 900, 1600}));
    if (kind == "OCR") {
        auto parameters = recognition::ocr_parameters_json(recognition::parse_ocr_parameters(node));
        parameters.update({{"id", id}, {"revision", "1"}, {"type", "ocr"}, {"roi", roi}});
        return request(parameters);
    }
    if (kind == "Registered" && node.value("recognizer", "") == "WvdVision")
        return request({{"id", id}, {"revision", "1"}, {"type", "custom"},
                        {"binding", node.at("observation_args").value("mode", "") == "confirmed_input_result"
                            ? "ConfirmedInputResult" : "WvdVision"}, {"roi", roi},
                        {"parameters", node.at("observation_args")}});
    throw std::runtime_error("NATIVE_RECOGNITION_UNSUPPORTED:" + id);
}

std::string source_path(const J &paths, const std::string &id) {
    if (paths.is_object() && paths.contains(id)) return paths.at(id).dump();
    return J::array({J{{"native_node", id}}}).dump();
}

std::vector<workflow::EventRule> events(const J &rules, const std::string &source) {
    std::vector<workflow::EventRule> result;
    if (!rules.is_array()) throw std::runtime_error("NATIVE_EVENT_RULES_INVALID");
    for (const auto &rule : rules) {
        if (rule.at("source_node") != source)
            throw std::runtime_error("NATIVE_EVENT_SOURCE_INVALID");
        workflow::EventRule event;
        event.id = rule.at("id");
        event.on_device_restart = rule.value("on_device_restart", false);
        const auto category = rule.at("class").get<std::string>();
        if (category == "overlay") event.category = workflow::EventClass::Overlay;
        else if (category == "encounter") event.category = workflow::EventClass::Encounter;
        else if (category == "exception") event.category = workflow::EventClass::Exception;
        else if (category == "special") event.category = workflow::EventClass::Special;
        else throw std::runtime_error("NATIVE_EVENT_CLASS_INVALID");
        event.priority = rule.at("priority").get<int>();
        event.exit_budget = std::chrono::milliseconds{rule.value("exit_budget_ms", 5000)};
        event.ambiguity_budget = std::chrono::milliseconds{
            rule.value("ambiguity_budget_ms", 5000)};
        event.detect = request({{"id", "event." + event.id}, {"revision", "1"},
            {"type", "custom"}, {"binding", "WvdVision"},
            {"roi", {0, 0, 900, 1600}}, {"parameters", rule.at("detect")}});
        const auto disposition = rule.value("disposition", "handled");
        if (disposition == "external_blocked") {
            event.disposition = workflow::EventDisposition::ExternalBlocked;
            event.reason = rule.at("reason");
        } else if (disposition == "handled") {
            event.handler_definition = rule.at("entry");
            const auto resume = rule.value("resume", J{{"mode", "reobserve"}});
            if (resume.value("mode", "") == "replan") {
                event.resume = workflow::ResumeMode::Replan;
                event.replan_step = resume.at("node_id");
                // 原作者规则的返回守卫不能在 lowering 中丢掉；并入同一运行快照。
                event.resume_guard = request({{"id", "event.resume." + event.id},
                    {"revision", "1"}, {"type", "custom"}, {"binding", "WvdVision"},
                    {"roi", {0, 0, 900, 1600}}, {"parameters", resume.at("guard")}});
            } else if (resume.value("mode", "") != "reobserve")
                throw std::runtime_error("NATIVE_EVENT_RESUME_INVALID");
        } else throw std::runtime_error("NATIVE_EVENT_DISPOSITION_INVALID");
        result.push_back(std::move(event));
    }
    std::stable_sort(result.begin(), result.end(), [](const auto &left, const auto &right) {
        return left.priority > right.priority;
    });
    return result;
}

Step translate(const std::string &id, const J &node, const J &paths,
               const J &event_scopes, bool root_definition) {
    Step step;
    step.id = id;
    step.source_path = source_path(paths, id);
    step.guard = guard(node, id);
    step.next = edges(node, "next");
    step.on_error = edges(node, "on_error");
    step.handles_business_failure = node.value("business_failure_route", false);
    step.check_group = node.value("check_group", "business");
    step.unexpected_only = node.value("unexpected_only", false);
    step.marks_known_scene = node.value("marks_known_scene", false);
    step.max_hit = node.value("max_hit", 1);
    step.consecutive_input_limit = node.value("consecutive_input_limit", false);
    step.time_limit = std::chrono::milliseconds{node.value("timeout", 60000LL)};
    step.delay_after = std::chrono::milliseconds{node.value("post_delay", 0LL)};
    if (event_scopes.contains(id)) {
        const auto &scope = event_scopes.at(id);
        if (scope.is_array()) step.event_policy = events(scope, id);
        else if (scope.is_object()) {
            step.event_policy = events(scope.at("rules"), id);
            for (const auto &disabled : scope.value("disabled", J::array()))
                step.disabled_events.insert(disabled.get<std::string>());
        } else throw std::runtime_error("NATIVE_EVENT_SCOPE_INVALID");
    }
    const auto action = node.value("operation", "Route");
    const auto binding = node.value("binding", "");
    if (action == "Route") {
        if (step.next.empty()) step.data = workflow::Return{"completed"};
        else if (step.guard) step.data = workflow::Observe{*step.guard};
        else step.data = workflow::Route{step.next};
    } else if (action == "Registered" && binding == "Input") {
        const auto &p = node.at("operation_args");
        const auto area = p.at("allowed_area").get<std::vector<int>>();
        if (area.size() != 4) throw std::runtime_error("NATIVE_ACTION_AREA_INVALID");
        workflow::Input input{request(p.at("scene_recognition")),
            request(p.at("target_recognition")), p.at("command"),
            {area[0], area[1], area[2], area[3]}, std::nullopt,
            p.value("use_target_center", true), p.value("clip_target_to_area", false)};
        // Input already checks this scene before its target. Retain a genuinely
        // different author guard, but do not compile the same check twice.
        if (node.value("recognizer", "") == "WvdVision" &&
            node.contains("observation_args") && p.at("scene_recognition").contains("parameters") &&
            node.at("observation_args") == p.at("scene_recognition").at("parameters") &&
            node.value("roi", J::array({0, 0, 900, 1600})) == p.at("scene_recognition").at("roi"))
            step.guard.reset();
        if (p.contains("target_offset")) {
            const auto offset = p.at("target_offset").get<std::vector<int>>();
            if (offset.size() != 2) throw std::runtime_error("NATIVE_ACTION_OFFSET_INVALID");
            input.target_offset = contracts::Point{offset[0], offset[1]};
        }
        if (p.contains("retry")) {
            const auto &retry = p.at("retry");
            input.retry = workflow::InputRetry{request(retry.at("ready")),
                std::chrono::milliseconds{retry.at("interval_ms").get<int>()},
                retry.value("max_submissions", 0U), retry.value("restart_from", "")};
        }
        input.effect_binding = p.value("effect_binding", "");
        input.interruption_reason = p.value("interruption_reason", "");
        input.instance_exit_discardable = p.value("instance_exit_discardable", false);
        step.data = std::move(input);
    } else if (action == "Registered" && binding == "Call") {
        step.data = workflow::Call{node.at("operation_args").at("entry"),
            node.at("operation_args").at("handoffs").get<std::map<std::string, std::vector<std::string>>>()};
    } else if (action == "Registered" && binding == "Handoff") {
        step.data = workflow::Return{"handoff", "", node.at("operation_args").at("port")};
    } else if (action == "Registered" && binding == "Poll") {
        const auto &p = node.at("operation_args");
        workflow::Poll poll{std::chrono::milliseconds{p.at("interval_ms").get<std::int64_t>()}, std::nullopt};
        if (p.contains("ongoing")) poll.ongoing = request(p.at("ongoing"));
        if (p.contains("progress")) poll.progress = request(p.at("progress"));
        step.data = std::move(poll);
    } else if (action == "Registered" && binding == "CancelableWait") {
        step.data = workflow::Wait{std::chrono::milliseconds{
            node.at("operation_args").at("duration_ms").get<std::int64_t>()}};
    } else if (action == "Registered" && binding == "Finish") {
        if (root_definition) step.data = workflow::Finish{};
        else step.data = workflow::Return{"completed"};
    } else if (action == "Registered" && binding == "RequireRecovery") {
        step.data = workflow::Fail{node.at("operation_args").at("reason")};
    } else if (action == "Registered" && binding == "AuthorBusinessFailure") {
        const auto reason = node.at("operation_args").at("reason").get<std::string>();
        if (root_definition) step.data = workflow::BusinessFail{reason};
        else step.data = workflow::Return{"failure", reason};
    } else if (action == "Registered" && binding == "WvdConfirm") {
        const auto &p = node.at("operation_args");
        const auto condition = request(p.at("confirmation"));
        if (node.value("recognizer", "") == "WvdVision" &&
            node.contains("observation_args") && p.at("confirmation").contains("parameters") &&
            node.at("observation_args") == p.at("confirmation").at("parameters") &&
            node.value("roi", J::array({0, 0, 900, 1600})) == p.at("confirmation").at("roi"))
            step.guard = condition;
        step.data = workflow::BusinessConfirm{p.at("operation"), condition, p, "WvdConfirm"};
    } else if (action == "Registered" &&
               (binding == "WvdCombat" || binding == "WvdChest" ||
                binding == "WvdUnknownLeap" || binding == "BusinessCheckpoint" ||
                binding == "BeginObservationPhase" || binding == "EndObservationPhase")) {
        step.data = workflow::RegisteredOperation{binding,
            node.value("operation_args", J::object())};
    } else {
        throw std::runtime_error("NATIVE_OPERATION_UNSUPPORTED:" + id + ":" + binding);
    }
    return step;
}

} // namespace

workflow::FlowProgram compile_native_program(const CompiledWorkflow &source,
                                             const J &source_paths,
                                             const std::string &revision) {
    source.validate();
    if (revision.empty()) throw std::runtime_error("NATIVE_PROGRAM_REVISION_MISSING");
    workflow::FlowProgram program;
    program.revision = revision;
    program.root_definition = source.entry;
    std::set<std::string> roots{source.entry};
    for (const auto &[id, node] : source.nodes.items()) {
        (void)id;
        if (node.value("binding", "") == "Call")
            roots.insert(node.at("operation_args").at("entry").get<std::string>());
    }
    for (const auto &[id, scope] : source.event_scopes.items()) {
        (void)id;
        const auto &rules = scope.is_array() ? scope : scope.at("rules");
        for (const auto &rule : rules)
            if (rule.contains("entry")) roots.insert(rule.at("entry").get<std::string>());
    }
    std::map<std::string, std::string> owner;
    for (const auto &root : roots) {
        workflow::Definition definition;
        definition.id = root;
        definition.entry = root;
        if (source.definition_checks.contains(root)) {
            const auto &p = source.definition_checks.at(root);
            definition.checks = workflow::Definition::CheckPolicy{p.at("phase"),
                p.at("inherit").get<std::set<std::string>>(),
                std::chrono::milliseconds{p.at("debounce_ms").get<int>()},
                std::chrono::milliseconds{p.at("interval_ms").get<int>()}};
        }
        if (root == source.entry) definition.cumulative_budget = source.declared_budget;
        else if (const auto budget = source.definition_budgets.find(root);
                 budget != source.definition_budgets.end())
            definition.cumulative_budget = budget->second;
        std::set<std::string> seen;
        std::vector<std::string> pending{root};
        while (!pending.empty()) {
            const auto id = std::move(pending.back());
            pending.pop_back();
            if (!seen.insert(id).second) continue;
            const auto &node = source.nodes.at(id);
            std::vector<std::string> successors;
            if (node.value("binding", "") != "RequireRecovery" || !edges(node, "next").empty()) {
                const auto [it, inserted] = owner.emplace(id, root);
                if (!inserted && it->second != root)
                    throw std::runtime_error("NATIVE_SCOPE_OVERLAP:" + id);
            }
            for (const auto *field : {"next", "on_error"})
                for (const auto &next : edges(node, field)) successors.push_back(next);
            if (node.value("binding", "") == "Call")
                for (const auto &targets : node.at("operation_args").at("handoffs"))
                    for (const auto &target : targets) successors.push_back(target.get<std::string>());
            pending.insert(pending.end(), successors.rbegin(), successors.rend());
        }
        for (const auto &id : seen) {
            auto translated = translate(id, source.nodes.at(id), source_paths, source.event_scopes,
                                        root == source.entry);
            if (source.nodes.at(id).value("pure_business_guard", false)) {
                translated.business_guard = source.nodes.at(id).at("observation_args");
                checked_business_field(*translated.business_guard);
                translated.guard.reset();
                translated.data = workflow::Route{};
            }
            definition.steps.emplace(id, std::move(translated));
            if (source.nodes.at(id).value("binding", "") == "Handoff")
                definition.handoffs.insert(source.nodes.at(id).at("operation_args").at("port"));
        }
        if (definition.checks) {
            definition.events = std::move(definition.steps.at(root).event_policy);
            definition.steps.at(root).event_policy.clear();
        }
        program.definitions.emplace(root, std::move(definition));
    }
    for (auto &[root, definition] : program.definitions) {
        (void)root;
        for (auto &[id, step] : definition.steps) {
            if (!std::holds_alternative<workflow::Input>(step.data)) continue;
            const auto &p = source.nodes.at(id).at("operation_args");
            const auto await_id = id + "@await";
            if (definition.steps.contains(await_id))
                throw std::runtime_error("NATIVE_AWAIT_DUPLICATE");
            Step await;
            await.id = await_id;
            await.source_path = step.source_path;
            await.data = workflow::AwaitResult{request(p.at("postcondition")),
                std::chrono::milliseconds{p.value("transition_timeout_ms",
                    p.value("postcondition_timeout_ms", step.time_limit.count()))},
                step.delay_after, std::chrono::milliseconds{50}};
            await.next = std::move(step.next);
            await.on_error = step.on_error;
            await.time_limit = step.time_limit;
            // 输入和它的观察器是同一业务步骤；次数/作用域禁用必须完整继承。
            await.max_hit = step.max_hit;
            await.event_policy = step.event_policy;
            await.disabled_events = step.disabled_events;
            await.check_group = step.check_group;
            step.next = {await_id};
            step.delay_after = std::chrono::milliseconds{0};
            definition.steps.emplace(await_id, std::move(await));
        }
    }
    program.validate();
    (void)audit_event_responsibilities(source, program, false);
    return program;
}

nlohmann::json audit_event_responsibilities(const CompiledWorkflow &source,
                                           const workflow::FlowProgram &program,
                                           bool collect_report) {
    using Rules = std::map<std::string, const workflow::EventRule *>;
    const auto ids = [](const Rules &rules) {
        J result = J::array();
        for (const auto &[id, rule] : rules) { (void)rule; result.push_back(id); }
        return result;
    };
    const auto merge = [](Rules &rules, const workflow::Step &step) {
        for (const auto &id : step.disabled_events) rules.erase(id);
        for (const auto &rule : step.event_policy) rules.insert_or_assign(rule.id, &rule);
    };
    // Requirements describe duties offered by the enclosing product. A factory
    // compiled without that product records an undefined duty, never a fake pass.
    std::set<std::string> offered;
    const auto &root = program.definitions.at(program.root_definition);
    for (const auto &rule : root.events) offered.insert(rule.id);
    for (const auto &rule : root.steps.at(root.entry).event_policy) offered.insert(rule.id);
    J report{{"calls", J::array()}, {"inline_owners", J::array()}, {"undefined", J::array()}};
    std::set<std::string> visited;
    std::function<void(const std::string &, const Rules &, const std::set<std::string> &,
                       const std::set<std::string> &, const std::string &)> visit;
    visit = [&](const std::string &name, const Rules &incoming,
                const std::set<std::string> &active_handlers, const std::set<std::string> &advertised,
                const std::string &caller) {
        const auto &definition = program.definitions.at(name);
        auto providers = advertised;
        for (const auto &rule : definition.events) providers.insert(rule.id);
        for (const auto &rule : definition.steps.at(definition.entry).event_policy) providers.insert(rule.id);
        offered.insert(providers.begin(),providers.end());
        Rules inherited = incoming;
        if (name != program.root_definition && definition.checks)
            for (auto it = inherited.begin(); it != inherited.end();)
                if (!definition.checks->inherit.contains(it->first)) it = inherited.erase(it);
                else ++it;
        const auto inheritance = ids(inherited);
        for (const auto &rule : definition.events) inherited.insert_or_assign(rule.id, &rule);
        // Check before memoization: distinct callers can cut a required edge.
        for (const auto &[entry, required] : source.event_responsibilities.items()) {
            if (!definition.steps.contains(entry)) continue;
            const auto members = source.event_responsibility_nodes.find(entry);
            if (members == source.event_responsibility_nodes.end())
                throw std::runtime_error("NATIVE_EVENT_RESPONSIBILITY_SCOPE_MISSING:" + entry);
            auto effective = inherited;
            merge(effective, definition.steps.at(entry));
            for (const auto &duty : required) {
                const auto id = duty.get<std::string>();
                if (!providers.contains(id)) {
                    if (collect_report)
                        report["undefined"].push_back({{"entry", entry}, {"event", id}, {"caller", caller}});
                } else if (!effective.contains(id) && !active_handlers.contains(id)) {
                    throw std::runtime_error("NATIVE_EVENT_RESPONSIBILITY_MISSING:" + caller + "->" +
                        name + "/" + entry + ":" + id + ":" + definition.steps.at(entry).source_path);
                }
                if (!providers.contains(id) || active_handlers.contains(id)) continue;
                for (const auto &member : members->second) {
                    if (!definition.steps.contains(member)) continue;
                    const auto &node = definition.steps.at(member);
                    if (std::holds_alternative<workflow::Fail>(node.data) ||
                        std::holds_alternative<workflow::ExternalBlocked>(node.data) ||
                        std::holds_alternative<workflow::Finish>(node.data) ||
                        std::holds_alternative<workflow::Return>(node.data)) continue;
                    auto local = inherited;
                    merge(local,node);
                    if (!local.contains(id))
                        throw std::runtime_error("NATIVE_EVENT_RESPONSIBILITY_MISSING:" + caller + "->" +
                            name + "/" + member + ":" + id + ":" + node.source_path);
                }
            }
            if (collect_report)
                report["inline_owners"].push_back({{"entry", entry}, {"owner", name}, {"caller", caller},
                    {"source_path", definition.steps.at(entry).source_path}, {"required", required},
                    {"effective", ids(effective)}, {"inline", entry != name}});
        }
        J signature{{"definition", name}, {"rules", J::array()}, {"active", active_handlers}, {"providers",providers}};
        for (const auto &[id, rule] : inherited)
            signature["rules"].push_back({id, rule->handler_definition, static_cast<int>(rule->disposition)});
        if (!visited.insert(signature.dump()).second) return;
        std::set<std::string> handler_edges;
        for (const auto &[step_id, step] : definition.steps) {
            auto effective = inherited;
            merge(effective, step);
            const auto call = [&](const std::string &target, const char *kind,
                                  std::set<std::string> active) {
                const auto &child = program.definitions.at(target);
                Rules intersection = effective;
                if (child.checks)
                    for (auto it = intersection.begin(); it != intersection.end();)
                        if (!child.checks->inherit.contains(it->first)) it = intersection.erase(it);
                        else ++it;
                J local = J::array();
                for (const auto &rule : child.events) local.push_back(rule.id);
                if (collect_report) report["calls"].push_back({{"parent", name}, {"step", step_id},
                    {"source_path", step.source_path}, {"kind", kind}, {"child", target},
                    {"parent_events", ids(effective)}, {"inherited", ids(intersection)},
                    {"child_local_events", local}, {"child_disabled", child.steps.at(child.entry).disabled_events},
                    {"active_handlers", active}, {"returns", step.next},
                    {"handoffs", std::holds_alternative<workflow::Call>(step.data)
                        ? J(std::get<workflow::Call>(step.data).handoffs) : J::object()}});
                visit(target, effective, active, providers, name + "/" + step_id);
            };
            if (const auto *child = std::get_if<workflow::Call>(&step.data))
                call(child->definition, "call", active_handlers);
            for (const auto &[id, rule] : effective) {
                if (rule->disposition != workflow::EventDisposition::Handle || active_handlers.contains(id)) continue;
                auto active = active_handlers;
                active.insert(id);
                // Shared definition events have one handler edge per policy
                // context; do not expand it again for every business node.
                const auto key = J{{"event", id}, {"target", rule->handler_definition},
                                   {"effective", ids(effective)}, {"active", active}}.dump();
                if (!handler_edges.insert(key).second) continue;
                call(rule->handler_definition, "event_handler", std::move(active));
            }
        }
    };
    visit(program.root_definition, {}, {}, offered, "root");
    report["offered"] = offered;
    report["complete"] = report.at("undefined").empty();
    return report;
}
} // namespace wvd::games::tasks
