Google Test 1.8.1, as the RocksDB tree vendors it: `fused-src/gtest/gtest.h`,
`gtest-all.cc` and `gtest_main.cc`, taken from
`third-party/gtest-1.8.1/fused-src/gtest/` in async_rocksdb. The sources
carry Google's BSD 3-Clause license in their headers. Only the tests use
them; the library does not.
