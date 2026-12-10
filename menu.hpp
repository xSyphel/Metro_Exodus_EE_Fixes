/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: the sections of the settings, in order.
 */

#pragma once

#include <array>

namespace metroexodus::menu {

constexpr const char* DISPLAY = "Display and Latency";
constexpr const char* IMPROVEMENTS = "Graphics Improvements";
constexpr const char* FIXES = "Bug Fixes";
constexpr const char* DEBUG = "Debug";
constexpr const char* ABOUT = "About";

// What belongs to the same section is shown together, wherever it is defined.
constexpr std::array SECTIONS = {
    DISPLAY, IMPROVEMENTS, FIXES, DEBUG, ABOUT,
};

}  // namespace metroexodus::menu
