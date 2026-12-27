#include "harness.h"
/* A host's map name that a client takes: a Custom Edition level's file name
checked as map sharing checks it, punctuation allowed, nothing that reads as
a path or a Windows device (network_client_manager.c's
network_game_client_map_name_is_valid); the Xbox's scenario paths as before */
#define NUMBEROF(array) (sizeof(array) / sizeof((array)[0]))
#define csstrlen strlen
#define _strnicmp strncasecmp
#include <strings.h>
#define CUSTOM_EDITION_LEVEL_NAME_PREFIX "custom_maps\\"
#define CUSTOM_EDITION_MAXIMUM_LEVEL_NAME_LENGTH 63
#include "under_test.inc"
static boolean valid(char const *name)
{
	return network_game_client_map_name_is_valid(name, (long)strlen(name) + 1);
}
int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	if (0) {
	} else CASE("punctuation") {
		CHECK(valid("custom_maps\\Chester's Map"), "an apostrophe refused");
		CHECK(valid("custom_maps\\[H2]_Lockout"), "brackets refused");
		CHECK(valid("custom_maps\\hang 'em high, v2!"), "punctuation refused");
	} else CASE("unsafe") {
		CHECK(!valid("custom_maps\\..\\maps\\a30"), "a path out of custom_maps taken");
		CHECK(!valid("custom_maps\\a/b"), "a slash taken");
		CHECK(!valid("custom_maps\\con"), "a Windows device taken");
		CHECK(!valid("custom_maps\\what?"), "a character Windows refuses taken");
		CHECK(!valid("custom_maps\\"), "an empty name taken");
		CHECK(!valid("custom_maps\\0123456789012345678901234567890123456789012345678901234567890"),
			"a name past the longest taken");
	} else CASE("xbox") {
		CHECK(valid("levels\\a10\\a10"), "a scenario path refused");
		CHECK(!valid("levels\\a10's\\a10"), "an apostrophe taken outside custom_maps");
		CHECK(!valid("levels\\..\\a10"), "a path out of the maps taken");
	} else return 2;
	return 0;
}
