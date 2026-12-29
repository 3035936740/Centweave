// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Isolated plugin hosting uses Win32 shared memory, events and process handles.
// Other platforms report the feature as unavailable; in-process hosting still works.
#include "plugins/PluginWorker.h"
#include <stdexcept>
namespace cw {
namespace {
[[noreturn]] void unavailable() {
    throw std::runtime_error("Isolated plugin hosting is not available on this platform yet");
}
}
PluginWorkerAudioClient::GraphExitScope::GraphExitScope() noexcept=default;
PluginWorkerAudioClient::GraphExitScope::~GraphExitScope()=default;
std::size_t PluginWorkerAudioClient::GraphExitScope::pending() noexcept{return 0;}
struct PluginWorkerAudioClient::Impl {
    std::vector<PluginOutputBus> buses;
};
PluginWorkerAudioClient::Standby::Standby(const std::filesystem::path &,bool){unavailable();}
void PluginWorkerAudioClient::Standby::loadForInsert(const std::filesystem::path &,double,const std::atomic<bool> &){unavailable();}
void PluginWorkerAudioClient::Standby::loadPlugin(const std::filesystem::path &,double,int,const std::string &,
                                                  const PluginLoadStop &,std::string *){unavailable();}
void PluginWorkerAudioClient::Standby::loadPlaybackPlugin(const std::filesystem::path &,double,int,const std::string &,
                                                          const PluginLoadStop &,std::string *,std::uintptr_t){unavailable();}
bool PluginWorkerAudioClient::Standby::beginVst3Load(const std::filesystem::path &,double,int,const std::string &){return false;}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::Standby::pollVst3Load() noexcept{return Result::Failed;}
PluginWorkerAudioClient::Standby::~Standby()=default;
void PluginWorkerAudioClient::Standby::deferInputExit() noexcept {}
void PluginWorkerAudioClient::pollInputExits() noexcept {}
PluginWorkerAudioClient::PluginWorkerAudioClient(const std::filesystem::path &, const std::filesystem::path &, double, int, std::uint32_t,const std::string &,Standby *) {unavailable();}
PluginWorkerAudioClient::~PluginWorkerAudioClient() = default;
bool PluginWorkerAudioClient::submit(const worker::Wire &) {return false;}
bool PluginWorkerAudioClient::submit(const worker::RenderRequest &,const worker::RenderRequest *) {return false;}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::poll(float *, std::uint32_t &activeNotes) {activeNotes = 0;return Result::Failed;}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::wait(float *, std::uint32_t &activeNotes, std::uint32_t, worker::RestartNotification *, std::span<std::array<float,512>>,ReplaySuccessor *) {activeNotes = 0;return Result::Failed;}
void PluginWorkerAudioClient::publishRestart(worker::RestartNotification) noexcept {}
PluginWorkerAudioClient::Failure PluginWorkerAudioClient::failureReason() const {return Failure::TransportError;}
IsolatedStartupTiming PluginWorkerAudioClient::startupTiming() const noexcept {return {};}
std::uint32_t PluginWorkerAudioClient::audioSchedulingFlags() const {return 4;}
std::uint32_t PluginWorkerAudioClient::workerProcessId() const {return 0;}
std::vector<PluginParameter> PluginWorkerAudioClient::parameters() {unavailable();}
double PluginWorkerAudioClient::setParameter(std::uint32_t, double) {unavailable();}
std::vector<PluginParameter> PluginWorkerAudioClient::parameterSnapshot() const {return {};}
std::vector<PlaybackParameterValue> PluginWorkerAudioClient::playbackParameterValues() const {return {};}
std::vector<PluginParameter> PluginWorkerAudioClient::displayParameters(bool,const KeepHiddenPluginParameter &) {return {};}
bool PluginWorkerAudioClient::requestParameter(std::uint32_t, double, std::uint64_t) {return false;}
std::vector<MidiParameterValue> PluginWorkerAudioClient::pendingParameterValues() const {unavailable();}
std::string PluginWorkerAudioClient::saveProjectState(bool,bool) {unavailable();}
void PluginWorkerAudioClient::beginProjectStateCapture(bool,bool) {unavailable();}
std::optional<std::string> PluginWorkerAudioClient::pollProjectStateCapture(bool) {unavailable();}
std::string PluginWorkerAudioClient::finishProjectStateCapture() {unavailable();}
std::optional<std::uint32_t> PluginWorkerAudioClient::announcedRestartLatency() const {return {};}
void PluginWorkerAudioClient::loadProjectState(const std::string &) {unavailable();}
void PluginWorkerAudioClient::stopRemoteProcessing() {}
void PluginWorkerAudioClient::setOfflineRender(bool) {unavailable();}
bool PluginWorkerAudioClient::supportsPedalPitchReserve() const {return false;}
void PluginWorkerAudioClient::preparePedalPitchReserve() {unavailable();}
void PluginWorkerAudioClient::preparePitchOffline(unsigned) {unavailable();}
HostPitchStats PluginWorkerAudioClient::pitchStats() const noexcept {return {};}
const HostPitchVoices &PluginWorkerAudioClient::pitchVoices() const noexcept {
    static const HostPitchVoices empty;
    return empty;
}
bool PluginWorkerAudioClient::configureProjectMidiSource(unsigned,bool) {unavailable();}
PluginEditorOpenResult PluginWorkerAudioClient::requestEditorOpen() noexcept {return PluginEditorOpenResult::Unsupported;}
PluginEditorOpenResult PluginWorkerAudioClient::pollEditorOpen() noexcept {return PluginEditorOpenResult::Unsupported;}
std::string_view PluginWorkerAudioClient::editorOpenError() const noexcept {return {};}
void PluginWorkerAudioClient::cancelEditorOpen() noexcept {}
bool PluginWorkerAudioClient::showEditor() {return false;}
void PluginWorkerAudioClient::setEditorAppearance(const PluginEditorAppearance &) noexcept {}
PluginPresetAction PluginWorkerAudioClient::takePresetMenuRequest() noexcept {return PluginPresetAction::None;}
void PluginWorkerAudioClient::hideEditor() {}
bool PluginWorkerAudioClient::editorVisible() const noexcept{return false;}
bool PluginWorkerAudioClient::closeEditorWhileRendering(){return false;}
void PluginWorkerAudioClient::deferEditorParameter(std::uint32_t){unavailable();}
void PluginWorkerAudioClient::setEditorReadGuard(std::uint32_t) noexcept {}
bool PluginWorkerAudioClient::popPluginEdit(PluginEditEvent &) {return false;}
bool PluginWorkerAudioClient::takePluginEditOverflow() {return false;}
bool PluginWorkerAudioClient::takeStateDirty() {return false;}
bool PluginWorkerAudioClient::takeRestartRequest() {return false;}
bool PluginWorkerAudioClient::restartPending() const noexcept {return false;}
bool PluginWorkerAudioClient::confirmReplayControls(std::uint32_t) {return false;}
bool PluginWorkerAudioClient::deferredRestartPending() const noexcept {return false;}
void PluginWorkerAudioClient::allowDeferredClapRestart(){unavailable();}
unsigned PluginWorkerAudioClient::renderedFrames() const noexcept {return 0;}
bool PluginWorkerAudioClient::takeTailChange() {return false;}
bool PluginWorkerAudioClient::refreshStoppedMetadata(bool) {return false;}
bool PluginWorkerAudioClient::parameterGestureActive(std::uint32_t) const {return false;}
bool PluginWorkerAudioClient::supportsParameterAutomation(std::uint32_t) const {return false;}
bool PluginWorkerAudioClient::supportsLivePitch() const {return false;}
bool PluginWorkerAudioClient::usesGlobalPitchBendOnly() const {return false;}
bool PluginWorkerAudioClient::usesSharedMidiPitchBend() const {return false;}
bool PluginWorkerAudioClient::usesMidi2NotePitch() const {return false;}
bool PluginWorkerAudioClient::rasterToneNeedsPitchUpgrade() const {return false;}
bool PluginWorkerAudioClient::supportsMpeMasterPitch() const {return false;}
bool PluginWorkerAudioClient::reservesMpeDamperMembers() const {return false;}
bool PluginWorkerAudioClient::reservesMpeSostenutoMembers() const {return false;}
bool PluginWorkerAudioClient::defersMpeNoteOffForPedals() const {return false;}
bool PluginWorkerAudioClient::supportsMpeMasterExpression(bool) const {return false;}
bool PluginWorkerAudioClient::supportsPressure() const {return false;}
bool PluginWorkerAudioClient::supportsBrightness() const {return false;}
bool PluginWorkerAudioClient::supportsNotePan() const {return false;}
bool PluginWorkerAudioClient::midiMetadataValid() const {return false;}
std::optional<MpeOutputConfig> PluginWorkerAudioClient::mpeOutputConfiguration() const {return {};}
std::span<const PluginAudioConfiguration> PluginWorkerAudioClient::audioConfigurations() const {return {};}
std::optional<std::uint32_t> PluginWorkerAudioClient::audioConfiguration() const {return {};}
bool PluginWorkerAudioClient::configureMpeOutput(MpeOutputConfig) {return false;}
std::optional<MidiParameterMap> PluginWorkerAudioClient::midiParameterMap() const {return {};}
void PluginWorkerAudioClient::refreshMidiParameterMap() {}
MidiCCCapabilities PluginWorkerAudioClient::midiCCCapabilities() const {return {};}
bool PluginWorkerAudioClient::midiSysExTransportSupported() const {return false;}
MidiProgramCapabilities PluginWorkerAudioClient::midiProgramCapabilities() const {return {};}
std::uint32_t PluginWorkerAudioClient::midiNoteChannelMask() const {return 0;}
std::uint32_t PluginWorkerAudioClient::latencyFrames() const {return 0;}
std::optional<std::uint32_t> PluginWorkerAudioClient::tailFrames() const {return std::nullopt;}
const std::vector<PluginOutputBus> &PluginWorkerAudioClient::outputBusInfo() const {
    static const std::vector<PluginOutputBus> none;
    return none;
}
const std::vector<PluginInputBus> &PluginWorkerAudioClient::inputBusInfo() const {static const std::vector<PluginInputBus> empty;return empty;}
std::vector<PluginOutputBus> PluginWorkerAudioClient::portInfoWithNames(bool) const {return {};}
bool PluginWorkerAudioClient::copyOutputBus(std::size_t, float *, int) const {return false;}
void probePluginWorkerExpressionBurst(const std::filesystem::path &, const std::filesystem::path &) {unavailable();}
void probePluginWorkerMainStall(const std::filesystem::path &, const std::filesystem::path &) {unavailable();}
void probePluginWorkerAsync(const std::filesystem::path &, const std::filesystem::path &, bool, bool, bool) {unavailable();}
void probePluginWorkerRoundTrip(const std::filesystem::path &, const std::filesystem::path &, bool, int) {unavailable();}
void probePluginWorkerTimeout(const std::filesystem::path &, const std::filesystem::path &) {unavailable();}
int runPluginWorkerParentWait(const std::filesystem::path &) {return 2;}
void probePluginWorkerOrphan(const std::filesystem::path &, const std::filesystem::path &) {unavailable();}
int runPluginWorker(const std::filesystem::path &) {return 2;}
void probePluginWorker(const std::filesystem::path &, const std::filesystem::path &, bool, bool, bool) {unavailable();}
} // namespace cw
