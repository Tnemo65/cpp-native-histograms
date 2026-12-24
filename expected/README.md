# Expected bucket numbers

`bucket_index.csv` holds the bucket that the official Prometheus Go client (v1.22.0) picks for each value. Use it to test any native histogram library.

- **schema:** the resolution, from -4 to 8.
- **value_bits:** the exact 64 bits of the value, in hex. Use this column, not the decimal one, because one bit matters here.
- **value:** the same number, for reading.
- **bucket_index:** the answer. Bucket i covers values above 2^((i-1)/2^schema), up to and including 2^(i/2^schema).

The values sit on and one step either side of every bucket limit, for 9 sizes of number, plus the smallest and largest ones and infinity. Zero, negative numbers and NaN aren't included.

Make it again with `go run . -write` in `tests/compare_go`.
