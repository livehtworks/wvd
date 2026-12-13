#include "native_recognizers.hpp"
#include "platform/execution_timing.hpp"
#include "dialogue_probes.hpp"
#include "native_asset_resolver.hpp"
#include "template_language.hpp"
#include "games/wvd/tasks/locale_assets.hpp"
#include "search_regions.hpp"
#include "support_cards.hpp"
#include "skill_availability.hpp"
#include "bobber.hpp"
#include "games/wvd/fishing/unknown_window.hpp"
#include "boot_probes.hpp"
#include "navigation_probes.hpp"
#include "builtin_probes.hpp"
#include "combat_phase_probes.hpp"
#include "unknown_window.hpp"
#include "image_ops.hpp"
#include "games/wvd/business_condition.hpp"
#include "games/wvd/recovery/dialogue_policy.hpp"
#include <bit>
#include <cmath>
#include <chrono>
#include <exception>
#include <string_view>
#include <new>
#include <condition_variable>
#include <mutex>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>

namespace wvd::games::vision {
using J = nlohmann::json;
namespace {
// 分类器只在“不符合当前业务”时运行；中间已确认正常场景必须打断未知窗口。
// 不通过再次全局找图来清零，也不把运动/滚动等无关历史一起删除。
struct UnknownObservationWindow {
    UnknownWindow window;
    std::uint64_t known_scene_epoch{};
};
struct MovementSample {
    cv::Mat gray;
    std::chrono::steady_clock::time_point at;
    std::string evaluated_frame;
    J result;
    std::string context;
    bool completed{}, stopped{};
};
struct CausalityScrollSample {
    cv::Mat bgr;
    std::string frame_key;
};
struct QuietRegionSample {
    cv::Mat gray;
    cv::Rect area;
    std::chrono::steady_clock::time_point since;
    std::string frame_key;
    std::chrono::steady_clock::time_point observed_at;
};
struct ProgressRegionSample {
    cv::Mat gray;
    cv::Rect area;
    std::chrono::steady_clock::time_point sampled_at, changed_at;
    std::string frame_key;
};
struct CombatProgressSample {
    std::array<cv::Mat, 7> signature;
    std::chrono::steady_clock::time_point sampled_at, changed_at;
    std::string frame_key;
};
// The future turn queue and portrait border glow animate while a turn is stuck.
// Observe the current actor's face and each party member's HP/MP/SP text instead.
// Fixed 900x1600 viewport; seven normalized patches retain about13KiB per Service.
const std::array<cv::Rect, 7> combat_progress_regions{{
    {45,60,48,48},
    {140,1310,132,85}, {440,1310,132,85}, {740,1310,132,85},
    {140,1490,132,85}, {440,1490,132,85}, {740,1490,132,85}}};
std::array<cv::Mat, 7> combat_progress_signature(const cv::Mat &image) {
    std::array<cv::Mat, 7> result;
    for (std::size_t i = 0; i < result.size(); ++i) {
        cv::Mat gray, small, centered;
        cv::cvtColor(image(combat_progress_regions[i]), gray, cv::COLOR_BGR2GRAY);
        // The active party card pulses behind unchanged digits. Exclude its
        // border and remove the local background; only the text strokes vote.
        if (i != 0)
            cv::morphologyEx(gray, gray, cv::MORPH_TOPHAT,
                cv::getStructuringElement(cv::MORPH_RECT, {9,9}));
        cv::resize(gray, small, i == 0 ? cv::Size{16,16} : cv::Size{32,16}, 0, 0, cv::INTER_AREA);
        small.convertTo(centered, CV_32F);
        centered -= cv::mean(centered)[0];
        cv::normalize(centered, centered, 1, 0, cv::NORM_L2);
        result[i] = centered.reshape(1, 1);
    }
    return result;
}
void check(bool ok, const char *error) {
    if (!ok)
        throw std::runtime_error(error);
}
cv::Rect rect(const J &value, cv::Size size) {
    auto v = value.get<std::vector<int>>();
    check(v.size() == 4, "WVD_ROI_INVALID");
    check(v[0] >= 0 && v[1] >= 0 && v[2] > 0 && v[3] > 0 && v[2] <= size.width &&
              v[3] <= size.height && v[0] <= size.width - v[2] && v[1] <= size.height - v[3],
          "WVD_ROI_INVALID");
    return {v[0], v[1], v[2], v[3]};
}
J box(cv::Rect value) { return {value.x, value.y, value.width, value.height}; }
J decision(bool hit, cv::Rect area, J evidence, bool target = false) {
    return {{"schema", 1},
            {"outcome", hit ? "Hit" : "NoHit"},
            {"box", hit ? box(area) : J(nullptr)},
            {"target", target},
            {"evidence", std::move(evidence)}};
}
J dungeon_map_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return resource("dungeon.map.open", "zh-Hant");
    return {{"mode", "template"}, {"image", "mapFlag"}, {"threshold", 0.8}};
}
J combat_detail_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return resource("combat.skill.detail", "zh-Hant");
    return {{"mode", "template"}, {"image", "spellskill/skillDetail"}, {"threshold", 0.8},
            {"roi", {0, 600, 900, 1000}}};
}
J combat_confirm_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return resource("combat.skill.confirm", "zh-Hant");
    return {{"mode", "template"}, {"image", "OK"}, {"threshold", 0.8},
            {"roi", {0, 600, 900, 1000}}};
}
J character_panel_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return resource("character.panel", "zh-Hant");
    return {{"mode", "template"}, {"image", "trait"}, {"threshold", 0.8}};
}
J recovery_panel_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return resource("dungeon.recovery.panel", "zh-Hant");
    return {{"mode", "template"}, {"image", "recover"}, {"threshold", 0.8}};
}
J revival_probe(const J &bound) {
    if (bound.value("resource_locale", std::string{}) == "zh-Hant")
        return J{{"mode", "revival_prompt"}};
    return {{"mode", "template"}, {"image", "RiseAgain"}, {"threshold", 0.8}};
}
J match(const cv::Mat &source, cv::Mat templ, J p, recognition::Cache &cache,
        const std::string &key) {
    cv::Rect main(0, 0, source.cols, source.rows);
    if (p.contains("roi"))
        main = rect(p["roi"], source.size());
    double scale = p.value("scale", 1.0), threshold = p.value("threshold", 0.8);
    check(std::isfinite(scale) && scale >= 0.3 && scale <= 2.0, "WVD_SCALE_INVALID");
    check(std::isfinite(threshold) && threshold >= 0 && threshold <= 1, "THRESHOLD_INVALID");
    const cv::Size scaled = scale == 1.0 ? templ.size() :
        cv::Size(cvRound(templ.cols * scale), cvRound(templ.rows * scale));
    check(scaled.width > 0 && scaled.height > 0, "WVD_SCALE_INVALID");
    const auto cropped = p.contains("crop") ? rect(p["crop"], scaled).size() : scaled;
    check(cropped.width <= main.width && cropped.height <= main.height, "TEMPLATE_EXCEEDS_ROI");
    const bool bright = p.value("bright_mask", false);
    const bool grayscale = p.value("grayscale", false);
    const auto estimated = recognition::estimate_match_workspace(
        main.size(), cropped, bright ? 3 : grayscale ? 1 : 3, bright,
        p.contains("exclude"), scale != 1.0, p.contains("preprocess"));
    const auto assets_before = cache.decoded->stats();
    auto diagnostic = cache.diagnostics ? cache.diagnostics->begin({
        cache.source_id, std::hash<std::string>{}(key), estimated, source.cols, source.rows,
        main.width, main.height, cropped.width, cropped.height, bright ? 3 : grayscale ? 1 : 3,
        bright ? cv::TM_CCORR_NORMED : cv::TM_CCOEFF_NORMED, bright, grayscale,
        p.contains("exclude"), assets_before.retained_bytes, assets_before.in_use_bytes,
        cache.match_budget->stats().active_matches})
        : platform::MemoryDiagnostics::Slot{};
    try {
    static const std::atomic<bool> never_cancelled{false};
    const auto &cancelled = cache.cancelled ? *cache.cancelled : never_cancelled;
    auto ticket = cache.match_budget->acquire(estimated, cancelled);
    if (scale != 1.0) cv::resize(templ, templ, {}, scale, scale, cv::INTER_LINEAR);
    if (p.contains("crop")) templ = templ(rect(p["crop"], templ.size()));
    auto search = source(main);
    if (p.contains("exclude")) {
        search = search.clone();
        for (const auto &value : p["exclude"]) {
            auto excluded = rect(value, source.size()) & main;
            if (!excluded.empty()) {
                excluded.x -= main.x;
                excluded.y -= main.y;
                search(excluded).setTo(0);
            }
        }
    }
    cv::Mat scores;
    const auto match_started = std::chrono::steady_clock::now();
    if (bright) {
        int minimum = p.value("min_brightness", 145);
        check(minimum >= 0 && minimum <= 255, "WVD_MASK_INVALID");
        const auto mask_key = "mask:" + key + ":" +
            std::to_string(std::bit_cast<std::uint64_t>(scale)) + ":" +
            (p.contains("crop") ? p.at("crop").dump() : "full") + ":" +
            std::to_string(minimum);
        auto mask_lease = cache.decoded->load(mask_key, [&] {
            cv::Mat mask;
            cv::Mat gray;
            cv::cvtColor(templ, gray, cv::COLOR_BGR2GRAY);
            cv::inRange(gray, minimum, 255, mask);
            cv::dilate(mask, mask, cv::Mat::ones(2, 2, CV_8U));
            check(cv::countNonZero(mask) > 0, "WVD_MASK_EMPTY");
            return mask;
        }, cache.cancelled, &ticket);
        platform::timing::Scope measure(platform::timing::Part::Match);
        platform::timing::count(platform::timing::Counter::Matches);
        recognition::match_strips(search, templ, scores, cancelled, mask_lease.mat());
    } else if (grayscale) {
        cv::Mat gray_search, gray_template;
        cv::cvtColor(search, gray_search, cv::COLOR_BGR2GRAY);
        cv::cvtColor(templ, gray_template, cv::COLOR_BGR2GRAY);
        platform::timing::Scope measure(platform::timing::Part::Match);
        platform::timing::count(platform::timing::Counter::Matches);
        recognition::match_strips(gray_search, gray_template, scores, cancelled);
    } else {
        platform::timing::Scope measure(platform::timing::Part::Match);
        platform::timing::count(platform::timing::Counter::Matches);
        recognition::match_strips(search, templ, scores, cancelled);
    }
    const auto match_finished = std::chrono::steady_clock::now();
    for (int y = 0; y < scores.rows; ++y)
        for (int x = 0; x < scores.cols; ++x)
            if (!std::isfinite(scores.at<float>(y, x)))
                scores.at<float>(y, x) = -1;
    const auto sanitize_finished = std::chrono::steady_clock::now();
    double maximum{};
    cv::Point location;
    cv::minMaxLoc(scores, nullptr, &maximum, nullptr, &location);
    const auto reduce_finished = std::chrono::steady_clock::now();
    auto milliseconds = [](auto begin, auto end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };
    cv::Rect found(main.x + location.x, main.y + location.y, templ.cols, templ.rows);
    J evidence{{"best_score", maximum},
               {"best_box", box(found)},
               {"search_roi", box(main)},
               {"template_size", {templ.cols, templ.rows}},
               {"translation_travel_px", {main.width - templ.cols, main.height - templ.rows}},
               {"threshold", threshold},
               {"scale", scale},
               {"method", bright ? "CCORR_NORMED_BRIGHT_MASK" :
                   grayscale ? "CCOEFF_NORMED_GRAY" : "CCOEFF_NORMED"},
               // 只保存有界标量诊断，不保存像素，也不把耗时参与识别结果或缓存身份。
               {"timing_ms", {{"match", milliseconds(match_started, match_finished)},
                              {"sanitize", milliseconds(match_finished, sanitize_finished)},
                              {"reduce", milliseconds(sanitize_finished, reduce_finished)}}}};
    const auto assets_now = cache.decoded->stats();
    const auto work_now = cache.match_budget->stats();
    evidence["resources"] = {{"estimated_workspace_bytes", estimated},
        {"oversized_single", ticket.oversized_single()},
        {"active_matches", work_now.active_matches},
        {"peak_matches", work_now.peak_matches},
        {"peak_estimated_workspace_bytes", work_now.peak_estimated_workspace_bytes},
        {"cache_retained_bytes", assets_now.retained_bytes},
        {"cache_in_use_bytes", assets_now.in_use_bytes},
        {"cache_evictable_bytes", assets_now.evictable_bytes},
        {"cache_decode_count", assets_now.decode_count},
        {"cache_mask_build_count", assets_now.mask_build_count},
        {"diagnostic_write_failed", cache.diagnostics && cache.diagnostics->write_failed()}};
    if (p.value("multiple", false)) {
        std::vector<cv::Rect> rectangles;
        for (int y = 0; y < scores.rows; ++y)
            for (int x = 0; x < scores.cols; ++x)
                if (scores.at<float>(y, x) >= threshold) {
                    check(rectangles.size() < 200000, "WVD_MATCH_CANDIDATE_CAPACITY");
                    rectangles.emplace_back(x + main.x, y + main.y, templ.cols, templ.rows);
                    rectangles.push_back(rectangles.back());
                }
        cv::groupRectangles(rectangles, 1, 0.5);
        evidence["boxes"] = J::array();
        for (auto value : rectangles)
            evidence["boxes"].push_back(box(value));
    }
    return decision(maximum >= threshold, found, std::move(evidence), true);
    } catch (const std::bad_alloc &) { diagnostic.failure(-1); throw; }
    catch (const cv::Exception &error) {
        if (error.code == cv::Error::StsNoMem) diagnostic.failure(error.code);
        throw;
    } catch (const recognition::ResourcePressure &) { diagnostic.failure(-2); throw; }
}
J layout(const cv::Mat &source) {
    cv::Mat gray, mask, labels, stats, centers;
    cv::cvtColor(source, gray, cv::COLOR_BGR2GRAY);
    cv::inRange(gray, 120, 255, mask);
    cv::morphologyEx(mask, mask, cv::MORPH_CLOSE, cv::Mat::ones(2, 2, CV_8U));
    int count = cv::connectedComponentsWithStats(mask, labels, stats, centers, 8);
    std::vector<cv::Rect> components;
    for (int i = 1; i < count; ++i) {
        auto area = stats.at<int>(i, cv::CC_STAT_AREA);
        cv::Rect r(stats.at<int>(i, 0), stats.at<int>(i, 1), stats.at<int>(i, 2),
                   stats.at<int>(i, 3));
        if (area >= 6 && area <= 700 && r.width >= 2 && r.width <= 80 && r.height >= 8 &&
            r.height <= 70)
            components.push_back(r);
    }
    cv::Rect bounds;
    for (auto r : components)
        bounds = bounds.empty() ? r : bounds | r;
    bool hit = components.size() >= 3 && components.size() <= 8 && bounds.width >= 55 &&
               bounds.width <= 190 && bounds.height >= 18 && bounds.height <= 70 && bounds.y >= 5 &&
               bounds.y <= 80;
    return decision(hit, bounds,
                    {{"components", components.size()},
                     {"text_width", bounds.width},
                     {"text_height", bounds.height}},
                    false);
}
struct LeafMeasurements {
    struct Entry {
        std::mutex mutex;
        std::condition_variable ready;
        bool done{};
        J value;
        std::exception_ptr error;
    };
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<Entry>> entries;
};
struct LeafIdentities {
    struct Less {
        bool operator()(const J &a, const J &b) const {
            const auto left_mode = a.value("mode", ""), right_mode = b.value("mode", "");
            if (left_mode != right_mode) return left_mode < right_mode;
            if (left_mode != "template" && left_mode != "bright_mask") return a < b;
            auto left = a.begin(), right = b.begin();
            while (true) {
                if (left != a.end() && left.key() == "threshold") ++left;
                if (right != b.end() && right.key() == "threshold") ++right;
                if (left == a.end() || right == b.end()) return left == a.end() && right != b.end();
                if (left.key() != right.key()) return left.key() < right.key();
                if (left.value() != right.value()) return left.value() < right.value();
                ++left; ++right;
            }
        }
    };
    std::mutex mutex;
    std::map<J, std::uint64_t, Less> ids;
    std::size_t bytes{};
    std::optional<std::uint64_t> get(const J &condition) {
        std::lock_guard lock(mutex);
        if (const auto found = ids.find(condition); found != ids.end()) return found->second;
        const auto size = condition.dump().size();
        if (ids.size() >= 4096 || size > 8192 || bytes + size > 2 * 1024 * 1024) return {};
        const auto id = ids.size() + 1;
        ids.emplace(condition, id); bytes += size;
        return id;
    }
};
struct EvaluationMemo {
    // values 只放本轮新增叶子。父 memo/帧缓存始终只读，主线程在 parallel_for_ 返回后合并。
    std::map<std::string, J> values;
    const EvaluationMemo *parent{};
    const std::map<std::string, J> *frame_values{};
    std::string frame_prefix;
    std::shared_ptr<LeafMeasurements> measurements;
    std::shared_ptr<LeafIdentities> identities;
    const J *find(const std::string &key) const {
        if (const auto it = values.find(key); it != values.end()) return &it->second;
        if (parent) return parent->find(key);
        if (frame_values) {
            const auto it = frame_values->find(frame_prefix + key);
            if (it != frame_values->end()) return &it->second;
        }
        return nullptr;
    }
    // 语法树深度不等于正在并行。阻塞反证之后的纯子树也可同步分片，
    // 但已经进入分片的工作项不能再启动嵌套并行。
    bool in_parallel{};
    bool preserve_operand_eligibility{};
};
bool pure_condition(const J &p, unsigned depth = 0) {
    if (depth > 8 || !p.is_object() || !p.contains("mode") || !p.at("mode").is_string())
        return false;
    const auto mode = p.at("mode").get<std::string>();
    if (mode == "all" || mode == "any" || mode == "not") {
        if (!p.contains("conditions") || !p.at("conditions").is_array())
            return false;
        return std::all_of(p.at("conditions").begin(), p.at("conditions").end(),
                           [&](const J &child) { return pure_condition(child, depth + 1); });
    }
    // 只有已核对不读写时序状态的视觉模式可并行。business、movement_stopped、
    // 浮标历史等仍在原线程执行；未登记的新模式默认不并行。
    // blocking_screen/boot_post/party_death_post 会间接进入默认对话的四路扫描。
    // OpenCV 的嵌套 parallel_for_ 会串行执行内层，不能再将它们放入外层二路分片。
    return mode == "template" || mode == "combat_active" || mode == "boot_ready" ||
           mode == "party_death" || mode == "party_defeat" || mode == "pause" ||
           mode == "pause_negative" || mode == "auto_route_post" || mode == "focus_cursor" ||
           mode == "reached" || mode == "through_stair";
}
void validate_condition_depth(const J &p, unsigned depth = 0) {
    check(depth <= 8, "WVD_CONDITION_DEPTH");
    if (!p.is_object()) return;
    const auto mode = p.value("mode", "");
    if ((mode == "all" || mode == "any" || mode == "not") &&
        p.contains("conditions") && p.at("conditions").is_array())
        for (const auto &child : p.at("conditions")) validate_condition_depth(child, depth + 1);
}
J evaluate_uncached(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo);
J evaluate_conditions(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                      const J &bound, const recognition::Scope &scope,
                      recognition::Cache &cache, unsigned depth, EvaluationMemo &memo);
J evaluate_chest_phase(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo);
J evaluate_revival_prompt(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo);
J evaluate_impl(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                const J &bound, const recognition::Scope &scope,
                recognition::Cache &cache, unsigned depth, EvaluationMemo &memo) {
    platform::timing::count(platform::timing::Counter::ConditionVisits);
    // 作者条件的八层边界在入口校验；这里计的是内部配方调用栈。
    // revival_prompt -> combat_active -> 本地化模板不是新增作者条件层。
    check(depth <= 32, "WVD_RECIPE_DEPTH");
    // Resolve aliases before choosing a cache contract: a legacy template may
    // now be an OCR/composite probe with no template score at all.
    const auto localized = tasks::localize_implicit_probe(p, bound.value("resource_locale", ""));
    if (localized && *localized != p)
        return evaluate_impl(bundle, pixels, *localized, bound, scope, cache, depth, memo);
    const auto mode = p.value("mode", "");
    if (mode == "all" || mode == "any" || mode == "not")
        return evaluate_conditions(bundle, pixels, p, bound, scope, cache, depth, memo);
    if (mode == "chest_phase")
        return evaluate_chest_phase(bundle, pixels, p, bound, scope, cache, depth, memo);
    if (mode == "revival_prompt")
        return evaluate_revival_prompt(bundle, pixels, p, bound, scope, cache, depth, memo);
    // 普通单最佳匹配的测量值与最终阈值无关。复用 score/box，不能复用旧 Hit/NoHit。
    // ROI、预处理、缩放、遮罩和其它参数仍全部参与身份；multiple 不进入此路径。
    const bool single_template = (mode == "template" || mode == "bright_mask") && !p.value("multiple", false);
    if (!single_template && mode != "support_selection")
        return evaluate_uncached(bundle, pixels, p, bound, scope, cache, depth, memo);
    const double threshold = single_template ? p.value("threshold", .8) : .8;
    if (single_template) {
        check(std::isfinite(threshold) && threshold >= 0 && threshold <= 1, "THRESHOLD_INVALID");
    }
    const auto id = memo.identities->get(p);
    if (!id) return evaluate_uncached(bundle, pixels, p, bound, scope, cache, depth, memo);
    const auto key = "leaf:" + std::to_string(*id);
    const auto reuse = [&](const J &measured) {
        platform::timing::count(platform::timing::Counter::CacheHits);
        auto reused = measured;
        // 语言排除没有像素测量值，阈值变化也不能把它重新判成命中。
        // 保留原NoHit及原因，不伪造best_score来迎合测量缓存。
        if (single_template && reused.at("evidence").contains("best_score")) {
            auto &evidence = reused.at("evidence");
            const bool hit = evidence.at("best_score").get<double>() >= threshold;
            reused["outcome"] = hit ? "Hit" : "NoHit";
            reused["box"] = hit ? evidence.at("best_box") : J(nullptr);
            evidence["threshold"] = threshold;
        }
        return reused;
    };
    if (const auto *measured = memo.find(key)) return reuse(*measured);
    std::shared_ptr<LeafMeasurements::Entry> entry;
    bool producer = false;
    if (memo.measurements) {
        std::lock_guard lock(memo.measurements->mutex);
        const auto found = memo.measurements->entries.find(key);
        if (found != memo.measurements->entries.end()) entry = found->second;
        else if (memo.measurements->entries.size() < 256) {
            entry = std::make_shared<LeafMeasurements::Entry>();
            memo.measurements->entries.emplace(key, entry);
            producer = true;
        }
    }
    if (entry && !producer) {
        std::unique_lock lock(entry->mutex);
        while (!entry->done) {
            check(!scope.cancelled(), "RECOGNITION_CANCELLED");
            entry->ready.wait_for(lock, std::chrono::milliseconds{10});
        }
        if (entry->error) std::rethrow_exception(entry->error);
        return reuse(entry->value);
    }
    J result;
    try {
        platform::timing::count(platform::timing::Counter::UniqueLeaves);
        result = evaluate_uncached(bundle, pixels, p, bound, scope, cache, depth, memo);
        if (entry) {
            std::lock_guard lock(entry->mutex);
            entry->value = result;
            entry->done = true;
            entry->ready.notify_all();
        }
    } catch (...) {
        if (entry) {
            std::lock_guard lock(entry->mutex);
            entry->error = std::current_exception();
            entry->done = true;
            entry->ready.notify_all();
        }
        throw;
    }
    // 只缓存小型、无时序副作用的叶子证据；多框 JSON 不能变成第二份无界帧缓存。
    const bool measured_template = single_template && result.at("evidence").contains("best_score") &&
        result.at("evidence").at("best_score").is_number() && result.at("evidence").contains("best_box");
    if ((measured_template || p.value("mode", "") == "support_selection") && memo.values.size() < 256 &&
        !p.value("multiple", false) && result.dump().size() <= 8192)
        memo.values.emplace(key, result);
    return result;
}
struct ProbeBatch {
    std::vector<J> results;
    std::vector<std::exception_ptr> errors;
    const J &at(std::size_t index) const {
        if (errors.at(index))
            std::rethrow_exception(errors.at(index));
        return results.at(index);
    }
};
enum class BatchUse { OrderedFirst, EvaluateAll };
ProbeBatch evaluate_batch(const recognition::Bundle &bundle, recognition::Pixels pixels,
                         const J &probes, const J &bound, const recognition::Scope &scope,
                         recognition::Cache &cache, unsigned depth, EvaluationMemo &memo,
                         int partitions, BatchUse use = BatchUse::EvaluateAll) {
    check(partitions >= 1 && partitions <= 4, "WVD_PROBE_PARTITIONS_INVALID");
    ProbeBatch batch{std::vector<J>(probes.size()), std::vector<std::exception_ptr>(probes.size())};
    if (use == BatchUse::OrderedFirst) {
        for (std::size_t i = 0; i < probes.size(); ++i) {
            check(!scope.cancelled(), "RECOGNITION_CANCELLED");
            batch.results[i] = evaluate_impl(bundle, pixels, probes[i], bound, scope,
                                             cache, depth + 1, memo);
            const auto outcome = batch.results[i].value("outcome", "");
            if (outcome == "Hit" || outcome == "Error") break;
        }
        return batch;
    }
    std::vector<recognition::Cache> workers(partitions);
    std::vector<EvaluationMemo> worker_memos(partitions);
    for (auto &worker : worker_memos) {
        worker.in_parallel = true;
        worker.preserve_operand_eligibility = memo.preserve_operand_eligibility;
        worker.parent = &memo; // 外层同步等待期间不修改父 memo，不复制历史 JSON。
        worker.measurements = memo.measurements;
        worker.identities = memo.identities;
    }
    for (auto &worker : workers) {
        worker.decoded = cache.decoded;
        worker.match_budget = cache.match_budget;
        worker.diagnostics = cache.diagnostics;
        worker.cancelled = cache.cancelled;
        worker.source_id = cache.source_id;
        worker.frame_key = cache.frame_key;
        worker.frame_identity = cache.frame_identity;
    }
    std::atomic<bool> resource_failure{false};
    auto *metrics = platform::timing::active;
    platform::timing::Scope parallel_time(platform::timing::Part::ParallelWait);
    cv::parallel_for_(cv::Range(0, partitions), [&](const cv::Range &range) {
        platform::timing::Bind bind(metrics, true);
        for (int worker = range.start; worker < range.end; ++worker)
            for (std::size_t i = worker; i < probes.size(); i += partitions) {
                if (resource_failure || scope.cancelled()) break;
                try {
                    batch.results[i] = evaluate_impl(bundle, pixels, probes[i], bound, scope,
                        workers[worker], depth + 1, worker_memos[worker]);
                } catch (const std::bad_alloc &) {
                    resource_failure = true;
                    batch.errors[i] = std::current_exception();
                } catch (const recognition::ResourcePressure &) {
                    resource_failure = true;
                    batch.errors[i] = std::current_exception();
                } catch (const cv::Exception &error) {
                    if (error.code == cv::Error::StsNoMem) resource_failure = true;
                    batch.errors[i] = std::current_exception();
                } catch (...) {
                    batch.errors[i] = std::current_exception();
                }
            }
    }, partitions);
    parallel_time.finish();
    if (resource_failure) {
        // A concurrent transient refusal must never hide an allocator failure.
        std::exception_ptr low_commit;
        for (const auto &error : batch.errors)
            if (error) {
                try { std::rethrow_exception(error); }
                catch (const std::bad_alloc &) { throw; }
                catch (const recognition::ResourcePressure &p) {
                    if (std::string_view(p.what()) != "SYSTEM_COMMIT_PRESSURE") throw;
                    low_commit = error;
                }
                catch (const cv::Exception &cv_error) {
                    if (cv_error.code == cv::Error::StsNoMem) throw;
                } catch (...) {}
            }
        if (low_commit) std::rethrow_exception(low_commit);
    }
    check(!scope.cancelled(), "RECOGNITION_CANCELLED");
    // 工作线程已经同步结束。同帧、同scope、同参数的模板叶节点可供本次调用后继
    // 复用；否则后继反证会重做刚才的matchTemplate。只合并叶节点，不合并复合模式，
    // 避免其内部深度校验/时序状态被缓存绕过。异常不缓存，仍由消费顺序传播。
    for (const auto &worker : worker_memos)
        for (const auto &[key, value] : worker.values)
            if (memo.values.size() < 256 && !memo.find(key))
                memo.values.try_emplace(key, value);
    // Ordered candidates consume only reached results; exhaustive callers consume all.
    return batch;
}
J evaluate_conditions(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                      const J &bound, const recognition::Scope &scope,
                      recognition::Cache &cache, unsigned depth, EvaluationMemo &memo) {
    // 布尔树递归不进入大识别分派函数，避免每层携带所有场景的局部栈空间。
    check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
    const auto mode = p.at("mode").get<std::string>();
    const auto &children = p.at("conditions");
    check(children.is_array() && !children.empty() && children.size() <= 16 &&
              (mode != "not" || children.size() == 1), "WVD_CONDITIONS_INVALID");
    struct EligibilityScope {
        bool &value;
        bool previous;
        ~EligibilityScope() { value = previous; }
    } eligibility_scope{memo.preserve_operand_eligibility, memo.preserve_operand_eligibility};
    // any/not can turn a failed operand into a Hit; retain its input vetoes.
    memo.preserve_operand_eligibility = memo.preserve_operand_eligibility || mode != "all";
    bool all = true, any = false, action_eligible = true;
    J evidence = J::array();
    std::vector<J> evaluated(children.size());
    const bool parallel_conditions = mode == "any" && !memo.in_parallel && children.size() > 1 && pure_condition(p);
    if (parallel_conditions) {
        const auto batch = evaluate_batch(bundle, pixels, children, bound, scope, cache, depth, memo, 2);
        for (std::size_t i = 0; i < children.size(); ++i) evaluated[i] = batch.at(i);
    } else {
        for (std::size_t i = 0; i < children.size(); ++i) {
            evaluated[i] = evaluate_impl(bundle, pixels, children[i], bound, scope, cache, depth + 1, memo);
            check(evaluated[i].at("outcome") != "Error", "WVD_CONDITION_ERROR");
            if (mode == "all" && !memo.preserve_operand_eligibility && evaluated[i].at("outcome") == "NoHit") {
                evaluated.resize(i + 1);
                break;
            }
        }
    }
    // A failed conjunction cannot authorize input. For a successful conjunction,
    // every operand still contributes its input eligibility; any keeps its vetoes.
    for (auto &result : evaluated) {
        check(result.at("outcome") != "Error", "WVD_CONDITION_ERROR");
        const bool hit = result.at("outcome") == "Hit";
        all = all && hit;
        any = any || hit;
        action_eligible = action_eligible && result.value("action_eligible", true);
        evidence.push_back(std::move(result));
    }
    const auto area = scope.allowed_roi();
    auto result = decision(mode == "all" ? all : mode == "any" ? any : !any,
        cv::Rect(area.x, area.y, area.width, area.height), {{"conditions", std::move(evidence)},
            {"evaluation", parallel_conditions ? "opencv_two_way" : "sequential"}}, false);
    result["action_eligible"] = action_eligible;
    return result;
}
#if defined(_MSC_VER)
__declspec(noinline)
#endif
J evaluate_chest_phase(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo) {
    check(pixels.size.width > 0 && pixels.size.height > 0 &&
        pixels.bgr.size() == std::size_t(pixels.size.width) * pixels.size.height * 3, "WVD_PIXELS_INVALID");
    const auto area = scope.allowed_roi();
    const cv::Rect allowed_rect(area.x, area.y, area.width, area.height);
    const auto phase = p.at("phase").get<std::string>();
    check(p.size() == 2 && (phase == "active" || phase == "choose" || phase == "opening" ||
        phase == "reward" || phase == "combat" || phase == "revival" || phase == "ambush" ||
        phase == "dungeon" || phase == "post" || phase == "opened" || phase == "disarm" ||
        phase == "handoff" || phase == "choose_handoff"), "WVD_CHEST_PHASE_INVALID");
    const auto observe = [&](const J &probe) {
        const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
        check(result.at("outcome") != "Error", "WVD_CHEST_PHASE_ERROR");
        return result.at("outcome") == "Hit";
    };
    const auto stages = chest_page_condition().at("conditions");
    // The current chest stage comes before cross-flow classification. Death
    // prompts remain mandatory counter-evidence, never normal close targets.
    const int wanted = phase == "choose" ? 1 : phase == "opening" ? 2 : phase == "reward" ? 3 : -1;
    int stage = -1;
    // A frame has one stage, independent of which branch asked first.
    for (const int index : {2, 1, 0, 3})
        if (observe(stages.at(index))) { stage = index; break; }
    if (stage >= 0) {
        if (observe(J{{"mode", "party_death"}}) || observe(J{{"mode", "party_defeat"}}))
            return decision(false, {}, {{"phase", phase}, {"reason", "death_prompt"}}, false);
        const bool hit = wanted >= 0 ? stage == wanted : phase == "post" ||
            (phase == "active" && stage != 3) || (phase == "opened" && stage != 0) ||
            (phase == "disarm" && (stage == 1 || stage == 2)) ||
            (phase == "handoff" && stage == 3) || (phase == "choose_handoff" && stage >= 2);
        return decision(hit, allowed_rect, {{"phase", phase}, {"stage", stage}, {"current_stage_first", true}}, false);
    }
    if (wanted >= 0 || phase == "active" || phase == "disarm")
        return decision(false, {}, {{"phase", phase}, {"reason", "not_current_chest_stage"}}, false);
    const bool active_combat = observe(J{{"mode", "combat_active"}});
    const bool handoff = phase == "post" || phase == "opened" || phase == "handoff" || phase == "choose_handoff";
    if (active_combat)
        return decision(phase == "combat" || handoff, allowed_rect,
            {{"phase", phase}, {"stage", "combat"}}, false);
    bool hit = false;
    if (!hit && (phase == "dungeon" || handoff))
        hit = observe(J{{"mode", "template"}, {"image", "dungFlag"}, {"threshold", .8}});
    if (!hit && (phase == "revival" || handoff))
        hit = observe(revival_probe(bound));
    if (!hit && (phase == "ambush" || handoff))
        hit = observe(J{{"mode", "template"}, {"image", "ambush"}, {"threshold", .8}});
    return decision(hit, allowed_rect, {{"phase", phase}, {"stage", "handoff"}}, false);
}
#if defined(_MSC_VER)
__declspec(noinline)
#endif
J evaluate_revival_prompt(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo) {
    check(pixels.size.width > 0 && pixels.size.height > 0 &&
        pixels.bgr.size() == std::size_t(pixels.size.width) * pixels.size.height * 3, "WVD_PIXELS_INVALID");
    check(p.size() == 1, "WVD_REVIVAL_PARAMETERS_INVALID");
    // A live ACTIVE HUD proves this is not the post-defeat revival menu.
    // Keep this gate local: generic all/any must still propagate leaf errors.
    const auto active = evaluate_impl(bundle, pixels, {{"mode", "combat_active"}},
        bound, scope, cache, depth + 1, memo);
    if (active.at("outcome") == "Hit")
        return decision(false, {}, {{"reason", "active_combat_excludes_revival"}, {"ocr_skipped", true}}, false);
    for (const auto &probe : revival_normal_page_probes(bound.value("resource_locale", ""))) {
        const auto normal = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
        check(normal.at("outcome") != "Error", "WVD_REVIVAL_NORMAL_PAGE_ERROR");
        if (normal.at("outcome") != "Hit") continue;
        // A normal-page anchor cannot override either death handler.
        // Unknown/death pages retain the original OCR path and input gates.
        bool death = false;
        for (const auto *mode : {"party_death", "party_defeat"}) {
            const auto prompt = evaluate_impl(bundle, pixels, {{"mode", mode}}, bound, scope, cache, depth + 1, memo);
            check(prompt.at("outcome") != "Error", "WVD_REVIVAL_DEATH_GUARD_ERROR");
            death = death || prompt.at("outcome") == "Hit";
        }
        if (!death)
            return decision(false, {}, {{"reason", "normal_page_excludes_revival"},
                {"normal_page", probe}, {"ocr_skipped", true}}, false);
        break;
    }
    return evaluate_impl(bundle, pixels, implicit_ocr_probes("revival_prompt").at(0),
        bound, scope, cache, depth + 1, memo);
}
J evaluate_uncached(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p,
                    const J &bound, const recognition::Scope &scope,
                    recognition::Cache &cache, unsigned depth, EvaluationMemo &memo) {
    check(pixels.size.width > 0 && pixels.size.height > 0 &&
              pixels.bgr.size() == std::size_t(pixels.size.width) * pixels.size.height * 3,
          "WVD_PIXELS_INVALID");
    cv::Mat image(pixels.size.height, pixels.size.width, CV_8UC3,
                  const_cast<std::uint8_t *>(pixels.bgr.data()));
    if (p.contains("preprocess")) {
        const auto &transform = p["preprocess"];
        const auto operation = transform.at("operation").get<std::string>();
        check(operation == "multiply" || operation == "subtract", "WVD_COLOR_OPERATION_INVALID");
        if (image.total() > std::numeric_limits<std::uint64_t>::max() / 6)
            throw recognition::ResourcePressure("MATCH_WORKSPACE_OVERFLOW");
        const auto estimated = image.total() * 6;
        static const std::atomic<bool> never_cancelled{false};
        const auto assets_before = cache.decoded->stats();
        auto diagnostic = cache.diagnostics ? cache.diagnostics->begin({
            cache.source_id, 0, estimated, image.cols, image.rows,
            image.cols, image.rows, 0, 0, 3, -5, false, false, false,
            assets_before.retained_bytes, assets_before.in_use_bytes,
            cache.match_budget->stats().active_matches}) : platform::MemoryDiagnostics::Slot{};
        try {
            auto ticket = cache.match_budget->acquire(estimated,
                cache.cancelled ? *cache.cancelled : never_cancelled);
            image = transform_rgb(image, transform.at("rgb").get<std::array<double, 3>>(),
                                  operation == "subtract");
        } catch (const std::bad_alloc &) { diagnostic.failure(-1); throw; }
        catch (const recognition::ResourcePressure &) { diagnostic.failure(-2); throw; }
    }
    const J &aliases = bound.at("aliases");
    AssetResolver assets(bundle, aliases, cache);
    const auto allowed = scope.allowed_roi();
    const auto allowed_rect =
        rect(J{allowed.x, allowed.y, allowed.width, allowed.height}, image.size());
    if (p.contains("roi")) {
        const auto explicit_roi = rect(p.at("roi"), image.size());
        check((explicit_roi & allowed_rect) == explicit_roi, "WVD_ROI_OUTSIDE_SCOPE");
    }
    auto mode = p.at("mode").get<std::string>();
    const auto locale = bound.value("resource_locale", std::string{});
    const bool random_maze_events = bound.value("random_maze_events", true);
    if (mode == "supply_context") {
        struct Facts {
            std::string frame_key, locale;
            cv::Rect scope;
            SupplyPage page{SupplyPage::Unknown};
            bool eligible{true};
        };
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        auto found = cache.assets.find("supply.scene-plan");
        if (found == cache.assets.end()) {
            check(cache.assets.size() < 2048, "WVD_SESSION_ASSET_CAPACITY");
            found = cache.assets.emplace("supply.scene-plan", Facts{}).first;
        }
        auto &facts = std::any_cast<Facts &>(found->second);
        if (facts.frame_key != cache.frame_key || facts.scope != allowed_rect || facts.locale != locale) {
            Facts fresh; fresh.frame_key = cache.frame_key; fresh.scope = allowed_rect; fresh.locale = locale;
            fresh.page = classify_supply_page([&](const J &probe) {
                const auto result = evaluate_impl(bundle,pixels,probe,bound,scope,cache,depth+1,memo);
                check(result.at("outcome") != "Error", "WVD_SUPPLY_STAGE_RECOGNITION_ERROR");
                fresh.eligible = fresh.eligible && result.value("action_eligible",true);
                return result.at("outcome") == "Hit";
            });
            facts = std::move(fresh);
        }
        auto result = decision(supply_phase_matches(facts.page,p.at("phase").get<std::string>()),
            allowed_rect, {{"phase",p.at("phase")},{"classification",static_cast<unsigned>(facts.page)},
                {"plan","supply-stage-v1"}}, false);
        result["action_eligible"] = facts.eligible;
        return result;
    }
    if (p.contains("locale_only") && !bound.value("resource_locale", std::string{}).empty() &&
        p.at("locale_only") != bound.at("resource_locale"))
        return decision(false, {}, {{"reason", "inactive_language_variant"}}, false);
    if (!random_maze_events && tasks::random_maze_probe(p))
        return decision(false, {}, {{"reason", "outside_task_event_scope"}}, false);
    if ((mode == "template" || mode == "bright_mask" || mode == "multiple" ||
         mode == "harken_stair" || mode == "focus_cursor" || mode == "through_stair" || mode == "portrait") &&
        !template_language_enabled(p.at("image").get<std::string>(), bound.value("resource_locale", ""))) {
        // 不加载、不解码、不匹配其它语言。NoHit本身没有点击坐标；不得将当前
        // 语言的缺图/Error吞成NoHit，也不把这种跳过写成真实像素匹配失败。
        return decision(false, {}, {{"reason", "template_language_excluded"},
            {"image", p.at("image")}, {"resource_locale", bound.at("resource_locale")}});
    }
    if (mode == "ocr") {
        platform::timing::count(platform::timing::Counter::OcrCalls);
        check(!p.contains("preprocess"), "WVD_OCR_PREPROCESS_UNSUPPORTED");
        return scope.recognize_ocr(p);
    }
    if (mode == "combat_phase") {
        const auto phase = p.at("phase").get<std::string>();
        check((p.size() == 2 || (p.size() == 3 && phase == "target_handoff" &&
            p.contains("attack_mode") && p.at("attack_mode").is_boolean())) &&
            (phase == "clear" || phase == "menu" || phase == "ended" ||
            phase == "finished" || phase == "dungeon" || phase == "chest" || phase == "revival" ||
            phase == "detail_handoff" || phase == "target_handoff"), "WVD_COMBAT_PHASE_INVALID");
        J evidence = J::array();
        bool eligible = true;
        const auto observe = [&](const J &probe) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_COMBAT_PHASE_ERROR");
            eligible = eligible && result.value("action_eligible", true);
            const bool hit = result.at("outcome") == "Hit";
            evidence.push_back({{"probe", probe}, {"result", std::move(result)}});
            return hit;
        };
        const auto finish = [&](bool hit) {
            auto result = decision(hit, allowed_rect, {{"phase", phase}, {"probes", std::move(evidence)}});
            result["action_eligible"] = eligible;
            return result;
        };
        const bool active = observe(J{{"mode", "combat_active"}});
        const bool exit_phase = phase == "ended" || phase == "dungeon" || phase == "chest" || phase == "revival";
        // A live battle does not need dungeon/chest/revival classification.
        if (exit_phase && active) return finish(false);
        if ((phase == "clear" || phase == "menu") && !active) return finish(false);
        if (!active) {
            bool ended = false;
            const auto ends = combat_end_probes();
            if (phase == "dungeon") ended = observe(ends.at(0));
            else if (phase == "revival") ended = observe(ends.back());
            else if (phase == "chest") {
                const auto stages = chest_page_condition();
                for (const auto &probe : stages.at("conditions"))
                    if (observe(probe)) { ended = true; break; }
            } else for (const auto &probe : ends)
                if (observe(probe)) { ended = true; break; }
            if (exit_phase || phase == "detail_handoff" || !ended) return finish(ended);
        } else if (phase == "detail_handoff") {
            if (observe(combat_popup_probes().at(0)) || !observe(J{{"mode", "prepared_actor"}}))
                return finish(true);
            for (const auto *name : {"notenoughsp", "notenoughmp"})
                if (observe(J{{"mode", "template"}, {"image", name}, {"threshold", .8}})) return finish(true);
            return finish(false);
        }
        if (phase == "target_handoff") {
            const auto selection_page = p.value("attack_mode", false)
                ? combat_phase("menu") : combat_popup_probes().at(0);
            if (active && observe(selection_page) && observe(J{{"mode", "prepared_actor"}}))
                return finish(true);
            for (const auto *name : {"notenoughsp", "notenoughmp"})
                if (observe(J{{"mode", "template"}, {"image", name}, {"threshold", .8}})) return finish(true);
            for (const auto &probe : combat_popup_probes()) if (observe(probe)) return finish(false);
            return finish(true);
        }
        // Current phase first; generic all/any error propagation remains unchanged.
        for (const auto &probe : combat_popup_probes()) if (observe(probe)) return finish(false);
        if (phase == "menu") return finish(observe(J{{"mode", "template"}, {"image", "flee"},
            {"threshold", .8}, {"roi", {660,1080,240,220}}}));
        if (phase == "finished") for (const auto *name : {"notenoughsp", "notenoughmp"})
            if (observe(J{{"mode", "template"}, {"image", name}, {"threshold", .8}})) return finish(false);
        return finish(true);
    }
    if (mode == "combat_resource_error") {
        check(p.size() == 1, "WVD_RESOURCE_ERROR_PARAMETERS_INVALID");
        const auto active = evaluate_impl(bundle, pixels, {{"mode", "combat_active"}},
            bound, scope, cache, depth + 1, memo);
        if (active.at("outcome") != "Hit")
            return decision(false, {}, {{"reason", "not_combat"}, {"ocr_skipped", true}}, false);
        // Normal menu/detail frames cannot be resource-error modals. Avoid OCR
        // on every cast; only a blocked battle candidate needs text confirmation.
        for (const auto &normal : {resource("combat.menu.flee", "zh-Hant"), combat_detail_probe(bound)}) {
            const auto result = evaluate_impl(bundle, pixels, normal, bound, scope, cache, depth + 1, memo);
            if (result.at("outcome") == "Hit")
                return decision(false, {}, {{"reason", "normal_combat_page"}, {"ocr_skipped", true}}, false);
        }
        // Attack/defend animation hides NEXT without being an error dialog.
        // Only an idle targeting HUD can lead to the resource-modal OCR branch.
        const auto idle = evaluate_impl(bundle, pixels,
            {{"mode", "template"}, {"image", "next"}, {"threshold", .8}, {"roi", {0, 80, 900, 700}}},
            bound, scope, cache, depth + 1, memo);
        if (idle.at("outcome") != "Hit")
            return decision(false, {}, {{"reason", "combat_animation"}, {"ocr_skipped", true}}, false);
        return scope.recognize_ocr(combat_resource_error_text());
    }
    if (mode == "task_stop") {
        check(p.size() == 1, "WVD_TASK_STOP_PARAMETERS_INVALID");
        const auto policy = recovery::dialogue_policy_from_name(bound.value("dialogue_task", ""));
        for (const auto marker : recovery::dialogue_task_stops(policy)) {
            const auto observed = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", marker}},
                bound, scope, cache, depth + 1, memo);
            check(observed.at("outcome") != "Error", "WVD_TASK_STOP_RECOGNITION_ERROR");
            if (observed.at("outcome") == "Hit") {
                auto result = decision(true, allowed_rect, {{"stage", "task_stop"}, {"image", marker}, {"matched", observed}}, false);
                // 停点只有观察权，不提供点击中心或固定坐标动作许可。
                result["action_eligible"] = false;
                return result;
            }
        }
        return decision(false, {}, {{"stage", "no_task_stop"}}, false);
    }
    const bool stop_post = mode == "blocking_screen" || mode == "boot_post" || mode == "dialogue_post" ||
        mode == "special_dialogue_post" || mode == "map_route_post" || mode == "auto_route_post";
    const bool stop_excluded = mode == "boot_ready" || mode == "default_dialogue" || mode == "special_dialogue" ||
        mode == "auto_route_moving" || mode == "movement_stopped" || mode == "reached" || mode == "through_stair";
    if ((stop_post || stop_excluded) && !bound.value("dialogue_task", "").empty()) {
        const auto policy = recovery::dialogue_policy_from_name(bound.at("dialogue_task").get<std::string>());
        if (!recovery::dialogue_task_stops(policy).empty()) {
            // 先消费本阶段停点，再扫描普通场景/选项。只有后置分类允许返回停点；
            // 导航和对话的输入条件必须否定它，不能把停点当到达或已停止移动。
            check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
            const auto stopped = evaluate_impl(bundle, pixels, {{"mode", "task_stop"}}, bound, scope, cache, depth + 1, memo);
            check(stopped.at("outcome") != "Error", "WVD_TASK_STOP_RECOGNITION_ERROR");
            if (stopped.at("outcome") == "Hit") {
                if (mode == "movement_stopped") cache.assets.erase("movement.sample");
                return decision(stop_post, stop_post ? allowed_rect : cv::Rect{},
                    {{"stage", "task_stop"}, {"matched", stopped}}, false);
            }
        }
    }
    if (!bound.value("dialogue_task", "").empty() &&
        (mode == "blocking_screen" || mode == "boot_ready" || mode == "boot_post" || mode == "dialogue_post")) {
        const auto special = evaluate_impl(bundle, pixels, {{"mode", "special_dialogue"}}, bound, scope, cache, depth + 1, memo);
        check(special.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
        if (special.at("outcome") == "Hit")
            return decision(mode != "boot_ready", allowed_rect, {{"stage", "special_dialogue"}});
    }
    if (mode == "business") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto hit = games::business_condition(scope.business_value(p.at("field")), p, true);
        auto result = decision(hit, allowed_rect, {{"field", p.at("field")},
                               {"comparison", p.value("comparison", "eq")}, {"expected", p.at("value")}}, false);
        result["action_eligible"] = false;
        return result;
    }
    if (mode == "blocking_screen" && p.value("parallel_basic", false)) {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        // 基础探针按优先级逐项识别；已命中时不再启动无关尾项。
        const auto probes = blocking_probes(false, locale, random_maze_events);
        const auto matches = evaluate_batch(bundle, pixels, probes, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "WVD_BOOT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probes.at(i).value("image", probes.at(i).value("mode", "unknown"))}, {"matched", result}});
        }
        for (const auto *name : {"party_death", "default_dialogue", "party_defeat"}) {
            const auto result = evaluate_impl(bundle, pixels, {{"mode", name}}, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_BOOT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", name}, {"matched", result}});
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "boot_ready" && p.value("parallel_basic", false)) {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto probes = boot_probes(false, locale, random_maze_events);
        const auto matches = evaluate_batch(bundle, pixels, probes, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        // 按原稳定页优先级逐项计算；首项命中后不再安排尾项。
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "WVD_BOOT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probes.at(i).value("image", "combat_active")}, {"matched", result}});
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "causality_scroll") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        check(image.cols == 900 && image.rows == 1600, "WVD_VIEWPORT_INVALID");
        const auto operation = p.at("operation").get<std::string>();
        const auto direction = p.at("direction").get<std::string>();
        check((operation == "reference" || operation == "unchanged") && (direction == "up" || direction == "down"), "CAUSALITY_SCROLL_OPERATION_INVALID");
        const cv::Rect area(77, 349, 757, 1068);
        check((area & allowed_rect) == area, "WVD_ROI_OUTSIDE_SCOPE");
        const auto marker = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", p.at("image")}}, bound, scope, cache, depth + 1, memo);
        check(marker.at("outcome") != "Error", "CAUSALITY_PAGE_ERROR");
        if (marker.at("outcome") != "Hit") return decision(false, {}, {{"reason", "causality_page_not_confirmed"}});
        const std::string key = "causality.scroll:" + p.at("image").get<std::string>() + ":" + direction;
        auto found = cache.assets.find(key);
        if (operation == "reference") {
            check(found != cache.assets.end() || cache.assets.size() < 2048, "WVD_SESSION_ASSET_CAPACITY");
            cache.assets.insert_or_assign(key, CausalityScrollSample{image(area).clone(), cache.frame_key});
            auto result = decision(true, area, {{"reference_captured", true}}, false);
            result["action_eligible"] = false;
            return result;
        }
        check(found != cache.assets.end(), "CAUSALITY_REFERENCE_MISSING");
        const auto &reference = std::any_cast<const CausalityScrollSample &>(found->second);
        check(reference.frame_key != cache.frame_key, "CAUSALITY_NEW_FRAME_REQUIRED");
        cv::Mat difference;
        cv::absdiff(image(area), reference.bgr, difference);
        const auto channels = cv::mean(difference);
        const auto mean = (channels[0] + channels[1] + channels[2]) / (3 * 255);
        auto result = decision(mean < .006, area, {{"mean_difference", mean}, {"threshold", .006}}, false);
        result["action_eligible"] = false;
        return result;
    }
    if (mode == "fishing_unknown") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        bool known = false, suspended = false;
        for (auto name : {"fishing/cast", "fishing/striking", "fishing/CloseFishInfo"}) {
            const auto result = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", name}}, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "FISHING_UNKNOWN_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit") { known = true; break; }
        }
        if (!known) {
            for (const auto &probe : J::array({J{{"mode", "template"}, {"image", "dungFlag"}}, J{{"mode", "blocking_screen"}, {"parallel_basic", true}}})) {
                const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
                check(result.at("outcome") != "Error", "FISHING_UNKNOWN_RECOGNITION_ERROR");
                if (result.at("outcome") == "Hit") { suspended = true; break; }
            }
        }
        auto found = cache.assets.find("fishing.unknown");
        if (found == cache.assets.end()) {
            check(cache.assets.size() < 2048, "WVD_SESSION_ASSET_CAPACITY");
            found = cache.assets.emplace("fishing.unknown", fishing::UnknownWindow{}).first;
        }
        const auto expired = std::any_cast<fishing::UnknownWindow &>(found->second).observe(known, suspended, std::chrono::steady_clock::now());
        auto result = decision(expired, allowed_rect, {{"reason", known ? "fishing_page" : suspended ? "other_handler" : "unknown_page"}, {"timeout_seconds", 90}}, false);
        result["action_eligible"] = false;
        return result;
    }
    if (mode == "fishing_reward") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto page = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", "fishing/CloseFishInfo"}}, bound, scope, cache, depth + 1, memo);
        check(page.at("outcome") != "Error", "FISHING_REWARD_RECOGNITION_ERROR");
        if (page.at("outcome") != "Hit") return decision(false, {}, {{"reason", "no_fish_page"}});
        const auto blocked = evaluate_impl(bundle, pixels, {{"mode", "blocking_screen"}, {"parallel_basic", true}}, bound, scope, cache, depth + 1, memo);
        check(blocked.at("outcome") != "Error", "FISHING_REWARD_RECOGNITION_ERROR");
        if (blocked.at("outcome") == "Hit") return decision(false, {}, {{"reason", "blocking_screen"}});
        J candidates = J::array();
        for (auto name : {"size_small", "size_average", "size_large"})
            candidates.push_back({{"mode", "template"}, {"image", std::string("fishing/") + name}});
        for (auto name : {"鲈鱼", "雅罗", "鲶鱼", "鳟鱼", "鳗鱼", "三文鱼", "杂鱼"})
            candidates.push_back({{"mode", "template"}, {"image", std::string("fishing/") + name}, {"roi", {0, 1100, 900, 150}}});
        const auto matches = evaluate_batch(bundle, pixels, candidates, bound, scope, cache, depth, memo, 4);
        J scores = J::array();
        double size_score = -1, species_score = -1;
        std::size_t size = 3, species = 7;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "FISHING_REWARD_RECOGNITION_ERROR");
            if (result.at("evidence").value("reason", "") == "template_language_excluded") {
                scores.push_back(nullptr);
                continue;
            }
            const auto score = result.at("evidence").at("best_score").get<double>();
            scores.push_back(score);
            if (i < 3 && score > size_score) { size = i; size_score = score; }
            if (i >= 3 && score > species_score) { species = i - 3; species_score = score; }
        }
        if (species_score <= .9) species = 7;
        const auto selected = size_score <= .9 ? 24 : size * 8 + species;
        return decision(true, allowed_rect, {{"selected_index", selected}, {"scores", scores}, {"threshold", .9}}, false);
    }
    if (mode == "fishing_bait_empty") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto probe = [&](const char *name) {
            return evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", name},
                {"roi", {530, 1469, 120, 120}}, {"threshold", .8}}, bound, scope, cache, depth + 1, memo);
        };
        const auto empty = probe("fishing/nobait");
        check(empty.at("outcome") != "Error", "FISHING_BAIT_RECOGNITION_ERROR");
        if (empty.at("outcome") != "Hit") return decision(false, {}, {{"reason", "no_empty_marker"}});
        const auto eight = probe("fishing/8bait");
        check(eight.at("outcome") != "Error", "FISHING_BAIT_RECOGNITION_ERROR");
        if (eight.at("evidence").value("reason", "") == "template_language_excluded")
            return decision(false, {}, {{"reason", "bait_comparison_language_unavailable"}});
        const auto empty_score = empty.at("evidence").at("best_score").get<double>();
        const auto eight_score = eight.at("evidence").at("best_score").get<double>();
        // 0和8的轮廓接近；旧算法是同一ROI的严格分数比较，不能只见nobait就补饵。
        return decision(empty_score > eight_score, allowed_rect,
            {{"empty_score", empty_score}, {"eight_score", eight_score}}, false);
    }
    if (mode == "mining_reward") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        auto probe = [](const std::string &name) {
            return J{{"mode", "template"}, {"image", "FFXI/" + name}, {"roi", {4, 664, 890, 283}}, {"threshold", .8}};
        };
        auto received = evaluate_impl(bundle, pixels, probe("receive"), bound, scope, cache, depth + 1, memo);
        check(received.at("outcome") != "Error", "MINING_RECOGNITION_ERROR");
        if (received.at("outcome") != "Hit") return decision(false, {}, {{"reason", "no_reward_page"}});
        const auto blocked = evaluate_impl(bundle, pixels, {{"mode", "blocking_screen"}, {"parallel_basic", true}}, bound, scope, cache, depth + 1, memo);
        check(blocked.at("outcome") != "Error", "MINING_RECOGNITION_ERROR");
        if (blocked.at("outcome") == "Hit") return decision(false, {}, {{"reason", "blocking_screen"}});
        J candidates = J::array();
        for (auto name : {"fine", "high", "mid", "low", "refine", "alter", "sliver", "ouro", "lesser_full", "full"})
            candidates.push_back(probe(std::string("org_") + name));
        const auto matches = evaluate_batch(bundle, pixels, candidates, bound, scope, cache, depth, memo, 4);
        J scores = J::array();
        double best = -1;
        std::size_t selected = 10;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "MINING_RECOGNITION_ERROR");
            if (result.at("evidence").value("reason", "") == "template_language_excluded") {
                scores.push_back(nullptr);
                continue;
            }
            const auto score = result.at("evidence").at("best_score").get<double>();
            scores.push_back(score);
            if (score > best) { best = score; selected = i; }
        }
        if (best <= .9) selected = 10;
        return decision(true, allowed_rect, {{"selected_index", selected}, {"best_score", best},
            {"scores", scores}, {"threshold", .9}}, false);
    }
    if (mode == "dark_light_clear") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto stage = p.at("stage").get<std::string>();
        check(stage == "open" || stage == "confirm", "WVD_DARK_LIGHT_STAGE_INVALID");
        auto image_probe = [](const char *name) { return J{{"mode", "template"}, {"image", name}}; };
        J conditions = J::array({image_probe(stage == "open" ? "darklight" : "darklight_lightIt")});
        J excluded = J::array({J{{"mode", "combat_active"}}, revival_probe(bound)});
        for (const auto &probe : chest_stage_probes()) excluded.push_back(probe);
        if (stage == "open") {
            conditions.push_back(image_probe("dungFlag"));
            excluded.push_back(dungeon_map_probe(bound));
            excluded.push_back(character_panel_probe(bound));
            excluded.push_back(recovery_panel_probe(bound));
        }
        conditions.push_back({{"mode", "not"}, {"conditions", J::array({J{{"mode", "any"}, {"conditions", excluded}}})}});
        auto scene = evaluate_impl(bundle, pixels, {{"mode", "all"}, {"conditions", conditions}},
            bound, scope, cache, depth + 1, memo);
        check(scene.at("outcome") != "Error", "WVD_DARK_LIGHT_RECOGNITION_ERROR");
        if (scene.at("outcome") != "Hit") return scene;
        // 基础覆盖层可同帧四路扫描，仍按原优先级消费结果/错误。
        // 打开灯已证明Dungeon；按旧分类顺序，死亡和默认对话不能抢占正常Dungeon。
        const auto probes = blocking_probes(false, locale, random_maze_events);
        const auto matches = evaluate_batch(bundle, pixels, probes, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "WVD_DARK_LIGHT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(false, {}, {{"reason", "blocking_screen"}, {"matched", result}});
        }
        if (stage == "confirm")
            for (auto prompt : {"party_death", "default_dialogue", "party_defeat"}) {
                const auto result = evaluate_impl(bundle, pixels, {{"mode", prompt}}, bound, scope, cache, depth + 1, memo);
                check(result.at("outcome") != "Error", "WVD_DARK_LIGHT_RECOGNITION_ERROR");
                if (result.at("outcome") == "Hit")
                    return decision(false, {}, {{"reason", "higher_priority_prompt"}, {"matched", result}});
            }
        return decision(true, allowed_rect, {{"stage", stage}}, false);
    }
    if (mode == "dark_light_post") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        for (const auto &probe : J::array({J{{"mode", "template"}, {"image", "darklight_lightIt"}},
            J{{"mode", "boot_ready"}}, J{{"mode", "blocking_screen"}}})) {
            const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DARK_LIGHT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probe.value("image", probe.value("mode", ""))}}, false);
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "unknown_frozen" || mode == "unknown_exhausted") {
        check(!p.contains("roi") && !p.contains("preprocess") &&
            image.size() == cv::Size(900, 1600) &&
            allowed_rect == cv::Rect(0, 0, 900, 1600), "WVD_UNKNOWN_SCOPE_INVALID");
        const std::string key = "unknown.window";
        auto found = cache.assets.find(key);
        if (found == cache.assets.end()) {
            check(cache.assets.size() < 2048, "WVD_SESSION_ASSET_CAPACITY");
            found = cache.assets.emplace(key, UnknownObservationWindow{}).first;
        }
        auto &history = std::any_cast<UnknownObservationWindow &>(found->second);
        if (history.known_scene_epoch != cache.known_scene_epoch) {
            history.window.clear();
            history.known_scene_epoch = cache.known_scene_epoch;
        }
        auto &window = history.window;
        std::int64_t max_tries = 0;
        if (mode == "unknown_exhausted") {
            check(p.contains("max_tries") && p.at("max_tries").is_number_integer(), "WVD_UNKNOWN_LIMIT_INVALID");
            max_tries = p.at("max_tries").get<std::int64_t>();
        }
        // 先按已有分类识别正常页/覆盖层；已知静止页面不能成为“未知冻结”。
        J probes = p.value("classification", "legacy") == "scope_exhausted" ? J::array() : J::array({J{{"mode", "boot_ready"}, {"parallel_basic", true}}, J{{"mode", "blocking_screen"}, {"parallel_basic", true}},
            character_panel_probe(bound), recovery_panel_probe(bound), harken_floor_menu(),
            combat_detail_probe(bound)});
        if (p.contains("extra_known")) {
            check(p.at("extra_known").is_array() && p.at("extra_known").size() <= 16,
                "WVD_UNKNOWN_KNOWN_LIST_INVALID");
            for (const auto &probe : p.at("extra_known"))
                probes.push_back(probe);
        }
        std::optional<ProbeBatch> panel_matches;
        for (std::size_t i = 0; i < probes.size(); ++i) {
            // 两组正常页/覆盖层都未命中后，再按优先级检查面板反证；
            // 专属 extra_known 可能含时序状态，不能并行预先执行。
            if (i == 2 && p.value("classification", "legacy") != "scope_exhausted")
                panel_matches = evaluate_batch(bundle, pixels, J::array({probes[2], probes[3], probes[4]}),
                    bound, scope, cache, depth, memo, 3, BatchUse::OrderedFirst);
            const auto known = panel_matches && i >= 2 && i < 5 ? panel_matches->at(i - 2) :
                evaluate_impl(bundle, pixels, probes[i], bound, scope, cache, depth + 1, memo);
            check(known.at("outcome") != "Error", "WVD_UNKNOWN_RECOGNITION_ERROR");
            if (known.at("outcome") == "Hit") {
                window.clear();
                auto result = decision(false, {}, {{"reason", "known_scene"}, {"window_size", 0}});
                result["action_eligible"] = false;
                return result;
            }
        }
        // 只有冻结观察入口推进窗口。上限分支读同一轮已采样计数，不能再采一帧跳过第十帧结果。
        const auto sample = mode == "unknown_frozen" ? window.observe(image, std::chrono::steady_clock::now()) : window.latest();
        // 旧counter从0起，在本次检查末尾比较>=上限；因此上限N允许前N次未知观察。
        const bool exhausted = max_tries < 0 || sample.samples > static_cast<std::uint64_t>(max_tries);
        const bool hit = mode == "unknown_exhausted" ? exhausted : sample.frozen;
        auto result = decision(hit, allowed_rect, {{"reason", hit ? (mode == "unknown_exhausted" ? "unknown_try_limit" : "unknown_static_window") : "observing"},
            {"sampled", sample.sampled}, {"evaluated", sample.evaluated}, {"window_size", sample.window_size},
            {"samples", sample.samples}, {"max_tries", mode == "unknown_exhausted" ? J(max_tries) : J(nullptr)},
            {"total_difference", sample.total_difference}, {"threshold", .15}});
        result["action_eligible"] = false;
        return result;
    }
    if (mode == "party_death" || mode == "party_defeat") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        // 保持旧 IdentifyState 的正常状态优先级。先排除无死亡模板的绝大多数帧；
        // 命中后才核对正常场景与 Pause/角色详情，不能仅凭一个骷髅授权点击。
        const bool stop_only_selection = mode == "party_defeat" && locale == "zh-Hant";
        const J marker_probe = stop_only_selection
            ? J{{"mode", "multiple"}, {"image", "skull"}, {"roi", {0, 300, 900, 1300}}}
            : mode == "party_death" ? resource("party.rescue.marker")
                : J{{"mode", "template"}, {"image", "multipeopledead"}};
        auto marker = evaluate_impl(bundle, pixels, marker_probe, bound, scope, cache, depth + 1, memo);
        check(marker.at("outcome") != "Error", "WVD_DEATH_RECOGNITION_ERROR");
        if (marker.at("outcome") != "Hit")
            return decision(false, {}, {{"reason", "no_death_marker"}});
        // Without a captured Chinese selection page, multiple death icons only
        // authorize stopping for the user, never choosing or restarting.
        if (stop_only_selection && marker.at("evidence").at("boxes").size() < 2)
            return decision(false, {}, {{"reason", "multiple_death_icons_not_confirmed"}});
        if (mode == "party_defeat") {
            auto single = evaluate_impl(bundle, pixels, {{"mode", "party_death"}}, bound, scope, cache, depth + 1, memo);
            check(single.at("outcome") != "Error", "WVD_DEATH_RECOGNITION_ERROR");
            if (single.at("outcome") == "Hit")
                return decision(false, {}, {{"reason", "single_death_prompt_first"}});
        }
        J guards = J::array();
        for (const auto *name : {"dungFlag", "worldmapflag", "Inn"})
            guards.push_back({{"mode", "template"}, {"image", name}, {"threshold", .8}});
        guards.push_back(dungeon_map_probe(bound));
        for (const auto &probe : chest_stage_probes()) guards.push_back(probe);
        guards.push_back({{"mode", "combat_active"}});
        guards.push_back({{"mode", "pause_negative"}});
        for (const auto &probe : blocking_probes(false, locale, random_maze_events))
            guards.push_back(probe);
        for (const auto &guard : guards) {
            auto result = evaluate_impl(bundle, pixels, guard, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DEATH_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(false, {}, {{"reason", "known_scene_precedes_death"}, {"guard", guard}});
        }
        return decision(true, allowed_rect, {{"marker", marker}}, false);
    }
    if (mode == "party_death_post") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        // 连续死亡页优先返回自身的完整场景判断，不再跑一遍通用启动候选；
        // 离开死亡页后再按原通用顺序分派。这里不是改变 any/all 的求值契约。
        for (const auto &probe : J::array({J{{"mode", "party_death"}}, J{{"mode", "party_defeat"}},
                revival_probe(bound), J{{"mode", "boot_post"}}})) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DEATH_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probe.value("image", probe.value("mode", "unknown"))}});
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "map_route_post") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        // map | moving | encounter | outside 等价为下面的锚点并集。
        // 与auto_route_post不同：这里允许地图，但不额外加入复活/无目标提示。
        // 这是输入后的分类，不是下一次输入许可；实际执行的探针Error仍上报。
        for (const auto &probe : map_route_post_probes()) {
            const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_NAVIGATION_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probe.value("image", "combat_active")}}, false);
        }
        return decision(false, {}, {{"stage", "unknown"}}, false);
    }
    if (mode == "auto_route_moving") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto probes = auto_route_moving_probes();
        for (std::size_t i = 0; i < probes.size(); ++i) {
            const auto result = evaluate_impl(bundle, pixels, probes.at(i), bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_NAVIGATION_RECOGNITION_ERROR");
            const bool present = result.at("outcome") == "Hit";
            if (i == 0 ? !present : present)
                return decision(false, {}, {{"stage", "not_moving"}, {"probe", probes.at(i)}}, false);
        }
        return decision(true, allowed_rect, {{"stage", "moving"}}, false);
    }
    if (mode == "auto_route_post") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        auto observe = [&](const J &probe) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_NAVIGATION_RECOGNITION_ERROR");
            return result.at("outcome") == "Hit";
        };
        // The toast may vanish before the caller resumes. Classify it on the
        // input-result frame before accepting the persistent dungeon background.
        if (observe(navigation_no_route_probe(bound.value("resource_locale", "")))) {
            auto result = decision(true, allowed_rect, {{"stage", "navigation_no_route"}}, false);
            result["confirmed_result"] = {{"classification", "navigation_no_route"}};
            return result;
        }
        const bool map = observe(dungeon_map_probe(bound));
        // 原式 moving|encounter|outside|no_target 中，!map && dungFlag 足以证明结果；
        // 即使同时出现遭遇/退场图标也属于允许返回状态，不必重算所有排除条件。
        // 这里只作后置分类，绝不授权下一次输入；通用 any/all 的 Error 传播不变。
        if (!map && observe({{"mode", "template"}, {"image", "dungFlag"}, {"threshold", .8}}))
            return decision(true, allowed_rect, {{"stage", "dungeon"}});
        if (observe(J{{"mode", "supply_context"}, {"phase", "panel"}}))
            return decision(true, allowed_rect, {{"stage", "character_panel_handoff"}}, false);
        for (const auto &probe : auto_route_probes(bound.value("resource_locale", "")))
            if (observe(probe))
                return decision(true, allowed_rect, {{"stage", probe.value("image", "combat_active")}});
        if (!map)
            for (const auto &probe : auto_route_outside_probes())
                if (observe(probe))
                    return decision(true, allowed_rect, {{"stage", probe.at("image")}});
        return decision(false, {}, {{"stage", "unknown_or_map_only"}});
    }
    if (mode == "dialogue_post") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        // 连续选项先走完整对话反证，再查其它页面；不先串行扫一次所有启动覆盖层。
        for (const auto &probe : J::array({J{{"mode", "default_dialogue"}}, J{{"mode", "boot_post"}}})) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probe.at("mode")}}, false);
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "featured_request_accepted") {
        const auto target_image = p.value("image", "");
        check(!p.contains("roi") && !p.contains("preprocess") &&
            (target_image == "LBC/request" || target_image == "fordraig/RequestAccept") &&
            p.contains("accepted") && p.at("accepted").is_boolean(), "WVD_FEATURED_REQUEST_INVALID");
        const auto target = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", target_image}}, bound, scope, cache, depth + 1, memo);
        check(target.at("outcome") != "Error", "WVD_FEATURED_RECOGNITION_ERROR");
        if (target.at("outcome") != "Hit") return decision(false, {}, {{"reason", "request_missing"}});
        const auto position = target.at("box").get<std::vector<int>>();
        const int y = position.at(1) + position.at(3) / 2;
        // 旧ROI第四项是高度posY+200，不是底边。只明确还原NumPy对底部的裁剪，负起点拒绝。
        check(y >= 200 && y < 1600, "WVD_FEATURED_REQUEST_ROI_INVALID");
        const J roi{0, y - 200, 900, std::min(y + 200, 1800 - y)};
        const auto status = evaluate_impl(bundle, pixels, {{"mode", "template"}, {"image", "request_accepted"}, {"roi", roi}}, bound, scope, cache, depth + 1, memo);
        check(status.at("outcome") != "Error", "WVD_FEATURED_RECOGNITION_ERROR");
        return decision((status.at("outcome") == "Hit") == p.at("accepted").get<bool>(), allowed_rect,
            {{"accepted", status.at("outcome") == "Hit"}, {"effective_roi", roi}}, false);
    }
    if (mode == "special_dialogue_post") {
        check(!p.contains("roi") && !p.contains("preprocess") &&
            recovery::dialogue_policy_from_name(bound.value("dialogue_task", "")) != recovery::DialoguePolicy::Default, "WVD_SPECIAL_DIALOGUE_SCOPE_INVALID");
        const J probes = J::array({J{{"mode", "template"}, {"image", "bondmate_close"}, {"roi", {277, 751, 330, 600}}},
            J{{"mode", "boot_ready"}}, J{{"mode", "special_dialogue"}}, J{{"mode", "default_dialogue"}}, J{{"mode", "boot_post"}}});
        // 先确认关闭按钮/稳定页面，避免已命中仍串行扫描所有对话而让后置帧过期。
        for (const auto &probe : probes) {
            const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit") return decision(true, allowed_rect, {{"stage", probe.value("image", probe.at("mode").get<std::string>())}});
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "special_dialogue") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const auto task = bound.value("dialogue_task", "");
        const auto options = recovery::special_dialogue_options(recovery::dialogue_policy_from_name(task));
        if (task.empty()) return decision(false, {}, {{"reason", "no_special_dialogue"}});
        if (p.contains("selected")) check(p.at("selected").is_string() &&
            std::find(options.begin(), options.end(), p.at("selected").get<std::string>()) != options.end(), "WVD_DIALOGUE_OPTION_INVALID");
        J candidate;
        std::string selected;
        J probes = J::array();
        for (const auto option : options) probes.push_back({{"mode", "template"}, {"image", option}});
        // 专用选项最多三张，按原列表顺序命中即停，已执行的 Error 仍传播。
        // 专用对话包含后续反证，不放入外层并行白名单。
        const auto matches = evaluate_batch(bundle, pixels, probes, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        for (std::size_t i = 0; i < options.size(); ++i) {
            candidate = matches.at(i);
            check(candidate.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (candidate.at("outcome") == "Hit") { selected = options[i]; break; }
        }
        if (selected.empty()) return decision(false, {}, {{"reason", "no_special_option"}});
        if (p.contains("selected") && p.at("selected").get<std::string>() != selected)
            return decision(false, {}, {{"reason", "option_changed"}, {"selected", selected}});
        // 旧 IdentifyState 的专用选项先于善恶/祝福/沙人兜底，晚于正常场景、启动阻塞和死亡提示。
        auto guards = default_dialogue_normal_probes();
        for (const auto &probe : blocking_probes(false, locale, random_maze_events)) {
            const auto image_name = probe.value("image", "");
            if (image_name != "ambush" && image_name != "ignore" && image_name != "blessing" && image_name != "sandman_recover")
                guards.push_back(probe);
        }
        guards.push_back({{"mode", "party_death"}});
        const auto checked = evaluate_batch(bundle, pixels, guards, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        for (std::size_t i = 0; i < guards.size(); ++i) {
            const auto &result = checked.at(i);
            check(result.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit") return decision(false, {}, {{"reason", "normal_or_system_scene"}});
        }
        candidate["evidence"]["selected"] = selected;
        return candidate;
    }
    if (mode == "default_dialogue") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        if (p.contains("selected"))
            check(p.at("selected").is_string() && std::find(default_dialogue_names.begin(), default_dialogue_names.end(),
                  p.at("selected").get<std::string>()) != default_dialogue_names.end(), "WVD_DIALOGUE_OPTION_INVALID");
        if (!bound.value("resource_locale", std::string{}).empty() &&
            bound.at("resource_locale") != "en")
            return decision(false, {}, {{"reason", "default_dialogue_language_unavailable"},
                {"resource_locale", bound.at("resource_locale")}});
        if (!bound.value("dialogue_task", "").empty()) {
            const auto special = evaluate_impl(bundle, pixels, {{"mode", "special_dialogue"}}, bound, scope, cache, depth + 1, memo);
            check(special.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (special.at("outcome") == "Hit") return decision(false, {}, {{"reason", "special_dialogue_priority"}});
        }
        const auto candidates = default_dialogue_probes();
        const auto matches = evaluate_batch(bundle, pixels, candidates, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        std::optional<std::size_t> selected;
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto &result = matches.at(i);
            check(result.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit") { selected = i; break; }
        }
        // 无选项的普通帧不用再扫描整份启动候选；候选命中仍不能直接授权输入。
        if (!selected)
            return decision(false, {}, {{"reason", "no_default_option"}});
        auto guards = default_dialogue_normal_probes();
        const auto normal_count = guards.size();
        for (const auto &probe : blocking_probes(false, locale, random_maze_events))
            guards.push_back(probe);
        guards.push_back({{"mode", "party_death"}});
        const auto guarded = evaluate_batch(bundle, pixels, guards, bound, scope, cache, depth, memo, 4, BatchUse::OrderedFirst);
        for (std::size_t i = 0; i < guards.size(); ++i) {
            const auto &result = guarded.at(i);
            check(result.at("outcome") != "Error", "WVD_DIALOGUE_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(false, {}, {{"reason", i < normal_count ? "normal_scene" : "higher_priority_prompt"}});
        }
        const auto name = std::string(default_dialogue_names[*selected]);
        if (p.contains("selected") && p.at("selected").get<std::string>() != name)
            return decision(false, {}, {{"reason", "option_changed"}, {"selected", name}});
        auto result = matches.at(*selected);
        result["evidence"]["selected"] = name;
        return result;
    }
    if (mode == "combat_progress" || mode == "combat_stalled") {
        check(image.size() == cv::Size(900,1600), "WVD_COMBAT_PROGRESS_VIEWPORT_INVALID");
        for (const auto &area : combat_progress_regions)
            check((area & allowed_rect) == area, "WVD_ROI_OUTSIDE_SCOPE");
        const auto now = std::chrono::steady_clock::now();
        const bool reset = p.value("reset", false);
        // One fixed semantic sample, separate from the two generic region channels.
        const std::string key = "progress.combat_turn";
        auto found = cache.assets.find(key);
        if (found == cache.assets.end() || reset) {
            cache.assets.insert_or_assign(key, CombatProgressSample{
                combat_progress_signature(image), now, now, cache.frame_key});
            return decision(reset, allowed_rect, {{"reason", "combat_progress_baseline_recorded"}}, false);
        }
        auto &sample = std::any_cast<CombatProgressSample &>(found->second);
        if (sample.frame_key == cache.frame_key || now - sample.sampled_at < std::chrono::seconds{1}) {
            const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(sample.sampled_at - sample.changed_at).count();
            return decision(mode == "combat_stalled" && idle >= 60000, allowed_rect,
                {{"reason", "awaiting_combat_progress_sample"}, {"idle_ms", idle}}, false);
        }
        if (now - sample.sampled_at > std::chrono::seconds{15}) sample.changed_at = now;
        auto signature = combat_progress_signature(image);
        bool changed = false;
        J similarities = J::array();
        for (std::size_t i = 0; i < signature.size(); ++i) {
            const bool was_empty = cv::norm(sample.signature[i]) < 1e-6;
            const bool is_empty = cv::norm(signature[i]) < 1e-6;
            const double similarity = was_empty || is_empty ? (was_empty == is_empty ? 1. : 0.) :
                std::clamp(sample.signature[i].dot(signature[i]), -1., 1.);
            similarities.push_back(similarity);
            changed |= similarity < (i == 0 ? .90 : .995);
        }
        if (changed) sample.changed_at = now;
        sample.signature = std::move(signature);
        sample.sampled_at = now;
        sample.frame_key = cache.frame_key;
        const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(now - sample.changed_at).count();
        return decision(mode == "combat_stalled" ? idle >= 60000 : changed, allowed_rect,
            {{"basis", "current_actor_party_values"}, {"similarities", std::move(similarities)},
             {"idle_ms", idle}}, false);
    }
    if (mode == "region_changed" || mode == "region_stalled") {
        const auto area = rect(p.at("roi"), image.size());
        const auto channel = p.at("channel").get<std::string>();
        check((channel == "navigation" || channel == "combat") && area.area() <= 180000,
              "WVD_PROGRESS_REGION_INVALID");
        cv::Mat gray;
        cv::cvtColor(image(area), gray, cv::COLOR_BGR2GRAY);
        const auto now = std::chrono::steady_clock::now();
        // 每个会话最多两份业务区域样本；不看场景火焰、怪物呼吸等背景动画。
        const auto key = "progress." + channel;
        auto found = cache.assets.find(key);
        const bool reset = p.value("reset", false);
        if (found == cache.assets.end() || reset) {
            cache.assets.insert_or_assign(key, ProgressRegionSample{gray, area, now, now, cache.frame_key});
            return decision(reset, area, {{"reason", "progress_baseline_recorded"}}, false);
        }
        auto &sample = std::any_cast<ProgressRegionSample &>(found->second);
        // 中途在处理网络/剧情或完整技能子流程时没有连续采样，不能把缺证据的
        // 时间算成画面静止。局部输入本身仍受自己的无响应期限保护。
        if (now - sample.sampled_at > std::chrono::seconds{15}) sample.changed_at = now;
        if (sample.area != area) {
            sample = ProgressRegionSample{gray, area, now, now, cache.frame_key};
            return decision(false, {}, {{"reason", "progress_region_reset"}});
        }
        if (sample.frame_key == cache.frame_key || now - sample.sampled_at < std::chrono::seconds{1})
            return decision(false, {}, {{"reason", "awaiting_progress_sample"}});
        cv::Mat difference;
        const bool minimap = mode == "region_stalled" && channel == "navigation";
        if (minimap) {
            // 半透明小地图会透出场景明暗。只比较局部纹理变化，保留位移产生的边缘。
            cv::Mat delta, illumination;
            cv::subtract(gray, sample.gray, delta, cv::noArray(), CV_16S);
            cv::GaussianBlur(delta, illumination, {0, 0}, 2.0);
            cv::absdiff(delta, illumination, difference);
        } else {
            cv::absdiff(gray, sample.gray, difference);
        }
        const double changed = double(cv::countNonZero(difference > 20)) / difference.total();
        if (changed > 0.02) sample.changed_at = now;
        // 小幅连续滑动应累计到可检测的位移，不能每次采样都丢掉参照帧。
        if (!minimap || changed > 0.02) sample.gray = std::move(gray);
        sample.sampled_at = now;
        sample.frame_key = cache.frame_key;
        const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - sample.changed_at).count();
        const bool hit = mode == "region_stalled" ? idle_ms >= 60000 : changed > 0.02;
        return decision(hit, area, {{"changed_fraction", changed}, {"idle_ms", idle_ms}}, false);
    }
    if (mode == "region_quiet") {
        const auto area = rect(p.at("roi"), image.size());
        const auto settle_ms = p.value("settle_ms", 1000);
        check(settle_ms >= 250 && settle_ms <= 10000 && area.area() <= 90000, "WVD_QUIET_REGION_INVALID");
        cv::Mat gray;
        cv::cvtColor(image(area), gray, cv::COLOR_BGR2GRAY);
        const auto now = std::chrono::steady_clock::now();
        // 会话只保留一个小ROI样本，不能随作者参数/ROI数量增长像素缓存。
        const auto key = "retry.quiet";
        auto found = cache.assets.find(key);
        if (found == cache.assets.end()) {
            found = cache.assets.emplace(key, QuietRegionSample{gray, area, now, cache.frame_key, now}).first;
            return decision(false, {}, {{"reason", "collecting_region_sample"}});
        }
        auto &sample = std::any_cast<QuietRegionSample &>(found->second);
        if (sample.area != area) {
            sample = QuietRegionSample{gray, area, now, cache.frame_key, now};
            return decision(false, {}, {{"reason", "region_changed"}});
        }
        // 同帧复核必须保持同一结论，不能把已通过的静止证据在输入前改成NoHit。
        // 使用最后采样时刻而非当前时刻，避免仅重复读取旧帧就累积出静止时间。
        if (sample.frame_key == cache.frame_key) {
            const bool quiet = sample.observed_at - sample.since >= std::chrono::milliseconds{settle_ms};
            return decision(quiet, area, {{"reason", "same_region_frame"}, {"settle_ms", settle_ms}});
        }
        cv::Mat difference;
        cv::absdiff(gray, sample.gray, difference);
        const auto changed = double(cv::countNonZero(difference > 12)) / difference.total();
        // 只看调用者给的提示小区域，不拿人物、火把等全屏运动推断加载或死机。
        // 静止仅授权菜单复核，不证明联网成功或业务完成。
        if (changed > 0.002) sample.since = now;
        sample.gray = std::move(gray);
        sample.frame_key = cache.frame_key;
        sample.observed_at = now;
        const bool quiet = now - sample.since >= std::chrono::milliseconds{settle_ms};
        return decision(quiet, area, {{"reason", quiet ? "region_quiet" : "region_changing"},
            {"changed_fraction", changed}, {"settle_ms", settle_ms}});
    }
    if (mode == "input_clear") {
        for (const auto &probe : input_blockers(p.value("phase", ""), locale, random_maze_events)) {
            const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_INPUT_GUARD_ERROR");
            if (result.at("outcome") == "Hit") return decision(false, {}, {{"reason", "local_overlay"}});
        }
        return decision(true, allowed_rect, {{"reason", "local_input_clear"}});
    }
    if (mode == "exception_screen" || mode == "special_screen") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        auto probes = mode == "exception_screen" ? exception_probes(locale) : special_screen_probes(locale, random_maze_events);
        if (mode == "special_screen") probes.push_back(ordinary_story_page());
        // 分组内按已知优先级顺序判断；命中后不再穷举其余页面，实际 Error 仍传播。
        for (const auto &probe : probes) {
            const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_DIAGNOSTIC_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"group", mode}, {"matched", result}});
        }
        return decision(false, {}, {{"group", mode}, {"stage", "unknown"}});
    }
    if (mode == "target_chest_end") {
        check(p.size() == 1, "TARGET_CHEST_END_PARAMETERS_INVALID");
        const auto observe = [&](const J &probe) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "TARGET_CHEST_END_RECOGNITION_ERROR");
            return result;
        };
        if (observe(J{{"mode", "combat_active"}}).at("outcome") == "Hit")
            return decision(false, {}, {{"reason", "battle_still_present"}}, false);
        for (const auto &probe : task_probes(chest_stage_probes(), locale, random_maze_events)) {
            auto chest_end = observe(probe);
            if (chest_end.at("outcome") != "Hit") continue;
            if (observe(J{{"mode", "input_clear"}, {"phase", "combat"}}).at("outcome") != "Hit" ||
                observe(revival_probe(bound)).at("outcome") == "Hit")
                return decision(false, {}, {{"reason", "chest_end_obstructed"}}, false);
            return decision(true, allowed_rect, {{"reason", "battle_ended_at_chest"}, {"matched", std::move(chest_end)}}, false);
        }
        return decision(false, {}, {{"reason", "no_chest_end_evidence"}}, false);
    }
    if (mode == "boot_ready" || mode == "boot_post" || mode == "blocking_screen") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        if (mode == "boot_post") {
            // 后置只证明进入已知页，不选择输入目标。先查正常页，避免下载已返回游戏后
            // 仍扫描全部默认对话/死亡候选而超过2秒帧龄；输入前的覆盖层优先级不变。
            for (const auto &probe : boot_probes(false, locale, random_maze_events)) {
                const auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
                check(result.at("outcome") != "Error", "WVD_BOOT_RECOGNITION_ERROR");
                if (result.at("outcome") == "Hit")
                    return decision(true, allowed_rect, {{"stage", probe.value("image", "combat_active")}, {"matched", result}});
            }
        }
        // 旧 WaitGameBootReady 是顺序候选，不是把全部条件都求完的 boolean any。
        // 只省去命中后的无关检查；实际执行探针的 Error 仍直接传播，未知仍 NoHit。
        for (const auto &probe : mode == "blocking_screen" ? blocking_probes(true, locale, random_maze_events) : boot_probes(mode == "boot_post", locale, random_maze_events)) {
            auto result = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            check(result.at("outcome") != "Error", "WVD_BOOT_RECOGNITION_ERROR");
            if (result.at("outcome") == "Hit")
                return decision(true, allowed_rect, {{"stage", probe.value("image", probe.value("mode", "unknown"))}, {"matched", result}});
        }
        return decision(false, {}, {{"stage", "unknown"}});
    }
    if (mode == "fishing_bobber") {
        check(!p.contains("roi") && !p.contains("preprocess"), "WVD_COMPOSITE_SCOPE_INVALID");
        const cv::Rect field(250, 500, 400, 600);
        check((field & allowed_rect) == field, "WVD_ROI_OUTSIDE_SCOPE");
        const auto result = detect_bobber(image(field), assets.load("fishing/bobber"),
            cache, std::hash<std::string>{}(assets.canonical_key("fishing/bobber")));
        // 原Farm先CutRoI再调用浮标算法。这里输出存在性，不把局部坐标当全屏点击点。
        return decision(result.at("outcome") == "Hit", allowed_rect,
            {{"roi", {250, 500, 400, 600}}, {"local_detections", result.at("evidence").at("detections")}}, false);
    }
    if (mode == "bobber") {
        check(allowed_rect == cv::Rect(0, 0, image.cols, image.rows), "WVD_ROI_OUTSIDE_SCOPE");
        return detect_bobber(image, assets.load("fishing/bobber"), cache,
            std::hash<std::string>{}(assets.canonical_key("fishing/bobber")));
    }
    auto one = [&](const std::string &name, J parameters) {
        auto probe = parameters;
        probe["mode"] = parameters.value("mode", "template");
        probe["image"] = name;
        const auto resolved = tasks::localize_implicit_probe(probe, locale);
        if (resolved && *resolved != probe)
            return evaluate_impl(bundle, pixels, *resolved, bound, scope, cache, depth + 1, memo);
        if (!template_language_enabled(name, locale))
            return decision(false, {}, {{"reason", "template_language_excluded"}, {"image", name}}, false);
        const bool has_roi = parameters.contains("roi");
        auto effective = has_roi ? rect(parameters.at("roi"), image.size()) : allowed_rect;
        check((effective & allowed_rect) == effective, "WVD_ROI_OUTSIDE_SCOPE");
        parameters["roi"] = box(effective);
        auto templ = assets.load(name);
        auto result = match(image, templ, parameters, cache, assets.canonical_key(name));
        result["effective_roi"] = box(effective);
        result["roi_source"] = parameters.value("roi_source", has_roi ? "explicit" : "scope");
        return result;
    };
    if (mode == "navigation_resume_unavailable") {
        // 先匹配循环箭头轮廓，再检测字形自身的亮度，不把深色背景当按钮。
        auto result = one("resume", {{"roi", {680, 220, 135, 150}}, {"threshold", .8}});
        if (result.at("outcome") != "Hit") return result;
        const auto area = rect(result.at("box"), image.size());
        auto templ = assets.load("resume");
        cv::Mat template_gray, glyph_mask, gray, bright;
        cv::cvtColor(templ, template_gray, cv::COLOR_BGR2GRAY);
        cv::threshold(template_gray, glyph_mask, 80, 255, cv::THRESH_BINARY);
        const int glyph_pixels = cv::countNonZero(glyph_mask);
        check(glyph_pixels > 0, "WVD_RESUME_GLYPH_INVALID");
        cv::cvtColor(image(area), gray, cv::COLOR_BGR2GRAY);
        cv::threshold(gray, bright, 99, 255, cv::THRESH_BINARY);
        cv::bitwise_and(bright, glyph_mask, bright);
        const double fraction = double(cv::countNonZero(bright)) / glyph_pixels;
        return decision(fraction < .1, area, {{"glyph_bright_fraction", fraction},
            {"brightness_threshold", 100}, {"max_bright_fraction", .1},
            {"template_evidence", result}}, false);
    }
    if (mode == "movement_stopped") {
        // 沿用旧移动检查的 3 秒间隔和小地图 ROI，只保存一个 Session 内的灰度副本。
        // Hit 仅表示需要重新打开地图检查，不表示目标完成或整局游戏卡死。
        check(image.cols == 900 && image.rows == 1600, "WVD_VIEWPORT_INVALID");
        if (cache.frame_identity.foreground_application != "jp.co.drecom.wizardry.daphne") {
            cache.assets.erase("movement.sample");
            return decision(false, {}, {{"reason", "game_not_foreground"}}, false);
        }
        const cv::Rect area(650, 25, 225, 225);
        check((area & allowed_rect) == area, "WVD_ROI_OUTSIDE_SCOPE");
        const auto probes = movement_page_probes(locale);
        const auto dungeon = evaluate_impl(bundle, pixels, probes.at(0), bound, scope, cache, depth + 1, memo);
        const auto map = evaluate_impl(bundle, pixels, probes.at(1),
            bound, scope, cache, depth + 1, memo);
        check(map.at("outcome") != "Error", "WVD_NAVIGATION_RECOGNITION_ERROR");
        const std::string key = "movement.sample";
        const auto scene = evaluate_impl(bundle, pixels, probes.at(2),
            bound, scope, cache, depth + 1, memo);
        const auto clear = evaluate_impl(bundle, pixels, probes.at(3),
            bound, scope, cache, depth + 1, memo);
        check(scene.at("outcome") != "Error" && clear.at("outcome") != "Error", "WVD_NAVIGATION_RECOGNITION_ERROR");
        if (dungeon.at("outcome") != "Hit" || map.at("outcome") == "Hit" ||
            scene.at("outcome") != "Hit" || clear.at("outcome") != "Hit") {
            cache.assets.erase(key);
            return decision(false, {}, {{"reason", "not_moving_scene"}});
        }
        cv::Mat gray;
        cv::cvtColor(image(area), gray, cv::COLOR_BGR2GRAY);
        const auto now = std::chrono::steady_clock::now();
        const auto &identity = cache.frame_identity;
        const auto context = J::array({identity.device_id, identity.game_id, identity.pack_revision,
            identity.viewport_id, identity.generation, identity.action_epoch, identity.connection_generation,
            identity.backend, identity.foreground_application, identity.display_rotation,
            identity.raw_size.width, identity.raw_size.height, p.value("scope", "navigation")}).dump();
        auto found = cache.assets.find(key);
        if (found != cache.assets.end() && std::any_cast<MovementSample &>(found->second).context != context) {
            cache.assets.erase(found);
            found = cache.assets.end();
        }
        if (found == cache.assets.end()) {
            check(cache.assets.size() < 2048, "WVD_SESSION_ASSET_CAPACITY");
            auto result = decision(false, {}, {{"reason", "first_sample"}});
            cache.assets.emplace(key, MovementSample{gray, now, cache.frame_key, result, context});
            return result;
        }
        auto &previous = std::any_cast<MovementSample &>(found->second);
        // Arrived and Stopped can inspect the same frame through different composites.
        // Sampling once must not consume the evidence needed by the next branch.
        if (previous.evaluated_frame == cache.frame_key) return previous.result;
        previous.evaluated_frame = cache.frame_key;
        cv::Mat difference;
        cv::absdiff(gray, previous.gray, difference);
        const double mean = cv::mean(difference)[0] / 255;
        // A fresh-frame motion counterexample revokes a completed stop immediately.
        if (mean >= 0.1) { previous.completed = false; previous.stopped = false; }
        if (now - previous.at < std::chrono::seconds(3)) {
            const bool held = previous.completed && previous.stopped;
            previous.result = decision(held, held ? area : cv::Rect{},
                {{"reason", held ? "completed_sample_revalidated" : "sample_interval"},
                 {"mean_difference", mean}, {"threshold", 0.1}}, false);
            return previous.result;
        }
        previous.gray = std::move(gray);
        previous.at = now;
        previous.completed = true;
        previous.stopped = mean < 0.1;
        previous.result = decision(mean < 0.1, area, {{"mean_difference", mean}, {"threshold", 0.1}}, false);
        return previous.result;
    }
    if (mode == "template" || mode == "bright_mask" || mode == "multiple") {
        auto parameters = p;
        parameters["roi_source"] = p.contains("roi") ? "explicit" : "scope";
        if (!p.contains("roi") && p.value("default_roi", false)) {
            const auto name = p.at("image").get<std::string>();
            if (name == "next" || name == "combatTarget")
                parameters["roi"] = combat_target_search_roi();
            else if (name == "flee")
                parameters["roi"] = {660, 1080, 240, 220};
            else if (name == "combatActive" || name == "combatActive_2" ||
                     name == "combatActive_3" || name == "combatActive_4" ||
                     name == "combat_active_zh_hant")
                parameters["roi"] = {0, 0, 210, 105};
            if (parameters.contains("roi"))
                parameters["roi_source"] = "default";
        }
        parameters["bright_mask"] = mode == "bright_mask" || p.value("bright_mask", false);
        parameters["multiple"] = mode == "multiple";
        return one(p.at("image"), parameters);
    }
    if (mode == "fast_forward_off") {
        auto result = evaluate_impl(bundle, pixels, *builtin_template_probe(mode), bound, scope, cache, depth + 1, memo);
        const auto &candidate = result["evidence"]["best_box"];
        result["evidence"]["legacy_position"] = {candidate[0], candidate[1]};
        if (result["evidence"]["best_score"].get<double>() <= 0.8)
            return decision(false, {}, result["evidence"]);
        return result;
    }
    if (mode == "harken_stair") {
        if (p.contains("stair") && p["stair"].is_string() &&
            p["stair"].get<std::string>().starts_with("stair_")) {
            auto result = one(p.at("stair"), J::object());
            if (result["evidence"]["best_score"].get<double>() <= 0.8)
                return decision(
                    false, {},
                    {{"wrong_stair", true}, {"match", result}, {"navigation", "M4_NOT_EXECUTED"}});
        }
        auto result = one(p.at("image"), J::object());
        if (result["evidence"]["best_score"].get<double>() <= 0.8)
            return decision(false, {}, result["evidence"]);
        return result;
    }
    // 低置信结果只供已限定阶段的调用者判断；本纯识别器从不触发点击/自动战斗。
    if (mode == "next_low_confidence" || mode == "target_marker") {
        auto result = evaluate_impl(bundle, pixels, *builtin_template_probe(mode), bound, scope, cache, depth + 1, memo);
        result["action_eligible"] = mode != "next_low_confidence";
        return result;
    }
    if (mode == "next") {
        J attempts = J::array();
        for (const auto &name : {"next", "combatTarget"}) {
            for (double scale : p.value("scales", std::vector<double>{1.0})) {
                auto result = one(name, {{"roi", combat_target_search_roi()},
                                         {"threshold", p.value("threshold", 0.86)},
                                         {"scale", scale}});
                attempts.push_back({{"image", name}, {"result", result}});
                if (result["outcome"] == "Hit") {
                    result["attempts"] = attempts;
                    return result;
                }
            }
        }
        return decision(false, {}, {{"attempts", attempts}});
    }
    if (mode == "pause_layout") {
        auto area = rect(p.at("roi"), image.size());
        auto result = layout(image(area));
        if (result["outcome"] == "Hit")
            result["box"] = box(area);
        return result;
    }
    if (mode == "pause_ocr")
        throw std::runtime_error("PAUSE_TESSERACT_NOT_MIGRATED");
    if (mode == "pause" || mode == "pause_negative") {
        check(image.cols == 900 && image.rows == 1600, "WVD_VIEWPORT_INVALID");
        cv::Rect area(330, 740, 240, 110);
        check((area & allowed_rect) == area, "WVD_ROI_OUTSIDE_SCOPE");
        cv::Mat gray;
        cv::cvtColor(image(area), gray, cv::COLOR_BGR2GRAY);
        double dark = double(cv::countNonZero(gray < 70)) / gray.total(),
               white = double(cv::countNonZero(gray > 120)) / gray.total(), maximum{};
        cv::minMaxLoc(gray, nullptr, &maximum);
        J detail{{"dark_ratio", dark},
                 {"white_ratio", white},
                 {"max_brightness", maximum},
                 {"ocr_status", "UNVERIFIED_TESSERACT_NOT_MIGRATED"}};
        if (mode == "pause" && !(dark > 0.65 && white > 0.015 && white < 0.09 && maximum > 135))
            return decision(false, {}, detail);
        J negative_probes = J::array({character_panel_probe(bound), recovery_panel_probe(bound),
            combat_detail_probe(bound)});
        // A shared X rules out Pause, but does not prove a normal panel: rescue
        // also has this control. Only identified panels may veto death handling.
        if (mode == "pause") negative_probes.push_back(J{{"mode", "template"}, {"image", "close"},
            {"roi", {0, 600, 900, 1000}}});
        for (const auto &probe : negative_probes) {
            const auto name = probe.at("image").get<std::string>();
            auto evidence = evaluate_impl(bundle, pixels, probe, bound, scope, cache, depth + 1, memo);
            if (evidence["outcome"] == "Hit") {
                detail["negative"] = name;
                detail["match"] = evidence;
                return decision(mode == "pause_negative", area, detail);
            }
        }
        if (mode == "pause_negative")
            return decision(false, {}, detail);
        auto result = layout(image(area));
        detail["layout"] = result;
        return decision(result["outcome"] == "Hit", area, detail);
    }
    if (mode == "combat_active") {
        J attempts = J::array();
        for (const auto &name :
              {"combat_active_zh_hant", "combatActive", "combatActive_2", "combatActive_3", "combatActive_4"}) {
            auto result = one(name, {{"roi", {0, 0, 210, 105}}});
            attempts.push_back(result);
            if (result["outcome"] == "Hit") {
                result["attempts"] = attempts;
                return result;
            }
        }
        if (bound.value("resource_locale", std::string{}) == "zh-Hant") {
            // Masked text alone can match bright scenery; require an independent battle HUD anchor.
            auto active = one("combat_active_zh_hant", {{"roi", {0, 0, 210, 105}},
                {"bright_mask", true}, {"threshold", .95}});
            if (active.at("outcome") == "Hit") {
                for (const auto *name : {"combat_speed_off_zh_hant", "combat_speed_on_zh_hant"}) {
                    auto hud = one(name, {{"roi", {0, 930, 120, 210}}, {"threshold", .9}});
                    if (hud.at("outcome") == "Hit") {
                        active["battle_hud"] = std::move(hud);
                        active["attempts"] = std::move(attempts);
                        return active;
                    }
                }
                // Queued commands alter the speed/party HUD. The unchanged
                // instruction-menu label is another independent battle anchor.
                auto menu = one("combat_flee_zh_hant", {{"roi", {660, 1080, 240, 220}}, {"threshold", .82}});
                if (menu.at("outcome") == "Hit") {
                    active["battle_hud"] = std::move(menu);
                    active["attempts"] = std::move(attempts);
                    return active;
                }
                // Skill overlays dim the speed HUD, but retain their independent detail button.
                auto detail = one("combat_skill_detail_zh_hant", {{"roi", {0, 600, 900, 1000}},
                    {"threshold", .82}});
                if (detail.at("outcome") == "Hit") {
                    active["battle_hud"] = std::move(detail);
                    active["attempts"] = std::move(attempts);
                    return active;
                }
            }
        }
        return decision(false, {}, {{"attempts", attempts}});
    }
    if (mode == "combat_skill_disabled") {
        const int slot = p.at("slot").get<int>();
        check(slot >= 0 && slot < 4 && p.size() == 2, "COMBAT_SKILL_SLOT_INVALID");
        check((cv::Rect(0, 930, 900, 300) & allowed_rect) == cv::Rect(0, 930, 900, 300), "WVD_ROI_OUTSIDE_SCOPE");
        const auto measured = measure_skill_availability(image, slot);
        const cv::Rect label(slot % 2 ? 520 : 145, slot / 2 ? 1040 : 950, 230, 40);
        return decision(measured.disabled, label, {{"slot", slot}, {"bright_pixels", measured.bright_pixels},
            {"text_edges", measured.text_edges}, {"command_bright_pixels", measured.command_bright_pixels},
            {"reason", measured.disabled ? "disabled_menu_label" : "not_proven_disabled"}}, false);
    }
    if (mode == "support_selection") {
        const auto expected = p.value("expect", "present");
        const int slot = p.value("slot", -1);
        check((expected == "present" || expected == "absent") && slot >= -1 && slot < 6 &&
              (expected == "present" || slot == -1), "SUPPORT_SELECTION_PARAMETERS_INVALID");
        // 敌我分支与六个选位复用同一帧的测量，不重复提取轮廓。
        const std::string key = "support_cards_measurement";
        J measured;
        if (const auto *prior = memo.find(key)) measured = *prior;
        else {
            const auto detail = evaluate_impl(bundle, pixels, combat_detail_probe(bound), bound, scope, cache, depth + 1, memo);
            // 旧close素材含英文Close；只匹配共有叉号，避免正文语言影响，阈值保持0.8。
            const auto close = one("close", {{"roi", {0, 600, 900, 1000}}, {"crop", {18, 12, 40, 40}}});
            measured = {{"state", "unknown"}, {"cards", J::array()}, {"detail", detail}, {"close", close}};
            if (detail.at("outcome") == "Hit" && close.at("outcome") == "Hit") {
                const auto d = rect(detail.at("box"), image.size()), c = rect(close.at("box"), image.size());
                const int top = std::max(image.rows / 2, d.y + d.height), bottom = c.y - 8;
                if (bottom > top) {
                    const cv::Rect area(0, top, image.cols, bottom - top);
                    check((area & allowed_rect) == area, "WVD_ROI_OUTSIDE_SCOPE");
                    const auto start = std::chrono::steady_clock::now();
                    const auto found = detect_support_cards(image, area);
                    measured["card_detection_ms"] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                    measured["roi"] = box(area);
                    measured["candidate_count"] = found.candidates.size();
                    measured["candidate_boxes"] = J::array();
                    for (const auto r : found.candidates) measured["candidate_boxes"].push_back(box(r));
                    measured["state"] = found.cards.size() == 6 ? "present" : found.candidates.empty() ? "absent" : "ambiguous";
                    for (const auto r : found.cards) measured["cards"].push_back(box(r));
                }
            }
            if (memo.values.size() < 256) memo.values.emplace(key, measured);
        }
        const bool hit = measured.at("state") == expected;
        cv::Rect area = expected == "absent" ? allowed_rect : cv::Rect{};
        if (hit && expected == "present") {
            if (slot >= 0) area = rect(measured.at("cards").at(slot), image.size());
            else for (const auto &card : measured.at("cards")) area |= rect(card, image.size());
        }
        return decision(hit, area, measured, slot >= 0);
    }
    if (mode == "prepared_actor" || mode == "skill_target") {
        const auto summary = scope.business_values({"has_prepared_skill", "prepared_portrait", "prepared_skill_index", "attack_portrait"});
        const bool skill = summary.at("has_prepared_skill").get<bool>();
        const auto portrait = summary.at(skill ? "prepared_portrait" : "attack_portrait").get<std::string>();
        if (portrait.empty() || (!skill && mode == "skill_target" && !p.value("attack_mode", false)))
            return decision(false, {}, {{"reason", "no_prepared_skill"}});
        const auto name = "spellskill/char/" + portrait;
        const auto portraits = p.value("portraits", J::array({J{{"image", name}}}));
        check(portraits.is_array() && portraits.size() <= 384, "COMBAT_PORTRAITS_INVALID");
        bool declared = false;
        for (const auto &entry : portraits)
            declared = declared || entry.at("image") == name;
        check(declared, "COMBAT_PORTRAIT_NOT_COMPILED");
        auto actor = evaluate_impl(bundle, pixels, {{"mode", "portrait"}, {"image", name}}, bound, scope, cache, depth + 1, memo);
        if (mode == "prepared_actor" || actor.at("outcome") != "Hit")
            return actor;
        // 低信任标记仅在同一角色的有效敌方选择阶段提供区域尝试。
        // 普通 next_low_confidence 的低信任契约不变，不能用组合条件直接抬升它。
        auto detail = evaluate_impl(bundle, pixels, combat_detail_probe(bound),
            bound, scope, cache, depth + 1, memo);
        auto ok = evaluate_impl(bundle, pixels, combat_confirm_probe(bound),
            bound, scope, cache, depth + 1, memo);
        const bool attack_mode = p.value("attack_mode", false);
        const bool selected_page = attack_mode
            ? detail.at("outcome") != "Hit" &&
                evaluate_impl(bundle, pixels, combat_phase("menu"), bound, scope, cache, depth + 1, memo).at("outcome") == "Hit"
            : detail.at("outcome") == "Hit";
        // Without a detail/close pair the friendly-card classifier is unknown,
        // not absent. That classifier belongs only to skill-detail selection.
        const bool no_friendly_selection = attack_mode ||
            evaluate_impl(bundle, pixels, {{"mode", "support_selection"}, {"expect", "absent"}},
                bound, scope, cache, depth + 1, memo).at("outcome") == "Hit";
        if (!selected_page || ok.at("outcome") == "Hit" || !no_friendly_selection)
            return decision(false, {}, {{"reason", "not_enemy_selection"}});
        const int index = p.value("candidate_index", 0);
        check(index >= 0 && index < 24, "COMBAT_TARGET_INDEX_INVALID");
        const int bottom = attack_mode ? 900 : std::min(900, rect(detail.at("box"), image.size()).y - 60);
        if (bottom < 300) return decision(false, {}, {{"reason", "enemy_area_occluded"}});
        // Search can include the action bar; inputs cannot. Keep every point above the live popup.
        const cv::Rect safe(220, 180, 620, bottom - 180);
        check((safe & allowed_rect) == safe, "WVD_ROI_OUTSIDE_SCOPE");
        J attempts = J::array();
        // 红色目标箭头与白色箭头轮廓相同；只在上述敌方详情门禁内使用灰度形状匹配。
        // 不把该容错推广到人物头像，也不降低三角的原阈值。
        const J candidates = J::array({
            {{"image", "next"}, {"threshold", .86}},
            {{"image", "combatTarget"}, {"threshold", .86}},
            {{"image", "combatTarget"}, {"threshold", .86}, {"grayscale", true}},
            {{"image", "next"}, {"threshold", .60}}});
        for (auto candidate : candidates) {
            const auto image_name = candidate.at("image").get<std::string>();
            candidate.erase("image");
            candidate["roi"] = combat_target_search_roi();
            auto result = one(image_name, candidate);
            attempts.push_back(result);
            if (result.at("outcome") == "Hit" && index < 4) {
                const auto marker = rect(result.at("box"), image.size());
                const int dx[] = {0, -90, 90, 0};
                const int dy[] = {100, 170, 170, 260};
                const int x = std::clamp(marker.x + marker.width / 2 + dx[index], safe.x, safe.br().x - 2);
                const int y = std::clamp(marker.y + marker.height / 2 + dy[index], safe.y, safe.br().y - 2);
                result = decision(true, {x, y, 2, 2}, {{"basis", "marker_body_point"}, {"marker", result}}, true);
                result["evidence"]["attempts"] = attempts;
                result["evidence"]["selection_index"] = summary.at("prepared_skill_index");
                result["evidence"]["actor"] = actor;
                result["evidence"]["phase"] = attack_mode ? "confirmed_attack_target" : "confirmed_single_target_detail";
                return result;
            }
        }
        // A missed marker does not mean there is no enemy. The prepared actor/detail/friendly
        // exclusions above authorize one spatial attempt, not a detected enemy or a successful cast.
        const int point = index < 4 ? index : index - 4;
        const int columns[] = {2, 1, 3, 0, 4};
        const int x = safe.x + 20 + columns[point % 5] * (safe.width - 40) / 4;
        const int y = safe.y + 20 + (point / 5) * (safe.height - 40) / 3;
        return decision(true, {x, y, 2, 2}, {{"basis", "enemy_area_attempt"},
            {"candidate_index", index}, {"safe_area", box(safe)}, {"attempts", attempts},
            {"selection_index", summary.at("prepared_skill_index")}, {"actor", actor}}, true);
    }
    if (mode == "portrait") {
        auto name = p.at("image").get<std::string>();
        auto templ = assets.load(name);
        int w = templ.cols, h = templ.rows;
        // 头像素材已裁掉姓名/等级；保留完整身份特征，并允许头像在当前行动位内平移。
        // 局部裁片独立取最高分会把别人的半张脸认成当前角色，不能用于输入授权。
        auto search_roi = active_actor_search_roi();
        if (p.contains("active")) search_roi[1] = p.at("active").at(1).get<int>() + 15;
        const auto search_area = rect(search_roi, image.size());
        check((search_area & allowed_rect) == search_area, "WVD_ROI_OUTSIDE_SCOPE");
        auto result = match(image, templ,
            {{"roi", box(search_area)}, {"threshold", p.value("threshold", 0.8)}},
            cache, assets.canonical_key(name));
        result["evidence"]["crop"] = {0, 0, w, h};
        result["evidence"]["identity_basis"] = "full_portrait";
        return result;
    }
    if (mode == "skill_level") {
        int level = p.at("level");
        check(level >= 1 && level <= 9, "WVD_SKILL_LEVEL_INVALID");
        J attempts = J::array();
        std::vector<std::string> names;
        if (level <= 7) names.push_back("combat_level" + std::to_string(level) + "_label");
        for (auto prefix : {"lv", "s_lv"}) names.push_back(std::string("spellskill/skillLvl/") + prefix + std::to_string(level));
        for (const auto &name : names) {
            auto args = p;
            args["roi"] = p.value("roi", J::array({50, 1050, 790, 370}));
            if (name.starts_with("combat_level")) args["grayscale"] = true;
            auto result = one(name, args);
            attempts.push_back(result);
            if (result["outcome"] == "Hit") {
                const auto found = rect(result.at("box"), image.size());
                // Shared "Lv" strokes can make Lv5 match Lv3 during a touch ripple.
                // Validate the numeral at that label, without narrowing the page search.
                const int numeral_width = std::min(found.width, std::max(1, found.height * 3 / 4));
                auto numeral_args = args;
                numeral_args["crop"] = {found.width - numeral_width, 0, numeral_width, found.height};
                numeral_args["roi"] = {found.x + found.width - numeral_width, found.y,
                    numeral_width, found.height};
                const auto numeral = one(name, numeral_args);
                result["evidence"]["level_numeral"] = numeral;
                if (numeral.at("outcome") == "Error") return numeral;
                if (numeral.at("outcome") != "Hit")
                    return decision(false, {}, {{"reason", "level_numeral_not_confirmed"},
                        {"level", level}, {"match", result}});
                if (p.value("selected", false)) {
                    const auto center = cv::Point(found.x + found.width / 2, found.y + found.height / 2);
                    const auto button = cv::Rect(center.x - 55, center.y - 30, 110, 60) & allowed_rect;
                    cv::Mat hsv, gold;
                    cv::cvtColor(image(button), hsv, cv::COLOR_BGR2HSV);
                    cv::inRange(hsv, cv::Scalar(10, 100, 100), cv::Scalar(45, 255, 255), gold);
                    const double ratio = double(cv::countNonZero(gold)) / button.area();
                    result["evidence"]["selection_gold_ratio"] = ratio;
                    if (ratio < .05) {
                        if (name.starts_with("combat_level"))
                            return decision(false, {}, {{"reason", "level_not_selected"}, {"level", level},
                                {"selection_gold_ratio", ratio}, {"match", result}});
                        continue;
                    }
                }
                result["attempts"] = attempts;
                return result;
            }
        }
        return decision(false, {}, {{"attempts", attempts}});
    }
    if (mode == "focus_cursor") {
        auto name = p.at("image").get<std::string>();
        auto templ = assets.load(name);
        auto result = one(name, p);
        if (result["outcome"] != "Hit")
            return result;
        check(templ.cols >= 15 && templ.rows >= 15, "WVD_CURSOR_TEMPLATE_SMALL");
        auto found = rect(result["box"], image.size());
        cv::Rect center((templ.cols - 15) / 2, (templ.rows - 15) / 2, 15, 15);
        cv::Mat a, b, diff;
        cv::cvtColor(image(found)(center), a, cv::COLOR_BGR2GRAY);
        cv::cvtColor(templ(center), b, cv::COLOR_BGR2GRAY);
        cv::absdiff(a, b, diff);
        double difference = cv::mean(diff)[0] / 255;
        return decision(difference < 0.2, found,
                        {{"match", result}, {"center_difference", difference}}, false);
    }
    if (mode == "reached" || mode == "through_stair") {
        int x = p.at("position")[0], y = p.at("position")[1];
        if (mode == "reached") {
            x = std::clamp(x, 33, 866);
            y = std::clamp(y, 33, 1566);
        }
        cv::Rect area(x - 33, y - 33, 66, 66);
        rect(box(area), image.size());
        J attempts = J::array();
        if (mode == "reached") {
            for (int i = 0; i < 4; ++i) {
                auto result = one("cursor_" + std::to_string(i), {{"roi", box(area)}});
                attempts.push_back(result);
                if (result["evidence"]["best_score"].get<double>() > 0.8)
                    return decision(true, area, {{"attempts", attempts}});
            }
            return decision(false, {}, {{"attempts", attempts}});
        }
        auto name = p.at("image").get<std::string>();
        bool stair = name == "stair_up" || name == "stair_down" || name == "stair_teleport";
        auto result = one(name, stair ? J{{"roi", box(area)}} : J::object());
        bool present = result["evidence"]["best_score"].get<double>() > 0.8;
        return decision(stair ? !present : present, area, {{"template", result}, {"stair", stair}});
    }
    throw std::runtime_error("WVD_RECOGNIZER_UNKNOWN");
}
J evaluate(const recognition::Bundle &bundle, recognition::Pixels pixels, const J &p, const J &bound,
           const recognition::Scope &scope, recognition::Cache &cache) {
    validate_condition_depth(p);
    // 候选选路会在同一帧用多个条件检查同一个阻塞页。复用纯模板叶子，
    // 不缓存业务/运动判断，不跳过 Error，也绝不跨帧或跨范围复用。
    const auto area = scope.allowed_roi();
    const auto prefix = J::array({"WvdVision", bundle.revision,
        bound.value("resource_locale", ""), bound.value("dialogue_task", ""),
        area.x, area.y, area.width, area.height}).dump() + ":";
    EvaluationMemo memo;
    auto &identities = cache.assets["wvd.leaf-identities"];
    if (!identities.has_value()) identities = std::make_shared<LeafIdentities>();
    memo.identities = std::any_cast<std::shared_ptr<LeafIdentities>>(identities);
    memo.measurements = std::make_shared<LeafMeasurements>();
    memo.frame_values = &cache.template_results;
    memo.frame_prefix = prefix;
    auto result = evaluate_impl(bundle, pixels, p, bound, scope, cache, 0, memo);
    for (const auto &[key, value] : memo.values) {
        const auto full_key = prefix + key;
        if (cache.template_results.contains(full_key)) continue;
        const auto bytes = full_key.size() + value.dump().size();
        if (cache.results.size() + cache.template_results.size() >= 128 ||
            cache.result_bytes + cache.template_result_bytes + bytes > 1024 * 1024) break;
        cache.template_results.emplace(full_key, value);
        cache.template_result_bytes += bytes;
    }
    return result;
}
} // namespace
recognition::Handlers native_handlers(const J &aliases, const std::string &resource_locale,
                                      recovery::DialoguePolicy dialogue_policy, bool random_maze_events) {
    // 仅从冻结编译结果接收；运行期间不重读活动配置，也不根据任务名猜测策略。
    const auto dialogue_task = recovery::dialogue_policy_name(dialogue_policy);
    const J frozen{{"aliases", aliases}, {"resource_locale", resource_locale},
                   {"dialogue_task", dialogue_task}, {"random_maze_events", random_maze_events}};
    return {{"WvdVision", [frozen](const recognition::Bundle &bundle,
                                     recognition::Pixels pixels, const J &parameters,
                                     const recognition::Scope &scope,
                                     recognition::Cache &cache) {
        return evaluate(bundle, pixels, parameters, frozen, scope, cache);
    }}};
}
} // namespace wvd::games::vision
