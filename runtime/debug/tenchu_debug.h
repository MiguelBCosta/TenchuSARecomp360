#pragma once
// Developer debug menu (compile-time optional: -DTENCHU_DEBUG_MENU=ON/OFF).
// Open/close: hold L1 + R1 + SELECT   (Xbox 360: LB + RB + Back; PC keys: Q + E + Space)
// Navigate:   D-Pad Up/Down, Cross(A) toggles, Circle(B) closes.
// Cheats:     Immortal player, enemies die in a single hit.
#include <cstddef>

struct PsxContext;

#if TENCHU_DEBUG_MENU
constexpr size_t kNoOverlay = (size_t)-1;
// Called once per VBlank after the pad has been polled. Handles menu input and cheats.
void tenchu_debug_update(PsxContext& ctx);
// Appends overlay primitives to the displayed HW slot; returns the previous prim count.
size_t tenchu_debug_overlay_push(PsxContext& ctx);
// Removes the overlay primitives added by tenchu_debug_overlay_push().
void tenchu_debug_overlay_pop(PsxContext& ctx, size_t saved_count);
#endif

