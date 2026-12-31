#pragma once

// The figure: a transparent picture of the user's that stands behind the events of the Project window and the notes of the
// Key Editor (core services cubays.exp.image and cubays.exp.backdrop). Everything about it is set on Custom's settings
// page; the pictures are copies in <Cubays data folder>\custom\figures. UI thread only.

#include <windows.h>

#include <cubays/cubays.h>

namespace custom::figures {

constexpr UINT_PTR kTimerId = 2;

// `timerWindow` gets WM_TIMER with kTimerId while a picture loads: hand it to onTimer. `zh`: Cubase runs in Chinese.
void start(const CuHost* host, HWND timerWindow, bool zh);
void onSetting(const char* key);     // a setting changed or a button was clicked on the settings page
void onTimer();
void stop();

} // namespace custom::figures
