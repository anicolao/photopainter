#!/usr/bin/env python3
"""PhotoPainter frame client for a Raspberry Pi with a Waveshare 5.65" e-Paper (F).

Behaves like the ESP32/ESP8266 frame firmware towards the admin site
(https://anicolao.github.io/photopainter/, see docs/ADMIN.md): a Firebase
anonymous identity is the frame ID; boot, Wi-Fi, display and content events go
to Firestore `events`, status heartbeats and warnings to `telemetry`; the
content URL is the latest `contentUrlSet` event for this frame.

The Pi is mains powered and stays on: every cycle (5 minutes, or sooner if the
server's X-Next-Wake-In says so) it does a conditional GET of the content URL
and redraws only when the image changed. Any image works: an indexed PNG whose
palette entries are the panel's colour codes (the hm chart with
target=acep565) is shown exactly; anything else is fitted to 600x448 and
dithered to the panel's seven colours.

Written for the Pi's Raspbian 9 (Python 3.5, requests 2.12, Pillow 4).
"""
import base64
import hashlib
import io
import json
import logging
import os
import random
import signal
import string
import subprocess
import sys
import time

import requests
from PIL import Image

import epd5in65f

FW = '0.1.0-rpi'
PROJECT = 'photopainter-anicolao'
API_KEY = 'AIzaSyDNwiD3g0Nah8VMgAiq76GadJAKWvwiVQ4'  # public web config, not a credential
DOCS = 'projects/%s/databases/(default)/documents' % PROJECT
FS = 'https://firestore.googleapis.com/v1/'
STATE_DIR = os.environ.get('PHOTOPAINTER_STATE', '/var/lib/photopainter')
CYCLE_S = 300       # longest wait between content checks
MIN_WAKE_S = 60     # never check sooner than this
IMAGE_MAX = 65536   # images/<id> documents are at most 64 KB
W, H = epd5in65f.WIDTH, epd5in65f.HEIGHT
# what the panel's colours look like, for dithering arbitrary images (code order)
PANEL_RGB = [(0, 0, 0), (255, 255, 255), (0, 140, 40), (0, 40, 200), (200, 0, 0), (255, 230, 0), (230, 120, 0)]

log = logging.getLogger('frame')
T0 = time.time()


def uptime_ms():
    return int((time.time() - T0) * 1000)


def rand_id(n=20):
    r = random.SystemRandom()
    return ''.join(r.choice(string.ascii_letters + string.digits) for _ in range(n))


def load(name, default):
    try:
        with open(os.path.join(STATE_DIR, name)) as f:
            return json.load(f)
    except (IOError, ValueError):
        return default


def save(name, value):
    os.makedirs(STATE_DIR, exist_ok=True)
    path = os.path.join(STATE_DIR, name)
    with open(path + '.tmp', 'w') as f:
        json.dump(value, f)
    os.chmod(path + '.tmp', 0o600)
    os.rename(path + '.tmp', path)


def clock_valid():
    return time.time() > 1735689600  # after 2025-01-01


def rfc3339(t):
    return time.strftime('%Y-%m-%dT%H:%M:%S', time.gmtime(t)) + '.%03dZ' % int((t % 1) * 1000)


def sh(*cmd):
    try:
        return subprocess.check_output(cmd, stderr=subprocess.DEVNULL).decode().strip()
    except Exception:
        return ''


# ------------------------------------------------------------------ Firestore

def fs_value(v):
    if isinstance(v, bool):
        return {'booleanValue': v}
    if isinstance(v, int):
        return {'integerValue': str(v)}
    if isinstance(v, float):
        return {'doubleValue': v}
    if isinstance(v, str):
        return {'stringValue': v}
    if isinstance(v, bytes):
        return {'bytesValue': base64.b64encode(v).decode()}
    if isinstance(v, dict):
        return {'mapValue': {'fields': {k: fs_value(x) for k, x in v.items()}}}
    if isinstance(v, (list, tuple)):
        return {'arrayValue': {'values': [fs_value(x) for x in v]}}
    if v is None:
        return {'nullValue': None}
    raise TypeError(type(v))


class Cloud(object):
    def __init__(self):
        self.http = requests.Session()
        self.ident = load('identity.json', {})
        self.token = None
        self.token_until = 0
        self.boot_id = rand_id(16)
        self.queue = []  # (collection, id, type, data, uptime_ms, wall_time, image)
        self.dropped_logs = 0

    @property
    def uid(self):
        return self.ident.get('uid', '')

    def authenticate(self):
        if self.token and time.time() < self.token_until:
            return True
        try:
            if self.ident.get('refreshToken'):
                r = self.http.post('https://securetoken.googleapis.com/v1/token?key=' + API_KEY,
                                   data={'grant_type': 'refresh_token', 'refresh_token': self.ident['refreshToken']},
                                   timeout=30)
                if r.status_code == 200:
                    j = r.json()
                    self.token = j['id_token']
                    self.token_until = time.time() + int(j.get('expires_in', 3600)) - 300
                    if j.get('refresh_token') and j['refresh_token'] != self.ident['refreshToken']:
                        self.ident['refreshToken'] = j['refresh_token']
                        save('identity.json', self.ident)
                    return True
                if r.status_code not in (400, 401, 403):
                    log.warning('token refresh failed: HTTP %d', r.status_code)
                    return False
                log.warning('refresh token rejected (HTTP %d): registering a new identity', r.status_code)
            r = self.http.post('https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=' + API_KEY,
                               json={'returnSecureToken': True}, timeout=30)
            if r.status_code != 200:
                log.warning('sign-up failed: HTTP %d %s', r.status_code, r.text[:200])
                return False
            j = r.json()
            self.ident = {'uid': j['localId'], 'refreshToken': j['refreshToken']}
            save('identity.json', self.ident)
            self.token = j['idToken']
            self.token_until = time.time() + int(j.get('expiresIn', 3600)) - 300
            log.info('registered as frame %s', self.uid)
            return True
        except requests.RequestException as e:
            log.warning('auth: %s', e)
            return False

    def _queue(self, coll, typ, data, image=None):
        self.queue.append((coll, rand_id(), typ, data, uptime_ms(), time.time(), image))
        del self.queue[:-200]

    def event(self, typ, data, image=None):
        self._queue('events', typ, data, image)

    def telemetry(self, typ, data):
        self._queue('telemetry', typ, data)

    def log(self, level, tag, message):
        if sum(1 for q in self.queue if q[2] == 'log') >= 20:
            self.dropped_logs += 1
            return
        self.telemetry('log', {'level': level, 'tag': tag, 'message': message[:1024]})

    def _body(self, item):
        coll, doc_id, typ, data, up, wall, image = item
        fields = {
            'schema': 1, 'frameId': self.uid, 'type': typ, 'source': 'frame', 'actor': self.uid,
            'bootId': self.boot_id, 'uptimeMs': up, 'data': data,
        }
        f = {k: fs_value(v) for k, v in fields.items()}
        if clock_valid():
            f['clientTime'] = {'timestampValue': rfc3339(wall)}
        writes = []
        if image:
            image_id, png = image
            writes.append({'update': {'name': '%s/images/%s' % (DOCS, image_id), 'fields': {'png': fs_value(png)}}})
        writes.append({
            'update': {'name': '%s/%s/%s' % (DOCS, coll, doc_id), 'fields': f},
            'currentDocument': {'exists': False},
            'updateTransforms': [{'fieldPath': 'receivedAt', 'setToServerValue': 'REQUEST_TIME'}],
        })
        return {'writes': writes}

    def pump(self):
        """Deliver queued items; returns True when the queue is empty."""
        while self.queue:
            if not self.authenticate():
                return False
            item = self.queue[0]
            try:
                r = self.http.post(FS + DOCS + ':commit', json=self._body(item),
                                   headers={'Authorization': 'Bearer ' + self.token}, timeout=30)
            except requests.RequestException as e:
                log.warning('commit: %s', e)
                return False
            if r.status_code == 200:
                self.queue.pop(0)
            elif r.status_code == 409:
                self.queue.pop(0)  # already delivered (a retry after a lost reply)
            elif r.status_code == 401:
                self.token = None
                return False
            elif 400 <= r.status_code < 500:
                log.error('dropping %s %s: HTTP %d %s', item[0], item[2], r.status_code, r.text[:300])
                self.queue.pop(0)
            else:
                log.warning('commit: HTTP %d', r.status_code)
                return False
        return True

    def content_url(self):
        """Latest contentUrlSet for this frame: the URL ('' if cleared), None if never set.
        Raises on failure."""
        if not self.authenticate():
            raise IOError('not signed in')
        q = {'structuredQuery': {
            'from': [{'collectionId': 'events'}],
            'where': {'compositeFilter': {'op': 'AND', 'filters': [
                {'fieldFilter': {'field': {'fieldPath': 'frameId'}, 'op': 'EQUAL', 'value': {'stringValue': self.uid}}},
                {'fieldFilter': {'field': {'fieldPath': 'type'}, 'op': 'EQUAL', 'value': {'stringValue': 'contentUrlSet'}}},
            ]}},
            'orderBy': [{'field': {'fieldPath': 'receivedAt'}, 'direction': 'DESCENDING'}],
            'limit': 1,
        }}
        r = self.http.post(FS + DOCS + ':runQuery', json=q,
                           headers={'Authorization': 'Bearer ' + self.token}, timeout=30)
        if r.status_code == 401:
            self.token = None
        if r.status_code != 200:
            raise IOError('content URL query: HTTP %d %s' % (r.status_code, r.text[:120]))
        for row in r.json():
            doc = row.get('document')
            if doc:
                return doc['fields']['data']['mapValue']['fields']['url']['stringValue']
        return None


class CloudLogHandler(logging.Handler):
    """Warnings and errors also go to the admin site as `log` telemetry."""

    def __init__(self, cloud):
        logging.Handler.__init__(self, logging.WARNING)
        self.cloud = cloud

    def emit(self, record):
        try:
            self.cloud.log('E' if record.levelno >= logging.ERROR else 'W', record.name[:32], self.format(record))
        except Exception:
            pass


# ------------------------------------------------------------------ device facts

def device_id():
    mac = sh('cat', '/sys/class/net/wlan0/address') or sh('cat', '/sys/class/net/eth0/address')
    return mac.replace(':', '')[-4:].upper() or 'PI'


def wifi_rssi():
    try:
        with open('/proc/net/wireless') as f:
            for line in f.read().splitlines()[2:]:
                parts = line.split()
                if parts and parts[0].startswith('wlan'):
                    return int(float(parts[3]))
    except (IOError, ValueError, IndexError):
        pass
    return None


def wifi_facts():
    d = {'ssid': sh('iwgetid', '-r'), 'ip': (sh('hostname', '-I').split() or [''])[0]}
    rssi = wifi_rssi()
    d['rssi'] = rssi if rssi is not None else 0
    ch = sh('iwgetid', '-c', '-r')
    if ch.isdigit():
        d['channel'] = int(ch)
    return d


def board():
    try:
        with open('/proc/device-tree/model') as f:
            model = f.read().strip('\0\n ')
    except IOError:
        model = 'Raspberry Pi'
    return model + ' + Waveshare 5.65" e-Paper (F)'


def system_uptime_s():
    try:
        with open('/proc/uptime') as f:
            return float(f.read().split()[0])
    except (IOError, ValueError):
        return 0.0


def mem_available():
    try:
        with open('/proc/meminfo') as f:
            for line in f:
                if line.startswith('MemAvailable:'):
                    return int(line.split()[1]) * 1024
    except (IOError, ValueError):
        pass
    return None


def cpu_temp_c():
    try:
        with open('/sys/class/thermal/thermal_zone0/temp') as f:
            return round(int(f.read()) / 1000.0, 1)
    except (IOError, ValueError):
        return None


# ------------------------------------------------------------------ images

def to_frame(png):
    """Image bytes -> packed panel frame buffer (bytes)."""
    im = Image.open(io.BytesIO(png))
    im.load()
    native = False
    if im.mode == 'P' and im.size == (W, H):
        # hm chart: palette entry N is panel colour code N
        pal = im.getpalette() or []
        native = all(tuple(pal[3 * i:3 * i + 3]) == PANEL_RGB[i] or i >= 7
                     for i in set(im.getdata()))
    if native:
        codes = bytes(im.getdata())
    else:
        im = im.convert('RGB')
        if im.size != (W, H):
            if im.size == (H, W):
                im = im.rotate(90, expand=True)
            scale = min(float(W) / im.size[0], float(H) / im.size[1])
            im = im.resize((max(1, int(im.size[0] * scale)), max(1, int(im.size[1] * scale))), Image.LANCZOS)
            canvas = Image.new('RGB', (W, H), (255, 255, 255))
            canvas.paste(im, ((W - im.size[0]) // 2, (H - im.size[1]) // 2))
            im = canvas
        pal = Image.new('P', (1, 1))
        flat = [c for rgb in PANEL_RGB for c in rgb]
        pal.putpalette(flat + [255, 255, 255] * (256 - len(PANEL_RGB)))
        codes = bytes(im.quantize(palette=pal).getdata())  # Floyd-Steinberg dithering
    out = bytearray(len(codes) // 2)
    for i in range(0, len(codes) - 1, 2):
        out[i >> 1] = ((codes[i] & 0x0F) << 4) | (codes[i + 1] & 0x0F)
    return bytes(out), native


# ------------------------------------------------------------------ main loop

class Frame(object):
    def __init__(self):
        self.cloud = Cloud()
        self.shown = load('display.json', {})  # url, etag, sha
        self.failing = None  # content URL currently failing
        self.cycles = 0
        self.next_wake_in = None

    def content_step(self):
        """Check the content URL; redraw if it changed. Returns the server's wake hint (s) or None."""
        try:
            url = self.cloud.content_url()
        except Exception as e:
            log.warning('%s', e)
            return None
        if not url:
            return None
        headers = {}
        if self.shown.get('url') == url and self.shown.get('etag'):
            headers['If-None-Match'] = self.shown['etag']
        t = time.time()
        try:
            r = requests.get(url, headers=headers, timeout=60)
        except requests.RequestException as e:
            self.content_failed(url, -1, str(e)[:256])
            return None
        fetch_ms = int((time.time() - t) * 1000)
        wake = r.headers.get('X-Next-Wake-In')
        wake = int(wake) if wake and wake.isdigit() else None
        if r.status_code == 304:
            self.content_ok(url)
            return wake
        if r.status_code != 200:
            self.content_failed(url, r.status_code, r.text[:256])
            return wake
        png = r.content
        sha = hashlib.sha256(png).hexdigest()
        if self.shown.get('url') == url and self.shown.get('sha') == sha:
            self.shown['etag'] = r.headers.get('ETag', '')
            save('display.json', self.shown)
            self.content_ok(url)
            return wake
        try:
            packed, native = to_frame(png)
        except Exception as e:
            self.content_failed(url, 200, 'not a usable image: %s' % e)
            return wake
        t = time.time()
        ok, err = True, ''
        try:
            epd5in65f.show(packed)
        except Exception as e:
            ok, err = False, str(e)
            log.error('panel: %s', e)
        data = {'screen': 'content', 'ok': ok, 'durationMs': int((time.time() - t) * 1000),
                'url': url, 'bytes': len(png), 'fetchMs': fetch_ms, 'battery': 'none'}
        if wake is not None:
            data['nextWakeInS'] = wake
        if not native:
            data['converted'] = True
        image = None
        if len(png) <= IMAGE_MAX and png[:8] == b'\x89PNG\r\n\x1a\n':
            data['image'] = sha[:32]
            image = (sha[:32], png)
        if err:
            data['error'] = err[:256]
        self.cloud.event('displayRefreshed', data, image)
        if ok:
            self.shown = {'url': url, 'etag': r.headers.get('ETag', ''), 'sha': sha}
            save('display.json', self.shown)
            self.content_ok(url)
            log.info('showed %s (%d bytes, %s)', url, len(png), 'native' if native else 'dithered')
        return wake

    def content_failed(self, url, status, error):
        log.info('content failed: %s %s %s', url, status, error)
        if self.failing != url:
            self.failing = url
            self.cloud.event('contentFailed', {'url': url, 'status': status, 'error': error[:256]})

    def content_ok(self, url):
        if self.failing:
            self.cloud.event('contentRecovered', {'url': self.failing})
            self.failing = None

    def run(self):
        up = system_uptime_s()
        self.cloud.event('boot', {
            'deviceId': device_id(), 'fw': FW,
            'idf': 'raspbian %s, linux %s, python %s' % (
                sh('cat', '/etc/debian_version'), os.uname().release, sys.version.split()[0]),
            'resetReason': 'power on' if up < 300 else 'service restart',
            'display': {'width': W, 'height': H, 'palette': 'acep7'},
            'board': board(),
        })
        wifi_sent = False
        while True:
            start = time.time()
            if not wifi_sent and clock_valid():
                w = wifi_facts()
                if w['ip']:
                    self.cloud.event('wifiConnected', w)
                    wifi_sent = True
            wake = self.content_step() if clock_valid() else None
            sleep_s = CYCLE_S if wake is None else max(MIN_WAKE_S, min(CYCLE_S, wake))
            self.cycles += 1
            st = {'wake': 'timer' if self.cycles > 1 else 'boot', 'wakes': self.cycles - 1,
                  'awakeMs': int((time.time() - start) * 1000), 'sleepS': sleep_s,
                  'uptimeS': int(system_uptime_s()), 'droppedLogs': self.cloud.dropped_logs}
            for k, v in (('rssi', wifi_rssi()), ('freeHeap', mem_available()), ('cpuTempC', cpu_temp_c())):
                if v is not None:
                    st[k] = v
            self.cloud.telemetry('status', st)
            self.cloud.pump()
            time.sleep(max(1, sleep_s - (time.time() - start)))


def main():
    logging.basicConfig(level=logging.INFO, format='%(name)s: %(message)s')
    signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
    frame = Frame()
    h = CloudLogHandler(frame.cloud)
    h.setFormatter(logging.Formatter('%(message)s'))
    logging.getLogger().addHandler(h)
    logging.getLogger('urllib3').setLevel(logging.ERROR)
    log.info('PhotoPainter Pi frame %s', FW)
    frame.run()


if __name__ == '__main__':
    main()
