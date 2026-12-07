#include "atlas/vst3/vst3_host.hpp"

#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

namespace {
// Escapes TAB/newline/backslash so fields (e.g. subCategories "Fx|Mastering") never collide with the delimiter.
std::string esc(const std::string& in) {
    std::string o;
    for (char c : in) {
        if (c == '\\') o += "\\\\";
        else if (c == '\t') o += "\\t";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o += c;
    }
    return o;
}
std::string tuidToHex(const Steinberg::TUID& uid) {
    char buf[33]{};
    for (int i = 0; i < 16; ++i) {
        std::snprintf(buf + i * 2, 3, "%02X", static_cast<unsigned char>(uid[i]));
    }
    return std::string(buf, 32);
}
using GetPluginFactoryFunc = Steinberg::IPluginFactory* (PLUGIN_API*)();
#ifdef _WIN32
using InitDllFunc = bool (*)();
using ExitDllFunc = bool (*)();
#else
using ModuleEntryFunc = bool (*)(void*);
using ModuleExitFunc = bool (*)();
#endif
} // namespace

/// Isolated Out-of-Process VST3 Plugin Scanner.
/// Calls InitDll/ModuleEntry per Steinberg VST3 spec before GetPluginFactory,
/// and ExitDll/ModuleExit before unloading.
int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: atlas_plugin_scanner <path_to_plugin.vst3>\n";
        return 2;
    }

    const std::string bundlePath = argv[1];
    const std::string binPath = atlas::vst3::Vst3PluginInstance::resolveModuleBinaryPath(bundlePath);

#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, binPath.c_str(), -1, nullptr, 0);
    std::wstring wpath(static_cast<size_t>(wlen > 0 ? wlen : 0), L'\0');
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, binPath.c_str(), -1, wpath.data(), wlen);
    HMODULE mod = LoadLibraryW(wpath.c_str());
    if (!mod) return 3;
    if (auto initFn = reinterpret_cast<InitDllFunc>(GetProcAddress(mod, "InitDll"))) {
        if (!initFn()) {
            FreeLibrary(mod);
            return 3;
        }
    }
    auto getFactory = reinterpret_cast<GetPluginFactoryFunc>(GetProcAddress(mod, "GetPluginFactory"));
    auto unloadMod = [&]() {
        if (auto exitFn = reinterpret_cast<ExitDllFunc>(GetProcAddress(mod, "ExitDll"))) {
            exitFn();
        }
        FreeLibrary(mod);
    };
#else
    void* mod = dlopen(binPath.c_str(), RTLD_LAZY);
    if (!mod) return 3;
    if (auto entryFn = reinterpret_cast<ModuleEntryFunc>(dlsym(mod, "ModuleEntry"))) {
        if (!entryFn(mod)) {
            dlclose(mod);
            return 3;
        }
    }
    auto getFactory = reinterpret_cast<GetPluginFactoryFunc>(dlsym(mod, "GetPluginFactory"));
    auto unloadMod = [&]() {
        if (auto exitFn = reinterpret_cast<ModuleExitFunc>(dlsym(mod, "ModuleExit"))) {
            exitFn();
        }
        dlclose(mod);
    };
#endif

    if (!getFactory) {
        unloadMod();
        return 4;
    }

    Steinberg::IPluginFactory* factory = getFactory();
    if (!factory) {
        unloadMod();
        return 5;
    }

    Steinberg::PFactoryInfo fi{};
    factory->getFactoryInfo(&fi);

    Steinberg::IPluginFactory2* factory2 = nullptr;
    factory->queryInterface(Steinberg::IPluginFactory2::iid, reinterpret_cast<void**>(&factory2));

    const Steinberg::int32 count = factory->countClasses();
    int emitted = 0;
    for (Steinberg::int32 i = 0; i < count; ++i) {
        Steinberg::PClassInfo ci{};
        if (factory->getClassInfo(i, &ci) != Steinberg::kResultOk) continue;
        if (std::strcmp(ci.category, kVstAudioEffectClass) != 0) continue;

        std::string subCat = "Fx";
        std::string vendor = fi.vendor;
        if (factory2) {
            Steinberg::PClassInfo2 ci2{};
            if (factory2->getClassInfo2(i, &ci2) == Steinberg::kResultOk) {
                if (ci2.subCategories[0] != '\0') subCat = ci2.subCategories;
                if (ci2.vendor[0] != '\0') vendor = ci2.vendor;
            }
        }

        std::cout << "PLUGIN\t" << tuidToHex(ci.cid) << "\t" << esc(ci.name) << "\t"
                  << esc(vendor) << "\t" << esc(ci.category) << "\t" << esc(subCat) << "\n";
        ++emitted;
    }

    if (factory2) factory2->release();
    factory->release();
    unloadMod();
    return emitted > 0 ? 0 : 6;
}
