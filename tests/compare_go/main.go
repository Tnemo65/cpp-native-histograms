// Runs the same values through our C++ code and the official Prometheus Go client, then compares every field.
// Usage: go run . path/to/encode_cases
//
//	go run . -write    prints the Go client's bucket numbers, for expected/bucket_index.csv
package main

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"math"
	"math/rand"
	"os"
	"os/exec"

	"github.com/prometheus/client_golang/prometheus"
	dto "github.com/prometheus/client_model/go"
	"google.golang.org/protobuf/encoding/protodelim"
	"google.golang.org/protobuf/proto"
)

type testCase struct {
	group         string
	schema        int32
	maxBuckets    uint32
	zeroThreshold float64
	split         uint32
	values        []float64
	classic       []float64
}

const defaultZero = 0x1p-128

func check(err error) {
	if err != nil {
		panic(err)
	}
}

// goAnswer returns the Go client's two snapshots of a case.
func goAnswer(c testCase) [2]*dto.MetricFamily {
	zero := c.zeroThreshold
	if zero == 0 {
		zero = prometheus.NativeHistogramZeroThresholdZero
	}
	h := prometheus.NewHistogram(prometheus.HistogramOpts{
		Name: "test_seconds", Help: "Help text.",
		ConstLabels: prometheus.Labels{"service": "a", "path": "/café \"x\"\\\n"},
		// Go picks the finest schema whose growth per bucket is no more than this factor.
		NativeHistogramBucketFactor:    math.Pow(2, math.Pow(2, float64(-c.schema))) * 1.0001,
		NativeHistogramMaxBucketNumber: c.maxBuckets,
		NativeHistogramZeroThreshold:   zero,
		Buckets:                        c.classic,
	})
	snapshot := func() *dto.MetricFamily {
		m := &dto.Metric{}
		check(h.Write(m))
		m.Histogram.CreatedTimestamp = nil // we don't send it
		return &dto.MetricFamily{Name: proto.String("test_seconds"), Help: proto.String("Help text."),
			Type: dto.MetricType_HISTOGRAM.Enum(), Metric: []*dto.Metric{m}}
	}
	var out [2]*dto.MetricFamily
	for i := 0; i <= len(c.values); i++ {
		if uint32(i) == c.split {
			out[0] = snapshot()
		}
		if i < len(c.values) {
			h.Observe(c.values[i])
		}
	}
	out[1] = snapshot()
	return out
}

func cases(emit func(testCase)) {
	special := []float64{0, math.Copysign(0, -1), math.NaN(), math.Inf(1), math.Inf(-1), math.MaxFloat64, -math.MaxFloat64,
		math.SmallestNonzeroFloat64, -math.SmallestNonzeroFloat64, 0x1p-1022, math.Float64frombits(0x000fffffffffffff), defaultZero,
		math.Nextafter(defaultZero, 1), math.Nextafter(defaultZero, 0), 1, 2, 0.5, 4, 1e-9, 1e9}
	for schema := int32(-4); schema <= 8; schema++ {
		for _, zero := range []float64{0, defaultZero, 0.001} {
			emit(testCase{"empty histogram", schema, 0, zero, 0, nil, nil})
			for _, v := range special {
				emit(testCase{"special value", schema, 0, zero, 0, []float64{v}, []float64{-1, 0, 1, 2}})
			}
		}
		// One value per histogram, so two mistakes can't cancel out: each limit, and one step either side.
		n := 1
		if schema > 0 {
			n = 1 << schema
		}
		step := 1 + n/16 // every power of two for coarse schemas, a spread of them for fine ones
		for exp := -1074; exp <= 1023; exp += step {
			for i := 0; i < n; i++ {
				bound := math.Ldexp(goBound(schema, i), exp+1)
				for _, v := range []float64{math.Nextafter(bound, 0), bound, math.Nextafter(bound, math.Inf(1))} {
					if i%2 == 1 {
						v = -v
					}
					emit(testCase{"on or beside a limit", schema, 0, 0, 0, []float64{v}, nil})
				}
			}
		}
	}
	// Whole streams, with bucket limits low enough to force merging, and a scrape part-way through.
	rng := rand.New(rand.NewSource(1))
	for k := 0; k < 4000; k++ {
		c := testCase{"random stream", int32(rng.Intn(13) - 4), []uint32{0, 1, 5, 20, 160}[rng.Intn(5)],
			[]float64{0, defaultZero, 0.001}[rng.Intn(3)], 0, make([]float64, rng.Intn(600)), nil}
		width, negative := rng.Float64()*6, rng.Float64()*0.5
		for i := range c.values {
			v := math.Exp(rng.NormFloat64()*width - 5)
			if rng.Float64() < negative {
				v = -v
			}
			if rng.Intn(200) == 0 {
				v = special[rng.Intn(len(special))]
			}
			c.values[i] = v
		}
		c.split = uint32(rng.Intn(len(c.values) + 1))
		if k%2 == 0 { // half of them also carry ordinary buckets, some with values exactly on a limit
			c.classic = [][]float64{{0.001, 0.01, 0.1, 1}, {-1, 0, 0.005, 2, math.Inf(1)}, prometheus.DefBuckets}[rng.Intn(3)]
			for i := range c.values {
				if rng.Intn(10) == 0 {
					c.values[i] = c.classic[rng.Intn(len(c.classic))]
				}
			}
		}
		emit(c)
	}
}

// goBound finds a bucket limit by asking the Go client itself: it searches for the largest number
// in [0.5, 1) that Go still puts in the same bucket. So the test doesn't rely on our own table.
var boundCache = map[[2]int32]float64{}

func goBound(schema int32, i int) float64 {
	if i == 0 {
		return 0.5
	}
	key := [2]int32{schema, int32(i)}
	if b, ok := boundCache[key]; ok {
		return b
	}
	lo, hi := math.Float64bits(0.5), math.Float64bits(1)
	for lo+1 < hi { // values just above 0.5 are in bucket -n+1; the limit of bucket -n+i is what we want
		mid := (lo + hi) / 2
		a := goAnswer(testCase{"", schema, 0, 0, 0, []float64{math.Float64frombits(mid)}, nil})
		if a[1].Metric[0].Histogram.PositiveSpan[0].GetOffset() <= int32(i)-int32(1)<<schema {
			lo = mid
		} else {
			hi = mid
		}
	}
	boundCache[key] = math.Float64frombits(lo)
	return boundCache[key]
}

// writeExpected prints one line per value: the schema, the value's exact bits, the value, and Go's bucket number.
func writeExpected() {
	w := bufio.NewWriter(os.Stdout)
	defer w.Flush()
	fmt.Fprintln(w, "schema,value_bits,value,bucket_index")
	for schema := int32(-4); schema <= 8; schema++ {
		n := 1
		if schema > 0 {
			n = 1 << schema
		}
		row := func(v float64) {
			m := goAnswer(testCase{"", schema, 0, 0, 0, []float64{v}, nil})[1].Metric[0].Histogram
			fmt.Fprintf(w, "%d,%016x,%v,%d\n", schema, math.Float64bits(v), v, m.PositiveSpan[0].GetOffset())
		}
		for _, v := range []float64{math.SmallestNonzeroFloat64, math.Float64frombits(0x000fffffffffffff), 0x1p-1022, math.MaxFloat64, math.Inf(1)} {
			row(v)
		}
		for _, exp := range []int{-1000, -30, -10, -1, 0, 1, 10, 30, 1000} {
			for i := 0; i < n; i++ {
				bound := math.Ldexp(goBound(schema, i), exp+1)
				for _, v := range []float64{math.Nextafter(bound, 0), bound, math.Nextafter(bound, math.Inf(1))} {
					row(v)
				}
			}
		}
	}
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "-write" {
		writeExpected()
		return
	}
	cmd := exec.Command(os.Args[1])
	cmd.Stderr = os.Stderr
	in, err := cmd.StdinPipe()
	check(err)
	out, err := cmd.StdoutPipe()
	check(err)
	check(cmd.Start())
	queue := make(chan testCase, 100000)
	go func() {
		w := bufio.NewWriterSize(in, 1<<20)
		cases(func(c testCase) {
			for _, x := range []any{c.schema, c.maxBuckets, c.zeroThreshold, c.split, uint32(len(c.values)), c.values, uint32(len(c.classic)), c.classic} {
				check(binary.Write(w, binary.LittleEndian, x))
			}
			queue <- c
		})
		check(w.Flush())
		check(in.Close())
		close(queue)
	}()
	r := bufio.NewReaderSize(out, 1<<20)
	total, wrong, order, merged := map[string]int{}, map[string]int{}, []string{}, 0
	for c := range queue {
		if total[c.group] == 0 {
			order = append(order, c.group)
		}
		total[c.group]++
		want, same := goAnswer(c), true
		for i := range want {
			got := &dto.MetricFamily{}
			check(protodelim.UnmarshalFrom(r, got))
			if !proto.Equal(got, want[i]) {
				if same && wrong[c.group] < 2 {
					fmt.Printf("DIFFERENT %+v\n  ours %v\n  go   %v\n", c.group, got, want[i])
				}
				same = false
			}
		}
		if !same {
			wrong[c.group]++
		}
		if want[1].Metric[0].Histogram.GetSchema() < c.schema {
			merged++
		}
	}
	check(cmd.Wait())
	bad := 0
	for _, g := range order {
		fmt.Printf("%-22s %7d cases, %d different\n", g, total[g], wrong[g])
		bad += wrong[g]
	}
	fmt.Printf("streams where buckets were merged: %d\n", merged)
	if bad > 0 || merged == 0 {
		fmt.Println("RESULT: FAILED")
		os.Exit(1)
	}
	fmt.Println("RESULT: no differences from the Go client")
}
