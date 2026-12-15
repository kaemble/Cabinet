#include "../src/runner/runner.cpp"
#include <cerrno>
#include <cstring>
#include <array>
#include "test_support.h"
#include <iostream>
#include <thread>

static void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
static uint64_t value = 0;
static int reject_loads = 0;
static bool reject_save = false;
static int renameat2_error = 0;

extern "C" int __real_renameat2(int old_dir, const char* old_path, int new_dir, const char* new_path, unsigned flags);
extern "C" int __wrap_renameat2(int old_dir, const char* old_path, int new_dir, const char* new_path, unsigned flags)
{
    if (renameat2_error)
    {
        errno = renameat2_error;
        return -1;
    }
    return __real_renameat2(old_dir, old_path, new_dir, new_path, flags);
}

static size_t state_size() { return sizeof(value); }
static bool serialize(void* data, size_t size) {
    if (reject_save || size != sizeof(value)) return false;
    std::memcpy(data, &value, size); return true;
}
static bool unserialize(const void* data, size_t size) {
    if (size != sizeof(value)) return false;
    std::memcpy(&value, data, size);
    if (reject_loads > 0) { --reject_loads; value = 0xbad; return false; }
    return true;
}
template<class F> static void rejects(F operation, const std::string& message) {
    try { operation(); } catch (const std::exception& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what()); return;
    }
    throw std::runtime_error("Invalid state operation succeeded: " + message);
}
int main() {
    try {
        TestDirectory directory("cabinet-state-failures");
        require(SDL_Init(0), SDL_GetError());
        {
            const auto parent = directory.path / "staged";
            const auto destination = parent / "settings.conf";
            save_storage::write(destination, {{"value", "original"}});
            {
                const StagedFile first(destination), second(destination);
                first.write([](std::ostream& out) { out << "value first\n"; }, "Cannot write fixture");
                second.write([](std::ostream& out) { out << "value second\n"; }, "Cannot write fixture");
                require(first.path() != second.path(), "Overlapping writers shared a staging path");
                first.commit();
                require(save_storage::read(destination).at("value") == "first", "First writer committed the wrong data");
                second.commit();
            }
            require(save_storage::read(destination).at("value") == "second", "Second writer committed the wrong data");
            rejects([&]
            {
                const StagedFile failed(destination);
                failed.write([](std::ostream& out)
                             {
                                 out << "value partial\n";
                                 out.setstate(std::ios::badbit);
                             }, "Cannot write fixture");
                failed.commit();
            }, "Cannot write fixture");
            require(save_storage::read(destination).at("value") == "second", "Failed write replaced the destination");
            require(std::distance(fs::directory_iterator(parent), fs::directory_iterator{}) == 1,
                    "Staged writes left temporary files or directories");
        }
        {
            const auto binary = directory.path / "fixture_libretro.so";
            const auto state_directory = directory.path / "deferred";
            std::ofstream(binary) << "hello";
            SaveManager saves;
            saves.metadata = {{"game_id", "deferred"}};
            saves.open_core_binary(binary);
            saves.verify_core_binary();
            saves.set_state_directory(state_directory);
            require(saves.state_path.empty() && !fs::exists(state_directory), "State setup resolved the slot eagerly");

            const auto replacement = directory.path / "replacement.so";
            std::ofstream(replacement) << "different build";
            fs::rename(replacement, binary);
            const auto expected = state_directory / "fixture_libretro" / "a430d84680aabd0b.state";
            require(!saves.has_state() && saves.state_path == expected && !fs::exists(state_directory),
                    "First state lookup did not fingerprint the original binary or wrote to disk");
            const SaveCore core{nullptr, nullptr, state_size, serialize, unserialize};
            value = 42;
            saves.save_state(core);
            require(save_storage::read(expected.string() + ".txt").at("core_hash") == expected.stem() &&
                    save_storage::read(state_directory / "cabinet-game.txt").at("core_hash") == expected.stem(),
                    "State metadata did not record the original fingerprint");

            SaveManager other;
            other.open_core_binary(binary);
            other.state_path = directory.path / "explicit.state";
            value = 99;
            rejects([&] { other.load_state(core, expected); }, "different core binary");
            require(value == 99 && !fs::exists(other.state_path), "Explicit load changed progress or wrote a slot");
        }
        {
            Session s;
            s.saves.directory = directory.path.string();
            s.core.api.serialize_size = state_size; s.core.api.serialize = serialize; s.core.api.unserialize = unserialize;
            s.saves.state_path = directory.path / "slot.state";
            s.saves.metadata = {{"core_hash", "build-a"}};
            value = 42; save_state(s);
            const auto original = read_content(s.saves.state_path);
            value = 99;
            s.core.api.serialize_size = []() -> size_t { return 0; };
            rejects([&] { save_state(s); }, "resume the game");
            s.core.api.serialize_size = []() -> size_t { return SaveManager::max_state_size + 1; };
            rejects([&] { save_state(s); }, "512 MiB limit");
            s.core.api.serialize_size = state_size;
            require(read_content(s.saves.state_path) == original, "Unavailable/oversized state damaged the saved slot");
            s.saves.metadata["core_hash"] = "build-b";
            rejects([&] { load_state(s); }, "different core binary");
            require(value == 99, "Wrong-core state mutated emulation");
            s.saves.metadata["core_hash"] = "build-a";

            // An interrupted writer's temporary file must never become a load candidate.
            std::ofstream(s.saves.state_path.string() + ".tmp") << "CABST001partial";
            load_state(s); require(value == 42, "Load trusted an unfinished temporary state");
            fs::remove(s.saves.state_path.string() + ".tmp");
            for (const std::string corrupt : {std::string("CABST001"), std::string("BADMAGICpayload"), std::string("CABST001abcd")}) {
                { std::ofstream out(s.saves.state_path, std::ios::binary | std::ios::trunc); out << corrupt; }
                value = 99;
                rejects([&] { load_state(s); }, corrupt.size() == 8 ? "Invalid save state" : corrupt.starts_with("BADMAGIC") ? "header" : "progress restored");
                require(value == 99, "Corrupt/truncated state damaged current progress");
            }
            { std::ofstream out(s.saves.state_path, std::ios::binary | std::ios::trunc); out.write(original.data(), original.size()); }
            value = 99; reject_loads = 1;
            rejects([&] { load_state(s); }, "progress restored");
            require(value == 99, "Partially mutating load did not roll back");
            reject_loads = 2;
            s.saves.battery_ready = true;
            rejects([&] { execute_action(s, Action::Load); }, "reset the game");
            require(s.frontend.paused(), "Failed rollback left damaged emulation running");
            require(!s.saves.battery_ready, "Failed rollback left battery writes enabled");

            reject_save = true;
            rejects([&] { save_state(s); }, "could not save state");
            require(read_content(s.saves.state_path) == original, "Failed serialization replaced the previous state");
            reject_save = false;
            // A directory at the staging path deterministically simulates an
            // unwritable destination, even when the tests run as root.
            const auto staging = fs::path(s.saves.state_path.string() + ".tmp");
            fs::create_directory(staging); std::ofstream(staging / "keep") << "sentinel";
            rejects([&] { save_state(s); }, "write save state");
            require(read_content(s.saves.state_path) == original, "Failed staging write replaced the previous state");
            fs::remove_all(staging);
            const auto slot = s.saves.state_path;
            s.saves.state_path = slot / "blocked.state";
            rejects([&] { save_state(s); }, "");
            require(read_content(slot) == original, "Invalid parent damaged the existing state");
            s.saves.state_path = directory.path / "directory.state";
            fs::create_directory(s.saves.state_path); std::ofstream(s.saves.state_path / "keep") << "sentinel";
            rejects([&] { save_state(s); }, "");
            require(fs::exists(s.saves.state_path / "keep") && !fs::exists(s.saves.state_path.string() + ".tmp"),
                "Failed commit destroyed destination or leaked a staging file");
        }
        {
            SaveManager saves;
            saves.directory = (directory.path / "backups").string();
            saves.battery_path = fs::path(saves.directory) / "game";
            std::array<char, 4> ram{}, rtc{};
            // Memory accessors cannot capture; point them at local test regions.
            static char* regions[2]; regions[0] = ram.data(); regions[1] = rtc.data();
            static const auto runner_thread = std::this_thread::get_id();
            SaveCore core{
                [](unsigned region) -> void* {
                    require(std::this_thread::get_id() == runner_thread, "Battery RAM was read off the runner thread");
                    return regions[region == RETRO_MEMORY_RTC];
                },
                [](unsigned) -> size_t {
                    require(std::this_thread::get_id() == runner_thread, "Battery size was queried off the runner thread");
                    return 4;
                }, state_size, serialize, unserialize};
            const auto ram_file = fs::path(saves.battery_path.string() + ".srm");
            const auto rtc_file = fs::path(saves.battery_path.string() + ".rtc");
            saves.battery(core, false);
            const auto initial_ram = read_content(ram_file);
            require(!fs::exists(ram_file.string() + ".bak"), "First save created a redundant backup");
            ram[0] = 1; saves.battery(core, false);
            require(read_content(ram_file.string() + ".bak") == initial_ram, "Battery backup did not retain previous complete RAM");
            saves.battery(core, false);
            require(read_content(ram_file.string() + ".bak") == initial_ram &&
                !fs::exists(rtc_file.string() + ".bak"), "Unchanged autosave rotated a backup");
            rtc[0] = 2; saves.battery(core, false);
            require(read_content(rtc_file.string() + ".bak") == initial_ram, "RTC backup missing");
            const auto blocker = fs::path(ram_file.string() + ".bak");
            const auto previous_backup = fs::path(saves.directory) / "previous-backup";
            fs::rename(blocker, previous_backup);
            fs::create_directory(blocker);
            fs::rename(previous_backup, blocker / "keep");
            ram[0] = 3;
            saves.queue_battery_save(core);
            rejects([&] { saves.finish_autosave(); }, "");
            require(read_content(ram_file)[0] == 1 && read_content(blocker / "keep") == initial_ram,
                "Failed backup damaged the live save or previous backup");
            for (const auto& entry : fs::directory_iterator(saves.directory))
            {
                require(!entry.path().filename().string().starts_with(".cabinet-write-"),
                        "Failed backup left a staging directory");
            }
            fs::remove_all(blocker); saves.battery(core, false);
            require(read_content(ram_file)[0] == 3 && read_content(ram_file.string() + ".bak")[0] == 1,
                "Failed battery write was incorrectly marked saved");

            ram[0] = 4;
            rtc[0] = 4;
            saves.queue_battery_save(core);
            ram[0] = 5;
            rtc[0] = 5;
            saves.battery(core, false);
            require(read_content(ram_file)[0] == 5 && read_content(ram_file.string() + ".bak")[0] == 4 &&
                read_content(rtc_file)[0] == 5 && read_content(rtc_file.string() + ".bak")[0] == 4,
                "Final battery save did not follow the queued RAM and RTC snapshots");

            const auto rejected_ram = ram_file.string() + ".rejected";
            const auto first_numbered_rejection = rejected_ram + ".1";
            const auto initialized_ram = ram;
            std::ofstream(ram_file, std::ios::binary) << "oversized save";
            rtc.fill(0);
            saves.battery(core, true);
            require(saves.battery_ready && !fs::exists(ram_file) && ram == initialized_ram && rtc[0] == 5,
                    "Rejected SRAM blocked startup, changed initialized RAM, or prevented RTC loading");
            const auto rejected_bytes = read_content(rejected_ram);
            require(std::string(rejected_bytes.begin(), rejected_bytes.end()) == "oversized save",
                    "Rejected SRAM did not retain its original contents");
            saves.battery(core, false);
            require(fs::file_size(ram_file) == ram.size() && read_content(ram_file.string() + ".bak")[0] == 4,
                    "Recovery did not write fresh SRAM or preserve the previous backup");

            std::ofstream(ram_file, std::ios::binary).close();
            renameat2_error = EINVAL;
            saves.battery(core, true);
            require(!fs::exists(ram_file) && fs::file_size(first_numbered_rejection) == 0 &&
                        read_content(rejected_ram) == rejected_bytes,
                    "Fallback failed to stash empty SRAM alongside the earlier rejected save");

            std::ofstream(ram_file, std::ios::binary) << "oversized save";
            renameat2_error = EOPNOTSUPP;
            saves.battery(core, true);
            require(!fs::exists(ram_file) && read_content(rejected_ram + ".2") == rejected_bytes &&
                        fs::file_size(first_numbered_rejection) == 0 && read_content(rejected_ram) == rejected_bytes,
                    "Fallback lost an oversized SRAM or an earlier rejection");
            renameat2_error = 0;

            std::ofstream(rtc_file, std::ios::binary) << "x";
            rejects([&] { saves.battery(core, true); }, "Battery save size differs from core memory");
            require(fs::file_size(rtc_file) == 1, "Rejected RTC was modified");

            saves.metadata = {{"core_hash", "build-a"}};
            saves.playtime.seconds = 1; saves.write_playtime();
            saves.playtime.seconds = 2; saves.write_playtime();
            saves.write_playtime();
            const auto manifest = fs::path(saves.directory) / "cabinet-game.txt";
            require(save_storage::read(manifest).at("playtime") == "2" &&
                save_storage::read(manifest.string() + ".bak").at("playtime") == "1",
                "Unchanged playtime rotated its backup");
            saves.playtime.seconds = 3;
            saves.queue_playtime_save();
            saves.playtime.seconds = 4;
            saves.write_playtime();
            require(save_storage::read(manifest).at("playtime") == "4" &&
                save_storage::read(manifest.string() + ".bak").at("playtime") == "3",
                "Final playtime did not follow the queued snapshot");
            saves.state_path = fs::path(saves.directory) / "slot.state";
            value = 1; saves.save_state(core);
            value = 2; saves.save_state(core);
            value = 3; saves.save_state(core);
            saves.load_state(core, saves.state_path.string() + ".bak");
            require(value == 2, "Save-state backup did not contain the previous complete state");
            saves.metadata["core_hash"] = "build-b";
            rejects([&] { saves.load_state(core, saves.state_path.string() + ".bak"); }, "different core binary");
            require(!fs::exists(saves.state_path.string() + ".bak.tmp"), "Completed backup left temporary files");
        }
        {
            RunnerOptions options;
            options.game_id = "playtime";
            options.save_name = "Playtime";
            const auto root = directory.path / "playtime";
            const auto manifest = root / "saves/gc/Playtime/cabinet-game.txt";
            const retro_system_info info{};
            for (const auto* stored : {"", "90", "invalid", "-1"})
            {
                if (*stored)
                {
                    save_storage::write(manifest, {{"game_id", options.game_id}, {"playtime", stored}});
                }
                SaveManager saves;
                prepare_game_files(saves, options, root, "gc", "fixture.so", "", info, {});
                const auto expected = std::string(stored) == "90" ? 90 : 0;
                require(saves.playtime.seconds == expected, "Runner did not restore playtime solely from the manifest");
                require(save_storage::read(manifest).at("playtime") == std::to_string(expected),
                        "Runner did not checkpoint the restored playtime");
            }
        }
        SDL_Quit();
        std::cout << "Corruption, core mismatch, rollback, interrupted writes, and failed commits passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; SDL_Quit(); return 1; }
}
