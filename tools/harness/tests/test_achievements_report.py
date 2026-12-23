"""Each profile's report of its achievements (achievements.c's achievements_report): a file for every profile that
reads, its name one Windows can keep, its totals, and a line for every achievement from the profile's log, written
again as the game closes; and the game's list the same as the companion program's (tools/achievements/Data.cs)."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run

CASES = ["files", "list", "header", "closed", "off"]


def generated(fault=None):
    source = read("port/linux/game/achievements.c")
    text = "".join(re.search(r"^#define " + name + r" .*\n", source, re.M).group(0) for name in (
        "ACHIEVEMENTS_REPORT_GAME_FILE", "ACHIEVEMENTS_REPORT_GAME", "ACHIEVEMENTS_REPORT_PROFILES",
        "ACHIEVEMENTS_REPORT_SIZE"))
    start = source.index("struct achievement_definition\n{")
    text += source[start:source.index("};", start) + 2] + "\n"
    start = source.index("static struct achievement_definition const achievement_definitions[] =")
    text += source[start:source.index("};", start) + 2] + "\n"
    start = source.index("/* the reports written last,")
    text += source[start:source.index("} achievements_reports;", start) + len("} achievements_reports;")] + "\n"
    text += "\n".join(function(source, name) for name in (
        "achievements_report_time", "achievements_report_append", "achievements_report_file",
        "achievements_report_write_profile", "achievements_report_at_exit", "achievements_report"))
    if fault:
        text = mutated(text, *fault)
    return (("under_test.inc", text),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("achievements_report", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case, fault", [
    # (a profile that does not read reported)
    ("files", ("if (!((unsigned long)indices[index] & 0x80000000UL))", "if (0)")),
    # (a character Windows refuses kept in the file's name)
    ("files", ('strchr("\\\\/:*?\\"<>|", character)', "0")),
    # (an achievement's later record taken for when it was unlocked)
    ("list", ("&& !unlocked[number])", ")")),
    # (a level finished counted as an achievement)
    ("header", ("if (number >= 1 && number <= (long)NUMBEROF(achievement_definitions) && !unlocked[number])",
                "if (((number >= 1 && number <= (long)NUMBEROF(achievement_definitions)) || (number >= 100 && "
                "(number = 2))) && !unlocked[number])")),
    # (not written again as the game closes)
    ("closed", ("atexit(achievements_report_at_exit);", ";")),
    ("off", ("if (!achievements_on())\n\t\treturn;", "")),
])
def test_negative_control(case, fault):
    status, output = run(build("achievements_report", generated(fault)), case)
    assert status == CHECK_FAILED, output


def test_list_is_the_companion_programs():
    """The game's names, descriptions and gamerscores are Data.cs's, in its order."""
    program = re.findall(r'A\((\d+), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)", (\d+)\)',
                         read("tools/achievements/Data.cs"))
    source = read("port/linux/game/achievements.c")
    start = source.index("static struct achievement_definition const achievement_definitions[] =")
    game = re.findall(r'\{ "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)", (\d+) \}',
                      source[start:source.index("};", start)])
    assert [(name, description, score) for _, name, description, score in program] == game
    assert [int(number) for number, *_ in program] == list(range(1, len(game) + 1))
