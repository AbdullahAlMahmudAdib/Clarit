#pragma once
// Tuning + presets + persisted settings. Faithful port of upstream
// EnhancementSession.Tuning (AppCoordinator.swift) defaults, preset
// application, LUCID_TUNING file and LUCID_* env overrides. Slider changes
// are NOT persisted upstream (relaunch = defaults + persisted preset);
// strength/enabled/latencySeconds ARE persisted (here: XDG config JSON).
#include <cstdint>
#include <string>

#include "json.hpp"

namespace lucid {

enum class Strength { Off, Subtle, Standard, Strong };
const char *strengthLabel(Strength s);
const char *strengthDetail(Strength s);
Strength strengthFromName(const std::string &name, Strength fallback);

struct Tuning {
    float sharpness = 0.2f;
    float fine = 0.25f;
    float deblock = 0.0f;
    float sourceDeblock = 0.0f;
    float temporal = 0.50f;
    float blackPoint = 0.020f;
    float whitePoint = 0.990f;
    float contrast = 0.200f;
    float saturation = 1.000f;
    float scalerFactor = 2.0f;
    float micro = 0.0f;
    float lobeScale = 0.7f;
    float mid = 0.0f;
    float presharpen = 0.0f;
    float adaptive = 1.0f;
    float stageSiting = 1.0f;
    float stageDeband = 1.0f;
    float stageOklab = 1.0f;
    float stageLoopFilter = 0.0f;
    float stageMotion = 1.0f;
    float stageTaa = 1.0f;
    float stageCdef = 0.0f;
    float loopFilterQuant = 32.0f;
    float cdefPrimary = 4.0f;
    float cdefSecondary = 2.0f;
    float debandThreshold = 0.008f;
    float debandGuard = 0.005f;
    float grain = 0.0f;
    float grainPhase = 0.0f;
    float taaGamma = 1.25f;
    float taaFeedback = 0.50f;
    float flipCycle = 0.0f;
    float skinProtect = 1.0f;

    void apply(Strength s);
    // BridgeControl tuning dict: only known keys applied (upstream switch).
    void applyDict(const Json &dict);
    Json toDictionary() const;
    static Tuning load();  // defaults <- LUCID_TUNING file <- env overrides
};

struct DetailSettings {
    float sharpness = 0.85f;
    float fine = 0.35f;
    float micro = 0.0f;
    float lobeScale = 1.0f;
    float mid = -0.30f;
    float flatThreshold = 0.004f;
    float edgeThreshold = 0.030f;
    float deblock = 0.30f;
    float sourceDeblock = 0.035f;
    float sourceDeblockRadius = 1.6f;
    float presharpen = 0.0f;
    float adaptive = 1.0f;
    float temporal = 0.5f;
    float motionLow = 0.02f;
    float motionHigh = 0.08f;
    int radius = 1;
    int referenceRadius = 4;
    float blackPoint = 0.02f;
    float whitePoint = 0.99f;
    float contrast = 0.18f;
    float saturation = 1.10f;
    bool stageLoopFilter = false;
    bool stageCdef = false;
    bool stageDeband = false;
    bool stageMotion = true;
    bool stageTaa = false;
    bool stageOklab = false;
    float loopFilterQuant = 32.0f;
    float cdefPrimary = 4.0f;
    float cdefSecondary = 2.0f;
    float debandThreshold = 0.008f;
    float debandGuard = 0.005f;
    float debandRadius = 16.0f;
    float debandIterations = 2.0f;
    float grain = 0.010f;
    float grainPhase = 0.0f;
    float taaGamma = 1.25f;
    float taaFeedback = 0.90f;
    float skinProtect = 1.0f;
    float frame = 0.0f;

    static DetailSettings off() {
        DetailSettings d;
        d.sharpness = 0; d.fine = 0; d.micro = 0; d.lobeScale = 1; d.mid = 0;
        d.flatThreshold = 0; d.edgeThreshold = 1;
        d.deblock = 0; d.sourceDeblock = 0; d.sourceDeblockRadius = 0;
        d.presharpen = 0; d.temporal = 0; d.motionLow = 0; d.motionHigh = 1;
        d.radius = 1; d.blackPoint = 0; d.whitePoint = 1; d.contrast = 0; d.saturation = 1;
        d.stageLoopFilter = d.stageCdef = d.stageDeband = d.stageTaa = d.stageOklab = false;
        d.grain = 0;
        return d;
    }
};

// Upstream Tuning.detailSettings(radius:frame:) mapping.
DetailSettings makeDetailSettings(const Tuning &t, int radius, float frame);

// Persisted settings (XDG config settings.json).
struct PersistedSettings {
    Strength strength = Strength::Standard;
    bool enabled = true;
    double latencySeconds = 0.040;
};
PersistedSettings loadPersistedSettings();
void savePersistedSettings(const PersistedSettings &s);

}  // namespace lucid
