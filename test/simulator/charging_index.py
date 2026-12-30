"""Exercise the always-connected X4 simulator with disposable SD roots."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from stable_pages_power_stats import make_book

root = Path(tempfile.mkdtemp(prefix='charging-index-'))
print(root, flush=True)
for enabled in (1, 0):
    sd = root / str(enabled)
    store = sd / '.crosspoint'
    store.mkdir(parents=True)
    make_book(sd / 'book.epub', 'valid')
    (store / 'settings.json').write_text(json.dumps({
        'language': 'EN', 'uiTheme': 1, 'uiThemeSchemaVersion': 3, 'indexCharging': enabled,
        'libraryUseMetadata': 1, 'displayDay': 0, 'readingStatsAutoBackup': 0,
    }))
    (store / 'state.json').write_text(json.dumps({
        'openEpubPath': '', 'lastSleepFromReader': False, 'showBootScreen': False,
    }))
    (store / 'recent.json').write_text(json.dumps({
        'formatVersion': 2, 'books': [{'path': '/book.epub', 'title': 'Charging book', 'author': 'Fixture'}],
    }))
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER='dummy', SDL_RENDER_DRIVER='software', CROSSPOINT_SIM_SD=str(sd),
               CROSSPOINT_SIM_INPUT_SCRIPT='23000:QUIT')
    with (sd / 'run.log').open('w') as log:
        subprocess.run([sys.argv[1]], env=env, stdout=log, stderr=subprocess.STDOUT, timeout=40, check=True)
    assert (store / 'library.idx').exists() == bool(enabled)
    assert not list(store.rglob('epub_progress.bin'))
    assert not (store / 'library.new').exists()
    if enabled:
        assert list(store.rglob('book.bin'))
    print('PASS charging index enabled =', enabled, flush=True)
