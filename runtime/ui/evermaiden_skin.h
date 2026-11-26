#pragma once
#include "imgui.h"

ImFont *em_menu_face();
void em_skin_field(ImDrawList *draw, ImVec2 first, ImVec2 last, bool selected, bool hovered);
ImTextureID em_settings_background();
void em_open_gallery();
