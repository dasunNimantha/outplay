#!/usr/bin/env python3
"""What the viewer asks for while a file plays, and files that change or break part-way: the real player
(build-host/player_script) over a stand-in pipeline that keeps time.

    python3 tests/player_requests.py build-host/player_script build-host/player_harness

Exit code 77 (ctest's "skipped") when there is no ffmpeg."""
import http.server
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

SKIPPED = 77
PLAYING, ENDED = 1, 2
SUBTITLES = ''.join(f'{n + 1}\n00:00:{n:02},000 --> 00:00:{n:02},900\nLine {n}\n\n' for n in range(1, 20))
X264 = ['-c:v', 'libx264', '-preset', 'ultrafast', '-pix_fmt', 'yuv420p', '-g', '25']

failures = []


def check(case, condition, what):
    if not condition:
        failures.append(f'{case}: {what}')
        print(f'FAIL {case}: {what}')


def video(seconds):
    return ['-f', 'lavfi', '-i', f'testsrc2=size=320x180:rate=25:duration={seconds}']


def tone(rate, seconds=3):
    return ['-f', 'lavfi', '-i', f'sine=frequency=440:sample_rate={rate}:duration={seconds}']


def make_clips(ffmpeg, folder):
    def make(name, *arguments):
        subprocess.run([ffmpeg, '-v', 'error', '-y', *arguments, name], cwd=folder, check=True)

    def join(name, *parts):
        with open(os.path.join(folder, name), 'wb') as joined:
            for part in parts:
                with open(os.path.join(folder, part), 'rb') as source:
                    joined.write(source.read())

    for name, encoding in (('embedded.srt', 'utf-8'), ('wide.srt', 'utf-16')):
        with open(os.path.join(folder, name), 'w', encoding=encoding) as f:
            f.write(SUBTITLES)
    make('film.mkv', *video(20), '-i', 'embedded.srt', *X264, '-c:s', 'srt')
    make('wide.mkv', *video(3), *X264)
    make('stereo.mp3', *tone(44100), '-ac', '2', '-c:a', 'libmp3lame')
    make('mono.mp3', *tone(44100), '-ac', '1', '-c:a', 'libmp3lame')
    make('slow.mp3', *tone(22050), '-ac', '2', '-c:a', 'libmp3lame')
    join('stereo-then-mono.mp3', 'stereo.mp3', 'mono.mp3')
    join('rate-change.mp3', 'stereo.mp3', 'slow.mp3')


def run(program, folder, *arguments):
    environment = dict(os.environ, SDL_AUDIODRIVER='dummy')
    return subprocess.run([program, *arguments], cwd=folder, env=environment, capture_output=True, text=True, timeout=60)


def shows(result):
    return [dict(re.findall(r'(\w+)=(\S*)', line)) for line in result.stdout.splitlines() if line.startswith('show ')]


def loads(result):
    return sum(line.startswith('load ') for line in result.stdout.splitlines())


def sound_changes(harness, folder, name):
    """Six seconds, whatever the second half is made of."""
    started = time.monotonic()
    result = run(harness, folder, name)
    took = time.monotonic() - started
    check(name, result.returncode == 0, f'plays to the end (exit {result.returncode})')
    check(name, 5.5 < took < 8, f'at the right speed: 6 s of sound took {took:.1f} s')


def subtitles_while_paused(script, folder):
    case = 'subtitles while paused'
    result = run(script, folder, 'film.mkv', 'wait:1500', 'pause', 'wait:700', 'subtitle:-1', 'wait:200', 'show', 'subtitle:0',
                 'wait:200', 'show', 'pause', 'wait:1500', 'show')
    seen = shows(result)
    check(case, len(seen) == 3, f'runs through ({result.returncode})')
    if len(seen) == 3:
        check(case, seen[0]['subtitle'] == '-1', 'off takes effect at once')
        check(case, seen[1]['subtitle'] == '0', 'so does a track')
        check(case, int(seen[2]['position']) > int(seen[1]['position']) + 800, f'it plays on after resuming: {seen}')


class NoRangesHandler(http.server.BaseHTTPRequestHandler):
    """Always sends the file from its start, like a server that can't seek."""

    def do_GET(self):
        with open(os.path.join(self.server.folder, 'film.mkv'), 'rb') as f:
            content = f.read()
        self.send_response(200)
        self.send_header('Content-Length', str(len(content)))
        self.end_headers()
        try:
            self.wfile.write(content)
        except OSError:
            pass

    def log_message(self, *arguments):
        pass


def late_seek(script, folder):
    case = 'seek that lands late'
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), NoRangesHandler)
    server.folder = folder
    threading.Thread(target=server.serve_forever, daemon=True).start()
    result = run(script, folder, f'http://127.0.0.1:{server.server_port}/film.mkv', 'wait:7000', 'show', 'seek:2000', 'wait:2000', 'show',
                 'wait:1000', 'show')
    server.shutdown()
    seen = shows(result)
    check(case, len(seen) == 3, f'runs through ({result.returncode})')
    if len(seen) == 3:
        check(case, seen[1]['seeking'] == '0', f'the seek ends: {seen}')
        check(case, int(seen[2]['position']) > int(seen[1]['position']) + 500, f'the position moves on: {seen}')


def closed_while_stuck(script, folder):
    """A file whose reads hang is closed, another is opened, then the read returns."""
    case = 'closed while its read hangs'
    fifo = os.path.join(folder, 'stuck.mkv')
    os.mkfifo(fifo)
    with open(os.path.join(folder, 'film.mkv'), 'rb') as f:
        content = f.read()
    # all but the end of the first picture: the read that hangs is the one the decoder's load waits for
    first_packet = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v', '-read_intervals', '%+#1', '-show_entries',
                                   'packet=pos,size', '-of', 'default=nk=1:nw=1', 'film.mkv'], cwd=folder, capture_output=True,
                                  text=True, check=True).stdout.split()
    stall_at = sum(int(number) for number in first_packet[:2]) - 10

    def dribble():
        try:
            with open(fifo, 'wb', buffering=0) as pipe:
                pipe.write(content[:stall_at])
                time.sleep(3)
                pipe.write(content[stall_at:])
        except OSError:
            pass

    threading.Thread(target=dribble, daemon=True).start()
    result = run(script, folder, 'stuck.mkv', 'wait:700', 'close', 'open:film.mkv', 'wait:3000', 'show')
    seen = shows(result)
    check(case, len(seen) == 1 and seen[0]['state'] == str(PLAYING), f'the next file plays: {seen}')
    check(case, loads(result) == 1, f'only the next file loads the decoder, not {loads(result)}')


def closed_while_reconnecting(script, folder):
    case = 'closed while reconnecting'
    result = run(script, folder, 'http://127.0.0.1:9/film.mkv', 'wait:300', 'close')
    closed = re.search(r'closed ms=(\d+)', result.stdout)
    check(case, closed and int(closed.group(1)) < 200, f'closes at once: {result.stdout.strip()}')


def wide_subtitles(script, folder):
    shutil.copy(os.path.join(folder, 'wide.srt'), os.path.join(folder, 'wide.en.srt'))
    os.remove(os.path.join(folder, 'wide.srt'))
    seen = shows(run(script, folder, os.path.join(folder, 'wide.mkv'), 'wait:800', 'show'))
    check('UTF-16 subtitles', seen and seen[0]['subtitles'] == '1', f'are offered: {seen}')


def main():
    script, harness = (os.path.abspath(path) for path in sys.argv[1:3])
    ffmpeg = shutil.which('ffmpeg')
    if not ffmpeg:
        print('no ffmpeg command: skipped')
        return SKIPPED
    with tempfile.TemporaryDirectory(prefix='outplay-requests-') as folder:
        make_clips(ffmpeg, folder)
        cases = [lambda: sound_changes(harness, folder, 'stereo-then-mono.mp3'), lambda: sound_changes(harness, folder, 'rate-change.mp3'),
                 lambda: subtitles_while_paused(script, folder), lambda: late_seek(script, folder),
                 lambda: closed_while_stuck(script, folder), lambda: closed_while_reconnecting(script, folder),
                 lambda: wide_subtitles(script, folder)]
        with ThreadPoolExecutor(4) as pool: # mostly waiting for playback
            for running in [pool.submit(case) for case in cases]:
                running.result()
    print(f'{len(failures)} failed' if failures else 'player request tests passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
