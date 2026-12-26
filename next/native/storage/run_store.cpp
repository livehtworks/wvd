#include "run_store.hpp"
#include <string_view>
#include "platform/windows/runtime_files.hpp"
#include "platform/windows/file_digest.hpp"
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <cstdio>
#include <limits>
#include <regex>
#include <windows.h>

namespace wvd::storage {
using J = nlohmann::json;
namespace {
void diagnostic_require(bool condition, const char *error) {
    if (!condition) throw std::runtime_error(error);
}
std::string diagnostic_error(const char *text) {
    const std::string value(text);
    if (!value.empty() && value.size() <= 256 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        })) return value;
    return "DIAGNOSTIC_SAVE_FAILED";
}
// 不跟随junction/symlink，持有各级目录的非共享写/删除句柄直至本次原子写结束。
struct DiagnosticDirectories {
    std::vector<HANDLE> handles;
    ~DiagnosticDirectories() { for (auto handle : handles) CloseHandle(handle); }
    BY_HANDLE_FILE_INFORMATION hold(const std::filesystem::path &path) {
        const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        diagnostic_require(handle != INVALID_HANDLE_VALUE, "DIAGNOSTIC_DIRECTORY_LOCK_FAILED");
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info) ||
            !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            CloseHandle(handle);
            throw std::runtime_error("DIAGNOSTIC_REPARSE_REJECTED");
        }
        try { handles.push_back(handle); }
        catch (...) { CloseHandle(handle); throw; }
        return info;
    }
    void ancestors(const std::filesystem::path &directory) {
        const auto absolute = std::filesystem::absolute(directory).lexically_normal();
        auto current = absolute.root_path();
        hold(current);
        for (const auto &part : absolute.relative_path()) {
            diagnostic_require(handles.size() < 64, "DIAGNOSTIC_PATH_DEPTH");
            current /= part;
            hold(current);
        }
    }
};
constexpr std::uint64_t recent_count_limit = 240;
constexpr std::uint64_t recent_byte_limit = 128ULL * 1024 * 1024;
constexpr std::size_t recent_scan_limit = 4096;
std::uint64_t file_identity(const BY_HANDLE_FILE_INFORMATION &info) {
    return (std::uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}
std::uint64_t file_bytes(const BY_HANDLE_FILE_INFORMATION &info) {
    return (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
}
// Every RunStore uses this same directory-identity lock. A new run/store cannot
// reserve against a stale per-instance zero count while an old writer commits.
struct RecentQuotaGuard {
    DiagnosticDirectories directories;
    HANDLE mutex{};
    RecentQuotaGuard(const std::filesystem::path &directory, unsigned long &volume,
                     std::uint64_t &identity, bool &known) {
        directories.ancestors(directory.parent_path());
        std::filesystem::create_directory(directory);
        const auto info = directories.hold(directory);
        if (known && (volume != info.dwVolumeSerialNumber || identity != file_identity(info)))
            throw std::runtime_error("RECENT_FRAME_DIRECTORY_IDENTITY_CHANGED");
        if (!known) {
            volume = info.dwVolumeSerialNumber;
            identity = file_identity(info);
            known = true;
        }
        const auto name = L"Local\\WvdNext.Recent." + std::to_wstring(volume) + L"." + std::to_wstring(identity);
        mutex = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!mutex) throw std::runtime_error("RECENT_FRAME_WRITER_LOCK_FAILED");
        const auto waited = WaitForSingleObject(mutex, 0);
        if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
            CloseHandle(mutex); mutex = nullptr;
            throw std::runtime_error("RECENT_FRAME_WRITER_BUSY");
        }
    }
    ~RecentQuotaGuard() { if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); } }
};
struct RecentFile {
    std::filesystem::path path;
    BY_HANDLE_FILE_INFORMATION identity{};
    bool incomplete{};
};
struct RecentInventory {
    std::vector<RecentFile> files;
    std::uint64_t bytes{}, incomplete_count{}, incomplete_bytes{};
};
RecentInventory inspect_recent_files(const std::filesystem::path &directory) {
    // atomic_write's own UUID temporary names are evidence, never committed
    // pictures. Unknown entries are not assigned to this cache or deleted.
    static const std::regex picture(R"(^[0-9]{8}T[0-9]{9}_r[0-9]+_f[0-9]+\.(png|jpg)$)");
    static const std::regex temporary(R"(^[0-9]{8}T[0-9]{9}_r[0-9]+_f[0-9]+\.(png|jpg)\.[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\.tmp$)");
    RecentInventory result;
    for (const auto &entry : std::filesystem::directory_iterator(directory)) {
        diagnostic_require(result.files.size() < recent_scan_limit, "RECENT_FRAME_SCAN_LIMIT");
        const auto name = entry.path().filename().string();
        const bool incomplete = std::regex_match(name, temporary);
        diagnostic_require(incomplete || std::regex_match(name, picture), "RECENT_FRAME_UNKNOWN_ENTRY");
        const auto handle = CreateFileW(platform::extended_path(entry.path()).c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        diagnostic_require(handle != INVALID_HANDLE_VALUE, "RECENT_FRAME_ENTRY_UNREADABLE");
        BY_HANDLE_FILE_INFORMATION info{};
        const bool verified = GetFileInformationByHandle(handle, &info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            info.nNumberOfLinks == 1;
        CloseHandle(handle);
        diagnostic_require(verified, "RECENT_FRAME_ENTRY_IDENTITY_INVALID");
        const auto bytes = file_bytes(info);
        diagnostic_require(bytes <= std::numeric_limits<std::uint64_t>::max() - result.bytes,
                           "RECENT_FRAME_SIZE_OVERFLOW");
        result.bytes += bytes;
        if (incomplete) { ++result.incomplete_count; result.incomplete_bytes += bytes; }
        result.files.push_back({entry.path(), info, incomplete});
    }
    std::sort(result.files.begin(), result.files.end(), [](const auto &a, const auto &b) {
        return a.path.filename() < b.path.filename();
    });
    return result;
}
void remove_recent_file(const RecentFile &file) {
    const auto handle = CreateFileW(platform::extended_path(file.path).c_str(),
        DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    diagnostic_require(handle != INVALID_HANDLE_VALUE, "RECENT_FRAME_TRIM_FAILED");
    BY_HANDLE_FILE_INFORMATION info{};
    const bool same = GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        info.dwVolumeSerialNumber == file.identity.dwVolumeSerialNumber &&
        file_identity(info) == file_identity(file.identity) && file_bytes(info) == file_bytes(file.identity) &&
        CompareFileTime(&info.ftLastWriteTime, &file.identity.ftLastWriteTime) == 0 && info.nNumberOfLinks == 1;
    FILE_DISPOSITION_INFO disposition{TRUE};
    const bool removed = same && SetFileInformationByHandle(handle, FileDispositionInfo,
        &disposition, sizeof(disposition));
    CloseHandle(handle);
    diagnostic_require(removed, same ? "RECENT_FRAME_TRIM_FAILED" : "RECENT_FRAME_TRIM_IDENTITY_CHANGED");
}
std::string read_locked_file(const std::filesystem::path &file, std::size_t limit) {
    const auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    diagnostic_require(handle != INVALID_HANDLE_VALUE, "DIAGNOSTIC_NOT_FOUND");
    struct Close { HANDLE handle; ~Close() { CloseHandle(handle); } } close{handle};
    BY_HANDLE_FILE_INFORMATION info{};
    diagnostic_require(GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
        "DIAGNOSTIC_REPARSE_REJECTED");
    const auto size = (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    diagnostic_require(size > 0 && size <= limit, "DIAGNOSTIC_FRAME_BYTES_EXCEEDED");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    DWORD received{};
    diagnostic_require(ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &received, nullptr) &&
        received == bytes.size(), "DIAGNOSTIC_FILE_CHANGED");
    return bytes;
}
std::vector<std::uint8_t> diagnostic_png(const contracts::FrameEnvelope &frame,
                                         std::size_t limit) {
    auto bytes = frame.encoded_image;
    const auto size = frame.identity.recognition_size;
    if (bytes.empty() && frame.raw_bgr) {
        diagnostic_require(size.width > 0 && size.height > 0 &&
            frame.raw_bgr->size() == static_cast<std::uint64_t>(size.width) * size.height * 3,
            "DIAGNOSTIC_RAW_FRAME_INVALID");
        const cv::Mat image(size.height, size.width, CV_8UC3,
            const_cast<std::uint8_t *>(frame.raw_bgr->data()));
        diagnostic_require(cv::imencode(".png", image, bytes),
                           "DIAGNOSTIC_PNG_ENCODE_FAILED");
    }
    constexpr std::array<std::uint8_t, 8> signature{137, 80, 78, 71, 13, 10, 26, 10};
    diagnostic_require(bytes.size() <= limit, "DIAGNOSTIC_FRAME_BYTES_EXCEEDED");
    diagnostic_require(bytes.size() >= 33 &&
        std::equal(signature.begin(), signature.end(), bytes.begin()), "DIAGNOSTIC_NOT_PNG");
    // 先核对PNG固定IHDR，限制尺寸后再由OpenCV解码验证像素。
    const auto u32 = [&](std::size_t offset) {
        return (std::uint32_t(bytes[offset]) << 24) | (std::uint32_t(bytes[offset + 1]) << 16) |
               (std::uint32_t(bytes[offset + 2]) << 8) | bytes[offset + 3];
    };
    diagnostic_require(u32(8) == 13 && bytes[12] == 'I' && bytes[13] == 'H' &&
        bytes[14] == 'D' && bytes[15] == 'R' && size.width > 0 && size.height > 0 &&
        size.width <= 4096 && size.height <= 4096 && u32(16) == std::uint32_t(size.width) &&
        u32(20) == std::uint32_t(size.height), "DIAGNOSTIC_PNG_SIZE_INVALID");
    const auto image = cv::imdecode(bytes, cv::IMREAD_COLOR);
    diagnostic_require(!image.empty() && image.type() == CV_8UC3 &&
        image.cols == size.width && image.rows == size.height,
        "DIAGNOSTIC_PNG_DECODE_FAILED");
    return bytes;
}
J event_record(const std::string &instance, std::uint64_t run, std::uint64_t generation,
               std::uint64_t seq, std::string type, J payload) {
    const char *category = type.starts_with("input.") ? "input_audit"
        : type.starts_with("recognition.") ? "recognition"
        : type.starts_with("diagnostic.") ? "diagnostic"
        : type.starts_with("recovery.") || type.starts_with("observation.") ? "recovery"
        : type.starts_with("business_") || type.starts_with("subflow_") ? "business"
        : "runtime";
    const char *level = type == "run.terminal" && payload.is_object() &&
        payload.value("state", "") == "Failed" ? "error"
        : type.ends_with(".write_failed") || type.ends_with(".observation_failed") ? "warn"
        : "info";
    auto node = payload.is_object() ? payload.value("node_id", payload.value("node", J(nullptr))) : J(nullptr);
    if (!node.is_string() && payload.is_object() && payload.contains("name") &&
        payload.at("name").is_string())
        node = payload.at("name");
    auto outcome = payload.is_object()
                       ? payload.value("outcome", payload.value("state", J(nullptr)))
                       : J(nullptr);
    return {{"server_instance_id", instance},
            {"run_id", run},
            {"session_generation", generation},
            {"seq", seq},
            {"monotonic_time", std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count()},
            {"type", std::move(type)},
            {"level", level}, {"category", category},
            {"node_id", std::move(node)},
            {"source_path", payload.is_object() ? payload.value("source_path", J(nullptr)) : J(nullptr)},
            {"outcome", std::move(outcome)},
            {"payload", std::move(payload)}};
}
} // namespace
EventJournal::EventJournal(std::string instance, std::uint64_t run, std::size_t capacity,
                           std::function<void(const J &)> event_sink)
    : instance_(std::move(instance)), run_(run), capacity_(capacity), event_sink_(std::move(event_sink)) {
    if (capacity < 8 || capacity > 65536)
        throw std::runtime_error("EVENT_CAPACITY_INVALID");
}
std::uint64_t EventJournal::emit(std::uint64_t generation, std::string type, J payload,
                                 bool critical) {
    if (type.size() > 256 || payload.dump().size() > 65536)
        throw std::runtime_error("EVENT_TOO_LARGE");
    std::lock_guard lock(mutex_);
    if (terminal_)
        throw std::runtime_error("JOURNAL_ALREADY_TERMINAL");
    if (committing_)
        throw std::runtime_error("JOURNAL_COMMIT_IN_PROGRESS");
    const auto sequence = ++sequence_;
    auto value = event_record(instance_, run_, generation, sequence, std::move(type), std::move(payload));
    // 磁盘审计先于UI环淘汰，容量不再决定能否追溯早期角色选择和恢复事件。
    if (event_sink_) event_sink_(value);
    if (events_.size() == capacity_) {
        auto discard = std::find_if(events_.begin(), events_.end(),
                                    [](const auto &event) { return !event.critical; });
        if (discard == events_.end()) {
            dropped_through_ = sequence;
            if (critical)
                throw std::runtime_error("CRITICAL_EVENT_CAPACITY_EXCEEDED");
            return sequence;
        }
        dropped_through_ = std::max(dropped_through_, discard->seq);
        events_.erase(discard);
    }
    events_.push_back({sequence, critical, std::move(value)});
    return sequence;
}
J EventJournal::read(std::uint64_t after) const {
    std::lock_guard lock(mutex_);
    J page = {{"last_seq", sequence_}, {"resync_required", after < dropped_through_}, {"events", J::array()}};
    auto &rows = page.at("events");
    for (const auto &event : events_)
        if (event.seq > after)
            rows.push_back(event.value);
    return page;
}
J EventJournal::read_page(std::uint64_t after, std::size_t limit) const {
    if (!limit || limit > 256) throw std::runtime_error("EVENT_PAGE_LIMIT_INVALID");
    std::lock_guard lock(mutex_);
    J page{{"last_seq", after}, {"head_seq", sequence_},
        {"resync_required", after < dropped_through_}, {"events", J::array()}};
    for (const auto &event : events_) {
        if (event.seq <= after) continue;
        page["events"].push_back(event.value);
        page["last_seq"] = event.seq;
        if (page["events"].size() == limit) break;
    }
    return page;
}
J EventJournal::latest_node() const {
    std::lock_guard lock(mutex_);
    J page{{"last_seq", sequence_}, {"events", J::array()}};
    for (auto event = events_.rbegin(); event != events_.rend(); ++event)
        if (event->value.contains("node_id") && event->value.at("node_id").is_string()) {
            page["events"].push_back(event->value);
            break;
        }
    return page;
}
void EventJournal::commit_terminal(std::uint64_t generation, J payload,
                                   const std::function<void(const J &)> &persist) {
    std::unique_lock lock(mutex_);
    if (terminal_)
        throw std::runtime_error("JOURNAL_ALREADY_TERMINAL");
    if (committing_)
        throw std::runtime_error("JOURNAL_COMMIT_IN_PROGRESS");
    // 额外保留一个终态槽位；先构造完整提交内容，原子落盘成功后才发布到可读事件流。
    // 因而常规事件挤满、写盘失败或进程中断都不会产生未提交的 Completed 事件。
    auto committed = events_;
    const auto seq = sequence_ + 1;
    committed.push_back(
        {seq, true,
         event_record(instance_, run_, generation, seq, "run.terminal", std::move(payload))});
    J rows = J::array();
    for (const auto &event : committed)
        rows.push_back(event.value);
    J pending{
        {"last_seq", seq}, {"resync_required", dropped_through_ > 0}, {"events", std::move(rows)}};
    committing_ = true;
    lock.unlock();
    try {
        persist(pending);
    } catch (...) {
        lock.lock();
        committing_ = false;
        throw;
    }
    lock.lock();
    events_.swap(committed);
    sequence_ = seq;
    terminal_ = true;
    committing_ = false;
}
J snapshot_json(const contracts::RunSnapshot &s) {
    J result{{"run_id", s.run_id},
            {"generation", s.generation},
            {"state", contracts::name(s.state)},
            {"reason", s.reason},
            {"storage_error", s.storage_error},
            {"secondary_errors", s.secondary_errors},
            {"sessions", s.sessions},
            {"business", s.business},
            {"completed_business_units", s.completed_business_units},
            {"quiescent", s.quiescent},
            {"result_saved", s.result_saved},
            {"details_complete", s.details_complete},
            {"inputs",
             {{"attempted", s.inputs.attempted},
              {"accepted", s.inputs.accepted},
              {"rejected", s.inputs.rejected},
              {"backend_called", s.inputs.backend_called},
              {"cleanup_called", s.inputs.cleanup_called}}}};
    if (!s.outcome_category.empty()) result["outcome_category"] = s.outcome_category;
    if (!s.active_event.is_null()) result["active_event"] = s.active_event;
    if (!s.execution.is_null()) result["execution"] = s.execution;
    if (!s.unresolved_inputs.empty()) result["unresolved_inputs"] = s.unresolved_inputs;
    return result;
}
RunStore::RunStore(const std::filesystem::path &root, const std::string &instance,
                   std::uint64_t run, const J &definition,
                   std::shared_ptr<const contracts::MonotonicClock> diagnostic_clock,
                   DiagnosticLimits limits, LoggingPolicy logging)
    : instance_(instance), run_(run), definition_(definition),
      diagnostic_clock_(std::move(diagnostic_clock)), diagnostic_limits_(limits), logging_(logging) {
    diagnostic_require(diagnostic_clock_ && limits.rewards > 0 && limits.rewards <= 128 &&
        limits.failures > 0 && limits.failures <= 32 && limits.critical_failures > 0 &&
        limits.critical_failures <= 16 && limits.frame_bytes > 0 &&
        limits.frame_bytes <= 8 * 1024 * 1024, "DIAGNOSTIC_LIMITS_INVALID");
    // root 是调用者明确指定的新数据根；只新建本实例/本运行目录，既有同名目录不接管。
    auto parent = root / instance;
    std::filesystem::create_directories(parent);
    directory_ = parent / std::to_string(run);
    recent_directory_ = root.parent_path() / "recent-frames";
    if (!std::filesystem::create_directory(directory_))
        throw std::runtime_error("RUN_DIRECTORY_EXISTS");
    {
        DiagnosticDirectories held;
        held.ancestors(parent);
        const auto info = held.hold(directory_);
        run_volume_ = info.dwVolumeSerialNumber;
        run_directory_id_ = file_identity(info);
    }
    const auto frozen = J{{"schema", 1}, {"instance", instance}, {"run_id", run}, {"definition", definition},
          {"logging", logging_.json()},
          {"diagnostic_policy", {{"schema", 1}, {"reward_limit", limits.rewards},
              {"failure_limit", limits.failures}, {"frame_bytes_limit", limits.frame_bytes},
              {"critical_failure_limit", limits.critical_failures},
              {"reserved_bytes_limit", std::uint64_t(limits.rewards + limits.failures + limits.critical_failures) * limits.frame_bytes},
              {"default_interval_seconds", 60}, {"pause_interval_seconds", 120}}}}.dump(2);
    definition_hash_ = platform::bytes_sha256({reinterpret_cast<const std::uint8_t *>(frozen.data()), frozen.size()});
    platform::atomic_write(directory_ / "run.json", frozen, false);
    revalidate_recent_frames();
    recent_worker_ = std::jthread([this] { recent_loop(); });
}
RunStore::~RunStore() { finish_recent_frames(); }
void RunStore::finish_recent_frames() noexcept {
    try {
        { std::lock_guard lock(recent_mutex_); recent_closed_ = true; }
        recent_wake_.notify_all();
        // 不持 diagnostic_mutex_ 或 recent_mutex_ 等待 I/O 完成。
        if (recent_worker_.joinable()) recent_worker_.join();
    } catch (...) { ++recent_failed_; }
}
bool RunStore::save_recent_frame(const contracts::FrameEnvelope &frame, bool action_evidence) noexcept {
    try {
        std::unique_lock lock(recent_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) { ++recent_dropped_; return false; }
        if (recent_closed_ || recent_blocked_.load()) return false;
        const auto now = diagnostic_clock_->now();
        if (action_evidence && recent_action_generation_ == frame.identity.generation &&
            recent_action_frame_ == frame.identity.frame_id) return true;
        if (!action_evidence && recent_last_ != contracts::MonotonicClock::TimePoint{} &&
            now - recent_last_ < std::chrono::seconds{15}) return false;
        if (recent_pending_.size() >= 4) { ++recent_dropped_; return false; }
        // 原生识别帧已有不可变 BGR 所有权，不在生产者端复制/压缩整图。
        if (!frame.raw_bgr || frame.raw_bgr->size() != 900ULL * 1600 * 3) {
            ++recent_failed_; return false;
        }
        recent_pending_.emplace_back();
        recent_pending_.back().frame.identity = frame.identity;
        recent_pending_.back().frame.raw_bgr = frame.raw_bgr;
        recent_pending_.back().action_evidence = action_evidence;
        if (action_evidence) {
            recent_action_generation_ = frame.identity.generation;
            recent_action_frame_ = frame.identity.frame_id;
        } else recent_last_ = now;
        lock.unlock();
        recent_wake_.notify_one();
        return true;
    } catch (...) { ++recent_failed_; return false; }
}
void RunStore::recent_loop() noexcept {
    for (;;) {
        try {
            RecentFrame pending;
            {
                std::unique_lock lock(recent_mutex_);
                recent_wake_.wait(lock, [this] { return recent_closed_ || !recent_pending_.empty(); });
                if (recent_pending_.empty()) return;
                pending = std::move(recent_pending_.front());
                recent_pending_.pop_front();
            }
            const auto started = std::chrono::steady_clock::now();
            try {
                if (recent_blocked_.load()) { ++recent_dropped_; continue; }
                if (write_recent_frame(pending.frame, pending.action_evidence)) ++recent_saved_;
            } catch (const std::exception &error) {
                ++recent_failed_;
                block_recent_frames(error.what());
                std::lock_guard lock(recent_mutex_);
                recent_dropped_ += recent_pending_.size();
                recent_pending_.clear();
            } catch (...) {
                ++recent_failed_;
                block_recent_frames("RECENT_FRAME_WRITE_FAILED");
                std::lock_guard lock(recent_mutex_);
                recent_dropped_ += recent_pending_.size();
                recent_pending_.clear();
            }
            recent_work_ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count();
        } catch (...) { ++recent_failed_; block_recent_frames("RECENT_FRAME_WORKER_FAILED"); return; }
    }
}
void RunStore::block_recent_frames(const char *reason) noexcept {
    recent_blocked_ = true;
    try {
        std::lock_guard lock(recent_state_mutex_);
        std::string value = reason ? reason : "";
        const bool safe = !value.empty() && value.size() <= 96 &&
            std::all_of(value.begin(), value.end(), [](unsigned char c) {
                return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            });
        recent_block_reason_ = safe ? value : "RECENT_FRAME_STORAGE_FAILED";
    } catch (...) {}
}
bool RunStore::revalidate_recent_frames() noexcept {
    try {
        std::lock_guard disk(recent_disk_mutex_);
        recent_occupancy_known_ = false;
        std::unique_ptr<RecentQuotaGuard> guard;
        RecentInventory inventory;
        const auto attributes = GetFileAttributesW(platform::extended_path(recent_directory_).c_str());
        const auto attribute_error = GetLastError();
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            guard = std::make_unique<RecentQuotaGuard>(recent_directory_, recent_volume_,
                recent_directory_id_, recent_directory_identity_known_);
            inventory = inspect_recent_files(recent_directory_);
        } else {
            diagnostic_require(attribute_error == ERROR_FILE_NOT_FOUND || attribute_error == ERROR_PATH_NOT_FOUND,
                               "RECENT_FRAME_DIRECTORY_UNREADABLE");
            DiagnosticDirectories parents;
            parents.ancestors(recent_directory_.parent_path());
            diagnostic_require(!recent_directory_identity_known_, "RECENT_FRAME_DIRECTORY_IDENTITY_CHANGED");
        }
        recent_files_ = inventory.files.size(); recent_bytes_ = inventory.bytes;
        recent_incomplete_files_ = inventory.incomplete_count; recent_incomplete_bytes_ = inventory.incomplete_bytes;
        recent_occupancy_known_ = true;
        diagnostic_require(inventory.incomplete_count == 0, "RECENT_FRAME_INCOMPLETE_ARTIFACTS");
        diagnostic_require(inventory.files.size() <= recent_count_limit && inventory.bytes <= recent_byte_limit,
                           "RECENT_FRAME_QUOTA_EXCEEDED");
        {
            std::lock_guard state(recent_state_mutex_);
            recent_block_reason_.clear();
        }
        {
            std::lock_guard queue(recent_mutex_);
            if (recent_blocked_.load()) {
                recent_dropped_ += recent_pending_.size();
                recent_pending_.clear();
                recent_action_generation_ = recent_action_frame_ = 0;
                recent_last_ = {};
            }
            recent_blocked_ = false;
        }
        return true;
    } catch (const std::exception &error) { block_recent_frames(error.what()); }
    catch (...) { block_recent_frames("RECENT_FRAME_REVALIDATION_FAILED"); }
    return false;
}
bool RunStore::write_recent_frame(const contracts::FrameEnvelope &frame, bool action_evidence) {
    const auto size = frame.identity.recognition_size;
    if (size.width != 900 || size.height != 1600) return false;
    cv::Mat image;
    if (frame.raw_bgr && frame.raw_bgr->size() == std::size_t(size.width) * size.height * 3)
        image = cv::Mat(size.height, size.width, CV_8UC3,
            const_cast<std::uint8_t *>(frame.raw_bgr->data()));
    else if (!frame.encoded_image.empty())
        image = cv::imdecode(frame.encoded_image, cv::IMREAD_COLOR);
    if (image.empty() || image.cols != size.width || image.rows != size.height)
        throw std::runtime_error("RECENT_FRAME_INVALID");
    std::vector<std::uint8_t> encoded;
    const auto extension = action_evidence ? ".png" : ".jpg";
    if (!cv::imencode(extension, image, encoded, action_evidence
        ? std::vector<int>{cv::IMWRITE_PNG_COMPRESSION, 1}
        : std::vector<int>{cv::IMWRITE_JPEG_QUALITY, 72}))
        throw std::runtime_error("RECENT_FRAME_ENCODE_FAILED");
    if (encoded.size() > 8 * 1024 * 1024) throw std::runtime_error("RECENT_FRAME_TOO_LARGE");
    std::lock_guard disk(recent_disk_mutex_);
    recent_occupancy_known_ = false;
    RecentQuotaGuard guard(recent_directory_, recent_volume_, recent_directory_id_, recent_directory_identity_known_);
    auto inventory = inspect_recent_files(recent_directory_);
    recent_files_ = inventory.files.size(); recent_bytes_ = inventory.bytes;
    recent_incomplete_files_ = inventory.incomplete_count; recent_incomplete_bytes_ = inventory.incomplete_bytes;
    recent_occupancy_known_ = true;
    diagnostic_require(inventory.incomplete_count == 0, "RECENT_FRAME_INCOMPLETE_ARTIFACTS");
    auto count = inventory.files.size();
    auto bytes = inventory.bytes;
    std::size_t oldest = 0;
    // Reserve a full final/temp slot before any new byte is created. A failed
    // trim stops this writer; it never adds a picture before discovering this.
    while (count >= recent_count_limit || bytes > recent_byte_limit - encoded.size()) {
        diagnostic_require(oldest < inventory.files.size(), "RECENT_FRAME_QUOTA_UNAVAILABLE");
        const auto &file = inventory.files[oldest++];
        diagnostic_require(!file.incomplete, "RECENT_FRAME_INCOMPLETE_ARTIFACTS");
        remove_recent_file(file);
        --count; bytes -= file_bytes(file.identity);
        recent_files_ = count; recent_bytes_ = bytes;
    }
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    char name[100]{};
    std::snprintf(name, sizeof(name), "%04u%02u%02uT%02u%02u%02u%03u_r%llu_f%llu%s",
        utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond,
        utc.wMilliseconds, static_cast<unsigned long long>(run_),
        static_cast<unsigned long long>(frame.identity.frame_id), extension);
    recent_occupancy_known_ = false;
    try {
        platform::atomic_write(recent_directory_ / name,
            std::string(reinterpret_cast<const char *>(encoded.data()), encoded.size()), false);
    } catch (...) {
        const auto failure = std::current_exception();
        try {
            const auto after = inspect_recent_files(recent_directory_);
            recent_files_ = after.files.size(); recent_bytes_ = after.bytes;
            recent_incomplete_files_ = after.incomplete_count; recent_incomplete_bytes_ = after.incomplete_bytes;
            recent_occupancy_known_ = true;
        } catch (...) {}
        std::rethrow_exception(failure);
    }
    recent_files_ = count + 1; recent_bytes_ = bytes + encoded.size();
    recent_occupancy_known_ = true;
    return true;
}
J RunStore::save_diagnostic(const contracts::FrameEnvelope *frame, const DiagnosticRequest &request,
                           const contracts::DiagnosticPixels *pixels) {
    std::lock_guard lock(diagnostic_mutex_);
    const auto skipped = [](const char *status) { return J{{"status", status}}; };
    if (diagnostic_closed_) return skipped("closed");
    const bool reward = request.stage == "reward";
    const bool native = definition_.value("engine_kind", "") == "wvd_native";
    if (request.run_id != run_ || !request.generation || request.task_id < 0 ||
        (request.task_id == 0 && !native) || request.depth < 0 ||
        request.node.empty() || request.node.size() > 256 || request.reason.empty() ||
        request.reason.size() > 256 || request.operation_id.size() > 512 || request.error.size() > 256 ||
        !request.context.is_object() || request.context.dump().size() > 16 * 1024 ||
        (request.operation_scoped && (reward || request.operation_id.empty())) ||
        (reward && request.operation_id.empty()) ||
        (request.stage != "reward" && request.stage != "pre_action" &&
         request.stage != "postcondition" && request.stage != "recovery_entry")) {
        ++diagnostic_unrecorded_;
        return skipped("invalid_request");
    }
    const auto throttle_key = request.reason + ":" + request.evidence_kind +
        (request.operation_scoped ? ":" + request.operation_id : "");
    if ((reward && diagnostic_operations_.contains(request.operation_id)) ||
        (request.operation_scoped && diagnostic_scoped_operations_.contains(throttle_key))) {
        ++diagnostic_duplicates_;
        return skipped("duplicate");
    }
    const auto now = diagnostic_clock_->now();
    const auto interval = std::chrono::seconds(request.reason.find("pause") != std::string::npos ? 120 : 60);
    bool clock_backwards = false;
    if (!reward && !request.critical) {
        const auto found = diagnostic_times_.find(throttle_key);
        clock_backwards = found != diagnostic_times_.end() && now < found->second;
        if (found != diagnostic_times_.end() && now >= found->second && now - found->second < interval) {
            ++diagnostic_throttled_;
            return skipped("throttled");
        }
    }
    auto &attempts = request.critical ? diagnostic_critical_ : reward ? diagnostic_rewards_ : diagnostic_failures_;
    const auto limit = request.critical ? diagnostic_limits_.critical_failures :
        reward ? diagnostic_limits_.rewards : diagnostic_limits_.failures;
    if (attempts >= limit) {
        ++diagnostic_quota_;
        return skipped("quota_exceeded");
    }
    // 失败/tmp也占一次完整单帧预算，不自动重试，不让失败绕过数量/字节上限。
    ++attempts;
    if (reward) diagnostic_operations_.insert(request.operation_id);
    else diagnostic_times_[throttle_key] = now;
    if (request.operation_scoped) diagnostic_scoped_operations_.insert(throttle_key);
    J entry{{"id", ++diagnostic_sequence_}, {"status", "failed"}, {"critical", request.critical},
        {"instance", instance_}, {"run_id", run_}, {"generation", request.generation},
        {"unit_index", request.unit_index}, {"task_id", request.task_id}, {"depth", request.depth},
        {"node", request.node}, {"reason", request.reason}, {"stage", request.stage},
        {"operation_id", request.operation_id}, {"evidence_kind", request.evidence_kind}};
    if (!request.context.empty()) entry["context"] = request.context;
    try {
        diagnostic_require(!clock_backwards, "DIAGNOSTIC_CLOCK_MOVED_BACKWARD");
        diagnostic_require(request.error.empty(), request.error.c_str());
        std::vector<std::uint8_t> image_bytes;
        if (pixels) {
            const bool foreground = request.evidence_kind == "foreground_lost_pixels" &&
                request.node == "capture.foreground" && request.reason == "GAME_NOT_FOREGROUND" &&
                request.stage == "recovery_entry";
            diagnostic_require(!frame && native &&
                (request.evidence_kind == "metadata_invalid_pixels" || foreground) &&
                pixels->device_id == definition_.at("device_id").get<std::string>() && pixels->bgr &&
                pixels->size.width > 0 && pixels->size.height > 0 &&
                pixels->size.width <= 16384 && pixels->size.height <= 16384 &&
                pixels->bgr->size() == std::uint64_t(pixels->size.width) * pixels->size.height * 3 &&
                pixels->bgr->size() <= 64ULL * 1024 * 1024 &&
                pixels->captured_at.time_since_epoch().count() > 0,
                "DIAGNOSTIC_PIXELS_INVALID");
            const cv::Mat image(pixels->size.height, pixels->size.width, CV_8UC3,
                const_cast<std::uint8_t *>(pixels->bgr->data()));
            diagnostic_require(cv::imencode(".png", image, image_bytes) &&
                image_bytes.size() <= diagnostic_limits_.frame_bytes, "DIAGNOSTIC_ENCODE_FAILED");
            entry["diagnostic_only"] = true;
            entry["metadata_valid"] = foreground;
            entry["pixels"] = {{"device_id", pixels->device_id}, {"backend", pixels->backend},
                {"size", {pixels->size.width, pixels->size.height}}, {"input_authorization", false},
                {"captured_at_ns", std::chrono::duration_cast<std::chrono::nanoseconds>(pixels->captured_at.time_since_epoch()).count()},
                {"age_at_submit_ms", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - pixels->captured_at).count()}};
        } else {
        diagnostic_require(frame != nullptr, "DIAGNOSTIC_FRAME_UNAVAILABLE");
        const auto &id = frame->identity;
        diagnostic_require(id.generation == request.generation && id.frame_id > 0 &&
            id.device_id == definition_.at("device_id").get<std::string>() &&
            id.game_id == definition_.at("game_id").get<std::string>() &&
            id.pack_revision == definition_.at("pack_revision").get<std::string>() && id.color_format == "BGR8" &&
            id.raw_size.width > 0 && id.raw_size.height > 0 &&
            id.raw_size.width <= 16384 && id.raw_size.height <= 16384 &&
            (definition_.value("observed_read_only_viewport", false) ||
                id.viewport_id == definition_.at("viewport").get<std::string>()) &&
            id.captured_at.time_since_epoch().count() > 0 && id.captured_at <= std::chrono::steady_clock::now(),
            "DIAGNOSTIC_FRAME_IDENTITY_INVALID");
        entry["frame"] = {{"frame_id", id.frame_id}, {"generation", id.generation},
            {"device_id", id.device_id}, {"game_id", id.game_id}, {"pack_revision", id.pack_revision},
            {"viewport_id", id.viewport_id}, {"connection_generation", id.connection_generation},
            {"action_epoch", id.action_epoch}, {"raw_size", {id.raw_size.width, id.raw_size.height}},
            {"recognition_size", {id.recognition_size.width, id.recognition_size.height}},
            {"color_format", id.color_format}, {"backend", id.backend},
            {"foreground_application", id.foreground_application},
            {"captured_at_ns", std::chrono::duration_cast<std::chrono::nanoseconds>(id.captured_at.time_since_epoch()).count()},
            {"age_at_submit_ms", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - id.captured_at).count()},
            {"input_authorization", false}};
        image_bytes = diagnostic_png(*frame, diagnostic_limits_.frame_bytes);
        }
        DiagnosticDirectories directories;
        directories.ancestors(directory_);
        const auto folder = directory_ / "diagnostics";
        if (!diagnostic_directory_created_) {
            diagnostic_require(std::filesystem::create_directory(folder), "DIAGNOSTIC_DIRECTORY_EXISTS");
            const auto info = directories.hold(folder);
            diagnostic_volume_ = info.dwVolumeSerialNumber;
            diagnostic_directory_id_ = (std::uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
            diagnostic_directory_created_ = true;
        } else {
            const auto info = directories.hold(folder);
            diagnostic_require(info.dwVolumeSerialNumber == diagnostic_volume_ &&
                ((std::uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow) == diagnostic_directory_id_,
                "DIAGNOSTIC_DIRECTORY_CHANGED");
        }
        const auto relative = "diagnostics/" + std::to_string(entry.at("id").get<std::uint64_t>()) + ".png";
        const auto hash = platform::bytes_sha256(image_bytes);
        const std::string content(image_bytes.begin(), image_bytes.end());
        platform::atomic_write(directory_ / relative, content, false);
        entry["path"] = relative;
        entry["sha256"] = hash;
        entry["bytes"] = content.size();
        entry["status"] = "saved";
        diagnostic_bytes_ += content.size();
    } catch (const std::exception &error) {
        entry["error"] = diagnostic_error(error.what());
        ++diagnostic_failed_;
        if (!frame && !pixels) ++diagnostic_unavailable_;
    } catch (...) {
        entry["error"] = "DIAGNOSTIC_SAVE_EXCEPTION";
        ++diagnostic_failed_;
    }
    diagnostic_entries_.push_back(entry);
    return entry;
}
J RunStore::diagnostic_summary(bool wait_for_writer) const {
    std::unique_lock lock(diagnostic_mutex_, std::defer_lock);
    if (wait_for_writer) lock.lock();
    else lock.try_lock();
    if (!lock.owns_lock()) {
        auto view = *diagnostic_view_.load();
        view["update_pending"] = true;
        return view;
    }
    std::string recent_reason;
    { std::lock_guard state(recent_state_mutex_); recent_reason = recent_block_reason_; }
    J view{{"schema", 1}, {"entries", diagnostic_entries_}, {"bytes_saved", diagnostic_bytes_},
        {"event_history", {{"path", "execution-events.jsonl"}, {"rows", event_rows_},
            {"bytes", event_bytes_}, {"limit_bytes", 64ULL * 1024 * 1024},
            {"dropped", event_dropped_}, {"failed", event_failed_},
            {"terminal_source", "result.json"},
            {"complete", event_failed_ == 0 && event_dropped_ == 0}}},
        {"post_terminal_memory", {{"path", "memory-lifecycle.json"},
            {"collected", logging_.memory && logging_.accepts(LogLevel::Info)},
            {"phases", memory_boundaries_.size()}, {"failed", memory_boundary_failed_}}},
        {"logs", {{"path", "diagnostics.jsonl"}, {"rows", log_rows_},
            {"bytes", log_bytes_}, {"limit_bytes", 16ULL * 1024 * 1024},
            {"dropped", log_dropped_}, {"failed", log_failed_},
            {"complete", log_failed_ == 0 && log_dropped_ == 0},
            {"memory_collected", logging_.memory && logging_.accepts(LogLevel::Info)},
            {"recognition_collected", logging_.recognition && logging_.accepts(LogLevel::Info)}}},
        {"action_timing", {{"path", "action-timing.jsonl"}, {"rows", timing_rows_},
            {"bytes", timing_bytes_}, {"limit_bytes", 64ULL * 1024 * 1024},
            {"dropped", timing_dropped_}, {"auxiliary_dropped", timing_auxiliary_dropped_},
            {"input_audit_dropped", timing_input_dropped_},
            {"input_audit_complete", timing_failed_ == 0 && timing_input_dropped_ == 0},
            {"failed", timing_failed_}, {"write_ns", timing_write_ns_},
            {"collected", logging_.performance && logging_.accepts(LogLevel::Info)},
            {"sampling_complete", timing_failed_ == 0 && timing_auxiliary_dropped_ == 0},
            {"complete", timing_failed_ == 0 && timing_input_dropped_ == 0}}},
        {"recent_frames", {{"saved", recent_saved_.load()}, {"dropped", recent_dropped_.load()},
            {"failed", recent_failed_.load()}, {"worker_ns", recent_work_ns_.load()},
            {"blocked", recent_blocked_.load()}, {"blocked_reason", recent_reason},
            {"occupancy_known", recent_occupancy_known_.load()},
            {"files", recent_files_.load()}, {"bytes", recent_bytes_.load()},
            {"incomplete_files", recent_incomplete_files_.load()}, {"incomplete_bytes", recent_incomplete_bytes_.load()},
            {"count_limit", recent_count_limit}, {"byte_limit", recent_byte_limit},
            {"frame_bytes_limit", 8 * 1024 * 1024},
            {"pending_limit", 4}, {"inflight_limit", 1}, {"action_format", "png"}}},
        {"reserved_bytes", (diagnostic_rewards_ + diagnostic_failures_ + diagnostic_critical_) * diagnostic_limits_.frame_bytes},
        {"critical_attempts", diagnostic_critical_}, {"critical_limit", diagnostic_limits_.critical_failures},
        {"reward_attempts", diagnostic_rewards_}, {"failure_attempts", diagnostic_failures_},
        {"failed", diagnostic_failed_}, {"unavailable", diagnostic_unavailable_},
        {"throttled", diagnostic_throttled_}, {"duplicates", diagnostic_duplicates_},
        {"quota_exceeded", diagnostic_quota_}, {"unrecorded", diagnostic_unrecorded_},
        {"complete", diagnostic_failed_ == 0 && diagnostic_quota_ == 0 && diagnostic_unrecorded_ == 0 &&
            timing_failed_ == 0 && timing_input_dropped_ == 0 && log_failed_ == 0 && log_dropped_ == 0 &&
            event_failed_ == 0 && event_dropped_ == 0}};
    view["update_pending"] = false;
    diagnostic_view_.store(std::make_shared<const J>(view));
    return view;
}
void RunStore::append_event(const J &event) noexcept {
    std::lock_guard lock(diagnostic_mutex_);
    try {
        if (event_closed_) { ++event_dropped_; return; }
        const auto row = event.dump();
        if (event_bytes_ + row.size() + 1 > 64ULL * 1024 * 1024) {
            event_closed_ = true; ++event_dropped_; return;
        }
        if (!event_stream_.is_open()) {
            event_stream_.exceptions(std::ios::failbit | std::ios::badbit);
            event_stream_.open(directory_ / "execution-events.jsonl", std::ios::binary | std::ios::app);
        }
        event_stream_ << row << '\n';
        event_stream_.flush();
        event_bytes_ += row.size() + 1;
        ++event_rows_;
    } catch (...) { ++event_failed_; event_closed_ = true; }
}
void RunStore::record_memory_boundary(const std::string &phase, const J &sample) noexcept {
    if (!logging_.memory || !logging_.accepts(LogLevel::Info)) return;
    std::lock_guard lock(diagnostic_mutex_);
    try {
        if (phase != "worker_definition_released" && phase != "worker_joined" &&
            phase != "heap_resources_optimized" && phase != "batch_payloads_released")
            throw std::runtime_error("MEMORY_BOUNDARY_INVALID");
        auto row = sample;
        row["utc_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        memory_boundaries_[phase] = std::move(row);
        platform::atomic_write(directory_ / "memory-lifecycle.json",
            J{{"schema", 1}, {"instance_id", instance_}, {"run_id", run_},
              {"failed", memory_boundary_failed_}, {"samples", memory_boundaries_}}.dump(2), true);
    } catch (...) { ++memory_boundary_failed_; }
}
void RunStore::note_diagnostic_hook_failure() noexcept {
    try {
        std::lock_guard lock(diagnostic_mutex_);
        ++diagnostic_unrecorded_;
    } catch (...) {}
}
void RunStore::save_events(const EventJournal &events) {
    platform::atomic_write(directory_ / "events.json", events.read().dump(2), true);
}
void RunStore::append_timing(std::uint64_t generation, const std::string &type, const J &payload) noexcept {
    const bool auxiliary = type == "timing.segment";
    if (auxiliary && (!logging_.performance || !logging_.accepts(LogLevel::Info))) return;
    const auto started = std::chrono::steady_clock::now();
    std::lock_guard lock(diagnostic_mutex_);
    try {
        constexpr std::uint64_t limit = 64ULL * 1024 * 1024;
        if (timing_closed_) {
            ++timing_dropped_;
            if (auxiliary) ++timing_auxiliary_dropped_; else ++timing_input_dropped_;
            return;
        }
        auto row = J{{"schema", 1}, {"instance_id", instance_}, {"run_id", run_},
            {"generation", generation}, {"type", type}, {"payload", payload},
            {"level", "info"},
            {"category", type == "timing.segment" ? "performance" : "input_audit"},
            {"utc_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()}}.dump();
        if (timing_bytes_ + row.size() + 1 > (auxiliary ? limit / 2 : limit)) {
            if (!auxiliary) timing_closed_ = true;
            if (auxiliary) ++timing_auxiliary_dropped_; else ++timing_input_dropped_;
            ++timing_dropped_; return;
        }
        if (!timing_stream_.is_open()) {
            timing_stream_.exceptions(std::ios::failbit | std::ios::badbit);
            timing_stream_.open(directory_ / "action-timing.jsonl", std::ios::binary | std::ios::app);
        }
        timing_stream_ << row << '\n';
        // 每动作/节点边界刷新，不在截图轮询中写盘；崩溃也尽量保留最后已结束的动作。
        timing_stream_.flush();
        timing_bytes_ += row.size() + 1; ++timing_rows_;
    } catch (...) { ++timing_failed_; timing_closed_ = true; }
    timing_write_ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
}
void RunStore::append_log(std::uint64_t generation, LogLevel level, const char *category,
                          const char *type, const J &payload) noexcept {
    if (!logging_.accepts(level) ||
        (std::string_view(category) == "memory" && !logging_.memory) ||
        (std::string_view(category) == "recognition" && !logging_.recognition) ||
        (std::string_view(category) == "performance" && !logging_.performance)) return;
    try {
        std::lock_guard lock(diagnostic_mutex_);
        if (log_closed_) { ++log_dropped_; return; }
        constexpr std::uint64_t limit = 16ULL * 1024 * 1024;
        const char *names[] = {"trace", "debug", "info", "warn", "error"};
        auto row = J{{"schema", 1}, {"instance_id", instance_}, {"run_id", run_},
            {"generation", generation}, {"level", names[static_cast<int>(level)]},
            {"category", category}, {"type", type}, {"payload", payload},
            {"utc_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()}}.dump();
        if (log_bytes_ + row.size() + 1 > limit) {
            log_closed_ = true; ++log_dropped_; return;
        }
        if (!log_stream_.is_open()) {
            log_stream_.exceptions(std::ios::failbit | std::ios::badbit);
            log_stream_.open(directory_ / "diagnostics.jsonl", std::ios::binary | std::ios::app);
        }
        log_stream_ << row << '\n';
        log_stream_.flush();
        log_bytes_ += row.size() + 1; ++log_rows_;
    } catch (...) { ++log_failed_; log_closed_ = true; }
}
void RunStore::save_terminal(const contracts::RunSnapshot &snapshot,
                             const contracts::SessionResult &session, const J &events) {
    if (saved_)
        throw std::runtime_error("TERMINAL_ALREADY_SAVED");
    J document = snapshot_json(snapshot);
    // 协调器在全部Session join后调用；此后拒绝任何迟到图片，索引与终态同次提交。
    {
        std::lock_guard lock(diagnostic_mutex_);
        diagnostic_closed_ = true;
    }
    document["diagnostics"] = diagnostic_summary(true);
    document["result_saved"] = true;
    // Live polling keeps the full journal. Do not duplicate it or the terminal
    // snapshot in every durable receipt. Preserve the sequence and failure tail.
    const bool clean = snapshot.state == contracts::RunState::Completed &&
        snapshot.unresolved_inputs.empty() && snapshot.secondary_errors.empty();
    J tail = J::array();
    if (events.contains("events")) {
        const auto &rows = events.at("events");
        const auto end = rows.size() - (!rows.empty() && rows.back().value("type", "") == "run.terminal" ? 1 : 0);
        if (!clean)
            for (auto i = end > 5 ? end - 5 : 0; i < end; ++i) tail.push_back(rows.at(i));
    }
    document["events"] = {{"last_seq", events.value("last_seq", std::uint64_t{})},
                          {"resync_required", true}, {"events", std::move(tail)}};
    document["diagnostics"]["detail_lifetime"] = "current_run";
    if (clean && snapshot.quiescent && snapshot.details_complete && snapshot.storage_error.empty()) {
        for (auto &entry : document["diagnostics"]["entries"])
            if (entry.value("status", "") == "saved") entry["status"] = "temporary";
    }
    clean_terminal_ = clean && snapshot.quiescent && snapshot.details_complete && snapshot.storage_error.empty();
    document["root_terminal"] = {{"generation", session.terminal.generation},
                                 {"source_path", session.terminal.source_path}};
    const auto body = document.dump();
    result_hash_ = platform::bytes_sha256({reinterpret_cast<const std::uint8_t *>(body.data()), body.size()});
    platform::atomic_write(directory_ / "result.json", body, false);
    saved_ = true;
}
// Only this store's own completed worker can surrender its temporary streams.
// Never walk older runs or rewrite a receipt (handoff and admission hash it).
void RunStore::retire_diagnostics() {
    std::lock_guard lock(diagnostic_mutex_);
    if (retired_ || !saved_) return;
    DiagnosticDirectories held;
    held.ancestors(directory_.parent_path());
    const auto info = held.hold(directory_);
    diagnostic_require(info.dwVolumeSerialNumber == run_volume_ &&
        file_identity(info) == run_directory_id_, "RUN_DIRECTORY_CHANGED");
    auto expire = [&](const std::filesystem::path &path, std::uint64_t bytes) {
        const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND) return;
        diagnostic_require(handle != INVALID_HANDLE_VALUE, "RUN_DETAIL_LOCKED");
        RecentFile file{path, {}, false};
        const bool valid = GetFileInformationByHandle(handle, &file.identity) &&
            (!bytes || file_bytes(file.identity) == bytes) && file.identity.nNumberOfLinks == 1 &&
            !(file.identity.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
        CloseHandle(handle);
        diagnostic_require(valid, "RUN_DETAIL_CHANGED");
        remove_recent_file(file);
    };
    for (auto *stream : {&event_stream_, &timing_stream_, &log_stream_})
        if (stream->is_open()) stream->close();
    if (event_bytes_) expire(directory_ / "execution-events.jsonl", event_bytes_);
    if (timing_bytes_) expire(directory_ / "action-timing.jsonl", timing_bytes_);
    if (log_bytes_) expire(directory_ / "diagnostics.jsonl", log_bytes_);
    if (memory_logging_enabled()) {
        expire(directory_ / "memory-lifecycle.json", 0);
        expire(directory_ / "recognition-memory.log", 0);
    }
    if (clean_terminal_ && diagnostic_directory_created_) {
        const auto folder = directory_ / "diagnostics";
        const auto dir = held.hold(folder);
        diagnostic_require(dir.dwVolumeSerialNumber == diagnostic_volume_ &&
            file_identity(dir) == diagnostic_directory_id_, "DIAGNOSTIC_DIRECTORY_CHANGED");
        for (const auto &entry : diagnostic_entries_) {
            if (entry.value("status", "") != "saved") continue;
            const auto path = folder / (std::to_string(entry.at("id").get<std::uint64_t>()) + ".png");
            if (!std::filesystem::exists(path)) continue;
            diagnostic_require(platform::file_sha256(path) == entry.at("sha256").get<std::string>(), "DIAGNOSTIC_HASH_MISMATCH");
            expire(path, entry.at("bytes").get<std::uint64_t>());
        }
    }
    retired_ = true;
}
// Only called for a superseded repeat in this process. Never discover candidates
// by scanning disk. Validate both files before disposing either one.
bool RunStore::retire_recorded_cycle() {
    std::lock_guard lock(diagnostic_mutex_);
    if (!saved_ || !clean_terminal_ || !retired_) return false;
    DiagnosticDirectories parents;
    parents.ancestors(directory_.parent_path());
    struct Owned {
        HANDLE handle{INVALID_HANDLE_VALUE};
        ~Owned() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
        BY_HANDLE_FILE_INFORMATION open(const std::filesystem::path &path, bool directory) {
            handle = CreateFileW(platform::extended_path(path).c_str(), DELETE | GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT |
                (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
            BY_HANDLE_FILE_INFORMATION info{};
            diagnostic_require(handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(handle, &info) &&
                !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory &&
                (directory || (info.nNumberOfLinks == 1 && GetFileType(handle) == FILE_TYPE_DISK)),
                "RUN_RETIRE_IDENTITY_CHANGED");
            return info;
        }
        void dispose() {
            FILE_DISPOSITION_INFO disposition{TRUE};
            diagnostic_require(SetFileInformationByHandle(handle, FileDispositionInfo,
                &disposition, sizeof(disposition)), "RUN_RETIRE_FAILED");
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    } root, definition, result, images;
    const auto info = root.open(directory_, true);
    diagnostic_require(info.dwVolumeSerialNumber == run_volume_ && file_identity(info) == run_directory_id_,
        "RUN_DIRECTORY_CHANGED");
    for (const auto &entry : std::filesystem::directory_iterator(directory_)) {
        const auto name = entry.path().filename();
        if (name == "run.json" || name == "result.json") continue;
        if (name != "diagnostics" || !diagnostic_directory_created_) return false;
        const auto dir = images.open(entry.path(), true);
        diagnostic_require(dir.dwVolumeSerialNumber == diagnostic_volume_ &&
            file_identity(dir) == diagnostic_directory_id_, "DIAGNOSTIC_DIRECTORY_CHANGED");
        if (!std::filesystem::is_empty(entry.path())) return false;
    }
    const auto verify = [&](Owned &file, const wchar_t *name, const std::string &hash) {
        const auto bytes = file_bytes(file.open(directory_ / name, false));
        diagnostic_require(bytes <= 16ULL * 1024 * 1024 && platform::handle_sha256(file.handle, bytes) == hash,
            "RUN_RETIRE_CONTENT_CHANGED");
    };
    verify(definition, L"run.json", definition_hash_);
    verify(result, L"result.json", result_hash_);
    if (images.handle != INVALID_HANDLE_VALUE) images.dispose();
    definition.dispose();
    result.dispose();
    root.dispose();
    return true;
}


J RunStore::read_summary(const std::filesystem::path &directory) {
    DiagnosticDirectories held;
    held.ancestors(directory);
    const auto definition = J::parse(read_locked_file(directory / "run.json", 16 * 1024 * 1024));
    if (definition.at("schema") != 1)
        throw std::runtime_error("RUN_RECORD_INVALID");
    if (!std::filesystem::exists(directory / "result.json"))
        return {{"state", "Interrupted"},
                {"reason", "NO_COMMITTED_TERMINAL"},
                {"resume_allowed", false}};
    auto value = J::parse(read_locked_file(directory / "result.json", 16 * 1024 * 1024));
    // 历史结果只读展示未知，不把旧文件没有该字段解释成诊断完整。
    if (!value.contains("details_complete")) value["details_complete"] = nullptr;
    return value;
}
std::string RunStore::read_diagnostic(const std::filesystem::path &directory,
    const J &index, const std::string &instance, std::uint64_t run,
    std::uint64_t generation, std::uint64_t id) {
    const auto relative = "diagnostics/" + std::to_string(id) + ".png";
    for (const auto &entry : index.value("entries", J::array())) {
        if (entry.value("id", std::uint64_t{}) == id && entry.value("instance", "") == instance &&
            entry.value("run_id", std::uint64_t{}) == run &&
            entry.value("generation", std::uint64_t{}) == generation &&
            entry.value("status", "") == "saved" && entry.value("path", "") == relative) {
            const auto file = directory / relative;
            DiagnosticDirectories held;
            held.ancestors(file.parent_path());
            auto bytes = read_locked_file(file, 8 * 1024 * 1024);
            diagnostic_require(platform::bytes_sha256(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size())) ==
                entry.at("sha256").get<std::string>(), "DIAGNOSTIC_HASH_MISMATCH");
            return bytes;
        }
    }
    throw std::runtime_error("DIAGNOSTIC_NOT_FOUND");
}
} // namespace wvd::storage
