#include "check.h"
#include "freq/freq_store.h"

using bs::Exposure;
using bs::FreqStore;

TEST(freq_records_and_snapshots) {
  FreqStore fs(4096, 3600);
  Exposure e[2] = {{1, 10, 1000}, {2, 20, 1005}};
  fs.record(42, e, 2);
  Exposure out[FreqStore::kRing];
  int n = fs.snapshot(42, 1010, out);
  CHECK_EQ(n, 2);
  CHECK_EQ(out[0].campaign, 1u);
  CHECK_EQ(out[1].creative, 20u);
  CHECK_EQ(fs.snapshot(43, 1010, out), 0);
}

TEST(freq_drops_exposures_outside_window) {
  FreqStore fs(4096, 100);
  Exposure e[1] = {{1, 1, 1000}};
  fs.record(7, e, 1);
  Exposure out[FreqStore::kRing];
  CHECK_EQ(fs.snapshot(7, 1050, out), 1);
  CHECK_EQ(fs.snapshot(7, 1200, out), 0);
}

TEST(freq_ring_keeps_latest) {
  FreqStore fs(4096, 100000);
  for (uint32_t i = 0; i < 40; ++i) {
    Exposure e{i, i, 1000 + i};
    fs.record(9, &e, 1);
  }
  Exposure out[FreqStore::kRing];
  int n = fs.snapshot(9, 2000, out);
  CHECK_EQ(n, FreqStore::kRing);
  uint32_t min_ts = 0xffffffff;
  for (int i = 0; i < n; ++i) min_ts = out[i].ts < min_ts ? out[i].ts : min_ts;
  CHECK_EQ(min_ts, 1000u + 40 - FreqStore::kRing);
}

TEST(freq_memory_stays_bounded) {
  FreqStore fs(256 * 16, 3600);  // one probe window per shard
  for (uint64_t hh = 1; hh <= 50000; ++hh) {
    Exposure e{1, 1, 5000};
    fs.record(hh, &e, 1);
  }
  CHECK(fs.occupied() <= fs.capacity());
  CHECK(fs.evictions() > 0);
  // The most recent household must still be there.
  Exposure out[FreqStore::kRing];
  CHECK_EQ(fs.snapshot(50000, 5001, out), 1);
}

TEST(freq_reuses_expired_slots_without_eviction) {
  FreqStore fs(256 * 16, 10);
  for (uint64_t hh = 1; hh <= 20000; ++hh) {
    Exposure e{1, 1, static_cast<uint32_t>(1000 + hh * 100)};  // each earlier one is expired
    fs.record(hh, &e, 1);
  }
  CHECK_EQ(fs.evictions(), uint64_t{0});
}
