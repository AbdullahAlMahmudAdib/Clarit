#include "tuning.hpp"

#include "util.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace lucid {

const char *strengthLabel(Strength s) {
    switch (s) {
        case Strength::Off: return "Clean";
        case Strength::Subtle: return "Subtle";
        case Strength::Standard: return "Standard";
        case Strength::Strong: return "Strong";
    }
    return "Standard";
}
const char *strengthDetail(Strength s) {
    switch (s) {
        case Strength::Off: return "Reconstruction with the original color and contrast";
        case Strength::Subtle: return "Gentle detail and a light touch on contrast";
        case Strength::Standard: return "Balanced detail for everyday streaming";
        case Strength::Strong: return "For very soft sources";
    }
    return "";
}
Strength strengthFromName(const std::string &name, Strength fallback) {
    if (name == "off") return Strength::Off;
    if (name == "subtle") return Strength::Subtle;
    if (name == "standard") return Strength::Standard;
    if (name == "strong") return Strength::Strong;
    return fallback;
}

void Tuning::apply(Strength s) {
    switch (s) {
        case Strength::Off:
            sharpness = 0; fine = 0; blackPoint = 0; whitePoint = 1;
            contrast = 0; saturation = 1; sourceDeblock = 0; micro = 0;
            break;
        case Strength::Subtle:
            sharpness = 0.40f; fine = 0; blackPoint = 0.020f; whitePoint = 0.990f;
            contrast = 0.10f; saturation = 1.0f; sourceDeblock = 0; micro = 0;
            break;
        case Strength::Standard:
            sharpness = 0.75f; fine = 0; blackPoint = 0.020f; whitePoint = 0.990f;
            contrast = 0.20f; saturation = 1.0f; sourceDeblock = 0; micro = 0;
            break;
        case Strength::Strong:
            sharpness = 1.00f; fine = 0; blackPoint = 0.030f; whitePoint = 0.985f;
            contrast = 0.30f; saturation = 1.0f; sourceDeblock = 0; micro = 0;
            break;
    }
}

namespace {
void setIfNumber(Tuning &t, const Json &dict, const char *key, float Tuning::*field) {
    if (const Json *v = dict.find(key)) if (auto n = v->asNumber()) t.*field = static_cast<float>(*n);
}
}  // namespace

void Tuning::applyDict(const Json &dict) {
    if (!dict.isObject()) return;
    setIfNumber(*this, dict, "sharpness", &Tuning::sharpness);
    setIfNumber(*this, dict, "fine", &Tuning::fine);
    setIfNumber(*this, dict, "deblock", &Tuning::deblock);
    setIfNumber(*this, dict, "sourceDeblock", &Tuning::sourceDeblock);
    setIfNumber(*this, dict, "temporal", &Tuning::temporal);
    setIfNumber(*this, dict, "blackPoint", &Tuning::blackPoint);
    setIfNumber(*this, dict, "whitePoint", &Tuning::whitePoint);
    setIfNumber(*this, dict, "contrast", &Tuning::contrast);
    setIfNumber(*this, dict, "saturation", &Tuning::saturation);
    setIfNumber(*this, dict, "micro", &Tuning::micro);
    setIfNumber(*this, dict, "lobeScale", &Tuning::lobeScale);
    setIfNumber(*this, dict, "mid", &Tuning::mid);
    setIfNumber(*this, dict, "presharpen", &Tuning::presharpen);
    setIfNumber(*this, dict, "adaptive", &Tuning::adaptive);
    setIfNumber(*this, dict, "skinProtect", &Tuning::skinProtect);
    setIfNumber(*this, dict, "taaFeedback", &Tuning::taaFeedback);
    setIfNumber(*this, dict, "flipCycle", &Tuning::flipCycle);
    setIfNumber(*this, dict, "taaGamma", &Tuning::taaGamma);
    setIfNumber(*this, dict, "grain", &Tuning::grain);
    setIfNumber(*this, dict, "grainPhase", &Tuning::grainPhase);
    setIfNumber(*this, dict, "debandThreshold", &Tuning::debandThreshold);
    setIfNumber(*this, dict, "debandGuard", &Tuning::debandGuard);
    setIfNumber(*this, dict, "cdefSecondary", &Tuning::cdefSecondary);
    setIfNumber(*this, dict, "cdefPrimary", &Tuning::cdefPrimary);
    setIfNumber(*this, dict, "loopFilterQuant", &Tuning::loopFilterQuant);
    setIfNumber(*this, dict, "stageCdef", &Tuning::stageCdef);
    setIfNumber(*this, dict, "stageMotion", &Tuning::stageMotion);
    setIfNumber(*this, dict, "stageTaa", &Tuning::stageTaa);
    setIfNumber(*this, dict, "stageLoopFilter", &Tuning::stageLoopFilter);
    setIfNumber(*this, dict, "stageOklab", &Tuning::stageOklab);
    setIfNumber(*this, dict, "stageDeband", &Tuning::stageDeband);
    setIfNumber(*this, dict, "stageSiting", &Tuning::stageSiting);
}

Json Tuning::toDictionary() const {
    Json d = Json::makeObject();
    auto put = [&](const char *k, float v) { d.set(k, Json::makeNumber(v)); };
    put("sharpness", sharpness); put("fine", fine); put("deblock", deblock);
    put("sourceDeblock", sourceDeblock); put("temporal", temporal);
    put("blackPoint", blackPoint); put("whitePoint", whitePoint); put("contrast", contrast);
    put("saturation", saturation); put("micro", micro); put("lobeScale", lobeScale);
    put("mid", mid); put("presharpen", presharpen); put("adaptive", adaptive);
    put("stageSiting", stageSiting); put("stageDeband", stageDeband); put("stageOklab", stageOklab);
    put("stageMotion", stageMotion); put("stageLoopFilter", stageLoopFilter); put("stageTaa", stageTaa);
    put("stageCdef", stageCdef); put("loopFilterQuant", loopFilterQuant);
    put("cdefPrimary", cdefPrimary); put("cdefSecondary", cdefSecondary);
    put("debandThreshold", debandThreshold); put("debandGuard", debandGuard);
    put("grain", grain); put("grainPhase", grainPhase); put("taaGamma", taaGamma);
    put("taaFeedback", taaFeedback); put("flipCycle", flipCycle); put("skinProtect", skinProtect);
    return d;
}

Tuning Tuning::load() {
    Tuning t;
    if (auto path = envVar("LUCID_TUNING")) {
        std::ifstream in(*path);
        if (in) {
            std::stringstream ss; ss << in.rdbuf();
            if (auto j = parseJson(ss.str())) t.applyDict(*j);
        }
    }
    auto f = [&](const char *name, float &field) {
        if (auto v = envVar(name)) {
            try { field = std::stof(*v); } catch (...) {}
        }
    };
    f("LUCID_SHARP", t.sharpness); f("LUCID_FINE", t.fine); f("LUCID_DEBLOCK", t.deblock);
    f("LUCID_SRC_DEBLOCK", t.sourceDeblock); f("LUCID_TEMPORAL", t.temporal);
    f("LUCID_BLACK", t.blackPoint); f("LUCID_WHITE", t.whitePoint); f("LUCID_CONTRAST", t.contrast);
    f("LUCID_SAT", t.saturation); f("LUCID_SCALE", t.scalerFactor); f("LUCID_MICRO", t.micro);
    f("LUCID_LOBE", t.lobeScale); f("LUCID_MID", t.mid); f("LUCID_PRESHARP", t.presharpen);
    f("LUCID_ADAPTIVE", t.adaptive); f("LUCID_SKINPROTECT", t.skinProtect);
    f("LUCID_TAAFEEDBACK", t.taaFeedback); f("LUCID_FLIPCYCLE", t.flipCycle);
    f("LUCID_TAAGAMMA", t.taaGamma); f("LUCID_GRAIN", t.grain); f("LUCID_GRAINPHASE", t.grainPhase);
    f("LUCID_DEBANDTHRESHOLD", t.debandThreshold); f("LUCID_DEBANDGUARD", t.debandGuard);
    f("LUCID_CDEFSECONDARY", t.cdefSecondary); f("LUCID_CDEFPRIMARY", t.cdefPrimary);
    f("LUCID_LOOPFILTERQUANT", t.loopFilterQuant); f("LUCID_STAGECDEF", t.stageCdef);
    f("LUCID_STAGEMOTION", t.stageMotion); f("LUCID_STAGETAA", t.stageTaa);
    f("LUCID_STAGELOOPFILTER", t.stageLoopFilter); f("LUCID_STAGEOKLAB", t.stageOklab);
    f("LUCID_STAGEDEBAND", t.stageDeband); f("LUCID_STAGESITING", t.stageSiting);
    return t;
}

DetailSettings makeDetailSettings(const Tuning &t, int radius, float frame) {
    DetailSettings d;
    d.sharpness = t.sharpness;
    d.fine = t.fine;
    d.micro = t.micro;
    d.lobeScale = t.lobeScale;
    d.mid = t.mid;
    d.flatThreshold = 0.004f;
    d.edgeThreshold = 0.030f;
    d.deblock = t.deblock;
    d.sourceDeblock = t.sourceDeblock;
    d.sourceDeblockRadius = 1.6f;
    d.presharpen = t.presharpen;
    d.adaptive = t.adaptive;
    d.temporal = t.temporal;
    d.motionLow = 0.02f;
    d.motionHigh = 0.08f;
    d.radius = radius < 1 ? 1 : radius;
    d.blackPoint = t.blackPoint;
    d.whitePoint = t.whitePoint;
    d.contrast = t.contrast;
    d.saturation = t.saturation;
    d.stageLoopFilter = t.stageLoopFilter > 0.5f;
    d.stageCdef = t.stageCdef > 0.5f;
    d.stageDeband = t.stageDeband > 0.5f;
    d.stageMotion = t.stageMotion > 0.5f;
    d.stageTaa = t.stageTaa > 0.5f;
    d.stageOklab = t.stageOklab > 0.5f;
    d.loopFilterQuant = t.loopFilterQuant;
    d.cdefPrimary = t.cdefPrimary;
    d.cdefSecondary = t.cdefSecondary;
    d.debandThreshold = t.debandThreshold;
    d.debandGuard = t.debandGuard;
    d.grain = t.grain;
    d.grainPhase = t.grainPhase;
    d.taaGamma = t.taaGamma;
    d.taaFeedback = t.taaFeedback;
    d.skinProtect = t.skinProtect;
    d.frame = frame;
    return d;
}

namespace {
std::string settingsPath() { return configDir() + "/settings.json"; }
}

PersistedSettings loadPersistedSettings() {
    PersistedSettings s;
    if (ephemeralMode()) return s;
    std::ifstream in(settingsPath());
    if (!in) return s;
    std::stringstream ss; ss << in.rdbuf();
    auto j = parseJson(ss.str());
    if (!j || !j->isObject()) return s;
    if (auto v = j->find("strength")) if (auto str = v->asString()) s.strength = strengthFromName(*str, s.strength);
    if (auto v = j->find("enabled")) if (auto b = v->asBool()) s.enabled = *b;
    if (auto v = j->find("latencySeconds")) if (auto n = v->asNumber()) s.latencySeconds = *n;
    return s;
}

void savePersistedSettings(const PersistedSettings &s) {
    if (ephemeralMode()) return;
    Json j = Json::makeObject();
    const char *name = "standard";
    switch (s.strength) {
        case Strength::Off: name = "off"; break;
        case Strength::Subtle: name = "subtle"; break;
        case Strength::Standard: name = "standard"; break;
        case Strength::Strong: name = "strong"; break;
    }
    j.set("strength", Json::makeString(name));
    j.set("enabled", Json::makeBool(s.enabled));
    j.set("latencySeconds", Json::makeNumber(s.latencySeconds));
    ensureDirectory(configDir());
    std::ofstream out(settingsPath(), std::ios::trunc);
    if (out) out << stringifyJson(j) << "\n";
}

}  // namespace lucid
