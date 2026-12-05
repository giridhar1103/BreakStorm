#include "model/ftrl.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace bs {

Ftrl::Ftrl(FtrlOptions opts)
    : o_(opts),
      mask_((size_t{1} << opts.bits) - 1),
      z_(new std::atomic<float>[size_t{1} << opts.bits]),
      n_(new std::atomic<float>[size_t{1} << opts.bits]) {
  for (size_t i = 0; i <= mask_; ++i) {
    z_[i].store(0.f, std::memory_order_relaxed);
    n_[i].store(0.f, std::memory_order_relaxed);
  }
  recent_.reserve(kWindow);
}

double Ftrl::weight(size_t i) const {
  const double z = z_[i].load(std::memory_order_relaxed);
  if (std::fabs(z) <= o_.l1) return 0.0;
  const double n = n_[i].load(std::memory_order_relaxed);
  const double sign = z < 0 ? -1.0 : 1.0;
  return -(z - sign * o_.l1) / ((o_.beta + std::sqrt(n)) / o_.alpha + o_.l2);
}

double Ftrl::predict(const uint64_t* f, int n) const {
  double logit = o_.base_logit;
  for (int k = 0; k < n; ++k) logit += weight(slot(f[k]));
  logit = std::clamp(logit, -35.0, 35.0);
  return 1.0 / (1.0 + std::exp(-logit));
}

void Ftrl::update(const uint64_t* f, int n, double p, int label) {
  const double g = p - static_cast<double>(label);  // gradient of log loss for every active feature
  for (int k = 0; k < n; ++k) {
    const size_t i = slot(f[k]);
    const double w = weight(i);
    const double ni = n_[i].load(std::memory_order_relaxed);
    const double sigma = (std::sqrt(ni + g * g) - std::sqrt(ni)) / o_.alpha;
    z_[i].store(static_cast<float>(z_[i].load(std::memory_order_relaxed) + g - sigma * w), std::memory_order_relaxed);
    n_[i].store(static_cast<float>(ni + g * g), std::memory_order_relaxed);
  }
  updates_.fetch_add(1, std::memory_order_relaxed);
}

void Ftrl::observe(double p, int label) {
  std::lock_guard<std::mutex> lock(mu_);
  std::pair<float, uint8_t> e{static_cast<float>(p), static_cast<uint8_t>(label ? 1 : 0)};
  if (recent_.size() < kWindow) {
    recent_.push_back(e);
  } else {
    recent_[recent_next_] = e;
    recent_next_ = (recent_next_ + 1) % kWindow;
  }
}

Ftrl::Health Ftrl::health() const {
  Health h;
  h.updates = updates_.load(std::memory_order_relaxed);
  std::vector<std::pair<float, uint8_t>> v;
  {
    std::lock_guard<std::mutex> lock(mu_);
    v = recent_;
  }
  // Sampled sparsity: every 64th coordinate.
  uint64_t nz = 0;
  for (size_t i = 0; i <= mask_; i += 64) nz += weight(i) != 0.0 ? 1 : 0;
  h.nonzero = nz * 64;
  h.window = v.size();
  if (v.empty()) return h;

  double ll = 0, sp = 0, sy = 0;
  std::array<double, kBins> bp{}, by{}, bn{};
  for (const auto& [p, y] : v) {
    const double q = std::clamp(static_cast<double>(p), 1e-7, 1 - 1e-7);
    ll -= y ? std::log(q) : std::log(1 - q);
    sp += p;
    sy += y;
    // Bins are spread over the range real response rates live in (0 to 10%).
    int b = std::min(kBins - 1, static_cast<int>(p / 0.01));
    bp[b] += p;
    by[b] += y;
    bn[b] += 1;
  }
  const double cnt = static_cast<double>(v.size());
  h.logloss = ll / cnt;
  h.mean_pred = sp / cnt;
  h.mean_label = sy / cnt;
  for (int b = 0; b < kBins; ++b) {
    if (bn[b] > 0) h.calibration.push_back({bp[b] / bn[b], by[b] / bn[b], bn[b]});
  }

  // AUC by ranking: probability a random positive outscores a random negative.
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  double pos = 0, neg = 0, rank_sum = 0;
  size_t i = 0;
  while (i < v.size()) {
    size_t j = i;
    while (j < v.size() && v[j].first == v[i].first) ++j;
    const double avg_rank = (static_cast<double>(i) + static_cast<double>(j) + 1) / 2.0;  // ties share a rank
    for (size_t k = i; k < j; ++k) {
      if (v[k].second) {
        rank_sum += avg_rank;
        pos += 1;
      } else {
        neg += 1;
      }
    }
    i = j;
  }
  if (pos > 0 && neg > 0) h.auc = (rank_sum - pos * (pos + 1) / 2.0) / (pos * neg);
  return h;
}

}  // namespace bs

namespace bs {

namespace {
constexpr char kMagic[8] = {'B', 'S', 'F', 'T', 'R', 'L', '0', '1'};
}

bool Ftrl::save(const std::string& path) const {
  const std::string tmp = path + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f) return false;
  const uint32_t bits = static_cast<uint32_t>(o_.bits);
  const uint64_t updates = updates_.load(std::memory_order_relaxed);
  bool ok = std::fwrite(kMagic, 1, sizeof kMagic, f) == sizeof kMagic && std::fwrite(&bits, sizeof bits, 1, f) == 1 &&
            std::fwrite(&updates, sizeof updates, 1, f) == 1;
  std::vector<float> buf(mask_ + 1);
  for (int arr = 0; ok && arr < 2; ++arr) {
    const std::atomic<float>* a = arr == 0 ? z_.get() : n_.get();
    for (size_t i = 0; i <= mask_; ++i) buf[i] = a[i].load(std::memory_order_relaxed);
    ok = std::fwrite(buf.data(), sizeof(float), buf.size(), f) == buf.size();
  }
  ok = std::fclose(f) == 0 && ok;
  if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) {
    std::remove(tmp.c_str());
    return false;
  }
  return true;
}

bool Ftrl::load(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char magic[8];
  uint32_t bits = 0;
  uint64_t updates = 0;
  bool ok = std::fread(magic, 1, sizeof magic, f) == sizeof magic && std::memcmp(magic, kMagic, sizeof magic) == 0 &&
            std::fread(&bits, sizeof bits, 1, f) == 1 && bits == static_cast<uint32_t>(o_.bits) &&
            std::fread(&updates, sizeof updates, 1, f) == 1;
  std::vector<float> z(mask_ + 1), n(mask_ + 1);
  ok = ok && std::fread(z.data(), sizeof(float), z.size(), f) == z.size() &&
       std::fread(n.data(), sizeof(float), n.size(), f) == n.size();
  std::fclose(f);
  if (!ok) return false;
  for (size_t i = 0; i <= mask_; ++i) {
    z_[i].store(z[i], std::memory_order_relaxed);
    n_[i].store(n[i], std::memory_order_relaxed);
  }
  updates_.store(updates, std::memory_order_relaxed);
  return true;
}

}  // namespace bs
