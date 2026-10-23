// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <pluginterfaces/vst/ivstparameterchanges.h>
namespace cw {
using namespace Steinberg;
using namespace Steinberg::Vst;
#define CW_PARAMETER_UNKNOWN(I)                                                                              \
    std::atomic<uint32> refs{1};                                                                   \
    tresult PLUGIN_API queryInterface(const TUID id, void **out) override {                        \
        if (!out)                                                                                  \
            return kInvalidArgument;                                                               \
        *out = nullptr;                                                                            \
        if (!std::memcmp(id, I##_iid, 16) || !std::memcmp(id, FUnknown_iid, 16)) {                 \
            *out = static_cast<I *>(this);                                                         \
            addRef();                                                                              \
            return kResultOk;                                                                      \
        }                                                                                          \
        return kNoInterface;                                                                       \
    }                                                                                              \
    uint32 PLUGIN_API addRef() override {                                                          \
        return ++refs;                                                                             \
    }                                                                                              \
    uint32 PLUGIN_API release() override {                                                         \
        return --refs;                                                                             \
    }
class ParamQueue final : public IParamValueQueue {
  public:
    CW_PARAMETER_UNKNOWN(IParamValueQueue)
    ParamID id = 0;
    struct Point {int32 offset;ParamValue value;};
    std::array<Point,256> points{};
    int32 pointCount=0, maximumOffset=255;
    ParamValue value = 0; // Last point for latest-value feedback.
    void reset(ParamID parameter,int32 limit=255){id=parameter;pointCount=0;maximumOffset=limit;value=0;}
    ParamID PLUGIN_API getParameterId() override {
        return id;
    }
    int32 PLUGIN_API getPointCount() override {
        return pointCount;
    }
    tresult PLUGIN_API getPoint(int32 i, int32 &offset, ParamValue &v) override {
        if (i<0 || i>=pointCount)
            return kInvalidArgument;
        offset = points[i].offset;
        v = points[i].value;
        return kResultOk;
    }
    tresult PLUGIN_API addPoint(int32 offset, ParamValue v, int32 &index) override {
        index=-1;
        if(offset<0 || offset>maximumOffset || !std::isfinite(v) || v<0 || v>1)return kInvalidArgument;
        int32 at=0;while(at<pointCount && points[at].offset<offset)++at;
        if(at<pointCount && points[at].offset==offset){points[at].value=v;index=at;value=points[pointCount-1].value;return kResultOk;}
        if(pointCount==points.size())return kResultFalse;
        for(int32 i=pointCount;i>at;--i)points[i]=points[i-1];
        points[at]={offset,v};++pointCount;index=at;value=points[pointCount-1].value;return kResultOk;
    }
};
class Parameters final : public IParameterChanges {
  public:
    CW_PARAMETER_UNKNOWN(IParameterChanges)
    std::array<ParamQueue, 128> values;
    int32 count = 0,maximumOffset=255;
    int32 PLUGIN_API getParameterCount() override {
        return count;
    }
    IParamValueQueue *PLUGIN_API getParameterData(int32 i) override {
        return i >= 0 && i < count ? &values[i] : nullptr;
    }
    IParamValueQueue *PLUGIN_API addParameterData(const ParamID &id, int32 &index) override {
        for (index = 0; index < count; ++index)
            if (values[index].id == id)
                return &values[index];
        if (count == values.size())
            return nullptr;
        index = count++;
        values[index].reset(id,maximumOffset);
        return &values[index];
    }
};
#undef CW_PARAMETER_UNKNOWN
}
