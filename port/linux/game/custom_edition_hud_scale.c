/*
CUSTOM_EDITION_HUD_SCALE.C

Halo PC's high resolution HUD bitmaps on Custom Edition maps, by the bitmap
flags (Invader's bitmap.json): "half hud scale" halves a HUD bitmap, and
"force hud use highres scale" asks the high resolution scale of every element
that draws it, which halves it too. A bitmap with both, four times the
Xbox's pixels (Halo PC's own maps', the halopc-restored HUD's), draws at a
quarter: the stock HUD's size. This is the rule loading the map scales the
placements by (hud_placement_convert, cache_file_formats.c), which keeps
Digsite's half-flagged sheets on flagged elements at a quarter.

A few things are drawn from a bitmap with no placement of their own: the
triangle over each teammate and the gap between it and their name (hud.c),
the waypoints' arrows (hud_nav_points.c), the damage indicators (hud_unit.c),
a sniper scope's mask (mcc_hud_draw.c) and its angle ticks' cover
(hud_weapon.c). Those take the bitmap's scale here. MCC maps have their own
HUD canvas (mcc_hud.c) and Xbox maps no such flags: neither is scaled. A map
whose flags Halo PC ignores (disable_bitmap_hud_scale_flags) has them cleared
as it loads.

From ChupathingyCE's Halo PC HD HUD support (pull request #352, by Boom Pen,
GPL-3.0-or-later), which scales them as it draws them; the flags are those
Chimera (SnowyMouse) reads, as cache_file_formats.c has them.
*/

#include "cseries.h"
#include "bitmaps/bitmap_group.h"
#include "tag_files/tag_groups.h"
#include "custom_edition_cache.h"
#include "custom_edition_hud_scale.h"

/* ---------- public code */

real custom_edition_hud_bitmap_scale(
	long bitmap_group_index)
{
	struct bitmap_group const *group;

	if (!custom_edition_cache_tags_loaded() || bitmap_group_index == NONE)
		return 1.0f;
	group = bitmap_group_get(bitmap_group_index);
	/* port: each flag halves it, as the placements' conversion does */
	return (TEST_FLAG(group->flags, CUSTOM_EDITION_BITMAP_HALF_HUD_SCALE_BIT) ? 0.5f : 1.0f) *
		(TEST_FLAG(group->flags, CUSTOM_EDITION_BITMAP_FORCE_HUD_HIGH_RESOLUTION_SCALE_BIT) ? 0.5f : 1.0f);
}
