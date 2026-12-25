# What does one scrape cost through a real web server? Sends the request headers of Prometheus 3.17.
# Usage: web_bench.py <web_server> [<web_server that sends headers and body in two writes>]
import http.client, os, statistics as st, subprocess, sys, time
TEXT = 'application/openmetrics-text;version=1.0.0;escaping=allow-utf-8;q=0.5,text/plain;version=1.0.0;escaping=allow-utf-8;q=0.4,text/plain;version=0.0.4;q=0.3,*/*;q=0.2'
NATIVE = 'application/vnd.google.protobuf;proto=io.prometheus.client.MetricFamily;encoding=delimited;q=0.6,' + TEXT
CASES = [('prometheus-cpp, as today', 0, TEXT), ('same metrics, our endpoint, text', 1, TEXT), ('same metrics, our endpoint, binary', 1, NATIVE),
         ('ours, native', 2, NATIVE), ('ours, native + 11 ordinary', 3, NATIVE)]
SCRAPES = 300
print(f'{"1,000 histograms, " + str(SCRAPES) + " scrapes":38}{"KB sent":>9}{"ms, median":>12}{"ms, slowest":>13}{"server CPU ms":>15}')
for number, server in enumerate(sys.argv[1:]):
    if number: print('\nThe same with two writes, headers first')
    ports = [str(19200 + 10 * number + i) for i in range(4)]
    app = subprocess.Popen([server, *ports], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert app.stdout.readline().strip() == 'ready'
    def cpu():  # user + system seconds of the server so far
        fields = open(f'/proc/{app.pid}/stat').read().rsplit(')', 1)[1].split()
        return (int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK')
    for name, port, accept in CASES:
        times, size, before = [], 0, cpu()
        for _ in range(SCRAPES):
            start = time.perf_counter()
            connection = http.client.HTTPConnection('127.0.0.1', int(ports[port]), timeout=20)  # both servers close it after a reply
            connection.request('GET', '/metrics', headers={'Accept': accept, 'Accept-Encoding': 'gzip'})
            reply = connection.getresponse(); size = len(reply.read())
            connection.close()
            times.append(1000 * (time.perf_counter() - start))
            assert reply.status == 200 and reply.headers['Content-Encoding'] == 'gzip'
        print(f'{name:38}{size / 1024:9.1f}{st.median(times):12.2f}{max(times):13.2f}{1000 * (cpu() - before) / SCRAPES:15.2f}')
    app.communicate('\n', timeout=20)
