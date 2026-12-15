#include <libretro.h>
#include "test_core_api.h"
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

static retro_environment_t environment;
static retro_video_refresh_t video;
static retro_audio_sample_batch_t audio;
static retro_input_poll_t poll;
static std::mutex mutex;
static TestCoreSnapshot snapshot;
static uint64_t value = 0;
static bool contentless = false, callback_audio = false, unloaded = false;
static bool repeat_video = false;
#ifdef CABINET_TEST_FULLPATH
static constexpr bool need_fullpath = true;
#else
static constexpr bool need_fullpath = false;
#endif
static void (*observer)() = nullptr;
static const char* option(const char* key) {
    retro_variable variable{key, nullptr};
    return environment(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) && variable.value ? variable.value : "";
}
static void register_discs()
{
    const std::string mode = option("cabinet_test_discs");
    if (mode.empty() || mode == "disabled")
    {
        return;
    }
    retro_disk_control_ext_callback disk{};
    disk.set_eject_state = [](bool open)
    {
        std::lock_guard lock(mutex);
        if (!open && snapshot.disc_index == 2)
        {
            return false;
        }
        snapshot.tray_open = open;
        if (!open)
        {
            ++snapshot.disc_insertions;
        }
        return true;
    };
    disk.get_eject_state = [] { return snapshot.tray_open; };
    disk.get_image_index = [] { return snapshot.disc_index; };
    disk.set_image_index = [](unsigned index)
    {
        std::lock_guard lock(mutex);
        if (!snapshot.tray_open)
        {
            return false;
        }
        snapshot.disc_index = index;
        return true;
    };
    disk.get_num_images = [] { return std::strcmp(option("cabinet_test_discs"), "single") == 0 ? 1u : 3u; };
    disk.get_image_label = [](unsigned index, char* name, size_t size)
    {
        return std::snprintf(name, size, "Fixture %u", index + 1) > 0;
    };
    if (mode == "basic")
    {
        retro_disk_control_callback basic{disk.set_eject_state, disk.get_eject_state, disk.get_image_index,
                                          disk.set_image_index, disk.get_num_images, nullptr, nullptr};
        environment(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &basic);
    }
    else
    {
        unsigned version = 0;
        if (environment(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version) && version >= 1)
        {
            environment(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &disk);
        }
    }
}
extern "C" {
TestCoreSnapshot cabinet_test_read() { std::lock_guard lock(mutex); return snapshot; }
void cabinet_test_observe(void (*callback)()) { observer = callback; }
void retro_set_environment(retro_environment_t callback) { environment = callback; }
void retro_set_video_refresh(retro_video_refresh_t callback) { video = callback; }
void retro_set_audio_sample(retro_audio_sample_t) {}
void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback) { audio = callback; }
void retro_set_input_poll(retro_input_poll_t callback) { poll = callback; }
void retro_set_input_state(retro_input_state_t) {}
void retro_set_controller_port_device(unsigned, unsigned) {}
unsigned retro_api_version() { return RETRO_API_VERSION; }
void retro_init() {
    contentless = std::strcmp(option("cabinet_test_contentless"), "enabled") == 0;
    callback_audio = std::strcmp(option("cabinet_test_async_audio"), "enabled") == 0;
    repeat_video = std::strcmp(option("cabinet_test_repeat_video"), "enabled") == 0;
    if (std::strcmp(option("cabinet_test_incomplete_state"), "enabled") == 0)
    {
        uint64_t quirks = RETRO_SERIALIZATION_QUIRK_INCOMPLETE;
        environment(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &quirks);
    }
    unloaded = false;
    register_discs();
    environment(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &contentless);
    retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
    environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
    retro_variable dolphin[]{{"dolphin_efb_scale", "Resolution; 1|2|3"},
        {"dolphin_main_cpu_thread", "Dual core; enabled|disabled"}, {nullptr, nullptr}};
    retro_variable mupen[]{{"mupen64plus-rdp-plugin", "Renderer; gliden64|parallel"},
        {"mupen64plus-rsp-plugin", "RSP; hle|parallel"},
        {"mupen64plus-43screensize", "Resolution; 640x480|1280x960"},
        {"mupen64plus-parallel-rdp-upscaling", "Upscaling; 1x|2x"}, {nullptr, nullptr}};
    const bool n64 = std::strcmp(option("cabinet_test_mode"), "mupen") == 0;
    const std::string options_api = option("cabinet_test_options_api");
    if (!options_api.empty()) {
        unsigned version = 0; environment(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version);
        if (version != 2) return;
        retro_core_option_definition definitions[2]{};
        definitions[0].key = "fixture_enum"; definitions[0].desc = "Fixture option"; definitions[0].info = "Fixture description";
        definitions[0].values[0] = {"first", "First label"}; definitions[0].values[1] = {"second", "Second label"};
        definitions[0].default_value = "second";
        if (options_api == "v1") environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS, definitions);
        else if (options_api == "v1-intl") {
            retro_core_options_intl intl{definitions,nullptr}; environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL,&intl);
        } else {
            retro_core_option_v2_definition v2[2]{};
            v2[0].key = definitions[0].key; v2[0].desc = definitions[0].desc; v2[0].info = definitions[0].info;
            v2[0].values[0] = definitions[0].values[0]; v2[0].values[1] = definitions[0].values[1];
            v2[0].default_value = definitions[0].default_value;
            retro_core_options_v2 modern{nullptr,v2};
            if (options_api == "v2") environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2,&modern);
            else { retro_core_options_v2_intl intl{&modern,nullptr}; environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL,&intl); }
        }
    } else if (std::strcmp(option("cabinet_test_mode"), "ds") == 0) {
        retro_variable ds[]{{"melonds_screen_layout1", "Layout; top-bottom|left-right"}, {nullptr, nullptr}};
        environment(RETRO_ENVIRONMENT_SET_VARIABLES, ds);
    } else environment(RETRO_ENVIRONMENT_SET_VARIABLES, n64 ? mupen : dolphin);
    std::lock_guard lock(mutex);
    ++snapshot.boots; value = 0;
    snapshot.disc_index = snapshot.disc_insertions = snapshot.open_tray_frames = 0;
    snapshot.tray_open = false;
    snapshot.async_audio_active = snapshot.async_audio_after_unload = snapshot.async_audio_accepted = false;
    snapshot.async_audio_during_state = false;
    std::snprintf(snapshot.resolution, sizeof(snapshot.resolution), "%s", option(!options_api.empty() ? "fixture_enum" : n64 ? "mupen64plus-43screensize" : "dolphin_efb_scale"));
    std::snprintf(snapshot.dual_core, sizeof(snapshot.dual_core), "%s", option("dolphin_main_cpu_thread"));
    std::snprintf(snapshot.renderer, sizeof(snapshot.renderer), "%s", option("mupen64plus-rdp-plugin"));
    std::snprintf(snapshot.rsp, sizeof(snapshot.rsp), "%s", option("mupen64plus-rsp-plugin"));
}
void retro_deinit() {}
void retro_get_system_info(retro_system_info* info)
{
    *info = {"Cabinet test core", "1", "bin|gbc|sfc|zip|iso|m3u", need_fullpath, false};
}
void retro_get_system_av_info(retro_system_av_info* info) {
    const auto fps = std::strcmp(option("cabinet_test_slow_video"), "enabled") == 0 ? 5.0 : 60.0;
    *info = {{8,8,8,8,1}, {fps,contentless ? 0.0 : 48000.0}};
}
bool retro_load_game(const retro_game_info* game) {
    if (callback_audio) {
        retro_audio_callback callbacks{[] {
            { std::lock_guard lock(mutex);
                ++snapshot.async_audio_calls;
                snapshot.async_audio_frames += 480;
                snapshot.async_audio_after_unload |= unloaded || !snapshot.async_audio_active;
            }
            static const std::array<int16_t, 960> samples{};
            audio(samples.data(), 480);
        }, [](bool active) {
            std::lock_guard lock(mutex);
            snapshot.async_audio_after_unload |= unloaded;
            snapshot.async_audio_active = active;
            if (active) ++snapshot.async_audio_enables;
            else ++snapshot.async_audio_disables;
        }};
        const bool available = environment(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK, nullptr);
        const bool accepted = environment(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK, &callbacks);
        std::lock_guard lock(mutex);
        snapshot.async_audio_accepted = available && accepted;
    }
    if (std::strcmp(option("cabinet_test_frame_time"), "enabled") == 0) {
        retro_frame_time_callback timing{[](retro_usec_t usec) {
            std::lock_guard lock(mutex); ++snapshot.frame_time_calls; snapshot.frame_time = usec;
        }, 16667};
        if (!environment(RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK, &timing)) return false;
    }
    if (contentless)
    {
        return game == nullptr;
    }
    if (!game)
    {
        return false;
    }
    if (need_fullpath)
    {
        if (!game->path || game->data || game->size)
        {
            return false;
        }
        std::ifstream content(game->path, std::ios::binary);
        return content.peek() != std::char_traits<char>::eof();
    }
    return game->data && game->size;
}
bool retro_load_game_special(unsigned, const retro_game_info*, size_t) { return false; }
void retro_unload_game() {
    std::lock_guard lock(mutex);
    snapshot.async_audio_after_unload |= snapshot.async_audio_active;
    unloaded = true;
}
void retro_reset() { std::lock_guard lock(mutex); ++snapshot.resets; value = 0; }
void retro_run() {
    bool fast_forward = false;
    retro_throttle_state throttle{};
    environment(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &fast_forward);
    environment(RETRO_ENVIRONMENT_GET_THROTTLE_STATE, &throttle);
    if (observer) observer();
    poll();
    std::array<uint32_t, 64> pixels;
    { std::lock_guard lock(mutex); ++snapshot.runs; snapshot.fast_forward = fast_forward; snapshot.throttle = throttle.mode;
        snapshot.open_tray_frames += snapshot.tray_open;
        pixels.fill(static_cast<uint32_t>(++value) & 255); }
    video((!repeat_video || value == 1) ? pixels.data() : nullptr, 8, 8, 8 * sizeof(uint32_t));
    std::array<int16_t, 1600> samples{};
    if (!callback_audio) audio(samples.data(), samples.size() / 2);
    if (observer) observer();
}
size_t retro_serialize_size() { return sizeof(value); }
bool retro_serialize(void* data, size_t size) {
    if (size != sizeof(value)) return false;
    std::lock_guard lock(mutex); snapshot.async_audio_during_state |= snapshot.async_audio_active;
    std::memcpy(data, &value, size); ++snapshot.saves; return true;
}
bool retro_unserialize(const void* data, size_t size) {
    if (size != sizeof(value)) return false;
    std::lock_guard lock(mutex); snapshot.async_audio_during_state |= snapshot.async_audio_active;
    std::memcpy(&value, data, size); snapshot.loaded_value = value; ++snapshot.loads; return true;
}
void* retro_get_memory_data(unsigned) { return nullptr; }
size_t retro_get_memory_size(unsigned) { return 0; }
unsigned retro_get_region() { return RETRO_REGION_NTSC; }
void retro_cheat_reset() {}
void retro_cheat_set(unsigned, bool, const char*) {}
}
