#pragma once

#include "common/Types.h"

#include <filesystem>

namespace winvfx {

class ConfigStore {
public:
    // Default user settings file: %APPDATA%\WinVfx\settings.ini
    static std::filesystem::path DefaultPath();

    // Loads settings from disk if present; missing keys keep AppConfig defaults.
    static bool Load(AppConfig& cfg, const std::filesystem::path& path = DefaultPath());

    // Atomically saves all settings to disk (temp file + MoveFileExW replace).
    static bool Save(const AppConfig& cfg, const std::filesystem::path& path = DefaultPath());
};

} // namespace winvfx
