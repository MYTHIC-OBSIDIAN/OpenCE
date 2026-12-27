"""A client takes a host's Custom Edition level with punctuation in its file name, and refuses what reads as a
path or a Windows device (network_client_manager.c's network_game_client_map_name_is_valid, map_share_files.c's
map_share_name_safe)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["punctuation", "unsafe", "xbox"]
CONTROLS = [
    # (the Xbox's characters for a Custom Edition level, as before)
    ("punctuation", "\tif (custom_edition_level_name(map_name))\n\t{", "\tif (0)\n\t{"),
    # (its file name not checked)
    ("unsafe", "&&\n\t\t\tmap_share_name_safe(map_name + sizeof(CUSTOM_EDITION_LEVEL_NAME_PREFIX) - 1);", ";"),
    ("unsafe", "return csstrlen(map_name) <= CUSTOM_EDITION_MAXIMUM_LEVEL_NAME_LENGTH &&", "return"),
]


def generated(fault=None):
    share = read("port/linux/game/map_share_files.c")
    code = "\n".join([
        function(read("port/linux/game/custom_edition_cache.c"), "custom_edition_level_name"),
        function(share, "name_device"),
        function(share, "map_share_name_safe"),
        function(read("source/networking/network_client_manager.c"), "network_game_client_map_name_is_valid"),
    ])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("client_map_name", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case, old, new", CONTROLS)
def test_negative_control(case, old, new):
    status, output = run(build("client_map_name", generated((old, new))), case)
    assert status == CHECK_FAILED, output
