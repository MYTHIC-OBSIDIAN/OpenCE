"""Halo PC's high resolution HUD bitmaps on Custom Edition maps, by their flags (custom_edition_hud_scale.c): the half HUD
scale flag and the force HUD high resolution scale flag each halve a bitmap, both (Halo PC's own maps' and the
halopc-restored HUD's) a quarter, as the map's placements are scaled as it loads; any other bitmap and any other map's
at its own. The HUD draws the teammate triangle, its gap to their name, the scope's angle ticks and the digits by it,
and the waypoints' arrows, the damage indicators, the message icons and the scope's mask by the same rule
(hud_bitmap_group_halo_pc_scale)."""
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run

CASES = ['no-flags', 'half', 'force', 'both', 'other', 'none', 'xbox-map']


def generated(fault=None):
    source = read('port/linux/game/custom_edition_hud_scale.c')
    code = '\n'.join([
        read('port/linux/game/custom_edition_hud_scale.h'),
        function(source, 'custom_edition_hud_bitmap_scale'),
    ])
    if fault:
        code = mutated(code, *fault)
    return (('under_test.inc', code),)


@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('custom_edition_hud_scale', generated()), case)
    assert status == 0, output


@pytest.mark.parametrize('map_flags, mod_flags, ce, size, refused', [
    (0x80, 0, 1, 1, 0),  # force-flagged map, unflagged replacement
    (0, 0x80, 1, 1, 0),  # unflagged map, force-flagged replacement
    (0x90, 0, 1, 1, 0),  # both flags (a quarter) kept for a same-size replacement
    (0x10, 0, 1, 1, 0),  # the half flag kept for a same-size replacement
    (0, 0, 1, 2, 0),     # twice as many pixels fit at half scale
    (0x80, 0, 1, 2, 1),  # twice a force-flagged map's pixels: no flags give it
    (0x10, 0x80, 0, 1, 0),  # other maps keep the original half-scale rule
])
def test_mod_digit_size(map_flags, mod_flags, ce, size, refused):
    mods = read('port/linux/game/mod_bitmaps.c')
    code = '\n'.join([
        enum_with(mods, '_bitmap_cached_bit'),
        generated()[0][1],
        function(mods, 'mod_bitmaps_map_flags'),
        function(read('port/linux/game/custom_edition_hud_scale.c'), 'custom_edition_hud_digit_scale'),
        *(function(mods, name) for name in ('bitmap_plug', 'bitmap_unplug', 'hud_digits_check')),
    ])
    executable = build('mod_hud_digits', (('under_test.inc', code),))
    subprocess.run([executable, *map(str, (map_flags, mod_flags, ce, size, refused))], check=True, timeout=10)


@pytest.mark.parametrize('case, fault', [
    # (any map's bitmaps scaled: an Xbox map's flags read as Halo PC's)
    ('xbox-map', ('if (!custom_edition_cache_tags_loaded() || bitmap_group_index == NONE)',
        'if (bitmap_group_index == NONE)')),
    # (one flag or the other not read)
    ('half', ('TEST_FLAG(group->flags, CUSTOM_EDITION_BITMAP_HALF_HUD_SCALE_BIT) ? 0.5f', '0 ? 0.5f')),
    ('force', ('TEST_FLAG(group->flags, CUSTOM_EDITION_BITMAP_FORCE_HUD_HIGH_RESOLUTION_SCALE_BIT) ? 0.5f', '0 ? 0.5f')),
    # (the two halving once between them: four times the Xbox's pixels at twice the size)
    ('both', ('(TEST_FLAG(group->flags, CUSTOM_EDITION_BITMAP_HALF_HUD_SCALE_BIT) ? 0.5f : 1.0f) *', '')),
])
def test_negative_control(case, fault):
    status, output = run(build('custom_edition_hud_scale', generated(fault)), case)
    assert status == CHECK_FAILED, output


def test_drawn_by_it():
    """the things the HUD draws from a bitmap alone, and the digits, take the scale"""
    hud = read('source/interface/hud.c')
    nav_points = read('source/interface/hud_nav_points.c')
    assert hud.count('custom_edition_hud_bitmap_scale(interface_get_tag_index(_interface_bitmap_multiplayer_hud))') == 2
    # (and the waypoint's distance: its digits and spacing at half the HUD's scale on a Custom Edition map, as Halo PC
    # draws it, unless its digits' bitmap has the flags, whose scale they take as an element's digits do)
    assert 'FLAG(_hud_draw_halo_pc_waypoint_bit), 0, 0.f);' in nav_points
    # (the waypoints' arrows, the damage indicators, the message icons and the screen effect's mask, the sniper scope's,
    # by the same rule: each flag halves it)
    assert 'scale *= hud_bitmap_group_halo_pc_scale(bitmap_index);' in nav_points
    assert 'scale * hud_bitmap_group_halo_pc_scale(bitmap_group_index),' in read('source/interface/hud_unit.c')
    assert 'bitmap_scale = scale * hud_bitmap_group_halo_pc_scale(bitmap_group_index);' in \
        read('source/interface/hud_messaging.c')
    assert 'real scale = hud_bitmap_group_halo_pc_scale(mask_tag_index);' in read('source/interface/interface.c')
    pc_scale = function(read('source/interface/hud_draw.c'), 'hud_bitmap_group_halo_pc_scale')
    assert '_bitmap_group_half_hud_scale_bit' in pc_scale and '_bitmap_group_force_hud_high_resolution_scale_bit' in pc_scale
    # (the scope's angle ticks, which cover the view from their item's placement: its scale and the bitmap's)
    assert 'inverse_scale = 1.0f / (scale*custom_edition_hud_bitmap_scale(' in read('source/interface/hud_weapon.c')
    # (the digits: the bitmap's scale, or the number's high resolution scale for an unflagged one)
    numbers = function(read('source/interface/hud_draw.c'), 'hud_draw_numbers')
    assert 'custom_edition_hud_digit_scale(hud_number->number_bitmap.index,' in numbers
