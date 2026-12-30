"""Compare scheduled rendering against explicit light and dark modes."""
from pathlib import Path
import sys
import tempfile

from stable_pages_power_stats import run_case
from epub_image_grayscale import crop

root = Path(tempfile.mkdtemp(prefix='night-schedule-'))
print(root, flush=True)


def body(name, dark, scheduled, start=0, end=0):
    _, _, pictures = run_case(Path(sys.argv[1]).resolve(), root, name,
                              settings={'darkMode': dark, 'nightSchedule': scheduled,
                                        'nightStart': start, 'nightEnd': end},
                              events='5000:QUIT', captures={'page': 4000})
    return crop(pictures['page'], 0, 0, 480, 710)


light = body('light', 0, 0)
dark = body('dark', 1, 0)
assert light != dark
assert body('equal', 0, 1, 8, 8) == light
# The two complementary windows cover all local hours regardless of timezone.
assert {tuple(body('early', 0, 1, 0, 12)), tuple(body('late', 0, 1, 12, 0))} == {tuple(light), tuple(dark)}
print('PASS scheduled light and dark reader output')
