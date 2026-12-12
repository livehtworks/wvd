#pragma once
#include <json.hpp>
#include <string>

namespace wvd::games {
// 业务条件仅比较稳定的标量摘要，不把配置/状态变成可执行表达式或第二套流程语言。
const std::string &checked_business_field(const nlohmann::json &parameters);
bool business_condition(const nlohmann::json &summary, const nlohmann::json &parameters,
                        bool scalar_value = false);
}
