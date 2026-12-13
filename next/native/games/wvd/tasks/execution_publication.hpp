#pragma once
#include "devices/backend.hpp"
#include <filesystem>
#include <functional>
#include <string>

namespace wvd::recognition { class MatchBudget; }
namespace wvd::games::tasks {
// One derived execution slot, shared by task/workflow/repeat/handoff entry
// points. requests/ and runs/ remain the history and idempotency authorities.
class ExecutionPublication {
  public:
    using EntryCapture = std::function<devices::RawFrame()>;
    explicit ExecutionPublication(std::filesystem::path data_root, EntryCapture capture = {},
        std::shared_ptr<recognition::MatchBudget> budget = {});
    std::filesystem::path destination() const;
    void prepare(const std::string &revision) const;
    // Called by Coordinator before its worker can send any device input.
    // On failure to create the worker the returned action restores the binding.
    std::function<void()> bind(const std::filesystem::path &run,
        const std::string &request, const std::string &revision) const;
  private:
    std::filesystem::path data_, root_;
    EntryCapture capture_;
    std::shared_ptr<recognition::MatchBudget> budget_;
};
}
