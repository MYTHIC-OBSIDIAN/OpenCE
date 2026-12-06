"""A Custom Edition map's HUD placements as it loads (cache_file_formats.c), as Halo PC scales them: an element's high
resolution flag halves it, its bitmap's force high resolution flag asks the same, and its bitmap's half HUD scale flag
halves it again (both bitmap flags, Halo PC's own maps' and the halopc-restored HUD's: a quarter; Digsite's half-flagged
sheets on flagged elements: a quarter). A crosshair's or overlay's item takes its bitmap's flags alone, and keeps its
own flag; an element's is cleared, so nothing halves it again."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run

CASES = ['stock', 'half', 'force', 'both', 'items']
DEFINES = ['HUD_PLACEMENT_WIDTH_SCALE_OFFSET', 'HUD_PLACEMENT_HEIGHT_SCALE_OFFSET', 'HUD_PLACEMENT_SCALING_FLAGS_OFFSET',
           'HUD_SCALING_USE_HIGH_RESOLUTION_SCALE_BIT', 'HUD_BITMAP_HALF_SCALE', 'HUD_BITMAP_FORCE_HIGH_RESOLUTION']


def generated(fault=None):
    source = read('port/linux/game/cache_file_formats.c')
    lines = [line for line in source.splitlines() if any(line.startswith(f'#define {name} ') for name in DEFINES)]
    assert len(lines) == len(DEFINES), lines
    code = '\n'.join(lines + [function(source, name) for name in (
        'read_u16', 'read_u32', 'read_f32', 'write_u16', 'write_u32', 'write_f32', 'flag_is_set',
        'hud_placement_convert')])
    if fault:
        code = mutated(code, *fault)
    return (('under_test.inc', code),)


@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('custom_edition_hud_placement', generated()), case)
    assert status == 0, output


@pytest.mark.parametrize('case, fault', [
    # (the half flag not read)
    ('half', ('((bitmap_flags & HUD_BITMAP_HALF_SCALE) ? 0.5f : 1.0f)', '1.0f')),
    # (the flags and the element's flag halving once between them: Digsite's counters at twice their size)
    ('half', ('(high_resolution ? 0.5f : 1.0f) * ((bitmap_flags & HUD_BITMAP_HALF_SCALE) ? 0.5f : 1.0f)',
              '((high_resolution || (bitmap_flags & HUD_BITMAP_HALF_SCALE)) ? 0.5f : 1.0f)')),
    # (the force flag not read)
    ('force', (' ||\n\t\t(bitmap_flags & HUD_BITMAP_FORCE_HIGH_RESOLUTION)', '')),
    ('both', (' ||\n\t\t(bitmap_flags & HUD_BITMAP_FORCE_HIGH_RESOLUTION)', '')),
    # (an item halved by its placement's flag)
    ('items', ('(reads_placement_flag && flag_is_set(', '(flag_is_set(')),
    # (an item's flag cleared)
    ('items', ('\tif (reads_placement_flag)\n', '\tif (1)\n')),
])
def test_negative_control(case, fault):
    status, output = run(build('custom_edition_hud_placement', generated(fault)), case)
    assert status == CHECK_FAILED, output
