"""Exercise the X4 Pro SDL input profile on an isolated simulated card."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import tempfile

from stable_pages_power_stats import run_case


def exercise(program, root, name, events, pages, settings=None, expect=None, captures=None):
    config = dict(pageTurnGesture=0, previousPageGesture=0, doubleClickPwrLight=1,
                  homeButtonLongPressAction=9, readerMenuStyle=1)
    config.update(settings or {})
    sd, log, pictures = run_case(program, root, name, settings=config, events=events,
                                 captures=captures or {'last': 4200})
    assert 'Device: xteink_x4_pro' in log, 'Run the X4 Pro profile'
    actual = [int(p) for p in re.findall(r'Progress saved: Chapter 0, Page (\d+),', log)]
    assert actual == pages, (name, actual, pages)
    assert 'Entering activity: Sleep' not in log, name
    saved = json.loads((sd / '.crosspoint/settings.json').read_text())
    for key, value in (expect or {}).items():
        assert saved[key] == value, (name, key, saved[key], value)
    assert len(pictures) == len(captures or {'last': 4200}), name
    return log, pictures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('program', type=Path)
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix='pro-input-'))
    print('Artifacts:', root, flush=True)

    def check(case):
        name = case[0]
        log, pictures = exercise(args.program.resolve(), root, *case)
        if name.startswith('panel-shortcut-'):
            assert log.count('Frontlight toggled off') == 1, name
            assert log.count('Entering activity: FrontlightPanel') == 2, name
            assert pictures['on'] != pictures['off'] == pictures['reopened'], name
        elif name.startswith('double-'):
            assert log.count('Frontlight toggled on') == 1, name
            assert 'Manual screen refresh triggered' not in log and 'Entering activity: Home' not in log, name
            assert 'Entering activity: ReadingStats' not in log, name
            assert 'Entering activity: Footnote' not in log, name
        else:
            assert 'Frontlight toggled' not in log, name
        if name in ('turns', 'home-menu'):
            assert pictures['start'] != pictures['menu'], name
            assert 'Entering activity: Home' in log, name
        if name == 'night':
            assert pictures['light'] == pictures['restored'], name
            for y in (21, 508, 700):
                assert pictures['light'][y] != pictures['dark'][y], (name, y)
        if name in ('panel', 'rotate', 'night'):
            assert log.count('Entering activity: FrontlightPanel') == 1, name
            assert 'Exiting activity: FrontlightPanel' in log, name
        if name == 'hold':
            assert log.count('Entering activity: ReadingStats') == 1
        return name

    cases = [
        ('single', '2400:POWER:70;4700:QUIT', [0, 1]),
        ('medium', '2400:POWER:350;4700:QUIT', [0, 1]),
        ('disabled', '2400:POWER:70;2660:POWER:70;4700:QUIT', [0, 1, 2], {'doubleClickPwrLight': 0}),
        ('hold', '2400:POWER:70;2660:POWER:760;4700:QUIT', [0], {'shortPwrBtn': 1}),
        ('double-home', '2400:HOME:70;2650:HOME:70;4700:QUIT', [0], {}, {'frontlightOn': 1}),
        ('home-menu', '2100:HOME:920;4300:HOME:80;6000:QUIT', [0], {}, {},
         {'start': 1550, 'menu': 3700, 'home': 5450}),
        ('turns', '2100:TAP:420,410;3200:SWIPE:420,390,50,390,300;4400:SWIPE:65,390,430,390,280;'
                  '5700:TAP:65,410;6900:TAP:240,400;8100:HOME:90;9800:QUIT', [0, 1, 2, 1, 0], {}, {},
         {'start': 1550, 'menu': 7600, 'home': 9300}),
        ('panel', '2100:SWIPE:240,4,240,290,300;3300:TAP:260,107;4400:TAP:115,215;5500:TAP:353,394;'
                  '6600:TAP:190,550;7800:SWIPE:370,408,98,408,280;9400:QUIT', [0], {},
         {'frontlightOn': 1, 'frontlightBrightness': 71, 'frontlightWarmth': 10, 'touchReaderControls': 0},
         {'panel': 6100, 'page': 8800}),
        ('night', '2000:SWIPE:230,4,230,285,240;3200:TAP:98,297;4500:TAP:108,300;'
                  '5700:TAP:329,311;7300:QUIT', [0], {}, {'darkMode': 0},
                  {'light': 2750, 'dark': 3950, 'restored': 5200}),
        ('rotate', '2100:SWIPE:240,4,240,290,300;3300:TAP:110,405;4500:TAP:230,710;'
                   '5700:SWIPE:630,230,110,230,250;7000:SWIPE:110,230,630,230,250;8600:QUIT',
         [0, 0, 1, 0], {}, {'orientation': 1}, {'rotated': 7900}),
    ]
    for key in ('HOME', 'POWER'):
        cases.append(('panel-shortcut-' + key,
                      '1800:SWIPE:240,4,240,290,300;2800:TAP:260,107;'
                      f'3750:{key}:70;4010:{key}:70;5400:TAP:220,620;6300:SWIPE:240,4,240,290,300;8100:QUIT',
                      [0], {}, {'frontlightOn': 0, 'frontlightBrightness': 71},
                      {'on': 3300, 'off': 4810, 'reopened': 7530}))
    for action in range(7):
        cases.append(('double-' + str(action), '2400:POWER:70;2650:POWER:70;4700:QUIT',
                      [0], {'shortPwrBtn': action}, {'frontlightOn': 1}))
    with ThreadPoolExecutor(max_workers=4) as pool:
        for name in pool.map(check, cases):
            print('PASS', name, flush=True)
    print('PASS', len(cases), 'X4 Pro input scenarios')


if __name__ == '__main__':
    main()
