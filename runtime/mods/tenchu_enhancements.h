#pragma once

#include <cstdint>

struct PsxContext;

// Returns true if the hook completely replaced the original function (caller returns immediately).
// Returns false to continue running the original recompiled function (e.g. after tweaking args).
bool tenchu_main_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_slus_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_menu_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_native_loader_hook(PsxContext& ctx, uint32_t addr); // native_loader.cpp
// native_xa.cpp
bool tenchu_xa_slus_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_xa_menu_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_xa_main_hook(PsxContext& ctx, uint32_t addr);
// native_video.cpp
bool tenchu_video_slus_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_video_menu_hook(PsxContext& ctx, uint32_t addr);
// native_libcd.cpp
bool tenchu_libcd_slus_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_libcd_run_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_libcd_menu_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_libcd_main_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_run_hook(PsxContext& ctx, uint32_t addr);
// ENDING.EXE
bool tenchu_ending_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_libcd_ending_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_xa_ending_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_video_ending_hook(PsxContext& ctx, uint32_t addr);
// native_pad.cpp
bool tenchu_pad_main_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_pad_menu_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_pad_slus_hook(PsxContext& ctx, uint32_t addr);
bool tenchu_pad_ending_hook(PsxContext& ctx, uint32_t addr);
// native_briefing.cpp
bool tenchu_briefing_hook(PsxContext& ctx);
