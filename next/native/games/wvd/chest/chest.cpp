#include "chest.hpp"
#include "games/wvd/vision/chest_probes.hpp"

namespace wvd::games::chest {
using C = tasks::PipelineCompiler;
using J = nlohmann::json;
tasks::CompiledWorkflow open_chest(int preferred_character, bool quick, std::uint32_t seed) {
    if (preferred_character < 0 || preferred_character > 6)
        throw std::runtime_error("CHEST_CHARACTER_INVALID");
    // 实际受控识别链 33 次输入已耗时 240 秒；完整 quick + 普通重试不能
    // 继承旧短预算。总时间仍有界，父 Session 另持总预算，帧 TTL 不变。
    C graph("chest.open", std::chrono::seconds{quick ? 900 : 600});
    graph.check_policy("chest", {"wvd-network-retry", "wvd-pause", "wvd-download", "wvd-party-death", "wvd-party-defeat"});
    graph.require_inherited_events({"wvd-party-death", "wvd-party-defeat"});
    const auto flag = C::image("chestFlag"), choose = C::image("whowillopenit"), opening = C::image("chestOpening");
    const auto reward = vision::chest_phase("reward");
    const auto combat = vision::chest_phase("combat");
    const auto revive = vision::chest_phase("revival"), ambush = vision::chest_phase("ambush");
    const auto interrupted = C::any({combat, revive, ambush});
    const auto chest = vision::chest_phase("active");
    const auto dungeon = vision::chest_phase("dungeon");
    const auto post = vision::chest_phase("post");
    // 打开动作必须看到下一阶段；原宝箱按钮仍在不能算成功，避免网络慢时重复点击。
    const auto opened = vision::chest_phase("opened");
    graph.route("Entry", {"Begin", "Reward", "Combat", "Revive", "Ambush", "Done"});
    graph.confirm("Begin", "chest.begin", "chest_observed", chest, quick ? J{"QuickOpen", "Dispatch"} : J{"Dispatch"});
    graph.route("Dispatch", {"Round0", "Reward", "Combat", "Revive", "Ambush", "Done"});
    graph.observe("Reward", reward, {"RewardAdvance"});
    graph.public_step("RewardAdvance", "chest-reward-continue", J::object(), {"AfterReward"},
        {{"AdvancedExit", {"AfterReward"}}}, reward);
    // 奖励可能连续多页，也可能直接返回迷宫或自动走到下一个宝箱。
    graph.route("AfterReward", {"ResumeDisarm", "Reward", "Combat", "Revive", "Ambush", "Done", "DoneAtNextChest"});
    graph.observe("ResumeDisarm", vision::chest_phase("disarm"), {quick ? "QuickRoute0" : "Round0"});
    graph.confirm("DoneAtNextChest", "chest.completed", "dungeon_resumed", flag, {"Terminal"});
    graph.observe("Combat", combat, {"CombatExit"});
    graph.handoff("CombatExit", "combat");
    graph.observe("Revive", revive, {"ReviveExit"});
    graph.handoff("ReviveExit", "revive");
    graph.observe("Ambush", ambush, {"AmbushExit"});
    graph.handoff("AmbushExit", "ambush");
    graph.confirm("Done", "chest.completed", "dungeon_resumed", dungeon, {"Terminal"});
    const J exits{"Reward", "Combat", "Revive", "Ambush", "Done"};
    auto after = [&](const std::string &next) {
        J choices{next};
        for (const auto &exit : exits) choices.push_back(exit);
        return choices;
    };
    if (quick) {
        graph.click("QuickOpen", chest, flag, opened, after("QuickRoute0"));
        graph.hit_limit("QuickOpen", 1);
        graph.delay_after("QuickOpen", 1000);
        graph.postcondition_budget("QuickOpen", 60000);
        graph.retry_menu_input("QuickOpen", C::all({chest, flag}), 3000);
        // 旧 quick 在 WHO=0 时以 -1 计算，最终位置为第六人；保留该实际坐标语义。
        const int role = preferred_character ? preferred_character - 1 : 5;
        const J position{258 + (role % 3) * 258, 1161 + (role / 3) * 184};
        for (unsigned i = 0; i < 3; ++i) {
            const auto suffix = std::to_string(i);
            J choices{"QuickRole" + suffix, "QuickDisarm0"};
            for (const auto &exit : exits) choices.push_back(exit);
            graph.route("QuickRoute" + suffix, choices);
            graph.public_step("QuickRole" + suffix, "chest-choose-character", {{"x", position[0]}, {"y", position[1]}, {"delay_ms", i < 2 ? 200 : 1000}},
                after(i < 2 ? "QuickRoute" + std::to_string(i + 1) : "QuickDisarm0"),
                {{"AdvancedExit", exits}}, C::all({chest, choose}));
            graph.hit_limit("QuickRole" + suffix, 1);
        }
        // 每次输入都是新帧意图，不把旧版的循环变成一串不可撤销的底层输入。
        auto disarm = [&](const std::string &name, const std::string &next) {
            graph.public_step(name, "chest-disarm", {{"delay_ms", 200}}, after(next), J::object(), C::all({chest, C::any({choose, opening})}));
            graph.hit_limit(name, 1);
        };
        for (unsigned i = 0; i < 30; ++i)
            disarm("QuickDisarm" + std::to_string(i), i < 29 ? "QuickDisarm" + std::to_string(i + 1) : "QuickDismiss0");
        for (unsigned i = 0; i < 3; ++i) {
            const auto suffix = std::to_string(i);
            graph.fixed_click("QuickDismiss" + suffix, chest, post, {1, 1}, after("QuickFallback" + suffix));
            graph.hit_limit("QuickDismiss" + suffix, 1);
            disarm("QuickFallback" + suffix, i < 2 ? "QuickDismiss" + std::to_string(i + 1) : "Dispatch");
        }
    }
    graph.recovery("NoCharacter", "chest.no_available_character");
    graph.handoff("RetryExit", "retry");
    // 旧 while 每轮重新识别选人/开启状态。一次子调用最多六轮，返回外层后
    // 候选池仍由 Run 持有；父 Session 的总预算不因正常返回而重置。
    for (unsigned round = 0; round < 6; ++round) {
        const auto prefix = "Round" + std::to_string(round);
        const auto next_round = round < 5 ? "Round" + std::to_string(round + 1) : "RetryExit";
        J choices{prefix + "Open", prefix + "Prepare", prefix + "Disarm0"};
        for (const auto &exit : exits) choices.push_back(exit);
        graph.route(prefix, choices);
        graph.click(prefix + "Open", chest, flag, opened, {prefix});
        graph.hit_limit(prefix + "Open", 3);
        graph.delay_after(prefix + "Open", 1000);
        graph.postcondition_budget(prefix + "Open", 60000);
        graph.retry_menu_input(prefix + "Open", C::all({chest, flag}), 3000);
        J selected{prefix + "Unavailable"};
        for (unsigned role = 0; role < 6; ++role)
            selected.push_back(prefix + "Role" + std::to_string(role));
        graph.chest_selection(prefix + "Prepare", C::all({chest, choose}), preferred_character, seed, selected);
        graph.observe(prefix + "Unavailable", C::business("/chest_has_character", false), {"NoCharacter"});
        for (unsigned role = 0; role < 6; ++role) {
            const auto name = prefix + "Role" + std::to_string(role);
            const int x = 258 + (role % 3) * 258, y = 1161 + (role / 3) * 184;
            auto fear = C::image("chestfear");
            fear["roi"] = {x - 125, y - 82, 250, 164};
            graph.observe(name, C::business("/chest_character", role), {name + "Choose", name + "Fear"});
            graph.public_step(name + "Choose", "chest-choose-character", {{"x", x}, {"y", y}, {"delay_ms", 1500}},
                {prefix + "Attempted"}, {{"AdvancedExit", exits}}, C::all({chest, choose, C::absent(fear)}));
            graph.observe(name + "Fear", C::all({chest, choose, fear}), {next_round});
        }
        graph.confirm(prefix + "Attempted", "chest.character", "chest_character_attempted", post,
                      after(prefix + "Disarm0"));
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            const auto name = prefix + "Disarm" + std::to_string(attempt);
            graph.public_step(name, "chest-disarm", {{"delay_ms", 300}},
                after(attempt < 7 ? prefix + "Disarm" + std::to_string(attempt + 1) : next_round), J::object(), C::all({chest, C::any({choose, opening})}));
            graph.hit_limit(name, 1);
        }
    }
    graph.interrupt_on(C::all({C::absent(J{{"mode", "input_clear"}}), C::absent(reward), C::absent(interrupted)}),
                       "chest.common_screen_requires_dispatch", "blocked");
    return graph.finish();
}
}
