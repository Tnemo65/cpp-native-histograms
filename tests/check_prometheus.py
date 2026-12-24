# Does a real Prometheus server store our data as native histograms, with the right buckets and percentiles?
# Usage: check_prometheus.py <demo_server> <prometheus> [path]
# The default path is /metrics. Pass /classic to see the check fail, as it should, on ordinary histograms.
import json, subprocess, sys
from prom import Prometheus, failures, finish, number, ok, query
path = sys.argv[3] if len(sys.argv) > 3 else '/metrics'
APP = 19101

app = subprocess.Popen([sys.argv[1], str(APP)], stdout=subprocess.PIPE, text=True)
try:
    truth = {}
    for line in app.stdout:
        if line.startswith('ready'): break
        _, day, value = line.split(); truth[day] = float(value)
    assert len(truth) == 3, 'demo server did not start'
    with Prometheus(sys.argv[2], {'target': (APP, path, ['scrape_native_histograms: true']), 'classic': (APP, '/classic', [])}):
        r = query('one_value_seconds{job="target"}')
        h = r[0].get('histogram') if r else None
        ok('one value is stored as a native histogram', bool(h))
        if h:
            h = h[1]
            ok('count and sum', h['count'] == '1' and float(h['sum']) == .0042, f"{h['count']}, {h['sum']}")
            b = h['buckets']
            ok('0.0042 is inside its bucket', len(b) == 1 and float(b[0][1]) < .0042 <= float(b[0][2]), f'{b[0][1]} to {b[0][2]}')

        print(f"\n{'p99 in ms':14}{'true':>9}{'native':>18}{'tuned classic':>20}")
        for day, true in truth.items():
            n = number(f'histogram_quantile(0.99, request_seconds{{job="target",day="{day}"}})')
            c = number(f'histogram_quantile(0.99, request_seconds_bucket{{job="classic",day="{day}"}})')
            print(f'{day:14}{true*1e3:9.3f}{n*1e3:9.3f} ({(n/true-1)*100:+5.1f}%){c*1e3:10.3f} ({(c/true-1)*100:+6.1f}%)')
            if not abs(n / true - 1) < .05: failures.append(f'p99 {day}')
        print()
        ok('native p99 within 5% of the truth in all three cases', not any(f.startswith('p99') for f in failures))
        for t in 'target', 'classic':
            print(f"series stored for the three cases, {t}: {len(query('{job=%s,__name__=~%s}' % (json.dumps(t), json.dumps('request_seconds.*'))))}")
finally:
    app.terminate(); app.wait()
finish()
