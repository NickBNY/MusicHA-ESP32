#pragma once
/**
 * Plex music source, UI entry points (src/screens/ui_plex_screen.cpp).
 * Network work runs on one-shot tasks; these functions only build screens.
 */
#include "lvgl.h"

// Settings > General card: enable switch, status line and a Set up button.
void addPlexCard(lv_obj_t* content);

// Plex server/token screen (reached from the card's Set up button).
void openPlexSettings(void);

// Plex browse screens (reached from the Plex tile on Sources). Resets the
// trail to the library list and loads the screen.
void openPlexRoot(void);
