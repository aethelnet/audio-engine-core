#pragma once

#include "imgui.h"
#include <algorithm>
#include <cmath>

namespace audio_core::ui {

// ============================================================================
// Orderly Architect's Drafting Desk Theme (Multi-Device HiDPI & Touch Scaled!)
// Warm Alabaster Drafting Table, Crisp Vellum Cards, Technical Graphite Lines,
// Blueprint Cobalt Accents, Drafting Amber, and Architectural Precision.
// ============================================================================
inline void apply_architect_desk_theme(float ui_scale = 1.0f) {
    const float s = std::clamp(ui_scale, 0.75f, 2.00f);
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle(); // Clean reset so live zoom changes never compound!

    // Calm Architectural Precision: smooth subtle corners, zero frame borderitis
    style.WindowRounding    = 0.0f;
    style.ChildRounding     = std::round(5.0f * s);
    style.FrameRounding     = std::round(4.0f * s);
    style.PopupRounding     = std::round(6.0f * s);
    style.ScrollbarRounding = std::round(5.0f * s);
    style.GrabRounding      = std::round(3.0f * s);
    style.TabRounding       = std::round(4.0f * s);

    // Flat tonal hierarchy: subtle 1px hairline ONLY on structural cards & popups, 0px on buttons/sliders!
    style.WindowBorderSize  = 0.0f;
    style.ChildBorderSize   = 1.0f;
    style.PopupBorderSize   = 1.0f;
    style.FrameBorderSize   = 0.0f;
    style.TabBorderSize     = 0.0f;

    // Airy studio spacing across desktop, laptop & touch
    style.WindowPadding     = ImVec2(std::round(12.0f * s), std::round(10.0f * s));
    style.FramePadding      = ImVec2(std::round(9.0f * s),  std::round(5.0f * s));
    style.ItemSpacing       = ImVec2(std::round(7.5f * s),  std::round(6.5f * s));
    style.ItemInnerSpacing  = ImVec2(std::round(6.0f * s),  std::round(4.0f * s));
    style.TouchExtraPadding = (s >= 1.15f) ? ImVec2(2.0f, 2.0f) : ImVec2(0.0f, 0.0f);
    style.ScrollbarSize     = std::round(11.0f * s);
    style.GrabMinSize       = std::round(12.0f * s);

    ImVec4* colors = style.Colors;

    // 1. Calm Drafting Stone & Vellum Palette (gentle contrast, zero harsh glare)
    const ImVec4 kDeskSurface       = ImVec4(0.933f, 0.941f, 0.957f, 1.00f); // #EEF0F4
    const ImVec4 kVellumWhite       = ImVec4(0.980f, 0.984f, 0.992f, 1.00f); // #FAFBFD
    const ImVec4 kElementRecessed   = ImVec4(0.910f, 0.924f, 0.945f, 1.00f); // #E8EBF1
    const ImVec4 kElementHovered    = ImVec4(0.863f, 0.886f, 0.922f, 1.00f); // #DCE2EB
    const ImVec4 kElementActive     = ImVec4(0.808f, 0.839f, 0.894f, 1.00f); // #CED6E4

    // 2. Whisper-Quiet Structural Hairlines
    const ImVec4 kBorderGraphite    = ImVec4(0.855f, 0.875f, 0.910f, 1.00f); // #DADFE8
    const ImVec4 kBorderSubtle      = ImVec4(0.895f, 0.910f, 0.935f, 1.00f); // #E4E8EE

    // 3. Calm Charcoal Ink & Muted Blueprint Accent
    const ImVec4 kDraftingInkDark   = ImVec4(0.118f, 0.141f, 0.188f, 1.00f); // #1E2430
    const ImVec4 kDraftingInkMuted  = ImVec4(0.415f, 0.455f, 0.525f, 1.00f); // #6A7486
    const ImVec4 kBlueprintCobalt   = ImVec4(0.145f, 0.340f, 0.740f, 1.00f); // #2557BD
    const ImVec4 kBlueprintLight    = ImVec4(0.240f, 0.455f, 0.860f, 1.00f);
    const ImVec4 kDraftingAmber     = ImVec4(0.800f, 0.470f, 0.080f, 1.00f);
    const ImVec4 kDraftingCrimson   = ImVec4(0.800f, 0.210f, 0.240f, 1.00f);
    (void)kDraftingAmber;
    (void)kDraftingCrimson;

    // Assign to ImGui Colors
    colors[ImGuiCol_Text]                  = kDraftingInkDark;
    colors[ImGuiCol_TextDisabled]          = kDraftingInkMuted;
    colors[ImGuiCol_WindowBg]              = kDeskSurface;
    colors[ImGuiCol_ChildBg]               = kVellumWhite;
    colors[ImGuiCol_PopupBg]               = kVellumWhite;
    colors[ImGuiCol_Border]                = kBorderGraphite;
    colors[ImGuiCol_BorderShadow]          = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

    colors[ImGuiCol_FrameBg]               = kElementRecessed;
    colors[ImGuiCol_FrameBgHovered]        = kElementHovered;
    colors[ImGuiCol_FrameBgActive]         = kElementActive;

    colors[ImGuiCol_TitleBg]               = kDeskSurface;
    colors[ImGuiCol_TitleBgActive]         = kDeskSurface;
    colors[ImGuiCol_TitleBgCollapsed]      = kDeskSurface;

    colors[ImGuiCol_MenuBarBg]             = kVellumWhite;
    colors[ImGuiCol_ScrollbarBg]           = ImVec4(0.95f, 0.96f, 0.98f, 0.55f);
    colors[ImGuiCol_ScrollbarGrab]         = ImVec4(0.76f, 0.79f, 0.85f, 0.90f);
    colors[ImGuiCol_ScrollbarGrabHovered]  = kDraftingInkMuted;
    colors[ImGuiCol_ScrollbarGrabActive]   = kBlueprintCobalt;

    colors[ImGuiCol_CheckMark]             = kBlueprintCobalt;
    colors[ImGuiCol_SliderGrab]            = ImVec4(0.22f, 0.30f, 0.44f, 0.85f);
    colors[ImGuiCol_SliderGrabActive]      = kBlueprintCobalt;

    colors[ImGuiCol_Button]                = kElementRecessed;
    colors[ImGuiCol_ButtonHovered]         = kElementHovered;
    colors[ImGuiCol_ButtonActive]          = kElementActive;

    colors[ImGuiCol_Header]                = kElementHovered;
    colors[ImGuiCol_HeaderHovered]         = kElementActive;
    colors[ImGuiCol_HeaderActive]          = kBlueprintCobalt;

    colors[ImGuiCol_Separator]             = kBorderSubtle;
    colors[ImGuiCol_SeparatorHovered]      = kBorderGraphite;
    colors[ImGuiCol_SeparatorActive]       = kBlueprintCobalt;

    colors[ImGuiCol_ResizeGrip]            = kBorderGraphite;
    colors[ImGuiCol_ResizeGripHovered]     = kBlueprintCobalt;
    colors[ImGuiCol_ResizeGripActive]      = kBlueprintLight;

    // Clean drafting tabs
    colors[ImGuiCol_Tab]                   = kElementRecessed;
    colors[ImGuiCol_TabHovered]            = kElementHovered;
    colors[ImGuiCol_TabActive]             = kVellumWhite;
    colors[ImGuiCol_TabUnfocused]          = kElementRecessed;
    colors[ImGuiCol_TabUnfocusedActive]    = kVellumWhite;

    colors[ImGuiCol_PlotLines]             = kBlueprintCobalt;
    colors[ImGuiCol_PlotLinesHovered]      = kDraftingAmber;
    colors[ImGuiCol_PlotHistogram]         = kBlueprintCobalt;
    colors[ImGuiCol_PlotHistogramHovered]  = kDraftingCrimson;

    colors[ImGuiCol_TableHeaderBg]         = ImVec4(0.945f, 0.953f, 0.968f, 1.00f);
    colors[ImGuiCol_TableBorderStrong]     = kBorderGraphite;
    colors[ImGuiCol_TableBorderLight]      = kBorderSubtle;
    colors[ImGuiCol_TableRowBg]            = kVellumWhite;
    colors[ImGuiCol_TableRowBgAlt]         = ImVec4(0.964f, 0.971f, 0.982f, 1.00f);
}

} // namespace audio_core::ui
