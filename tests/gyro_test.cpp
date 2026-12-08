#include "../src/runner/runner.cpp"
#include "virtual_gamepad.h"

static void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

static SDL_JoystickID attach_gamepad(bool motion)
{
    constexpr SDL_VirtualJoystickSensorDesc sensors[]{{SDL_SENSOR_ACCEL, 60}, {SDL_SENSOR_GYRO, 60}};
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    identify_virtual_gamepad(desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.sensors = motion ? sensors : nullptr;
    desc.nsensors = motion ? std::size(sensors) : 0;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    require(id != 0, SDL_GetError());
    return id;
}

int main()
{
    try
    {
        isolate_virtual_gamepads();
        require(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD), SDL_GetError());
        {
            Session session;
            current = &session;
            session.system_dir = session.saves.directory = ".";
            RunnerOptions options;
            options.data_dir = "test-work/gyro";
            auto& ui = session.frontend;
            retro_sensor_interface api{};
            apply_session_settings(session, options, "test-work/gyro/game", "3ds", "Other");
            require(!environment(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &api), "Another core got the sensor interface");
            apply_session_settings(session, options, "test-work/gyro/game", "3ds", "Azahar");
            require(!ui.gyro_enabled() && environment(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &api),
                    "Azahar could not get the sensor interface with Gyro off");
            retro_variable motion_option{"citra_enable_motion", nullptr};
            require(session.core_options.get_variable(motion_option) &&
                        std::string_view(motion_option.value) == "enabled",
                    "Azahar did not keep the motion device available for live toggling");
            require(!api.set_sensor_state(1, RETRO_SENSOR_GYROSCOPE_ENABLE, 60) &&
                        !api.set_sensor_state(0, RETRO_SENSOR_ILLUMINANCE_ENABLE, 60),
                    "An unsupported sensor request was accepted");
            require(api.set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE, 60) &&
                        api.set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60),
                    "Azahar could not request motion before controller discovery");

            const auto id = attach_gamepad(true);
            const auto replacement = attach_gamepad(false);
            require(ui.discover() && ui.controller_id() == id, "Wrong initial controller");
            auto* pad = SDL_GetGamepadFromID(id);
            auto* joystick = SDL_GetGamepadJoystick(pad);
            const auto sample = [&]
            {
                ui.update(true, SDL_GetTicks());
                ui.sample_gameplay(true);
            };
            const auto toggle = [&]
            {
                ui.page = Page::Controls;
                ui.selected = 4;
                SDL_Event event{};
                event.type = SDL_EVENT_KEY_DOWN;
                event.key.scancode = SDL_SCANCODE_RETURN;
                ui.event(event);
                ui.resume_with_message("");
                sample();
                sample();
            };
            sample();
            require(!SDL_GamepadSensorEnabled(pad, SDL_SENSOR_GYRO), "Gyro was active by default");
            toggle();
            require(ui.gyro_enabled() && settings_snapshot(session).values.gyro &&
                        SDL_GamepadSensorEnabled(pad, SDL_SENSOR_GYRO),
                    "The Input toggle did not enable gyro");
            const float gyro[]{1.0f, 2.0f, -3.0f};
            const float accel[]{0.0f, SDL_STANDARD_GRAVITY, 0.0f};
            const auto now = SDL_GetTicksNS();
            require(SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_GYRO, now, gyro, 3) &&
                        SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_ACCEL, now, accel, 3),
                    SDL_GetError());
            SDL_UpdateJoysticks();
            sample();
            require(api.get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_X) == -1.0f &&
                        api.get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_Y) == 2.0f &&
                        api.get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_Z) == 3.0f &&
                        api.get_sensor_input(0, RETRO_SENSOR_ACCELEROMETER_Y) == -1.0f,
                    "Azahar did not receive the expected motion axes or units");
            toggle();
            require(!SDL_GamepadSensorEnabled(pad, SDL_SENSOR_GYRO) &&
                        api.get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_X) == 0.0f,
                    "Turning off gyro left motion active");
            toggle();
            require(SDL_DetachVirtualJoystick(id), SDL_GetError());
            SDL_Event removed{};
            removed.type = SDL_EVENT_GAMEPAD_REMOVED;
            removed.gdevice.which = id;
            ui.event(removed);
            sample();
            require(ui.controller_id() == replacement && api.get_sensor_input(0, RETRO_SENSOR_GYROSCOPE_X) == 0.0f,
                    "Motion leaked to a replacement controller without sensors");
            current = nullptr;
        }
        SDL_Quit();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
