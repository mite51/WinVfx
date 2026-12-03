#include "app/ConfigStore.h"

#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace winvfx {

namespace {

std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

bool ParseBool(const std::string& val, bool fallback) {
    if (val == "1" || val == "true" || val == "True" || val == "TRUE") return true;
    if (val == "0" || val == "false" || val == "False" || val == "FALSE") return false;
    return fallback;
}

float ParseFloat(const std::string& val, float fallback, float minVal, float maxVal) {
    char* end = nullptr;
    float v = std::strtof(val.c_str(), &end);
    if (end == val.c_str()) return fallback;
    return std::clamp(v, minVal, maxVal);
}

int ParseInt(const std::string& val, int fallback, int minVal, int maxVal) {
    char* end = nullptr;
    long v = std::strtol(val.c_str(), &end, 10);
    if (end == val.c_str()) return fallback;
    return std::clamp(static_cast<int>(v), minVal, maxVal);
}

uint32_t ParseHexColor(const std::string& val, uint32_t fallback) {
    if (val.empty()) return fallback;
    const char* s = val.c_str();
    if (s[0] == '#') ++s;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    char* end = nullptr;
    unsigned long v = std::strtoul(s, &end, 16);
    if (end == s) return fallback;
    return static_cast<uint32_t>(v & 0xFFFFFFu);
}

std::string FormatHexColor(uint32_t rgb) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%06X", rgb & 0xFFFFFFu);
    return buf;
}

} // namespace

std::filesystem::path ConfigStore::DefaultPath() {
    // Portable mode: if settings.ini or portable.txt sits next to WinVfx.exe, keep settings right in that folder!
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        auto exeDir = std::filesystem::path(exePath).parent_path();
        auto localIni = exeDir / L"settings.ini";
        if (std::filesystem::exists(localIni) || std::filesystem::exists(exeDir / L"portable.txt")) {
            return localIni;
        }
    }

    PWSTR appData = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        base = std::filesystem::path(appData) / L"WinVfx";
        CoTaskMemFree(appData);
    } else {
        base = std::filesystem::path(exePath).parent_path();
    }
    return base / L"settings.ini";
}

bool ConfigStore::Load(AppConfig& cfg, const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::in);
    if (!in.is_open()) return false;

    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = Trim(line.substr(1, line.size() - 2));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));

        if (section == "General") {
            if (key == "enabled") cfg.enabled = ParseBool(val, cfg.enabled);
            else if (key == "pauseOnFullscreen") cfg.pauseOnFullscreen = ParseBool(val, cfg.pauseOnFullscreen);
            else if (key == "animateOpen") cfg.animateOpen = ParseBool(val, cfg.animateOpen);
            else if (key == "animateClose") cfg.animateClose = ParseBool(val, cfg.animateClose);
            else if (key == "animateMinimize") cfg.animateMinimize = ParseBool(val, cfg.animateMinimize);
            else if (key == "animateRestore") cfg.animateRestore = ParseBool(val, cfg.animateRestore);
            else if (key == "animateMaximize") cfg.animateMaximize = ParseBool(val, cfg.animateMaximize);
            else if (key == "genieForMinRestore") cfg.genieForMinRestore = ParseBool(val, cfg.genieForMinRestore);
            else if (key == "durationSec") cfg.durationSec = ParseFloat(val, cfg.durationSec, 0.10f, 4.00f);
        } else if (section == "Effects") {
            if (key == "genie") cfg.enableGenie = ParseBool(val, cfg.enableGenie);
            else if (key == "tileEffect") cfg.enableTileEffect = ParseBool(val, cfg.enableTileEffect);
            else if (key == "blinds") cfg.enableBlinds = ParseBool(val, cfg.enableBlinds);
            else if (key == "clothSim") cfg.enableClothSim = ParseBool(val, cfg.enableClothSim);
            else if (key == "portalWormhole") cfg.enablePortalWormhole = ParseBool(val, cfg.enablePortalWormhole);
            else if (key == "fireBurn") cfg.enableFireBurn = ParseBool(val, cfg.enableFireBurn);
        } else if (section == "Genie") {
            if (key == "pinchPhase") cfg.genie.pinchPhase = ParseFloat(val, cfg.genie.pinchPhase, 0.30f, 0.85f);
            else if (key == "sheen") cfg.genie.sheen = ParseFloat(val, cfg.genie.sheen, 0.00f, 0.35f);
        } else if (section == "TileEffect") {
            if (key == "shape") cfg.tile.shape = static_cast<TileShape>(ParseInt(val, static_cast<int>(cfg.tile.shape), 0, 4));
            else if (key == "behavior") cfg.tile.behavior = static_cast<TileBehavior>(ParseInt(val, static_cast<int>(cfg.tile.behavior), 0, 6));
            else if (key == "waveMode") cfg.tile.waveMode = static_cast<TileWaveMode>(ParseInt(val, static_cast<int>(cfg.tile.waveMode), 0, 3));
            else if (key == "tileSizePx") cfg.tile.tileSizePx = ParseFloat(val, cfg.tile.tileSizePx, 4.0f, 140.0f);
            else if (key == "intensity") cfg.tile.intensity = ParseFloat(val, cfg.tile.intensity, 0.40f, 2.00f);
            else if (key == "glowingEdges") cfg.tile.glowingEdges = ParseBool(val, cfg.tile.glowingEdges);
            else if (key == "glowColor") cfg.tile.glowColor = ParseHexColor(val, cfg.tile.glowColor);
            else if (key == "glowSizePx") cfg.tile.glowSizePx = ParseFloat(val, cfg.tile.glowSizePx, 2.0f, 28.0f);
            else if (key == "glowCoolTime") cfg.tile.glowCoolTime = ParseFloat(val, cfg.tile.glowCoolTime, 0.00f, 0.55f);
        } else if (section == "Blinds") {
            if (key == "orientation") cfg.blinds.orientation = static_cast<BlindsOrientation>(ParseInt(val, static_cast<int>(cfg.blinds.orientation), 0, 3));
            else if (key == "travelMode") cfg.blinds.travelMode = static_cast<BlindsTravelMode>(ParseInt(val, static_cast<int>(cfg.blinds.travelMode), 0, 3));
            else if (key == "stripThicknessPx") cfg.blinds.stripThicknessPx = ParseFloat(val, cfg.blinds.stripThicknessPx, 16.0f, 160.0f);
            else if (key == "travelDistancePx") cfg.blinds.travelDistancePx = ParseFloat(val, cfg.blinds.travelDistancePx, 80.0f, 1400.0f);
            else if (key == "stagger") cfg.blinds.stagger = ParseFloat(val, cfg.blinds.stagger, 0.00f, 2.00f);
            else if (key == "slamShake") cfg.blinds.slamShake = ParseBool(val, cfg.blinds.slamShake);
            else if (key == "glowingEdges") cfg.blinds.glowingEdges = ParseBool(val, cfg.blinds.glowingEdges);
            else if (key == "glowColor") cfg.blinds.glowColor = ParseHexColor(val, cfg.blinds.glowColor);
            else if (key == "glowSizePx") cfg.blinds.glowSizePx = ParseFloat(val, cfg.blinds.glowSizePx, 2.0f, 36.0f);
            else if (key == "glowCoolTime") cfg.blinds.glowCoolTime = ParseFloat(val, cfg.blinds.glowCoolTime, 0.08f, 0.55f);
        } else if (section == "ClothSim") {
            if (key == "mode") cfg.cloth.mode = static_cast<ClothMode>(ParseInt(val, static_cast<int>(cfg.cloth.mode), 0, 4));
            else if (key == "airDrag") cfg.cloth.airDrag = ParseFloat(val, cfg.cloth.airDrag, 0.00f, 2.50f);
            else if (key == "windStrength") cfg.cloth.windStrength = ParseFloat(val, cfg.cloth.windStrength, 0.00f, 2.50f);
            else if (key == "gravity") cfg.cloth.gravity = ParseFloat(val, cfg.cloth.gravity, 0.00f, 2.50f);
            else if (key == "stiffness") cfg.cloth.stiffness = ParseFloat(val, cfg.cloth.stiffness, 0.20f, 1.00f);
            else if (key == "sheen") cfg.cloth.sheen = ParseFloat(val, cfg.cloth.sheen, 0.00f, 2.00f);
        } else if (section == "PortalWormhole") {
            if (key == "twist") cfg.portal.twist = ParseFloat(val, cfg.portal.twist, 0.20f, 6.00f);
            else if (key == "startSpin") cfg.portal.startSpin = ParseFloat(val, cfg.portal.startSpin, 0.00f, 2.50f);
            else if (key == "endSpin") cfg.portal.endSpin = ParseFloat(val, cfg.portal.endSpin, 0.00f, 4.00f);
            else if (key == "ringGlow") cfg.portal.ringGlow = ParseFloat(val, cfg.portal.ringGlow, 0.00f, 2.00f);
        } else if (section == "FireBurn") {
            if (key == "burnFromTop") cfg.fire.burnFromTop = ParseBool(val, cfg.fire.burnFromTop);
            else if (key == "emberMotion") cfg.fire.emberMotion = static_cast<EmberMotion>(ParseInt(val, static_cast<int>(cfg.fire.emberMotion), 0, 4));
            else if (key == "burnArea") cfg.fire.burnArea = ParseFloat(val, cfg.fire.burnArea, 0.25f, 2.20f);
            else if (key == "flameWidth") cfg.fire.flameWidth = ParseFloat(val, cfg.fire.flameWidth, 0.40f, 1.80f);
            else if (key == "emberDensity") cfg.fire.emberDensity = ParseFloat(val, cfg.fire.emberDensity, 0.00f, 2.00f);
            else if (key == "heatShimmer") cfg.fire.heatShimmer = ParseFloat(val, cfg.fire.heatShimmer, 0.00f, 2.00f);
        } else if (section == "ElasticMorph") {
            if (key == "durationScale") cfg.morph.durationScale = ParseFloat(val, cfg.morph.durationScale, 0.35f, 1.50f);
            else if (key == "overshoot") cfg.morph.overshoot = ParseFloat(val, cfg.morph.overshoot, 0.000f, 0.045f);
        }
    }
    return true;
}

bool ConfigStore::Save(const AppConfig& cfg, const std::filesystem::path& path) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    auto tmpPath = path;
    tmpPath += L".tmp";

    std::ostringstream out;
    out << std::fixed << std::setprecision(4);
    out << "# WinVfx persistent user settings\n\n";

    out << "[General]\n";
    out << "enabled=" << (cfg.enabled ? 1 : 0) << "\n";
    out << "pauseOnFullscreen=" << (cfg.pauseOnFullscreen ? 1 : 0) << "\n";
    out << "animateOpen=" << (cfg.animateOpen ? 1 : 0) << "\n";
    out << "animateClose=" << (cfg.animateClose ? 1 : 0) << "\n";
    out << "animateMinimize=" << (cfg.animateMinimize ? 1 : 0) << "\n";
    out << "animateRestore=" << (cfg.animateRestore ? 1 : 0) << "\n";
    out << "animateMaximize=" << (cfg.animateMaximize ? 1 : 0) << "\n";
    out << "genieForMinRestore=" << (cfg.genieForMinRestore ? 1 : 0) << "\n";
    out << "durationSec=" << cfg.durationSec << "\n\n";

    out << "[Effects]\n";
    out << "genie=" << (cfg.enableGenie ? 1 : 0) << "\n";
    out << "tileEffect=" << (cfg.enableTileEffect ? 1 : 0) << "\n";
    out << "blinds=" << (cfg.enableBlinds ? 1 : 0) << "\n";
    out << "clothSim=" << (cfg.enableClothSim ? 1 : 0) << "\n";
    out << "portalWormhole=" << (cfg.enablePortalWormhole ? 1 : 0) << "\n";
    out << "fireBurn=" << (cfg.enableFireBurn ? 1 : 0) << "\n\n";

    out << "[Genie]\n";
    out << "pinchPhase=" << cfg.genie.pinchPhase << "\n";
    out << "sheen=" << cfg.genie.sheen << "\n\n";

    out << "[TileEffect]\n";
    out << "shape=" << static_cast<int>(cfg.tile.shape) << "\n";
    out << "behavior=" << static_cast<int>(cfg.tile.behavior) << "\n";
    out << "waveMode=" << static_cast<int>(cfg.tile.waveMode) << "\n";
    out << "tileSizePx=" << cfg.tile.tileSizePx << "\n";
    out << "intensity=" << cfg.tile.intensity << "\n";
    out << "glowingEdges=" << (cfg.tile.glowingEdges ? 1 : 0) << "\n";
    out << "glowColor=" << FormatHexColor(cfg.tile.glowColor) << "\n";
    out << "glowSizePx=" << cfg.tile.glowSizePx << "\n";
    out << "glowCoolTime=" << cfg.tile.glowCoolTime << "\n\n";

    out << "[Blinds]\n";
    out << "orientation=" << static_cast<int>(cfg.blinds.orientation) << "\n";
    out << "travelMode=" << static_cast<int>(cfg.blinds.travelMode) << "\n";
    out << "stripThicknessPx=" << cfg.blinds.stripThicknessPx << "\n";
    out << "travelDistancePx=" << cfg.blinds.travelDistancePx << "\n";
    out << "stagger=" << cfg.blinds.stagger << "\n";
    out << "slamShake=" << (cfg.blinds.slamShake ? 1 : 0) << "\n";
    out << "glowingEdges=" << (cfg.blinds.glowingEdges ? 1 : 0) << "\n";
    out << "glowColor=" << FormatHexColor(cfg.blinds.glowColor) << "\n";
    out << "glowSizePx=" << cfg.blinds.glowSizePx << "\n";
    out << "glowCoolTime=" << cfg.blinds.glowCoolTime << "\n\n";

    out << "[ClothSim]\n";
    out << "mode=" << static_cast<int>(cfg.cloth.mode) << "\n";
    out << "airDrag=" << cfg.cloth.airDrag << "\n";
    out << "windStrength=" << cfg.cloth.windStrength << "\n";
    out << "gravity=" << cfg.cloth.gravity << "\n";
    out << "stiffness=" << cfg.cloth.stiffness << "\n";
    out << "sheen=" << cfg.cloth.sheen << "\n\n";

    out << "[PortalWormhole]\n";
    out << "twist=" << cfg.portal.twist << "\n";
    out << "startSpin=" << cfg.portal.startSpin << "\n";
    out << "endSpin=" << cfg.portal.endSpin << "\n";
    out << "ringGlow=" << cfg.portal.ringGlow << "\n\n";

    out << "[FireBurn]\n";
    out << "burnFromTop=" << (cfg.fire.burnFromTop ? 1 : 0) << "\n";
    out << "emberMotion=" << static_cast<int>(cfg.fire.emberMotion) << "\n";
    out << "burnArea=" << cfg.fire.burnArea << "\n";
    out << "flameWidth=" << cfg.fire.flameWidth << "\n";
    out << "emberDensity=" << cfg.fire.emberDensity << "\n";
    out << "heatShimmer=" << cfg.fire.heatShimmer << "\n\n";

    out << "[ElasticMorph]\n";
    out << "durationScale=" << cfg.morph.durationScale << "\n";
    out << "overshoot=" << cfg.morph.overshoot << "\n";

    {
        std::ofstream f(tmpPath, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return false;
        f << out.str();
        f.flush();
        if (!f.good()) return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

} // namespace winvfx
