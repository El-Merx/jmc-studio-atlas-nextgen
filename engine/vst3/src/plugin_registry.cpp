#include "atlas/vst3/plugin_registry.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace atlas::vst3 {

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::vector<std::string> splitPipe(const std::string& line) {
    std::vector<std::string> parts;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, '|')) {
        parts.push_back(item);
    }
    return parts;
}

} // namespace

std::vector<std::string> PluginRegistry::defaultSearchPaths() {
    std::vector<std::string> paths;
#ifdef _WIN32
    if (const char* common = std::getenv("CommonProgramFiles")) {
        paths.push_back((fs::path(common) / "VST3").string());
    } else {
        paths.push_back("C:\\Program Files\\Common Files\\VST3");
    }
#else
    if (const char* home = std::getenv("HOME")) {
        paths.push_back((fs::path(home) / ".vst3").string());
    }
    paths.push_back("/usr/lib/vst3");
    paths.push_back("/usr/local/lib/vst3");
#endif
    return paths;
}

std::vector<std::string> PluginRegistry::discoverBundles(const std::vector<std::string>& directories) {
    std::vector<std::string> bundles;
    for (const auto& dir : directories) {
        std::error_code ec;
        if (!fs::exists(dir, ec)) continue;
        for (const auto& entry : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (entry.path().extension() == ".vst3") {
                bundles.push_back(entry.path().string());
            }
        }
    }
    std::sort(bundles.begin(), bundles.end());
    bundles.erase(std::unique(bundles.begin(), bundles.end()), bundles.end());
    return bundles;
}

bool PluginRegistry::scanBundleOutOfProcess(const std::string& bundlePath,
                                            const std::string& scannerExecutable) {
    if (bundlePath.empty() || scannerExecutable.empty()) {
        return false;
    }

    const fs::path tmpOut = fs::temp_directory_path() / "atlas_vst3_scan_out.txt";
    std::error_code ec;
    fs::remove(tmpOut, ec);

    std::string cmd = "\"" + scannerExecutable + "\" \"" + bundlePath + "\" > \"" + tmpOut.string() + "\" 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";
#endif
    const int exitCode = std::system(cmd.c_str());

    if (exitCode != 0) {
        quarantineBundle(bundlePath, "Out-of-process scanner exited with code " + std::to_string(exitCode));
        fs::remove(tmpOut, ec);
        return false;
    }

    std::ifstream in(tmpOut);
    std::string line;
    size_t found = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("PLUGIN|", 0) == 0) {
            const auto cols = splitPipe(line);
            if (cols.size() >= 6) {
                PluginDescriptor d;
                d.uidHex = cols[1];
                d.name = cols[2];
                d.vendor = cols[3];
                d.category = cols[4];
                d.subCategories = cols[5];
                d.bundlePath = bundlePath;
                d.isInstrument = (toLower(d.subCategories).find("instrument") != std::string::npos);
                d.quarantined = false;
                addOrUpdate(d);
                ++found;
            }
        }
    }
    in.close();
    fs::remove(tmpOut, ec);

    if (found == 0) {
        quarantineBundle(bundlePath, "No valid VST3 Audio Module Class found in bundle");
        return false;
    }
    return true;
}

size_t PluginRegistry::scanDirectories(const std::vector<std::string>& directories,
                                       const std::string& scannerExecutable) {
    const auto bundles = discoverBundles(directories);
    size_t okCount = 0;
    for (const auto& b : bundles) {
        if (isQuarantined(b)) {
            continue;
        }
        if (scanBundleOutOfProcess(b, scannerExecutable)) {
            ++okCount;
        }
    }
    return okCount;
}

void PluginRegistry::addOrUpdate(const PluginDescriptor& desc) {
    for (auto& existing : plugins_) {
        if (!desc.uidHex.empty() && existing.uidHex == desc.uidHex) {
            existing = desc;
            return;
        }
        if (desc.uidHex.empty() && existing.bundlePath == desc.bundlePath) {
            existing = desc;
            return;
        }
    }
    plugins_.push_back(desc);
}

void PluginRegistry::quarantineBundle(const std::string& bundlePath, const std::string& reason) {
    PluginDescriptor q;
    q.bundlePath = bundlePath;
    q.name = fs::path(bundlePath).stem().string();
    q.quarantined = true;
    q.lastError = reason;
    addOrUpdate(q);
}

bool PluginRegistry::isQuarantined(const std::string& bundlePath) const {
    for (const auto& p : plugins_) {
        if (p.bundlePath == bundlePath && p.quarantined) {
            return true;
        }
    }
    return false;
}

std::vector<PluginDescriptor> PluginRegistry::search(const std::string& query,
                                                     bool instrumentsOnly,
                                                     bool includeQuarantined) const {
    const std::string q = toLower(query);
    std::vector<PluginDescriptor> out;
    for (const auto& p : plugins_) {
        if (p.quarantined && !includeQuarantined) continue;
        if (instrumentsOnly && !p.isInstrument) continue;
        if (!q.empty()) {
            const bool match = (toLower(p.name).find(q) != std::string::npos) ||
                               (toLower(p.vendor).find(q) != std::string::npos) ||
                               (toLower(p.subCategories).find(q) != std::string::npos);
            if (!match) continue;
        }
        out.push_back(p);
    }
    return out;
}

bool PluginRegistry::saveCatalog(const std::string& filePath) const {
    std::ofstream out(filePath, std::ios::trunc);
    if (!out.is_open()) return false;
    out << "# ATLAS VST3 Plugin Catalog v1\n";
    for (const auto& p : plugins_) {
        out << p.uidHex << "\t" << p.name << "\t" << p.vendor << "\t" << p.category << "\t"
            << p.subCategories << "\t" << p.bundlePath << "\t" << (p.isInstrument ? "1" : "0") << "\t"
            << (p.quarantined ? "1" : "0") << "\t" << p.lastError << "\n";
    }
    return out.good();
}

bool PluginRegistry::loadCatalog(const std::string& filePath) {
    std::ifstream in(filePath);
    if (!in.is_open()) return false;
    plugins_.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line.back() == '\r') line.pop_back();
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '\t')) {
            cols.push_back(item);
        }
        if (cols.size() >= 8) {
            PluginDescriptor p;
            p.uidHex = cols[0];
            p.name = cols[1];
            p.vendor = cols[2];
            p.category = cols[3];
            p.subCategories = cols[4];
            p.bundlePath = cols[5];
            p.isInstrument = (cols[6] == "1");
            p.quarantined = (cols[7] == "1");
            if (cols.size() >= 9) p.lastError = cols[8];
            plugins_.push_back(std::move(p));
        }
    }
    return true;
}

} // namespace atlas::vst3
