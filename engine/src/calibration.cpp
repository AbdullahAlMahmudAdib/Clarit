#include "calibration.hpp"

#include "json.hpp"
#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <sstream>

namespace lucid {

std::optional<double> Calibration::milliseconds(int w, int h) const {
    auto it = measurements.find(std::to_string(w) + "x" + std::to_string(h));
    if (it == measurements.end()) return std::nullopt;
    return it->second;
}

bool Calibration::isPlausible() const {
    if (measurements.empty()) return false;
    std::vector<std::pair<long long, double>> sorted;
    for (const auto &[key, ms] : measurements) {
        if (!(ms > 0.0 && ms < 10000.0)) return false;
        size_t x = key.find('x');
        if (x == std::string::npos) continue;
        try {
            long long w = std::stoll(key.substr(0, x));
            long long h = std::stoll(key.substr(x + 1));
            if (w <= 0 || h <= 0) continue;
            sorted.emplace_back(w * h, ms);
        } catch (...) { continue; }
    }
    std::sort(sorted.begin(), sorted.end());
    double ceiling = 0.0;
    for (const auto &[px, ms] : sorted) {
        (void)px;
        if (ms < ceiling * 0.9) return false;
        ceiling = std::max(ceiling, ms);
    }
    return true;
}

std::string Calibration::toJson() const {
    Json j = Json::makeObject();
    Json m = Json::makeObject();
    for (const auto &[k, v] : measurements) m.set(k, Json::makeNumber(v));
    j.set("measurements", m);
    j.set("signature", Json::makeString(signature));
    j.set("measuredAt", Json::makeString(measuredAt));
    return stringifyJson(j);
}

std::optional<Calibration> Calibration::fromJsonText(const std::string &text) {
    auto j = parseJson(text);
    if (!j || !j->isObject()) return std::nullopt;
    Calibration c;
    const Json *m = j->find("measurements");
    if (!m || !m->isObject()) return std::nullopt;
    for (const auto &[k, v] : m->obj) {
        if (auto n = v.asNumber()) c.measurements[k] = *n;
    }
    if (auto v = j->find("signature")) if (auto s = v->asString()) c.signature = *s;
    if (auto v = j->find("measuredAt")) if (auto s = v->asString()) c.measuredAt = *s;
    return c;
}

std::string calibrationSignature(const std::string &modelStem,
                                 const std::string &gpuName, uint64_t gpuMemBytes) {
    // Version component bumps when the measured pipeline changes
    // materially (Phase 3: GPU colour conversions) so stale records
    // remeasure — mirrors upstream including CFBundleVersion.
    return gpuName + "|" + std::to_string(gpuMemBytes) + "|" + kernelVersion() + "|1.0.2+p5.5|" + modelStem;
}

std::string calibrationPath() { return stateDir() + "/device-calibration.json"; }

std::optional<Calibration> storedCalibration(const std::string &signature) {
    if (ephemeralMode()) return std::nullopt;
    std::ifstream in(calibrationPath());
    if (!in) return std::nullopt;
    std::stringstream ss; ss << in.rdbuf();
    auto c = Calibration::fromJsonText(ss.str());
    if (!c || c->signature != signature || !c->isPlausible()) return std::nullopt;
    return c;
}

void saveCalibration(const Calibration &c) {
    if (ephemeralMode()) return;
    ensureDirectory(stateDir());
    std::ofstream out(calibrationPath(), std::ios::trunc);
    if (out) out << c.toJson() << "\n";
}

namespace {
std::string nowIso() {
    std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    return buf;
}
}  // namespace

std::optional<Calibration> measureCalibration(const std::vector<std::pair<int, int>> &sizes,
                                              const std::string &signature,
                                              const std::function<double(int, int)> &timeFn) {
    Calibration c;
    c.signature = signature;
    c.measuredAt = nowIso();
    for (const auto &[w, h] : sizes) {
        try {
            double ms = timeFn(w, h);
            if (std::isfinite(ms) && ms > 0.0)
                c.measurements[std::to_string(w) + "x" + std::to_string(h)] = ms;
        } catch (...) {
            // one unusable rung does not cost the others (upstream behaviour)
        }
    }
    if (c.isPlausible()) return c;
    return std::nullopt;
}

double rungCostMs(int w, int h, const Calibration *calibration) {
    if (calibration) {
        if (auto ms = calibration->milliseconds(w, h)) return *ms;
    }
    for (const auto &v : kBootstrapVariants)
        if (v.width == w && v.height == h) return v.milliseconds;
    return HUGE_VAL;
}

std::optional<Variant> selectVariant(int w, int h, double budgetMs, const Calibration *calibration) {
    std::optional<Variant> best;
    const double srcArea = static_cast<double>(std::max(w * h, 1));
    for (const auto &v : kBootstrapVariants) {
        if (v.width < w || v.height < h) continue;
        if (!(rungCostMs(v.width, v.height, calibration) <= budgetMs)) continue;
        if (static_cast<double>(v.width * v.height) > srcArea * 1.5) continue;
        if (!best || v.milliseconds < best->milliseconds) best = v;
    }
    return best;
}

}  // namespace lucid
