#pragma once

#include <math.h>
#include <stdint.h>

// Independent of Arduino so the control algorithm can be tested on a PC.
namespace cooling {
constexpr uint32_t HDD_TIMEOUT_MS = 90000;
constexpr uint32_t STARTUP_MS = 3000;
constexpr uint32_t TACH_TIMEOUT_MS = 15000;
constexpr uint32_t HISTORY_WINDOW_MS = 300000;
constexpr uint32_t HISTORY_MAX_GAP_MS = 30000;
constexpr float HDD_EMERGENCY_C = 50.0f;
constexpr float AIR_EMERGENCY_C = 40.0f;

struct Point { float temperature; float duty; };
// Starting values: calibrate for the actual drive, case and fan.
constexpr Point HDD_CURVE[] = {{35, 40}, {40, 50}, {45, 70}, {50, 100}};
constexpr Point AIR_CURVE[] = {{25, 40}, {30, 50}, {35, 70}, {40, 100}};

inline float curve(float temperature, const Point* points, unsigned count) {
  if (temperature <= points[0].temperature) return points[0].duty;
  for (unsigned i = 1; i < count; ++i) {
    if (temperature <= points[i].temperature) {
      const float ratio = (temperature - points[i - 1].temperature) /
                          (points[i].temperature - points[i - 1].temperature);
      return points[i - 1].duty + ratio * (points[i].duty - points[i - 1].duty);
    }
  }
  return points[count - 1].duty;
}

inline float hysteresis(float value, float previous) {
  if (isnan(previous) || value > previous) return value;
  return value < previous - 2.0f ? value + 2.0f : previous;
}

class Controller {
 public:
  float duty = 100.0f;
  float hddDemand = NAN;
  float airDemand = NAN;
  float riseCelsius = NAN;
  bool boost = false;
  bool failsafe = true;

  void recordHdd(float value, uint32_t now) {
    if (historyCount_ && now - lastHistoryAt_ > HISTORY_MAX_GAP_MS) clearHistory();
    // Keep samples spanning five minutes, with a small allowance for scheduling jitter.
    if (historyCount_ == kHistorySize) {
      historyStart_ = (historyStart_ + 1) % kHistorySize;
      --historyCount_;
    }
    const unsigned index = (historyStart_ + historyCount_) % kHistorySize;
    history_[index] = {now, value};
    ++historyCount_;
    lastHistoryAt_ = now;
    while (historyCount_ > 1) {
      const unsigned next = (historyStart_ + 1) % kHistorySize;
      if (now - history_[next].at < HISTORY_WINDOW_MS) break;
      historyStart_ = next;
      --historyCount_;
    }
    riseCelsius = NAN;
    if (historyCount_ > 1 && now - history_[historyStart_].at >= HISTORY_WINDOW_MS &&
        now - history_[historyStart_].at <= HISTORY_WINDOW_MS + HISTORY_MAX_GAP_MS) {
      riseCelsius = value - history_[historyStart_].value;
    }
  }

  void invalidateHdd() { clearHistory(); heldHdd_ = NAN; }

  void update(uint32_t now, float hdd, float air, bool hddValid, bool airValid,
              bool wifiConnected, bool tachFault) {
    if (!hddValid) { heldHdd_ = NAN; clearHistory(); }
    if (!airValid) heldAir_ = NAN;
    if (hddValid) heldHdd_ = hysteresis(hdd, heldHdd_);
    if (airValid) heldAir_ = hysteresis(air, heldAir_);
    boost = hddValid && hdd >= 40.0f && !isnan(riseCelsius) && riseCelsius >= 2.0f;
    hddDemand = hddValid ? curve(heldHdd_, HDD_CURVE, 4) + (boost ? 10.0f : 0.0f) : NAN;
    if (!isnan(hddDemand) && hddDemand > 100.0f) hddDemand = 100.0f;
    airDemand = airValid ? curve(heldAir_, AIR_CURVE, 4) : NAN;
    failsafe = !wifiConnected || !hddValid || !airValid || tachFault ||
               now < STARTUP_MS || (hddValid && hdd >= HDD_EMERGENCY_C) ||
               (airValid && air >= AIR_EMERGENCY_C);
    const float target = failsafe ? 100.0f : (hddDemand > airDemand ? hddDemand : airDemand);
    if (target >= duty) {
      duty = target;
      lastDecreaseAt_ = now;
    } else if (now - lastDecreaseAt_ >= 30000) {
      const uint32_t steps = (now - lastDecreaseAt_) / 30000;
      duty -= 5.0f * steps;
      if (duty < target) duty = target;
      lastDecreaseAt_ += steps * 30000;
    }
  }

 private:
  struct Sample { uint32_t at; float value; };
  static constexpr unsigned kHistorySize = 32;
  Sample history_[kHistorySize]{};
  unsigned historyStart_ = 0;
  unsigned historyCount_ = 0;
  uint32_t lastHistoryAt_ = 0;
  uint32_t lastDecreaseAt_ = 0;
  float heldHdd_ = NAN;
  float heldAir_ = NAN;
  void clearHistory() { historyStart_ = historyCount_ = 0; riseCelsius = NAN; }
};
}  // namespace cooling
