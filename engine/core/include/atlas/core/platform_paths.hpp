#pragma once
// Writable per-user locations for ATLAS NEXTGEN (audit CRIT-10). Never writes next to the
// executable (read-only under Program Files) and never touches any legacy ATLAS location.
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace atlas::core::paths {

namespace detail {
inline std::filesystem::path envPath(const char* name) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::filesystem::path(v) : std::filesystem::path();
}
inline std::filesystem::path ensure(std::filesystem::path p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
}
} // namespace detail

/// Documents/JMC Studio/ATLAS NextGen (projects, recordings, exports).
inline std::filesystem::path documentsRoot() {
    std::filesystem::path base;
#if defined(_WIN32)
    base = detail::envPath("USERPROFILE");
    if (!base.empty()) base /= "Documents";
#else
    base = detail::envPath("HOME");
    if (!base.empty()) base /= "Documents";
#endif
    if (base.empty()) base = std::filesystem::temp_directory_path();
    return base / "JMC Studio" / "ATLAS NextGen";
}

/// %LOCALAPPDATA%/JMC Studio/ATLAS NextGen (cache, proxies, logs, plugin catalog).
inline std::filesystem::path appDataRoot() {
    std::filesystem::path base;
#if defined(_WIN32)
    base = detail::envPath("LOCALAPPDATA");
#else
    base = detail::envPath("XDG_DATA_HOME");
    if (base.empty() && !detail::envPath("HOME").empty()) base = detail::envPath("HOME") / ".local" / "share";
#endif
    if (base.empty()) base = std::filesystem::temp_directory_path();
    return base / "JMC Studio" / "ATLAS NextGen";
}

inline std::filesystem::path recordingsDir() { return detail::ensure(documentsRoot() / "Recordings"); }
inline std::filesystem::path exportsDir() { return detail::ensure(documentsRoot() / "Exports"); }
inline std::filesystem::path projectsDir() { return detail::ensure(documentsRoot() / "Projects"); }
inline std::filesystem::path proxiesDir() { return detail::ensure(appDataRoot() / "Proxies"); }
inline std::filesystem::path cacheDir() { return detail::ensure(appDataRoot() / "Cache"); }
inline std::filesystem::path logsDir() { return detail::ensure(appDataRoot() / "Logs"); }
inline std::filesystem::path autosaveDir() { return detail::ensure(appDataRoot() / "Autosave"); }

} // namespace atlas::core::paths
