"""Run with the normal X4 simulator. Keep the SD and logs for inspection."""
import json
import os
import subprocess
from pathlib import Path
import sys
import tempfile

from stable_pages_power_stats import run_case
from epub_image_grayscale import crop, read_bmp

root = Path(tempfile.mkdtemp(prefix='pace-'))
print(root, flush=True)
sd, log, images = run_case(Path(sys.argv[1]).resolve(), root, 'pace',
                           settings={'statusBarTitle': 3, 'fontSize': 14},
                           events='11500:POWER:80;23000:POWER:80;34500:POWER:80;35500:POWER:80;38000:BACK;41500:QUIT',
                           captures={'first': 6000, 'last': 36500})
book = json.loads((sd / '.crosspoint/reading_stats.json').read_text())['books'][0]
print(book, flush=True)
assert book['pacePages'] == 3
assert book['paceWords'] >= 300
assert 29 <= book['paceSeconds'] <= 35
assert book['totalReadingMs'] >= book['paceSeconds'] * 1000
assert len(images) == 2
print('PASS three manual pages and one rapid skip')

# Resume with the saved aggregate. The session-only speed must still be empty.
footers = []
for title in (3, 4, 5, 6):
    store = sd / '.crosspoint'
    settings = json.loads((store / 'settings.json').read_text())
    settings['statusBarTitle'] = title
    (store / 'settings.json').write_text(json.dumps(settings))
    (store / 'state.json').write_text(json.dumps({
        'openEpubPath': '/test.epub', 'lastSleepFromReader': True,
        'readerActivityLoadCount': 0, 'showBootScreen': False,
    }))
    image = sd / f'footer-{title}.bmp'
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER='dummy', SDL_RENDER_DRIVER='software', CROSSPOINT_SIM_SD=str(sd),
               CROSSPOINT_SIM_SCREENSHOTS=f'3000:{image}', CROSSPOINT_SIM_INPUT_SCRIPT='4000:BACK;5300:QUIT')
    with (sd / f'footer-{title}.log').open('w') as stream:
        subprocess.run([sys.argv[1]], env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=20, check=True)
    data = json.loads((store / 'reading_stats.json').read_text())['books'][0]
    for key in ('pacePages', 'paceWords', 'paceSeconds'):
        assert data[key] == book[key], key
    footers.append(crop(read_bmp(image), 0, 734, 300, 800))
assert footers[0] != footers[1], 'book and new session should differ'
assert footers[2] != footers[1], 'chapter estimate missing'
assert footers[3] == footers[1], 'book needs ten minutes of reading'
print('PASS persisted pace and all four footer modes')
