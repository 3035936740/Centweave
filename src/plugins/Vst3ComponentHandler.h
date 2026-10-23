// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEditEvents.h"
#include <atomic>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cstring>
#include <pluginterfaces/vst/ivsteditcontroller.h>
namespace cw {
// Embedded host object: its lifetime is owned by the instrument, not reference counting.
class Vst3ComponentHandler final : public Steinberg::Vst::IComponentHandler, public Steinberg::Vst::IComponentHandler2 {
    std::atomic<Steinberg::uint32> refs_{1};
    std::atomic<bool> dirty_{false};
    std::atomic<bool> editorRequested_{false};
    std::thread::id uiThread_=std::this_thread::get_id();
    PluginEditEvents edits_;
    std::array<Steinberg::Vst::ParamID,128> active_{};
    unsigned activeCount_=0;
    std::uint64_t group_=0,nextGroup_=1,groupTime_=0;
    std::int64_t groupFrame_=-1;
    static std::uint64_t now(){return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    void report(PluginEditKind kind,Steinberg::Vst::ParamID id=0,double value=0){
        const auto stamp=group_?groupTime_:now();
        PluginEditEvent event{kind,id,value,stamp,group_};
        event.projectFrame=group_?groupFrame_:eventProjectFrame?eventProjectFrame(context,stamp):-1;
        edits_.push(event);
    }
public:
    bool popEdit(PluginEditEvent &event){return edits_.pop(event);}
    bool takeEditOverflow(){return edits_.takeOverflow();}
    void *context = nullptr;
    Steinberg::tresult (*parameterEdit)(void *, Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue) = nullptr;
    std::int64_t (*eventProjectFrame)(void *,std::uint64_t)=nullptr;
    void (*gestureChanged)(void *,Steinberg::Vst::ParamID,bool)=nullptr;
    bool (*parameterKnown)(void *,Steinberg::Vst::ParamID)=nullptr;
    Steinberg::tresult (*restart)(void *, Steinberg::int32) = nullptr;
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id, void **out) override {
        if (!out) return Steinberg::kInvalidArgument;
        *out=nullptr;
        if (!std::memcmp(id,Steinberg::Vst::IComponentHandler_iid,16) || !std::memcmp(id,Steinberg::FUnknown_iid,16))
            *out=static_cast<Steinberg::Vst::IComponentHandler *>(this);
        else if (!std::memcmp(id,Steinberg::Vst::IComponentHandler2_iid,16))
            *out=static_cast<Steinberg::Vst::IComponentHandler2 *>(this);
        else return Steinberg::kNoInterface;
        addRef();return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API addRef() override {return ++refs_;}
    Steinberg::uint32 PLUGIN_API release() override {return --refs_;}
    Steinberg::tresult PLUGIN_API beginEdit(Steinberg::Vst::ParamID id) override {
        if(std::this_thread::get_id()!=uiThread_ || !context || !parameterKnown || !parameterKnown(context,id))return Steinberg::kResultFalse;
        if(activeCount_==active_.size() || std::find(active_.begin(),active_.begin()+activeCount_,id)!=active_.begin()+activeCount_)return Steinberg::kResultFalse;
        active_[activeCount_++]=id;if(gestureChanged)gestureChanged(context,id,true);report(PluginEditKind::Begin,id);return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API endEdit(Steinberg::Vst::ParamID id) override {
        if(std::this_thread::get_id()!=uiThread_)return Steinberg::kResultFalse;
        auto found=std::find(active_.begin(),active_.begin()+activeCount_,id);
        if(found==active_.begin()+activeCount_)return Steinberg::kResultFalse;
        *found=active_[--activeCount_];if(gestureChanged)gestureChanged(context,id,false);report(PluginEditKind::End,id);return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API performEdit(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) override {
        if(std::this_thread::get_id()!=uiThread_ || !context || !parameterEdit)return Steinberg::kResultFalse;
        const auto result=parameterEdit(context,id,value);
        if(result==Steinberg::kResultOk)report(PluginEditKind::Value,id,value);
        return result;
    }
    Steinberg::tresult PLUGIN_API restartComponent(Steinberg::int32 flags) override {
        return context && restart ? restart(context,flags) : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API setDirty(Steinberg::TBool state) override {
        // A plugin's clean notification cannot erase already reported, unsaved changes.
        if(state) dirty_.store(true);
        return Steinberg::kResultOk;
    }
    bool takeDirty() {return dirty_.exchange(false);}
    // Defer native window creation to the host main thread; repeated requests coalesce.
    bool takeEditorRequest() {return editorRequested_.exchange(false);}
    Steinberg::tresult PLUGIN_API requestOpenEditor(Steinberg::FIDString name) override {
        if(name && std::strcmp(name,"editor")) return Steinberg::kInvalidArgument;
        editorRequested_.store(true);return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API startGroupEdit() override {
        if(std::this_thread::get_id()!=uiThread_ || group_)return Steinberg::kResultFalse;
        group_=nextGroup_++;groupTime_=now();groupFrame_=eventProjectFrame?eventProjectFrame(context,groupTime_):-1;report(PluginEditKind::GroupBegin);return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API finishGroupEdit() override {
        if(std::this_thread::get_id()!=uiThread_ || !group_)return Steinberg::kResultFalse;
        report(PluginEditKind::GroupEnd);group_=0;return Steinberg::kResultOk;
    }
};
}
