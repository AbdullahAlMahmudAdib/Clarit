#pragma once
// Device calibration port (upstream DeviceCalibration.swift + the variant
// selector in LearnedUpscaler.swift): measure every rung once on this
// machine, persist keyed by a hardware/OS/build/model signature, reject
// non-monotonic measurements, and fall back to the M4 Pro bootstrap table
// until a record exists.
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace lucid {

struct Variant {
    int width;
    int height;
    double milliseconds;  // bootstrap (M4 Pro whole-call) measurement
};

// Upstream bootstrap table (LearnedUpscaler.variants), kept as bootstrap.
inline constexpr Variant kBootstrapVariants[] = {
    {256, 144, 2.9}, {320, 180, 3.7}, {432, 240, 5.8}, {480, 270, 6.8},
    {640, 360, 10.7}, {864, 480, 17.8}, {1280, 720, 21.0},
};
inline constexpr double kBudgetMilliseconds30 = 1000.0 / 30.0;

struct Calibration {
    std::map<std::string, double> measurements;  // "<w>x<h>" -> ms
    std::string signature;
    std::string measuredAt;  // ISO-8601 UTC

    std::optional<double> milliseconds(int w, int h) const;
    bool isPlausible() const;
    std::string toJson() const;
    static std::optional<Calibration> fromJsonText(const std::string &text);
};

// signature: "<gpu name>|<global mem bytes>|<kernel>|<app version>|<stem>"
std::string calibrationSignature(const std::string &modelStem,
                                 const std::string &gpuName, uint64_t gpuMemBytes);

std::string calibrationPath();
std::optional<Calibration> storedCalibration(const std::string &signature);
void saveCalibration(const Calibration &c);

// Measure every size with timeFn(w,h)->ms (throws on failure per-size),
// keep plausible results only. Mirrors upstream measure().
std::optional<Calibration> measureCalibration(const std::vector<std::pair<int, int>> &sizes,
                                              const std::string &signature,
                                              const std::function<double(int, int)> &timeFn);

double rungCostMs(int w, int h, const Calibration *calibration);
std::optional<Variant> selectVariant(int w, int h, double budgetMs, const Calibration *calibration);
inline std::optional<Variant> selectVariant30(int w, int h, const Calibration *calibration) {
    return selectVariant(w, h, kBudgetMilliseconds30, calibration);
}
inline bool supportsSize(int w, int h, const Calibration *calibration) {
    return selectVariant30(w, h, calibration).has_value();
}

}  // namespace lucid
