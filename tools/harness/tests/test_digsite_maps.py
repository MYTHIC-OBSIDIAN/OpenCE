"""The Map screen's DIGSITE list (custom_edition_maps.c): the 17 Digsite maps by their names A to Z, every one keeping
its display index, and each map found again in the list; and the Digsite maps converted from MCC known by their
files."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run

CASES = ["digsite", "entries", "files"]


def generated(fault=None):
    maps = read("port/linux/game/custom_edition_maps.c")
    config = "".join(f"#define {name} {constant(maps, name)}\n"
                     for name in ("FIRST_DIGSITE_DISPLAY_INDEX", "NUMBER_OF_DIGSITE_MAPS"))
    config += next(line for line in read("port/linux/game/custom_edition_cache.h").splitlines()
                   if line.startswith("#define CUSTOM_EDITION_DIGSITE_MAP_DIRECTORY ")) + "\n"
    end = maps.index("} const digsite_maps[NUMBER_OF_DIGSITE_MAPS] =")
    start = maps.rindex("static struct\n{\n\tchar const *file;", 0, end)
    text = maps[start:maps.index("};", end) + 2] + "\n"
    for array in ("static short const digsite_order[NUMBER_OF_DIGSITE_MAPS] =",
                  "static char const *const converted_maps[] ="):
        start = maps.index(array)
        text += maps[start:maps.index("};", start) + 2] + "\n"
    text += "\n".join(function(maps, name) for name in (
        "custom_edition_maps_converted_file", "digsite_entry", "custom_edition_maps_digsite_count",
        "custom_edition_maps_digsite_display_index"))
    if fault:
        text = mutated(text, *fault)
    return (("config.inc", config), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("digsite_maps", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case, fault", [
    # (Anxiety listed last, in digsite_maps' order)
    ("digsite", ("\t0, 16, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,",
                 "\t0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,")),
    # (the list's entry read as the map's display index)
    ("entries", ("FIRST_DIGSITE_DISPLAY_INDEX + digsite_order[entry]", "FIRST_DIGSITE_DISPLAY_INDEX + entry")),
    # (a file of another folder, or of another name beginning as one's, taken for a converted map's)
    ("files", ("if (!path || _strnicmp(path, CUSTOM_EDITION_DIGSITE_MAP_DIRECTORY, folder_length))",
               "if (!path)")),
    ("files", ('!_stricmp(path + length, ".map")', '1')),
])
def test_negative_control(case, fault):
    status, output = run(build("digsite_maps", generated(fault)), case)
    assert status == CHECK_FAILED, output
