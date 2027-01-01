// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/ScaleAppearance.h"
#include "core/KeyboardRows.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <cstdio>

namespace cw {
namespace {
constexpr double matchTolerance=.001; // Cent tables exported by Scala programs may be rounded.
constexpr double blackKeyShadeStep=.24;
int wrap(int n,int p){return (n%p+p)%p;}
// Preserve an explicit equave. The Scala rounding allowance only applies to interior degrees.
bool octavePeriod(const TuningScale &scale,const AppearancePitchGrid &layout) {
    if(layout.mapped())return false;
    if(scale.mode=="edo")return scale.equalPeriod.empty();
    return std::abs(layout.positions().back()-1200.)<1e-7;
}
// The 5|3 Lambda mode and EDT examples are tabulated at
// https://en.xen.wiki/w/Lambda_ups_and_downs_notation .
constexpr std::string_view lambdaLetters="CDEFGHJAB";
struct LambdaName {char nominal;int accidental,arrow,period;};
std::vector<LambdaName> lambdaNames(int index,int size,int large,int small,bool flats) {
    constexpr int largeStep[]{1,0,0,1,0,1,0,1,0};
    const int degree=wrap(index,size),cycle=(index-degree)/size;
    int natural=0;
    std::vector<LambdaName> result;
    for(int i=0;i<9;++i) {
        for(int carry=-1;carry<=1;++carry) {
            int delta=degree-natural-carry*size;
            if(delta==0)result.push_back({lambdaLetters[i],0,0,cycle+carry});
            else if(large!=small && std::abs(delta)==large-small)
                result.push_back({lambdaLetters[i],delta>0?1:-1,0,cycle+carry});
            else if(std::abs(delta)==1)
                result.push_back({lambdaLetters[i],0,delta,cycle+carry});
        }
        natural+=largeStep[i]?large:small;
    }
    std::stable_sort(result.begin(),result.end(),[&](auto a,auto b){
        const auto rank=[&](auto n){return std::pair{std::abs(n.accidental)+std::abs(n.arrow),
                                                      flats?n.accidental+n.arrow:-n.accidental-n.arrow};};
        return rank(a)<rank(b);
    });
    return result;
}
std::string lambdaText(LambdaName n) {
    std::string s=n.arrow>0?"^":n.arrow<0?"v":"";
    s+=n.nominal;
    if(n.accidental)s+=n.accidental>0?"♯":"♭";
    return s+"@"+std::to_string(n.period);
}
void addUnique(std::vector<std::string> &names,std::string text) {
    if(std::ranges::find(names,text)==names.end())names.push_back(std::move(text));
}
std::string degreeName(int degree,int period) {return std::to_string(degree)+"@"+std::to_string(period);}

bool usesArrowLayer(const FrameworkPitchLabel &spelling,int edo,bool flats) {
    // Keep the original layered keyboard anchors (one preferred accidental),
    // even when a different or repeated accidental replaces arrows in the label.
    return spelling.arrows!=0 ||
           (edo && spelling.alteration && spelling.alteration!=(flats?-1:1));
}

class FrameworkRowEngine final : public RowNotationEngine {
    FrameworkNotation primary_;
    std::optional<FrameworkNotation> alternate_;
    int alternateOffset_=0;
    int referenceEdo_,stride_;
    bool limited_=false;
    double referenceRoot_;
public:
    FrameworkRowEngine(const TuningScale &scale,int edo,double reference,bool flats,std::optional<int> tonic,
                       std::string_view wart={},int referenceEdo=0,int stride=1,std::optional<FifthRange> bases={})
        : primary_(scale,edo,reference,flats,tonic,wart),referenceEdo_(referenceEdo),stride_(stride),
          referenceRoot_(reference*std::exp2(scale.rootCents/1200.)) {
        if(edo) {
            // Changing preference must not reinterpret the tonic (C# and Db
            // can be different steps). Anchor both spellings to the same C.
            const auto root=primary_.edoSpelling(0,"C");
            alternate_.emplace(scale,edo,reference,!flats,12*(root.octave+1),wart);
            alternateOffset_=root.micro;
            if(bases) {
                primary_.setArrowBases(*bases);
                alternate_->setArrowBases(*bases);
                limited_=true;
            }
        }
    }
    int sharpSteps() const override {return primary_.sharpSteps();}
    void spell(PitchRowDescriptor &row,bool includeAliases) const override {
        const double spellingHz=referenceEdo_?referenceRoot_*std::exp2(double(row.index)/referenceEdo_):row.frequency;
        row.spelling=primary_.label(spellingHz);
        row.spelling.frequency=row.frequency;
        if(referenceEdo_)row.spelling.offsetCents=hzToCents(row.frequency,spellingHz);
        if(!includeAliases || !alternate_)return;
        // In the 24-EDO spelling of 8-EDO every key covers three staff steps.
        const int step=row.index*stride_;
        addUnique(row.aliases,row.spelling.name);
        addUnique(row.aliases,alternate_->edoStepName(step+alternateOffset_));
        if(limited_)return; // Both labels must come from the selected chains.
        std::string oppositeArrow;
        for(char letter:std::string_view("CDEFGAB"))for(auto accidental:{"","#","b"}) {
            const auto base=std::string(1,letter)+accidental;
            const auto s=primary_.edoSpelling(step,base);
            if(s.alteration && !sharpSteps())continue;
            if(!s.micro) {
                addUnique(row.aliases,primary_.edoStepName(step,base));
                if(!s.alteration)row.spelling.natural=true;
            } else if(row.aliases.size()==1 && s.micro==-row.spelling.arrows) {
                // A midpoint may be several arrows away. Keep the first natural
                // when two letters coincide, as in the primary spelling table.
                if(oppositeArrow.empty() ||
                   (oppositeArrow.size()>1 && (!s.alteration || letter!=row.spelling.nominal)))
                    oppositeArrow=base;
            }
        }
        if(row.aliases.size()==1 && !oppositeArrow.empty())
            addUnique(row.aliases,primary_.edoStepName(step,oppositeArrow));
        // If both preferences give the same one-step accidental, keep its
        // arrow equivalent as the second spelling (F# / F^, Gb / Gv).
        if(std::abs(sharpSteps())==1 && row.aliases.size()==1 && std::abs(row.spelling.alteration)==1)
            addUnique(row.aliases,primary_.edoStepName(step,std::string(1,row.spelling.nominal)));
    }
};

// Natural positions from C through the next C (B sharp / C flat may cross
// the octave). Xen Wiki: 6edo, 10edo, 11edo, 13edo and the melodic columns
// of 9edo, 16edo, 18edo and 23edo.
class StaffRowEngine final : public RowNotationEngine {
    static constexpr std::string_view letters="CDEFGABC";
    using Staff=std::array<int,8>;
    static constexpr Staff piano{0,2,4,5,7,9,11,12};
    static Staff positions(KeyboardStaff staff,int edo,int fifth) {
        switch(staff) {
        case KeyboardStaff::WholeTone:return piano;
        case KeyboardStaff::Mosh:return {0,2,3,5,6,7,9,10};
        case KeyboardStaff::Smitonic:return {0,2,4,5,7,8,10,11};
        case KeyboardStaff::Archaeotonic:return {0,2,4,6,8,9,11,13};
        case KeyboardStaff::Melodic: {
            // Antidiatonic naturals retain the fifth. Only the accidentals
            // reverse direction compared with harmonic notation.
            const int second=2*fifth-edo;
            return {0,second,2*second,edo-fifth,fifth,fifth+second,fifth+2*second,edo};
        }
        default:throw std::logic_error("Expected a staff keyboard");
        }
    }
    Staff naturals_;
    int stride_,sharp_,tonicStep_,tonicOctave_;
    bool flats_;
public:
    StaffRowEngine(KeyboardStaff staff,const WartVal &val,int tonicMidi,bool flats)
        :naturals_(positions(staff,val.divisions,val.fifth())),stride_(staff==KeyboardStaff::WholeTone?2:1),
         sharp_(staff==KeyboardStaff::Melodic?-int(val.sharpness()):1),flats_(flats) {
        const int key=wrap(tonicMidi,12);
        const auto letter=letters.find(pitchClassName(key,flats)[0]);
        tonicStep_=naturals_[letter]+(key-piano[letter])*sharp_;
        tonicOctave_=(tonicMidi-key)/12-1;
    }
    int sharpSteps() const override {return sharp_;} // In staff steps for subsets.
    void spell(PitchRowDescriptor &row,bool includeAliases) const override {
        const auto absolute=std::int64_t(row.index)*stride_+tonicStep_;
        const int period=naturals_.back();
        const int step=wrap(int(absolute%period),period);
        const int octave=tonicOctave_+int((absolute-step)/period);
        const auto upper=std::ranges::lower_bound(naturals_,step);
        const auto i=std::size_t(upper-naturals_.begin());
        const auto spelling=[&](std::size_t index) {
            const int delta=step-naturals_[index];
            const int accidental=delta/sharp_,arrow=delta%sharp_;
            const int writtenOctave=octave+int(index==7);
            std::string name(1,letters[index]);
            if(accidental)name+=accidental==2?"x":accidental==-2?"♭♭":accidental>0?"♯":"♭";
            if(arrow)name+=arrow>0?"^":"v";
            name+=std::to_string(writtenOctave);
            return FrameworkPitchLabel{std::move(name),{},letters[index],writtenOctave,
                                       accidental,arrow,delta==0,row.frequency,0.};
        };
        const int down=*upper-step;
        const int up=down?step-naturals_[i-1]:0;
        const bool preferUpper=down<up || (down==up && flats_);
        row.spelling=spelling(!down || preferUpper?i:i-1);
        if(includeAliases) {
            row.aliases.push_back(row.spelling.name);
            if(down && up==down)row.aliases.push_back(spelling(preferUpper?i-1:i).name);
        }
    }
};

class LambdaRowEngine final : public RowNotationEngine {
    int size_,large_,small_;
    bool flats_;
public:
    LambdaRowEngine(int size,bool flats) :size_(size),large_(size==9?1:2),small_(size==18?2:1),flats_(flats) {}
    int sharpSteps() const override {return large_-small_;}
    void spell(PitchRowDescriptor &row,bool includeAliases) const override {
        const auto choices=lambdaNames(row.index,size_,large_,small_,flats_);
        const auto n=choices.front();
        row.spelling={lambdaText(n),{},n.nominal,n.period,n.accidental,n.arrow,!n.accidental && !n.arrow,row.frequency,0.};
        if(includeAliases)for(auto choice:choices) {
            if(row.spelling.natural && (choice.accidental || choice.arrow))continue;
            addUnique(row.aliases,lambdaText(choice));
        }
    }
};
}

KeyboardStaff defaultKeyboardStaff(int edo) {
    switch(edo) {
    case 6:return KeyboardStaff::WholeTone;
    case 8:return KeyboardStaff::QuarterToneSubset;
    case 9:case 16:case 18:case 23:return KeyboardStaff::Melodic;
    case 10:return KeyboardStaff::Mosh;
    case 11:return KeyboardStaff::Smitonic;
    case 13:return KeyboardStaff::Archaeotonic;
    default:return KeyboardStaff::FifthChain;
    }
}

std::string_view defaultKeyboardWart(int edo) {
    return edo==13?"13b":edo==18?"18b":"";
}

std::pair<float,float> keyboardLayerWidthRange(KeyPattern pattern,KeyFace face) {
    if(pattern!=KeyPattern::Layered)return {.1f,1.f};
    // Non-overlapping ranges keep the three key lengths distinguishable
    // even when a loaded preset gives them similar or reversed widths.
    constexpr std::pair<float,float> widths[]{{.88f,1.f},{.62f,.77f},{.1f,.51f}};
    return widths[int(face)];
}

KeyboardRows::KeyboardRows(const Document &doc,const PatternPitchGrid &pitch,const ScaleAppearance &appearance,
        const KeyboardLayout &layout,PitchNotation request,bool flats,std::optional<int> tonic,const PatternPitchGrid *marked,
        std::unique_ptr<RowNotationEngine> backend,int referenceEdo)
    :grid(doc,&pitch),pitch_(pitch),appearance_(appearance),names_(pitch,doc.referenceHz),layout_(layout),
     request_(request),resolved_(request),reference_(doc.referenceHz),flats_(layout.preferFlats.value_or(flats)),tonic_(tonic),size_(grid.rowCount(pitch.edo)),referenceEdo_(referenceEdo) {
    flats=flats_;
    if(layout.pattern==KeyPattern::WhiteDegrees) {
        resolved_=request=PitchNotation::Degree;
        referenceEdo=0;
    }
    const auto division=divisionKind(pitch.scale,names_.positions());
    const bool uniformOctave=division==DivisionKind::Octave;
    if(referenceEdo && referenceEdo==compatibleReferenceEdo())activeReferenceEdo_=referenceEdo_;
    octaveEdo_=activeReferenceEdo_?activeReferenceEdo_:uniformOctave?size_:0;
    auto wart=std::string(defaultKeyboardWart(size_));
    if(!appearance.wart.empty() || !appearance.wartBasis.empty())try {
        wart=keyboardWart(octaveEdo_,appearance);
    } catch(const std::invalid_argument &) {wart=appearance.wart;}
    // The spelling tables stop at 72 EDO. Larger equal divisions still have native rows.
    const auto val=automaticKeyboardEdo() && octaveEdo_<=72
        ?edoNotationVal(octaveEdo_,wart):std::nullopt;
    const bool kud=octaveEdo_>=5 && val.has_value();
    const bool lambda=(size_==9 || size_==13 || size_==18) && division==DivisionKind::Tritave;
    if(request==PitchNotation::Automatic || request==PitchNotation::TwelveTone) {
        const bool equalSteps=automaticKeyboardEdo() || division!=DivisionKind::Unequal;
        resolved_=kud?PitchNotation::Kud:lambda?PitchNotation::Lambda:
                  equalSteps?PitchNotation::Degree:PitchNotation::Reference;
    }
    if(resolved_==PitchNotation::Kud && !kud)warning_="Ups and Downs Notation is unavailable for this tuning.";
    if(resolved_==PitchNotation::Lambda && !lambda)warning_="Lambda Ups and Downs Notation is unavailable for this tuning.";
    if(resolved_==PitchNotation::Color && !supportsRatioNotation(pitch.scale))warning_="Color Notation is unavailable for this tuning.";
    if(warning_)resolved_=PitchNotation::Degree;
    if(marked){markedPitch_=*marked;markedNames_.emplace(*marked,reference_);}
    // Keep explicit Ups and Downs, wart mappings and named framework presets intact.
    const auto staff=val && !layout.fifthChain && request!=PitchNotation::Kud && hasSpellingChoice()
                     ?defaultKeyboardStaff(octaveEdo_):KeyboardStaff::FifthChain;
    if(backend)backend_=std::move(backend);
    else if(staff==KeyboardStaff::QuarterToneSubset)
        backend_=std::make_unique<FrameworkRowEngine>(pitch.scale,24,reference_,flats,tonic,"",0,3);
    else if(staff!=KeyboardStaff::FifthChain)backend_=std::make_unique<StaffRowEngine>(staff,*val,
        tonic.value_or(int(std::lround(69.+pitch.scale.rootCents/100.))),flats);
    else if(val)backend_=std::make_unique<FrameworkRowEngine>(pitch.scale,size_,reference_,flats,tonic,wart,activeReferenceEdo_);
    else if(lambda)backend_=std::make_unique<LambdaRowEngine>(size_,flats);
    else if(resolved_==PitchNotation::Color || ((appearance.frameworkDegrees || appearance.frameworkNotes || appearance.frameworkBackground) && supportsRatioNotation(pitch.scale)))
        backend_=std::make_unique<FrameworkRowEngine>(pitch.scale,0,reference_,flats,tonic);
    if(activeReferenceEdo_ && supportsRatioNotation(pitch.scale) &&
       (resolved_==PitchNotation::Color || (appearance.frameworkBackground && appearance.backgroundEnabled)))
        ratioBackend_=std::make_unique<FrameworkRowEngine>(pitch.scale,0,reference_,flats,tonic);
    if(val && octaveEdo_>=8 && resolved_==PitchNotation::Kud && staff==KeyboardStaff::FifthChain)
        fifthChain_=FifthChain{octaveEdo_,val->fifth()};
    if(layout.arrowBases && fifthChain_)
        arrowBackend_=std::make_unique<FrameworkRowEngine>(pitch.scale,size_,reference_,flats,tonic,wart,
                                                           activeReferenceEdo_,1,layout.arrowBases);
    // Diatonic and chromatic semitone sizes in EDO steps.
    // https://en.xen.wiki/w/Diatonic_range
    const int white=val?3*octaveEdo_-5*val->fifth():-1;
    const int black=val?int(val->sharpness()):-1;
    const bool stackedNatural=layout.pattern==KeyPattern::Natural && octaveEdo_>=36 && white>0 && black>0;
    const bool naturalGroups=stackedNatural || (layout.pattern==KeyPattern::Natural && val &&
        ((octaveEdo_==17 && val->fifth()==10) || (octaveEdo_==24 && val->fifth()==14) ||
         (octaveEdo_==29 && val->fifth()==17)));
    const bool natural31=layout.pattern==KeyPattern::Natural && octaveEdo_==31 && val && val->fifth()==18;
    int groupStart=0;
    if(naturalGroups || natural31) {
        if(natural31)naturalFaces_.resize(size_,KeyFace::Black);
        for(int degree=0;degree<size_;++degree) {
            PitchRowDescriptor row;
            row.index=degree;
            row.frequency=grid.rowFrequency(degree);
            backend_->spell(row,false);
            if(!row.spelling.natural)continue;
            if(natural31) {
                // Half-sharps and half-flats sit one step from a natural.
                naturalFaces_[wrap(degree-1,size_)]=KeyFace::Grey;
                naturalFaces_[degree]=KeyFace::White;
                naturalFaces_[wrap(degree+1,size_)]=KeyFace::Grey;
            } else if(row.spelling.nominal=='C') {
                groupStart=degree;
                break;
            }
        }
    }
    if(naturalGroups || layout.pattern==KeyPattern::Groups || layout.pattern==KeyPattern::Layered) {
        if(layout.pattern==KeyPattern::Groups && octaveEdo_>72) {
            layoutWarning_="Five- and seven-note groups support up to 72 EDO. Using natural keys.";
        } else if(white<0 || black<0) {
            if(layout.pattern==KeyPattern::Groups)
                layoutWarning_="This tuning's fifth does not support five- and seven-note groups. Using natural keys.";
        } else {
            const auto addGroups=[&](int count,KeyFace face) {
                const auto span=std::max(1,count-1);
                const bool isWhite=face==KeyFace::White;
                double shadeStep=.05;
                if(octaveEdo_==24)shadeStep=isWhite?.14:blackKeyShadeStep;
                else if(octaveEdo_==29)shadeStep=isWhite?.14:.16;
                else if(stackedNatural)shadeStep=isWhite || octaveEdo_==36?.10:.13;
                else if(octaveEdo_==17 && !isWhite)shadeStep=blackKeyShadeStep;
                else if(octaveEdo_==36 && layout.pattern==KeyPattern::Layered)shadeStep=.10;
                const auto fade=std::min(shadeStep,.49/span);
                for(int i=0;i<count;++i) {
                    const int shade=int(std::lround(255.*fade*i));
                    const float width=isWhite?1.f:count==1?.85f:std::lerp(1.f,.85f,float(i)/span);
                    groups_.push_back({face,isWhite?255-shade:shade,width});
                }
            };
            groups_.reserve(white+black);
            addGroups(white,KeyFace::White);
            addGroups(black,KeyFace::Black);

            // C-D-E-F-G-A-B. Whole-tone gaps contain one white block and
            // one black block; the two semitone gaps have only a white block.
            constexpr bool wholeAfter[]{true,true,false,true,true,true,false};
            // For exact 12-EDO supersets, keep the neutral shade on the
            // semitone and assign nearby layers in +1, -1, +2, -2 order.
            const int center=white==black?(white-1)/2:0;
            degreeGroups_.resize(size_);
            int degree=groupStart-center;
            const auto addBlock=[&](int count,int firstGroup) {
                for(int i=0;i<count;++i) {
                    const int step=i-center;
                    const int layer=white!=black?i:step>0?2*step-1:-2*step;
                    degreeGroups_[wrap(degree++,size_)]=firstGroup+layer;
                }
            };
            for(bool whole:wholeAfter) {
                addBlock(white,0);
                if(whole)addBlock(black,white);
            }
        }
    }
    if(layout.pattern==KeyPattern::Custom && int(layout.keys.size())!=size_)
        layoutWarning_="Custom key count differs from this tuning. Using natural keys.";
    if(layout.pattern==KeyPattern::Layered && octaveEdo_!=12 && backend_ && (kud || lambda)) {
        struct Anchor {int index;float depth;};
        std::vector<Anchor> anchors;
        for(int index=0;index<size_;++index) {
            PitchRowDescriptor row;
            row.index=index;
            row.frequency=grid.rowFrequency(index);
            backend_->spell(row,true);
            if(row.spelling.natural)anchors.push_back({index,1.f});
            else if(row.spelling.alteration && !usesArrowLayer(row.spelling,octaveEdo_,flats_))
                anchors.push_back({index,0.f});
        }
        if(!anchors.empty()) {
            anchors.insert(anchors.begin(),{anchors.back().index-size_,anchors.back().depth});
            anchors.push_back({anchors[1].index+size_,anchors[1].depth});
            layeredProgress_.resize(size_);
            auto right=std::next(anchors.begin());
            for(int degree=0;degree<size_;++degree) {
                while(right->index<=degree)++right;
                const auto left=std::prev(right);
                const float fraction=float(degree-left->index)/float(right->index-left->index);
                layeredProgress_[degree]=left->depth==1.f && right->depth==1.f
                    ?std::abs(1.f-2.f*fraction):std::lerp(left->depth,right->depth,fraction);
            }
        }
    }
}
bool KeyboardRows::matches(const PatternPitchGrid &p,const ScaleAppearance &a,const KeyboardLayout &layout,double ref,PitchNotation mode,
                           bool flats,std::optional<int> tonic,const PatternPitchGrid *marked,int referenceEdo) const {
    return referenceEdo_==referenceEdo && reference_==ref && request_==mode && flats_==layout.preferFlats.value_or(flats) &&
           tonic_==tonic && pitch_==p && appearance_==a && layout_==layout &&
           (marked?markedPitch_ && *markedPitch_==*marked:!markedPitch_);
}
void KeyboardRows::setMarkerMask(const Document &doc,const Marker *marker) {
    if(!marker || marker->disabledDegrees.empty()) {
        if(!fullGrid_)return;
        grid=std::move(*fullGrid_);
        fullGrid_.reset();
        disabledDegrees_.clear();
    } else {
        if(disabledDegrees_==marker->disabledDegrees)return;
        const auto visible=marker->rollGrid();
        TuningSnapGrid filtered(doc,&visible);
        if(!fullGrid_)fullGrid_.emplace(std::move(grid));
        grid=std::move(filtered);
        disabledDegrees_=marker->disabledDegrees;
    }
    rows_.clear();
}
int KeyboardRows::visibleIndex(int index) const {
    return fullGrid_?grid.rowIndex(fullGrid_->rowFrequency(index)):index;
}
int KeyboardRows::compatibleReferenceEdo() const {
    return size_>=5 && size_<=72 && octavePeriod(pitch_.scale,names_)?size_:0;
}

bool KeyboardRows::hasSpellingChoice() const {
    return !activeReferenceEdo_ && appearance_.wart.empty() && appearance_.wartBasis.empty() && !appearance_.frameworkNotes && !appearance_.frameworkDegrees &&
           defaultKeyboardStaff(automaticKeyboardEdo())!=KeyboardStaff::FifthChain;
}
int KeyboardRows::sharpSteps() const {
    return backend_?backend_->sharpSteps():0;
}
PitchRowDescriptor KeyboardRows::makeRow(int visibleIndex) const {
    PitchRowDescriptor r;
    const auto &source=fullGrid_?*fullGrid_:grid;
    const int index=fullGrid_?source.rowIndex(grid.rowFrequency(visibleIndex)):visibleIndex;
    r.index=index;r.degree=pitch_.scale.periodic()?wrap(index,size_):index;r.period=(index-r.degree)/size_;
    r.frequency=source.rowFrequency(index);r.cents=hzToCents(r.frequency,reference_);
    std::tie(r.lower,r.upper)=grid.rowBounds(r.frequency);
    r.periodBoundary=pitch_.scale.periodic() && r.degree==0;
    const auto ref=describePitch(r.frequency,reference_,flats_);
    if(backend_)backend_->spell(r,resolved_==PitchNotation::Kud || resolved_==PitchNotation::Lambda);
    else {
        r.spelling.period=r.period;r.spelling.frequency=r.frequency;
        r.spelling.natural=true; // Unnamed scales provide no accidental layer.
    }
    // Non-octave scales keep their spelling, but have no piano black-key pattern.
    const bool whitePeriod=layout_.pattern==KeyPattern::Natural && !names_.mapped() &&
                           !octavePeriod(pitch_.scale,names_);
    const bool natural=whitePeriod || r.spelling.natural;
    const bool arrowLayer=usesArrowLayer(r.spelling,octaveEdo_,flats_);
    // Respelling must not change physical key faces or the tuning grid.
    if(arrowBackend_) {
        auto conventional=std::move(r.aliases);
        r.aliases.clear();
        arrowBackend_->spell(r,true);
        // Dual labels keep the conventional enharmonic reading as a second
        // reference. It must never displace the user's primary chain.
        if(layout_.bothNames && !fifthChain_->singleStep() && r.aliases.size()==1 && conventional.size()>1)
            for(const auto &alias:conventional)if(alias!=r.spelling.name) {
                addUnique(r.aliases,alias);
                break;
            }
    }
    auto ratioColor=r.spelling.rgb;
    if(ratioBackend_) {
        PitchRowDescriptor ratioPitch;
        ratioPitch.frequency=r.frequency;
        ratioBackend_->spell(ratioPitch,false);
        ratioColor=ratioPitch.spelling.rgb;
        if(resolved_==PitchNotation::Color)r.spelling=std::move(ratioPitch.spelling);
    }
    switch(resolved_) {
    case PitchNotation::Kud: case PitchNotation::Lambda: case PitchNotation::Color:r.name=r.spelling.name;break;
    case PitchNotation::Frequency:r.name=ref.frequency;break;
    case PitchNotation::Reference:r.name=ref.name;break;
    default:r.name=pitch_.scale.periodic()?degreeName(r.degree,r.period):ref.name;break;
    }
    if(resolved_==PitchNotation::Kud || resolved_==PitchNotation::Color)
        if(auto named=replacePitchOctaveLabel(appearance_,r.name))r.name=std::move(*named);
    if(layout_.pattern!=KeyPattern::WhiteDegrees && layout_.bothNames && r.aliases.size()>1) {
        for(const auto &s:r.aliases)if(s!=r.spelling.name) {
            const auto named=resolved_==PitchNotation::Kud?replacePitchOctaveLabel(appearance_,s):std::nullopt;
            r.name+=" / "+named.value_or(s);
        }
    }
    // {oct} denotes the physical octave, independently of the degree's repeat index.
    const int octave=int(std::floor(std::round(69.+r.cents/100.)/12.))-1;
    const auto match=(markedNames_?*markedNames_:names_).match(r.frequency);
    if(match && std::abs(match->offset)<=matchTolerance) {
        r.markedDegree=markedNames_.has_value() && appearance_.backgroundEnabled;
        const auto it=appearance_.degrees.find(match->id);
        if(layout_.pattern!=KeyPattern::WhiteDegrees && it!=appearance_.degrees.end() && appearance_.degreesEnabled &&
           (request_==PitchNotation::Automatic || request_==PitchNotation::TwelveTone)) {
            const auto &name=it->second.noteName.empty()?it->second.degreeName:it->second.noteName;
            if(!name.empty())r.name=customScaleNoteName(name,scaleOctaveLabel(appearance_,octave));
        } else if(backend_ && !octaveEdo_ && resolved_==PitchNotation::Reference && !warning_ &&
                  (request_==PitchNotation::Automatic || request_==PitchNotation::TwelveTone) &&
                  (appearance_.frameworkDegrees || appearance_.frameworkNotes) && appearance_.degreesEnabled)
            r.name=replacePitchOctaveLabel(appearance_,r.spelling.name).value_or(r.spelling.name);
        if(it!=appearance_.degrees.end() && appearance_.backgroundEnabled)
            r.background=appearanceColor(it->second.background);
        if(!r.background && appearance_.frameworkBackground && appearance_.backgroundEnabled && backend_)
            r.background=ratioColor;
    }
    const int group=degreeGroups_.empty()?-1:degreeGroups_[r.degree];
    const bool layered=layout_.pattern==KeyPattern::Layered;
    const bool shadeOnly=group>=0 && layout_.pattern==KeyPattern::Natural && octaveEdo_==17;
    const bool layeredWhite=layered && group>=0 && groups_[group].face==KeyFace::White;
    r.face=natural || layeredWhite?KeyFace::White:KeyFace::Black;
    if(!naturalFaces_.empty())r.face=naturalFaces_[r.degree];
    else if(layout_.pattern==KeyPattern::WhiteDegrees) {
        r.face=KeyFace::White;
        if(!pitch_.scale.periodic())r.name=std::to_string(r.degree);
    }
    else if(layout_.pattern==KeyPattern::Uniform){r.face=KeyFace::White;r.background.reset();r.markedDegree=false;}
    else if(layered && r.face!=KeyFace::White)
        r.face=octaveEdo_==12 || arrowLayer?KeyFace::Black:KeyFace::Grey;
    else if(group>=0 && !layered && !shadeOnly) {
        r.layer=group;
        r.groupShade=groups_[group].shade;
        r.face=groups_[group].face;
    }
    const KeyboardKey *custom=nullptr;
    if(layout_.pattern==KeyPattern::Custom && !layoutWarning_) {
        custom=&layout_.keys[r.degree];r.face=custom->face;r.groupBoundary=custom->group;
        r.periodBoundary=r.periodBoundary || custom->period;
        if(!custom->name.empty() && !warning_) {
            r.name=customScaleNoteName(custom->name,scaleOctaveLabel(appearance_,octave));
        }
        if(auto rgb=appearanceColor(custom->background))r.background=rgb;
    }
    const auto &style=layout_.layers[int(r.face)];
    const auto [minWidth,maxWidth]=keyboardLayerWidthRange(layout_.pattern,r.face);
    r.width=custom?custom->width:std::clamp(style.width,minWidth,maxWidth);
    if(r.layer>=0 && r.face==KeyFace::White)r.width=1.f;
    else if(r.layer>=0 && layout_.pattern==KeyPattern::Groups)r.width*=groups_[r.layer].widthFactor;
    r.brightness=style.brightness;r.faceColor=appearanceColor(style.color);
    if(layout_.pattern==KeyPattern::WhiteDegrees){r.width=1.f;r.faceColor.reset();}
    if(layout_.pattern==KeyPattern::Natural && octaveEdo_==19 && sharpSteps()==1 &&
       r.face==KeyFace::Black && !r.faceColor) {
        PitchRowDescriptor previous;
        previous.index=index-1;
        previous.frequency=source.rowFrequency(previous.index);
        backend_->spell(previous,false);
        const auto shade=previous.spelling.natural?0u:std::uint32_t(std::lround(255.*blackKeyShadeStep));
        r.faceColor=shade*0x010101u;
    }
    const bool stackedGroups=layout_.pattern==KeyPattern::Natural && r.layer>=0 && octaveEdo_>=36;
    if((!naturalFaces_.empty() || stackedGroups) && r.face==KeyFace::Black) {
        const auto &greyStyle=layout_.layers[int(KeyFace::Grey)];
        const auto [greyMin,greyMax]=keyboardLayerWidthRange(layout_.pattern,KeyFace::Grey);
        const float greyWidth=std::clamp(greyStyle.width,greyMin,greyMax);
        if(greyWidth>r.width)
            r.greyShoulder=PitchRowDescriptor::GreyShoulder{greyWidth,appearanceColor(greyStyle.color)};
    }
    if(layered && r.face==KeyFace::White)r.width=1.f;
    if(group>=0 && !r.faceColor && ((shadeOnly && r.face==KeyFace::Black) ||
                                  (layered && (r.face!=KeyFace::White || layeredWhite))))
        r.faceColor=std::uint32_t(groups_[group].shade)*0x010101u;
    if(!layeredProgress_.empty() && r.face!=KeyFace::White) {
        const float depth=layeredProgress_[r.degree];
        const auto [greyMin,greyMax]=keyboardLayerWidthRange(KeyPattern::Layered,KeyFace::Grey);
        const auto [blackMin,blackMax]=keyboardLayerWidthRange(KeyPattern::Layered,KeyFace::Black);
        const float shortest=std::clamp(layout_.layers[int(KeyFace::Black)].width,blackMin,blackMax);
        const float longest=std::clamp(layout_.layers[int(KeyFace::Grey)].width,greyMin,greyMax)+.08f;
        r.width=std::lerp(shortest,longest,depth);
        if(!r.faceColor) {
            const auto shade=std::uint32_t(std::lround(std::lerp(203.f,41.f,depth)));
            r.faceColor=shade*0x010101u;
        }
    }
    r.index=visibleIndex;
    return r;
}
const PitchRowDescriptor &KeyboardRows::row(int index) {
    if(auto it=rows_.find(index);it!=rows_.end())return it->second;
    if(rows_.size()>=32768)rows_.clear();
    return rows_.emplace(index,makeRow(index)).first->second;
}
std::string KeyboardRows::label(double hz) {
    if((request_==PitchNotation::Reference && layout_.pattern!=KeyPattern::WhiteDegrees) || resolved_==PitchNotation::Frequency) {
        auto ref=describePitch(hz,reference_,flats_);
        return resolved_==PitchNotation::Frequency?ref.frequency:ref.name;
    }
    const auto &r=at(hz);
    const double offset=hzToCents(hz,r.frequency);
    if(std::abs(offset)<.005)return r.name;
    // Recalculate the absolute offset for a free pitch. Named keys keep their relative offset.
    if(resolved_==PitchNotation::Reference && r.name==describePitch(r.frequency,reference_,flats_).name)
        return describePitch(hz,reference_,flats_).name;
    char suffix[48];std::snprintf(suffix,sizeof(suffix)," %+.2f cent",offset);
    return r.name+suffix;
}

nlohmann::json keyboardOriginData(const KeyboardOrigin &origin) {
    return {{"note",origin.note},{"octave",origin.octave},{"offsetCents",origin.offsetCents}};
}
KeyboardOrigin parseKeyboardOrigin(const nlohmann::json &j) {
    const auto &note=j.at("note"),&octave=j.at("octave"),&offset=j.at("offsetCents");
    if(!note.is_number_integer() || note<0 || note>11 || !octave.is_number_integer() || octave<0 || octave>10 ||
       !offset.is_number() || offset<-100. || offset>100.)
        throw std::invalid_argument("Invalid keyboard fallback tuning");
    return {note.get<int>(),octave.get<int>(),offset.get<double>()};
}
nlohmann::json keyboardLayoutData(const KeyboardLayout &layout) {
    const auto validColor=[](const std::string &s){return s.empty() || appearanceColor(s).has_value();};
    if(!std::ranges::all_of(layout.layers,[&](const auto &l){return validColor(l.color);}) ||
       !std::ranges::all_of(layout.keys,[&](const auto &k){return validColor(k.background) && k.name.size()<=256;}))
        throw std::invalid_argument("Invalid keyboard layout preset.");
    auto layers=nlohmann::json::array(),keys=nlohmann::json::array();
    for(const auto &l:layout.layers)layers.push_back({{"width",l.width},{"brightness",l.brightness},{"color",l.color}});
    for(const auto &k:layout.keys)keys.push_back({{"style",int(k.face)},{"width",k.width},{"name",k.name},
        {"background",k.background},{"group",k.group},{"period",k.period}});
    nlohmann::json data={{"tuning",layout.tuning},{"bothNames",layout.bothNames},{"pattern",int(layout.pattern)},
                         {"layers",std::move(layers)},{"keys",std::move(keys)}};
    if(layout.fifthChain)data["fifthChain"]=true;
    if(layout.preferFlats)data["preferFlats"]=*layout.preferFlats;
    if(layout.arrowBases) {
        if(!layout.arrowBases->valid())throw std::invalid_argument("Invalid keyboard layout preset.");
        data["arrowBases"]={{"origin",layout.arrowBases->origin},{"down",layout.arrowBases->down},{"up",layout.arrowBases->up}};
    }
    return data;
}
KeyboardLayout parseKeyboardLayoutData(const nlohmann::json &j) {
    const auto check=[](bool valid){if(!valid)throw std::invalid_argument("Invalid keyboard layout preset.");};
    KeyboardLayout layout;
    auto ordinal=[&](const auto &v,int max){check(v.is_number_integer() && v>=0 && v<=max);return v.template get<int>();};
    auto fraction=[&](const auto &v,float min){check(v.is_number() && v>=min && v<=1.);return v.template get<float>();};
    auto color=[&](const auto &v){auto s=v.template get<std::string>();check(s.empty() || bool(appearanceColor(s)));return s;};
    layout.pattern=KeyPattern(ordinal(j.at("pattern"),int(KeyPattern::WhiteDegrees)));
    layout.tuning=j.at("tuning").get<bool>();layout.bothNames=j.at("bothNames").get<bool>();
    layout.fifthChain=j.value("fifthChain",false);
    if(j.contains("preferFlats"))layout.preferFlats=j.at("preferFlats").get<bool>();
    if(j.contains("arrowBases")) {
        const auto &range=j.at("arrowBases");
        const auto &origin=range.at("origin");
        check(origin.is_number_integer() && origin>=-FifthRange::maxSteps && origin<=FifthRange::maxSteps);
        layout.arrowBases=FifthRange{origin.get<int>(),ordinal(range.at("down"),FifthRange::maxSteps),
                                     ordinal(range.at("up"),FifthRange::maxSteps)};
    }
    const auto &layers=j.at("layers"),&keys=j.at("keys");
    check(layers.is_array() && layers.size()==3 && keys.is_array() && !keys.empty() && keys.size()<=maxTuningDegrees);
    for(int i=0;i<3;++i)layout.layers[i]={fraction(layers[i].at("width"),.1f),fraction(layers[i].at("brightness"),0.f),color(layers[i].at("color"))};
    layout.keys.clear();
    for(const auto &k:keys) {
        auto name=k.at("name").get<std::string>();check(name.size()<=256 && name.find_first_of("\r\n")==name.npos);
        layout.keys.push_back({KeyFace(ordinal(k.at("style"),2)),fraction(k.at("width"),.1f),name,
             color(k.at("background")),k.at("group").get<bool>(),k.at("period").get<bool>()});
    }
    return layout;
}
void writeKeyboardLayout(const std::filesystem::path &path,const KeyboardLayout &layout,const Pattern *source) {
    auto data=keyboardLayoutData(layout);
    if(source && source->keyboardOrigin && source->keyboardFallback){
        data["keyboardEdo"]=source->keyboardFallback->edo;
        data["keyboardOrigin"]=keyboardOriginData(*source->keyboardOrigin);
    }
    savePresetData({{"format","Centweave preset"},{"version",1},{"target","roll-keyboard"},{"project",data}},path);
}
KeyboardLayout readKeyboardLayout(const std::filesystem::path &path,Pattern *target) {
    const auto preset=loadPresetData(path);
    if(preset.at("target")!="roll-keyboard")throw std::invalid_argument("Invalid keyboard layout preset.");
    const auto &data=preset.at("project");
    auto layout=parseKeyboardLayoutData(data);
    if(data.contains("keyboardOrigin") || data.contains("keyboardEdo")){
        const auto &edo=data.at("keyboardEdo");
        if(!edo.is_number_integer() || edo<1 || edo>maxTuningDegrees)
            throw std::invalid_argument("Invalid keyboard layout preset.");
        const auto origin=parseKeyboardOrigin(data.at("keyboardOrigin"));
        if(target)target->setKeyboardFallback(edo.get<int>(),origin);
    }
    return layout;
}
} // namespace cw
