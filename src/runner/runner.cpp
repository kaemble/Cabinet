#include "system_catalog.h"
#include <SDL3/SDL.h>
#include <cstdint>
#include <cstddef>
#include <libretro.h>
#include "runner_session.h"
#include "runner_game_files.h"
#include "runner_settings.h"
#include "ui_text.h"
#include "runner_options.h"
#include "app_paths.h"
#include "save_storage.h"
#include "runner_pacing.h"
#include "runner_diagnostics.h"
#include "software_upload.h"
#include "dual_screen.h"
#include <string_view>

#include <algorithm>
#include <array>
#include <optional>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <stdexcept>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <mutex>
#if defined(__linux__) && defined(__x86_64__)
#include <cerrno>
#include <system_error>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

static void check(bool success)
{
    if (!success)
    {
        throw std::runtime_error(SDL_GetError());
    }
}

using runner_session::current;
static bool core_rumble(unsigned port, retro_rumble_effect effect, std::uint16_t strength)
{
    std::lock_guard lock(runner_session::current_mutex);
    if (!current || port != 0 || (effect != RETRO_RUMBLE_STRONG && effect != RETRO_RUMBLE_WEAK))
    {
        return false;
    }
    if (current->speculative || current->runahead.state_operation)
    {
        return true;
    }
    return current->frontend.request_rumble(effect == RETRO_RUMBLE_STRONG, strength);
}
static bool core_set_sensor_state(unsigned port, retro_sensor_action action, unsigned)
{
    std::lock_guard lock(runner_session::current_mutex);
    if (!current || port != 0 || !current->frontend.gyro_available)
    {
        return false;
    }
    // Azahar caches successful requests, including requests made before a pad is connected.
    switch (action)
    {
    case RETRO_SENSOR_ACCELEROMETER_ENABLE:
    case RETRO_SENSOR_ACCELEROMETER_DISABLE:
        current->frontend.request_motion_sensor(false, action == RETRO_SENSOR_ACCELEROMETER_ENABLE);
        return true;
    case RETRO_SENSOR_GYROSCOPE_ENABLE:
    case RETRO_SENSOR_GYROSCOPE_DISABLE:
        current->frontend.request_motion_sensor(true, action == RETRO_SENSOR_GYROSCOPE_ENABLE);
        return true;
    default:
        return false;
    }
}
static float core_sensor_input(unsigned port, unsigned id)
{
    std::lock_guard lock(runner_session::current_mutex);
    return current && port == 0 && current->frontend.gyro_available
               ? current->frontend.motion_sensor_input(id)
               : 0.0f;
}
static void core_log(retro_log_level level, const char* fmt, ...)
{
    int log_level;
    {
        std::lock_guard lock(runner_session::current_mutex);
        log_level = current ? current->core_log_level : RETRO_LOG_WARN;
    }
    // Some cores emit a trace for every emulated register access. Writing
    // these to the terminal can cost more than running the emulation itself.
    if (static_cast<int>(level) < log_level)
    {
        return;
    }
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
}
static std::uintptr_t hardware_framebuffer()
{
    return current && current->hardware ? current->hardware->framebuffer() : 0;
}
static retro_proc_address_t hardware_proc(const char* name)
{
    return reinterpret_cast<retro_proc_address_t>(SDL_GL_GetProcAddress(name));
}
static bool environment(unsigned command, void* data)
{
    if (!current)
    {
        return false;
    }
    if (current->speculative || current->runahead.state_operation)
    {
        switch (command)
        {
        case RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK:
            return data == nullptr;
        case RETRO_ENVIRONMENT_SET_VARIABLE:
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
        case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
            return true;
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        case RETRO_ENVIRONMENT_SET_GEOMETRY:
            if (!current->preempting || current->runahead.state_operation)
            {
                return true;
            }
            break;
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            if (data)
            {
                *static_cast<bool*>(data) = false;
            }
            return true;
        }
    }
    switch (command)
    {
    case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
        if (!current->multi_disc || !data)
        {
            return false;
        }
        *static_cast<unsigned*>(data) = 1;
        return true;
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
        if (!current->multi_disc)
        {
            return false;
        }
        current->disk_control = {};
        if (data && command == RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE)
        {
            current->disk_control = *static_cast<const retro_disk_control_ext_callback*>(data);
        }
        else if (data)
        {
            const auto& callbacks = *static_cast<const retro_disk_control_callback*>(data);
            current->disk_control = {callbacks.set_eject_state, callbacks.get_eject_state, callbacks.get_image_index,
                                     callbacks.set_image_index, callbacks.get_num_images, callbacks.replace_image_index,
                                     callbacks.add_image_index, nullptr, nullptr, nullptr};
        }
        return true;
    case RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK:
        if (data)
        {
            current->async_audio.configure(*static_cast<const retro_audio_callback*>(data));
        }
        return true;
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
        current->audio.set_core_minimum_latency(data ? *static_cast<const unsigned*>(data) : 0);
        return true;
    case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
    case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS_2:
        if (!data)
        {
            return false;
        }
        current->serialization_quirks = *static_cast<std::uint64_t*>(data);
        return true;
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
        if (!data)
        {
            return false;
        }
        *static_cast<int*>(data) = current->runahead.state_operation
                                      ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
                                      : RETRO_SAVESTATE_CONTEXT_NORMAL;
        return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
        if (!data)
        {
            return false;
        }
        if (current->runahead.state_operation)
        {
            *static_cast<int*>(data) = RETRO_AV_ENABLE_FAST_SAVESTATES;
        }
        else
        {
            *static_cast<int*>(data) = current->output_enabled ? RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO : 0;
        }
        return true;
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        if (!data)
        {
            return false;
        }
        current->support_no_game = *static_cast<const bool*>(data);
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
    {
        SDL_PixelFormat format;
        switch (*static_cast<retro_pixel_format*>(data))
        {
        case RETRO_PIXEL_FORMAT_0RGB1555:
            format = SDL_PIXELFORMAT_XRGB1555;
            break;
        case RETRO_PIXEL_FORMAT_RGB565:
            format = SDL_PIXELFORMAT_RGB565;
            break;
        case RETRO_PIXEL_FORMAT_XRGB8888:
            format = SDL_PIXELFORMAT_XRGB8888;
            break;
        default:
            return false;
        }
        current->invalidate_preemptive_history |= current->preempting && current->format != format;
        current->format = format;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *static_cast<bool*>(data) = true;
        return true;
    case RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK:
        if (!data)
        {
            return false;
        }
        current->frame_time = *static_cast<const retro_frame_time_callback*>(data);
        current->last_frame_time_ns = 0;
        return true;
    case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
        if (!data)
        {
            return false;
        }
        *static_cast<bool*>(data) = current->fast_forward;
        return true;
    case RETRO_ENVIRONMENT_GET_THROTTLE_STATE:
        if (!data)
        {
            return false;
        }
        *static_cast<retro_throttle_state*>(data) = {
            static_cast<unsigned>(current->fast_forward ? RETRO_THROTTLE_FAST_FORWARD : RETRO_THROTTLE_NONE),
            current->fast_forward ? 0.0f : static_cast<float>(current->frame_rate)};
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *static_cast<const char**>(data) = current->system_dir.c_str();
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *static_cast<const char**>(data) = current->saves.directory.c_str();
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        static_cast<retro_log_callback*>(data)->log = core_log;
        return true;
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
        if (!data)
        {
            return false;
        }
        static_cast<retro_rumble_interface*>(data)->set_rumble_state = core_rumble;
        return true;
    case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
        if (!data || !current->frontend.gyro_available)
        {
            return false;
        }
        *static_cast<retro_sensor_interface*>(data) = {core_set_sensor_state, core_sensor_input};
        return true;
    // RetroArch's private thread-wait callback is used unconditionally by
    // threaded GLideN64 during unload and state operations. Cabinet's audio
    // callback never blocks the emulation thread, so there are no waits to clear.
    case (0x800000 | 3):
        if (!data)
        {
            return false;
        }
        *static_cast<retro_environment_t*>(data) = [](unsigned, void*)
        {
            return true;
        };
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *static_cast<bool*>(data) = current->core_options.take_update();
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        *static_cast<unsigned*>(data) = 2;
        return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        *static_cast<unsigned*>(data) = RETRO_LANGUAGE_ENGLISH;
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
        current->core_options.register_options(static_cast<const retro_core_option_definition*>(data),
                                               current->frontend);
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
    {
        auto* options = static_cast<const retro_core_options_intl*>(data);
        current->core_options.register_options(options ? options->us : nullptr, current->frontend);
        return true;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        current->core_options.register_options(static_cast<const retro_core_options_v2*>(data), current->frontend);
        return false; // Definitions accepted; the menu is flat, without category pages.
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    {
        auto* options = static_cast<const retro_core_options_v2_intl*>(data);
        current->core_options.register_options(options ? options->us : nullptr, current->frontend);
        return false;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
        return data && current->core_options.set_visible(*static_cast<const retro_core_option_display*>(data),
                                                         current->frontend);
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
        current->core_options.update_display =
            data ? static_cast<const retro_core_options_update_display_callback*>(data)->callback : nullptr;
        return true;
    case RETRO_ENVIRONMENT_SET_VARIABLE:
        return !data || current->core_options.set_value(*static_cast<const retro_variable*>(data), current->frontend);
    case RETRO_ENVIRONMENT_SET_VARIABLES:
        current->core_options.register_variables(static_cast<retro_variable*>(data), current->frontend);
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE:
        return current->core_options.get_variable(*static_cast<retro_variable*>(data));
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    {
        current->input.register_controllers(static_cast<const retro_controller_info*>(data),
                                            current->frontend.bindings.system());
        return true;
    }
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        return true;
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        *static_cast<retro_hw_context_type*>(data) =
            current->prefer_vulkan ? RETRO_HW_CONTEXT_VULKAN : RETRO_HW_CONTEXT_OPENGL_CORE;
        return true;
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    {
        const auto& av = *static_cast<const retro_system_av_info*>(data);
        if (!std::isfinite(av.timing.fps) || av.timing.fps <= 0 || !std::isfinite(av.timing.sample_rate) ||
            av.timing.sample_rate < 0 || av.timing.sample_rate > 384000)
        {
            return false;
        }
        try
        {
            current->invalidate_preemptive_history |= current->preempting;
            current->frame_rate = av.timing.fps;
            if (current->hardware && current->hw_ready && !current->rebuilding_video &&
                (current->hw_width != av.geometry.max_width || current->hw_height != av.geometry.max_height))
            {
                auto& s = *current;
                s.rebuilding_video = true;
                s.hardware->make_current();
                if (s.core_options.resolution_key == "ppsspp_internal_resolution")
                {
                    // PPSSPP handles its internal render-target resize itself after
                    // this callback. Preserve its GL objects and emulation thread;
                    // context_destroy/context_reset here can stop/restart that
                    // thread in the middle of its option update.
                    if (s.texture)
                    {
                        SDL_DestroyTexture(s.texture);
                        s.texture = nullptr;
                    }
                    s.hardware->create_framebuffer(av.geometry.max_width, av.geometry.max_height);
                }
                else
                {
                    if (s.hw.context_destroy)
                    {
                        s.hw.context_destroy();
                    }
                    s.hw_ready = false;
                    const auto ui_context = s.hardware->renderer_context();
                    if (s.texture)
                    {
                        SDL_DestroyTexture(s.texture);
                        s.texture = nullptr;
                    }
                    s.hardware.reset();
                    s.hardware = std::make_unique<HardwareVideo>();
                    s.hardware->create_context(s.hw, s.window, ui_context);
                    s.hardware->attach_renderer(s.window, s.renderer, ui_context);
                    s.hardware->create_framebuffer(av.geometry.max_width, av.geometry.max_height);
                    s.hw_width = av.geometry.max_width;
                    s.hw_height = av.geometry.max_height;
                    s.hw_ready = true;
                    s.hw.context_reset();
                }
                s.hw_width = av.geometry.max_width;
                s.hw_height = av.geometry.max_height;
                s.rebuilding_video = false;
            }
            if (av.geometry.aspect_ratio > 0)
            {
                current->aspect = av.geometry.aspect_ratio;
            }
            current->audio.set_sample_rate(av.timing.sample_rate);
            return true;
        }
        catch (const std::exception& error)
        {
            current->rebuilding_video = false;
            current->callback_error = error.what();
            return false;
        }
    }
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    {
        const auto& geometry = *static_cast<retro_game_geometry*>(data);
        if (!geometry.base_width || !geometry.base_height)
        {
            return false;
        }
        const float aspect = (geometry.aspect_ratio > 0) ? geometry.aspect_ratio
                                                         : static_cast<float>(geometry.base_width) / geometry.base_height;
        current->invalidate_preemptive_history |= current->preempting && current->aspect != aspect;
        current->aspect = aspect;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
    {
        if (!data)
        {
            return false;
        }
        auto* n = static_cast<retro_hw_render_context_negotiation_interface*>(data);
        if (n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN)
        {
            return false;
        }
        n->interface_version = 2;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
    {
        if (!data || current->hw_ready)
        {
            return false;
        }
        const auto* n = static_cast<const retro_hw_render_context_negotiation_interface_vulkan*>(data);
        if (n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN || !n->interface_version)
        {
            return false;
        }
        if (!current->vulkan)
        {
            current->vulkan = std::make_unique<VulkanVideo>();
        }
        current->vulkan->negotiate(n);
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
        if (!data || !current->vulkan || current->hw.context_type != RETRO_HW_CONTEXT_VULKAN)
        {
            return false;
        }
        *static_cast<const retro_hw_render_interface**>(data) = current->vulkan->interface();
        return current->vulkan->interface() != nullptr;
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
        if (!data)
        {
            return false;
        }
        auto& callback = *static_cast<retro_hw_render_callback*>(data);
        if ((!HardwareVideo::supports(callback.context_type) && callback.context_type != RETRO_HW_CONTEXT_VULKAN) ||
            !callback.context_reset || current->hw_ready)
        {
            current->hardware_error = "Unsupported hardware context request " + std::to_string(callback.context_type) +
                                      "; Cabinet supports OpenGL, OpenGL ES and Vulkan";
            std::cerr << "Cabinet: " << current->hardware_error << '\n';
            return false;
        }
        if (callback.context_type == RETRO_HW_CONTEXT_VULKAN && !current->vulkan)
        {
            current->vulkan = std::make_unique<VulkanVideo>();
        }
        callback.get_current_framebuffer = hardware_framebuffer;
        callback.get_proc_address = hardware_proc;
        current->hw = callback;
        current->hardware_error.clear();
        return true;
    }
    default:
        return false;
    }
}

using Stage = RunnerDiagnostics::Stage;

template<bool timed>
class StageTimer
{
public:
    StageTimer()
    {
        start();
    }

    void start()
    {
        if constexpr (timed)
        {
            started = SDL_GetTicksNS();
        }
    }

    void finish(RunnerDiagnostics& diagnostics, Stage stage) const
    {
        if constexpr (timed)
        {
            diagnostics.record(stage, SDL_GetTicksNS() - started);
        }
    }

private:
    std::uint64_t started;
};

template<bool timed>
static void video(const void* pixels, unsigned width, unsigned height, std::size_t pitch)
{
    if (!current)
    {
        return;
    }
    const bool hidden = !current->output_enabled || current->runahead.state_operation;
    if (hidden && current->vulkan && current->hw_ready &&
        (pixels == RETRO_HW_FRAME_BUFFER_VALID || !pixels))
    {
        // A hidden Vulkan frame can still hand off commands and semaphores.
        try
        {
            current->vulkan->frame(pixels ? width : 0, pixels ? height : 0, false);
        }
        catch (const std::exception& error)
        {
            current->callback_error = error.what();
        }
        return;
    }
    if (!current->callback_error.empty() || hidden)
    {
        return;
    }
    if (!pixels)
    {
        if (current->vulkan && current->hw_ready)
        {
            try
            {
                current->vulkan->frame(0, 0);
            }
            catch (const std::exception& e)
            {
                current->callback_error = e.what();
            }
        }
        return;
    }
    auto& s = *current;
    struct RestoreCoreContext
    {
        Session& session;
        ~RestoreCoreContext()
        {
            if (!session.hardware)
            {
                return;
            }
            try
            {
                session.hardware->make_current();
            }
            catch (const std::exception& error)
            {
                session.callback_error = error.what();
            }
        }
    };
    SDL_PixelFormat frame_format = s.format;
    const bool hardware_frame = pixels == RETRO_HW_FRAME_BUFFER_VALID;
    if (hardware_frame)
    {
        if ((!s.hardware && !s.vulkan) || !s.hw_ready)
        {
            s.callback_error = "Hardware frame without an initialized context";
            return;
        }
        try
        {
            if (s.vulkan)
            {
                if (s.texture && !s.texture_is_hardware)
                {
                    SDL_DestroyTexture(s.texture);
                }
                s.texture = s.vulkan->frame(width, height);
                if (!s.texture)
                {
                    return; // A core may present before exporting its first image.
                }
                s.texture_is_hardware = true;
                s.width = width;
                s.height = height;
                s.frames += s.output_enabled;
                return;
            }
            s.hardware->validate_frame(width, height);
            if (s.runahead_active)
            {
                s.hardware->snapshot_frame(width, height);
            }
            if (!s.texture || !s.texture_is_hardware || s.texture_is_snapshot != s.runahead_active)
            {
                RestoreCoreContext restore{s};
                s.hardware->begin_presentation();
                if (s.texture)
                {
                    SDL_DestroyTexture(s.texture);
                }
                s.texture = s.hardware->wrap_texture(s.runahead_active);
                s.texture_is_snapshot = s.runahead_active;
            }
            s.texture_is_hardware = true;
            s.width = width;
            s.height = height;
            s.frames += s.output_enabled;
        }
        catch (const std::exception& error)
        {
            s.callback_error = error.what();
        }
        return;
    }
    RestoreCoreContext restore{s};
    constexpr auto max_dimension = static_cast<unsigned>(std::numeric_limits<int>::max());
    if (!width || !height || width > max_dimension || height > max_dimension || pitch > max_dimension)
    {
        s.callback_error = "Invalid video frame from core";
        return;
    }
    SDL_PixelFormat upload_format = (frame_format == SDL_PIXELFORMAT_XRGB1555) ? s.xrgb1555_upload_format : frame_format;
#ifdef CABINET_ARMADA_DRM
    const bool bottom_needs_bgra = s.dual_screen && s.leased_bottom && s.leased_bottom->native_vulkan() &&
                                  frame_format != SDL_PIXELFORMAT_RGBA32 && frame_format != SDL_PIXELFORMAT_BGRA32;
#else
    constexpr bool bottom_needs_bgra = false;
#endif
    const bool convert_to_bgra = s.vulkan_bgra_upload &&
                                 ((frame_format == SDL_PIXELFORMAT_RGB565 && (!s.native_rgb565 || bottom_needs_bgra)) ||
                                  frame_format == SDL_PIXELFORMAT_XRGB8888 || frame_format == SDL_PIXELFORMAT_XRGB1555);
    if (convert_to_bgra || bottom_needs_bgra)
    {
        upload_format = SDL_PIXELFORMAT_BGRA32;
    }
    const bool expand_1555 = frame_format == SDL_PIXELFORMAT_XRGB1555 && upload_format != frame_format &&
                             upload_format == s.xrgb1555_upload_format;
    if ((expand_1555 || frame_format == SDL_PIXELFORMAT_RGB565) && pitch / sizeof(std::uint16_t) < width)
    {
        s.callback_error = "Invalid video frame pitch from core";
        return;
    }
    if (!s.texture || s.texture_is_hardware || s.width != width || s.height != height ||
        s.texture_format != upload_format)
    {
        if (s.texture && !(s.vulkan && s.texture_is_hardware))
        {
            SDL_DestroyTexture(s.texture);
        }
        s.texture = SDL_CreateTexture(s.renderer, upload_format, SDL_TEXTUREACCESS_STREAMING, static_cast<int>(width),
                                      static_cast<int>(height));
        if (!s.texture)
        {
            s.callback_error = SDL_GetError();
            return;
        }
        SDL_SetTextureScaleMode(s.texture, SDL_SCALEMODE_NEAREST);
        s.texture_is_hardware = false;
        s.width = width;
        s.height = height;
        s.texture_format = upload_format;
        SDL_SetTextureBlendMode(s.texture, SDL_BLENDMODE_NONE);
    }
    StageTimer<timed> upload;
    bool uploaded = false;
    if (convert_to_bgra)
    {
        // Avoid the synchronous upload on Vulkan's texture unlock. Convert
        // XRGB8888 too, so shaders and readback still see opaque pixels.
        const int upload_pitch = software_upload::convert_to_bgra(frame_format, width, height, pixels,
                                                                  static_cast<int>(pitch), s.software_upload_pixels);
        upload.finish(s.diagnostics, Stage::Convert);
        upload.start();
        uploaded = upload_pitch && SDL_UpdateTexture(s.texture, nullptr, s.software_upload_pixels.data(), upload_pitch);
    }
    else if (upload_format == frame_format ||
             (frame_format == SDL_PIXELFORMAT_BGRX32 && upload_format == SDL_PIXELFORMAT_BGRA32))
    {
        uploaded = SDL_UpdateTexture(s.texture, nullptr, pixels, static_cast<int>(pitch));
    }
    else
    {
        void* target = nullptr;
        int target_pitch = 0;
        if (SDL_LockTexture(s.texture, nullptr, &target, &target_pitch))
        {
            upload.finish(s.diagnostics, Stage::Lock);
            upload.start();
            if (expand_1555)
            {
                software_upload::convert_xrgb1555(upload_format, width, height, pixels, pitch, target, target_pitch);
                uploaded = true;
            }
            else
            {
                uploaded = SDL_ConvertPixels(width, height, frame_format, pixels, static_cast<int>(pitch),
                                             upload_format, target, target_pitch);
            }
            upload.finish(s.diagnostics, Stage::Convert);
            upload.start();
            SDL_UnlockTexture(s.texture);
        }
    }
    upload.finish(s.diagnostics, Stage::Upload);
    if (!uploaded)
    {
        s.callback_error = SDL_GetError();
        return;
    }
    if (s.secondary)
    {
        try
        {
            s.secondary->upload(pixels, width, height, static_cast<int>(pitch), frame_format);
        }
        catch (const std::exception& error)
        {
            s.callback_error = error.what();
            return;
        }
    }
    if (s.output_enabled)
    {
        ++s.frames;
    }
}

static void timed_video(const void* pixels, unsigned width, unsigned height, std::size_t pitch)
{
    StageTimer<true> callback;
    video<true>(pixels, width, height, pitch);
    if (current)
    {
        callback.finish(current->diagnostics, Stage::Video);
    }
}

static std::size_t audio_batch(const std::int16_t* samples, std::size_t frames)
{
    std::lock_guard lock(runner_session::current_mutex);
    if (!current || !current->output_enabled || current->runahead.state_operation)
    {
        return frames;
    }
    try
    {
        return current->audio.submit(samples, frames, current->fast_forward);
    }
    catch (const std::exception& error)
    {
        current->callback_error = error.what();
        return 0;
    }
}
static void set_fast_forward(Session& s, bool enabled)
{
    if (s.fast_forward == enabled)
    {
        return;
    }
    s.async_audio.set_enabled(false);
    s.fast_forward = enabled;
    s.last_frame_time_ns = 0;
    s.audio.reset(true);
    s.audio.set_frequency_ratio(1);
}
static void audio_sample(std::int16_t left, std::int16_t right)
{
    std::lock_guard lock(runner_session::current_mutex);
    if (!current || !current->output_enabled || current->runahead.state_operation)
    {
        return;
    }
    try
    {
        current->audio.submit_sample(left, right, current->fast_forward);
    }
    catch (const std::exception& error)
    {
        current->callback_error = error.what();
    }
}
static void input_poll()
{
    if (!current || current->speculative || current->runahead.state_operation || current->preempting)
    {
        return;
    }
    const auto& snapshot = current->frontend.input();
    auto core_input = snapshot;
    if (current->picodrive_input)
    {
        // Keep saved Sega bindings keyed to the same buttons while adapting PicoDrive's RetroPad layout.
        auto remap = [&](unsigned target, unsigned source)
        {
            core_input.buttons[target] = snapshot.buttons[source];
            core_input.pressure[target] = snapshot.pressure[source];
        };
        remap(RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A);
        remap(RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_R);
        if (current->frontend.bindings.system() == "md")
        {
            remap(RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_B);
            remap(RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_Y);
            remap(RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_L);
        }
    }
    current->input.begin_poll(core_input);
    current->pointer_sampled = false;
    current->input.update_screen_swap(current->core_options.values);
}

// Sample only when the core requests pointer input. Descriptor lists are
// optional, so actual queries also cover standalone and dynamically configured cores.
static void sample_pointer()
{
    current->pointer_sampled = true;
#ifdef CABINET_ARMADA_DRM
    if (current->dual_screen && current->leased_bottom)
    {
        const auto pointer = current->leased_bottom->pointer();
        const auto view = dual_screen::window_view(current->frontend.bindings.system(), 1,
                                                   current->leased_bottom->width(), current->leased_bottom->height());
        current->input.update_pointer(current->input_context(), pointer.x, pointer.y, pointer.down, current->focused(),
                                      GamePresentation::screen_viewport(current->presentation_image(), view),
                                      &view.source);
        return;
    }
#endif
    auto* pointer_window = current->secondary ? current->secondary->window : current->window;
    auto* pointer_renderer = current->secondary ? current->secondary->renderer : current->renderer;
    if (pointer_window)
    {
        float x = 0, y = 0;
        const auto buttons = SDL_GetMouseState(&x, &y);
        int w = 0, h = 0;
        if (SDL_GetWindowSize(pointer_window, &w, &h) && w > 0 && h > 0)
        {
            int output_w = w, output_h = h;
            if (pointer_renderer)
            {
                SDL_GetRenderOutputSize(pointer_renderer, &output_w, &output_h);
            }
            if (output_w <= 0 || output_h <= 0)
            {
                output_w = w;
                output_h = h;
            }
            auto viewport =
                GamePresentation::viewport(output_w, output_h, current->aspect, current->frontend.aspect_mode,
                                           current->width, current->height, current->frontend.scaling);
            SDL_FRect touch_source{};
            if (current->dual_screen)
            {
                const auto bottom =
                    dual_screen::window_view(current->frontend.bindings.system(), 1, output_w, output_h);
                viewport = GamePresentation::screen_viewport(current->presentation_image(), bottom);
                touch_source = bottom.source;
            }
            viewport.x *= float(w) / output_w;
            viewport.w *= float(w) / output_w;
            viewport.y *= float(h) / output_h;
            viewport.h *= float(h) / output_h;
            current->input.update_pointer(current->input_context(), x, y, (buttons & SDL_BUTTON_LMASK) != 0,
                                          (SDL_GetWindowFlags(pointer_window) & SDL_WINDOW_INPUT_FOCUS) != 0 &&
                                              (current->input.pointer().drag || SDL_GetMouseFocus() == pointer_window),
                                          viewport, current->dual_screen ? &touch_source : nullptr);
        }
    }
}

static std::int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (!current)
    {
        return 0;
    }
    if ((current->speculative && !current->preempting) || current->runahead.state_operation)
    {
        return current->runahead_input.get(port, device, index, id);
    }
    if (device == RETRO_DEVICE_POINTER && port == 0 && index == 0 && !current->pointer_sampled)
    {
        sample_pointer();
    }
    auto value = current->input.state(port, device, index, id);
    // The core must keep its canonical composite while Cabinet places its views.
    if (current->dual_screen && port == 0 && device == RETRO_DEVICE_JOYPAD && index == 0)
    {
        const unsigned swap =
            current->frontend.bindings.system() == "nds" ? RETRO_DEVICE_ID_JOYPAD_R3 : RETRO_DEVICE_ID_JOYPAD_L3;
        if (id == swap)
        {
            return 0;
        }
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
        {
            value = static_cast<std::int16_t>(static_cast<std::uint16_t>(value) & ~(1u << swap));
        }
    }
    if (current->runahead_active)
    {
        current->runahead_input.set(port, device, index, id, value);
    }
    return value;
}

static void save_state(Session& s)
{
    s.async_audio.set_enabled(false);
    if (s.vulkan)
    {
        s.vulkan->idle();
    }
    s.finish_autosave();
    s.saves.save_state(s.save_core());
    s.frontend.has_save = true;
}

static void load_state(Session& s, const fs::path& source = {})
{
    s.runahead.clear_history();
    s.async_audio.set_enabled(false);
    if (s.vulkan)
    {
        s.vulkan->idle();
    }
    s.finish_autosave();
    try
    {
        s.saves.load_state(s.save_core(), source);
    }
    catch (const StateRecoveryError&)
    {
        s.saves.battery_ready = false;
        s.frontend.open_menu();
        throw;
    }
}

static unsigned disc_count(const retro_disk_control_ext_callback& disk)
{
    return (disk.get_num_images && disk.get_image_index && disk.set_image_index &&
            disk.get_eject_state && disk.set_eject_state) ? disk.get_num_images() : 0;
}

static void refresh_discs(Session& session)
{
    const auto& disk = session.disk_control;
    const auto count = disc_count(disk);
    std::vector<std::string> labels;
    std::optional<unsigned> inserted;
    if (count > 1)
    {
        for (unsigned index = 0; index < count; ++index)
        {
            auto label = "Disc " + std::to_string(index + 1);
            std::array<char, 1024> name{};
            if (disk.get_image_label && disk.get_image_label(index, name.data(), name.size() - 1) && name.front())
            {
                label += " - " + fs::path(name.data()).filename().string();
            }
            labels.push_back(std::move(label));
        }
        const auto index = disk.get_image_index();
        if (!disk.get_eject_state() && index < count)
        {
            inserted = index;
        }
    }
    session.frontend.set_discs(std::move(labels), inserted);
}

static void restore_disc(const retro_disk_control_ext_callback& disk, unsigned index)
{
    if (disk.get_image_index() != index)
    {
        if (!disk.get_eject_state() && !disk.set_eject_state(true))
        {
            return;
        }
        if (!disk.set_image_index(index))
        {
            return;
        }
    }
    if (disk.get_eject_state())
    {
        disk.set_eject_state(false);
    }
}

static void start_disc_swap(Session& session)
{
    const auto index = session.frontend.requested_disc;
    const auto& disk = session.disk_control;
    if (session.disc_swap)
    {
        throw std::runtime_error("A disc change is already in progress");
    }
    const auto count = disc_count(disk);
    if (count < 2 || index >= count)
    {
        throw std::runtime_error("The selected disc is unavailable");
    }
    const bool ejected = disk.get_eject_state();
    const auto previous = disk.get_image_index();
    if (!ejected && previous == index)
    {
        return;
    }
    if (session.hardware)
    {
        session.hardware->make_current();
    }
    if (!ejected && !disk.set_eject_state(true))
    {
        throw std::runtime_error("Could not open the disc tray");
    }
    if (!disk.set_image_index(index))
    {
        if (!ejected && previous < count)
        {
            restore_disc(disk, previous);
        }
        throw std::runtime_error("Could not select disc " + std::to_string(index + 1));
    }
    // Keep the tray open across emulated frames for games that poll it on a timer.
    constexpr unsigned tray_open_frames = 100;
    const auto previous_disc = (!ejected && previous < count) ? std::optional{previous} : std::nullopt;
    session.disc_swap = Session::DiscSwap{tray_open_frames, previous_disc};
    session.frontend.resume_with_message("Changing to disc " + std::to_string(index + 1));
}

static void finish_disc_swap(Session& session)
{
    const auto previous = session.disc_swap->previous_disc;
    session.disc_swap.reset();
    const auto& disk = session.disk_control;
    if (const auto count = disc_count(disk); count > 0)
    {
        if (const auto index = disk.get_image_index(); index < count && disk.set_eject_state(false))
        {
            session.frontend.notify("Disc " + std::to_string(index + 1) + " inserted");
            return;
        }
        if (previous && *previous < count)
        {
            restore_disc(disk, *previous);
        }
    }
    session.frontend.notify("Could not insert the selected disc");
}

// Successful state operations resume play; restarts rebuild the session below.
static bool execute_action(Session& session, Action action)
{
    if (action == Action::Quit)
    {
        return false;
    }
    if (session.hardware && (action == Action::Save || action == Action::Load))
    {
        session.hardware->make_current();
    }
    if (action == Action::Save)
    {
        save_state(session);
        session.frontend.resume_with_message("State saved");
    }
    else if (action == Action::Load)
    {
        session.frontend.stop_rumble();
        load_state(session);
        session.frontend.resume_with_message("State loaded");
    }
    else if (action == Action::SwapDisc)
    {
        start_disc_swap(session);
    }
    return true;
}

static void run_core_frame(Session& session, bool core_has_run)
{
    const bool compatible = session.frontend.runahead_option_key.empty() &&
                            session.frontend.runahead_available &&
                            (session.force_runahead || !(session.serialization_quirks & RETRO_SERIALIZATION_QUIRK_INCOMPLETE));
    const bool preemptive = session.frontend.preemptive && session.frontend.preemptive_available;
    const unsigned ahead = (compatible && !session.fast_forward && core_has_run && !session.disc_swap &&
                            (!session.frontend.preemptive || (preemptive && !session.async_audio.registered())))
                               ? session.frontend.runahead_frames : 0;
    session.runahead_active = ahead && !preemptive;
    if (!ahead || !preemptive)
    {
        session.notify_frame_time(SDL_GetTicksNS());
    }
    if (ahead && session.async_audio.registered())
    {
        session.async_audio.set_enabled(false);
    }
    session.runahead_input.next_frame();
    struct RestoreExecution
    {
        Session& session;
        SDL_PixelFormat retained_format;
        ~RestoreExecution()
        {
            session.format = retained_format;
            session.speculative = false;
            session.output_enabled = true;
            session.runahead_active = false;
            session.preempting = false;
        }
    } restore_execution{session, session.format};
    try
    {
        const bool variable_size = session.serialization_quirks & RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE;
        const auto execute = [&](bool output, bool speculative)
        {
            session.output_enabled = output;
            session.speculative = speculative;
            if (speculative && session.hw.context_type == RETRO_HW_CONTEXT_VULKAN)
            {
                session.vulkan->begin_frame();
            }
            if (!speculative && session.preempting)
            {
                session.notify_frame_time(SDL_GetTicksNS());
            }
            else if (speculative && session.frame_time.callback)
            {
                const auto duration = static_cast<retro_usec_t>(std::llround(1000000.0 / session.frame_rate));
                session.frame_time.callback(session.frame_time.reference > 0 ? session.frame_time.reference : duration);
            }
            session.audio.collect_samples([&] { session.runahead.run_core(session.core.api.run, output, speculative); });
            if (!speculative || session.preempting)
            {
                restore_execution.retained_format = session.format;
            }
        };
        if (ahead && preemptive)
        {
            const auto& input = session.frontend.input();
            const bool options_changed = session.core_options.changed;
            if (options_changed)
            {
                session.runahead.clear_history();
            }
            input_poll();
            session.preempting = true;
            session.invalidate_preemptive_history = false;
            if (session.preemptive_pointer)
            {
                sample_pointer();
            }
            const bool input_changed = input != session.previous_preemptive_input ||
                                       session.input.pointer() != session.previous_preemptive_pointer;
            session.runahead.preempt(session.save_core(), ahead, variable_size, input_changed, execute);
            session.previous_preemptive_input = input;
            session.previous_preemptive_pointer = session.input.pointer();
            session.preemptive_pointer |= session.pointer_sampled;
            if (options_changed || session.invalidate_preemptive_history)
            {
                session.runahead.clear_history();
            }
        }
        else
        {
            session.runahead.run(session.save_core(), ahead, variable_size, execute);
        }
    }
    catch (const StateRecoveryError& error)
    {
        session.runahead.report_timing(true);
        // Never persist speculative battery RAM after a failed rollback.
        session.saves.battery_ready = false;
        session.frontend.open_menu();
        session.frontend.notify(error.what());
        std::cerr << "Cabinet: " << error.what() << '\n';
        return;
    }
    catch (...)
    {
        if (session.preempting && session.speculative)
        {
            session.saves.battery_ready = false;
        }
        throw;
    }
    if (!session.runahead.error.empty())
    {
        session.frontend.notify(session.runahead.error);
        std::cerr << "Cabinet: " << session.runahead.error << '\n';
        session.frontend.failed_runahead_preference =
            std::pair{session.frontend.runahead_frames, session.frontend.preemptive};
        session.frontend.runahead_frames = 0;
        session.frontend.preemptive = false;
        session.runahead.error.clear();
    }
}

static void validate_rom_extension(const fs::path& rom, const char* valid_extensions)
{
    if (!valid_extensions || !*valid_extensions)
    {
        return;
    }
    auto extension = rom.extension().string();
    extension.erase(0, 1);
    for (const auto token : std::string_view(valid_extensions) | std::views::split('|'))
    {
        const std::string_view supported(token.begin(), token.end());
        if (!supported.empty() && extension.size() == supported.size() &&
            SDL_strncasecmp(extension.c_str(), supported.data(), supported.size()) == 0)
        {
            return;
        }
    }
    throw std::runtime_error("Unsupported ROM extension for the selected core: " + rom.string() +
                             " (supported extensions: " + valid_extensions + ")");
}

template<bool timed>
static int run_game_session(const RunnerOptions& inherited, const RunnerOptions& base,
                            std::optional<RunnerOptions>& restart, const std::atomic<bool>& termination_requested)
{
    RunnerOptions options = inherited;
    const bool contentless = options.rom.empty();
    const std::string rom_path = contentless ? "" : fs::absolute(options.rom).string();
    const std::string core_path = fs::absolute(options.core).string();
    const std::string screenshot = options.screenshot;
    const unsigned frame_limit = options.frames;
    bool start_paused = options.paused;
    if (!contentless && !fs::is_regular_file(rom_path))
    {
        throw std::runtime_error("ROM file not found: " + rom_path);
    }
    if (!contentless && !fs::file_size(rom_path))
    {
        throw std::runtime_error("ROM is empty");
    }
    std::vector<char> content;

    if (!fs::is_regular_file(core_path))
    {
        throw std::runtime_error("Core file not found: " + core_path);
    }
    if (!options.load_state.empty() && !fs::is_regular_file(options.load_state))
    {
        throw std::runtime_error("Startup state file not found: " + options.load_state);
    }
    const auto input_system = options.system.empty() ? infer_system(rom_path, core_path) : options.system;
    const bool dual_screen = options.dual_screen && (input_system == "nds" || input_system == "3ds");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef CABINET_ARMADA_DRM
    const bool armada_video = dual_screen && ArmadaDrm::configure_video();
#else
    const bool armada_video = false;
#endif
    check(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | (options.no_audio ? 0 : SDL_INIT_AUDIO)));
    Session session(timed);
    session.multi_disc = options.multi_disc;
    session.fast_forward = session.frontend.fast_forward = options.fast_forward;
    session.core_log_level = options.core_log_level;
    {
        std::lock_guard lock(runner_session::current_mutex);
        current = &session;
    }
    const auto data_dir = application_data(options.data_dir);
    session.system_dir = (options.system_dir.empty() ? data_dir / "system" : fs::absolute(options.system_dir)).string();
    session.saves.directory = (options.save_dir.empty() ? data_dir / "saves" : fs::absolute(options.save_dir)).string();
    session.saves.open_core_binary(core_path);
    session.core.open(core_path.c_str());
    session.saves.verify_core_binary();
    retro_system_info info{};
    session.core.api.get_system_info(&info);
#if defined(__linux__) && defined(__x86_64__)
    if (info.library_name && std::string_view(info.library_name) == "hakuX-lr" && access("/dev/kvm", R_OK | W_OK) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "hakuX-lr requires read/write access to /dev/kvm");
    }
#endif
    if (!contentless)
    {
        validate_rom_extension(rom_path, info.valid_extensions);
    }
    session.force_runahead = options.force_runahead;
    session.frontend.runahead_available = options.force_runahead || deterministic_core(core_path);
    if (!contentless && !info.need_fullpath)
    {
        content = read_content(rom_path);
    }
    session.dual_screen = dual_screen;
    const auto files = prepare_game_files(session.saves, options, data_dir, input_system, core_path, rom_path, info, content);
    const auto& game_config_dir = files.game_config_dir;
    apply_session_settings(session, options, game_config_dir, input_system, info.library_name);
    session.core.api.set_environment(environment);
    session.core.api.set_video_refresh(timed ? timed_video : video<false>);
    session.core.api.set_audio_sample(audio_sample);
    session.core.api.set_audio_sample_batch(audio_batch);
    session.core.api.set_input_poll(input_poll);
    session.core.api.set_input_state(input_state);
    session.core.initialize();
    if (contentless && !session.support_no_game)
    {
        throw std::runtime_error("Core does not support running without content. Supply --rom PATH.");
    }
    const auto state_dir = options.state_dir.empty() ? data_dir / "states" : fs::absolute(options.state_dir);
    const auto state_directory = state_dir / files.storage_system / files.save_name;
    if (options.state_file.empty())
    {
        session.saves.set_state_directory(state_directory);
        session.frontend.find_state_slot = [&session] { return session.saves.has_state(); };
    }
    else
    {
        session.saves.state_path = fs::absolute(options.state_file);
    }
    retro_game_info game{rom_path.c_str(), info.need_fullpath ? nullptr : content.data(),
                         info.need_fullpath ? 0 : content.size(), nullptr};
    if (!session.core.load_game(contentless ? nullptr : &game))
    {
        throw std::runtime_error(
            session.callback_error.empty()
                ? (session.hardware_error.empty()
                       ? (contentless ? "Core could not start without content."
                                      : "Core could not load this ROM. Check the selected core and required firmware.")
                       : session.hardware_error)
                : session.callback_error);
    }
    if (session.dual_screen)
    {
        const auto layout_key = input_system == "nds" ? "melonds_screen_layout1" : "citra_layout_option";
        if (!session.core_options.defaults.contains(layout_key))
        {
            throw std::runtime_error("--dual-screen requires melonDS DS or Azahar.");
        }
    }
    session.core_options.boot_values = session.core_options.values;
    // serialize_size is not a passive capability query: some cores pause their
    // emulation thread or serialize internal state. Only call it when saving.
    session.frontend.can_save = true;
    if (input_system == "wii")
    {
        session.input.connect_wii_controller(session.frontend.wii_controller,
                                             session.core.api.set_controller_port_device);
    }
    else
    {
        session.core.api.set_controller_port_device(0, session.input.device());
    }
    // Flycast reads expansion-slot options only in its post-load update.
    // Notify it after selecting the controller so the default VMU is attached.
    if (session.core_options.resolution_key == "reicast_internal_resolution" ||
        session.core_options.resolution_key == "flycast_internal_resolution")
    {
        session.core_options.changed = true;
    }
    // Library saves use the persistent readable name; standalone saves retain the core filename.
    const auto battery_name = options.save_name.empty() ? files.core_name : files.save_name;
    session.saves.battery_path = files.save_directory / battery_name;
    session.saves.battery(session.save_core(), true);
    if (!options.state_file.empty())
    {
        session.frontend.has_save = fs::exists(session.saves.state_path);
    }
    if (!session.callback_error.empty())
    {
        throw std::runtime_error(session.callback_error);
    }
    // PPSSPP can initialize graphics while reporting AV information. Make the
    // negotiated context current first; its framebuffer dimensions arrive below.
    if (session.hw.context_type != RETRO_HW_CONTEXT_NONE && session.hw.context_type != RETRO_HW_CONTEXT_VULKAN)
    {
        session.hardware = std::make_unique<HardwareVideo>();
        session.hardware->create_context(session.hw);
    }
    retro_system_av_info av{};
    session.core.api.get_system_av_info(&av);
    if (!std::isfinite(av.timing.fps) || av.timing.fps <= 0 || !std::isfinite(av.timing.sample_rate) ||
        av.timing.sample_rate < 0 || av.timing.sample_rate > 384000)
    {
        throw std::runtime_error("Core returned invalid audio/video timing");
    }
    if (av.geometry.aspect_ratio > 0)
    {
        session.aspect = av.geometry.aspect_ratio;
    }
    session.frontend.game_title = options.title.empty() ? files.default_title : options.title;
    const auto& title = session.frontend.game_title;
    if (session.hw.context_type != RETRO_HW_CONTEXT_VULKAN)
    {
        session.vulkan.reset();
    }
#ifdef CABINET_ARMADA_DRM
    const auto* requested_renderer = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
    // Supply the instance for an explicit Vulkan renderer so it can lease the display.
    if (armada_video && session.hw.context_type == RETRO_HW_CONTEXT_NONE &&
        requested_renderer && std::string_view(requested_renderer) == "vulkan")
    {
        session.vulkan = std::make_unique<VulkanVideo>();
    }
#endif
    if (options.hdr && session.hw.context_type == RETRO_HW_CONTEXT_NONE && !session.vulkan)
    {
        session.vulkan = std::make_unique<VulkanVideo>();
    }
    if (options.hdr && session.hardware)
    {
        SDL_Log("HDR: OpenGL core presentation uses SDR");
    }
    session.window = SDL_CreateWindow(title.c_str(), options.width, options.height,
                                      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                          (session.vulkan ? SDL_WINDOW_VULKAN : 0) |
                                          (options.fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
    check(session.window != nullptr);
    SDL_SetWindowMinimumSize(session.window, 480, 420);
    if (session.vulkan && (std::string_view(info.library_name) == "dolphin-emu" ||
                           std::string_view(info.library_name) == "hakuX-lr"))
    {
        // These cores export images with VK_IMAGE_USAGE_TRANSFER_SRC_BIT.
        session.vulkan->enable_snapshot_transfer();
    }
#ifdef CABINET_ARMADA_DRM
    // Leased displays need the Vulkan instance setup above rather than SDL's default device.
    if (!armada_video && session.hw.context_type == RETRO_HW_CONTEXT_NONE && !session.vulkan &&
        (!requested_renderer || !*requested_renderer))
    {
        session.renderer = SDL_CreateRenderer(session.window, "vulkan");
    }
#endif
    if (!session.renderer)
    {
        session.renderer = session.vulkan ? session.vulkan->create_renderer(session.window, options.fullscreen, armada_video, options.hdr)
                           : session.hardware ? session.hardware->create_renderer(session.window)
                                              : SDL_CreateRenderer(session.window, nullptr);
    }
    check(session.renderer != nullptr);
    const auto* renderer_name = SDL_GetRendererName(session.renderer);
    session.vulkan_bgra_upload = renderer_name && std::string_view(renderer_name) == "vulkan";
    const auto* formats = static_cast<const SDL_PixelFormat*>(
        SDL_GetPointerProperty(SDL_GetRendererProperties(session.renderer), SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER,
                               nullptr));
    session.xrgb1555_upload_format = software_upload::xrgb1555_format(formats);
    if (session.vulkan_bgra_upload && formats)
    {
        for (auto* format = formats; *format != SDL_PIXELFORMAT_UNKNOWN; ++format)
        {
            if (*format == SDL_PIXELFORMAT_RGB565)
            {
                session.native_rgb565 = true;
                break;
            }
        }
    }
    session.frontend.shaders_supported = ShaderChain::supported(session.renderer);
    if (!session.frontend.shaders_supported)
    {
        const bool active = session.frontend.shaders.active();
        for (auto& shader : session.frontend.shaders.effects)
        {
            shader.enabled = false;
        }
        if (active)
        {
            session.frontend.notify("Shaders disabled: this renderer does not support effects");
        }
    }
    RunnerPacing pacing(session.window, session.renderer, options.timing_stats);
    pacing.initialize_presenter(session.frontend.vsync, session.fast_forward);
    SDL_SetRenderDrawColor(session.renderer, 0, 0, 0, 255);
    if (session.vulkan)
    {
        // Fullscreen sizing and VSync can replace the bootstrap swapchain.
        // Give the final surface an opaque black frame before core graphics
        // initialization, and finish the clear before sharing the GPU queue.
        check(SDL_RenderClear(session.renderer));
        check(SDL_RenderPresent(session.renderer));
        session.vulkan->idle();
    }
    if (session.hw.context_type != RETRO_HW_CONTEXT_NONE)
    {
        if (session.hardware)
        {
            session.hardware->create_framebuffer(av.geometry.max_width, av.geometry.max_height);
        }
        session.hw_width = av.geometry.max_width;
        session.hw_height = av.geometry.max_height;
        session.hw_ready = true;
        session.hw.context_reset();
    }
    session.audio.set_sample_rate(av.timing.sample_rate);
    session.audio.set_queue_latency(options.audio_latency_ms);
    if (!options.no_audio && av.timing.sample_rate > 0)
    {
        if (session.audio.open(static_cast<unsigned>(std::lround(av.timing.sample_rate)), options.volume))
        {
            if (options.timing_stats)
            {
                SDL_AudioSpec device_spec{};
                int device_frames = 0;
                if (session.audio.device_format(device_spec, device_frames))
                {
                    std::cout << "[timing] audio_device_hz=" << device_spec.freq
                              << " audio_device_frames=" << device_frames
                              << " device_period_ms=" << (1000.0 * device_frames / device_spec.freq) << '\n';
                }
            }
        }
        else
        {
            std::cerr << "Audio unavailable: " << SDL_GetError() << '\n';
        }
    }
    if (session.dual_screen)
    {
#ifdef CABINET_ARMADA_DRM
        // Keep every Armada probe behind the explicit mode flag. Ordinary
        // launches never inspect the OS, connect to Wayland, or open evdev here.
        {
            std::unique_lock<VulkanVideo> lock;
            if (session.vulkan)
            {
                lock = std::unique_lock<VulkanVideo>(*session.vulkan);
            }
            session.leased_bottom = ArmadaDrm::try_create(session.renderer, options.hdr);
        }
        if (!session.leased_bottom)
#endif
        {
            session.secondary = std::make_unique<SecondaryWindow>();
            session.secondary->create(session.window, session.renderer, session.hardware.get(), session.vulkan.get(),
                                      title, options.width, options.width * 3 / 4);
        }
    }
    TextRenderer ui_text(session.renderer);

    std::cout << "Loaded " << info.library_name << ": " << av.geometry.base_width << 'x' << av.geometry.base_height
              << " at " << av.timing.fps << " fps\n"
              << std::flush;
    if (options.timing_stats)
    {
        std::cout << "[timing] video_api="
                  << (session.vulkan     ? "Vulkan"
                      : session.hardware ? "OpenGL"
                                         : "software")
                  << " renderer=" << (renderer_name ? renderer_name : "unknown") << '\n';
    }
    bool running = true;
    bool force_redraw = true;
    unsigned presented_frame = 0;
    float presented_aspect = session.aspect;
    bool secondary_dirty = session.secondary != nullptr, secondary_dimmed = false;
    int secondary_scaling = -1, secondary_aspect = -1;
    shaders::Stack secondary_shaders;
    unsigned secondary_frame = 0;
    std::optional<SDL_Event> pending_event;
    bool requested_fullscreen = options.fullscreen;
    unsigned ticks = 0;
    std::uint64_t next_battery_save = SDL_GetTicks() + 10000;
    std::uint64_t next_playtime_save = SDL_GetTicks() + 15000;
    bool was_paused = false;
    bool focus_pause_ready = false;
    bool core_has_run = false;
    bool cursor_hidden = false;
    auto cursor_mode = session.frontend.cursor_mode;
    std::uint64_t cursor_visible_until = SDL_GetTicks() + 5000;
    bool menu_hint_pending = options.show_menu_hint && !options.home_shortcut && !options.stick_shortcut;
    bool load_pending = !options.load_state.empty();
    if (!session.force_runahead && session.frontend.runahead_option_key.empty() &&
        (session.serialization_quirks & RETRO_SERIALIZATION_QUIRK_INCOMPLETE))
    {
        session.frontend.runahead_available = false;
    }
    session.frontend.preemptive_available = session.frontend.runahead_available &&
                                           session.frontend.runahead_option_key.empty() &&
                                           !session.hardware && !session.vulkan && !session.async_audio.registered();
    if (options.runahead_frames && (options.explicit_flags.contains("--runahead-type") ||
                                    options.explicit_flags.contains("--runahead-frames")))
    {
        if (options.preemptive && !session.frontend.preemptive_available)
        {
            throw std::runtime_error("Preemptive Frames requires an eligible software core with frame audio. "
                                     "--force-runahead bypasses the core list and incomplete-state check.");
        }
        if (!options.preemptive &&
            (!session.frontend.runahead_available || !session.frontend.runahead_option_key.empty()))
        {
            throw std::runtime_error("Single-instance run-ahead requires an eligible core with frontend run-ahead. "
                                     "--force-runahead bypasses the core list and incomplete-state check.");
        }
    }
    session.frame_rate = av.timing.fps;
    auto& diagnostics = session.diagnostics;
    if constexpr (timed)
    {
        diagnostics.reset_workload();
    }
    if (options.runahead_stats)
    {
        session.runahead.enable_timing();
    }
    pacing.update({session.frame_rate, session.frontend.vsync, session.frontend.vrr, session.fast_forward,
                   static_cast<bool>(session.audio), session.async_audio.registered()});
    // Establish the startup controller state silently. SDL also queues ADDED
    // events for existing devices; discover() then treats those as unchanged.
    session.frontend.discover();
    const auto config = application_config(options.data_dir);
    auto initial_global = settings_snapshot(session);
    auto initial_profile = initial_global;
    while (running && (!frame_limit || ticks < frame_limit) && !termination_requested.load(std::memory_order_relaxed))
    {
#ifdef CABINET_ARMADA_DRM
        if (session.dual_screen && session.leased_bottom)
        {
            session.leased_bottom->pump();
        }
#endif
        StageTimer<timed> stage;
        SDL_Event event;
        while (pending_event || SDL_PollEvent(&event))
        {
            if (pending_event)
            {
                event = *pending_event;
                pending_event.reset();
            }
            if ((event.type == SDL_EVENT_AUDIO_DEVICE_ADDED || event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED ||
                 event.type == SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED) && !event.adevice.recording)
            {
                session.audio.refresh_device_period();
            }
            // Hardware cores can emit video during context_reset, before the
            // first run. Arm focus pausing only after presenting while focused,
            // and ignore queued losses superseded by a subsequent focus gain.
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST && (!focus_pause_ready || session.focused()))
            {
                continue;
            }
            const auto* event_window = SDL_GetWindowFromEvent(&event);
            const bool bottom_event = session.secondary && event_window == session.secondary->window;
            if (event_window && event_window != session.window && !bottom_event)
            {
                continue;
            }
            if (bottom_event && event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
            {
                secondary_dirty = true;
                if (event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
                {
                    continue;
                }
                if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                {
                    SDL_RaiseWindow(session.window);
                }
            }
            if ((event.type == SDL_EVENT_MOUSE_MOTION && (event_window == session.window || bottom_event) &&
                 (event.motion.xrel != 0 || event.motion.yrel != 0)) ||
                event.type == SDL_EVENT_WINDOW_MOUSE_ENTER || event.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            {
                cursor_visible_until = SDL_GetTicks() + 5000;
            }
            pacing.event(event);
            if (event.type == SDL_EVENT_WINDOW_EXPOSED || event.type == SDL_EVENT_WINDOW_SHOWN ||
                event.type == SDL_EVENT_WINDOW_RESTORED || event.type == SDL_EVENT_WINDOW_RESIZED ||
                event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
                event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN ||
                event.type == SDL_EVENT_RENDER_TARGETS_RESET || event.type == SDL_EVENT_RENDER_DEVICE_RESET)
            {
                force_redraw = true;
            }
            session.frontend.event(event);
            if (event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
            {
                requested_fullscreen = session.frontend.fullscreen;
            }
        }
        stage.finish(diagnostics, Stage::Events);
        session.frontend.update(session.focused(), SDL_GetTicks());
        const bool fast_forward_requested =
            (session.frontend.fast_forward || session.frontend.fast_forward_held) && !session.frontend.paused();
        set_fast_forward(session, fast_forward_requested);
        pacing.update({session.frame_rate, session.frontend.vsync, session.frontend.vrr, session.fast_forward,
                       static_cast<bool>(session.audio), session.async_audio.registered()});
        const bool gameplay_ready = core_has_run && session.frames > 0;
        if (menu_hint_pending && gameplay_ready)
        {
            if (!session.frontend.home_shortcut && !session.frontend.stick_shortcut)
            {
                session.frontend.notify("Press Start + Select to open the in-game menu");
            }
            menu_hint_pending = false;
        }
        // Wait for execution and video: context_reset may emit a startup image
        // before the core can serialize, and retro_run may report duplicates.
        if (load_pending && gameplay_ready)
        {
            load_pending = false;
            try
            {
                if (session.hardware)
                {
                    session.hardware->make_current();
                }
                load_state(session, options.load_state);
                // A startup checkpoint defines the beginning of a measured workload;
                // exclude boot and state deserialization from throughput statistics.
                diagnostics.reset_workload();
                if (options.timing_stats)
                {
                    std::cout << "[timing] startup_state_loaded\n" << std::flush;
                }
                session.audio.reset(true);
                pacing.reset();
                session.frontend.resume_with_message("State loaded");
            }
            catch (const std::exception& error)
            {
                session.frontend.notify(error.what());
                std::cerr << "Cabinet: " << error.what() << '\n';
            }
        }
        else if (start_paused && gameplay_ready)
        {
            session.frontend.open_menu();
            start_paused = false;
        }
        if (session.multi_disc && session.frontend.paused())
        {
            refresh_discs(session);
        }
        if (session.core_options.sync_pending(session.frontend))
        {
            session.frontend.notify("Restart game to apply internal resolution");
        }
        if (input_system == "wii")
        {
            const auto device = session.input.wii_device(session.frontend.wii_controller);
            if (session.input.device() != device)
            {
                if (session.hardware)
                {
                    session.hardware->make_current();
                }
                session.input.connect_wii_controller(session.frontend.wii_controller,
                                                     session.core.api.set_controller_port_device);
            }
        }
        const auto action = session.frontend.take_action();
        try
        {
            if (action == Action::CreateGameConfig)
            {
                auto inherited_bindings = session.frontend.bindings;
                auto inherited_hotkeys = session.frontend.hotkeys;
                session.frontend.bindings.copy_to(game_config_dir / "input");
                try
                {
                    session.frontend.hotkeys.copy_to(game_config_dir / "input");
                    auto snapshot = settings_snapshot(session);
                    snapshot.values.explicit_flags = options.explicit_flags;
                    snapshot.values.explicit_core_options = options.explicit_core_options;
                    settings_store::write_game(game_config_dir, snapshot, &initial_profile, true);
                    initial_profile = std::move(snapshot);
                }
                catch (...)
                {
                    session.frontend.bindings = std::move(inherited_bindings);
                    session.frontend.hotkeys = std::move(inherited_hotkeys);
                    throw;
                }
                session.frontend.game_config = true;
                session.frontend.notify("Game configuration created");
            }
            else if (action == Action::ResetGameConfig)
            {
                fs::remove(game_config_dir / "settings.conf");
                session.frontend.game_config = false;
                auto& ui = session.frontend;
                apply_profile_settings(ui, base);
                session.core_options.restore_values(base.core_options, ui);
                ui.bindings.configure(input_system, application_config(options.data_dir) / "input",
                                      base.wii_controller);
                ui.hotkeys.configure_hotkeys(input_system, application_config(options.data_dir) / "input");
                if (!session.core_options.resolution_key.empty())
                {
                    const auto found = base.core_options.find(session.core_options.resolution_key);
                    const auto value = found == base.core_options.end()
                                           ? session.core_options.defaults[session.core_options.resolution_key]
                                           : found->second;
                    const auto entry = std::find(ui.resolution_values.begin(), ui.resolution_values.end(), value);
                    ui.resolution_index = entry == ui.resolution_values.end()
                                              ? 0
                                              : static_cast<int>(entry - ui.resolution_values.begin());
                }
                ui.mark_core_settings_changed();
                initial_profile = settings_snapshot(session);
                ui.notify("Inherited settings restored");
            }
            else if (action == Action::Reset)
            {
                restart = restart_options(session, options);
                running = false;
            }
            else
            {
                running = execute_action(session, action);
            }
        }
        catch (const std::exception& error)
        {
            std::cerr << "Cabinet: " << error.what() << '\n';
            session.frontend.notify(error.what());
        }
        if (!running)
        {
            break;
        }
        const bool paused = session.frontend.paused();
        if (paused)
        {
            session.runahead.clear_history();
        }
        session.async_audio.set_enabled(session.core.loaded() && session.audio && !paused && !session.fast_forward);
        diagnostics.update_overlay(session.frontend.show_stats, paused, session.frontend.stats_text);
        const bool playing = session.frames > 0 && !paused;
        if (playing || session.saves.playtime.active)
        {
            session.saves.playtime.update(SDL_GetTicks(), playing);
        }
        if (paused != was_paused)
        {
            session.last_frame_time_ns = 0;
            session.input.reset(session.input_context());
            session.audio.reset(paused);
            pacing.reset();
            diagnostics.pause_changed();
            force_redraw = true;
            was_paused = paused;
        }
        // Submit menu requests once; window-manager changes arrive as events.
        if (requested_fullscreen != session.frontend.fullscreen)
        {
            requested_fullscreen = session.frontend.fullscreen;
            if (!SDL_SetWindowFullscreen(session.window, requested_fullscreen))
            {
                requested_fullscreen = (SDL_GetWindowFlags(session.window) & SDL_WINDOW_FULLSCREEN) != 0;
                session.frontend.fullscreen = requested_fullscreen;
                session.frontend.notify("Could not change fullscreen mode");
            }
        }
        if (cursor_mode != session.frontend.cursor_mode)
        {
            cursor_mode = session.frontend.cursor_mode;
            cursor_visible_until = SDL_GetTicks() + 5000;
        }
        const auto* mouse_focus = SDL_GetMouseFocus();
        const bool hide_during_play = cursor_mode == CursorMode::On && !paused;
        const bool hide_after_idle = cursor_mode == CursorMode::WhileInactive && SDL_GetTicks() >= cursor_visible_until;
        const bool hide_cursor = (hide_during_play || hide_after_idle) &&
                                 (mouse_focus == session.window ||
                                  (session.secondary && mouse_focus == session.secondary->window)) && session.focused();
        if (hide_cursor != cursor_hidden)
        {
            check(hide_cursor ? SDL_HideCursor() : SDL_ShowCursor());
            cursor_hidden = hide_cursor;
        }
        session.audio.set_volume(session.frontend.volume);
        session.audio.set_queue_latency(session.frontend.audio_latency_ms);
        diagnostics.begin_iteration(paused, session.frames);
        if (!paused && session.async_audio.registered())
        {
            session.async_audio.pump(session.audio, SDL_GetTicksNS());
        }
        const auto iteration = pacing.begin_iteration(paused, session.audio, session.async_audio.next_wake());
        const bool callback_audio = session.async_audio.registered();
        if (!paused && callback_audio)
        {
            session.async_audio.pump(session.audio, SDL_GetTicksNS());
        }
        unsigned executed = 0;
        if (!paused)
        {
            diagnostics.audio_queue(iteration.queued.value_or(0), iteration.audio_target_ms);
            if (iteration.audio_underflow)
            {
                diagnostics.audio_underflow();
            }
            bool audio_blocked = false;
            while (pacing.core_due(executed))
            {
                // A callback or an earlier catch-up frame may have added samples since the pacing check.
                const auto queued = (callback_audio || executed) ? std::nullopt : iteration.queued;
                if (!session.async_audio.registered() &&
                    !session.audio.ready(session.frame_rate, session.fast_forward, queued))
                {
                    diagnostics.audio_gated();
                    audio_blocked = true;
                    break;
                }
                if (session.hardware)
                {
                    session.hardware->make_current();
                }
                // Refresh all physical input after the pacing wait. Menu and
                // hotkey events remain queued for the next frontend update.
                stage.start();
                SDL_PumpEvents();
                stage.finish(diagnostics, Stage::Pump);
                if (session.hw.context_type == RETRO_HW_CONTEXT_VULKAN)
                {
                    session.vulkan->begin_frame();
                }
                session.frontend.sample_gameplay(session.focused());
                const double audio_before = session.audio.produced_ms();
                const auto core_started =
                    diagnostics.begin_core(session.fast_forward, pacing.core_deadline(), pacing.core_period());
                run_core_frame(session, core_has_run);
                if (session.frontend.paused())
                {
                    diagnostics.end_core(core_started);
                    break;
                }
                if (!core_has_run && session.multi_disc)
                {
                    refresh_discs(session);
                }
                core_has_run = true;
                if (session.disc_swap && --session.disc_swap->frames_until_insert == 0)
                {
                    finish_disc_swap(session);
                    refresh_discs(session);
                }
                session.async_audio.set_enabled(session.audio && !session.fast_forward);
                session.async_audio.pump(session.audio, SDL_GetTicksNS());
                diagnostics.end_core(core_started);
                ++executed;
                pacing.finish_core(session.audio, audio_before);
            }
            pacing.finish_core_work(session.audio, audio_blocked);
            if (session.frontend.paused())
            {
                continue;
            }
        }
        session.runahead.report_timing();
        if (!session.callback_error.empty())
        {
            throw std::runtime_error(session.callback_error);
        }
        bool autosave_ready = false;
        try
        {
            autosave_ready = session.saves.autosave_ready();
            const auto now = SDL_GetTicks();
            if (autosave_ready && now >= next_battery_save && next_battery_save <= next_playtime_save)
            {
                next_battery_save = now + 10000;
                if (session.saves.battery_ready)
                {
                    if (session.hardware)
                    {
                        session.hardware->make_current();
                    }
                    session.saves.queue_battery_save(session.save_core());
                }
            }
            else if (autosave_ready && now >= next_playtime_save)
            {
                next_playtime_save = now + 15000;
                session.saves.queue_playtime_save();
            }
        }
        catch (const std::exception& error)
        {
            session.frontend.notify(error.what());
            std::cerr << "Cabinet: " << error.what() << '\n';
        }
        if (!paused && !executed && session.async_audio.registered() && !force_redraw && !secondary_dirty &&
            !pacing.present_due(SDL_GetTicksNS()))
        {
            diagnostics.report();
            continue;
        }
        ++ticks;
        auto wait_for_menu = [&]
        {
            const auto now = SDL_GetTicks();
            auto deadline = std::min(session.frontend.next_menu_update(now), pacing.menu_deadline(now, frame_limit != 0));
            if (autosave_ready)
            {
                deadline = std::min({deadline, next_battery_save, next_playtime_save});
            }
#ifdef CABINET_ARMADA_DRM
            if (session.dual_screen && session.leased_bottom &&
                (secondary_dirty || session.leased_bottom->presentation_pending()))
            {
                deadline = std::min(deadline, now + 16);
            }
#endif
            if (cursor_mode == CursorMode::WhileInactive && !cursor_hidden && cursor_visible_until > now)
            {
                deadline = std::min(deadline, cursor_visible_until);
            }
            SDL_Event wake;
            const int timeout =
                static_cast<int>(std::clamp<std::uint64_t>((deadline > now) ? deadline - now : 1, 1, 1000));
            if (SDL_WaitEventTimeout(&wake, timeout))
            {
                pending_event = wake;
            }
        };
#ifdef CABINET_ARMADA_DRM
        if (session.dual_screen && session.leased_bottom &&
            (secondary_frame != session.frames ||
             secondary_dimmed != (session.frontend.paused() && !session.frontend.video_preview()) ||
             secondary_scaling != session.frontend.scaling || secondary_aspect != session.frontend.aspect_mode ||
             secondary_shaders != session.frontend.shaders))
        {
            secondary_dirty = true;
        }
#endif
        const bool capture = !screenshot.empty() && frame_limit && ticks == frame_limit;
        const bool redraw = force_redraw || secondary_dirty || capture;
        const bool shaders_active = session.frontend.shaders.active();
        if (paused && !redraw && !session.frontend.needs_redraw(SDL_GetTicks()))
        {
            diagnostics.report();
            wait_for_menu();
            continue;
        }
        // Shader passes can advance even when the core repeats its last frame.
        if (!paused && !redraw && pacing.can_skip_duplicate_present() && !shaders_active &&
            session.frames == presented_frame && session.aspect == presented_aspect &&
            !session.frontend.needs_redraw(SDL_GetTicks()))
        {
            diagnostics.skip_present();
            pacing.finish_iteration(SDL_GetTicksNS(), false, iteration.started, session.async_audio.next_wake());
            continue;
        }
        stage.start();
        std::unique_lock<VulkanVideo> presentation_lock;
        if (session.vulkan)
        {
            presentation_lock = std::unique_lock<VulkanVideo>(*session.vulkan);
        }
        if (session.hardware)
        {
            session.hardware->begin_presentation();
        }
        if (!shaders_active)
        {
            session.bottom_presentation.reset_shaders();
        }
        int output_w = 0, output_h = 0;
        check(SDL_GetRenderOutputSize(session.renderer, &output_w, &output_h));
        if (session.texture)
        {
            const auto frame = session.presentation_image();
            if (session.dual_screen)
            {
                const auto view = dual_screen::window_view(input_system, 0, output_w, output_h);
                const auto source = dual_screen::pixels(view.source, frame.width, frame.height);
                const auto dest = GamePresentation::screen_viewport(frame, view);
                session.draw_view(session.presentation, session.renderer, frame, dest, &source);
            }
            else
            {
                const auto dest = GamePresentation::viewport(output_w, output_h, frame.aspect, frame.aspect_mode,
                                                             frame.width, frame.height, frame.scaling);
                session.draw_view(session.presentation, session.renderer, frame, dest);
            }
        }
        else
        {
            check(SDL_RenderClear(session.renderer));
        }
        stage.finish(diagnostics, Stage::Draw);
        stage.start();
        session.frontend.draw(session.renderer, ui_text, output_w, output_h);
        stage.finish(diagnostics, Stage::Overlay);
        if (capture)
        {
            SDL_Surface* surface = SDL_RenderReadPixels(session.renderer, nullptr);
            check(surface != nullptr);
            bool saved = SDL_SaveBMP(surface, screenshot.c_str());
            SDL_DestroySurface(surface);
            check(saved);
        }
        const auto present_started = diagnostics.begin_present();
        const bool dim_bottom = session.frontend.paused() && !session.frontend.video_preview();
#ifdef CABINET_ARMADA_DRM
        if (session.dual_screen && session.leased_bottom &&
            (force_redraw || secondary_frame != session.frames || secondary_dimmed != dim_bottom ||
             secondary_scaling != session.frontend.scaling || secondary_aspect != session.frontend.aspect_mode ||
             secondary_shaders != session.frontend.shaders) &&
            session.leased_bottom->begin_draw())
        {
            session.leased_bottom->clear();
            if (session.texture)
            {
                const auto view = dual_screen::window_view(input_system, 1, session.leased_bottom->width(),
                                                           session.leased_bottom->height());
                const auto source = dual_screen::pixels(view.source, session.width, session.height);
                session.draw_view(session.bottom_presentation, session.renderer, session.presentation_image(),
                                  GamePresentation::screen_viewport(session.presentation_image(), view),
                                  &source, session.leased_bottom.get());
                if (dim_bottom)
                {
                    session.leased_bottom->dim(165);
                }
            }
            session.leased_bottom->present();
            secondary_frame = session.frames;
            secondary_dimmed = dim_bottom;
            secondary_scaling = session.frontend.scaling;
            secondary_aspect = session.frontend.aspect_mode;
            secondary_shaders = session.frontend.shaders;
        }
#endif
        if (session.secondary &&
            !(SDL_GetWindowFlags(session.secondary->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) &&
            (secondary_dirty || secondary_frame != session.frames || secondary_dimmed != dim_bottom ||
             secondary_scaling != session.frontend.scaling || secondary_aspect != session.frontend.aspect_mode ||
             secondary_shaders != session.frontend.shaders))
        {
            auto& bottom = *session.secondary;
            bottom.begin_draw();
            check(SDL_SetRenderDrawColor(bottom.renderer, 0, 0, 0, 255));
            if (auto* image = bottom.texture(session.texture))
            {
                int w = 0, h = 0;
                check(SDL_GetRenderOutputSize(bottom.renderer, &w, &h));
                const auto view = dual_screen::window_view(input_system, 1, w, h);
                const auto source = dual_screen::pixels(view.source, session.width, session.height);
                auto frame = session.presentation_image();
                frame.texture = image;
                session.draw_view(session.bottom_presentation, bottom.renderer, frame,
                                  GamePresentation::screen_viewport(frame, view), &source);
                if (dim_bottom)
                {
                    check(SDL_SetRenderDrawBlendMode(bottom.renderer, SDL_BLENDMODE_BLEND));
                    check(SDL_SetRenderDrawColor(bottom.renderer, 0, 0, 0, 165));
                    check(SDL_RenderFillRect(bottom.renderer, nullptr));
                }
            }
            else
            {
                check(SDL_RenderClear(bottom.renderer));
            }
            check(SDL_RenderPresent(bottom.renderer));
            bottom.end_draw();
            secondary_dirty = false;
            secondary_frame = session.frames;
            secondary_dimmed = dim_bottom;
            secondary_scaling = session.frontend.scaling;
            secondary_aspect = session.frontend.aspect_mode;
            secondary_shaders = session.frontend.shaders;
        }
#ifdef CABINET_ARMADA_DRM
        if (session.dual_screen && session.leased_bottom)
        {
            secondary_dirty = secondary_frame != session.frames || secondary_dimmed != dim_bottom ||
                              secondary_scaling != session.frontend.scaling ||
                              secondary_aspect != session.frontend.aspect_mode ||
                              secondary_shaders != session.frontend.shaders;
        }
        else
#endif
        {
            secondary_dirty = false;
        }
        const auto swap_started = pacing.begin_swap();
        stage.start();
        check(SDL_RenderPresent(session.renderer));
        stage.finish(diagnostics, Stage::Swap);
#ifdef CABINET_ARMADA_DRM
        if (session.dual_screen && session.leased_bottom)
        {
            session.leased_bottom->after_main_present();
        }
#endif
        presented_frame = session.frames;
        presented_aspect = session.aspect;
        force_redraw = false;
        if (presentation_lock.owns_lock())
        {
            presentation_lock.unlock();
        }
        if (core_has_run && session.frames > 0 && session.focused())
        {
            focus_pause_ready = true;
        }
        const auto presented = SDL_GetTicksNS();
        pacing.observe_present(presented, swap_started, paused);
        diagnostics.end_present(presented, present_started, executed, paused, session.frames);
        pacing.finish_iteration(presented, paused, iteration.started, session.async_audio.next_wake());
        if (paused)
        {
            wait_for_menu();
        }
    }
    diagnostics.report(true);
    session.runahead.report_timing(true);
    session.saves.playtime.update(SDL_GetTicks(), false);
    const bool stop_requested = termination_requested.load(std::memory_order_relaxed);
    if (load_pending && !stop_requested)
    {
        throw std::runtime_error("Game ended before the startup state could be loaded");
    }
    if (frame_limit && !session.frames && !stop_requested)
    {
        throw std::runtime_error("Core produced no video frames");
    }
    if (session.hardware)
    {
        session.hardware->make_current();
    }
    session.finish_autosave();
    if (session.saves.battery_ready)
    {
        session.saves.battery(session.save_core(), false);
    }
    const auto snapshot = settings_snapshot(session);
    initial_global.values.volume = initial_profile.values.volume;
    const auto& initial_options = session.core_options.initial_values;
    initial_profile.values.core_options.insert(initial_options.begin(), initial_options.end());
    settings_store::write_global(config, snapshot, &initial_global);
    if (session.frontend.game_config)
    {
        settings_store::write_game(game_config_dir, snapshot, &initial_profile);
    }
    else
    {
        settings_store::write_system(config, input_system, snapshot, &initial_profile);
    }
    std::cout << "Presented " << session.frames << " video frames\n";
    return 0;
}

int run_game(const RunnerOptions& options, const std::atomic<bool>& termination_requested)
{
    RunnerOptions launch = options;
    while (!termination_requested.load(std::memory_order_relaxed))
    {
        std::optional<RunnerOptions> restart;
        const int result = launch.timing_stats ? run_game_session<true>(launch, options, restart, termination_requested)
                                               : run_game_session<false>(launch, options, restart, termination_requested);
        if (!restart)
        {
            return result;
        }
        SDL_Quit();
        launch = std::move(*restart);
    }
    return 0;
}
