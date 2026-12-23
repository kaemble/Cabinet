#include "home_window.h"

void Home::check_for_appimage_update()
{
    if (auto image = appimage_update::current_image())
    {
        update_image = std::move(image);
        update_check = std::async(std::launch::async, appimage_update::check, *update_image, update_stop.get_token());
    }
}

void Home::poll_update()
{
    using namespace std::chrono_literals;
    if (update_check.valid() && update_check.wait_for(0ms) == std::future_status::ready)
    {
        try
        {
            update_release = update_check.get();
        }
        catch (const std::exception& error)
        {
            logger.write(HomeLogLevel::Warn, error.what());
        }
    }
    if (update_download.valid() && update_download.wait_for(0ms) == std::future_status::ready)
    {
        needs_redraw = true;
        try
        {
            if (update_download.get())
            {
                restart_for_update = true;
                running = false;
            }
        }
        catch (const std::exception& error)
        {
            if (!update_stop.stop_requested())
            {
                report_error(error.what());
            }
        }
        if (restart_for_update || update_stop.stop_requested())
        {
            update_release.reset();
            modal = Modal::None;
        }
    }
    if (update_release && !process.active() && modal == Modal::None && text_field == TextField::None && focused())
    {
        modal = Modal::Update;
        choice = 0;
        needs_redraw = true;
        block_controller();
    }
}

void Home::download_update()
{
    update_download = std::async(std::launch::async, appimage_update::install, *update_image, *update_release,
                                 update_stop.get_token());
    choice = 0;
    needs_redraw = true;
}

void Home::cancel_update()
{
    if (update_download.valid())
    {
        update_stop.request_stop();
    }
    else
    {
        update_release.reset();
        modal = Modal::None;
    }
    needs_redraw = true;
}
