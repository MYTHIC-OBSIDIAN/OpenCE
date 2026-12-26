"""The settings menu's and Edit Multiplayer Gametype's OK pictures follow
display.intro (menu_functions.c's profile_ok_picture, gametype_ok_picture),
and the Multiplayer menu's INTERNET picture with PLATFORM "pc" is the painted
Spartans with HIGH-RES TEXT on (multiplayer_picture)."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run

NAMES = ('ok_picture_xbox', 'profile_platform_picture', 'profile_ok_picture', 'gametype_ok_picture', 'multiplayer_picture',
         'profile_gamepad_layout')


def generated(fault=None):
    text = read('port/linux/game/menu_functions.c')
    defines = '\n'.join(line for line in text.splitlines()
                        if line.startswith(('#define PROFILE_', '#define GAMETYPE_', '#define MULTIPLAYER_')))
    code = defines + '\n' + '\n'.join(function(text, name) for name in NAMES)
    if fault:
        code = mutated(code, *fault)
    return (('under_test.inc', code),)


@pytest.mark.parametrize('case', ['profile', 'gametype', 'gamepads', 'multiplayer'])
def test_case(case):
    status, output = run(build('ok_pictures', generated()), case)
    assert status == 0, output


@pytest.mark.parametrize('fault,case', [
    (('xbox_platform ? PROFILE_XBOX_OK_FRAME : PROFILE_OK_FRAME', 'PROFILE_OK_FRAME'), 'profile'),
    (('if (frame != PROFILE_OK_FRAME && frame != PROFILE_XBOX_OK_FRAME)\n\t\t\trow_frame = frame;',
      'row_frame = frame;'), 'profile'),
    # (the rows' Xbox pictures whatever PLATFORM is, or never; CONTROLS
    # SETUP's pair left out)
    (('profile_pictures[index][xbox_platform];', 'profile_pictures[index][1];'), 'profile'),
    (('profile_pictures[index][xbox_platform];', 'profile_pictures[index][0];'), 'profile'),
    (('\t\t{ PROFILE_CONTROLS_FRAME, PROFILE_XBOX_CONTROLS_FRAME },\n', ''), 'profile'),
    # (gamepads: the layouts' pictures with PLATFORM "pc", or Halo PC's with "xbox")
    (('if (gamepads && !ok_picture_xbox())', 'if (0)'), 'gamepads'),
    (('if (gamepads && !ok_picture_xbox())', 'if (gamepads)'), 'gamepads'),
    # (multiplayer: the Xbox's pictures whatever PLATFORM is, or CREATE
    # GAME's INTERNET left Halo PC's)
    (('\tif (ok_picture_xbox())\n\t{\n\t\tif (frame == MULTIPLAYER_JOIN_INTERNET_FRAME',
      '\tif (1)\n\t{\n\t\tif (frame == MULTIPLAYER_JOIN_INTERNET_FRAME'), 'multiplayer'),
    ((' || frame == MULTIPLAYER_CREATE_INTERNET_FRAME', ''), 'multiplayer'),
    # (the painted Spartans never shown, or whatever HIGH-RES TEXT is)
    (('text_hires_enabled() ?\n\t\t\tMULTIPLAYER_SPARTANS_FRAME :', '0 ?\n\t\t\tMULTIPLAYER_SPARTANS_FRAME :'),
     'multiplayer'),
    (('text_hires_enabled() ?\n\t\t\tMULTIPLAYER_SPARTANS_FRAME :', '1 ?\n\t\t\tMULTIPLAYER_SPARTANS_FRAME :'),
     'multiplayer'),
    # (the Spartans kept with PLATFORM "xbox")
    (('frame == MULTIPLAYER_CREATE_INTERNET_FRAME ||\n\t\t\tframe == MULTIPLAYER_SPARTANS_FRAME)',
      'frame == MULTIPLAYER_CREATE_INTERNET_FRAME)'), 'multiplayer'),
    # (CO-OP's Halo PC picture never shown)
    (('\telse if (frame == MULTIPLAYER_COOP_FRAME)\n\t\tpicture->animation.current_frame_index = MULTIPLAYER_PC_COOP_FRAME;\n', ''),
     'multiplayer'),
    # (Halo PC's picture whatever PLATFORM is; the Xbox's)
    (('gametype_pictures[index][xbox_platform];', 'gametype_pictures[index][0];'), 'gametype'),
    (('gametype_pictures[index][xbox_platform];', 'gametype_pictures[index][1];'), 'gametype'),
    # (GAME OPTIONS' or CHANGE NAME's pair left out)
    (('\t\t{ GAMETYPE_GAME_FRAME, GAMETYPE_XBOX_GAME_FRAME },\n', ''), 'gametype'),
    (('\t\t{ GAMETYPE_NAME_FRAME, GAMETYPE_XBOX_NAME_FRAME },\n', ''), 'gametype'),
])
def test_negative_control(fault, case):
    status, output = run(build('ok_pictures', generated(fault)), case)
    assert status == CHECK_FAILED, output
