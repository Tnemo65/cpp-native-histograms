# Reads the output of record_bench or examples/rocksdb/read_bench. Compares inside each block, then gives the median and its 95% range.
import csv, random, statistics as st, sys
rows = list(csv.DictReader(open(sys.argv[1])))
cases = list(dict.fromkeys((r['load'], r['threads']) for r in rows))
versions = list(dict.fromkeys(sorted((r['version'] for r in rows), key=lambda v: (not v.startswith('p'), v))))
rng = random.Random(1)
print('Times faster than prometheus-cpp: median (95% range of the median). ns = time per value, all threads together.\n')
for load, threads in cases:
    t = {v: {r['block']: float(r['ns_per_value']) for r in rows if (r['load'], r['threads'], r['version']) == (load, threads, v)} for v in versions}
    print(f'{load}, {threads} thread(s)')
    for v in versions:
        ratio = [t['prometheus-cpp'][b] / t[v][b] for b in t[v]]
        medians = sorted(st.median(rng.choices(ratio, k=len(ratio))) for _ in range(2000))
        crowded = [int(r['crowded']) for r in rows if (r['load'], r['threads'], r['version']) == (load, threads, v) and r.get('crowded')]
        copies = f'  extra copies in {min(crowded)} to {max(crowded)} of 1000' if crowded and max(crowded) else ''
        print(f'  {v:26}{st.median(t[v].values()):8.1f} ns  {st.median(ratio):6.2f}x  ({medians[50]:.2f} to {medians[1949]:.2f}){copies}')
