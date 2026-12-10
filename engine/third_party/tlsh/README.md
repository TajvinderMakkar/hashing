# TLSH (vendored)

Trend Micro Locality Sensitive Hash, from https://github.com/trendmicro/tlsh
at commit `ebdec8fde93a4ac359437f4f3796c78d3ae433bf` (version 4.x, `VERSION 5.0.2` in
`tlsh_win_version.h`).

Used under the BSD option of the "Apache OR BSD" licence choice in `LICENSE`;
`NOTICE.txt` is the upstream notice.

Only the library files are copied, unmodified: `include/tlsh.h`, `tlsh_impl.h`,
`tlsh_util.h`, `tlsh_win_version.h` and `src/tlsh.cpp`, `tlsh_impl.cpp`, `tlsh_util.cpp`.
Build configuration: 128 buckets, 1-byte checksum, sliding window 5 (the standard
"T1" 72-character digest). Threads (`THREADING_IMPLEMENTED`) are not enabled.

Two upstream defects are worked around outside the vendored files:

- `tlsh_impl.h` chooses the Q-ratio bit-field order with `#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__`.
  MSVC defines neither macro, so the test reads `0 == 0` and picks the big-endian order, which
  swaps the nibbles of the digest's third byte. `engine/CMakeLists.txt` defines both macros
  (little-endian) for the `hv_tlsh` target.
- The fast update path skips the first 4 bytes of the first `update()` call and records them only
  if that call goes past them, so a first call under 5 bytes loses them. `core/src/fuzzy.cpp`
  holds input back until the first call carries at least 5 bytes.

Both are covered by `engine/tests/unit/test_fuzzy.cpp` (all 80 reference digests and 160 reference
distances, and digests that do not depend on how the input is split).

Test vectors (`engine/tests/data/tlsh/`) are upstream's `Testing/example_data` and the
expected outputs `Testing/exp/example_data.128.1.{len.out,len.scores,xlen.scores}_EXP`.
