// Standalone unit test for PengVIn Linux asset directory discovery (OStimConfig::resolveDataDir).
// Compile on Linux:
//   g++ -std=c++20 -DOSTIM_PENGVIN -Ipengvin/compat -Ipengvin/include -Isdk -Isrc \
//       tests/test_pengvin_assets.cpp -o /tmp/test_pengvin_assets && /tmp/test_pengvin_assets

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#ifdef OSTIM_PENGVIN
#include <unistd.h>
#include <windows.h>
#include "main.h"

static std::string g_testSoDir;
static std::string g_testHostDataDir;
extern "C" const char* pv_get_so_dir()   { return g_testSoDir.c_str(); }
extern "C" const char* pv_get_data_dir() { return g_testHostDataDir.c_str(); }

#include "config.h"

static int g_passed = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n"; \
        std::exit(1); \
    } \
    ++g_passed; \
} while (0)

static void testPengvinAssetDiscovery() {
    namespace fs = std::filesystem;
    std::string tmp = (fs::temp_directory_path() / "ostim-layout-XXXXXX").string();
    CHECK(mkdtemp(tmp.data()) != nullptr);
    const fs::path root(tmp);
    const auto mod = root / "mods" / "plugin";
    g_testSoDir = (root / "bin" / "plugin").string();
    g_testHostDataDir = (root / "user").string();

    auto expect = [&](const fs::path& assets) {
        fs::create_directories(assets / "animations");
        ostim::OStimConfig cfg{};
        cfg.resolveDataDir(mod.string());
        CHECK(cfg.dataDir == assets.string());
        fs::remove(assets / "animations");
    };

    expect(mod);
    for (const char* name : {"OStimGTA", "ostimgta", "OstimGTA", "OStim", "ostim"}) {
        expect(mod / name);
    }
    expect(fs::path(g_testSoDir) / "OStimGTA");
    expect(g_testSoDir);
    expect(g_testHostDataDir);
    expect(fs::path(g_testHostDataDir) / "ostimgta");
    expect(mod.parent_path() / "OStimGTA");
    expect(fs::path(g_testSoDir).parent_path() / "OStimGTA");

    const auto seed = mod / "base" / "animations";
    fs::create_directories(seed);
    std::ofstream(seed / "sample") << "pack";
    ostim::OStimConfig first{};
    first.loadFromIni(mod.string());
    CHECK(first.iniPath == g_testHostDataDir + "/OStimGTA.ini");
    CHECK(first.dataDir == g_testHostDataDir + "/OStimGTA");
    CHECK(fs::is_regular_file(fs::path(g_testHostDataDir) / "OStimGTA/animations/sample"));
    std::ofstream(fs::path(g_testHostDataDir) / "OStimGTA/animations/sample") << "edited";
    ostim::OStimConfig updated{};
    updated.loadFromIni(mod.string());
    CHECK(fs::file_size(fs::path(g_testHostDataDir) / "OStimGTA/animations/sample") == 6);
    g_testSoDir.clear();
    g_testHostDataDir.clear();
    fs::remove_all(root);
}

int main() {
    testPengvinAssetDiscovery();
    std::cout << "[PASS] PengVIn asset discovery tests passed (" << g_passed << " assertions).\n";
    return 0;
}
#else
int main() {
    std::cout << "[SKIP] test_pengvin_assets requires -DOSTIM_PENGVIN on Linux.\n";
    return 0;
}
#endif
