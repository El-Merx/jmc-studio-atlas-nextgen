#pragma once

#include <string>
#include <vector>

namespace atlas::vst3 {

struct PluginDescriptor {
    std::string uidHex;
    std::string name;
    std::string vendor;
    std::string category;
    std::string subCategories;
    std::string bundlePath;
    bool isInstrument{false};
    bool quarantined{false};
    std::string lastError;
};

/// Centralized VST3 plugin catalog with out-of-process crash-isolated scanning,
/// search/filtering, and quarantine blacklist persistence.
class PluginRegistry {
public:
    /// Returns standard OS VST3 directories (Windows: Common Files\VST3, Linux: ~/.vst3, /usr/lib/vst3).
    [[nodiscard]] static std::vector<std::string> defaultSearchPaths();

    /// Discovers .vst3 bundles recursively inside `directories`.
    [[nodiscard]] static std::vector<std::string> discoverBundles(const std::vector<std::string>& directories);

    /// Scans a single .vst3 bundle using the isolated out-of-process `scannerExecutable`.
    /// If the scanner crashes or returns non-zero, the bundle is quarantined cleanly.
    bool scanBundleOutOfProcess(const std::string& bundlePath,
                                const std::string& scannerExecutable);

    /// Scans all bundles in `directories` out-of-process. Returns number of valid plugins discovered.
    size_t scanDirectories(const std::vector<std::string>& directories,
                           const std::string& scannerExecutable);

    void addOrUpdate(const PluginDescriptor& desc);
    void quarantineBundle(const std::string& bundlePath, const std::string& reason);
    [[nodiscard]] bool isQuarantined(const std::string& bundlePath) const;

    [[nodiscard]] std::vector<PluginDescriptor> search(const std::string& query = "",
                                                       bool instrumentsOnly = false,
                                                       bool includeQuarantined = false) const;
    [[nodiscard]] const std::vector<PluginDescriptor>& all() const noexcept { return plugins_; }

    bool saveCatalog(const std::string& filePath) const;
    bool loadCatalog(const std::string& filePath);

private:
    std::vector<PluginDescriptor> plugins_;
};

} // namespace atlas::vst3
