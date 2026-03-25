# Gshare Branch Predictor Benchmark Results

## Configuration

- Trace: 401.bzip2-7B (DPC3 SPEC CPU)
- Subset size: 1,523,712 bytes (23,808 instructions)
- Training: grid search over history_bits {8, 10, 12, 14, 16}
- Selected: history_bits=12
- Threads: 1 (single-threaded for consistent measurement)

## Results

| Codec | Ratio | Compressed Size | Notes |
|-------|-------|-----------------|-------|
| **tracezl (gshare)** | **444.2x** | 3,430 bytes | Custom MI codec with gshare prediction residuals |
| xz -6 | 294.2x | 5,180 bytes | Generic compressor |
| zstd -9 | 199.8x | 7,626 bytes | Generic compressor |
| gzip -9 | 49.4x | 30,841 bytes | Generic compressor |

## Performance

| Metric | Value |
|--------|-------|
| Compress speed | 66.6 MB/s |
| Decompress speed | 100.0 MB/s |
| Training time | 248s (grid search over 5 candidates) |
| Round-trip | PASS (byte-for-byte match) |

## Methodology

- tracezl uses a gshare branch predictor to transform branch_taken values into
  prediction residuals before ACE compression, reducing branch-field entropy
- The predictor resets at each compressed frame boundary for chunk-parallel independence
- Generic codecs compress the raw trace bytes without field-stream awareness
- All measurements on the same hardware and trace subset
