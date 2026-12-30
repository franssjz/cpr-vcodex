"""Exercise interrupted SD replacements against a normal X4 simulator build.

Run on Linux with the path to the simulator executable. Each run keeps its
own disposable card and boot logs in the system temporary directory.
"""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from stable_pages_power_stats import make_book


def boot(program, root, name):
    state = root / '.crosspoint' / 'state.json'
    state.write_text(json.dumps({
        'openEpubPath': '/test.epub', 'lastSleepFromReader': True,
        'readerActivityLoadCount': 0, 'showBootScreen': False,
    }))
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER='dummy', SDL_RENDER_DRIVER='software',
               CROSSPOINT_SIM_SD=str(root),
               CROSSPOINT_SIM_INPUT_SCRIPT='2600:POWER:80;4200:BACK;5600:QUIT')
    path = root / f'{name}.log'
    with path.open('w') as output:
        subprocess.run([str(program)], env=env, stdout=output, stderr=subprocess.STDOUT,
                       check=True, timeout=25)
    log = path.read_text(errors='replace')
    assert 'Entering activity: EpubReader' in log, name
    return log


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('program', type=Path)
    program = parser.parse_args().program.resolve()
    root = Path(tempfile.mkdtemp(prefix='interrupted-save-')).resolve()
    print(f'Artifacts: {root}', flush=True)
    store = root / '.crosspoint'
    store.mkdir()
    make_book(root / 'test.epub', 'valid')
    settings = store / 'settings.json'
    settings.write_text(json.dumps({
        'language': 'EN', 'fontSize': 18, 'uiTheme': 1, 'fontSizeSchemaVersion': 3,
        'stablePageNumbers': 1, 'shortPwrBtn': 2, 'displayDay': 0, 'tiltPageTurn': 3,
    }))
    boot(program, root, 'initial')
    progress, = store.rglob('epub_progress.bin')
    saved = progress.read_bytes()
    assert len(saved) == 10 and int.from_bytes(saved[2:4], 'little') == 1

    # Simulate the gap after moving the old file and before installing its replacement.
    for path in (progress, settings):
        path.rename(path.with_name(path.name + '.prev'))
    (store / 'settings.json.tmp').write_bytes(b'{')
    assert 'Loaded cache: 0, 1' in boot(program, root, 'recover')
    assert json.loads(settings.read_text())['tiltPageTurn'] == 3
    assert len(progress.read_bytes()) == 10

    # A short record must survive even a page turn and a normal reader exit.
    progress.write_bytes(b'bad')
    assert 'Progress unreadable' in boot(program, root, 'truncated')
    assert progress.read_bytes() == b'bad'
    print('PASS settings and progress restored, unreadable progress preserved')


if __name__ == '__main__':
    main()
