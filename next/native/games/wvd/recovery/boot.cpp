#include "boot.hpp"
#include "low_willpower.hpp"
#include "party_death.hpp"
#include "global_prompt.hpp"
#include "karma_prompt.hpp"
#include "dialogue.hpp"
#include "page_actions.hpp"
#include "games/wvd/vision/harken_probes.hpp"
#include "games/wvd/vision/download_probes.hpp"
#include "games/wvd/vision/network_probes.hpp"
#include "games/wvd/vision/dialogue_probes.hpp"
#include "games/wvd/vision/inn_leave_probes.hpp"
#include <tuple>
#include <algorithm>

namespace wvd::games::recovery {
namespace {
using J = nlohmann::json;
using C = tasks::PipelineCompiler;
J scoped(const char *name, J roi, double threshold) {
    auto result = C::image(name);
    result["roi"] = roi;
    result["threshold"] = threshold;
    if (std::string_view(name) == "boot_attention") result["locale_only"] = "en";
    return result;
}
J english_image(const char *name) {
    auto result = C::image(name);
    result["locale_only"] = "en";
    return result;
}
J inn_to_resume() {
    return C::all({vision::inn_menu(), C::any({C::business("/inn_payment_pending", true),
        C::all({C::business("/bounty_cycle/active", true), C::business("/bounty_cycle/unit_matches", true),
            C::business("/inn_rest_completed", true)})}),
        J{{"mode", "input_clear"}, {"phase", "supply"}}});
}
J ready_to_resume_task() {
    // Revival belongs to the task. Use the same guarded handoff at cold boot,
    // restart confirmation and reconnect resume; it does not confirm any old input.
    return C::all({C::any({J{{"mode", "boot_ready"}}, C::image("RiseAgain"), inn_to_resume()}),
        C::absent(J{{"mode", "blocking_screen"}}), C::absent(vision::ordinary_story_page())});
}
J task_stop_condition(DialoguePolicy policy) {
    J stops = J::array();
    for (auto name : dialogue_task_stops(policy))
        stops.push_back(C::image(std::string(name)));
    return stops.empty() ? J(nullptr) : C::all({C::any(std::move(stops)),
        C::absent(J{{"mode", "combat_active"}}), C::absent(C::image("RiseAgain"))});
}
}
namespace {
tasks::CompiledWorkflow retry_network_prompt() {
    C graph("recovery.network_retry", std::chrono::seconds{180});
    graph.check_policy("exception", J::array(), 1000, 1000, false);
    const auto prompt = vision::network_retry_prompt();
    const auto cleared = C::absent(prompt);
    graph.route("Entry", {"Cleared", "RetryZhHant", "RetryEn"});
    graph.observe("Cleared", cleared, {"Terminal"});
    graph.click("RetryZhHant", vision::network_prompt_zh_hant(),
                vision::network_retry_button_zh_hant(), cleared, {"Settle"});
    const auto english = C::all({prompt, C::absent(vision::network_prompt_zh_hant())});
    graph.click("RetryEn", english, english_image("retry"), cleared, {"Settle"});
    // 重试是网络弹窗自身的动作，不重放挂起的提交、付款或跳轮。
    // 给慢网络留出等待；弹窗再次出现则按新帧重试，绝不把弹窗消失当作业务成功。
    graph.wait("Settle", 3000, {"Entry"});
    for (const auto *name : {"RetryZhHant", "RetryEn"}) {
        graph.postcondition_budget(name, 120000);
        // 网络弹窗本身已经说明请求失败，可以再次联网；右下加载动画和
        // 背景运动不能阻止补点。每次仍用新帧复核正文、按钮和匹配中心，
        // 首次结果期限不刷新，3秒间隔最多允许约40次补试。
        graph.retry_menu_input(name, prompt, 3000);
        graph.hit_limit(name, 20);
    }
    auto result = graph.finish();
    // 子图被 define_child 后，节点 timeout 不等于整次调用的累计预算。
    // 复用已有阶段计时：只有外层入口签发，内部 Entry 循环不能刷新180秒。
    const std::string begin = "NetworkBudgetBegin", end = "NetworkBudgetEnd";
    const std::string phase = "wvd.network-retry";
    if (result.nodes.contains(begin) || result.nodes.contains(end))
        throw std::runtime_error("NETWORK_BUDGET_NODE_CONFLICT");
    for (auto &node : result.nodes)
        for (const auto *field : {"next", "on_error"})
            if (node.contains(field))
                for (auto &edge : node[field])
                    if (edge == result.terminal) edge = end;
    result.nodes[begin] = {{"operation", "Registered"}, {"binding", "BeginObservationPhase"},
        {"operation_args", {{"phase", phase}, {"budget_ms", 180000}}},
        {"next", {result.entry}}, {"on_error", {"RecoveryRequired"}},
        {"pre_delay", 0}, {"post_delay", 0}, {"rate_limit", 50}, {"timeout", 180000}, {"max_hit", 1}};
    result.nodes[end] = {{"operation", "Registered"}, {"binding", "EndObservationPhase"},
        {"operation_args", {{"phase", phase}}}, {"next", {result.terminal}},
        {"on_error", {"RecoveryRequired"}}, {"pre_delay", 0}, {"post_delay", 0},
        {"rate_limit", 50}, {"timeout", 180000}, {"max_hit", 1}};
    result.entry = begin;
    result.definition_checks[begin] = result.definition_checks.at("Entry");
    result.definition_checks.erase("Entry");
    result.validate();
    return result;
}
tasks::CompiledWorkflow boot_workflow(bool allow_download, bool common, DialoguePolicy policy = DialoguePolicy::Default,
                                    bool random_maze_events = true, bool reconnect = false) {
    C graph(common ? "recovery.common_screens" : "recovery.boot_ready", std::chrono::seconds{120});
    preserve_low_willpower_stop(graph);
    // 冷启动是正常进场流程；标题/下载等正面回执表示进展。网络子图仍属exception，
    // 反复按重试只关闭弹窗，不能重置“未恢复业务现场”的连续异常窗口。
    graph.check_policy(common ? "exception" : "business", J::array(), 1000, 1000, false);
    graph.use_dialogue(policy);
    const auto task_stop = task_stop_condition(policy);
    const auto panel = C::any({C::image("trait"), C::image("recover")});
    const auto story = vision::ordinary_story_page();
    // 选择加护后会先到哈肯楼层菜单；交还调用者决定是否“歸還”，
    // 通用弹窗层不能把稳定菜单继续当作未处理的阻塞页轮询。
    // A restarted task may begin at revival choices; its caller owns revival.
    const J ready = common ? C::all({C::any({J{{"mode", "boot_ready"}}, panel, C::image("RiseAgain"),
        vision::harken_floor_menu()}), C::absent(J{{"mode", "blocking_screen"}}), C::absent(story)})
        : ready_to_resume_task();
    const auto title = scoped("boot_title_logo", {100, 300, 700, 470}, .86);
    const auto announcement = vision::resource("boot.announcement.page");
    const auto announcement_close = vision::resource("boot.announcement.close");
    const auto announcement_classic = scoped("guild_reveal_close_zh_hant", {200, 1320, 500, 220}, .9);
    // 首次免责声明跟随系统区域设置，游戏主体即使配置为英文也可能显示繁中。
    const auto attention = C::any({scoped("boot_attention", {250, 430, 420, 220}, .86),
                                   scoped("boot_attention_zh", {250, 430, 420, 220}, .86)});
    // 资源下载弹窗同样跟随系统区域设置。繁中模板来自 900x1600 真实页面，
    // 只匹配“開始下載”按钮文字；保留英文模板，不通过降低阈值混淆语言版本。
    const auto download_en = vision::download_button_en();
    const auto download_zh_hant = vision::download_button_zh_hant();
    const auto download = C::any({download_en, download_zh_hant});
    const auto retry = english_image("retry");
    auto blank = C::image("retry_blank");
    blank["threshold"] = .65;
    auto low_retry = retry;
    low_retry["threshold"] = .60;
    const auto to_title = english_image("totitle"), resume = C::image("resume");
    // 地图快捷继续也复用 resume；异常处理器不能把底层常驻导航按钮当启动提示。
    const auto resume_prompt = C::all({resume, C::absent(J{{"mode", "combat_active"}}),
        C::absent(C::image("dungFlag")), C::absent(C::image("mapFlag"))});
    J recognized = common ? C::any({J{{"mode", "boot_post"}}, panel}) : J{{"mode", "boot_post"}};
    if (!task_stop.is_null())
        recognized = C::any({task_stop, recognized});
    // 这里只等待离开刚处理的提示；它不是“游戏就绪”的证据。
    // recognized 包含当前提示，不能放进 any 后把页面未变化认作进展。
    const auto progressed = [](const J &current) { return C::absent(current); };
    J entry = common ? J{"NetworkZhHant", "DownloadZhHant", "DownloadEn", "Announcement", "AnnouncementClassic", "RetryBlank", "Retry", "RetryLow", "ReturnTitle", "Resume", "Attention", "Title", "Pause", "Death", "Sandman", "Blessing", "Karma", "Dialogue", "Story", "Defeat", "Ready", "Poll"}
                     : J{"Ready", "NetworkZhHant", "DownloadZhHant", "DownloadEn", "Announcement", "AnnouncementClassic", "RetryBlank", "Retry", "RetryLow", "ReturnTitle", "Resume", "Attention", "Title", "Pause", "Sandman", "Blessing", "Karma", "Dialogue", "Story", "Poll"};
    if (reconnect && !common) {
        // ReconnectBoot is a child definition with no inherited handlers. Use
        // the existing local rescue/manual-stop exits; cold Boot keeps its
        // root event ownership and the reconnect resume guard stays unchanged.
        entry.insert(std::find(entry.begin(), entry.end(), "Sandman"), "Death");
        entry.insert(std::find(entry.begin(), entry.end(), "Poll"), "Defeat");
    }
    if (!random_maze_events)
        entry.erase(std::remove_if(entry.begin(), entry.end(), [](const J &name) {
            return name == "Sandman" || name == "Karma" || name == "Dialogue";
        }), entry.end());
    if (policy != DialoguePolicy::Default) {
        entry.insert(entry.begin(), "SpecialDialogue");
        const auto special = graph.define_child("SpecialChoice", choose_special_dialogue(policy));
        graph.observe("SpecialDialogue", {{"mode", "special_dialogue"}}, {"ChooseSpecial"});
        graph.call_child("ChooseSpecial", special, {"Entry"});
    }
    if (!task_stop.is_null()) {
        // 任务停点先于普通/特殊对话。这里只正常返回子流程，不写UserStopped或COS完成。
        entry.insert(entry.begin(), "TaskStop");
        graph.observe("TaskStop", task_stop, {"Terminal"});
    }
    if (!common) {
        // 启动时可能停在旅店菜单；只退出菜单，不购买房间或推断住宿已完成。
        // 菜单消失且城市恢复才交还任务，不能把内部菜单当成城市就绪。
        entry.insert(entry.begin(), {"CloseCharacter", "ResumeInn", "LeaveInnMenuZh", "LeaveInnMenu"});
        // Preserve the actual payment result for its owner before any generic
        // menu cleanup. This observes readiness, never confirms payment itself.
        graph.observe("ResumeInn", C::all({inn_to_resume(), ready}), {"Terminal"});
        const auto inn_menu = vision::inn_menu();
        const auto character = vision::character_page(), leave_zh = vision::inn_leave_zh();
        const auto left = C::any({C::all({vision::city_screen(), C::absent(inn_menu)}), character});
        page_actions::close_character(graph, "CloseCharacter", C::any({inn_menu, ready}), {"Entry"});
        graph.click("LeaveInnMenuZh", C::all({inn_menu, leave_zh, C::absent(story),
            C::absent(character), J{{"mode", "input_clear"}, {"phase", "supply"}}}), leave_zh, left, {"Entry"});
        graph.retry_menu_input("LeaveInnMenuZh", C::all({inn_menu, leave_zh, C::absent(character)}), 3000);
        graph.click("LeaveInnMenu", C::all({inn_menu, C::absent(story), C::absent(leave_zh), C::absent(character),
                        J{{"mode", "input_clear"}, {"phase", "supply"}}}),
                    C::image("Stay.png"), left,
                    {"Entry"}, vision::inn_leave_offset());
        graph.retry_menu_input("LeaveInnMenu", vision::menu_retry_ready(
            C::all({inn_menu, C::absent(story)}), "supply"));
    }
    // 可选提示只处理真实继续箭头。已经就绪的迷宫/宝箱页仍交给业务流程。
    const auto notice = C::all({vision::inn_notice_page(),
        C::any({C::absent(J{{"mode", "boot_ready"}}), vision::city_screen()})});
    entry.insert(std::find(entry.begin(), entry.end(), "Ready"), "ContinueNotice");
    page_actions::continue_inn_notice(graph, "ContinueNotice", notice, C::any({notice, ready}), {"Entry"});
    graph.delay_after("ContinueNotice", 300);
    if (!common) {
        // 从启动黑屏进入标题页是一次可见转场。仅在选中标题时结束上一段未知等待，
        // 同页补点仍由原输入回执和连续异常时钟约束。
        std::replace(entry.begin(), entry.end(), J("Title"), J("TitleArrived"));
        graph.observe("TitleArrived", title, {"Title", "Entry"});
    }
    graph.route("Entry", entry);
    // 启动时也可能留在城市普通剧情；只复用已确认的继续箭头，
    // ordinary_story_page 排除选项页，不能由城市背景提前宣布 Ready。
    page_actions::continue_story(graph, "Story", C::any({story, ready}), {"Entry"});
    graph.delay_after("Story", 2000);
    graph.hit_limit("Story", 12);
    graph.observe("NetworkZhHant", vision::network_prompt_zh_hant(), {"HandleNetwork"});
    const auto network = graph.define_child("Network", retry_network_prompt());
    graph.call_child("HandleNetwork", network, {"Entry"});
    // 应用刚切到前台时可能仍是黑帧，免责声明也可能在首轮候选扫描后才出现。
    // NoHit 只做有界等待后重扫；任何识别 Error 仍通过各节点 on_error 立即退出。
    graph.poll("Poll", 500, {"Entry"});
    if (random_maze_events) {
        const auto dialogue = graph.define_child("DefaultDialogue", choose_default_dialogue());
        graph.observe("Dialogue", {{"mode", "default_dialogue"}}, {"ChooseDialogue"});
        graph.call_child("ChooseDialogue", dialogue, {"Entry"});
        const auto karma = graph.define_child("KarmaPrompt", choose_karma_prompt());
        graph.observe("Karma", C::any({C::image("ambush"), C::image("ignore")}), {"ChooseKarma"});
        graph.call_child("ChooseKarma", karma, {"Entry"});
    }
    for (const auto &[prefix, prompt] : {std::pair{"Sandman", GlobalPrompt::SandmanRecovery},
                                         std::pair{"Blessing", GlobalPrompt::Blessing}}) {
        const std::string name = prefix;
        if (prompt == GlobalPrompt::SandmanRecovery && !random_maze_events) continue;
        const auto child = graph.define_child(name + "Prompt", dismiss_global_prompt(prompt));
        const auto marker = prompt == GlobalPrompt::Blessing
            ? C::any({vision::harken_buff_menu(), english_image("blessing")}) : C::image("sandman_recover");
        graph.observe(name, marker, {name + "Handle"});
        graph.call_child(name + "Handle", child, {"Entry"});
    }
    if (common || reconnect) {
        const auto death = graph.define_child("PartyDeath", dismiss_party_death(), {"BlockedExit"});
        graph.observe("Death", {{"mode", "party_death"}}, {"DismissDeath"});
        graph.call_child("DismissDeath", death, {"Entry"});
        const auto defeat_workflow = acknowledge_party_defeat();
        // Reuse the existing no-input Overlay rule in this definition too.
        // A pending Boot input cannot call Defeat first, and checks.inherit
        // intentionally excludes parent handlers. The local rule may stop it
        // without settling, replaying or cancelling that original input.
        graph.event_scope("Entry", defeat_workflow.event_scopes.at(defeat_workflow.entry));
        const auto defeat = graph.define_child("PartyDefeat", defeat_workflow);
        graph.observe("Defeat", {{"mode", "party_defeat"}}, {"AcknowledgeDefeat"});
        graph.call_child("AcknowledgeDefeat", defeat, {"Entry"});
    }
    graph.observe("Ready", ready, common ? J{"PendingDeathCleared", "Terminal"} : J{"Terminal"});
    if (common) {
        graph.observe("PendingDeathCleared", C::business("/death_prompt_pending", true), {"ConfirmDeathCleared"});
        graph.confirm("ConfirmDeathCleared", "party.death.clear", "party_death_cleared", ready, {"Terminal"});
    }
    page_actions::download_choices(graph, allow_download, "DownloadEn", "DownloadZhHant",
        progressed(download), {"Entry"}, "DownloadBlocked");
    graph.click("RetryBlank", blank, blank, progressed(blank), {"Entry"}, {0, 103});
    graph.click("Retry", retry, retry, progressed(retry), {"Entry"});
    graph.fixed_click("RetryLow", low_retry, progressed(low_retry), {450, 900}, {"Entry"});
    graph.click("ReturnTitle", to_title, to_title, progressed(to_title), {"Entry"});
    graph.click("Resume", resume_prompt, resume, progressed(resume), {"Entry"});
    graph.fixed_click("Attention", attention, progressed(attention), {450, 1450}, {"Entry"});
    const J repeatable_prompts{{"RetryBlank", blank}, {"Retry", retry}, {"RetryLow", low_retry},
        {"ReturnTitle", to_title}, {"Resume", resume_prompt}, {"Attention", attention}};
    for (const auto &[name, scene] : repeatable_prompts.items())
        graph.retry_menu_input(name, scene, 3000);
    graph.fixed_click("Title", title, progressed(title), {450, 1450}, {"Entry"});
    // The logo also exists before Tap to Start becomes interactive. Retry only
    // while a fresh frame still confirms this title page, within the same deadline.
    graph.retry_menu_input("Title", title, 3000);
    // 公告正文/日期会变化，只用标题和底部关闭按钮共同确认；不借通用关闭退出其它页面。
    // Composite scene evidence has no target coordinates. Locate each button separately.
    for (const auto &[name, button] : {std::pair{"Announcement", announcement_close},
                                      std::pair{"AnnouncementClassic", announcement_classic}}) {
        const auto scene = C::all({announcement, button});
        graph.click(name, scene, button, C::absent(announcement), {"Entry"});
        graph.retry_menu_input(name, scene, 3000);
    }
    const J pause{{"mode", "pause"}};
    graph.observe("Pause", pause, {"ResumePause0"});
    // 按旧版连续六次无效点击判定冻结，但第六次仍须新帧确认：
    // 最后一次已恢复不能重启；角色/技能详情负例由 pause 识别器排除。
    page_actions::pause_sequence(graph, "ResumePause", recognized, "PauseCleared", "PauseFrozen", 6);
    graph.observe("PauseCleared", C::absent(pause), {"Entry"});
    graph.observe("PauseFrozen", pause, {"PauseFrozenExit"});
    graph.recovery("PauseFrozenExit", "pause.physics_frozen");
    // 正常恢复分派不累计经过次数；原页持续无效由输入重试/观察期限约束。
    for (auto name : {"DownloadEn", "DownloadZhHant", "Announcement", "AnnouncementClassic", "RetryBlank", "Retry", "RetryLow", "ReturnTitle", "Resume", "Attention", "Title"}) {
        if (!allow_download && (std::string(name) == "DownloadEn" ||
                               std::string(name) == "DownloadZhHant"))
            continue;
        graph.hit_limit(name, 6);
        graph.delay_after(name, 1500);
        graph.postcondition_budget(name, 120000);
    }
    auto result = graph.finish();
    if (!task_stop.is_null()) {
        // 候选命中后到输入前仍可能出现停点，所有输入都用新帧重新排除。
        for (auto &node : result.nodes) {
            if (node.value("binding", "") != "Input") continue;
            auto &scene = node["operation_args"]["scene_recognition"]["parameters"];
            scene = C::all({scene, C::absent(task_stop)});
            node["observation_args"] = C::all({node.at("observation_args"), C::absent(task_stop)});
        }
        // 动作可能直接到达停点；例如Pause动作的后继不能继续点击或先选对话。
        std::vector<std::string> actions{"ChooseSpecial", "ChooseDialogue", "ChooseKarma",
            "SandmanHandle", "BlessingHandle", "DismissDeath", "AcknowledgeDefeat",
            "DownloadEn", "DownloadZhHant", "Announcement", "AnnouncementClassic",
            "RetryBlank", "Retry", "RetryLow", "ReturnTitle", "Resume", "Attention", "Title"};
        for (unsigned i = 0; i < 6; ++i) actions.push_back("ResumePause" + std::to_string(i));
        for (const auto &name : actions) {
            if (!result.nodes.contains(name)) continue;
            auto &node = result.nodes.at(name);
            if (node.value("binding", "") != "Input" &&
                node.value("binding", "") != "Call") continue;
            // 仅本层成功后继可正常返回；错误不能跳过失败记录，也不能越出子图。
            if (node.contains("next")) node["next"].insert(node["next"].begin(), "TaskStop");
        }
        result.validate();
    }
    // 未知页面的轮询保留120秒无进展窗口；它不是启动整条链的累计期限。
    // 已识别动作由自己的后置期限约束，网络子流程也有独立预算，不能同时
    // 消耗外层窗口，在下载/重试刚成功后只剩几秒就被强行截断。
    const auto phase = common ? "wvd.common-screen" : "wvd.boot";
    auto &phase_entry = result.nodes.at(result.entry);
    phase_entry["operation"] = "Registered";
    phase_entry["binding"] = "BeginObservationPhase";
    phase_entry["operation_args"] = {{"phase", phase}, {"budget_ms", 120000}};
    const std::string phase_end = "ObservationPhaseEnd";
    if (result.nodes.contains(phase_end)) throw std::runtime_error("BOOT_PHASE_NODE_COLLISION");
    for (auto &node : result.nodes)
        for (const auto *key : {"next", "on_error"})
            if (node.contains(key))
                for (auto &edge : node[key])
                    if (edge == result.terminal) edge = phase_end;
    result.nodes[phase_end] = {{"operation", "Registered"}, {"binding", "EndObservationPhase"},
        {"operation_args", {{"phase", phase}}}, {"next", {result.terminal}},
        {"on_error", {"RecoveryRequired"}}, {"pre_delay", 0}, {"post_delay", 0},
        // 该节点也被复制成各动作前后的包装节点；每次正常转场都要经过，
        // 不能按整次启动累计一次就耗尽。无进展由阶段时钟约束。
        {"rate_limit", 50}, {"timeout", 120000}, {"max_hit", 0}};
    const auto wrap_observed_action = [&](const std::string &name) {
        if (!result.nodes.contains(name)) return;
        const auto binding = result.nodes.at(name).value("binding", "");
        if (binding != "Input" && binding != "Call") return;
        const auto before = name + "ObservationEnd", after = name + "ObservationResume";
        if (result.nodes.contains(before) || result.nodes.contains(after))
            throw std::runtime_error("BOOT_PHASE_NODE_COLLISION");
        // 仅包裹已选中页面的本层动作；不改子图、不改输入结果、不重放副作用。
        for (auto &node : result.nodes)
            for (const auto *key : {"next", "on_error"})
                if (node.contains(key)) for (auto &edge : node[key]) if (edge == name) edge = before;
        auto end = result.nodes.at(phase_end);
        end["next"] = J{name};
        for (const auto *key : {"observation", "recognizer", "observation_args", "roi", "expected"})
            if (result.nodes.at(name).contains(key)) end[key] = result.nodes.at(name).at(key);
        result.nodes[before] = std::move(end);
        auto resume = result.nodes.at(phase_end);
        resume["binding"] = "BeginObservationPhase";
        resume["operation_args"] = {{"phase", phase}, {"budget_ms", 120000}};
        resume["next"] = result.nodes.at(name).at("next");
        result.nodes[after] = std::move(resume);
        result.nodes.at(name)["next"] = J{after};
        if (binding == "Input") {
            // 选中页面后可能自然转场。保留输入前重新选路能力，不能因包装
            // 计时节点把原来的多候选路由变成只等一个已消失按钮。
            const std::string reselect = "ObservationReselect";
            if (!result.nodes.contains(reselect)) {
                auto node = result.nodes.at(after);
                node["next"] = J{result.entry};
                result.nodes[reselect] = std::move(node);
            }
            result.nodes.at(before)["next"].push_back(reselect);
        }
    };
    for (const auto *name : {"Story", "ContinueNotice", "CloseCharacter", "LeaveInnMenuZh", "LeaveInnMenu",
        "HandleNetwork", "ChooseSpecial", "ChooseDialogue", "ChooseKarma", "SandmanHandle", "BlessingHandle",
        "DismissDeath", "AcknowledgeDefeat", "DownloadEn", "DownloadZhHant", "RetryBlank", "Retry",
        "RetryLow", "ReturnTitle", "Resume", "Attention", "Title", "Announcement", "AnnouncementClassic"}) wrap_observed_action(name);
    for (unsigned i = 0; i < 6; ++i) wrap_observed_action("ResumePause" + std::to_string(i));
    // 调用方的总任务期限仍生效，不再额外签发与上述无进展窗口冲突的累计120秒。
    result.declared_budget.reset();
    result.validate();
    return result;
}
}
tasks::CompiledWorkflow wait_boot_ready(bool allow_download) {
    return boot_workflow(allow_download, false);
}
tasks::CompiledWorkflow clear_common_screens(bool allow_download, DialoguePolicy policy, bool random_maze_events) {
    return boot_workflow(allow_download, true, policy, random_maze_events);
}
namespace {
// 事件已选中具体页面后只处理该页面及退出，不再进入完整启动目录。
tasks::CompiledWorkflow handle_download(bool allowed) {
    C graph("recovery.download", std::chrono::seconds{120});
    graph.check_policy("exception", {"wvd-network-retry"}, 1000, 1000, false);
    const auto en = vision::download_button_en(), zh = vision::download_button_zh_hant();
    const auto prompt = C::any({zh, en});
    graph.route("Entry", {"Gone", "Zh", "En"});
    graph.observe("Gone", C::absent(prompt), {"Terminal"});
    page_actions::download_choices(graph, allowed, "En", "Zh", C::absent(prompt), {"Terminal"}, "Denied");
    return graph.finish();
}
tasks::CompiledWorkflow handle_pause() {
    C graph("recovery.pause", std::chrono::seconds{120});
    graph.check_policy("exception", {"wvd-network-retry"}, 1000, 1000, false);
    const J pause{{"mode", "pause"}};
    const auto response = C::any({pause, J{{"mode", "combat_active"}}, C::image("dungFlag"), C::image("mapFlag"),
        vision::city_screen()});
    graph.route("Entry", {"Gone", "Press0"});
    graph.observe("Gone", C::absent(pause), {"Terminal"});
    page_actions::pause_sequence(graph, "Press", response, "Gone", "Frozen", 5);
    graph.observe("Frozen", pause, {"FrozenExit"});
    graph.recovery("FrozenExit", "pause.physics_frozen");
    return graph.finish();
}
tasks::CompiledWorkflow handle_story() {
    C graph("recovery.story", std::chrono::seconds{90});
    graph.check_policy("special", {"wvd-network-retry"}, 1000, 1000, false);
    const auto story = vision::ordinary_story_page();
    graph.route("Entry", {"Gone", "Continue"});
    graph.observe("Gone", C::absent(story), {"Terminal"});
    page_actions::continue_story(graph, "Continue",
        C::any({story, vision::city_screen(), J{{"mode", "default_dialogue"}},
            C::image("dungFlag"), C::image("mapFlag"), J{{"mode", "combat_active"}}}), {"Entry"});
    graph.delay_after("Continue", 2000); graph.hit_limit("Continue", 12);
    return graph.finish();
}
}
tasks::CompiledWorkflow handle_download_prompt(bool allowed) {
    return handle_download(allowed);
}
void preserve_download_permission(tasks::PipelineCompiler &graph, bool allowed) {
    if (allowed) return;
    const auto deny = graph.define_child("DownloadPermission", handle_download_prompt(false));
    graph.default_body_event(J{{"id", "wvd-download"}, {"class", "exception"},
        {"priority", 900}, {"source_node", "Entry"}, {"entry", deny},
        {"detect", C::any({vision::download_button_zh_hant(), vision::download_button_en()})},
        {"resume", {{"mode", "reobserve"}}}});
}
tasks::CompiledWorkflow with_boot_recovery(const tasks::CompiledWorkflow &task, bool allow_download) {
    task.validate();
    C graph("recovery.restartable_task", task.time_limit + std::chrono::seconds{120});
    graph.check_policy("business", J::array());
    graph.use_dialogue(task.dialogue_policy);
    const auto task_entry = graph.append("Task", task, {"Terminal"});
    const auto stop = task_stop_condition(task.dialogue_policy);
    const auto ready = ready_to_resume_task();
    // Boot停点证明回到该任务的稳定游戏页；仍须回任务入口，由任务自身确认阶段终点。
    // 停点的boot_ready是boolean-only NoHit，不能与图片放进any后当作确认许可。
    J confirmed{"RecoveredBoot", task_entry};
    graph.observe("RecoveredBoot", C::business("/lifecycle_recovery_active", true),
                  {"RestartConfirmed"});
    if (!stop.is_null()) {
        graph.confirm("RestartAtTaskStop", "game.restart", "game_restarted",
                      C::all({C::business("/lifecycle_recovery_active", true), stop}), {task_entry});
        confirmed.insert(confirmed.begin(), "RestartAtTaskStop");
    }
    graph.confirm("RestartConfirmed", "game.restart", "game_restarted", ready, {task_entry});
    const auto boot = graph.append("Boot", boot_workflow(allow_download, false, task.dialogue_policy, task.random_maze_events), confirmed);
    // 正常首段也必须先处理启动页。Task_Entry 常为 DirectHit，放在前面会使 Boot 永远不可达。
    // 非恢复首段不执行 game_restarted，避免把首次进入误记成崩溃/重置策略。
    graph.route("Entry", {boot});
    const auto network_entry = graph.define_child("NetworkOverlay", retry_network_prompt());
    const auto reconnect_boot = graph.define_child("ReconnectBoot", boot_workflow(allow_download, false, task.dialogue_policy, task.random_maze_events, true));
    // finish 会验证完整调用闭包，处理器必须从声明入口可达，而非封存后才补孤立引用。
    J rules = J::array({
        J{{"id", "wvd-network-retry"}, {"class", "exception"}, {"priority", 1000},
          {"detect", vision::network_retry_prompt()}, {"source_node", "Entry"}, {"entry", network_entry},
          {"resume", {{"mode", "reobserve"}}}}
    });
    rules.push_back({{"id", "wvd-bound-device-restarted"}, {"class", "exception"},
        {"priority", 1000}, {"detect", J{{"mode", "boot_ready"}}}, {"source_node", "Entry"},
        {"entry", reconnect_boot}, {"on_device_restart", true},
        {"resume", {{"mode", "replan"}, {"node_id", "Entry"},
            {"guard", stop.is_null() ? ready : C::any({stop, ready})}}}});
    const auto add = [&](const std::string &id, const std::string &category, int priority,
                         const J &detect, const tasks::CompiledWorkflow &handler) {
        // 公共规则 ID 不参与内部节点命名；运行权限仍只由显式策略决定。
        const auto entry = graph.define_child("SelectedHandler" + std::to_string(rules.size()), handler);
        rules.push_back({{"id", id}, {"class", category}, {"priority", priority},
            {"detect", detect}, {"source_node", "Entry"}, {"entry", entry}, {"resume", {{"mode", "reobserve"}}}});
    };
    add("wvd-download", "exception", 900, C::any({vision::download_button_zh_hant(), vision::download_button_en()}), handle_download(allow_download));
    add("wvd-pause", "exception", 800, J{{"mode", "pause"}}, handle_pause());
    add("wvd-party-death", "exception", 700, J{{"mode", "party_death"}}, dismiss_party_death());
    // Multiple deaths authorize only a manual stop, never another handler or
    // input. Keep this disposition visible while an earlier delivery is unknown.
    rules.push_back({{"id", "wvd-party-defeat"}, {"class", "exception"}, {"priority", 690},
        {"detect", J{{"mode", "party_defeat"}}}, {"source_node", "Entry"},
        {"disposition", "external_blocked"}, {"reason", "party.multiple_deaths_manual_required"}});
    add("wvd-story", "special", 600, vision::ordinary_story_page(), handle_story());
    add("wvd-blessing", "special", 500, C::any({vision::harken_buff_menu(), english_image("blessing")}), dismiss_global_prompt(GlobalPrompt::Blessing));
    if (task.random_maze_events) {
        add("wvd-karma", "special", 400, C::any({C::image("ambush"), C::image("ignore")}), choose_karma_prompt());
        add("wvd-dialogue", "special", 300, J{{"mode", "default_dialogue"}}, choose_default_dialogue());
        add("wvd-sandman", "special", 490, C::image("sandman_recover"), dismiss_global_prompt(GlobalPrompt::SandmanRecovery));
    }
    if (task.dialogue_policy != DialoguePolicy::Default)
        add("wvd-special-dialogue", "special", 350,
            J{{"mode", "special_dialogue"}, {"policy", static_cast<int>(task.dialogue_policy)}},
            choose_special_dialogue(task.dialogue_policy));
    graph.event_scope("Entry", rules);
    auto result = graph.finish();
    result.random_maze_events = task.random_maze_events;
    result.authoring = task.authoring;
    if (result.authoring.contains("source_paths")) {
        J renamed = J::object();
        for (const auto &[name, path] : result.authoring.at("source_paths").items()) renamed["Task_" + name] = path;
        result.authoring["source_paths"] = std::move(renamed);
    }
    result.refresh_images();
    return result;
}
}
