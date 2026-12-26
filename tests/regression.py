#!/usr/bin/env python3
"""Plays generated clips of each supported kind through the real player (build-host/player_harness,
against tests/fake_pipeline.c) and checks what it sends the TV and what it reports.

    python3 tests/regression.py build-host/player_harness [part ...]

The clips are made with the ffmpeg command (the encoders Ubuntu's ffmpeg has). Exit code 77 (ctest's
"skipped") when there is no ffmpeg."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

SKIPPED = 77
CLIP_SECONDS = 3
PICTURES_IN_CLIP = CLIP_SECONDS * 25
CLOCK_TOLERANCE_MS = 300
STATE_ENDED, STATE_FAILED = 2, 3

VIDEO = ['-f', 'lavfi', '-i', f'testsrc2=size=640x360:rate=25:duration={CLIP_SECONDS}']
SOUND_48K = ['-f', 'lavfi', '-i', f'sine=frequency=440:sample_rate=48000:duration={CLIP_SECONDS}']
SOUND_44K = ['-f', 'lavfi', '-i', f'sine=frequency=440:sample_rate=44100:duration={CLIP_SECONDS}']

# name: ffmpeg arguments after the inputs. Each needs the encoders it names.
CLIPS = {
    'h264-aac.mkv': (VIDEO + SOUND_48K, ['-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-ac', '2']),
    'hevc-ac3.mkv': (VIDEO + SOUND_48K, ['-c:v', 'libx265', '-x265-params', 'log-level=error', '-c:a', 'ac3', '-ac', '6']),
    'vp9-opus.webm': (VIDEO + SOUND_48K, ['-c:v', 'libvpx-vp9', '-deadline', 'realtime', '-c:a', 'libopus']),
    'h264-dts.mkv': (VIDEO + SOUND_48K, ['-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'dca', '-strict', '-2', '-ac', '6']),
    'h264-mp3.mp4': (VIDEO + SOUND_44K, ['-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'libmp3lame']),
    'song.mp3': (SOUND_44K, ['-c:a', 'libmp3lame']),
    'xvid.avi': (VIDEO + SOUND_44K, ['-c:v', 'mpeg4', '-vtag', 'XVID', '-c:a', 'libmp3lame']),
    # B-frames, and a keyframe only at the start (XviD's are often ten seconds apart)
    'xvid-bframes.avi': (VIDEO + SOUND_48K, ['-c:v', 'mpeg4', '-vtag', 'XVID', '-bf', '2', '-g', '300', '-c:a', 'ac3']),
    'xvid-mp2.avi': (VIDEO + SOUND_48K, ['-c:v', 'mpeg4', '-vtag', 'XVID', '-c:a', 'mp2', '-ac', '1', '-b:a', '384k']),
    'divx3.avi': (VIDEO + SOUND_44K, ['-c:v', 'msmpeg4', '-vtag', 'DIV3', '-c:a', 'libmp3lame']),
    'wmv8.wmv': (VIDEO + SOUND_44K, ['-c:v', 'wmv2', '-c:a', 'wmav2', '-ac', '2']),
    'wmv7.wmv': (VIDEO + SOUND_44K, ['-c:v', 'wmv1', '-c:a', 'wmav2', '-ac', '2']),
    'flash.flv': (VIDEO + SOUND_44K, ['-c:v', 'flv', '-c:a', 'libmp3lame']),
    'phone.3gp': (VIDEO + SOUND_48K, ['-vf', 'scale=352:288', '-c:v', 'h263', '-c:a', 'aac']),
    'dvd.mpg': (VIDEO + SOUND_48K, ['-c:v', 'mpeg2video', '-c:a', 'ac3']),
    'mjpeg.avi': (VIDEO + SOUND_44K, ['-c:v', 'mjpeg', '-pix_fmt', 'yuvj420p', '-c:a', 'pcm_s16le']),
    'mpeg1-mp2.mpg': (VIDEO + SOUND_44K, ['-c:v', 'mpeg1video', '-c:a', 'mp2', '-ac', '1', '-b:a', '384k']),
    'mpeg1-mono.mpg': (VIDEO + SOUND_44K, ['-c:v', 'mpeg1video', '-c:a', 'mp2', '-ac', '1', '-b:a', '96k']),
    'mpeg2-mp2.mpg': (VIDEO + SOUND_48K, ['-c:v', 'mpeg2video', '-c:a', 'mp2', '-ac', '2']),
    # 10-bit H.264, which LG's decoders can't play: decoded in software
    # (a keyframe a second: software video seeks to the keyframe before the target)
    'hi10p.mkv': (VIDEO + SOUND_48K, ['-c:v', 'libx264', '-profile:v', 'high10', '-pix_fmt', 'yuv420p10le', '-g', '25',
                                      '-c:a', 'aac']),
    'hi10p-silent.mkv': (VIDEO, ['-c:v', 'libx264', '-profile:v', 'high10', '-pix_fmt', 'yuv420p10le', '-g', '25']),
    # two sound tracks and a subtitle track in the file
    'mpeg4-tracks.mkv': (VIDEO + SOUND_48K + SOUND_48K + ['-i', 'embedded.srt'],
                         ['-map', '0:v', '-map', '1:a', '-map', '2:a', '-map', '3:s', '-c:v', 'mpeg4', '-c:a', 'ac3',
                          '-c:s', 'srt']),
    # sound and subtitles in two languages each, for Settings' preferred languages
    'languages.mkv': (VIDEO + SOUND_48K + SOUND_48K + ['-i', 'embedded.srt', '-i', 'embedded.srt'],
                      ['-map', '0:v', '-map', '1:a', '-map', '2:a', '-map', '3:s', '-map', '4:s', '-c:v', 'libx264',
                       '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-c:s', 'srt', '-metadata:s:a:0', 'language=eng',
                       '-metadata:s:a:1', 'language=jpn', '-metadata:s:s:0', 'language=eng',
                       '-metadata:s:s:1', 'language=spa']),
    # full subtitles and a forced track (foreign-language lines only)
    'forced.mkv': (VIDEO + SOUND_48K + ['-i', 'embedded.srt', '-i', 'embedded.srt'],
                   ['-map', '0:v', '-map', '1:a', '-map', '2:s', '-map', '3:s', '-c:v', 'libx264', '-pix_fmt', 'yuv420p',
                    '-c:a', 'aac', '-c:s', 'srt', '-metadata:s:s:0', 'language=eng', '-metadata:s:s:1', 'language=eng',
                    '-disposition:s:0', '0', '-disposition:s:1', 'forced']),
    # a forced track per dub, listed before the full subtitles
    'forced-dubs.mkv': (VIDEO + SOUND_48K + SOUND_48K + SOUND_48K + ['-i', 'embedded.srt'] * 4,
                        ['-map', '0:v', '-map', '1:a', '-map', '2:a', '-map', '3:a', '-map', '4:s', '-map', '5:s', '-map', '6:s',
                         '-map', '7:s', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-c:s', 'srt',
                         '-metadata:s:a:0', 'language=eng', '-metadata:s:a:1', 'language=spa', '-metadata:s:a:2', 'language=kor',
                         '-metadata:s:s:0', 'language=ara', '-metadata:s:s:1', 'language=spa',
                         '-metadata:s:s:2', 'language=ger', '-metadata:s:s:3', 'language=eng',
                         '-disposition:s:0', 'forced', '-disposition:s:1', 'forced', '-disposition:s:2', '0', '-disposition:s:3', '0']),
}
SUBTITLES = '1\n00:00:01,000 --> 00:00:02,000\nHello\n'

failures = []


def check(case, condition, what):
    if not condition:
        failures.append(f'{case}: {what}')
        print(f'  FAIL {what}')


def make_clips(ffmpeg, folder):
    with open(os.path.join(folder, 'embedded.srt'), 'w') as f:
        f.write(SUBTITLES)
    made = set()
    for name, (inputs, outputs) in CLIPS.items():
        result = subprocess.run([ffmpeg, '-v', 'error', '-y', *inputs, *outputs, name], cwd=folder,
                                capture_output=True, text=True)
        if result.returncode == 0:
            made.add(name)
        else:
            print(f'skipping {name}: ffmpeg could not make it ({result.stderr.strip()[:120]})')
    return made


def play(harness, folder, path, case, **env):
    payload_path = os.path.join(folder, case + '.load.json')
    audio_path = os.path.join(folder, case + '.audio')
    for leftover in (payload_path, audio_path, audio_path + '.pts'):
        if os.path.exists(leftover):
            os.remove(leftover)
    # music plays through SDL off the TV: the dummy driver works without a sound card (CI)
    run_env = dict(os.environ, SDL_AUDIODRIVER=os.environ.get('SDL_AUDIODRIVER', 'dummy'), FAKE_PIPELINE_PAYLOAD=payload_path, FAKE_PIPELINE_AUDIO=audio_path,
                   FAKE_MEDIA_SERVER_DURATION_MS=str(CLIP_SECONDS * 1000), **{k: str(v) for k, v in env.items()})
    result = subprocess.run([harness, path], env=run_env, capture_output=True, text=True, timeout=90)
    report = {'output': result.stdout, 'lines': result.stdout.splitlines(), 'log': result.stderr, 'payload': None,
              'audio': b'', 'pts': []}
    for line in report['lines']:
        if line.startswith('state '):
            report['state'] = int(line.split()[1].rstrip(','))
        elif line.startswith('error: '):
            report['error'] = line[len('error: '):]
        elif line.startswith('video: '):
            report['video'] = line[len('video: '):]
        elif line.startswith('software video: '):
            report['pictures'] = int(line.split()[2])
            report['last_picture'] = line.split()[-1]
        elif line.startswith('audio track playing: '):
            report['audio_playing'] = line[len('audio track playing: '):]
        elif line.startswith('audio tracks '):
            report['audio_tracks'] = int(line.split()[-1])
        elif line.startswith('clock '):
            label, numbers = line[len('clock '):].split(': ')
            player, actual = (int(part.split()[1]) for part in numbers.split(', '))
            report.setdefault('clocks', {})[label] = (player, actual)
    if os.path.exists(payload_path):
        with open(payload_path) as f:
            report['payload'] = json.load(f)
    if os.path.exists(audio_path):
        with open(audio_path, 'rb') as f:
            report['audio'] = f.read()
    if os.path.exists(audio_path + '.pts'):
        with open(audio_path + '.pts') as f:
            report['pts'] = [int(line.split()[0]) for line in f if line.strip()]
    return report


def bufferstream_codecs(payload):
    option = payload['args'][0]['option']
    return payload['args'][0]['mediaTransportType'], option['externalStreamingInfo']['contents']['codec']


def check_bufferstream(case, report, video, audio):
    check(case, report.get('state') == STATE_ENDED, f"plays to the end (state {report.get('state')}, {report.get('error')})")
    check(case, report['payload'] is not None, 'loads the pipeline')
    if report['payload']:
        transport, codecs = bufferstream_codecs(report['payload'])
        check(case, transport == 'BUFFERSTREAM', f'fed as BUFFERSTREAM, not {transport}')
        check(case, codecs.get('video') == video, f"video codec {video}, not {codecs.get('video')}")
        check(case, codecs.get('audio') == audio, f"audio codec {audio}, not {codecs.get('audio')}")


class QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def check_media_server(case, report, video, scheme='file:///'):
    check(case, report.get('state') == STATE_ENDED, f"plays to the end (state {report.get('state')}, {report.get('error')})")
    payload = report['payload']
    check(case, payload is not None and isinstance(payload['args'][0], str), 'loads the file through the media server')
    if payload and isinstance(payload['args'][0], str):
        check(case, payload['args'][0].startswith(scheme), f"a {scheme} address: {payload['args'][0]}")
        check(case, 'windowId' in payload['args'][1]['option'], 'passes the video window')
    check(case, report.get('video') == video, f"reports {video} video, not {report.get('video')}")
    check(case, not report['audio'], 'feeds nothing')


def check_clock(case, report, label):
    clock = report.get('clocks', {}).get(label)
    check(case, clock is not None, f'a clock reading {label}')
    if clock:
        player, actual = clock
        check(case, abs(player - actual) <= CLOCK_TOLERANCE_MS, f'clock {label}: player {player} ms, real {actual} ms')
    return clock


def check_tv_routes(harness, folder, made, run):
    # The hardware route: what the pipeline is told, and the audio it gets.
    for name, video, audio in [('h264-aac.mkv', 'H264', 'AAC'), ('hevc-ac3.mkv', 'H265', 'AC3'),
                               ('vp9-opus.webm', 'VP9', 'OPUS'), ('h264-mp3.mp4', 'H264', 'MP3')]:
        if name in made:
            case, report = run(name)
            check_bufferstream(case, report, video, audio)

    if 'h264-dts.mkv' in made:
        case, report = run('h264-dts.mkv')
        check_bufferstream(case, report, 'H264', 'AC3')
        check(case, 'reencoded 1' in report['output'], 'DTS is re-encoded')
        check(case, report['audio'][:2] == b'\x0b\x77', 'the audio fed is AC3 (sync word 0B77)')
        gaps = [b - a for a, b in zip(report['pts'], report['pts'][1:])]
        check(case, gaps and all(0 < gap <= 100_000_000 for gap in gaps), 'AC3 timestamps rise with no gap over 100 ms')

    if 'h264-aac.mkv' in made:
        with open(os.path.join(folder, 'h264-aac.en.srt'), 'w') as f:
            f.write(SUBTITLES)
        case, report = run('h264-aac.mkv', 'subtitle file')
        check(case, any('(shown)' in line and 'file' in line for line in report['lines']), 'shows the subtitle file')
        check(case, '1.000-2.000 s Hello' in report['output'], 'queues its line at 1-2 s')

    if 'song.mp3' in made:
        case, report = run('song.mp3')
        check(case, report.get('state') == STATE_ENDED, 'plays to the end')
        check(case, 'decoded by Outplay' in report['output'], 'music is decoded in the app')

    if 'h264-aac.mkv' in made:
        case, report = run('h264-aac.mkv', 'no picture', FAKE_PIPELINE_NO_PICTURE=1)
        check(case, report.get('state') == STATE_FAILED and 'no picture' in report.get('error', ''),
              f"a silent decoder is reported ({report.get('error')})")

    # The media server route: older formats in local files.
    for name, video in [('xvid.avi', 'MPEG-4'), ('dvd.mpg', 'MPEG-2'), ('mjpeg.avi', 'MJPEG'),
                        ('mpeg2-mp2.mpg', 'MPEG-2'), ('mpeg1-mono.mpg', 'MPEG-1')]:
        if name in made:
            case, report = run(name)
            check_media_server(case, report, video)
            check_clock(case, report, 'after start')

    # From a DLNA server it opens the address itself; MPEG-4 is decoded here instead.
    server = ThreadingHTTPServer(('127.0.0.1', 0), partial(QuietHandler, directory=folder))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    for name, video in [('dvd.mpg', 'MPEG-2'), ('mjpeg.avi', 'MJPEG'), ('xvid.avi', 'MPEG-4')]:
        if name in made:
            case = f'{name} from a server'
            print(case)
            report = play(harness, folder, f'http://127.0.0.1:{server.server_port}/{name}', case.replace(' ', '-'))
            if video == 'MPEG-4':
                check(case, report.get('state') == STATE_ENDED and report['payload'] is None, 'decoded here, to the end')
            else:
                check_media_server(case, report, video, 'http://')
    server.shutdown()

    if 'xvid.avi' in made:
        odd_folder = os.path.join(folder, 'Old films')
        os.makedirs(odd_folder, exist_ok=True)
        odd_path = os.path.join(odd_folder, 'Ça va #1.avi')
        shutil.copy(os.path.join(folder, 'xvid.avi'), odd_path)
        print('odd file name')
        report = play(harness, folder, odd_path, 'odd-name')
        uri = (report['payload'] or {'args': ['']})['args'][0]
        check('odd file name', uri.endswith('/Old%20films/%C3%87a%20va%20%231.avi'), f'URI percent-encoded: {uri}')
        check('odd file name', report.get('state') == STATE_ENDED, 'plays to the end')

        case, report = run('xvid.avi', 'resume', HARNESS_START_MS=1500)
        clock = check_clock(case, report, 'after start')
        check(case, clock is not None and clock[1] >= 1500, 'starts at the resume point')

        case, report = run('xvid.avi', 'seek', HARNESS_SEEK_TO_MS=2000)
        clock = check_clock(case, report, 'after seek')
        check(case, clock is not None and clock[1] >= 2000, 'the seek moved playback')

        with open(os.path.join(folder, 'xvid.en.srt'), 'w') as f:
            f.write(SUBTITLES)
        case, report = run('xvid.avi', 'media server subtitle file')
        check(case, any('(shown)' in line and 'file' in line for line in report['lines']), 'shows the subtitle file')

    if 'mpeg4-tracks.mkv' in made:
        with open(os.path.join(folder, 'mpeg4-tracks.en.srt'), 'w') as f:
            f.write(SUBTITLES)
        case, report = run('mpeg4-tracks.mkv', 'media server tracks')
        check(case, report.get('audio_tracks') == 1, f"offers only the first sound track ({report.get('audio_tracks')})")
        subtitle_lines = [line for line in report['lines'] if line.startswith('subtitle track')]
        check(case, len(subtitle_lines) == 1 and 'file' in subtitle_lines[0], f'offers only the subtitle file: {subtitle_lines}')
        check(case, subtitle_lines and '(shown)' in subtitle_lines[0], 'shows it in place of the track in the file')


def check_high10(harness, folder, made, run):
    # Video decoded in software (10-bit H.264): every picture shown, the clock with the sound.
    for name in ('hi10p.mkv', 'hi10p-silent.mkv'):
        if name in made:
            case, report = run(name)
            check(case, report.get('state') == STATE_ENDED, f"plays to the end (state {report.get('state')}, {report.get('error')})")
            check(case, report['payload'] is None, 'the TV pipeline is not used')
            check(case, report.get('pictures', 0) >= PICTURES_IN_CLIP * 0.9,
                  f"shows the pictures ({report.get('pictures')} of {PICTURES_IN_CLIP})")
            clock = report.get('clocks', {}).get('after start')
            check(case, clock is not None and abs(clock[0] - 600) <= CLOCK_TOLERANCE_MS, f'the clock runs from the start: {clock}')

    if 'hi10p.mkv' in made:
        # it lands on the keyframe at or before the target: up to a second early in these clips
        def landed_near(clock, target_ms):
            return clock is not None and target_ms - 1000 + 600 - CLOCK_TOLERANCE_MS <= clock[0] <= target_ms + 600 + CLOCK_TOLERANCE_MS

        case, report = run('hi10p.mkv', 'software video resume', HARNESS_START_MS=1500)
        clock = report.get('clocks', {}).get('after start')
        check(case, landed_near(clock, 1500), f'starts at the resume point: {clock}')
        check(case, report.get('state') == STATE_ENDED, 'plays to the end')

        # The decoder helper (outplay-vdec, next to the harness) and FFmpeg in this process give the
        # same pictures; without the helper, or when it dies part-way, playback goes on.
        case, through_helper = run('hi10p.mkv', 'software video through the helper')
        check(case, 'decoding in the decoder helper' in through_helper['log'], 'the helper decodes')
        case, report = run('hi10p.mkv', 'software video in this process', OUTPLAY_VIDEO_HELPER='none')
        check(case, 'decoding in this process' in report['log'], 'decodes in this process')
        check(case, report.get('state') == STATE_ENDED, 'plays to the end')
        check(case, report.get('last_picture') == through_helper.get('last_picture'),
              f"the same last picture as the helper's ({report.get('last_picture')}, {through_helper.get('last_picture')})")
        case, report = run('hi10p.mkv', 'software video helper missing', OUTPLAY_VIDEO_HELPER=os.path.join(folder, 'no-such-helper'))
        check(case, 'decoding in this process' in report['log'], 'decodes in this process')
        check(case, report.get('state') == STATE_ENDED, 'plays to the end')
        # a helper that starts and exits at once: what a 64-bit helper does on a 32-bit kernel
        case, report = run('hi10p.mkv', 'software video helper exits at once', OUTPLAY_VIDEO_HELPER=shutil.which('false') or '/bin/false')
        check(case, "didn't open the stream" in report['log'], 'the helper is given up on')
        check(case, 'decoding in this process' in report['log'], 'decodes in this process')
        check(case, report.get('state') == STATE_ENDED, 'plays to the end')
        case, report = run('hi10p.mkv', 'software video helper dies', OUTPLAY_VDEC_DIE_AFTER=40)
        check(case, 'killed by signal' in report['log'], 'the helper died part-way')
        check(case, 'co located POCs unavailable' not in report['log'] and 'decode_slice_header error' not in report['log'],
              'nothing from the middle of a GOP reaches the new decoder')
        check(case, report.get('state') == STATE_ENDED, f"plays on to the end (state {report.get('state')})")
        check(case, report.get('pictures', 0) >= PICTURES_IN_CLIP * 0.9, f"shows the pictures ({report.get('pictures')})")
        check(case, report.get('last_picture') == through_helper.get('last_picture'), 'the same last picture')

        case, report = run('hi10p.mkv', 'software video seek', HARNESS_SEEK_TO_MS=2000)
        clock = report.get('clocks', {}).get('after seek')
        check(case, landed_near(clock, 2000), f'the seek moved playback: {clock}')

        with open(os.path.join(folder, 'hi10p.en.srt'), 'w') as f:
            f.write(SUBTITLES)
        case, report = run('hi10p.mkv', 'software video subtitle file')
        check(case, any('(shown)' in line and 'file' in line for line in report['lines']), 'shows the subtitle file')


def check_decoded_here_routes(harness, folder, made, run):
    # MPEG-4 the TV's media server can't open: anything but a plain path (a DLNA server, a share read by
    # Outplay), or a kind it refuses.
    def check_decoded_here(case, report):
        check(case, report.get('state') == STATE_ENDED, f"plays to the end (state {report.get('state')}, {report.get('error')})")
        check(case, report['payload'] is None, 'the TV pipeline is not used')
        check(case, 'decoding in this process' in report['log'], 'decodes in this process')

    for name in ('xvid-bframes.avi', 'mpeg4-tracks.mkv'):
        if name not in made:
            continue
        not_a_plain_path = 'file:' + os.path.join(folder, name)

        def play_remote(what, **env):
            case = f'{name} {what}'
            print(case)
            return case, play(harness, folder, not_a_plain_path, case.replace(' ', '-'), **env)

        case, report = play_remote('not a local file')
        check_decoded_here(case, report)
        check(case, report.get('pictures', 0) >= PICTURES_IN_CLIP * 0.9,
              f"shows the pictures ({report.get('pictures')} of {PICTURES_IN_CLIP})")
        clock = report.get('clocks', {}).get('after start')
        check(case, clock is not None and abs(clock[0] - 600) <= CLOCK_TOLERANCE_MS, f'the clock runs from the start: {clock}')
        case, report = play_remote('not a local file, resume', HARNESS_START_MS=1500)
        check_decoded_here(case, report)
        clock = report.get('clocks', {}).get('after start')
        check(case, clock is not None and 1500 <= clock[0] <= 2100 + CLOCK_TOLERANCE_MS, f'starts at the resume point: {clock}')
        check(case, 0 < report.get('pictures', 0) <= 40, f"shows no picture from before it ({report.get('pictures')})")
        case, report = play_remote('not a local file, seek', HARNESS_SEEK_TO_MS=1800)
        clock = report.get('clocks', {}).get('after seek')
        check(case, clock is not None and 1800 <= clock[0] <= 2400 + CLOCK_TOLERANCE_MS, f'the seek lands on its target: {clock}')

    for name, video in [('xvid-mp2.avi', 'MPEG-4'), ('divx3.avi', 'DivX 3'), ('wmv8.wmv', 'WMV'), ('wmv7.wmv', 'WMV'),
                        ('flash.flv', 'H.263'), ('phone.3gp', 'H.263')]:
        if name in made:
            case, report = run(name)
            check_decoded_here(case, report)
            check(case, report.get('video') == video, f"named {report.get('video')}")


def check_track_choices(harness, folder, made, run):
    if 'languages.mkv' in made:
        def shown_subtitle(report):
            return next((line for line in report['lines'] if line.startswith('subtitle track') and '(shown)' in line), None)

        case, report = run('languages.mkv', 'no preferred languages')
        check(case, 'English' in report.get('audio_playing', ''), f"the file's first sound track ({report.get('audio_playing')})")
        check(case, 'English' in (shown_subtitle(report) or ''), f"the file's first subtitles ({shown_subtitle(report)})")
        case, report = run('languages.mkv', 'preferred languages', HARNESS_AUDIO_LANGUAGE='jpn', HARNESS_SUBTITLE_LANGUAGE='spa')
        check(case, 'Japanese' in report.get('audio_playing', ''), f"Japanese sound ({report.get('audio_playing')})")
        check(case, 'Spanish' in (shown_subtitle(report) or ''), f'Spanish subtitles ({shown_subtitle(report)})')
        case, report = run('languages.mkv', 'preferred languages the file lacks', HARNESS_AUDIO_LANGUAGE='kor', HARNESS_SUBTITLE_LANGUAGE='fre')
        check(case, 'English' in report.get('audio_playing', ''), f"the file's choice instead ({report.get('audio_playing')})")
        check(case, 'English' in (shown_subtitle(report) or ''), f"the file's choice instead ({shown_subtitle(report)})")

    if 'forced.mkv' in made:
        case, report = run('forced.mkv', 'subtitles off keeps forced lines', HARNESS_SUBTITLE_LANGUAGE='off')
        shown = [line for line in report['lines'] if line.startswith('subtitle track') and '(shown)' in line]
        check(case, len(shown) == 1 and 'subtitle track 1' in shown[0], f'only the forced track shows ({shown})')

    if 'forced-dubs.mkv' in made:
        for case_name, settings, expected in (
                ('forced lines for other dubs are skipped', {}, 3),
                ('forced lines for the dub that plays', {'HARNESS_AUDIO_LANGUAGE': 'spa'}, 1),
                ('no subtitles in the language that plays', {'HARNESS_AUDIO_LANGUAGE': 'kor'}, 2),
                ('subtitles off, forced lines only for other dubs', {'HARNESS_SUBTITLE_LANGUAGE': 'off'}, None)):
            case, report = run('forced-dubs.mkv', case_name, **settings)
            shown = [line for line in report['lines'] if line.startswith('subtitle track') and '(shown)' in line]
            right = not shown if expected is None else len(shown) == 1 and f'subtitle track {expected} ' in shown[0]
            check(case, right, f'expected track {expected}, got {shown}')

    if 'mpeg1-mp2.mpg' in made:
        case, report = run('mpeg1-mp2.mpg')
        check(case, report.get('state') == STATE_FAILED and 'MP2' in report.get('error', ''),
              f"mono MP2 sound above 192 kbit/s is refused with a reason ({report.get('error')})")
        check(case, report['payload'] is None, 'nothing is loaded')


# Each can run on its own, side by side with the others (ctest does).
PARTS = {'tv-routes': check_tv_routes, 'high10': check_high10, 'decoded-here': check_decoded_here_routes,
         'track-choices': check_track_choices}


def main():
    if len(sys.argv) < 2 or not os.access(sys.argv[1], os.X_OK):
        print('usage: regression.py path/to/player_harness [part ...]')
        return SKIPPED
    names = sys.argv[2:] or list(PARTS)
    harness = os.path.abspath(sys.argv[1])
    ffmpeg = shutil.which('ffmpeg')
    if not ffmpeg:
        print('no ffmpeg command: skipped')
        return SKIPPED
    folder = tempfile.mkdtemp(prefix='outplay-regression-')
    try:
        made = make_clips(ffmpeg, folder)

        def run(name, case=None, **env):
            case = case or name
            print(f'{case}')
            return case, play(harness, folder, os.path.join(folder, name), case, **env)

        for name in names:
            PARTS[name](harness, folder, made, run)
    finally:
        shutil.rmtree(folder, ignore_errors=True)

    if failures:
        print(f'\n{len(failures)} check(s) failed:')
        for failure in failures:
            print(f'  {failure}')
        return 1
    print('\nplayer regression checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
