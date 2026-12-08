"""The Map screen's UNEARTHED and DIGSITE lists (custom_edition_maps.c): Abyss, Anxiety, Ruined Pain, Swamp Thing,
Tutorial and Underground in UNEARTHED, in that (alphabetical) order, the other eleven Digsite maps in DIGSITE, in digsite_maps' order, every one
keeping its display index, and each map found again in its list."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run

CASES = ["unearthed", "digsite", "entries", "files"]


def generated(fault=None):
    maps = read("port/linux/game/custom_edition_maps.c")
    config = "".join(f"#define {name} {constant(maps, name)}\n"
                     for name in ("FIRST_DIGSITE_DISPLAY_INDEX", "NUMBER_OF_DIGSITE_MAPS"))
    config += next(line for line in read("port/linux/game/custom_edition_cache.h").splitlines()
                   if line.startswith("#define CUSTOM_EDITION_DIGSITE_MAP_DIRECTORY ")) + "\n"
    end = maps.index("} const digsite_maps[NUMBER_OF_DIGSITE_MAPS] =")
    start = maps.rindex("static struct\n{\n\tchar const *file;", 0, end)
    text = maps[start:maps.index("};", end) + 2] + "\n"
    start = maps.index("static char const *const unearthed_maps[] =")
    text += maps[start:maps.index("};", start) + 2] + "\n"
    text += "\n".join(function(maps, name) for name in (
        "unearthed_entry", "digsite_entry", "custom_edition_maps_digsite_count", "custom_edition_maps_unearthed_file",
        "custom_edition_maps_digsite_display_index"))
    if fault:
        text = mutated(text, *fault)
    return (("config.inc", config), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("unearthed_maps", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case, fault", [
    # (a map of UNEARTHED left in DIGSITE too)
    ("digsite", ("\t\tif (unearthed_entry(index) == NONE)\n\t\t\tentry++;", "\t\tentry++;")),
    # (UNEARTHED out of alphabetical order)
    ("unearthed", ('"abyss", "anxiety", "ruinedpain", "swampthing", "tutorial", "underground"',
                   '"abyss", "underground", "ruinedpain", "tutorial", "swampthing", "anxiety"')),
    # (a file of another folder, or of another name beginning as one's, taken for UNEARTHED's)
    ("files", ("if (!path || _strnicmp(path, CUSTOM_EDITION_DIGSITE_MAP_DIRECTORY, folder_length))",
               "if (!path)")),
    ("files", ('!_stricmp(path + length, ".map")', '1')),
    # (the list's entry for the wrong list)
    ("entries", ("&& in_unearthed == unearthed", "")),
])
def test_negative_control(case, fault):
    status, output = run(build("unearthed_maps", generated(fault)), case)
    assert status == CHECK_FAILED, output
