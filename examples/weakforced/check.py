# Tries our library inside a real app: weakforced, PowerDNS's login-abuse server (commit 50fa74b, 2026-12-14).
# Usage: check.py <prometheus> <original tree> <switched tree> <switched tree with 18 doubling buckets>
#
# 1. Does the switched app still send every series the original sends?
# 2. The same logins go to each app. How close is each kind of histogram to the true p99, at six speeds?
#
# Each login tells the app how long to take, like a slow database would. log_values.patch makes the two switched
# test copies write down every value they record, so the true p99 is known exactly.
import http.client, json, os, random, subprocess, sys, tempfile, time
from multiprocessing import Pool
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tests'))
from prom import Prometheus, finish, number, ok, query
prometheus, original, switched, doubling = sys.argv[1:]
CLIENTS, LOGINS = 8, 6000  # clients per app
CONFIG = '''addListener("127.0.0.1:%d", false, "", "", {})
setWebserverPassword("super")
setMetricsNoPassword()
setNumWorkerThreads(20)
setNumLuaStates(20)
local ffi = require("ffi")
ffi.cdef[[int usleep(unsigned int);]]
function allow(lt)
  for k, v in pairs(lt.attrs) do if k == "delay" then ffi.C.usleep(tonumber(v)) end end
  return 0, "", "", {}
end
setAllow(allow)
'''

class App:
    def __init__(self, tree, port): self.tree, self.port = tree, port
    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory()
        open(self.tmp.name + '/wforce.conf', 'w').write(CONFIG % self.port)
        self.log = open(self.tmp.name + '/log', 'w+')
        self.process = subprocess.Popen([self.tree + '/wforce/wforce', '-D', '-C', self.tmp.name + '/wforce.conf',
            '-R', self.tree + '/wforce/regexes.yaml'], stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log, cwd=self.tmp.name,
            env=dict(os.environ, WFORCE_LOG_VALUES=self.tmp.name + '/values'))
        for _ in range(100):
            try:
                c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=2); c.request('GET', '/metrics')
                if c.getresponse().status == 200: return self
            except OSError: time.sleep(.1)
        self.log.seek(0); print(self.log.read()[-3000:]); self.process.kill()
        raise SystemExit('the app did not start: ' + self.tree)
    def true_p99(self):
        values = sorted(float(line) for line in open(self.tmp.name + '/values'))
        assert len(values) == LOGINS, len(values)
        return values[int(LOGINS * .99) - 1]
    def __exit__(self, *_):
        self.process.terminate(); self.process.wait(); self.log.close(); self.tmp.cleanup()

def send(port, delays):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=20)
    headers = {'Content-Type': 'application/json', 'Authorization': 'Basic d2ZvcmNlOnN1cGVy'}  # wforce:super, test only
    for d in delays:
        body = json.dumps({'login': 'a', 'remote': '127.0.0.1', 'pwhash': '1', 'attrs': {'delay': str(int(d * 1e6))}})
        c.request('POST', '/?command=allow', body, headers)
        r = c.getresponse(); reply = r.read()
        if r.status != 200: raise RuntimeError(f'the app answered {r.status}: {reply}')

def names(job):
    return {tuple(sorted((k, v) for k, v in r['metric'].items() if k not in ('job', 'instance')))
            for r in query('{job="%s",__name__=~"wforce_.*"}' % job) if 'value' in r}

NATIVE = ['scrape_native_histograms: true']
print('Part 1: nothing lost'); rng = random.Random(1)
with App(original, 19201) as a, App(switched, 19202) as b:
    for port in a.port, b.port: send(port, [0.002] * 20)
    with Prometheus(prometheus, {'original': (a.port, '/metrics', []), 'text': (b.port, '/metrics', []),
                                 'both': (b.port, '/metrics', NATIVE + ['always_scrape_classic_histograms: true'])}):
        before = names('original')
        ok('the original sends its histograms', any('wforce_worker_response_duration_seconds_bucket' in str(n) for n in before), f'{len(before)} series')
        ok('switched app, native off: same series', names('text') == before)
        ok('switched app, native on: same series, plus native', names('both') == before)
        ok('native histogram arrives', any('histogram' in r for r in query('wforce_worker_response_duration_seconds{job="both"}')))

print(f'\nPart 2: {LOGINS} logins per case. The app was built for no particular speed, so six are tried.\n')
print(f"{'p99 in ms':15}{'true':>8}{'native':>17}{'its 4 buckets':>18}{'18 doubling':>17}{'18 + free setting':>19}")
result = {}
spread = [rng.lognormvariate(0, .4) for _ in range(LOGINS)]
for median in 1, 3, 5, 7.5, 20, 30:
    case, delays = f'median {median} ms', [d * median / 1000 for d in spread]
    with App(switched, 19202) as b, App(doubling, 19203) as c:
        with Pool(2 * CLIENTS) as pool:
            pool.starmap(send, [(port, delays[i::CLIENTS]) for port in (b.port, c.port) for i in range(CLIENTS)], 1)
        with Prometheus(prometheus, {'both': (b.port, '/metrics', NATIVE + ['always_scrape_classic_histograms: true']),
                                     'doubling': (c.port, '/metrics', []),
                                     'free': (c.port, '/metrics', ['convert_classic_histograms_to_nhcb: true'])}):
            name = 'wforce_worker_response_duration_seconds'
            ok(f'{case}: every login was recorded', number(f'histogram_count({name}{{job="both"}})') == LOGINS)
            p99 = lambda q: number(f'histogram_quantile(0.99, {q})')
            r = [p99(f'{name}{{job="both"}}'), p99(f'{name}_bucket{{job="both"}}'), p99(f'{name}_bucket{{job="doubling"}}'), p99(f'{name}{{job="free"}}')]
        true = [b.true_p99()] * 2 + [c.true_p99()] * 2  # the two apps took the same logins, but record their own timings
    result[case] = [v / t - 1 for v, t in zip(r, true)]
    print(f'{case:15}{true[0]*1e3:8.1f}' + ''.join(f'{v*1e3:{w}.1f} ({e*100:+4.0f}%)' for v, e, w in zip(r, result[case], (9, 10, 9, 11))))
print()
for i, name in enumerate(('native', 'its 4 buckets', '18 doubling', '18 + free setting')):
    print(f"{name:19} error from {min(e[i] for e in result.values())*100:+.0f}% to {max(e[i] for e in result.values())*100:+.0f}%")
print()
for case, errors in result.items():
    ok(f'{case}: native p99 within 5% of the truth', abs(errors[0]) < .05, f'{errors[0]*100:+.1f}%')
finish()
