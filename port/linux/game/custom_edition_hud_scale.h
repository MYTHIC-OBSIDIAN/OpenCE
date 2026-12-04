#ifndef CUSTOM_EDITION_HUD_SCALE_H
#define CUSTOM_EDITION_HUD_SCALE_H

/* Halo PC bitmap group flags for the HUD (Invader's bitmap.json;
cache_file_formats.c has the same): "half hud scale" and "force hud use
highres scale", each of which halves the bitmap */
enum
{
	CUSTOM_EDITION_BITMAP_HALF_HUD_SCALE_BIT = 4,
	CUSTOM_EDITION_BITMAP_FORCE_HUD_HIGH_RESOLUTION_SCALE_BIT = 7,
};

/* the scale a Custom Edition map's HUD draws a bitmap at by its own flags:
half for each (a quarter for both).
Used where the bitmap has no placement to carry it: the triangle over a
teammate, its gap to their name, the waypoints' arrows, the damage
indicators, a sniper scope's mask and its angle ticks' cover (hud.c,
hud_nav_points.c, hud_unit.c, mcc_hud_draw.c, hud_weapon.c).
1 for any other map, or a bitmap without the flags */
real custom_edition_hud_bitmap_scale(long bitmap_group_index);

/* the scale a Custom Edition map's HUD draws a number's digits at, and the
spacing (*spacing_scale, the HUD's scale, halved for a waypoint's distance
on digits without the map's flags): the map's own flags choose the layout
and a replacement bitmap's its pixels (mod_bitmaps_map_flags) */
real custom_edition_hud_digit_scale(long bitmap_index, boolean high_resolution, boolean waypoint, real *spacing_scale);

#endif
