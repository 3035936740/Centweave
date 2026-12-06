// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <type_traits>
namespace cw {
enum class NoteCurveType {Pitch,Pressure,Brightness,Volume};
inline constexpr std::size_t noteCurvePointLimit = 4096;
template<class Point> double curvePointValue(const Point &p){if constexpr(std::is_same_v<std::remove_cvref_t<Point>,NotePitchPoint>)return p.cents;else return p.value;}
template<class Point> void setCurvePointValue(Point &p,double value){if constexpr(std::is_same_v<std::remove_cvref_t<Point>,NotePitchPoint>)p.cents=value;else p.value=value;}
template<class NoteType,class Function> bool visitNoteCurve(NoteType &note,NoteCurveType type,Function function){switch(type){case NoteCurveType::Pitch:return function(note.pitchCurve);case NoteCurveType::Pressure:return function(note.pressureCurve);case NoteCurveType::Brightness:return function(note.brightnessCurve);case NoteCurveType::Volume:return function(note.volumeCurve);}return false;}
inline bool validCurveValue(NoteCurveType type,Beat at,double value){return std::isfinite(at.value()) && at.value()>=0 && at.value()<=1000000 && std::isfinite(value) && (type==NoteCurveType::Pitch?std::abs(value)<=25600:value>=0 && value<=1);}
inline bool insertNoteCurvePoint(Note &note,NoteCurveType type,Beat at,double value){
    if(!validCurveValue(type,at,value))return false;
    return visitNoteCurve(note,type,[&](auto &curve){auto found=std::lower_bound(curve.begin(),curve.end(),at.value(),[](const auto &p,double t){return p.at.value()<t;});
        if(found!=curve.end() && found->at.value()==at.value()){setCurvePointValue(*found,value);return true;}
        if(curve.size()>=noteCurvePointLimit)return false;typename std::remove_reference_t<decltype(curve)>::value_type point{};point.at=at;setCurvePointValue(point,value);curve.insert(found,point);return true;});
}
inline bool setNoteCurvePoint(Note &note,NoteCurveType type,std::size_t index,Beat at,double value){
    if(!validCurveValue(type,at,value))return false;
    return visitNoteCurve(note,type,[&](auto &curve){if(index>=curve.size() || (index && at.value()<=curve[index-1].at.value()) || (index+1<curve.size() && at.value()>=curve[index+1].at.value()))return false;curve[index].at=at;setCurvePointValue(curve[index],value);return true;});
}
inline bool eraseNoteCurvePoint(Note &note,NoteCurveType type,std::size_t index){return visitNoteCurve(note,type,[&](auto &curve){if(index>=curve.size())return false;curve.erase(curve.begin()+index);return true;});}
inline bool scaleNoteCurveTime(Note &note,NoteCurveType type,double factor){
    if(!std::isfinite(factor) || factor<=0 || factor>1000)return false;
    return visitNoteCurve(note,type,[&](auto &curve){auto copy=curve;double prior=-1;
        for(auto &point:copy){const auto at=point.at.value()*factor;if(!std::isfinite(at) || at>1000000)return false;point.at=Beat::fromDouble(at);if(point.at.value()<=prior)return false;prior=point.at.value();}curve=std::move(copy);return true;});
}
}
