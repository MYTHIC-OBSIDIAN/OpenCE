#include "harness.h"
#include <stdint.h>

struct custom_edition_conversion_report
{
	int32_t hud_placements_rescaled;
};
#include "under_test.inc"

/* a placement: offset (4), width scale, height scale, scaling flags */
static uint8_t placement[0x10];
static struct custom_edition_conversion_report report;

static void placement_set(int high_resolution)
{
	memset(placement, 0, sizeof(placement));
	write_f32(placement + HUD_PLACEMENT_WIDTH_SCALE_OFFSET, 1.0f);
	write_f32(placement + HUD_PLACEMENT_HEIGHT_SCALE_OFFSET, 1.0f);
	write_u16(placement + HUD_PLACEMENT_SCALING_FLAGS_OFFSET,
		(uint16_t)(high_resolution ? 1U << HUD_SCALING_USE_HIGH_RESOLUTION_SCALE_BIT : 0));
	report.hud_placements_rescaled = 0;
}

/* a placement of an element (reads its flag, or an item doesn't) drawing a
bitmap with these flags (HUD_BITMAP_HALF_SCALE, HUD_BITMAP_FORCE_HIGH_RESOLUTION),
converted: its scale */
static float converted(int high_resolution, int bitmap_flags, int reads_placement_flag)
{
	placement_set(high_resolution);
	hud_placement_convert(placement, bitmap_flags, reads_placement_flag, &report);
	CHECK(read_f32(placement + HUD_PLACEMENT_WIDTH_SCALE_OFFSET) == read_f32(placement + HUD_PLACEMENT_HEIGHT_SCALE_OFFSET),
		"width and height scaled apart");
	/* (an element's flag cleared, so nothing halves it again; an item's,
	which Halo PC does not read, left as it is) */
	CHECK(flag_is_set(read_u16(placement + HUD_PLACEMENT_SCALING_FLAGS_OFFSET), HUD_SCALING_USE_HIGH_RESOLUTION_SCALE_BIT) ==
		(high_resolution && !reads_placement_flag),
		"the high resolution flag kept or cleared where it shouldn't be");
	return read_f32(placement + HUD_PLACEMENT_WIDTH_SCALE_OFFSET);
}

int main(int argc, char **argv)
{
	const char *case_name = argv[1];
	int const half = HUD_BITMAP_HALF_SCALE;
	int const force = HUD_BITMAP_FORCE_HIGH_RESOLUTION;

	CASE("stock")
	{
		/* Custom Edition's own HUD: the element's flag halves it */
		CHECK(converted(1, 0, TRUE) == 0.5f, "a high resolution element not halved");
		CHECK(converted(0, 0, TRUE) == 1.0f && !report.hud_placements_rescaled, "a plain element scaled");
	}
	CASE("half")
	{
		/* the half flag halves it, and the element's flag again: Digsite's
		own ammo sheets (spasm.map) on its flagged elements, a quarter */
		CHECK(converted(0, half, TRUE) == 0.5f, "a half scale bitmap not halved");
		CHECK(converted(1, half, TRUE) == 0.25f, "a half scale bitmap on a flagged element not a quarter");
	}
	CASE("force")
	{
		/* the force flag asks the element's high resolution scale: half,
		the element's flag or not */
		CHECK(converted(0, force, TRUE) == 0.5f, "a forced bitmap not halved");
		CHECK(converted(1, force, TRUE) == 0.5f, "a forced bitmap halved twice for one scale");
	}
	CASE("both")
	{
		/* Halo PC's own maps' sheets and the halopc-restored HUD's, four
		times the Xbox's pixels: a quarter, flagged elements or not */
		CHECK(converted(0, half | force, TRUE) == 0.25f, "both flags not a quarter");
		CHECK(converted(1, half | force, TRUE) == 0.25f, "both flags not a quarter on a flagged element");
	}
	CASE("items")
	{
		/* a crosshair's or overlay's item: its bitmap's flags alone */
		CHECK(converted(1, 0, FALSE) == 1.0f, "an item halved by its placement's flag");
		CHECK(converted(1, half, FALSE) == 0.5f, "an item's half scale bitmap not halved");
		CHECK(converted(1, half | force, FALSE) == 0.25f, "an item not scaled by its bitmap");
	}
	return 0;
}
