#pragma once

#include "llt/types.hpp"

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace llt {

[[nodiscard]] std::filesystem::path system_config_path();
[[nodiscard]] std::filesystem::path user_config_path();
[[nodiscard]] std::filesystem::path automation_config_path();
[[nodiscard]] std::filesystem::path automation_rules_path();
[[nodiscard]] std::vector<std::filesystem::path> config_search_paths();

[[nodiscard]] AutomationConfig load_automation_config();
[[nodiscard]] std::expected<AutomationConfig, std::string> parse_automation_ini(
    std::string_view content, std::string source_label = {});
[[nodiscard]] std::string serialize_automation_ini(const AutomationConfig& cfg);
[[nodiscard]] std::expected<void, std::string> save_automation_config(
    const AutomationConfig& cfg, const std::filesystem::path& path);

[[nodiscard]] std::string serialize_automation_rules_ini(const std::vector<AutomationRule>& rules);
[[nodiscard]] std::expected<std::vector<AutomationRule>, std::string> parse_automation_rules_ini(
    std::string_view content);
[[nodiscard]] std::expected<void, std::string> save_automation_rules(
    const std::vector<AutomationRule>& rules, const std::filesystem::path& path);
[[nodiscard]] std::vector<AutomationRule> load_automation_rules(
    const std::filesystem::path& path = automation_rules_path());

}  // namespace llt
