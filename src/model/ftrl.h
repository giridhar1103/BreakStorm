// Online logistic regression with FTRL-Proximal (McMahan et al., "Ad Click
// Prediction: a View from the Trenches", KDD 2013).
//
// Weights live in a hashed table of per-coordinate (z, n) pairs and are
// derived lazily, so L1 keeps most of them exactly zero. Workers read and
// update the table without locks (Hogwild style): an occasional lost update
// costs a little accuracy and nothing else, which is the usual trade in
// production click models.
//
// Health is tracked as predictions meet labels: log loss, AUC over the last
// few thousand outcomes, and a calibration table (predicted vs observed).
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bs {

struct FtrlOptions {
  int bits = 20;         // 2^bits coordinates
  double alpha = 0.08;   // learning rate scale
  double beta = 1.0;
  double l1 = 0.5;
  double l2 = 1.0;
  // Starting point before anything is learned: logit(2%). An untrained model
  // would otherwise say 50% and make every CPC bid look 25 times too valuable.
  double base_logit = -3.9;
};

class Ftrl {
 public:
  explicit Ftrl(FtrlOptions opts = {});

  // Predicted probability for the given feature ids.
  double predict(const uint64_t* f, int n) const;
  // One gradient step for a labelled example; p is the model's own prediction.
  void update(const uint64_t* f, int n, double p, int label);

  // Record a prediction next to its outcome for the health numbers.
  void observe(double p, int label);

  // Checkpoints: the whole weight table plus the update count. save() writes
  // a temp file and renames it, so a crash mid-write never leaves a broken file.
  bool save(const std::string& path) const;
  bool load(const std::string& path);

  struct Health {
    uint64_t updates = 0;
    uint64_t window = 0;     // outcomes behind logloss, AUC and calibration
    double logloss = 0;      // over the recent window
    double auc = 0.5;        // over the recent window
    double mean_pred = 0;
    double mean_label = 0;
    uint64_t nonzero = 0;    // weights that are not exactly zero (sampled)
    // Calibration bins: predicted mean, observed rate, count.
    std::vector<std::array<double, 3>> calibration;
  };
  Health health() const;

 private:
  size_t slot(uint64_t f) const { return static_cast<size_t>(f) & mask_; }
  double weight(size_t i) const;

  FtrlOptions o_;
  size_t mask_;
  std::unique_ptr<std::atomic<float>[]> z_;
  std::unique_ptr<std::atomic<float>[]> n_;
  std::atomic<uint64_t> updates_{0};

  static constexpr size_t kWindow = 20000;
  static constexpr int kBins = 10;
  mutable std::mutex mu_;
  std::vector<std::pair<float, uint8_t>> recent_;  // ring of (prediction, label)
  size_t recent_next_ = 0;
};

}  // namespace bs
