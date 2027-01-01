// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/Form.h"
#include "ui/FjsControls.h"
#include "ui/NominalControls.h"
#include "ui/PitchSymbols.h"
#include "ui/RollMarkerTimeline.h"
#include "core/PitchLinks.h"
#include "core/PitchLinkSnap.h"
#include "core/RankMapping.h"
#include "core/TuningMonzo.h"
#include <SDL3/SDL_misc.h>
#include <cmath>
#include <cstdio>
#include <span>

namespace cw {
// Convert only the accidental, never the FJS exponents. A caret in an
// exponent is not an Ups and Downs arrow. Storage and IDs stay in ASCII.
static std::string displayFjsLetter(const gui::Font &font,const FjsName &name) {
    auto letter=fjsLetter(name);
    if(!font.hasPitchSymbols() || !name.accidental)return letter;
    const auto count=std::abs(name.accidental);
    const auto sign=name.accidental>0?"♯":"♭";
    std::string run(1,letter.front());
    for(int i=0;i<std::min(count,3);++i)run+=sign;
    if(count<=3)return pitchSymbols(run);
    return pitchSymbols(letter.substr(0,1)+sign)+"×"+std::to_string(count);
}
std::string displayFjsName(const gui::Font &font,const FjsName &name,bool octave) {
    auto text=displayFjsLetter(font,name);
    // Hints and history rows only accept one run of text. The picker and
    // piano roll use notation() to stack both modifiers in the same column.
    const auto append=[&](std::string_view value,bool upper) {
        if(value.find_first_not_of("0123456789")!=value.npos) {
            text+=upper?"^(":"_(";
            text+=value;
            text+=')';
            return;
        }
        constexpr char32_t superscripts[]=U"⁰¹²³⁴⁵⁶⁷⁸⁹";
        for(char c:value)gui::appendUtf8(text,upper?superscripts[c-'0']:0x2080+c-'0');
    };
    append(name.upper,true);
    append(name.lower,false);
    if(octave)text+=" ["+std::to_string(name.octave)+"]";
    return text;
}
int fjsKey(double hz,double reference) {
    return int(std::floor(69.5+12.*std::log2(hz/reference)-1.e-10));
}
FjsName fjsKeyName(int key,bool flats) {
    const char *pc=pitchClassName(key,flats);
    return {int(std::string_view("CDEFGAB").find(pc[0])),pc[1]=='#'?1:pc[1]=='b'?-1:0,
            int(std::floor(key/12.))-1};
}
namespace {
using namespace gui;
bool commonRatios(const LinkSnapSettings &settings) {
    return settings.ratios && !settings.off && !settings.only;
}
FjsName baseOf(const FjsName &name) {
    return {name.letter,name.accidental,name.octave};
}
// Tab follows the written rows in each spelling tab, independently of
// sorting in the combined picker. Never merge names by sounding pitch.
using Modifiers=std::vector<std::pair<std::string,std::string>>;
Modifiers automaticModifiers(const LinkSnapCache &cache,const std::vector<int> &primes) {
    Modifiers result;
    const auto &s=cache.settings;
    if(!s.subgroupEnabled || s.off || s.only) {
        for(int p:primes)result.emplace_back(std::to_string(p),"");
        return result;
    }
    const auto basis=RationalBasis::parse(s.subgroup);
    // FJS splits the 2,3 spelling from the higher-prime correction.
    // Keep the two sides of each correction together (25, 13/11, ...).
    for(auto m:basis->columns) {
        m.erase(2);m.erase(3);
        if(m.empty() || !std::ranges::all_of(m,[&](auto term){return std::ranges::binary_search(primes,term.first);}))continue;
        const auto r=monzoRatio(m);
        if(!r)continue;
        const auto side=[](auto n){return n==1?std::string{}:std::to_string(n);};
        std::pair item{side(r->numerator),side(r->denominator)};
        if(std::ranges::find(result,item)==result.end())result.push_back(item);
    }
    if(s.primeEnabled || s.oddEnabled || s.powersEnabled || s.recentEnabled || !s.custom.empty()) {
        for(int p:primes) {
            const std::pair item{std::to_string(p),std::string{}};
            if(std::ranges::find(result,item)!=result.end())continue;
            if(std::ranges::binary_search(basis->primes,p)) {
                const bool separate=std::ranges::any_of(cache.choices,[&](const LinkCandidate &row){
                    if(!(row.sources & ~unsigned(LinkSubgroup|LinkPreset)))return false;
                    for(auto r:row.interval.factors)if(!(r.numerator%p) || !(r.denominator%p))return true;
                    return false;
                });
                if(!separate)continue;
            }
            result.push_back(item);
        }
    }
    return result;
}
FjsName singleCorrection(FjsName base,const Modifiers &items,int row) {
    if(row>0) {
        const auto &[up,down]=items[(row-1)/2];
        base.upper=row%2?up:down;base.lower=row%2?down:up;
    }
    return base;
}
// Rank the directed edge, not the distance from the origin or the pitch
// produced by the current temperament. A mapped unison can have many names.
auto ratioPriority(const FjsChoice &option,const LinkSnapCache &cache) {
    bool preset=false;
    double height=0.;
    for(const auto &factor:option.edge.factors)height+=tenneyHeight(factor);
    if(option.edge.factors.size()==1) {
        const auto cents=1200.*std::log2(option.edge.factors.front().value());
        auto it=std::ranges::lower_bound(cache.choices,cents-1.e-7,{},&LinkCandidate::cents);
        for(;it!=cache.choices.end() && it->cents<=cents+1.e-7;++it)
            if((it->sources&LinkPreset) && it->interval==option.edge) {preset=true;break;}
    }
    return std::tuple{!option.error.empty(),!preset,height};
}
constexpr int pageRows=7;
// Include the common preset primes (5 through 19) in one comparison even
// with a custom palette. Bound the amount of mapping work for large lists.
constexpr int pagesPerSpelling=3;
constexpr int choicesPerSpelling=pageRows*pagesPerSpelling;
std::span<const FjsChoice> visibleOptions(const FjsDraft &e) {
    const std::span<const FjsChoice> rows(e.options);
    const auto first=std::min(rows.size(),std::size_t(pageRows*e.page));
    return rows.subspan(first,std::min(rows.size()-first,std::size_t(pageRows)));
}
std::optional<FjsName> keyboardChoice(Gui &ui,const FjsDraft &e) {
    const int move=int(ui.key(Key::Down)||ui.key(Key::Right))-int(ui.key(Key::Up)||ui.key(Key::Left));
    if(!move || e.options.empty())return {};
    const auto it=e.selected?std::ranges::find(e.options,*e.selected,&FjsChoice::name):e.options.end();
    const int count=int(e.options.size());
    const int start=e.page*pageRows;
    const int at=it==e.options.end()?(move>0?start-1:std::min(count,start+pageRows)):int(it-e.options.begin());
    for(int i=1;i<=count;++i) {
        const auto &option=e.options[(at+i*move+count)%count];
        if(option.error.empty())return option.name;
    }
    return {};
}
std::string hzText(double hz) {
    char s[64];std::snprintf(s,sizeof s,"%.6f Hz",hz);return s;
}
const Note &lookupNote(const Pattern &p,const std::string &id) {
    const auto it=std::ranges::find(p.notes,id,&Note::id);
    if(it==p.notes.end())throw std::invalid_argument("The FJS note no longer exists.");
    return *it;
}
double pureCents(const PrimeMonzo &m) {
    double result=0.;
    for(auto [p,e]:m)result+=e*std::log2(double(p));
    return result*1200.;
}
double projected(const PrimeMonzo &m,int edo,const IntervalMapping *val) {
    if(val && !val->table() && mappingCoordinates(*val,m))return mapInterval(*val,m).cents;
    if(edo<1)return pureCents(m);
    double steps=0.;
    for(auto [p,e]:m)steps+=e*std::round(edo*std::log2(double(p)));
    return steps*1200./edo;
}
// This is suggestion ordering only. No letter or modifier is deduced from a
// shared Hertz key after an origin or a candidate has been confirmed.
std::vector<FjsName> suggest(double desired,int edo,const IntervalMapping *val,bool flats) {
    struct Match {FjsName name;double distance;};
    std::vector<Match> choices;
    const double period=val?rankScale::mappedOctave(*val):1200.;
    for(int letter=0;letter<7;++letter)for(int accidental=-2;accidental<=2;++accidental) {
        FjsName name{letter,accidental,4};
        const auto pitch=projected(fjsIdentity(name),edo,val);
        name.octave+=int(std::clamp(std::round((desired-pitch)/period),-100004.,99996.));
        choices.push_back({name,std::abs(pitch+period*(name.octave-4)-desired)});
    }
    std::ranges::sort(choices,[&](const auto &a,const auto &b) {
        const auto key=[&](const auto &c) {
            return std::tuple{std::llround(c.distance*1.e6),std::abs(c.name.accidental),
                flats?c.name.accidental:-c.name.accidental,c.name.letter};
        };
        return key(a)<key(b);
    });
    std::vector<FjsName> result;
    for(const auto &choice:choices)
        if(choice.distance<=choices.front().distance+1.e-6)result.push_back(choice.name);
    return result;
}
std::string details(const gui::Font &font,const FjsPitch &p) {
    if(!p.spelling)return {};
    auto text=displayFjsName(font,*p.spelling);
    if(p.other)text+="  /  "+displayFjsName(font,*p.other);
    return text;
}
void notation(Gui &ui,Rect area,const FjsName &name,Rgba color,bool showOctave) {
    if(area.w<2 || area.h<4)return;
    const auto label=displayFjsLetter(ui.font(),name);
    const auto octave=" ["+std::to_string(name.octave)+"]";
    const bool modified=!name.upper.empty() || !name.lower.empty();
    auto &font=ui.font();
    auto &dl=ui.dl();
    const int mainSize=std::clamp(int(area.h)-2,8,ui.theme().fontSize+2);
    const int small=std::clamp(int(area.h*.48f),7,mainSize);
    const bool both=!name.upper.empty() && !name.lower.empty();
    const float line=float(font.lineHeight(small));
    if(modified && area.h<(both?2.f*line:line+4.f)) {
        // On a short note both baselines would hit the same pixel. Keep the
        // direction explicit and never truncate a composite modifier to a
        // different number. The full spelling is also available on hover.
        auto text=displayFjsName(font,name,false);
        if(font.measure(text,small)>area.w) {
            dl.textIn(font,area,"*",color,small,Align::Center);
            return;
        }
        if(showOctave && font.measure(text+octave,small)<=area.w)text+=octave;
        dl.textIn(font,area,text,color,small);
        return;
    }
    const auto left=font.measure(label,mainSize);
    const auto column=modified?std::max(font.measure(name.upper,small),font.measure(name.lower,small))+1:0;
    if(left+column+1>area.w) {
        // A shortened E^5 must not look like an unmodified E.
        dl.textIn(font,area,modified?"*":"...",color,small,Align::Center);
        return;
    }
    dl.textIn(font,area.takeLeft(left+.5f),label,color,mainSize);
    auto rest=area.cutLeft(left+1);
    if(modified) {
        const auto sub=std::min(area.h,line);
        if(!name.upper.empty())dl.textIn(font,rest.takeTop(sub),name.upper,color,small);
        if(!name.lower.empty())dl.textIn(font,rest.takeBottom(sub),name.lower,color,small);
        rest=rest.cutLeft(column);
    }
    if(showOctave && font.measure(octave,small)<=rest.w)dl.textIn(font,rest,octave,color,small);
}
}
namespace {
void isolateGroup(FjsDraft &,const Pattern &);
}
std::string FjsUi::expandedLabel(const PitchLink &link,bool arrows) {
    const auto &interval=link.interval;
    if(interval.factors.size()!=1 || interval.cents!=0. || interval.downAtUnison)
        return nominalLabel(link,arrows,true);
    const auto &ratio=interval.factors.front();
    const LabelKey key{ratio.numerator,ratio.denominator,arrows,
        link.nominal?std::optional{link.nominal->mappedCents}:std::nullopt,
        link.nominal && link.nominal->binding==NominalBinding::Fixed};
    if(auto found=expressions.find(key);found!=expressions.end())return found->second;
    auto text=nominalLabel(link,arrows,true);
    if(expressions.size()<2048)expressions.emplace(key,text);
    return text;
}
std::string FjsUi::originLabel(const Note &note,const PitchLink &edge,const Note &origin,double reference,bool arrows,bool expand) {
    // No guessing from Hz, and no loss of an RTT deviation or competing path.
    if(!index || edge.nominal || edge.interval.factors.empty() ||
       note.pitchLinks.size()!=1)return {};
    auto it=originRatios.find(note.id);
    if(it==originRatios.end()) {
        const auto *pitch=index->find(note.id);
        if(!pitch || !pitch->identity || pitch->alternate || pitch->nominal || pitch->unsupported ||
           pitch->origin==note.id)return {};
        const auto *root=index->find(pitch->origin);
        if(!root || !root->identity)return {};
        const auto delta=combineMonzos(*pitch->identity,*root->identity,true);
        if(!delta)return {};
        const auto ratio=monzoRatio(*delta);
        if(!ratio)return {};
        it=originRatios.emplace(note.id,*ratio).first;
    }
    PitchLink relative;
    relative.interval.factors.push_back(it->second);
    auto label=expand?expandedLabel(relative,arrows):pitchLinkLabel(relative.interval,arrows);
    // Use the same reference for both terms. A moved middle note changes
    // two edge residuals, which cancel again at the next unmoved note.
    const double offset=hzToCents(note.pitch.hz(reference),origin.pitch.hz(reference))-pitchLinkCents(relative.interval);
    if(std::abs(offset)>1.e-7)label+=" "+pitchLinkLabel(PitchLinkInterval{.cents=offset},arrows);
    return label;
}
void AppShell::updateFjsCache(const Pattern &pattern) {
    // Do not destroy an unfinished async future on edit or pattern switch:
    // its destructor would wait on the GUI thread. One worker, latest view
    // only, with publication guarded by the view's lifetime (not its name).
    if(fjsJob_ && fjsJob_->result.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
        auto job=std::move(fjsJob_);
        if(auto owner=job->owner.lock();owner && owner==fjsUi_) {
            try {owner->index=job->result.get();}
            catch(const std::exception &ex) {owner->named=false;status_=L(ex.what());}
        }
    }
    if(!pattern.fjs.enabled) {fjsUi_.reset();return;}
    if(!fjsUi_ || fjsUi_->pattern!=pattern.id || fjsUi_->size!=pattern.notes.size() ||
       fjsUi_->data!=pattern.notes.data())fjsUi_=std::make_shared<FjsUi>(pattern);
    if(!fjsUi_->named || fjsUi_->index)return;
    if(pattern.notes.size()<2048) {
        fjsUi_->index=std::make_shared<FjsIndex>(pattern);
        return;
    }
    if(!fjsJob_) {
        auto job=std::make_shared<FjsJob>();
        job->owner=fjsUi_;
        try {
            job->result=std::async(std::launch::async,[snapshot=fjsSnapshot(pattern)]() -> std::shared_ptr<const FjsIndex> {
                return std::make_shared<FjsIndex>(std::span<const FjsNode>(snapshot));
            });
            fjsJob_=std::move(job);
        } catch(const std::system_error &) {
            fjsUi_->index=std::make_shared<FjsIndex>(pattern);
        }
    }
    if(fjsJob_)g().requestRedraw(.02);
}
void AppShell::applyFjsSettings(Pattern &pattern,const FjsSettings &settings,const FjsDraft *details) {
    if(!settings.enabled)details=nullptr;
    if(!details && pattern.fjs==settings)return;
    // Only this component can change its origin. Leave unrelated notes in place.
    Pattern next;
    if(details) {
        const auto &e=*details;
        if(e.pattern!=pattern.id || e.channel!=document_.channels[channelIndex_].id)
            throw std::invalid_argument("The project changed. Reopen the note.");
        next=e.group;
        setFjsOrigin(next,e.source,e.name);
        validateFjs(next);
        for(std::size_t i=0;i<e.rows.size();++i)
            if(pattern.notes.at(e.rows[i])!=e.group.notes[i])
                throw std::invalid_argument("The project changed. Reopen the note.");
    }
    auto before=document_;
    if(details) {
        for(std::size_t i=0;i<details->rows.size();++i)
            pattern.notes[details->rows[i]].fjsOrigin=next.notes[i].fjsOrigin;
    }
    pattern.fjs=settings;
    fjsQuickPattern_.clear();
    rollPitchLinkGesture_={};
    commitFjsMetadata(std::move(before));
}
void AppShell::drawFjsLabel(const Note &note,Rect rect,Rgba color) {
    static const FjsPitch unknown;
    const auto *pitch=fjsUi_ && fjsUi_->index?fjsUi_->index->find(note.id):&unknown;
    if(!pitch)return;
    auto &ui=g();auto &dl=ui.dl();
    const auto grips=manualLinkMode();
    const bool hover=ui.hoverable(rect);
    auto area=rect.cutRight(grips?13.f:2.f).cutLeft(grips?14.f:3.f);
    dl.pushClip(rect);
    if(note.fjsOrigin && area.w>=11 && rect.h>=9) {
        const auto hit=area.takeLeft(11);
        const float x=std::floor(hit.cx())+.5f,y=std::floor(rect.cy())+.5f,r=std::min(4.f,(rect.h-1.f)*.5f);
        const auto ink=ui.hoverable(hit)?ui.theme().textBright:color;
        dl.triangle({x-r,y},{x,y-r},{x+r,y},ink);
        dl.triangle({x-r,y},{x+r,y},{x,y+r},ink);
        if(ui.hoverable(hit) && !ui.modalOpen() && !ui.popupOpen()) {
            ui.setCursor(Cursor::Hand);
            ui.tooltip(L("Edit FJS origin"));
            if(ui.pressed())beginFjsEdit(document_.patterns[patternIndex_],note.id);
        }
        area=area.cutLeft(13);
    }
    const bool naming=!pitch->spelling && !pitch->unsupported &&
        ((rollPitchLinkGesture_.source==note.id && !ui.alt()) ||
         (fjsDraft_ && fjsDraft_->link && fjsDraft_->source==note.id && fjsDraft_->needOrigin));
    std::optional<FjsName> provisional;
    if(naming) {
        provisional=fjsDraft_?fjsDraft_->name:
            fjsKeyName(fjsKey(note.pitch.hz(document_.referenceHz),document_.referenceHz),flatNames_);
        notation(ui,area,*provisional,color,true);
    } else if(pitch->spelling) {
        if(pitch->other && area.w>10) {
            dl.textIn(ui.font(),area.takeRight(10),pitch->ambiguous()?"?":"+",color,ui.theme().smallFont);
            area=area.cutRight(11);
        }
        notation(ui,area,*pitch->spelling,color,true);
    } else if(area.w>7) {
        const double hz=note.pitch.hz(document_.referenceHz);
        auto text=hzText(hz);
        const auto size=std::clamp(int(rect.h-2),8,ui.theme().smallFont);
        if(ui.font().measure(text,size)>area.w) {
            char compact[32];std::snprintf(compact,sizeof compact,"%.2f Hz",hz);text=compact;
        }
        if(ui.font().measure(text,size)>area.w)text="Hz";
        dl.textIn(ui.font(),area,text,color,size);
    }
    dl.popClip();
    if(hover || selected_==note.id) {
        const auto text=provisional?displayFjsName(ui.font(),*provisional):details(ui.font(),*pitch);
        std::string hint=(text.empty()?"":text+"   ·   ")+hzText(note.pitch.hz(document_.referenceHz));
        if(!provisional && !pitch->spelling)hint+="   ·   "+std::string(L(fjsUi_ && fjsUi_->named && !fjsUi_->index?
            "Preparing FJS spellings...":pitch->unsupported?"Unsupported FJS factor":
            !note.pitchLinks.empty()?"Missing ratio or FJS origin":"Set an FJS origin"));
        if(pitch->other)hint+="   ·   "+std::string(L(pitch->ambiguous()?"Multiple spellings":"Primary spelling first"));
        if(hover) {ui.hint(hint);ui.tooltip(hint);}
        else ui.fallbackHint(hint);
    }
}
void AppShell::beginFjsEdit(Pattern &pattern,std::string id,const Note *target,bool create) {
    if(fjsDraft_)return;
    auto draft=std::make_shared<FjsDraft>();
    initFjsDraft(*draft,pattern,id,target,create);
    fjsDraft_=std::move(draft);
    rollPitchLinkGesture_={};
    g().requestRedraw();
}
void AppShell::initFjsDraft(FjsDraft &draft,Pattern &pattern,const std::string &id,const Note *target,bool create) {
    const auto &note=lookupNote(pattern,id);
    draft.pattern=pattern.id;
    draft.channel=document_.channels[channelIndex_].id;
    draft.source=id;
    if(target) {draft.link=true;draft.create=create;draft.target=*target;}
    isolateGroup(draft,pattern);
    updateFjsCache(pattern);
    draft.view=fjsUi_?fjsUi_:std::make_shared<FjsUi>(pattern);
    // A pending screen-wide pass must never block a new link. Only
    // the two affected components are needed to resolve it.
    draft.original=draft.view->index?draft.view->index:std::make_shared<FjsIndex>(draft.group);
    const auto *prior=draft.original->find(id);
    draft.origin=prior->origin;
    if(note.fjsOrigin)draft.name=*note.fjsOrigin.name;
    else if(prior->spelling)draft.name=*prior->spelling;
    else draft.name=fjsKeyName(fjsKey(note.pitch.hz(document_.referenceHz),document_.referenceHz),flatNames_);
    draft.needOrigin=prior->origin.empty();
    if(prior->spelling)draft.sourceIdentity=prior->identity;
    draft.ambiguous=prior->ambiguous();
    if(prior->other)draft.advice=details(g().font(),*prior);
    for(const auto &clip:document_.clips)if(clip.patternId==pattern.id)++draft.placements;
}


namespace {
void isolateGroup(FjsDraft &e,const Pattern &p) {
    if(!e.rows.empty())return;
    const auto &from=lookupNote(p,e.source);
    const auto &to=e.link && !e.create?lookupNote(p,e.target.id):from;
    const auto roots=pitchLinkComponents(p);
    const auto a=roots[&from-p.notes.data()],b=roots[&to-p.notes.data()];
    e.group.id=p.id;e.group.name=p.name;e.group.fjs=p.fjs;
    for(std::size_t i=0;i<roots.size();++i)if(roots[i]==a || roots[i]==b) {
        e.rows.push_back(i);
        e.group.notes.push_back(p.notes[i]);
    }
}
const IntervalMapping *activeScheme(const Document &doc,const FjsDraft &e) {
    return e.marker && e.marker->mapping.get().active()?findMapping(doc,e.marker->mapping.get().scheme):nullptr;
}
void suggestTarget(FjsDraft &e,const Pattern &pattern,const Document &doc,bool flats,bool common) {
    if(!e.sourceIdentity)throw std::invalid_argument("Missing ratio or FJS origin");
    const auto *val=activeScheme(doc,e);
    const auto from=lookupNote(pattern,e.source).pitch.hz(doc.referenceHz);
    const double delta=1200.*std::log2(e.dropHz/from);
    const auto *gridVal=val && val->kind==MappingKind::Edo?val:nullptr;
    const auto gridPosition=projected(*e.sourceIdentity,e.edo,gridVal)+delta;
    // A new, free-standing drop names the key under the pointer. The
    // source may itself be retuned, so do not add its detuning twice.
    e.spellings=e.create && !e.follow?
        suggest(900.+hzToCents(e.dropHz,doc.referenceHz),12,nullptr,flats):
        suggest(gridPosition,e.edo,gridVal,flats);
    // The displayed keys may still be 12 EDO while the marker maps the
    // fifth differently. Offer the closest mapped spelling first, retaining
    // the other spellings of the key. Never infer an identity from a tie.
    bool merge=common && !e.compound;
    if(e.follow && val && val->kind==MappingKind::Regular && rankScale::mappedOctave(*val)>1.e-6 &&
       mappingCoordinates(*val,{{2,-1},{3,1}}) && mappingCoordinates(*val,*e.sourceIdentity)) {
        auto mapped=suggest(projected(*e.sourceIdentity,e.edo,val)+delta,e.edo,val,flats);
        // Once the temperament separates these keys, keep the nearest
        // mapped spelling in focus. The other names are still selectable.
        for(const auto &name:e.spellings)
            if(std::ranges::find(mapped,name)==mapped.end()) {mapped.push_back(name);merge=false;}
        e.spellings=std::move(mapped);
    }
    e.base=e.spellings.front();
    if(!e.create) {
        const auto &current=*e.original->find(e.target.id);
        e.targetOrigin=current.origin;
        if(current.spelling) {
            merge=false;
            auto prior=*current.spelling;
            prior.upper.clear();prior.lower.clear();
            if(std::ranges::find(e.spellings,prior)==e.spellings.end())e.spellings.push_back(prior);
            e.base=prior;
        }
    }
    e.allSpellings=merge && e.spellings.size()>1;
    e.bank=e.page=e.route=0;
    e.dirty=true;
}
}
void AppShell::setFjsDrop(FjsDraft &e,const Pattern &p,const Note &target,bool unison) {
    const bool create=e.create;
    e.marker.reset();
    e.strict=e.follow=e.followAvailable=false;
    e.dropHz=target.pitch.hz(document_.referenceHz);
    if(create) {
        e.target.id=newId();
        e.target.fjsOrigin={};e.target.pitchLinks.clear();
        e.target.pitchLinkAnchor=false;e.target.adaptive={};
    }
    const auto beat=playheadBeat();
    const auto *clip=rollArrangementClip(document_,p.id,target.channelId,clipSelection_,beat,playing_ && !rollReferenceFocus_);
    const auto occurrence=rollArrangementWindow(clip,beat);
    const auto local=target.start.value();
    MappingView mappings;
    e.edo=document_.edo;
    if(const auto *mark=mappings.at(document_,p.id,target.channelId,local,occurrence.origin+local-occurrence.local)) {
        e.marker=*mark;
        const auto &mapping=mark->mapping.get();
        e.follow=e.followAvailable=mapping.use==MappingUse::Links;
        e.strict=mapping.active() && mapping.snap.gridOnly;
        if(mark->scaleGrid)e.edo=mappingEdo(intervalPitchGrid(*mark));
    }
    if(!linkSnap_.unprojected.empty()) {
        const auto *grid=e.marker && e.marker->scaleGrid?&*e.marker->scaleGrid:patternTuningGrid(document_,p);
        selectLinkPeriod(linkSnap_,grid?grid->scale:document_.tuning);
    }
    e.primes=linkCorrectionPrimes(linkSnap_,recentLinks_);
    e.corrections=automaticModifiers(linkSnap_,e.primes);
    e.unison=create && unison;
    if(e.unison) {
        e.dropHz=lookupNote(p,e.source).pitch.hz(document_.referenceHz);
        e.target.pitch={PitchBinding::AbsoluteHz,e.dropHz,{}};
    } else if(create && !e.follow) {
        const int key=fjsKey(e.dropHz,document_.referenceHz);
        e.dropHz=document_.referenceHz*std::exp2((key-69)/12.);
        e.target.pitch={PitchBinding::AbsoluteHz,e.dropHz,{}};
    }
}

void AppShell::beginFjsLink(Pattern &p,std::string id,const Note &target,bool create,PitchLinkEndpoints ends,bool unison,
                            std::optional<FjsName> direct) {
    if(fjsDraft_)return;
    try {
        beginFjsEdit(p,id,&target,create);
        auto &e=*fjsDraft_;
        e.endpoints=ends;
        setFjsDrop(e,p,target,unison);
        if(!e.ambiguous) {
            if(e.needOrigin) {
                // Provisional only. acceptFjsLink commits this together with
                // the new edge, so Escape never leaves an orphaned origin.
                e.sourceIdentity=fjsIdentity(e.name);
                e.confirmOrigin=true;
            }
            if(e.unison) {
                // Explicit repeat. Keep the source's identity, including
                // factors outside today's palette, and validate as usual.
                if(!e.sourceIdentity)throw std::invalid_argument("Missing ratio or FJS origin");
                e.selected=fjsSpelling(*e.sourceIdentity);
                e.base=baseOf(*e.selected);
                e.spellings={e.base};
                previewFjsLink(e,p);
                e.fastCommit=e.result && e.routes.size()<=1 && !e.pitchChanges && !e.bindings &&
                    e.labelChanges<=std::size_t(e.needOrigin) &&
                    std::abs(1200.*std::log2(e.candidate->targetHz/e.dropHz))<1.e-7;
                return;
            }
            suggestTarget(e,p,document_,flatNames_,commonRatios(linkSnap_.settings));
            e.compact=create && !linkSnap_.settings.prompt && !e.followAvailable && !e.strict && e.placements<=1;
            if(create && direct) {
                // Revalidate against the final drop and use the normal transaction.
                const auto base=baseOf(*direct);
                if(std::ranges::find(e.spellings,base)==e.spellings.end())return;
                e.allSpellings=false;e.base=base;e.selected=*direct;
                previewFjsLink(e,p);
                e.fastCommit=e.result && e.routes.size()<=1 && !e.pitchChanges && !e.bindings &&
                    e.labelChanges<=std::size_t(e.needOrigin);
                if(!e.fastCommit)e.compact=false;
                return;
            }
            if(create && !linkSnap_.settings.prompt && !e.origin.empty() && e.origin==fjsQuickOrigin_ && p.id==fjsQuickPattern_ &&
               e.follow==fjsQuickNominal_ && e.spellings.size()==1) {
                auto name=e.base;
                name.upper=fjsQuickName_.upper;name.lower=fjsQuickName_.lower;
                e.selected=name;e.quick=true;
                previewFjsLink(e,p);
                e.fastCommit=e.result && e.routes.size()<=1 && !e.labelChanges && !e.pitchChanges && !e.bindings &&
                    std::abs(1200.*std::log2(e.candidate->targetHz/e.dropHz))<65.;
            }
        }
    } catch(const std::exception &ex) {
        status_=L(ex.what());fjsDraft_.reset();
    }
}

void AppShell::cycleFjs(Pattern &p,const Note &source,const Note &target,int presses) {
    auto &gesture=rollPitchLinkGesture_;
    auto &draft=gesture.tabDraft;
    try {
        const auto ref=document_.referenceHz;
        const auto key=fjsKey(target.pitch.hz(ref),ref);
        const bool fresh=!draft || draft->view!=fjsUi_;
        if(fresh) {
            draft=std::make_shared<FjsDraft>();
            initFjsDraft(*draft,p,source.id,&target,true);
            if(draft->ambiguous) {draft.reset();return;}
            if(draft->needOrigin)draft->sourceIdentity=fjsIdentity(draft->name);
        }
        auto &e=*draft;
        const bool moved=fresh || fjsKey(e.dropHz,ref)!=key;
        const bool remap=!document_.intervalMappings.empty() &&
            (e.target.start!=target.start || (e.follow && e.dropHz!=target.pitch.hz(ref)));
        if(!moved && !remap && !presses)return;
        if(moved || remap) {
            e.target=target;
            setFjsDrop(e,p,target,false);
            suggestTarget(e,p,document_,flatNames_,false);
        }
        if(moved)gesture.tabIndex=0;
        const int rows=1+2*int(e.corrections.size());
        const int count=rows*int(e.spellings.size());
        // Hover resolves the base spelling too, but only Tab opts into direct placement.
        gesture.tabIndex=(gesture.tabIndex+presses-int(!gesture.direct && presses>0))%count;
        if(presses)gesture.direct=true;
        e.selected=singleCorrection(e.spellings[gesture.tabIndex/rows],e.corrections,gesture.tabIndex%rows);
        // Resolve only this candidate. Leave solving and committing the
        // graph to the actual drop, even for large modifier palettes.
        previewFjsLink(e,p,true);
    } catch(const std::exception &ex) {
        status_=L(ex.what());draft.reset();
    }
}

void AppShell::previewFjsLink(FjsDraft &e,const Pattern &p,bool previewOnly) {
    const bool refresh=e.dirty || e.options.empty();
    e.candidate.reset();e.result.reset();e.error.clear();e.changes.clear();e.routes.clear();
    e.pitchChanges=e.labelChanges=e.bindings=0;
    e.dirty=false;e.largest=0.;e.finalName.clear();
    const double ref=document_.referenceHz;
    const auto range=rollPitchRange(false);
    try {
        if(!e.sourceIdentity || e.ambiguous)throw std::invalid_argument("Choose a primary spelling on the incoming link first.");
        const auto &src=lookupNote(e.group,e.source);
        const double from=src.pitch.hz(ref);
        const auto *scheme=activeScheme(document_,e);
        const auto &primes=e.primes;
        const auto make=[&](const FjsName &name,bool selected) {
            FjsChoice option;
            option.name=name;
            try {
                const auto to=fjsIdentity(name);
                // The palette limits suggestions and automatic reuse, never a
                // written target or factors inherited from the source.
                const bool explicitTarget=selected && (e.manualTarget || e.compound);
                if(!explicitTarget && !(e.unison && to==*e.sourceIdentity)) {
                    for(auto [prime,exponent]:to)
                        if(exponent && prime>3 && !std::ranges::binary_search(primes,prime))
                            throw std::invalid_argument("Enable this prime in Interval space.");
                }
                option.offset=pureCents(to)-pureCents(fjsIdentity(baseOf(name)));
                option.edge=fjsInterval(*e.sourceIdentity,to);
                double ratio=0.;
                if(e.follow) {
                    if(!scheme || !e.followAvailable)throw std::invalid_argument("The target has no active link mapping.");
                    NominalLink rule;
                    rule.gridBound=e.strict;rule.primary=e.prefer;
                    if(scheme->table()) {
                        auto *cache=markerCandidates(&*e.marker);
                        if(!cache)throw std::invalid_argument("No playable route for this spelling.");
                        auto routes=tableTargets(cache->grid(),cache->settings(),hzToCents(from,ref),option.edge,cache->paths());
                        if(selected)e.routes=routes;
                        if(routes.empty())throw std::invalid_argument("No playable route for this spelling.");
                        if(selected)e.route=std::clamp(e.route,0,int(routes.size())-1);
                        rule.table=routes[selected?e.route:0];
                    }
                    const auto resolved=resolveNominal(document_,p,src,e.target,option.edge,rule);
                    ratio=std::exp2(resolved.image.cents/1200.);
                    option.rule=rule;
                } else ratio=pitchLinkedFrequency(1.,option.edge);
                option.sourceHz=e.keepTarget?e.dropHz/ratio:from;
                option.targetHz=e.keepTarget?e.dropHz:from*ratio;
                range.check(option.sourceHz);range.check(option.targetHz);
                if(e.strict) {
                    checkNominalGrid(document_,p,e.target,option.targetHz);
                    if(e.marker->mapping.get().snap.requireRatio) {
                        auto *cache=markerCandidates(&*e.marker);
                        if(!cache || cache->identify(hzToCents(option.sourceHz,ref),hzToCents(option.targetHz,ref)).choices.empty())
                            throw std::invalid_argument("Only eligible grid rows can be used here.");
                    }
                }
            } catch(const std::exception &ex) {option.error=mappingDiagnostic(ex.what(),language_);}
            return option;
        };
        // Selecting another row only needs to solve its own route. The
        // unmodified spelling appears once, not once per bank of primes.
        if(refresh && !previewOnly) {
            e.options.clear();
            const int total=1+2*int(e.corrections.size());
            const int first=e.bank*choicesPerSpelling;
            const auto add=[&](const FjsName &base) {
                for(int i=first;i<std::min(total,first+choicesPerSpelling);++i) {
                    e.options.push_back(make(singleCorrection(base,e.corrections,i),false));
                }
            };
            if(!e.compound && !e.unison) {
                if(e.allSpellings)for(const auto &name:e.spellings)add(name);
                else add(e.base);
                if(e.sort)std::ranges::stable_sort(e.options,{},&FjsChoice::targetHz);
                else if(commonRatios(linkSnap_.settings))
                    std::ranges::stable_sort(e.options,{},[&](const auto &row){return ratioPriority(row,linkSnap_);});
            } else if(e.unison && e.selected)e.options.push_back(make(*e.selected,false));
        }
        e.page=std::clamp(e.page,0,std::max(0,(int(e.options.size())-1)/pageRows));
        if(!e.selected)return;
        const auto selected=std::ranges::find(e.options,*e.selected,&FjsChoice::name);
        if(!e.manualTarget && selected!=e.options.end())e.page=int(selected-e.options.begin())/pageRows;
        if(e.allSpellings && !e.manualTarget)e.base=baseOf(*e.selected);
        e.candidate=make(*e.selected,true);
        const auto &choice=*e.candidate;
        if(!choice.error.empty()){e.error=choice.error;return;}
        if(previewOnly)return;
        Pattern next=e.group;
        if(e.needOrigin)setFjsOrigin(next,e.source,e.name);
        if(e.create)next.notes.push_back(e.target);
        if(choice.rule)setNominalLink(document_,next,e.source,e.target.id,choice.edge,*choice.rule,e.endpoints,e.keepTarget);
        else setPitchLink(next,e.source,e.target.id,choice.edge,ref,e.endpoints,{},e.keepTarget);
        validatePitchLinks(next,ref);
        validateFjs(next);
        const auto &before=*e.original;
        const FjsIndex after(next);
        e.finalName=details(g().font(),*after.find(e.target.id));
        for(std::size_t i=0;i<e.rows.size();++i) {
            const auto &a=e.group.notes[i];const auto &b=next.notes[i];
            const auto x=before.find(a.id),y=after.find(b.id);
            const double hz=b.pitch.hz(ref);
            const double delta=1200.*std::log2(hz/a.pitch.hz(ref));
            const bool moved=std::abs(delta)>1.e-7,renamed=x->identity!=y->identity || x->alternate!=y->alternate;
            const bool binding=a.pitch.binding!=b.pitch.binding;
            if(moved) {range.check(hz);++e.pitchChanges;}
            if(std::abs(delta)>std::abs(e.largest))e.largest=delta;
            if(renamed)++e.labelChanges;
            if(binding)++e.bindings;
            if(moved || renamed || binding) {
                const auto was=details(g().font(),*x),now=details(g().font(),*y);
                e.changes.push_back("#"+std::to_string(e.rows[i]+1)+"  "+was+"  "+hzText(a.pitch.hz(ref))+"   →   "+
                    now+"  "+hzText(hz)+(moved?"    "+mappingCents(delta,true,4):"")+(binding?"   ·   "+std::string(L("Binding changed")):""));
            }
        }
        for(auto &hz:{std::pair{&e.source,choice.sourceHz},std::pair{&e.target.id,choice.targetHz}}) {
            const double actual=lookupNote(next,*hz.first).pitch.hz(ref);
            if(std::abs(1200.*std::log2(actual/hz.second))>1.e-4)
                throw std::invalid_argument("The solved pitches differ from the preview.");
        }
        e.result=std::move(next);
    } catch(const std::exception &ex) {e.error=L(ex.what());}
}

void AppShell::acceptFjsLink(FjsDraft &e,Pattern &p) {
    if(!e.result || !e.selected || !e.candidate)return;
    // Submit through the ordinary link transaction, including shared-clip
    // validation, cross-channel dependencies and normal undo/redo.
    auto next=document_;
    auto &solved=next.patterns.at(patternIndex_);
    for(std::size_t i=0;i<e.rows.size();++i) {
        auto &note=solved.notes.at(e.rows[i]);
        if(note!=e.group.notes[i])throw std::invalid_argument("The project changed. Reopen the note.");
        note=e.result->notes[i];
    }
    if(e.create)solved.notes.push_back(e.result->notes.back());
    solved.fjs=e.result->fjs;
    if(hasNominalLinks(solved))refreshNominalLinks(next,&document_);
    validatePitchLinks(solved,document_.referenceHz);
    validateFjs(solved);
    for(const auto &item:{std::pair{&e.source,e.candidate->sourceHz},std::pair{&e.target.id,e.candidate->targetHz}}) {
        const double hz=lookupNote(solved,*item.first).pitch.hz(document_.referenceHz);
        if(std::abs(1200.*std::log2(hz/item.second))>1.e-4)
            throw std::invalid_argument("The solved pitches differ from the preview.");
    }
    const auto range=rollPitchRange(false);
    for(std::size_t i=0;i<solved.notes.size();++i) {
        const auto &n=solved.notes[i];
        if(i>=p.notes.size() || n.pitch!=p.notes[i].pitch)range.check(n.pitch.hz(document_.referenceHz));
    }
    auto before=document_;
    p=std::move(solved);
    const auto target=e.target.id;
    changed(std::move(before),true);
    const auto &updated=document_.patterns[patternIndex_];
    const auto &note=lookupNote(updated,target);
    if(std::ranges::find(note.pitchLinks,e.source,&PitchLink::source)==note.pitchLinks.end())
        throw std::invalid_argument("The solved pitches differ from the preview.");
    fjsQuickPattern_.clear();
    if(e.quick) {
        fjsQuickPattern_=updated.id;
        fjsQuickOrigin_=e.needOrigin?e.source:e.origin;
        fjsQuickName_=*e.selected;fjsQuickNominal_=e.follow;
    }
    if(!e.follow)rememberLink(e.candidate->edge);
    rollRevealPitch_=selected_=target;
    noteSelection_={target};
}

namespace {
constexpr float spellingLabel=112.f;
// The first entry is a view, never an implicit spelling. Full FjsName is
// also the selection key when several rows resolve to the same frequency.
bool spellingTabs(Gui &ui,Rect box,FjsDraft &e,const Language &language) {
    const bool allowAll=!e.compound && e.spellings.size()>1;
    const int count=int(e.spellings.size())+int(allowAll);
    if(!count)return false;
    const auto &t=ui.theme();
    const auto label=[&](int i) {
        return allowAll && i==0?std::string(localized("All spellings",language)):
               displayFjsName(ui.font(),e.spellings[i-int(allowAll)]);
    };
    const auto current=std::ranges::find(e.spellings,e.base);
    int selected=e.allSpellings?0:current==e.spellings.end()?-1:int(current-e.spellings.begin())+int(allowAll);
    int pick=selected;
    if(count>4) {
        std::vector<std::string> items;
        for(int i=0;i<count;++i)items.push_back(label(i));
        if(selected<0) {pick=selected=count;items.push_back(displayFjsName(ui.font(),e.base));}
        ui.combo("fjs-spellings",box,pick,items);
    } else {
        Row row(box,3);
        const float first=allowAll?std::max(64.f,ui.font().measure(label(0),t.fontSize)+12):0;
        const float w=std::min(106.f,(box.w-first-3*(count-1))/int(e.spellings.size()));
        for(int i=0;i<count;++i) {
            const auto r=row.next(!i && allowAll?first:w);
            ui.pushId(i);
            if(ui.button("##spelling",r,i==selected?ButtonStyle::Accent:ButtonStyle::Normal))pick=i;
            ui.label(r,label(i),i==selected?t.textOnAccent:t.text,0,Align::Center);
            ui.popId();
        }
    }
    if(pick==selected || pick<0 || pick>=count)return false;
    e.allSpellings=allowAll && pick==0;
    if(!e.allSpellings)e.base=e.spellings[pick-int(allowAll)];
    if((e.compound || (e.manualTarget && !e.allSpellings)) && e.selected) {
        e.selected->letter=e.base.letter;e.selected->accidental=e.base.accidental;e.selected->octave=e.base.octave;
    } else {e.manualTarget=false;e.selected.reset();}
    if(!e.compound)e.bank=0;
    e.route=e.page=0;
    e.dirty=true;
    return true;
}
// One page control for both the spelling rows and successive prime groups.
bool optionPages(Gui &ui,Rect box,FjsDraft &e,int primes) {
    const int names=e.allSpellings?int(e.spellings.size()):1;
    const int count=e.compound?(primes+2)/3:(names*(1+2*primes)+pageRows-1)/pageRows;
    const int perBank=e.compound?1:names*pagesPerSpelling;
    if(count<=1)return false;
    const int at=e.bank*perBank+e.page;
    Row row(box,4);
    const auto back=ui.button("<",row.next(28),ButtonStyle::Normal,at>0);
    const auto next=ui.button(">",row.fromRight(28),ButtonStyle::Normal,at+1<count);
    ui.label(row.rest(),std::to_string(at+1)+" / "+std::to_string(count),ui.theme().textDim,ui.theme().smallFont,Align::Center);
    if(!back && !next)return false;
    const int to=at+(next?1:-1);
    e.bank=to/perBank;
    e.page=to%perBank;
    if(!e.compound){e.manualTarget=false;e.selected.reset();e.route=0;}
    e.dirty=true;
    return true;
}
Rect readout(Gui &ui,Rect r) {
    const auto &t=ui.theme();
    ui.dl().fill(r,mix(t.menu,t.panelInset,.58f));
    ui.dl().fill(r.takeLeft(3),t.accent);
    return r.shrink(10,0);
}
bool nameRow(Gui &ui,Rect box,FjsName &name,const Language &language) {
    const auto L=[&](const char *key){return localized(key,language);};
    const auto &t=ui.theme();
    Row row(box);
    constexpr std::array<std::string_view,7> letters{"C","D","E","F","G","A","B"};
    const float field=std::max(54.f,(box.w-spellingLabel-254.f)/3);
    ui.label(row.next(spellingLabel),L("Letter"),t.textDim);
    bool changed=ui.combo("fjs-letter",row.next(field),name.letter,letters);
    const bool symbols=ui.font().hasPitchSymbols();
    ui.label(row.next(81),L("Accidental"),t.textDim,0,Align::Right);
    if(ui.button(symbols?"\uE260":"b",row.next(27),ButtonStyle::Normal,name.accidental>-100000)){--name.accidental;changed=true;}
    if(ui.integer("fjs-alter",row.next(field),name.accidental,-100000,100000))changed=true;
    if(ui.button(symbols?"\uE262":"#",row.next(27),ButtonStyle::Normal,name.accidental<100000)){++name.accidental;changed=true;}
    auto octave=row.fromRight(field);
    ui.label(row.rest(),L("Octave"),t.textDim,0,Align::Right);
    return ui.integer("fjs-oct",octave,name.octave,-100000,100000) || changed;
}
bool modifierRow(Gui &ui,Rect box,FjsName &name,const Language &language) {
    const auto L=[&](const char *key){return localized(key,language);};
    const float w=(box.w-spellingLabel-94.f)*.5f;
    Row row(box);
    ui.label(row.next(spellingLabel),L("Upper"),ui.theme().textDim);
    bool changed=ui.textField("fjs-upper",row.next(w),name.upper,"5, 13");
    ui.label(row.next(76),L("Lower"),ui.theme().textDim,0,Align::Right);
    return ui.textField("fjs-lower",row.rest(),name.lower,"7") || changed;
}
// This last row is an editor, never an automatic or Tab-cycle candidate.
bool manualTargetRow(Gui &ui,Rect box,FjsDraft &e,const Language &language,bool &write,Rect *upperCue=nullptr) {
    const auto L=[&](const char *key){return localized(key,language);};
    const auto &t=ui.theme();
    auto name=e.manualTarget && e.selected?*e.selected:e.base;
    const bool compact=e.compact;
    Row row(box,compact?4.f:6.f);
    if(!compact)ui.label(row.next(70),L("Manual"),e.manualTarget?t.accent:t.textDim);
    constexpr std::array<std::string_view,7> letters{"C","D","E","F","G","A","B"};
    bool changed=ui.combo("fjs-target-letter",row.next(compact?45.f:70.f),name.letter,letters);
    const bool symbols=ui.font().hasPitchSymbols();
    // Only offer double signs belonging to this letter in the spelling tabs.
    // Keep the sign available when switching away and back on the same row.
    const std::array<std::string_view,5> signs{symbols?"\uE264":"bb",symbols?"\uE260":"b",
        symbols?"\uE261":"–",symbols?"\uE262":"#",symbols?"\uE263":"##"};
    const auto available=[&](int accidental) {
        return name.accidental==accidental || std::ranges::any_of(e.spellings,[&](const FjsName &option) {
            return option.letter==name.letter && option.accidental==accidental;
        });
    };
    if(changed && std::abs(name.accidental)==2)name.accidental=0;
    const int low=available(-2)?-2:-1,high=available(2)?2:1;
    const int current=name.accidental>=low && name.accidental<=high?name.accidental-low:-1;
    const auto choices=std::span(signs).subspan(low+2,high-low+1);
    const int sign=ui.segmented("fjs-target-sign",row.next((compact?90.f:108.f)+18.f*(high-low-2)),choices,current);
    if(sign!=current) {name.accidental=sign+low;changed=true;}
    if(changed) {
        // B sharp and C can be on the same key in different written octaves.
        for(const auto &item:e.spellings)
            if(item.letter==name.letter && item.accidental==name.accidental) {
                name.octave=item.octave;break;
            }
    }
    if(!compact) {
        ui.label(row.next(54),L("Octave"),t.textDim,0,Align::Right);
        if(ui.integer("fjs-target-octave",row.next(58),name.octave,-100000,100000))changed=true;
    }
    const auto field=[&](const char *id,Rect area,std::string &text,const char *label) {
        if(ui.focused()==ui.id(id) && ui.key(Key::Enter,ModNone,false))write=true;
        if(!compact) {
            ui.label(area.takeLeft(48),label,t.textDim,0,Align::Right);
            area=area.cutLeft(54);
        }
        if(ui.textField(id,area,text,compact?label:""))changed=true;
    };
    // Leave room for the tutorial arrow without covering the accidental.
    if(compact && upperCue)row.next(24.f);
    const float half=(row.remaining()-(compact?4.f:6.f))*.5f;
    const auto upper=row.next(half);
    if(upperCue)*upperCue=compact?upper:upper.cutLeft(54);
    field("fjs-target-upper",upper,name.upper,L("Upper"));
    field("fjs-target-lower",row.rest(),name.lower,L("Lower"));
    if(!changed)return false;
    if(!e.allSpellings && e.base!=baseOf(name)) {
        e.base=baseOf(name);
        e.bank=e.page=0;
        e.dirty=true;
    }
    e.manualTarget=true;
    e.selected=std::move(name);
    e.route=0;
    return true;
}
std::string changeSummary(const FjsDraft &e,const Language &language) {
    const auto L=[&](const char *key){return localized(key,language);};
    return std::string(L("Renamed"))+" "+std::to_string(e.labelChanges)+"     "+L("Retuned")+" "+
        std::to_string(e.pitchChanges)+(e.pitchChanges?"  ("+mappingCents(e.largest,true,4)+")":"")+
        "     "+L("Binding changed")+" "+std::to_string(e.bindings)+"     "+L("Placements")+" "+std::to_string(e.placements);
}
}
void AppShell::fjsDialog() {
    auto owner=fjsDraft_;
    auto &ui=g();
    auto &e=*owner;
    const auto &t=ui.theme();
    const auto close=[&] {
        releaseIntervalAudition();
        fjsDraft_.reset();ui.requestRedraw();
    };
    if(patternIndex_>=document_.patterns.size() || document_.patterns[patternIndex_].id!=e.pattern ||
       channelIndex_>=document_.channels.size() || document_.channels[channelIndex_].id!=e.channel) {
        close();return;
    }
    auto &p=document_.patterns[patternIndex_];
    if(e.view && (e.view->data!=p.notes.data() || e.view->size!=p.notes.size() ||
                  (p.fjs.enabled && fjsUi_!=e.view))) {
        status_=L("The project changed. Reopen the note.");close();return;
    }
    if(e.fastCommit) {
        e.fastCommit=false;
        try {acceptFjsLink(e,p);close();return;}
        catch(const std::exception &ex) {e.error=L(ex.what());e.result.reset();}
    }
    Rect upperCue;
    const bool teaching=guide_.open && guide_.wanted=="roll-fjs" && e.create;
    const auto guideManual=[&](Rect upper,Rect cancelBox,bool closing) {
        if(!teaching || (ui.popupOpen() && !e.compact) ||
           ui.isPopupOpen("fjs-target-letter"))return;
        if(e.manualTarget && e.candidate && e.selected && !e.selected->upper.empty()) {
            guidePopupCue(cancelBox,"Check the spelling, ratio and Hz. Enter writes the link. For this exercise click Cancel.");
            if(closing)guide_.observed=guide_.armed;
        } else if(!upper.empty())
            guidePopupCue(upper,"Choose a letter and accidental. Type 11 in Upper. Leave Lower blank or enter 5. Do not press Enter yet.");
    };
    // Ordinary blank drops need only the spelling. Keep the full editor
    // for retunes, shared clips, mapping routes and compound modifiers.
    if(e.compact) {
        constexpr auto picker="fjs-key-choices";
        if(!e.pickerOpened) {
            ui.openPopup(picker);
            e.pickerOpened=true;
        }
        constexpr float width=310,editWidth=115;
        // Leave the origin button outside the title drag handle.
        const float dragWidth=e.needOrigin?width-editWidth-12:width;
        if(!ui.beginPopup(picker,{},width,0,Side::Cursor,{dragWidth,25})) {close();return;}
        const auto row=[&](float h=25.f){return ui.menuRow(h).shrink(3,1);};
        const auto accent=ButtonStyle::Accent;
        bool advanced=false,cancel=ui.key(Key::Escape,ModNone,false);
        Row title(row());
        const auto grip=title.next(9);
        for(int i=-1;i<=1;++i)for(int j=0;j<2;++j)
            ui.dl().fill({grip.x+1+j*4,grip.cy()-1+i*4,2,2},t.textDim);
        notation(ui,title.next(65),fjsSpelling(*e.sourceIdentity),t.accent,true);
        ui.label(title.next(18),"→",t.textDim);
        if(e.needOrigin && ui.button(L("Edit FJS origin"),title.fromRight(editWidth),ButtonStyle::Flat)) {
            advanced=true;e.confirmOrigin=false;e.manualTarget=false;e.selected.reset();e.result.reset();
        }
        notation(ui,title.rest(),e.selected.value_or(e.base),t.textBright,true);
        if(e.spellings.size()>1 && spellingTabs(ui,row(),e,language_))releaseIntervalAudition();
        if(e.dirty)previewFjsLink(e,p);
        const bool keys=!ui.textEntryActive() && !ui.isPopupOpen("fjs-target-letter");
        auto pick=keys?keyboardChoice(ui,e):std::optional<FjsName>{};
        ui.menuSeparator();
        bool write=keys && ui.key(Key::Enter,ModNone,false);
        for(const auto &option:visibleOptions(e)) {
            const auto line=row();
            const auto &name=option.name;
            const bool chosen=!e.manualTarget && e.selected==name;
            ui.pushId(fjsText(name));
            if(ui.button("##pick",line,chosen?accent:ButtonStyle::Flat,option.error.empty(),option.error)) {
                pick=name;write=true;
            }
            ui.popId();
            const auto ink=chosen?t.noteText:option.error.empty()?t.textBright:t.textDisabled;
            Row cells(line.shrink(6,0));
            notation(ui,cells.next(73),name,ink,e.allSpellings);
            ui.label(cells.next(96),option.error.empty()?linkInput(option.edge):"—",ink,t.smallFont);
            ui.label(cells.rest(),option.error.empty()?hzText(option.targetHz):L("Unavailable"),ink,t.smallFont,Align::Right);
        }
        if(pick) {
            releaseIntervalAudition();
            e.manualTarget=false;
            e.selected=*pick;
            previewFjsLink(e,p);
            ui.requestRedraw();
        }
        const auto n=int(e.corrections.size());
        if((n>3 || e.options.size()>pageRows) && optionPages(ui,row(),e,n)) {
            releaseIntervalAudition();write=false;
        }
        ui.menuSeparator();
        if(manualTargetRow(ui,row(26),e,language_,write,teaching?&upperCue:nullptr)) {
            releaseIntervalAudition();
            previewFjsLink(e,p);
            ui.requestRedraw();
        }
        if(!e.error.empty()) {
            const auto issue=row(40);
            ui.textWrapped(issue,e.error,t.red,t.smallFont);
        } else if(e.manualTarget && e.candidate) {
            Row cells(row().shrink(6,0));
            notation(ui,cells.next(73),e.candidate->name,t.accent,true);
            ui.label(cells.next(96),linkInput(e.candidate->edge),t.textBright,t.smallFont);
            ui.label(cells.rest(),hzText(e.candidate->targetHz),t.textBright,t.smallFont,Align::Right);
        }
        ui.menuSeparator();
        Row footer(row());
        const auto cancelBox=footer.fromRight(64);
        if(ui.button(L("Cancel"),cancelBox))cancel=true;
        if(teaching && e.manualTarget && e.candidate)footer.fromRight(22.f);
        if(ui.button(L("Advanced"),footer.fromRight(78)))advanced=true;
        if(e.result && !e.dirty) {
            if(ui.button(L("Write link"),footer.rest(),accent))write=true;
        } else ui.label(footer.rest(),L("Arrows select · Enter confirms"),t.textDim,t.smallFont);
        guideManual(upperCue,cancelBox,cancel || write);
        bool done=false;
        if(write && !cancel && !advanced && e.result && !e.dirty) {
            if(e.pitchChanges || e.bindings || e.labelChanges>std::size_t(e.needOrigin))advanced=true;
            else try {acceptFjsLink(e,p);done=true;}
            catch(const std::exception &ex){e.error=L(ex.what());advanced=true;}
        }
        if(cancel || done || advanced)ui.closePopup();
        ui.endPopup();
        if(cancel || done)close();
        else if(advanced){releaseIntervalAudition();e.compact=false;ui.requestRedraw();}
        return;
    }
    const bool origin=!e.link || (e.needOrigin && !e.confirmOrigin);
    const bool choose=e.link && !origin;
    // Fit the visible bank. Expand below it for up to two changed notes
    // and let the existing scroll view handle larger reviews.
    // Extend only the compound editor's exponent controls. Keep e.primes
    // unchanged for suggestion generation, Tab and automatic reuse.
    auto primes=e.primes;
    if(e.compound && e.selected) {
        try {
            for(auto [prime,power]:fjsIdentity(*e.selected))
                if(prime>3 && power && !std::ranges::binary_search(e.primes,prime))
                    primes.push_back(prime);
        } catch(const std::invalid_argument &) {
            // A partial product is diagnosed by the link preview.
        }
        e.bank=std::min(e.bank,std::max(0,(int(primes.size())-1)/3));
    }
    const int visible=std::clamp(int(primes.size())-3*e.bank,0,3);
    const int rows=std::min(pageRows,(1+2*int(e.corrections.size()))*(e.allSpellings?int(e.spellings.size()):1));
    const float tableHeight=e.compound?72.f+31.f*visible:29.f+26.f*rows;
    const float reviewHeight=e.result?25.f*std::min<std::size_t>(2,e.changes.size())+
        (e.create && (e.labelChanges || e.bindings || e.pitchChanges || e.placements>1)?27.f:0.f):0.f;
    const float targetHeight=e.ambiguous || !e.sourceIdentity?196.f:
        270.f+tableHeight+28.f+reviewHeight+(e.strict?27.f:0.f);
    const auto active=ButtonStyle::Accent,flat=ButtonStyle::Flat,plain=ButtonStyle::Normal;
    bool open=true,accept=false;
    if(ui.beginModal("fjs-spelling",L(choose?"FJS · Choose a target":"FJS · Origin and modifiers"),
                     choose?650.f:570.f,choose?targetHeight:267.f,&open)) {
        const auto content=ui.windowContent().shrink(12);
        const bool keys=!ui.keyboardCaptured() && !ui.popupOpen();
        bool enter=keys && ui.key(Key::Enter,ModNone,false);
        if(keys && ui.key(Key::Escape,ModNone,false))open=false;
        const auto buttons=content.takeBottom(26);
        Row actions(buttons);
        const auto cancelBox=actions.fromRight(88);
        if(ui.button(L("Cancel"),cancelBox))open=false;
        if(teaching)actions.fromRight(22.f);
        const auto apply=actions.fromRight(138);
        if(ui.button(L("FJS rules"),actions.next(95),flat))SDL_OpenURL("https://misotanni.github.io/fjs/en/rules.html");
        if(origin) {
            Form form(ui,content.cutBottom(35),spellingLabel);
            const auto preview=readout(ui,form.row(38));
            form.spacing(4);
            if(nameRow(ui,form.row(24),e.name,language_))e.error.clear();
            if(modifierRow(ui,form.row(24),e.name,language_))e.error.clear();
            bool valid=true;
            std::string issue;
            {
                const auto &src=lookupNote(e.group,e.source);
                ui.label(preview.cutLeft(116).takeLeft(149),hzText(src.pitch.hz(document_.referenceHz)),t.textBright);
                ui.label(preview.cutLeft(268),L(e.needOrigin?"Name the source note":"Make this note the spelling origin"),
                         t.textDim,0,Align::Right);
            }
            try {
                const auto id=fjsIdentity(e.name);
                const auto normalized=fjsSpelling(id);
                notation(ui,preview.takeLeft(110).shrink(0,5),normalized,t.accent,true);
                if(e.previewedOrigin!=e.name) {
                    auto renamed=e.group;
                    setFjsOrigin(renamed,e.source,e.name);
                    const FjsIndex after(renamed);
                    e.labelChanges=std::ranges::count_if(renamed.notes,[&](const Note &n) {
                        const auto &a=*e.original->find(n.id),&b=*after.find(n.id);
                        return a.identity!=b.identity || a.alternate!=b.alternate;
                    });
                    e.previewedOrigin=e.name;
                }
                auto metrics=form.row(30);
                ui.dl().fill(metrics,t.panelAlt);
                Row summary(metrics.shrink(9,0),12);
                ui.label(summary.next(175),mappingCents(pureCents(id),true,5)+"  /  C [4]",t.textBright);
                const auto stat=[&](Rect cell,const char *key,std::size_t value) {
                    ui.dl().vline(cell.x,cell.y+7,cell.bottom()-7,t.separator);
                    ui.label(cell.cutLeft(9).cutRight(34),L(key),t.textDim,t.smallFont);
                    ui.label(cell.takeRight(34),std::to_string(value),t.textBright,0,Align::Right);
                };
                const auto w=(summary.remaining()-24)/3;
                stat(summary.next(w),"Renamed",e.labelChanges);
                stat(summary.next(w),"Retuned",0);
                stat(summary.rest(),"Placements",e.placements);
            } catch(const std::exception &ex){issue=L(ex.what());valid=false;}
            if(!e.error.empty())issue=e.error;
            auto explanation=content.cutBottom(36).takeBottom(32);
            ui.dl().hline(buttons.x,buttons.right(),buttons.y-7,t.separator);
            ui.textWrapped(explanation,issue.empty()?L("Naming changes labels only. Upper and lower accept products of primes above 3."):
                           issue,issue.empty()?t.textDim:t.red,t.smallFont);
            if(!fjsQuickPattern_.empty() && ui.button(L("Unlock modifier"),actions.next(141)))fjsQuickPattern_.clear();
            accept=(ui.button(L(e.link?"Next":"Apply"),apply,active,valid) || enter) && valid;
        } else if(e.ambiguous || !e.sourceIdentity) {
            ui.label(content.takeTop(36),e.advice,t.accent);
            ui.textWrapped(content.cutTop(44),L(e.ambiguous?"Choose a primary spelling on the incoming link first.":"Unsupported FJS factor"),t.yellow);
        } else {
            const auto &src=lookupNote(e.group,e.source);
            const auto srcHz=src.pitch.hz(document_.referenceHz);
            const auto original=fjsSpelling(*e.sourceIdentity);
            Row top(readout(ui,content.takeTop(36)).shrink(0,5),4);
            notation(ui,top.next(84),original,t.accent,true);
            ui.label(top.next(133),hzText(srcHz),t.textBright);
            const auto *scheme=activeScheme(document_,e);
            if(ui.button(L("Follow mapping"),top.fromRight(116),e.follow?active:plain,e.followAvailable,
                         scheme?scheme->name:L("The target has no active link mapping.")) && !e.follow) {
                e.follow=true;e.route=0;e.dirty=true;
            }
            if(ui.button(L("Exact ratio"),top.fromRight(116),!e.follow?active:plain) && e.follow) {
                e.follow=false;e.prefer=false;e.route=0;e.dirty=true;
            }
            if(e.needOrigin && ui.button(L("Edit FJS origin"),top.rest(),flat)) {
                e.confirmOrigin=false;e.manualTarget=false;e.selected.reset();e.result.reset();releaseIntervalAudition();
            }
            if(!e.needOrigin && e.follow && scheme)ui.label(top.rest(),scheme->name,t.textDim,t.smallFont);
            const auto view=content.cutTop(44).cutBottom(78);
            auto area=view;
            area.y=ui.beginScroll("fjs-options",view,e.height,e.scroll).y;
            if(e.height>view.h+.5f)area.w-=14.f;
            Form form(ui,area,132);
            Row spell(form.row(24));
            ui.label(spell.next(spellingLabel),L("Spelling"),t.textDim);
            const auto drop=spell.fromRight(180);
            spellingTabs(ui,spell.rest(),e,language_);
            ui.label(drop,L("Drop pitch")+std::string("   ")+hzText(e.dropHz),t.textDim,t.smallFont,Align::Right);
            if((e.compound || e.unison) && nameRow(ui,form.row(24),e.base,language_)) {
                if(!e.compound)e.bank=0;
                e.allSpellings=false;e.page=e.route=0;e.dirty=true;
                if(e.selected) {
                    e.selected->letter=e.base.letter;e.selected->accidental=e.base.accidental;
                    e.selected->octave=e.base.octave;
                }
            }
            const auto divider=form.row(2);
            ui.dl().hline(divider.x,divider.right(),divider.y+1,t.separator);
            Row tools(form.row(26));
            const std::array<std::string_view,2> modes{L("Single"),L("Compound")};
            const bool compound=ui.segmented("fjs-modifier-mode",tools.next(204),modes,e.compound?1:0)==1;
            if(compound!=e.compound) {
                if(e.selected)e.base=baseOf(*e.selected);
                e.manualTarget=!compound && e.selected && (!e.selected->upper.empty() || !e.selected->lower.empty());
                e.compound=compound;e.allSpellings=false;e.bank=e.page=0;e.dirty=true;
            }
            if(!e.unison)optionPages(ui,tools.next(134),e,int(e.compound?primes.size():e.corrections.size()));
            if(!e.create) {
                if(ui.button(L("Keep target"),tools.fromRight(110),e.keepTarget?active:plain,!e.targetOrigin.empty() && e.targetOrigin!=e.origin) && !e.keepTarget){e.keepTarget=true;e.dirty=true;}
                if(ui.button(L("Keep source"),tools.fromRight(110),!e.keepTarget?active:plain) && e.keepTarget){e.keepTarget=false;e.dirty=true;}
            } else if(!e.compound && ui.checkbox(L("Sort by Hz"),tools.fromRight(113),e.sort))e.dirty=true;
            if(e.dirty) {releaseIntervalAudition();previewFjsLink(e,p);}
            const auto select=[&](FjsName name,bool listen) {
                if(e.selected!=name)e.route=0;
                e.selected=std::move(name);
                releaseIntervalAudition();
                previewFjsLink(e,p);
                if(listen && e.result && e.candidate)auditionInterval(e.candidate->sourceHz,e.candidate->targetHz);
                ui.requestRedraw();
            };
            if(!e.compound) {
                if(keys) {
                    if(auto next=keyboardChoice(ui,e)) {e.manualTarget=false;select(*next,false);}
                }
                const auto columns=[](Rect box) {
                    Row row(box.shrink(12,0),20);
                    const auto label=row.next(box.w*.18f),offset=row.next(box.w*.17f),edge=row.next(box.w*.23f);
                    return std::array{label,offset,edge,row.rest()};
                };
                const auto choices=visibleOptions(e);
                const auto table=form.row(24+26.f*choices.size());
                const auto head=table.takeTop(24);
                ui.dl().fill(table,mix(t.menu,t.panelInset,.55f));
                ui.dl().fill(head,t.panelDark);
                ui.dl().hline(head.x,head.right(),head.bottom()-1,t.border);
                auto [name,offset,edge,freq]=columns(head);
                ui.label(name,L("Target"),t.textDim,t.smallFont);
                ui.label(offset,L("JI modifier"),t.textDim,t.smallFont,Align::Right);
                ui.label(edge,L("Link ratio"),t.textDim,t.smallFont,Align::Center);
                ui.label(freq,L("Actual frequency"),t.textDim,t.smallFont,Align::Right);
                std::optional<FjsName> picked;
                for(std::size_t i=0;i<choices.size();++i) {
                    const auto &option=choices[i];
                    const auto rect=table.cutTop(24+i*26.f).takeTop(26);
                    if(i%2)ui.dl().fill(rect,withAlpha(t.text,.045f));
                    const bool chosen=!e.manualTarget && e.selected==option.name;
                    ui.pushId(fjsText(option.name));
                    if(ui.button("##choose",rect,chosen?active:flat,true,
                           option.error.empty()?L("Click to audition. Enter commits."):option.error))picked=option.name;
                    ui.popId();
                    auto [label,delta,ratio,actual]=columns(rect);
                    const auto ink=chosen?t.textOnAccent:option.error.empty()?t.textBright:t.textDim;
                    notation(ui,label,option.name,ink,true);
                    ui.label(delta,mappingCents(option.offset,true,3),ink,0,Align::Right);
                    ui.label(ratio,(e.follow?"~":"")+linkInput(option.edge),ink,0,Align::Center);
                    const bool unison=option.error.empty() && std::ranges::any_of(e.options,[&](const FjsChoice &other) {
                        return other.name!=option.name && other.error.empty() &&
                               std::abs(1200.*std::log2(other.targetHz/option.targetHz))<1.e-7;
                    });
                    if(unison) {
                        ui.label(actual.takeLeft(62),L("Same pitch"),chosen?ink:t.accent,t.smallFont);
                        actual=actual.cutLeft(66);
                    }
                    ui.label(actual,option.error.empty()?hzText(option.targetHz):L("Unavailable"),ink,0,Align::Right);
                }
                if(picked) {e.manualTarget=false;select(*picked,true);}
                if(!e.unison && manualTargetRow(ui,form.row(24),e,language_,enter,&upperCue)) {
                    releaseIntervalAudition();
                    previewFjsLink(e,p);
                    ui.requestRedraw();
                }
            } else {
                auto choice=e.selected.value_or(e.base);
                if(modifierRow(ui,form.row(25),choice,language_))select(choice,false);
                const auto hint=form.row(36);
                ui.textWrapped(hint.cutRight(145),L("Positive powers go above the letter. Negative powers go below. Only this combination is evaluated."),t.textDim,t.smallFont);
                if(ui.button(L("Clear modifiers"),hint.takeRight(138).shrink(0,5)))select(e.base,false);
                PrimeMonzo powers;
                try {powers=fjsIdentity(choice);}catch(const std::invalid_argument &){}
                for(int i=e.bank*3;i<std::min(int(primes.size()),e.bank*3+3);++i) {
                    const int prime=primes[i];
                    auto &power=powers[prime];
                    ui.pushId(prime);
                    const auto band=form.row(26);
                    ui.dl().fill(band,t.panelAlt);
                    Row row(band.shrink(10,0));
                    ui.label(row.next(spellingLabel-10),std::to_string(prime),t.accent);
                    ui.label(row.next(row.remaining()-181),mappingCents(pureCents(fjsComma(prime)),true,4),t.textDim);
                    bool step=false;
                    if(ui.button("-",row.next(40),plain,power>-100000)){--power;step=true;}
                    if(ui.integer("power",row.next(80),power,-100000,100000))step=true;
                    if(ui.button("+",row.next(40),plain,power<100000)){++power;step=true;}
                    if(step)try {
                        auto value=e.base;
                        for(auto [q,v]:powers)if(q>3 && v) {
                            auto &field=v>0?value.upper:value.lower;
                            if(!field.empty())field+="*";
                            field+=std::to_string(q);
                            if(std::abs(v)>1)field+="^"+std::to_string(std::abs(v));
                        }
                        select(fjsSpelling(fjsIdentity(value)),true);
                    } catch(const std::exception &ex){e.error=L(ex.what());}
                    ui.popId();
                }
            }

            if(e.routes.size()>1) {
                std::vector<std::string> list;
                for(const auto &r:e.routes)
                    list.push_back(std::to_string(r.from)+" → "+std::to_string(r.to)+"   ·   "+
                              std::to_string(r.periods)+" P     "+mappingNumbers(r.rankSteps));
                Row row(form.row(24));
                ui.label(row.next(115),L("Mapping route"),t.textDim);
                if(ui.combo("fjs-route",row.rest(),e.route,list) && e.selected)select(*e.selected,true);
            }
            if(e.follow && !e.create && !e.target.pitchLinks.empty() &&
               ui.checkbox(L("Use as primary spelling"),form.row(22),e.prefer))previewFjsLink(e,p);
            Row prefs(form.row(23));
            if(e.create) {
                if(e.quick) {
                    if(ui.button(L("Unlock modifier"),prefs.fromRight(140))) {
                        e.quick=false;fjsQuickPattern_.clear();
                    }
                }
                ui.checkbox(L("Reuse modifier on unambiguous new notes"),prefs.next(310),e.quick,true,
                    L("For this spelling group only. Existing notes and ambiguous spellings always open the editor."));
            } else if(!e.result) {
                ui.label(prefs.rest(),hzText(srcHz)+"   →   "+hzText(e.dropHz),t.textDim,t.smallFont);
            }
            if(e.candidate && e.result) {
                const auto &a=*e.candidate;
                const auto delta=1200.*std::log2(a.targetHz/e.dropHz);
                const auto deltaBox=prefs.remaining()>=200?prefs.fromRight(200):form.row(22);
                ui.label(deltaBox,std::string(L("From drop pitch"))+"  "+mappingCents(delta,true,4),
                         std::abs(delta)>50.?t.yellow:t.textDim,t.smallFont,Align::Right);
                if(e.finalName!=displayFjsName(ui.font(),a.name))ui.label(form.row(22),e.finalName,t.accent);
                if(!e.create || e.labelChanges || e.bindings || e.pitchChanges || e.placements>1) {
                    ui.label(e.create?form.row(22):prefs.rest(),changeSummary(e,language_),t.textDim,t.smallFont);
                    for(auto &line:e.changes)ui.label(form.row(20),line,t.text,t.smallFont);
                }
            }
            if(e.strict)form.wrapped(L("The marker requires a grid pitch. Hold Alt on a new drop to bypass."));
            ui.endScroll(true);
            if(std::abs(e.height-form.used())>.5f){e.height=form.used();ui.requestRedraw();}
            const auto summary=readout(ui,content.takeBottom(70).takeTop(36));
            if(!e.error.empty())ui.textWrapped(summary,e.error,t.red,t.smallFont);
            else if(e.candidate) {
                const auto &item=*e.candidate;
                Row pair(summary);
                notation(ui,pair.next(90).shrink(0,5),fjsSpelling(fjsIdentity(item.name)),t.accent,true);
                ui.label(pair.next(117),(e.follow?"~":"")+linkInput(item.edge),t.textBright);
                ui.label(pair.next(120),mappingCents(1200.*std::log2(item.targetHz/item.sourceHz),true,5),t.textDim);
                ui.label(pair.rest(),hzText(item.sourceHz)+"   →   "+hzText(item.targetHz),t.textBright,0,Align::Right);
            } else {
                ui.icon(summary.takeLeft(15).shrink(0,10),Icon::Info,t.textDim);
                ui.label(summary.cutLeft(23),L("Arrow keys select. Click to audition. Enter writes the link. Esc cancels."),t.textDim);
            }
            actions.fromRight(8);
            if(intervalButton(actions.fromRight(111),IntervalSource::Draft,e.candidate && e.candidate->error.empty()))
                auditionInterval(e.candidate->sourceHz,e.candidate->targetHz);
            if(!e.create && intervalButton(actions.fromRight(86),IntervalSource::Original))
                auditionInterval(srcHz,e.dropHz,IntervalSource::Original);
            accept=(ui.button(L("Write link"),apply,active,bool(e.result)) || enter) && bool(e.result);
            if(!upperCue.empty())guideManual(upperCue.intersect(view),cancelBox,!open || accept);
        }
    }
    ui.endModal();
    if(!open){linkFjsResume_=e.fromLinkSettings;close();return;}
    if(accept)try {
        if(!origin)acceptFjsLink(e,p);
        else if(e.link) {
            e.sourceIdentity=fjsIdentity(e.name);
            suggestTarget(e,p,document_,flatNames_,commonRatios(linkSnap_.settings));
            e.confirmOrigin=true;e.scroll=0;e.error.clear();
            if(!e.targetOrigin.empty())e.keepTarget=true;
            ui.requestRedraw();
            return;
        } else if(e.fromLinkSettings) {
            linkFjsPending_=owner;
            linkFjsResume_=true;
        } else {
            auto settings=p.fjs;
            settings.enabled=true;
            applyFjsSettings(p,settings,&e);
        }
        close();
    }catch(const std::exception &ex){e.error=L(ex.what());ui.requestRedraw();}
}
} // namespace cw
