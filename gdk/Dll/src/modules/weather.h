#pragma once
#include <atomic>

// Client-side weather (weatherchanger.cpp's Dimension::tick hook).
namespace Weather
{
    // No Render "No weather": clear sky (rain and thunder levels 0), above Weather Changer's choice.
    inline std::atomic<bool> forceClear = false;
}
