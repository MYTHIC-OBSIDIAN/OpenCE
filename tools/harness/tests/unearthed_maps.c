/*
UNEARTHED_MAPS.C (test)

The Map screen's UNEARTHED and DIGSITE lists (custom_edition_maps.c): the
17 Digsite maps keep their display indices (0x6800 + their digsite_maps
index), and six of them (unearthed_maps) are UNEARTHED's, by their names
A to Z, the rest DIGSITE's, in digsite_maps' order. test_unearthed_maps.py
takes the constants (config.inc) and the code (under_test.inc).
*/

#include "harness.h"
#include "config.inc"

#include <wchar.h>

#include <strings.h>

#define csstrcmp(first, second) strcmp(first, second)
#define csstrlen(string) strlen(string)
#define _strnicmp(first, second, count) strncasecmp(first, second, count)
#define _stricmp(first, second) strcasecmp(first, second)
#define NUMBEROF(array) ((short)(sizeof(array) / sizeof((array)[0])))

#include "under_test.inc"

/* a list's entry's file name, or "" */
static char const *entry_file(boolean unearthed, short entry)
{
	short display_index = custom_edition_maps_digsite_display_index(unearthed, entry);

	return display_index == NONE ? "" : digsite_maps[display_index - FIRST_DIGSITE_DISPLAY_INDEX].file;
}

int main(int argc, char **argv)
{
	char const *case_name = argv[1];
	static char const *const unearthed_order[] = { "abyss", "anxiety", "ruinedpain", "swampthing", "tutorial",
		"underground" };
	static char const *const digsite_order[] = { "b20", "city", "destructo", "dusk", "indoor", "m1_assault",
		"m1_defense", "m1_exploration_moonbase", "spacestation", "spasm", "swamp" };
	short entry;

	(void)argc;
	CASE("unearthed")
	{
		CHECK(custom_edition_maps_digsite_count(TRUE) == 6, "UNEARTHED has %d maps", custom_edition_maps_digsite_count(TRUE));
		for (entry = 0; entry < 6; entry++)
			CHECK(!strcmp(entry_file(TRUE, entry), unearthed_order[entry]), "UNEARTHED's %d is %s", entry, entry_file(TRUE, entry));
		CHECK(custom_edition_maps_digsite_display_index(TRUE, 6) == NONE, "UNEARTHED has a map past its six");
		/* (the maps before Anxiety keep their display indices) */
		CHECK(custom_edition_maps_digsite_display_index(TRUE, 0) == FIRST_DIGSITE_DISPLAY_INDEX &&
			custom_edition_maps_digsite_display_index(FALSE, 10) == FIRST_DIGSITE_DISPLAY_INDEX + 12,
			"a Digsite map's display index moved");
	}
	CASE("digsite")
	{
		CHECK(custom_edition_maps_digsite_count(FALSE) == 11, "DIGSITE has %d maps", custom_edition_maps_digsite_count(FALSE));
		for (entry = 0; entry < 11; entry++)
			CHECK(!strcmp(entry_file(FALSE, entry), digsite_order[entry]), "DIGSITE's %d is %s", entry, entry_file(FALSE, entry));
		CHECK(custom_edition_maps_digsite_display_index(FALSE, 11) == NONE, "DIGSITE has a map past its eleven");
	}
	CASE("entries")
	{
		/* (each Digsite map's list and entry, as the Map screen finds the
		map used last: custom_edition_maps_entry) */
		short index;

		for (index = 0; index < NUMBER_OF_DIGSITE_MAPS; index++)
		{
			boolean unearthed;
			short found = digsite_entry(index, &unearthed);

			CHECK(custom_edition_maps_digsite_display_index(unearthed, found) == FIRST_DIGSITE_DISPLAY_INDEX + index,
				"%s found at %s's %d", digsite_maps[index].file, unearthed ? "UNEARTHED" : "DIGSITE", found);
		}
	}
	CASE("files")
	{
		/* (the maps whose HUD the high-res HUD draws as Halo PC's maps',
		custom_edition_cache.c: UNEARTHED's files, in digsite_maps alone) */
		CHECK(custom_edition_maps_unearthed_file("d:\\digsite_maps\\abyss.map") &&
			custom_edition_maps_unearthed_file("d:\\Digsite_Maps\\RuinedPain.MAP") &&
			custom_edition_maps_unearthed_file("d:\\digsite_maps\\anxiety.map"), "an UNEARTHED file not known");
		CHECK(!custom_edition_maps_unearthed_file("d:\\digsite_maps\\spasm.map") &&
			!custom_edition_maps_unearthed_file("d:\\custom_maps\\abyss.map") &&
			!custom_edition_maps_unearthed_file("d:\\multi_maps_x\\abyss.map") && /* (as long a folder) */
			!custom_edition_maps_unearthed_file("d:\\digsite_maps\\abyss_2.map") &&
			!custom_edition_maps_unearthed_file("d:\\digsite_maps\\abys.map") &&
			!custom_edition_maps_unearthed_file(NULL), "another file taken for UNEARTHED's");
	}
	return 0;
}
