// The Fn menu's pictures, drawn on the CPU: no SDL or GL here, so they can be rendered to a file.
#pragma once

#include <cstdint>

extern "C" {
#include "ui_draw.h"
}

constexpr int kMenuWidth = 640, kMenuHeight = 480;

struct MenuView {
    int row = 0;
    bool fps = false, celsius = false;
    bool quitting = false; // the question before leaving
};
enum MenuRow { kRowFps, kRowCelsius, kRowQuit, kMenuRows };

// The paused game, blurred and dark, for menu_page.
void menu_backdrop(const std::uint32_t* game, std::uint32_t* backdrop);
void menu_page(std::uint32_t* out, const std::uint32_t* backdrop, const MenuView&);

constexpr int kMeterWidth = 176, kMeterHeight = 30;
// Right-aligned on a transparent kMeterWidth x kMeterHeight canvas; a value below 0 is left out.
void menu_meters(std::uint32_t* out, int fps, int celsius);
