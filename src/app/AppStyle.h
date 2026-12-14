#pragma once

// The Fusion style with the palettes available under View > Appearance.
// Keep the existing values stable because they are stored in QSettings.
enum class Appearance { System, Light, Dark, HomeAssistantDark, HomeAssistantLight };
Appearance currentAppearance();
void applyAppearance(Appearance appearance);
void saveAppearance(Appearance appearance);
bool darkAppearance();   // what is showing now

// Applies the style and the saved appearance; call before creating windows.
void applySavedAppearance();
