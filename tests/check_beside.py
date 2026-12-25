# Does our endpoint keep everything an existing prometheus-cpp app already sends, and add native histograms?
# Usage: check_beside.py <beside_server> <prometheus>
import gzip, subprocess, sys, urllib.request
from prom import Prometheus, finish, number, ok, query
OURS, ORDINARY = 19102, 19103
app = subprocess.Popen([sys.argv[1], str(OURS), str(ORDINARY)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True)

def series(job):
    found = {}
    for r in query('{job="%s",__name__=~"app_.*"}' % job):
        labels = tuple(sorted((k, v) for k, v in r['metric'].items() if k not in ('job', 'instance')))
        if 'value' in r: found[labels] = float(r['value'][1])
    return found
def same(a, b):
    if a.keys() != b.keys(): return False
    return all(a[k] == b[k] or (a[k] != a[k] and b[k] != b[k]) or abs(a[k] - b[k]) <= 1e-14 * abs(a[k]) for k in a)
def get(accept, **more):
    request = urllib.request.Request(f'http://127.0.0.1:{OURS}/metrics', headers={'Accept': accept, **more})
    with urllib.request.urlopen(request, timeout=5) as r: return r.headers['Content-Type'], r.read(), r.headers['Content-Encoding']

try:
    ok('servers start', app.stdout.readline().strip() == 'ready')
    ok('a browser or curl gets readable text', get('*/*')[0].startswith('text/plain') and b'app_latency_seconds_bucket' in get('*/*')[1])
    for accept in ('*/*', 'application/vnd.google.protobuf;proto=io.prometheus.client.MetricFamily;encoding=delimited'):
        plain, small = get(accept), get(accept, **{'Accept-Encoding': 'gzip'})
        ok('compressed when asked, and the same after unpacking', plain[2] is None and small[2] == 'gzip' and plain[0] == small[0]
           and gzip.decompress(small[1]) == plain[1], f'{len(plain[1])} to {len(small[1])} bytes')
    native = ['scrape_native_histograms: true']
    with Prometheus(sys.argv[2], {
            'before': (ORDINARY, '/metrics', []),
            'ordinary_native': (ORDINARY, '/metrics', native),
            'ours_text': (OURS, '/metrics', []),
            'ours_native_only': (OURS, '/metrics', native),
            'ours_both': (OURS, '/metrics', native + ['always_scrape_classic_histograms: true'])}):
        before = series('before')
        ok('the ordinary endpoint sends the expected 21 series', len(before) == 21, f'{len(before)}')
        ok('same series and values from our endpoint, native off', same(before, series('ours_text')))
        ok('same series and values from our endpoint, native on', same(before, series('ours_both')))
        if not same(before, series('ours_both')):
            both = series('ours_both')
            for k in sorted(before.keys() ^ both.keys()): print('   only', 'before' if k in before else 'after ', k)
        has_native = lambda job: any('histogram' in r for r in query('{job="%s",__name__="app_latency_seconds"}' % job))
        ok('native histogram arrives through our endpoint', has_native('ours_both'))
        ok('native histogram can\'t arrive through the ordinary one', not has_native('ordinary_native'))
        lost = before.keys() - series('ours_native_only').keys()
        ok('without always_scrape_classic_histograms, only the switched histogram loses its old buckets',
           len(lost) == 6 and all('app_latency_seconds' in str(k) for k in lost), f'{len(lost)} series lost')
        p99 = number('histogram_quantile(0.99, app_latency_seconds{job="ours_both"})')
        ok('its p99 is within 5% of the true 1.98', abs(p99 / 1.98 - 1) < .05, f'{p99:.3f}')
finally:
    _, errors = app.communicate('\n', timeout=20)
ok('one warning, for the scrape that can\'t carry native histograms', errors.count('scrape_native_histograms') == 1, errors.strip())
finish()
