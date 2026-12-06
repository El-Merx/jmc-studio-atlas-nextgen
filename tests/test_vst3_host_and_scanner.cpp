#include "atlas/vst3/plugin_registry.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

int main() {
    using namespace atlas::vst3;

    // 1) Verify PluginRegistry catalog persistence, search, and instrument filtering
    PluginRegistry reg;
    reg.addOrUpdate(PluginDescriptor{"00112233445566778899AABBCCDDEEFF", "MANTRA", "VendorA",
                                     "Audio Module Class", "Fx|Vocal", "/fake/MANTRA.vst3", false, false, ""});
    reg.addOrUpdate(PluginDescriptor{"FFEEDDCCBBAA99887766554433221100", "Ozone 11", "iZotope",
                                     "Audio Module Class", "Fx|Mastering", "/fake/Ozone.vst3", false, false, ""});
    reg.addOrUpdate(PluginDescriptor{"11112222333344445555666677778888", "Studio Piano", "KeysVendor",
                                     "Audio Module Class", "Instrument|Piano", "/fake/Piano.vst3", true, false, ""});

    const std::string catPath = "test_vst3_catalog.txt";
    if (!reg.saveCatalog(catPath)) {
        std::cerr << "FAIL: saveCatalog failed.\n";
        return 1;
    }

    PluginRegistry loaded;
    const bool okLoad = loaded.loadCatalog(catPath);
    std::remove(catPath.c_str());

    if (!okLoad || loaded.all().size() != 3) {
        std::cerr << "FAIL: loadCatalog failed.\n";
        return 1;
    }

    if (loaded.search("ozone").size() != 1 || loaded.search("", true).size() != 1) {
        std::cerr << "FAIL: PluginRegistry search/filter mismatch.\n";
        return 1;
    }

    // 2) Verify crash-isolated out-of-process quarantine against a corrupt/non-VST3 file
    const fs::path badBundle = fs::temp_directory_path() / "corrupt_test_plugin.vst3";
    {
        std::ofstream bad(badBundle, std::ios::binary | std::ios::trunc);
        bad << "NOT_A_VALID_VST3_BINARY";
    }

#ifdef _WIN32
    std::string scanner = "./Release/atlas_plugin_scanner.exe";
    if (!fs::exists(scanner)) scanner = "./atlas_plugin_scanner.exe";
#else
    std::string scanner = "./atlas_plugin_scanner";
#endif

    const bool scanOk = loaded.scanBundleOutOfProcess(badBundle.string(), scanner);
    std::error_code ec;
    fs::remove(badBundle, ec);

    if (scanOk || !loaded.isQuarantined(badBundle.string())) {
        std::cerr << "FAIL: Corrupt VST3 bundle was not quarantined by out-of-process scanner.\n";
        return 1;
    }

    // 3) Verify Vst3PluginInstance fails cleanly on invalid path without crashing
    Vst3PluginInstance inst;
    if (inst.load("/nonexistent/plugin.vst3") || inst.isLoaded()) {
        std::cerr << "FAIL: Vst3PluginInstance unexpectedly loaded nonexistent plugin.\n";
        return 1;
    }

    std::cout << "PASS: VST3 PluginRegistry (search, persistence), out-of-process scanner quarantine, and host error safety verified.\n";
    return 0;
}
