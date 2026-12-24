# Shared by the checks that use a real Prometheus server.
import json, subprocess, tempfile, time, urllib.parse, urllib.request
PORT = 19090
failures = []

def ok(name, passed, detail=''):
    print(('PASS  ' if passed else 'FAIL  ') + name + (f'  ({detail})' if detail else ''))
    if not passed: failures.append(name)
def finish():
    print('\nRESULT:', 'FAILED: ' + ', '.join(failures) if failures else 'all checks passed')
    raise SystemExit(bool(failures))
def api(url):
    with urllib.request.urlopen(f'http://127.0.0.1:{PORT}/api/v1/{url}', timeout=5) as r: return json.load(r)['data']
def query(q): return api('query?' + urllib.parse.urlencode({'query': q}))['result']
def number(q):
    r = query(q)
    return float(r[0]['value'][1]) if r else float('nan')

class Prometheus:
    """jobs: {job name: (port, path, extra settings)}. Waits until every job has been scraped."""
    def __init__(self, binary, jobs):
        self.binary, self.jobs = binary, jobs
    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory()
        config = 'global: {scrape_interval: 1s, scrape_timeout: 1s}\nscrape_configs:\n'
        for name, (port, path, extra) in self.jobs.items():
            config += f'  - job_name: {name}\n    metrics_path: {path}\n    static_configs: [{{targets: ["127.0.0.1:{port}"]}}]\n'
            config += ''.join(f'    {line}\n' for line in extra)
        open(self.tmp.name + '/prometheus.yml', 'w').write(config)
        self.process = subprocess.Popen([self.binary, f'--config.file={self.tmp.name}/prometheus.yml', '--log.level=error',
            f'--storage.tsdb.path={self.tmp.name}/data', f'--web.listen-address=127.0.0.1:{PORT}'])
        targets = []
        for _ in range(60):
            time.sleep(.5)
            try:
                targets = api('targets')['activeTargets']
                if targets and all(t['health'] != 'unknown' for t in targets) and len(query('up')) == len(self.jobs): break
            except OSError: continue
        for t in targets:
            ok(f"scrape: {t['labels']['job']}", t['health'] == 'up' and not t['lastError'], t['lastError'])
        return self
    def __exit__(self, *_):
        self.process.terminate(); self.process.wait(); self.tmp.cleanup()
