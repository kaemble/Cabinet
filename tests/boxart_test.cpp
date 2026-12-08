#include "boxart.h"
#include "test_support.h"
#include <cstdio>
#include <jpeglib.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;

static void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

int main()
{
    try
    {
        require(SDL_Init(SDL_INIT_VIDEO), SDL_GetError());
        TestDirectory directory("cabinet-boxart");
        auto* window = SDL_CreateWindow("Box-art test", 80, 80, SDL_WINDOW_HIDDEN);
        require(window, SDL_GetError());
        auto* renderer = SDL_CreateRenderer(window, nullptr);
        require(renderer, SDL_GetError());
        {
            BoxArt art(renderer, directory.path);
            const std::string id = "abc123";
            const auto png = directory.path / "Original.PNG";
            const auto bmp = directory.path / "Replacement.BMP";
            const auto jpeg = directory.path / "Photo.JPEG";
            auto* image = SDL_CreateSurface(32, 16, SDL_PIXELFORMAT_RGBA32);
            require(image, SDL_GetError());
            SDL_FillSurfaceRect(image, nullptr, SDL_MapSurfaceRGBA(image, 220, 0, 0, 255));
            require(SDL_SavePNG(image, png.c_str()), SDL_GetError());
            SDL_FillSurfaceRect(image, nullptr, SDL_MapSurfaceRGBA(image, 0, 0, 220, 255));
            require(SDL_SaveBMP(image, bmp.c_str()), SDL_GetError());
            SDL_DestroySurface(image);
            jpeg_compress_struct compressor{};
            jpeg_error_mgr errors;
            compressor.err = jpeg_std_error(&errors);
            jpeg_create_compress(&compressor);
            auto* output = std::fopen(jpeg.c_str(), "wb");
            require(output, "Cannot create JPEG fixture");
            jpeg_stdio_dest(&compressor, output);
            compressor.image_width = 8;
            compressor.image_height = 8;
            compressor.input_components = 3;
            compressor.in_color_space = JCS_RGB;
            jpeg_set_defaults(&compressor);
            jpeg_start_compress(&compressor, TRUE);
            JSAMPLE row[24]{};
            for (int x = 0; x < 8; ++x)
            {
                row[x * 3 + 1] = 220;
            }
            while (compressor.next_scanline < compressor.image_height)
            {
                JSAMPROW pixels = row;
                jpeg_write_scanlines(&compressor, &pixels, 1);
            }
            jpeg_finish_compress(&compressor);
            jpeg_destroy_compress(&compressor);
            std::fclose(output);
            const SDL_FRect area{0, 0, 80, 80};
            auto pixel = [&](BoxArt& images, bool preview, int x, int y, float side = 80)
            {
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
                SDL_RenderClear(renderer);
                require(images.draw(id, {0, 0, side, side}, preview), "Box art did not render");
                auto* surface = SDL_RenderReadPixels(renderer, nullptr);
                require(surface, SDL_GetError());
                SDL_Color color{};
                require(SDL_ReadSurfacePixel(surface, x, y, &color.r, &color.g, &color.b, &color.a), SDL_GetError());
                SDL_DestroySurface(surface);
                return color;
            };
            require(!art.draw(id, area), "Missing art should use the placeholder");
            auto png_cache = art.file(id);
            png_cache.replace_extension(".png");
            fs::create_directories(png_cache.parent_path());
            fs::copy_file(png, png_cache);
            BoxArt existing(renderer, directory.path);
            require(pixel(existing, false, 40, 40).r == 220, "Existing PNG cache did not render");
            BoxArt cache(renderer, directory.path);
            auto recent_cover = cache.file("recent");
            auto oldest_cover = cache.file("oldest");
            fs::copy_file(png, recent_cover.replace_extension(".png"));
            fs::copy_file(png, oldest_cover.replace_extension(".png"));
            require(cache.draw("recent", area) && cache.draw("oldest", area), "Cache fixtures did not render");
            for (int i = 0; i < 62; ++i)
            {
                require(!cache.draw("missing-" + std::to_string(i), area), "Missing art should use the placeholder");
            }
            require(cache.draw("recent", area), "Cache hit did not render");
            // Removing the source files lets us distinguish a hit from a reload.
            fs::remove(recent_cover);
            fs::remove(oldest_cover);
            require(!cache.draw("cache-overflow", area), "Missing art should use the placeholder");
            require(cache.draw("recent", area), "Cache overflow evicted recently drawn art");
            require(!cache.draw("oldest", area), "Cache overflow retained the least recently used art");
            const auto large_png = directory.path / "Large.png";
            auto* large_image = SDL_CreateSurface(1024, 1024, SDL_PIXELFORMAT_RGBA32);
            require(large_image, SDL_GetError());
            SDL_FillSurfaceRect(large_image, nullptr, SDL_MapSurfaceRGBA(large_image, 220, 0, 0, 255));
            require(SDL_SavePNG(large_image, large_png.c_str()), SDL_GetError());
            SDL_DestroySurface(large_image);
            const SDL_FRect details_area{0, 0, 1024, 1024};
            auto cover_file = [&](const std::string& game_id)
            {
                auto path = art.file(game_id);
                return path.replace_extension(".png");
            };
            {
                BoxArt budget(renderer, directory.path);
                for (int i = 0; i < 6; ++i)
                {
                    const auto game_id = "budget-" + std::to_string(i);
                    fs::copy_file(large_png, cover_file(game_id));
                    require(budget.draw(game_id, details_area), "Large cover did not render");
                }
                require(budget.draw("budget-0", details_area), "Large cache hit did not render");
                fs::remove(cover_file("budget-0"));
                fs::remove(cover_file("budget-1"));
                fs::copy_file(large_png, cover_file("budget-6"));
                require(budget.draw("budget-6", details_area), "Seventh large cover did not render");
                require(budget.draw("budget-0", details_area), "Byte budget evicted recently drawn art");
                require(!budget.draw("budget-1", details_area), "Cache exceeded 24 MiB of RGBA pixels");
            }
            {
                BoxArt thumbnails(renderer, directory.path);
                for (int i = 0; i < 5; ++i)
                {
                    const auto game_id = "sized-" + std::to_string(i);
                    fs::copy_file(large_png, cover_file(game_id));
                    require(thumbnails.draw(game_id, details_area), "Detail cover did not render");
                }
                fs::remove(cover_file("sized-0"));
                const SDL_FRect thumbnail_area{0, 0, 512, 256};
                for (int i = 0; i < 16; ++i)
                {
                    const auto game_id = "thumbnail-" + std::to_string(i);
                    fs::copy_file(large_png, cover_file(game_id));
                    require(thumbnails.draw(game_id, thumbnail_area), "Thumbnail did not render");
                }
                require(thumbnails.draw("sized-0", details_area), "Thumbnails were larger than their displayed bounds");
                require(!thumbnails.draw("sized-0", thumbnail_area), "Thumbnail reused a detail-sized texture");
                fs::remove(cover_file("sized-1"));
                require(SDL_SetRenderScale(renderer, 2, 2), SDL_GetError());
                require(thumbnails.draw("thumbnail-0", thumbnail_area), "Scaled thumbnail did not render");
                require(SDL_SetRenderScale(renderer, 1, 1), SDL_GetError());
                require(!thumbnails.draw("sized-1", details_area), "Scaled thumbnail did not account for physical pixels");
                fs::remove(cover_file("thumbnail-1"));
                require(SDL_SetRenderLogicalPresentation(renderer, 40, 40, SDL_LOGICAL_PRESENTATION_STRETCH), SDL_GetError());
                require(!thumbnails.draw("thumbnail-1", thumbnail_area), "Logical presentation reused a lower-resolution thumbnail");
                require(SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED), SDL_GetError());
                require(thumbnails.draw("thumbnail-1", thumbnail_area), "Logical presentation discarded the original thumbnail");
            }
            constexpr char oversized_png[] =
                "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
                "\x00\x00\x13\x88\x00\x00\x13\x88\x08\x06\x00\x00\x00\x5d\x98\x87"
                "\xcb\x00\x00\x00\x00\x49\x44\x41\x54\x35\xaf\x06\x1e\x00\x00\x00"
                "\x00\x49\x45\x4e\x44\xae\x42\x60\x82";
            bool oversized_rejected = false;
            try
            {
                art.select_data(std::string(oversized_png, sizeof(oversized_png) - 1));
            }
            catch (const std::runtime_error& error)
            {
                oversized_rejected = std::string_view(error.what()).find("16 megapixels") != std::string_view::npos;
            }
            require(oversized_rejected && !art.pending(), "Oversized PNG did not fail the header size check");
            art.select(png);
            require(art.pending() && !fs::exists(art.file(id)), "Selection persisted before confirmation");
            require(pixel(art, true, 40, 40).r == 220, "Preview did not use the selected image");
            require(pixel(art, true, 40, 5).r == 0, "Box art was stretched instead of preserving its aspect ratio");
            art.save(id);
            require(fs::exists(png) && fs::is_regular_file(art.file(id)), "Owned copy or original image missing");
            require(!art.pending() && pixel(art, false, 40, 40).r > 210, "Saved image did not invalidate the placeholder cache");
            std::ifstream jpeg_input(jpeg, std::ios::binary);
            const std::string jpeg_bytes{std::istreambuf_iterator<char>(jpeg_input), std::istreambuf_iterator<char>()};
            art.select_data(jpeg_bytes);
            require(pixel(art, true, 40, 40).g > 210, "Downloaded JPEG data did not decode");
            art.set_renderer(nullptr);
            require(art.pending(), "Detaching the renderer lost the staged image");
            art.set_renderer(renderer);
            require(pixel(art, true, 40, 40).g > 210, "Staged preview did not render after reattaching");
            art.set_renderer(nullptr);
            art.select(png);
            art.set_renderer(renderer);
            require(pixel(art, true, 40, 40).r == 220, "Artwork staged without a renderer did not render");
            art.select(jpeg);
            require(pixel(art, true, 40, 40).g > 210, "JPEG preview did not decode");
            art.reset();
            require(!art.pending() && pixel(art, false, 40, 40).r > 210, "Cancelled edit replaced existing box art");
            require(pixel(art, false, 20, 20, 40).r > 210, "Smaller cached cover did not render");
            art.select(bmp);
            art.save(id);
            require(pixel(art, false, 40, 40).b > 210, "Replacement left a stale cached image");
            require(pixel(art, false, 20, 20, 40).b > 210, "Replacement left a stale thumbnail variant");
            fs::remove(bmp);
            BoxArt reopened(renderer, directory.path);
            require(pixel(reopened, false, 40, 40).b > 210, "Box art depended on the original file or Home instance");
            for (const auto suffix : {".png", ".jpg", ".bmp", ".txt"})
            {
                const auto invalid = directory.path / (std::string("Invalid") + suffix);
                std::ofstream(invalid) << "This is not an image";
                bool rejected = false;
                try
                {
                    art.select(invalid);
                }
                catch (const std::exception&)
                {
                    rejected = true;
                }
                require(rejected && !art.pending(), "Invalid image was accepted or changed the draft");
            }
            require(pixel(art, false, 40, 40).b > 210, "Invalid selection damaged the stored image");
            const auto transparent_png = directory.path / "Transparent.png";
            auto* transparent = SDL_CreateSurface(32, 16, SDL_PIXELFORMAT_RGBA32);
            require(transparent, SDL_GetError());
            require(SDL_FillSurfaceRect(transparent, nullptr, SDL_MapSurfaceRGBA(transparent, 220, 0, 0, 128)),
                    SDL_GetError());
            require(SDL_SavePNG(transparent, transparent_png.c_str()), SDL_GetError());
            SDL_DestroySurface(transparent);
            art.select(transparent_png);
            art.save(id);
            const auto blended = pixel(art, false, 40, 40).r;
            require(blended >= 105 && blended <= 115, "JPEG XL did not preserve partial transparency");
            const auto blocked = directory.path / "blocked";
            fs::create_directories(blocked);
            std::ofstream(blocked / "boxart") << "Not a directory";
            BoxArt unwritable(renderer, blocked);
            unwritable.select(png);
            bool failed = false;
            try
            {
                unwritable.save(id);
            }
            catch (const std::exception&)
            {
                failed = true;
            }
            require(failed && unwritable.pending() && fs::exists(png), "Failed copy lost the draft or original image");
        }
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        std::cout << "Box-art formats, staging, copies, replacement and rendering passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
