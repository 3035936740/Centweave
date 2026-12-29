// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/DirectPluginThread.h"
#include "instruments/IInstrument.h"
#include <new>
namespace cw {
#ifdef _WIN64
// Keep the concrete native type (including its pitch and restart interfaces).
// Only SDK control calls cross threads. All note/transport/automation, audio
// port buffers, render and processing-thread stop calls are inherited as-is.
template<class Native>
class DirectPluginReceiver final : public Native,public DirectPluginOwner {
    // The application sends the entire caption (including font paths)
    // every frame, even when nothing changed or the editor is hidden.
    std::optional<PluginEditorAppearance> appliedAppearance_;
    // A native window may be inside a modal loop when the transport or PAT
    // checks it. Publish the last observation from the SDK owner.
    std::atomic<bool> visible_{false};
    void publishVisibility() noexcept {visible_.store(Native::editorVisible(),std::memory_order_release);}
    template<class... Args>
    DirectPluginReceiver(DirectPluginThread &thread,Args &&... args)
        :Native(std::forward<Args>(args)...),DirectPluginOwner(thread){}

public:
    // MSVC may dispatch destroying delete on a failed class allocation,
    // before Native (and hence thread_) exists. Use global placement new:
    // unwinding already destroys each fully constructed subobject. Only
    // release the raw storage on that path, never enter the SDK queue.
    template<class... Args>
    static std::unique_ptr<Native> create(DirectPluginThread &thread,Args &&... args){
        auto *storage=::operator new(sizeof(DirectPluginReceiver),std::align_val_t{alignof(DirectPluginReceiver)});
        try{
            return std::unique_ptr<Native>(::new(storage) DirectPluginReceiver(thread,std::forward<Args>(args)...));
        }catch(...){
            DirectPluginReceiver::operator delete(storage);
            throw;
        }
    }
    // Fully constructed receivers must still be destroyed on their SDK thread.
    static void operator delete(void *ptr) noexcept {
        ::operator delete(ptr,std::align_val_t{alignof(DirectPluginReceiver)});
    }
    static void operator delete(DirectPluginReceiver *ptr,std::destroying_delete_t) noexcept {
        auto &owner=ptr->thread_;
        owner.invoke([ptr]{
            std::destroy_at(ptr);
            DirectPluginReceiver::operator delete(static_cast<void *>(ptr));
        });
    }

    std::vector<PluginParameter> parameters() override {
        return thread_.invoke([&]{return Native::parameters();});
    }
    std::vector<PluginParameter> projectParameters() override {
        return thread_.invoke([&]{return Native::projectParameters();});
    }
    std::vector<PluginParameter> parameterSnapshot() override {
        return thread_.invoke([&]{return Native::parameterSnapshot();});
    }
    std::vector<std::uint32_t> playbackParameterIds() override {
        return thread_.invoke([&]{return Native::playbackParameterIds();});
    }
    std::vector<PlaybackParameterValue> playbackParameterValues() override {
        // A stopped seek needs the current processor values. Waiting for a
        // native window to finish unrelated work can add a whole GUI frame
        // or more. Only adapters with a synchronized processor getter opt in.
        if constexpr(requires(const Native &n){n.canReadProcessorValues();})
            if(Native::canReadProcessorValues())return Native::playbackParameterValues();
        return thread_.invoke([&]{return Native::playbackParameterValues();});
    }
    std::vector<PluginParameter> displayParameters(bool live,const KeepHiddenPluginParameter &keep) override {
        if(DirectPluginThread::current()==&thread_)return Native::displayParameters(live,keep);
        std::vector<PluginParameter> values;
        readDisplay(*this,live,keep,values);
        return values;
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double value) override {
        return thread_.invoke([&]{return Native::applyProjectParameter(id,value);});
    }
    std::vector<std::uint8_t> saveState() override {
        return thread_.invoke([&]{return Native::saveState();});
    }
    void flushRestoredParameterEdits() override {
        thread_.invoke([&]{Native::flushRestoredParameterEdits();});
    }
    void loadState(const std::vector<std::uint8_t> &state) override {
        thread_.invoke([&]{Native::loadState(state);});
    }
    void loadStateWithAudioConfiguration(const std::vector<std::uint8_t> &state,std::uint32_t config) override {
        thread_.invoke([&]{Native::loadStateWithAudioConfiguration(state,config);});
    }
    void setOfflineRender(bool offline) override {
        thread_.invoke([&]{Native::setOfflineRender(offline);});
    }
    void setMidiControlPreparation(bool enabled) override {
        // The VST3 baseline map queries its controller. This is stopped
        // preparation only. Leave realtime CC dispatch on the audio thread.
        if constexpr(!std::is_same_v<decltype(&Native::setMidiControlPreparation),
                                     decltype(&IInstrument::setMidiControlPreparation)>)
            thread_.invoke([&]{Native::setMidiControlPreparation(enabled);});
    }
    void preparePedalPitchReserve() override {
        thread_.invoke([&]{Native::preparePedalPitchReserve();});
    }
    bool configureMpeOutput(MpeOutputConfig output) override {
        return thread_.invoke([&]{return Native::configureMpeOutput(output);});
    }
    bool configureProjectMidiSource(unsigned channel,bool all) override {
        return thread_.invoke([&]{return Native::configureProjectMidiSource(channel,all);});
    }
    bool refreshStoppedMetadata(bool keep) override {
        return thread_.invoke([&]{return Native::refreshStoppedMetadata(keep);});
    }
    std::optional<std::uint32_t> announcedRestartLatency() const override {
        return thread_.invoke([&]{return Native::announcedRestartLatency();});
    }
    std::optional<std::uint32_t> tailFrames() const override {
        // A stopped PAT handoff needs the layout now. Adapters without a
        // tail query (VST2) inherit the constant answer from IInstrument.
        // Don't wait for their SDK window to dispatch unrelated messages.
        if constexpr(std::is_same_v<decltype(&Native::tailFrames),decltype(&IInstrument::tailFrames)>)
            return IInstrument::tailFrames();
        else return thread_.invoke([&]{return Native::tailFrames();});
    }
    void mainThreadTick() override {
        const bool routine=DirectPluginThread::routineEditorFrame();
        if(DirectPluginThread::current()!=&thread_){
            if(feedbackQueued_.load(std::memory_order_acquire)){
                if(routine)return;
                // Explicit ticks must observe completed editor work even when
                // the callback has already consumed its pending flags.
                thread_.invoke([]{});
            }
            checkFeedback();
        }
        // Headless receivers often have no work. Poll only atomic flags here.
        // Keep servicing attached windows, requests from the processor and
        // the transition from a visible editor to a closed one.
        if constexpr(requires(const Native &source){source.needsEditorIdle();}){
            if(!visible_.load(std::memory_order_acquire)){
                if(!Native::needsEditorIdle())return;
                if constexpr(requires(Native &source){source.feedbackOnly();source.pumpFeedback();})
                    if(routine && Native::feedbackOnly()){
                        queueFeedback([this]{Native::pumpFeedback();});
                        return;
                    }
            }
        }
        // Even effEditIdle can enter a modal loop after the owner claims it.
        // A routine tick must never borrow the application thread's stack.
        const auto tick=[this]{Native::mainThreadTick();publishVisibility();};
        if(routine)queueFeedback(tick);
        else thread_.invoke(tick);
    }
    PluginEditorOpenResult requestEditorOpen() noexcept override {
        using Result=PluginEditorOpenResult;
        if(opening_)return Result::Pending;
        try{
            opening_=std::make_shared<EditorRequest>(*this);
            thread_.submit([weak=std::weak_ptr{opening_}]{
                const auto request=weak.lock();
                if(!request || request->result.load()!=Result::Pending)return;
                bool opened=false;
                try{opened=request->plugin.showEditor();}catch(...){}
                auto expected=Result::Pending;
                if(!request->result.compare_exchange_strong(expected,opened?Result::Opened:Result::Failed)
                   && opened)request->plugin.hideEditor(); // Cancelled while opening.
            });
            return Result::Pending;
        }catch(...){opening_.reset();return Result::Failed;}
    }
    PluginEditorOpenResult pollEditorOpen() noexcept override {
        if(!opening_)return PluginEditorOpenResult::Failed;
        const auto result=opening_->result.load();
        if(result!=PluginEditorOpenResult::Pending)opening_.reset();
        return result;
    }
    void cancelEditorOpen() noexcept override {
        if(!opening_)return;
        const auto result=opening_->result.exchange(PluginEditorOpenResult::Failed);
        opening_.reset();
        if(result==PluginEditorOpenResult::Opened){
            try{hideEditor();}catch(...){}
        }
    }
    bool showEditor() override {
        if(DirectPluginThread::current()!=&thread_)opening_.reset();
        return thread_.invoke([&]{
            const bool opened=Native::showEditor();
            publishVisibility();
            return opened;
        });
    }
    void hideEditor() override {
        if(DirectPluginThread::current()!=&thread_)opening_.reset();
        thread_.invoke([&]{Native::hideEditor();publishVisibility();});
    }
    bool editorVisible() const noexcept override {
        return DirectPluginThread::current()==&thread_?Native::editorVisible():visible_.load(std::memory_order_acquire);
    }
    void setEditorAppearance(const PluginEditorAppearance &style) noexcept override {
        if(appliedAppearance_ && *appliedAppearance_==style)return;
        if(thread_.pollEditor([&]{Native::setEditorAppearance(style);}))appliedAppearance_=style;
    }
    void deferEditorParameter(std::uint32_t id) override {
        thread_.invoke([&]{Native::deferEditorParameter(id);});
    }
};
#endif
template<class T,class... Args> std::unique_ptr<T> makeNativeReceiver(Args &&... args){
#ifdef _WIN64
    if(auto *thread=DirectPluginThread::current())
        return DirectPluginReceiver<T>::create(*thread,std::forward<Args>(args)...);
#endif
    return std::make_unique<T>(std::forward<Args>(args)...);
}
}
