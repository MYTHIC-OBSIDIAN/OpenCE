/*
DIGSITE_MAPS.C (test)

The Map screen's DIGSITE list (custom_edition_maps.c): the 17 Digsite maps
keep their display indices (0x6800 + their digsite_maps index) and are
listed by their names A to Z (Anxiety, added last, after Abyss); and the
maps converted from MCC are known by their files. test_digsite_maps.py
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

/* the list's entry's file name, or "" */
static char const *entry_file(short entry)
{
	short display_index = custom_edition_maps_digsite_display_index(entry);

	return display_index == NONE ? "" : digsite_maps[display_index - FIRST_DIGSITE_DISPLAY_INDEX].file;
}

int main(int argc, char **argv)
{
	char const *case_name = argv[1];
	static char const *const digsite_order_files[] = { "abyss", "anxiety", "b20", "city", "destructo", "dusk",
		"indoor", "m1_assault", "m1_defense", "m1_exploration_moonbase", "ruinedpain", "spacestation", "spasm",
		"swamp", "swampthing", "tutorial", "underground" };
	short entry;

	(void)argc;
	CASE("digsite")
	{
		CHECK(custom_edition_maps_digsite_count() == 17, "DIGSITE has %d maps", custom_edition_maps_digsite_count());
		for (entry = 0; entry < 17; entry++)
			CHECK(!strcmp(entry_file(entry), digsite_order_files[entry]), "DIGSITE's %d is %s", entry, entry_file(entry));
		CHECK(custom_edition_maps_digsite_display_index(17) == NONE &&
			custom_edition_maps_digsite_display_index(-1) == NONE, "DIGSITE has a map past its seventeen");
		/* (the maps keep their display indices: Abyss's the first, Anxiety's
		the last) */
		CHECK(custom_edition_maps_digsite_display_index(0) == FIRST_DIGSITE_DISPLAY_INDEX &&
			custom_edition_maps_digsite_display_index(1) == FIRST_DIGSITE_DISPLAY_INDEX + 16,
			"a Digsite map's display index moved");
	}
	CASE("entries")
	{
		/* (each Digsite map's entry, as the Map screen finds the map used
		last: custom_edition_maps_entry) */
		short index;

		for (index = 0; index < NUMBER_OF_DIGSITE_MAPS; index++)
		{
			short found = digsite_entry(index);

			CHECK(custom_edition_maps_digsite_display_index(found) == FIRST_DIGSITE_DISPLAY_INDEX + index,
				"%s found at DIGSITE's %d", digsite_maps[index].file, found);
		}
	}
	CASE("files")
	{
		/* (the maps whose HUD the high-res HUD draws as Custom Edition's
		stock sheets', custom_edition_cache.c: the converted maps' files, in
		digsite_maps alone) */
		CHECK(custom_edition_maps_converted_file("d:\\digsite_maps\\abyss.map") &&
			custom_edition_maps_converted_file("d:\\Digsite_Maps\\RuinedPain.MAP") &&
			custom_edition_maps_converted_file("d:\\digsite_maps\\swampthing.map"), "a converted map's file not known");
		CHECK(!custom_edition_maps_converted_file("d:\\digsite_maps\\spasm.map") &&
			!custom_edition_maps_converted_file("d:\\custom_maps\\abyss.map") &&
			!custom_edition_maps_converted_file("d:\\multi_maps_x\\abyss.map") && /* (as long a folder) */
			!custom_edition_maps_converted_file("d:\\digsite_maps\\abyss_2.map") &&
			!custom_edition_maps_converted_file("d:\\digsite_maps\\abys.map") &&
			!custom_edition_maps_converted_file(NULL), "another file taken for a converted map's");
	}
	return 0;
}
