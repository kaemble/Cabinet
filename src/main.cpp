#include <SDL3/SDL.h>
#include "home.h"
#include <exception>
#include <iostream>

int main(int argc, char** argv)
{
    int result = 0;
    try
    {
        result = run_home(argc, argv);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cabinet: " << error.what() << '\n';
        result = 1;
    }
    SDL_Quit();
    return result;
}
