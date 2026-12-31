// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/ScaleAppearance.h"
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <nlohmann/json_fwd.hpp>

namespace cw {
std::pair<float,float> keyboardLayerWidthRange(KeyPattern pattern,KeyFace face);
nlohmann::json keyboardOriginData(const KeyboardOrigin &);
KeyboardOrigin parseKeyboardOrigin(const nlohmann::json &);
nlohmann::json keyboardLayoutData(const KeyboardLayout &);
KeyboardLayout parseKeyboardLayoutData(const nlohmann::json &);
// Explicitly saved keyboard presets can carry a pattern's tonic. The
// application preference file remains independent of the active project.
void writeKeyboardLayout(const std::filesystem::path &,const KeyboardLayout &,const Pattern *source=nullptr);
KeyboardLayout readKeyboardLayout(const std::filesystem::path &,Pattern *target=nullptr);

// Default staff only. Explicit warts and Ups and Downs retain the fifth chain.
enum class KeyboardStaff { FifthChain, WholeTone, QuarterToneSubset, Mosh, Smitonic, Archaeotonic, Melodic };
KeyboardStaff defaultKeyboardStaff(int edo);
std::string_view defaultKeyboardWart(int edo);

struct PitchRowDescriptor {
    int index=0,degree=0,period=0,layer=-1,groupShade=-1;
    double frequency=0.,cents=0.,lower=0.,upper=0.;
    FrameworkPitchLabel spelling;
    std::vector<std::string> aliases;
    std::string name;
    KeyFace face=KeyFace::White;
    float width=1.f;
    struct GreyShoulder {float width;std::optional<std::uint32_t> color;};
    std::optional<GreyShoulder> greyShoulder;
    std::optional<std::uint32_t> background,faceColor;
    float brightness=.5f;
    bool groupBoundary=false,periodBoundary=false,markedDegree=false;
};
// Notation backends only spell pitches. Key layout, hit testing and note storage
// remain independent. A caller can supply another backend for its tuning.
class RowNotationEngine {
public:
    virtual ~RowNotationEngine()=default;
    virtual void spell(PitchRowDescriptor &,bool includeAliases) const=0;
    virtual int sharpSteps() const {return 0;}
};
class KeyboardRows {
public:
    KeyboardRows(const Document &,const PatternPitchGrid &,const ScaleAppearance &,const KeyboardLayout &,
                 PitchNotation,bool flats,std::optional<int> tonic={},const PatternPitchGrid *marked=nullptr,
                 std::unique_ptr<RowNotationEngine> backend={},int referenceEdo=0);
    bool matches(const PatternPitchGrid &,const ScaleAppearance &,const KeyboardLayout &,double,PitchNotation,bool,std::optional<int>,
                 const PatternPitchGrid *marked=nullptr,int referenceEdo=0) const;
    const PitchRowDescriptor &row(int index);
    const PitchRowDescriptor &at(double hz) {return row(grid.rowIndex(hz));}
    std::string label(double hz);
    PitchNotation resolved() const {return resolved_;}
    // Row coordinates skip disabled pitches. Notation and keyboard layouts
    // always use the original, complete period.
    int count() const {return grid.rowCount(size_);}
    int tuningSize() const {return size_;}
    void setMarkerMask(const Document &,const Marker *);
    int visibleIndex(int index) const;
    int compatibleReferenceEdo() const;
    int activeReferenceEdo() const {return activeReferenceEdo_;}
    int automaticKeyboardEdo() const {
        return names_.mapped()?0:octaveEdo_;
    }
    bool hasSpellingChoice() const;
    std::optional<FifthChain> fifthChain() const {return fifthChain_;}
    int sharpSteps() const;
    const char *warning() const {return warning_;}
    const char *layoutWarning() const {return layoutWarning_;}
    TuningSnapGrid grid;
private:
    PatternPitchGrid pitch_;
    std::optional<TuningSnapGrid> fullGrid_;
    std::vector<int> disabledDegrees_;
    ScaleAppearance appearance_;
    AppearancePitchGrid names_;
    std::optional<PatternPitchGrid> markedPitch_;
    std::optional<AppearancePitchGrid> markedNames_;
    KeyboardLayout layout_;
    PitchNotation request_,resolved_;
    double reference_;
    bool flats_;
    std::optional<int> tonic_;
    int size_,octaveEdo_=0,referenceEdo_,activeReferenceEdo_=0;
    std::optional<FifthChain> fifthChain_;
    std::unique_ptr<RowNotationEngine> backend_,ratioBackend_,arrowBackend_;
    const char *warning_=nullptr,*layoutWarning_=nullptr;
    struct KeyGroup {KeyFace face;int shade;float widthFactor;};
    std::vector<KeyFace> naturalFaces_;
    std::vector<int> degreeGroups_;
    std::vector<KeyGroup> groups_;
    std::vector<float> layeredProgress_;
    std::unordered_map<int,PitchRowDescriptor> rows_;
    PitchRowDescriptor makeRow(int index) const;
};
}
