#pragma once
#include <SDL2/SDL.h>

// The colours of the settings dialog, shared with the help panel so both panels look the same.
namespace dialog_palette {

// ---- Colours ----
constexpr SDL_Color OVERLAY_COLOR{8, 10, 12, 158};
constexpr SDL_Color PANEL_COLOR{32, 37, 43, 255};         // #20252b
constexpr SDL_Color PANEL_BORDER_COLOR{58, 66, 76, 255};  // #3a424c
constexpr SDL_Color HEADER_COLOR{38, 44, 51, 255};        // #262c33
constexpr SDL_Color TAB_COLUMN_COLOR{27, 32, 37, 255};
constexpr SDL_Color TAB_SELECTED_COLOR{47, 54, 62, 255};  // #2f363e
constexpr SDL_Color TAB_HOVER_COLOR{37, 43, 50, 255};
constexpr SDL_Color AMBER_TEXT_COLOR{242, 182, 90, 255};  // #f2b65a
constexpr SDL_Color FOOTER_COLOR{29, 34, 39, 255};        // #1d2227
constexpr SDL_Color LABEL_COLOR{227, 232, 237, 255};      // #e3e8ed
constexpr SDL_Color HINT_COLOR{154, 164, 174, 255};       // #9aa4ae
constexpr SDL_Color TAB_TEXT_COLOR{181, 190, 200, 255};
constexpr SDL_Color SEPARATOR_COLOR{43, 49, 56, 255};
constexpr SDL_Color LIVE_TEXT_COLOR{134, 214, 150, 255};  // #86d696
constexpr SDL_Color LIVE_BG_COLOR{29, 51, 36, 255};       // #1d3324
constexpr SDL_Color RESTART_TEXT_COLOR{240, 189, 102, 255};  // #f0bd66
constexpr SDL_Color RESTART_BG_COLOR{58, 46, 24, 255};       // #3a2e18
constexpr SDL_Color CHOICE_BG_COLOR{35, 41, 48, 255};        // #232930
constexpr SDL_Color CHOICE_HOVER_COLOR{46, 54, 63, 255};
constexpr SDL_Color CHOICE_BORDER_COLOR{74, 82, 92, 255};    // #4a525c
constexpr SDL_Color CHOICE_TEXT_COLOR{201, 209, 217, 255};   // #c9d1d9
constexpr SDL_Color CURRENT_BG_COLOR{58, 46, 24, 255};       // #3a2e18
constexpr SDL_Color CURRENT_BORDER_COLOR{168, 120, 46, 255}; // #a8782e
constexpr SDL_Color SWITCH_OFF_COLOR{58, 66, 76, 255};       // #3a424c
constexpr SDL_Color SWITCH_ON_COLOR{168, 120, 46, 255};      // #a8782e
constexpr SDL_Color KNOB_COLOR{227, 232, 237, 255};
constexpr SDL_Color DISABLED_TEXT_COLOR{110, 119, 128, 255};

}  // namespace dialog_palette
