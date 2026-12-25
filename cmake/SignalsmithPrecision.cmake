# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Keep downloaded sources pristine. Both synthesis consumers use the same
# generated template definitions and backend to prevent ODR mismatches.
set(cw_stretch_original "${DEPS}/signalsmith-stretch/signalsmith-stretch.h")
file(SHA256 "${cw_stretch_original}" cw_stretch_sha)
if(NOT cw_stretch_sha STREQUAL "1188667959ac19dd40c0a6abbce694e44705615ec4f0e8db8af0f1cfb4c5dea7")
 message(FATAL_ERROR "Signalsmith precision patch requires the locked upstream header")
endif()
file(READ "${cw_stretch_original}" cw_stretch_header)
set(cw_stretch_old "std::abs(inputInterval - int(stft.defaultInterval())) > 1")
set(cw_stretch_new "inputInterval != int(stft.defaultInterval())")
string(FIND "${cw_stretch_header}" "${cw_stretch_old}" cw_stretch_match)
if(cw_stretch_match LESS 0)
 message(FATAL_ERROR "Signalsmith precision patch anchor missing")
endif()
string(REPLACE "${cw_stretch_old}" "${cw_stretch_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_stretch_seed_anchor "SignalsmithStretch(long seed) : randomEngine(seed) {}")
string(FIND "${cw_stretch_header}" "${cw_stretch_seed_anchor}" cw_stretch_seed_match)
if(cw_stretch_seed_match LESS 0)
 message(FATAL_ERROR "Signalsmith deterministic seek patch anchor missing")
endif()
string(REPLACE "${cw_stretch_seed_anchor}" "${cw_stretch_seed_anchor}\n\tvoid resetRandomSeed(long seed) { randomEngine.seed(seed); }" cw_stretch_header "${cw_stretch_header}")
file(READ "${DEPS}/signalsmith-stretch/LICENSE.txt" cw_stretch_license)
set(CW_PRECISE_STRETCH_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/generated/precise-stretch")
file(MAKE_DIRECTORY "${CW_PRECISE_STRETCH_INCLUDE}/signalsmith-stretch")
# The single-frame path operates on the selected ring directly. Retain the
# upstream bulk operations for seeks, synthesis and the differential reference.
set(cw_stft_original "${DEPS}/signalsmith-linear/stft.h")
file(SHA256 "${cw_stft_original}" cw_stft_sha)
if(NOT cw_stft_sha STREQUAL "20f3695bb8d162cf4b3f1aacdca477f0c8a301ffebd6fec53b437e9ce623462b")
 message(FATAL_ERROR "Signalsmith output patch requires the locked STFT header")
endif()
file(READ "${cw_stft_original}" cw_stft_header)
file(READ "${DEPS}/signalsmith-linear/LICENSE.txt" cw_stft_license)
set(cw_stft_consume [=[
Output output;

	template<class WriteSample>
	void consumeOutputSample(Output &ring, WriteSample writeSample) {
		const auto index = ring.pos;
		for (size_t c = 0; c < _synthesisChannels; ++c) {
			writeSample(c, ring.buffer[index + c*_blockSamples]/ring.windowProducts[index]);
		}
		for (size_t c = 0; c < _synthesisChannels; ++c) {
			ring.buffer[index + c*_blockSamples] = 0;
		}
		ring.windowProducts[index] = almostZero;
		if (++ring.pos >= _blockSamples) ring.pos = 0;
	}
]=])
string(REPLACE "Output output;" "${cw_stft_consume}" cw_stft_header "${cw_stft_header}")
string(REPLACE "\"./fft.h\"" "<signalsmith-linear/fft.h>" cw_stft_header "${cw_stft_header}")
set(cw_stft_snapshot [=[
Input input;

	void markCachedAnalysis(size_t samplesInPast) { _samplesSinceAnalysis = samplesInPast; }

	void copyInputTail(Input &target, const Input &source, size_t changed) const {
		if (changed >= _inputLengthSamples) {
			target = source;
			return;
		}
		const auto start = source.pos >= changed ? source.pos - changed
			: _inputLengthSamples - (changed - source.pos);
		if (target.pos != start) {
			target = source;
			return;
		}
		target.pos = source.pos;
		if (!changed) return;
		const auto first = std::min(changed, _inputLengthSamples - start);
		for (size_t c = 0; c < _analysisChannels; ++c) {
			const auto offset = c*_inputLengthSamples;
			const auto *from = source.buffer.data() + offset;
			auto *to = target.buffer.data() + offset;
			std::copy_n(from + start, first, to + start);
			if (first < changed) std::copy_n(from, changed - first, to);
		}
	}
	void refreshInputSnapshot(Input &snapshot, size_t changed) const {
		copyInputTail(snapshot, input, changed);
	}
]=])
string(REPLACE "Input input;" "${cw_stft_snapshot}" cw_stft_header "${cw_stft_header}")
# Voices with an identical seek can reuse the running STFT state. All
# destinations are already configured; transform plans stay with each voice.
set(cw_stft_copy_state [=[
void copyOnsetStateFrom(const DynamicSTFT &other, size_t inputAdvance) noexcept {
		copyInputTail(input, other.input, inputAdvance);
		output = other.output;
		std::copy(other.spectrumBuffer.begin(), other.spectrumBuffer.end(), spectrumBuffer.begin());
		// A scheduled inverse transform can have finished before its overlap step.
		std::copy(other.timeBuffer.begin(), other.timeBuffer.end(), timeBuffer.begin());
		_samplesSinceSynthesis = other._samplesSinceSynthesis;
		_samplesSinceAnalysis = other._samplesSinceAnalysis;
	}
	void markCachedAnalysis(size_t samplesInPast)]=])
string(REPLACE "void markCachedAnalysis(size_t samplesInPast)" "${cw_stft_copy_state}" cw_stft_header "${cw_stft_header}")
# The realtime scheduler can spread the unsplit FFT and overlap-add over
# separate deadlines. Bulk synthesis keeps its original per-channel order.
set(cw_synthesis_single [=[
	void synthesiseStep(size_t step) {
]=])
set(cw_synthesis_passes [=[
	size_t scheduledSynthesisSteps() const {
		return splitComputation ? synthesiseSteps() : 1 + 2*_synthesisChannels;
	}
	void scheduledSynthesisStep(size_t step) {
		if constexpr (splitComputation) {
			synthesiseStep(step);
		} else if (step == 0) {
			addWindowProduct();
		} else {
			--step;
			if (step%2 == 0) synthesiseTransform(step/2);
			else synthesiseOverlap(step/2);
		}
	}
	void synthesiseStep(size_t step) {
]=])
string(FIND "${cw_stft_header}" "${cw_synthesis_single}" cw_synthesis_found)
if(cw_synthesis_found LESS 0)
 message(FATAL_ERROR "Signalsmith synthesis pass anchor missing")
endif()
string(REPLACE "${cw_synthesis_single}" "${cw_synthesis_passes}" cw_stft_header "${cw_stft_header}")
set(cw_synthesis_old [=[
		auto *spectrumPtr = spectrum(channel);
		if (unpacked && step == 0) { // re-pack
			spectrumPtr[0].imag(spectrumPtr[_fftBins - 1].real());
		}

		if (splitComputation) {
			if (step < fftSteps) {
				fft.ifft(step, spectrumPtr, timeBuffer.data());
				return;
			}
		} else {
			fft.ifft(spectrumPtr, timeBuffer.data());
		}
		
		// extra step after each channel's FFT
]=])
set(cw_synthesis_new [=[
		if constexpr (splitComputation) {
			auto *spectrumPtr = spectrum(channel);
			if (unpacked && step == 0) spectrumPtr[0].imag(spectrumPtr[_fftBins - 1].real());
			if (step < fftSteps) {
				fft.ifft(step, spectrumPtr, timeBuffer.data());
				return;
			}
		} else {
			synthesiseTransform(channel);
		}
		synthesiseOverlap(channel);
	}

private:
	void synthesiseTransform(size_t channel) {
		auto *spectrumPtr = spectrum(channel);
		if constexpr (unpacked) spectrumPtr[0].imag(spectrumPtr[_fftBins - 1].real());
		fft.ifft(spectrumPtr, timeBuffer.data());
	}
	void synthesiseOverlap(size_t channel, Sample *time = nullptr) {
		if (!time) time = timeBuffer.data();
]=])
string(FIND "${cw_stft_header}" "${cw_synthesis_old}" cw_synthesis_found)
if(cw_synthesis_found LESS 0)
 message(FATAL_ERROR "Signalsmith overlap pass anchor missing")
endif()
string(REPLACE "${cw_synthesis_old}" "${cw_synthesis_new}" cw_stft_header "${cw_stft_header}")
string(REPLACE "#define COMPAT_SPELLING(name, alt)" "public:\n#define COMPAT_SPELLING(name, alt)" cw_stft_header "${cw_stft_header}")
# Keep one overlap loop for local and worker output. The worker's buffer
# is leased until the last use of its samples in this pass.
string(REPLACE "hookTimeOutput(hookContext, channel, timeBuffer.data()," "hookTimeOutput(hookContext, channel, time,"
 cw_stft_header "${cw_stft_header}")
string(REPLACE "buffer[bi] += timeBuffer[ti]*w;" "buffer[bi] += time[ti]*w;"
 cw_stft_header "${cw_stft_header}")
# The experimental worker gets a private copy after band prediction.
# The original per-channel scratch remains the non-blocking fallback.
set(cw_inverse_support [=[
#ifdef CW_TEMPO_INVERSE_WORKER
	::cw::TempoInverseJobs inverseJobs;
	void setInverseWorker(::cw::TempoInverseWorker *worker) noexcept { inverseJobs.attach(worker); }
	void queueInverseTransforms() noexcept {
		if constexpr (std::is_same_v<Sample,float> && !splitComputation && modified) {
			for (size_t channel = 0; channel < _synthesisChannels; ++channel)
				inverseJobs.submit(unsigned(channel), spectrum(channel));
		}
	}
	void cancelInverseTransforms() noexcept { inverseJobs.cancel(); }
#endif
	size_t scheduledSynthesisSteps() const {
]=])
string(REPLACE "size_t scheduledSynthesisSteps() const {" "${cw_inverse_support}" cw_stft_header "${cw_stft_header}")
set(cw_inverse_at_deadline [=[
			const auto channel = step/2;
			if (step%2 == 0) {
#ifdef CW_TEMPO_INVERSE_WORKER
				if constexpr (std::is_same_v<Sample,float> && modified)
					if (inverseJobs.pending(unsigned(channel))) return;
#endif
				synthesiseTransform(channel);
				return;
			}
#ifdef CW_TEMPO_INVERSE_WORKER
			if constexpr (std::is_same_v<Sample,float> && modified) {
				if (inverseJobs.pending(unsigned(channel))) {
					if (inverseJobs.consume(unsigned(channel), [this, channel](float *time) {
						synthesiseOverlap(channel, time);
					})) return;
					synthesiseTransform(channel);
				}
			}
#endif
			synthesiseOverlap(channel);
]=])
string(REPLACE "if (step%2 == 0) synthesiseTransform(step/2);\n\t\t\telse synthesiseOverlap(step/2);"
 "${cw_inverse_at_deadline}" cw_stft_header "${cw_stft_header}")
string(REPLACE "void reset(Sample productWeight=1) {" [=[
void reset(Sample productWeight=1) {
#ifdef CW_TEMPO_INVERSE_WORKER
		cancelInverseTransforms();
#endif]=] cw_stft_header "${cw_stft_header}")
string(PREPEND cw_stft_header [=[
#ifdef CW_TEMPO_INVERSE_WORKER
#include "engine/TempoInverseWorker.h"
#endif
]=])
file(WRITE "${CW_PRECISE_STRETCH_INCLUDE}/signalsmith-stretch/cw-stft.h"
 "/*\n${cw_stft_license}\nCentweave local changes: incremental input snapshots, direct single-frame output, separate scheduled synthesis passes, and bounded onset-state copying.\n*/\n${cw_stft_header}")
string(REPLACE "\"signalsmith-linear/stft.h\"" "\"signalsmith-stretch/cw-stft.h\"" cw_stretch_header "${cw_stretch_header}")
# Fractional interpolation of complex bins biases the mapped phase advance.
# Measure the nearest source bin's instantaneous frequency, map that frequency,
# and retain the original prediction magnitude. Silence/invalid bins fall back.
set(cw_stretch_phase_anchor [=[Complex freqTwist = _impl::mul<true>(prediction.input, prevInput);]=])
string(FIND "${cw_stretch_header}" "${cw_stretch_phase_anchor}" cw_stretch_phase_match)
if(cw_stretch_phase_match LESS 0)
 message(FATAL_ERROR "Signalsmith mapped-phase patch anchor missing")
endif()
set(cw_stretch_phase_new [=[Complex freqTwist = _impl::mul<true>(prediction.input, prevInput);
                if (blockProcess.mappedFrequencies && lowIndex >= 0 && lowIndex + 1 < bands) {
                    int nearest = fracIndex < Sample(0.5) ? lowIndex : lowIndex + 1;
                    auto &point = bins[nearest];
                    if (_impl::norm(point.input) > noiseFloor && _impl::norm(point.prevInput) > noiseFloor) {
                        Complex residual = _impl::mul<true>(point.input, point.prevInput);
                        Sample instantaneous = bandToFreq(Sample(nearest)) + std::arg(residual)/(Sample(2*M_PI)*stft.defaultInterval());
                        if (instantaneous >= 0 && instantaneous <= Sample(0.5)) {
                            Sample phaseAdvance = (mapFreq(instantaneous) - bandToFreq(Sample(b)))*Sample(2*M_PI)*stft.defaultInterval();
                            freqTwist = std::polar(std::sqrt(_impl::norm(freqTwist)), phaseAdvance);
                        }
                    }
                }
]=])
string(REPLACE "${cw_stretch_phase_anchor}" "${cw_stretch_phase_new}" cw_stretch_header "${cw_stretch_header}")
# Keep the same corrected phase algorithm in a separate namespace for the
# reset/floor optimization differential tests. This is not an upstream baseline.
string(REPLACE "SIGNALSMITH_STRETCH_H" "CW_REFERENCE_STRETCH_H" cw_stretch_reference "${cw_stretch_header}")
string(REPLACE "namespace signalsmith { namespace stretch {" "namespace cw_stretch_reference { namespace stretch {" cw_stretch_reference "${cw_stretch_reference}")
file(WRITE "${CW_PRECISE_STRETCH_INCLUDE}/reference-stretch.h"
 "/*\n${cw_stretch_license}\nCentweave test reference: exact interval reanalysis, deterministic seek seed and mapped phase correction; original reset/floor paths.\n*/\n${cw_stretch_reference}")
# A reset clears all spectral history. A subsequent full, exactly silent seek
# can use the existing silence path immediately, with steady zero-history
# window normalisation. Partial seeks and any processing invalidate this state.
set(cw_stretch_seek_begin "\ttemplate<class Inputs>\n\tvoid seek(Inputs &&inputs, int inputSamples, double playbackRate) {")
string(FIND "${cw_stretch_header}" "${cw_stretch_seek_begin}" cw_stretch_seek_first)
string(FIND "${cw_stretch_header}" "\n\tint seekLength() const" cw_stretch_seek_last)
if(cw_stretch_seek_first LESS 0 OR cw_stretch_seek_last LESS cw_stretch_seek_first)
 message(FATAL_ERROR "Signalsmith silent-seek patch anchor missing")
endif()
math(EXPR cw_stretch_seek_size "${cw_stretch_seek_last}-${cw_stretch_seek_first}")
string(SUBSTRING "${cw_stretch_header}" ${cw_stretch_seek_first} ${cw_stretch_seek_size} cw_stretch_seek_old)
set(cw_stretch_seek_new "${cw_stretch_seek_old}")
string(REPLACE "Sample totalEnergy = 0;" "Sample totalEnergy = 0;\n\t\tbool zeroHistory = true;" cw_stretch_seek_new "${cw_stretch_seek_new}")
string(REPLACE "Sample s = inputChannel[i];" "Sample s = inputChannel[i];\n\t\t\t\tzeroHistory = zeroHistory && (s == 0);" cw_stretch_seek_new "${cw_stretch_seek_new}")
string(REPLACE "stft.moveInput(tmpProcessBuffer.size());"
 "if (freshReset && zeroHistory && inputSamples >= seekLength()) {\n\t\t\tstft.reset(1);\n\t\t\tstft.moveInput(tmpProcessBuffer.size());\n\t\t\tstashedInput = stft.input;\n\t\t\tstashedOutput = stft.output;\n\t\t\tsilenceCounter = 2*stft.blockSamples();\n\t\t\tsilenceFirst = true;\n\t\t} else {\n\t\t\tstft.moveInput(tmpProcessBuffer.size());\n\t\t}\n\t\tfreshReset = false;"
 cw_stretch_seek_new "${cw_stretch_seek_new}")
string(REPLACE "${cw_stretch_seek_old}" "${cw_stretch_seek_new}" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "\t\tsilenceCounter = 0;\n\t\tdidSeek = false;" "\t\tsilenceCounter = 0;\n\t\tfreshReset = true;\n\t\tdidSeek = false;" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "\tsize_t silenceCounter = 0;" "\tbool freshReset = false;\n\tsize_t silenceCounter = 0;" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "void process(Inputs &&inputs, int inputSamples, Outputs &&outputs, int outputSamples) {" "void process(Inputs &&inputs, int inputSamples, Outputs &&outputs, int outputSamples) {\n\t\tfreshReset = false;" cw_stretch_header "${cw_stretch_header}")
set(cw_stretch_index_anchor "namespace _impl {")
string(FIND "${cw_stretch_header}" "${cw_stretch_index_anchor}" cw_stretch_index_match)
if(cw_stretch_index_match LESS 0)
 message(FATAL_ERROR "Signalsmith floor-index patch anchor missing")
endif()
# As with the original floor-to-int cast, callers must supply a finite value
# whose floor is representable as int. Correct truncation toward zero for
# negative nonintegers; no approximation or frequency quantisation is used.
string(REPLACE "${cw_stretch_index_anchor}"
 "${cw_stretch_index_anchor}\n\ttemplate<typename V>\n\tstatic int floorIndex(V value) {\n\t\tint index = static_cast<int>(value);\n\t\tif (index == 0) {\n\t\t\t// DAZ must not erase the sign/nonzero status of negative subnormals.\n\t\t\tif constexpr (std::is_same<V, float>::value) return std::bit_cast<std::uint32_t>(value) > 0x80000000u ? -1 : 0;\n\t\t\telse if constexpr (std::is_same<V, double>::value) return std::bit_cast<std::uint64_t>(value) > 0x8000000000000000ull ? -1 : 0;\n\t\t\telse return static_cast<int>(std::floor(value));\n\t\t}\n\t\treturn index - (V(index) > value);\n\t}\n"
 cw_stretch_header "${cw_stretch_header}")
foreach(cw_stretch_index IN ITEMS "static_cast<int>(std::floor(inputIndex))" "std::floor(inputIndex)" "static_cast<int>(std::floor(mapPoint.inputBin))" "std::floor(band)")
 string(FIND "${cw_stretch_header}" "${cw_stretch_index}" cw_stretch_index_match)
 if(cw_stretch_index_match LESS 0)
  message(FATAL_ERROR "Signalsmith floor-index use anchor missing: ${cw_stretch_index}")
 endif()
 if(cw_stretch_index MATCHES "mapPoint")
  set(cw_stretch_index_new "_impl::floorIndex(mapPoint.inputBin)")
 elseif(cw_stretch_index MATCHES "band")
  set(cw_stretch_index_new "_impl::floorIndex(band)")
 else()
  set(cw_stretch_index_new "_impl::floorIndex(inputIndex)")
 endif()
 string(REPLACE "${cw_stretch_index}" "${cw_stretch_index_new}" cw_stretch_header "${cw_stretch_header}")
endforeach()
# Identical stereo source PCM can reuse only its input-side work. Retain
# both synthesis channels, energy sums, phase locking and output histories.
# The independent reference above keeps the original two-channel processing.
set(cw_shared_seed "void resetRandomSeed(long seed) { randomEngine.seed(seed); }")
string(REPLACE "${cw_shared_seed}" "${cw_shared_seed}\n\t// Caller guarantees bit-identical input channels for this configuration.\n\tvoid setIdenticalInputChannels(bool value) { identicalInputChannels = value && channels > 1; }"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "_splitComputation = splitComputation;" "_splitComputation = splitComputation;\n\t\tidenticalInputChannels = false;"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "std::vector<Band> _channelBands;" "std::vector<Band> _channelBands;\n\tbool identicalInputChannels = false;"
 cw_stretch_header "${cw_stretch_header}")

string(REPLACE "stft.analyseStep(step, stft.defaultInterval());" "analyseInputStep(step, stft.defaultInterval());"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "stft.analyseStep(step);" "analyseInputStep(step);"
 cw_stretch_header "${cw_stretch_header}")
set(cw_shared_analysis [=[
    void analyseInputStep(size_t step, size_t past=0) {
        // DynamicSTFT here uses an unsplit FFT, so one step is one channel.
        auto *spectrum = stft.spectrum(step);
        if (silentPort(step)) {
            std::fill_n(spectrum, bands, Complex{});
            return;
        }
        if (duplicateRight(step)) {
            std::copy_n(stft.spectrum(step-1), bands, spectrum);
            return;
        }
        if (identicalInputChannels && step > 0) {
            std::copy_n(stft.spectrum(0), bands, spectrum);
            return;
        }
        const bool share = sourceAnalysis && blockProcess.sourceHistory >= stft.blockSamples() + past;
        const auto key = blockProcess.sourceEnd - std::int64_t(past);
        if (share && sourceAnalysis(analysisContext, key, step, spectrum, bands, false)) {
            stft.markCachedAnalysis(past);
            ++sourceAnalysisHits;
            return;
        }
        stft.analyseStep(step, past);
        if (share) sourceAnalysis(analysisContext, key, step, spectrum, bands, true);
    }

]=])
string(FIND "${cw_stretch_header}" "void processSpectrum(size_t step) {" cw_shared_match)
if(cw_shared_match LESS 0)
 message(FATAL_ERROR "Signalsmith shared-input analysis anchor missing")
endif()
string(REPLACE "void processSpectrum(size_t step) {" "${cw_shared_analysis}void processSpectrum(size_t step) {"
 cw_stretch_header "${cw_stretch_header}")
set(cw_stretch_output_old [=[
			if (_splitComputation) stashedOutput.swap(stft.output);
			for (int c = 0; c < channels; ++c) {
				auto &&outputChannel = outputs[c];
				Sample v = 0;
				stft.readOutput(c, 1, &v);
				outputChannel[outputIndex] = v;
			}
			stft.moveOutput(1);
			if (_splitComputation) stashedOutput.swap(stft.output);
]=])
string(FIND "${cw_stretch_header}" "${cw_stretch_output_old}" cw_stretch_output_match)
if(cw_stretch_output_match LESS 0)
 message(FATAL_ERROR "Signalsmith single-frame output anchor missing")
endif()
set(cw_stretch_output_new [=[
			if (_splitComputation) {
				for (int c = 0; c < channels; ++c) {
					outputs[c][outputIndex] = splitOutput[c*stft.defaultInterval() + splitOutputRead];
				}
				++splitOutputRead;
			} else {
				stft.consumeOutputSample(stft.output, [&](size_t c, Sample sample) {
					outputs[int(c)][outputIndex] = sample;
				});
			}
]=])
string(REPLACE "${cw_stretch_output_old}" "${cw_stretch_output_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_stretch_stash_old "typename STFT::Output stashedOutput;")
string(FIND "${cw_stretch_header}" "${cw_stretch_stash_old}" cw_stretch_stash_match)
if(cw_stretch_stash_match LESS 0)
 message(FATAL_ERROR "Signalsmith split output stash anchor missing")
endif()
set(cw_stretch_stash_new [=[
std::vector<Sample> splitOutput;
	size_t splitOutputRead = 0;
	void stashSplitOutput() {
		if (!_splitComputation) return;
		const auto frames = stft.defaultInterval();
		splitOutput.resize(frames*channels);
		for (int c = 0; c < channels; ++c) {
			stft.readOutput(c, frames, splitOutput.data() + c*frames);
		}
		splitOutputRead = 0;
	}
]=])
string(REPLACE "${cw_stretch_stash_old}" "${cw_stretch_stash_new}" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "stashedOutput = stft.output;" "stashSplitOutput();" cw_stretch_header "${cw_stretch_header}")
# Schedule independent preliminary bins in smaller units. Keep all bins of
# channel 0 ahead of channel 1, which may reuse its input twists.
set(cw_prediction_schedule_old "processSpectrumSteps += channels; // preliminary phase-vocoder prediction")
set(cw_prediction_schedule_new "processSpectrumSteps += channels*blockProcess.preliminaryPieces; // preliminary phase-vocoder prediction")
string(REPLACE "${cw_prediction_schedule_old}" "${cw_prediction_schedule_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_prediction_old [=[
		// Preliminary output prediction from phase-vocoder
		if (step < size_t(channels)) {
			int c = int(step);
			Band *bins = bandsForChannel(c);
			auto *predictions = predictionsForChannel(c);
			for (int b = 0; b < bands; ++b) {
]=])
set(cw_prediction_new [=[
		// Preliminary output prediction from phase-vocoder
		const auto pieces = blockProcess.preliminaryPieces;
		const auto preliminarySteps = size_t(channels)*pieces;
		if (step < preliminarySteps) {
			const int c = int(step/pieces);
			const auto piece = step%pieces;
			Band *bins = bandsForChannel(c);
			auto *predictions = predictionsForChannel(c);
			const int startB = int(bands*piece/pieces), endB = int(bands*(piece + 1)/pieces);
			for (int b = startB; b < endB; ++b) {
]=])
string(FIND "${cw_stretch_header}" "${cw_prediction_old}" cw_prediction_match)
if(cw_prediction_match LESS 0)
 message(FATAL_ERROR "Signalsmith preliminary scheduling anchor missing")
endif()
string(REPLACE "${cw_prediction_old}" "${cw_prediction_new}" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "step -= channels;\n\n\t\tif (step < splitMainPrediction)" "step -= preliminarySteps;\n\n\t\tif (step < splitMainPrediction)"
 cw_stretch_header "${cw_stretch_header}")
# A live pitch edit takes effect at the next spectral hop, so one in-flight
# hop cannot mix bins calculated using different numeric pitch settings.
string(REPLACE "Sample timeFactor;\n\t} blockProcess;" "Sample timeFactor;\n\t\tsize_t preliminaryPieces = 1;\n\t} blockProcess;"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "blockProcess.mappedFrequencies = customFreqMap || freqMultiplier != 1;"
 "blockProcess.preliminaryPieces = _splitComputation && !customFreqMap ? 4 : 1;\n\t\t\t\tif (blockProcess.preliminaryPieces > 1) {\n\t\t\t\t\tfreqMultiplier = requestedMultiplier;\n\t\t\t\t\tfreqTonalityLimit = requestedTonalityLimit;\n\t\t\t\t}\n\t\t\t\tblockProcess.mappedFrequencies = customFreqMap || freqMultiplier != 1;"
 cw_stretch_header "${cw_stretch_header}")
set(cw_pitch_set_old [=[
	void setTransposeFactor(Sample multiplier, Sample tonalityLimit=0) {
		freqMultiplier = multiplier;
]=])
set(cw_pitch_set_new [=[
	void setTransposeFactor(Sample multiplier, Sample tonalityLimit=0) {
		requestedMultiplier = multiplier;
		requestedTonalityLimit = tonalityLimit > 0 ? tonalityLimit/std::sqrt(multiplier) : Sample(1);
		if (_splitComputation) {
			customFreqMap = nullptr;
			return;
		}
		freqMultiplier = multiplier;
]=])
string(FIND "${cw_stretch_header}" "${cw_pitch_set_old}" cw_pitch_set_match)
if(cw_pitch_set_match LESS 0)
 message(FATAL_ERROR "Signalsmith pitch scheduling anchor missing")
endif()
string(REPLACE "${cw_pitch_set_old}" "${cw_pitch_set_new}" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "Sample freqMultiplier = 1, freqTonalityLimit = 0.5;"
 "Sample freqMultiplier = 1, freqTonalityLimit = 0.5;\n\tSample requestedMultiplier = 1, requestedTonalityLimit = 0.5;"
 cw_stretch_header "${cw_stretch_header}")
# Contiguous const-float input already has the layout writeInput expects.
# Keep the scratch path for generic upstream input adapters.
set(cw_history_copy_old [=[
			tmpProcessBuffer.resize(length);
			int offset = toIndex - length;
			for (int c = 0; c < channels; ++c) {
				auto &&inputBuffer = inputs[c];
				for (int i = 0; i < length; ++i) {
					tmpProcessBuffer[i] = inputBuffer[i + offset];
				}
				stft.writeInput(c, length, tmpProcessBuffer.data());
			}
]=])
set(cw_history_copy_new [=[
			int offset = toIndex - length;
			if constexpr (std::is_same<typename std::decay<decltype(inputs[0])>::type, const Sample *>::value) {
				for (int c = 0; c < channels; ++c) {
					stft.writeInput(c, length, inputs[c] + offset);
				}
			} else {
				tmpProcessBuffer.resize(length);
				for (int c = 0; c < channels; ++c) {
					auto &&inputBuffer = inputs[c];
					for (int i = 0; i < length; ++i) {
						tmpProcessBuffer[i] = inputBuffer[i + offset];
					}
					stft.writeInput(c, length, tmpProcessBuffer.data());
				}
			}
]=])
string(FIND "${cw_stretch_header}" "${cw_history_copy_old}" cw_history_copy_match)
if(cw_history_copy_match LESS 0)
 message(FATAL_ERROR "Signalsmith input history copy anchor missing")
endif()
string(REPLACE "${cw_history_copy_old}" "${cw_history_copy_new}" cw_stretch_header "${cw_stretch_header}")
# The analysis input must remain stable while the live ring advances. At the
# next hop refresh only the contiguous writes made since the last snapshot.
# Seek can rewrite the full ring and marks the next update as a full refresh.
set(cw_snapshot_hop [=[stashedInput = stft.input; // save the input state, since that's what we'll analyse later]=])
string(FIND "${cw_stretch_header}" "${cw_snapshot_hop}" cw_snapshot_match)
if(cw_snapshot_match LESS 0)
 message(FATAL_ERROR "Signalsmith analysis snapshot anchor missing")
endif()
string(REPLACE "${cw_snapshot_hop}" "stft.refreshInputSnapshot(stashedInput, changedInputFrames);
				changedInputFrames = 0;"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "stashedInput = stft.input;" "stashedInput = stft.input;
		changedInputFrames = 0;"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "typename STFT::Input stashedInput;" "typename STFT::Input stashedInput;
	size_t changedInputFrames = 0;"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "stft.moveInput(length);" "stft.moveInput(length);
			changedInputFrames = std::min(changedInputFrames + length, size_t(seekLength()) + 1);"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "didSeek = true;
		seekTimeFactor" "changedInputFrames = size_t(seekLength()) + 1;
		didSeek = true;
		seekTimeFactor"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "stft.reset(0.1f);" "stft.reset(0.1f);\n\t\tchangedInputFrames = size_t(seekLength()) + 1;"
 cw_stretch_header "${cw_stretch_header}")
set(cw_energy_scan_old [=[
				Sample maxEnergy = predictionsForChannel(0)[b].energy;
				for (int c = 1; c < channels; ++c) {
]=])
set(cw_energy_scan_new [=[
				Sample maxEnergy = predictionsForChannel(0)[b].energy;
				// Identical inputs have identical prediction energy; ties already pick channel zero.
				const int energyChannels = SharedChannel || identicalInputChannels ? 1 : channels;
				for (int c = 1; c < energyChannels; ++c) {
]=])
string(FIND "${cw_stretch_header}" "${cw_energy_scan_old}" cw_energy_scan_match)
if(cw_energy_scan_match LESS 0)
 message(FATAL_ERROR "Signalsmith identical input energy anchor missing")
endif()
string(REPLACE "${cw_energy_scan_old}" "${cw_energy_scan_new}" cw_stretch_header "${cw_stretch_header}")
# Unmapped preliminary bins already have a known index and zero fraction.
# Keep the interpolation arithmetic, including the high neighbour's zero pad.
set(cw_unmapped_preliminary_old [=[
			for (int b = startB; b < endB; ++b) {
				auto mapPoint = outputMap[b];
				int lowIndex = _impl::floorIndex(mapPoint.inputBin);
				Sample fracIndex = mapPoint.inputBin - lowIndex;
]=])
set(cw_unmapped_preliminary_new [=[
			auto predict = [&]<bool Mapped>() {
			for (int b = startB; b < endB; ++b) {
				auto mapPoint = Mapped ? outputMap[b] : PitchMapPoint{Sample(b), 1};
				int lowIndex = Mapped ? _impl::floorIndex(mapPoint.inputBin) : b;
				Sample fracIndex = Mapped ? mapPoint.inputBin - lowIndex : Sample(0);
				auto interpolate = [&]<auto member>() {
					if constexpr (Mapped) return getFractional<member>(c, lowIndex, fracIndex);
					else {
						using Value = std::remove_reference_t<decltype(bins[b].*member)>;
						const auto low = bins[b].*member;
						const auto high = (b + 1 < bands) ? bins[b + 1].*member : Value{};
						return low + (high - low)*fracIndex;
					}
				};
]=])
string(FIND "${cw_stretch_header}" "${cw_unmapped_preliminary_old}" cw_unmapped_preliminary_match)
if(cw_unmapped_preliminary_match LESS 0)
 message(FATAL_ERROR "Signalsmith unmapped preliminary prediction anchor missing")
endif()
string(REPLACE "${cw_unmapped_preliminary_old}" "${cw_unmapped_preliminary_new}" cw_stretch_header "${cw_stretch_header}")
foreach(member IN ITEMS inputEnergy input prevInput)
 string(REPLACE "getFractional<&Band::${member}>(c, lowIndex, fracIndex)" "interpolate.template operator()<&Band::${member}>()" cw_stretch_header "${cw_stretch_header}")
endforeach()
string(REPLACE "if (blockProcess.mappedFrequencies && lowIndex >= 0 && lowIndex + 1 < bands)"
 "if (Mapped && lowIndex >= 0 && lowIndex + 1 < bands)" cw_stretch_header "${cw_stretch_header}")
string(REPLACE "\n\t\t\t}\n\t\t\treturn;\n\t\t}\n\t\tstep -= preliminarySteps;"
 "\n\t\t\t}\n\t\t\t};\n\t\t\tif (blockProcess.mappedFrequencies) predict.template operator()<true>();\n\t\t\telse predict.template operator()<false>();\n\t\t\treturn;\n\t\t}\n\t\tstep -= preliminarySteps;"
 cw_stretch_header "${cw_stretch_header}")
# The other optimizations can still be tested bit-for-bit with batching disabled.
string(REPLACE "template<typename Sample=float, class RandomEngine=void>"
 "template<typename Sample=float, class RandomEngine=void, bool BatchMappedPhase=true>"
 cw_stretch_header "${cw_stretch_header}")
# Batch the expensive angle recovery and complex resynthesis on x64. Keep
# the scalar path for partial batches, custom maps, and near-edge decisions.
set(cw_mapped_phase_batch [=[
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchMappedPhase && std::is_same_v<Sample, float>) {
				// During priming, batch small mapped shifts at every playback speed.
				// The steady path keeps the existing speed-up scheduling.
				if (blockProcess.mappedFrequencies &&
				    (reusePrimingVerticalTwists || blockProcess.timeFactor < Sample(1)) && !customFreqMap &&
				    freqTonalityLimit >= Sample(0.5) && (!identicalInputChannels || c == 0) &&
				    freqMultiplier >= Sample(0.8908987f) && freqMultiplier <= Sample(1.1224621f)) {
					const auto interval = stft.defaultInterval();
					const auto stepRadians = Sample(2*M_PI)*interval;
					for (; startB + 4 <= endB; startB += 4) {
						cw::spectral::ComplexBatch residualInput{{1,1,1,1},{}}, twists, output;
						float sourceFreq[4]{}, outputFreq[4]{}, previousEnergy[4], currentEnergy[4];
						unsigned active = 0;
						for (int lane = 0; lane < 4; ++lane) {
							const int b = startB + lane;
							const auto point = outputMap[b];
							const int low = _impl::floorIndex(point.inputBin);
							const auto fraction = point.inputBin - low;
							const bool interior = low >= 0 && low + 1 < bands;
							auto &prediction = predictions[b];
							previousEnergy[lane] = prediction.energy;
							output.real[lane] = bins[b].output.real();
							output.imag[lane] = bins[b].output.imag();
							Complex previousInput;
							Sample energy;
							if (interior) {
								const auto &a = bins[low], &d = bins[low + 1];
								float pair[4];
								cw::spectral::interpolateInputs(pair,
									_mm_setr_ps(a.input.real(), a.input.imag(), a.prevInput.real(), a.prevInput.imag()),
									_mm_setr_ps(d.input.real(), d.input.imag(), d.prevInput.real(), d.prevInput.imag()), fraction);
								prediction.input = Complex(pair[0], pair[1]);
								previousInput = Complex(pair[2], pair[3]);
								energy = a.inputEnergy + (d.inputEnergy - a.inputEnergy)*fraction;
							} else {
								prediction.input = getFractional<&Band::input>(c, low, fraction);
								previousInput = getFractional<&Band::prevInput>(c, low, fraction);
								energy = getFractional<&Band::inputEnergy>(c, low, fraction);
							}
							currentEnergy[lane] = prediction.energy = energy*std::max<Sample>(0, point.freqGrad);
							const auto twist = _impl::mul<true>(prediction.input, previousInput);
							twists.real[lane] = twist.real();
							twists.imag[lane] = twist.imag();
							if (!interior) continue;
							const int nearest = fraction < Sample(0.5) ? low : low + 1;
							const auto &source = bins[nearest];
							if (!(_impl::norm(source.input) > noiseFloor && _impl::norm(source.prevInput) > noiseFloor)) continue;
							const auto residual = _impl::mul<true>(source.input, source.prevInput);
							residualInput.real[lane] = residual.real();
							residualInput.imag[lane] = residual.imag();
							sourceFreq[lane] = bandToFreq(Sample(nearest));
							outputFreq[lane] = bandToFreq(Sample(b));
							active |= 1u << lane;
						}
						if (active) {
							auto scalar = active & cw::spectral::correctPhase4(residualInput, sourceFreq, outputFreq,
								twists, freqMultiplier, Sample(2*M_PI), Sample(interval));
							while (scalar) {
								const auto lane = std::countr_zero(scalar);
								scalar &= scalar - 1;
								const auto residual = Complex(residualInput.real[lane], residualInput.imag[lane]);
								const auto instantaneous = sourceFreq[lane] + std::arg(residual)/stepRadians;
								if (instantaneous >= 0 && instantaneous <= Sample(0.5)) {
									const auto original = Complex(twists.real[lane], twists.imag[lane]);
									const auto advance = (mapFreq(instantaneous) - outputFreq[lane])*Sample(2*M_PI)*interval;
									const auto twist = std::polar(std::sqrt(_impl::norm(original)), advance);
									twists.real[lane] = twist.real();
									twists.imag[lane] = twist.imag();
								}
							}
						}
						cw::spectral::mixPhase4(output, twists, previousEnergy, currentEnergy, noiseFloor);
						for (int lane = 0; lane < 4; ++lane) {
							const int b = startB + lane;
							bins[b].output = Complex(output.real[lane], output.imag[lane]);
						}
					}
				}
			}
#endif
]=])
set(cw_batch_anchor "\t\t\tauto predict = [&]<bool Mapped>() {")
string(FIND "${cw_stretch_header}" "${cw_batch_anchor}" cw_batch_match)
if(cw_batch_match LESS 0)
 message(FATAL_ERROR "Signalsmith mapped phase batch anchor missing")
endif()
string(REPLACE "const int startB = int(bands*piece/pieces), endB = int(bands*(piece + 1)/pieces);"
 "int startB = int(bands*piece/pieces); const int endB = int(bands*(piece + 1)/pieces);"
 cw_stretch_header "${cw_stretch_header}")
string(REPLACE "${cw_batch_anchor}" "${cw_mapped_phase_batch}${cw_batch_anchor}" cw_stretch_header "${cw_stretch_header}")
# Give expensive and cheap spectral steps different slices of one output hop.
# The steps remain in order and complete before their output is consumed.
# Use the weighted path on slow playback and on accelerated batched transposition.
string(REPLACE "void resetRandomSeed(long seed) { randomEngine.seed(seed); }"
 "void resetRandomSeed(long seed) { randomEngine.seed(seed); }\n\tvoid setSynthesisLane(unsigned lane) noexcept { synthesisBias = lane < 8 ? int(lane)*2 - 7 : 0; }"
 cw_stretch_header "${cw_stretch_header}")
set(cw_weighted_members_old "size_t preliminaryPieces = 1;")
set(cw_weighted_members_new [=[
size_t preliminaryPieces = 1;
		bool weightedSteps = false;
		unsigned deadlineShape = 0;
		int deadlineBias = 0;
		std::array<size_t, 64> deadlines{};
]=])
string(FIND "${cw_stretch_header}" "${cw_weighted_members_old}" cw_weighted_members_match)
if(cw_weighted_members_match LESS 0)
 message(FATAL_ERROR "Signalsmith weighted scheduling state anchor missing")
endif()
string(REPLACE "${cw_weighted_members_old}" "${cw_weighted_members_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_weighted_prepare_old [=[
				blockProcess.steps += stft.synthesiseSteps() + 1;
]=])
set(cw_weighted_prepare_new [=[
				blockProcess.steps += (_splitComputation ? stft.scheduledSynthesisSteps() : stft.synthesiseSteps()) + 1;
				blockProcess.weightedSteps = _splitComputation && !customFreqMap &&
					!blockProcess.processFormants && (blockProcess.timeFactor >= Sample(1.5) || fastMappedDeadlines()) &&
					blockProcess.steps <= blockProcess.deadlines.size();
				if (blockProcess.weightedSteps) scheduleWeightedSteps();
]=])
string(FIND "${cw_stretch_header}" "${cw_weighted_prepare_old}" cw_weighted_prepare_match)
if(cw_weighted_prepare_match LESS 0)
 message(FATAL_ERROR "Signalsmith weighted scheduling preparation anchor missing")
endif()
string(REPLACE "${cw_weighted_prepare_old}" "${cw_weighted_prepare_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_weighted_dispatch_old [=[
			if (_splitComputation) {
				Sample processRatio = Sample(blockProcess.samplesSinceLast + 1)/stft.defaultInterval();
				processToStep = std::min(blockProcess.steps, static_cast<size_t>((blockProcess.steps + 0.999f)*processRatio));
			}
]=])
set(cw_weighted_dispatch_new [=[
			if (blockProcess.weightedSteps) {
				processToStep = blockProcess.step;
				const auto elapsed = blockProcess.samplesSinceLast + 1;
				while (processToStep < blockProcess.steps && blockProcess.deadlines[processToStep] <= elapsed)
					++processToStep;
			} else if (_splitComputation) {
				Sample processRatio = Sample(blockProcess.samplesSinceLast + 1)/stft.defaultInterval();
				processToStep = std::min(blockProcess.steps, static_cast<size_t>((blockProcess.steps + 0.999f)*processRatio));
			}
]=])
string(FIND "${cw_stretch_header}" "${cw_weighted_dispatch_old}" cw_weighted_dispatch_match)
if(cw_weighted_dispatch_match LESS 0)
 message(FATAL_ERROR "Signalsmith weighted step dispatch anchor missing")
endif()
string(REPLACE "${cw_weighted_dispatch_old}" "${cw_weighted_dispatch_new}" cw_stretch_header "${cw_stretch_header}")
set(cw_weighted_method [=[
int synthesisBias = 0;

	bool fastMappedDeadlines() const noexcept {
#if defined(_M_X64) || defined(__SSE2__)
		return BatchMappedPhase && std::is_same_v<Sample,float> && blockProcess.mappedFrequencies &&
			blockProcess.timeFactor < Sample(1) && freqTonalityLimit >= Sample(0.5) &&
			freqMultiplier >= Sample(0.8908987f) && freqMultiplier <= Sample(1.1224621f);
#else
		return false;
#endif
	}

	void scheduleWeightedSteps() {
		const bool fastMapped = blockProcess.timeFactor < Sample(1);
		const bool heavyPrediction = fastMapped || blockProcess.timeFactor > maxCleanStretch;
		// Channel and STFT dimensions are fixed until configure() resets
		// blockProcess. These are all the per-hop inputs to the weight curve.
		const auto shape = (unsigned(blockProcess.preliminaryPieces) << 6) |
			(unsigned(blockProcess.newSpectrum) << 5) | (unsigned(blockProcess.reanalysePrev) << 4) |
			(unsigned(blockProcess.mappedFrequencies) << 3) | (unsigned(identicalInputChannels) << 2) |
			(unsigned(fastMapped) << 1) | unsigned(heavyPrediction);
		const bool reused = blockProcess.deadlineShape == shape && blockProcess.deadlineBias == synthesisBias;
#ifdef SIGNALSMITH_STRETCH_PROFILE_DEADLINE_CACHE
		SIGNALSMITH_STRETCH_PROFILE_DEADLINE_CACHE(reused);
#endif
		if (reused) return;
		blockProcess.deadlineShape = shape;
		blockProcess.deadlineBias = synthesisBias;
		auto &deadlines = blockProcess.deadlines;
		size_t step = 0, total = 0;
		auto append = [&](size_t count, size_t weight) {
			for (size_t i = 0; i < count; ++i) {
				deadlines[step++] = 2*total + weight;
				total += weight;
			}
		};
		if (blockProcess.newSpectrum) {
			for (int analysis = 0; analysis < (blockProcess.reanalysePrev ? 2 : 1); ++analysis) {
				// One unsplit analysis step per channel. Identical inputs share FFT work.
				for (size_t c = 0; c < stft.analyseSteps(); ++c)
					append(1, (identicalInputChannels && c > 0) || sharedPortWork(c) ? 1 : fastMapped ? 16 : 8);
				append(1, 2); // Analysis copy to Band objects
			}
			append(channels, fastMapped ? 5 : 4); // Phase rotation
		}
		if (blockProcess.mappedFrequencies) {
			append(smoothEnergySteps, fastMapped ? 7 : 3);
			append(1, fastMapped ? 4 : 2); // Peak search
		}
		append(1, fastMapped ? 7 : 3); // Output map
		for (int c = 0; c < channels; ++c) {
			// Mapped bins can perform angle recovery and complex resynthesis.
			const size_t weight = !blockProcess.mappedFrequencies ? 4
				: sharedPortWork(c) ? 1 : identicalInputChannels && c > 0 ? 4 : fastMapped ? 13 : 18;
			append(blockProcess.preliminaryPieces, weight);
		}
		append(splitMainPrediction, heavyPrediction ? 11 : 8);
		if (blockProcess.newSpectrum) append(1, 2); // Preserve the current input phase
		append(1, 2); // Copy predicted output to the spectrum
		append(1, fastMapped ? 3 : 2); // Gain normalization for the output ring
		for (int c = 0; c < channels; ++c) {
			append(1, sharedPortWork(c) ? 1 : fastMapped ? 13 : 9); // Inverse transform
			append(1, silentPort(c) ? 1 : fastMapped ? 5 : 4); // Windowed overlap-add
		}
		assert(step == blockProcess.steps);
		const auto interval = stft.defaultInterval();
		const auto span = std::int64_t(2*total);
		// Shift task deadlines within the same hop. The monotone curve keeps
		// operation order and endpoints, while concurrent voices peak apart.
		for (size_t i = 0; i < step; ++i) {
			const auto centre = std::int64_t(deadlines[i]);
			const auto warped = centre*(8*span + synthesisBias*(span-centre));
			deadlines[i] = 1 + size_t(std::uint64_t(warped)*(interval - 1)/(8*span*span));
		}
	}

]=])
set(cw_weighted_method_anchor "void updateProcessSpectrumSteps() {")
string(FIND "${cw_stretch_header}" "${cw_weighted_method_anchor}" cw_weighted_method_match)
if(cw_weighted_method_match LESS 0)
 message(FATAL_ERROR "Signalsmith weighted schedule method anchor missing")
endif()
string(REPLACE "${cw_weighted_method_anchor}" "${cw_weighted_method}${cw_weighted_method_anchor}" cw_stretch_header "${cw_stretch_header}")
# At half speed the exact previous-analysis window can coincide with the
# current analysis from two hops ago. Keep those raw bins before phase rotation.
function(cw_half_replace old new)
 string(FIND "${cw_stretch_header}" "${old}" found)
 if(found LESS 0)
  message(FATAL_ERROR "Signalsmith half-rate analysis reuse anchor missing: ${old}")
 endif()
 string(REPLACE "${old}" "${new}" cw_stretch_header "${cw_stretch_header}")
 set(cw_stretch_header "${cw_stretch_header}" PARENT_SCOPE)
endfunction()
# A plugin can start with bit-identical L/R, then develop a stereo tail.
# Keep both channels' input histories. Retire shared analysis only at the
# start of a spectral frame so a split transform never changes lanes midway.
cw_half_replace("bool identicalInputChannels = false;" [=[
bool identicalInputChannels = false;
	bool stereoInputPending = false, linkedOutputPorts = false;
	std::uint32_t pairedPorts = 0, quietPorts = 0, nextPaired = 0, nextQuiet = 0;
	bool silentPort(size_t c) const { return quietPorts && ((quietPorts >> (c/2)) & 1u); }
	bool duplicateRight(size_t c) const { return pairedPorts && (c&1) && ((pairedPorts >> (c/2)) & 1u); }
	bool sharedPortWork(size_t c) const { return silentPort(c) || duplicateRight(c); }]=])
cw_half_replace("void setIdenticalInputChannels(bool value) { identicalInputChannels = value && channels > 1; }" [=[
void setIdenticalInputChannels(bool value) {
		identicalInputChannels = value && channels > 1;
		stereoInputPending = false;
	}
	void separateInputChannelsNextBlock() noexcept { stereoInputPending = true; }
	void setLinkedOutputPorts(bool enabled) noexcept { linkedOutputPorts = enabled; }
	// The caller tracks exact histories since reset, one bit per stereo pair.
	// All channels still advance their own input and output rings.
	void setLinkedPortHistory(std::uint32_t paired, std::uint32_t quiet) noexcept {
		nextPaired = linkedOutputPorts && channels <= 64 ? paired : 0;
		nextQuiet = quiet & nextPaired;
	}]=])
cw_half_replace("if (newBlock) {" [=[
if (newBlock) {
				if (stereoInputPending) {
					identicalInputChannels = stereoInputPending = false;
				}
				if (pairedPorts != nextPaired || quietPorts != nextQuiet) {
					pairedPorts = nextPaired;
					quietPorts = nextQuiet;
					blockProcess.deadlineShape = 0;
				}]=])
cw_half_replace("int intervalSamples, bool splitComputation=false) {"
 "int intervalSamples, bool splitComputation=false, bool reuseHalfRateAnalysis=false) {")
cw_half_replace("channelPredictions.resize(channels*bands);" [=[
channelPredictions.resize(channels*bands);
		halfRateAnalysis.resize(reuseHalfRateAnalysis && _splitComputation ? size_t(2)*channels*bands : 0);
		halfRateHistoryDepth = 0;
]=])
cw_half_replace("prevInputOffset = -1;\n\t\t_channelBands"
 "prevInputOffset = -1;\n\t\thalfRateHistoryDepth = 0;\n\t\t_channelBands")
cw_half_replace("didSeek = true;\n\t\tseekTimeFactor"
 "didSeek = true;\n\t\thalfRateHistoryDepth = 0;\n\t\tseekTimeFactor")
cw_half_replace("// Store input in history buffer\n\t\t\t\tcopyInput(inputSamples);"
 "// Store input in history buffer\n\t\t\t\thalfRateHistoryDepth = 0;\n\t\t\t\tcopyInput(inputSamples);")
cw_half_replace("bool weightedSteps = false;" [=[
bool weightedSteps = false;
		bool reusePreviousAnalysis = false;
		int analysisWriteSlot = -1;
]=])
cw_half_replace("bool identicalInputChannels = false;" [=[
bool identicalInputChannels = false;
	std::vector<Complex> halfRateAnalysis;
	int halfRateLastInterval = 0, halfRateHistoryDepth = 0, halfRateNextSlot = 0;

	void planHalfRateAnalysis(int inputInterval) {
		blockProcess.reusePreviousAnalysis = false;
		blockProcess.analysisWriteSlot = -1;
		const auto hop = int(stft.defaultInterval());
		if (halfRateAnalysis.empty() || didSeek || inputInterval <= 0 || inputInterval >= hop ||
			inputInterval < (hop - 1)/2 || inputInterval > hop/2 + 1) {
			halfRateHistoryDepth = 0;
			return;
		}
		blockProcess.analysisWriteSlot = halfRateNextSlot;
		blockProcess.reusePreviousAnalysis = halfRateHistoryDepth == 2 &&
			halfRateLastInterval + inputInterval == hop;
		halfRateLastInterval = inputInterval;
		halfRateHistoryDepth = std::min(halfRateHistoryDepth + 1, 2);
		halfRateNextSlot ^= 1;
	}

	Complex *halfRateSpectrum(int channel) {
		return halfRateAnalysis.data() + (size_t(blockProcess.analysisWriteSlot)*channels + channel)*bands;
	}
]=])
cw_half_replace("blockProcess.newSpectrum = didSeek || (inputInterval > 0);"
 "blockProcess.newSpectrum = didSeek || (inputInterval > 0);\n\t\t\t\tplanHalfRateAnalysis(inputInterval);")
# A tagged call supplies PCM from the immutable source attached to this voice.
# After a gap or untagged call, wait for a full tagged history again. A retained
# hop keeps its own tag even if its FFT runs during a later call.
cw_half_replace("int outputSamples) {\n\t\tfreshReset = false;" [=[
int outputSamples, std::int64_t sourceFirst = INT64_MIN) {
		freshReset = false;
		const bool tagged = sourceAnalysis && sourceFirst != INT64_MIN;
		if (!tagged || sourceFirst != sourceNext) sourceHistory = 0;
]=])
cw_half_replace("stft.moveInput(length);" [=[
stft.moveInput(length);
			if (tagged) {
				if (toIndex - prevCopiedInput != length) sourceHistory = 0;
				sourceHistory = std::min(sourceHistory + length, size_t(seekLength()));
				sourceNext = sourceFirst + toIndex;
			}
]=])
cw_half_replace("stft.refreshInputSnapshot(stashedInput, changedInputFrames);" [=[
stft.refreshInputSnapshot(stashedInput, changedInputFrames);
				blockProcess.sourceHistory = sourceHistory;
				blockProcess.sourceEnd = sourceNext;
]=])
cw_half_replace("bool weightedSteps = false;" [=[
bool weightedSteps = false;
		size_t sourceHistory = 0;
		std::int64_t sourceEnd = 0;
]=])
cw_half_replace("typename STFT::Input stashedInput;" [=[
typename STFT::Input stashedInput;
	SourceAnalysis sourceAnalysis = nullptr;
	void *analysisContext = nullptr;
	std::int64_t sourceNext = 0;
	size_t sourceHistory = 0;
	std::uint64_t sourceAnalysisHits = 0;
]=])
cw_half_replace("void setSynthesisLane(unsigned lane) noexcept" [=[
using SourceAnalysis = bool (*)(void *, std::int64_t, size_t, std::complex<Sample> *, size_t, bool) noexcept;
	size_t analysisBinCount() const noexcept { return size_t(bands); }
	std::uint64_t sharedAnalysisHits() const noexcept { return sourceAnalysisHits; }
	void setSourceAnalysisCache(void *context, SourceAnalysis access) noexcept {
		analysisContext = context;
		sourceAnalysis = access;
		sourceHistory = blockProcess.sourceHistory = 0;
	}
	void setSynthesisLane(unsigned lane) noexcept]=])
cw_half_replace("stft.moveInput(tmpProcessBuffer.size());" "sourceHistory = 0;\n\t\t\tstft.moveInput(tmpProcessBuffer.size());")
cw_half_replace("blockProcess = {};" "sourceHistory = 0;\n\t\tblockProcess = {};")
cw_half_replace("size_t step = blockProcess.step++;"
 "size_t step = blockProcess.step++;\n\t\t\t\t// Skip the FFT at its existing deadline. Keep all other work in its original slot.\n\t\t\t\tif (blockProcess.reusePreviousAnalysis && step < stft.analyseSteps()) continue;")
cw_half_replace("auto *spectrumBands = stft.spectrum(c);\n\t\t\t\t\t\t\t\tfor (int b = 0; b < bands; ++b) {\n\t\t\t\t\t\t\t\t\tchannelBands[b].prevInput"
 "auto *spectrumBands = blockProcess.reusePreviousAnalysis ? halfRateSpectrum(c) : stft.spectrum(c);\n\t\t\t\t\t\t\t\tfor (int b = 0; b < bands; ++b) {\n\t\t\t\t\t\t\t\t\tchannelBands[b].prevInput")
cw_half_replace("auto *spectrumBands = stft.spectrum(c);\n\t\t\t\t\t\t\tfor (int b = 0; b < bands; ++b) {\n\t\t\t\t\t\t\t\tchannelBands[b].input"
 "auto *spectrumBands = stft.spectrum(c);\n\t\t\t\t\t\t\tif (blockProcess.analysisWriteSlot >= 0) std::copy_n(spectrumBands, bands, halfRateSpectrum(c));\n\t\t\t\t\t\t\tfor (int b = 0; b < bands; ++b) {\n\t\t\t\t\t\t\t\tchannelBands[b].input")
set(cw_schedule_synth_old [=[
				if (step < stft.synthesiseSteps()) {
					stft.synthesiseStep(step);
					continue;
				}
]=])
set(cw_schedule_synth_new [=[
				if (step < (_splitComputation ? stft.scheduledSynthesisSteps() : stft.synthesiseSteps())) {
					if (_splitComputation) {
						// A pair's two inverse transforms and overlap-adds are
						// consecutive. Reuse the left transform in the right
						// overlap-add, keeping both overlap histories current.
						if (step && pairedPorts) {
							const size_t c = (step-1)/2;
							if (silentPort(c) || ((step&1) && duplicateRight(c))) continue;
						}
						stft.scheduledSynthesisStep(step);
					}
					else stft.synthesiseStep(step);
					continue;
				}
]=])
cw_half_replace("${cw_schedule_synth_old}" "${cw_schedule_synth_new}")
set(cw_inverse_hook [=[
#ifdef CW_TEMPO_INVERSE_WORKER
	void setInverseWorker(::cw::TempoInverseWorker *worker) noexcept { stft.setInverseWorker(worker); }
	size_t inverseFftSamples() const noexcept { return stft.fftSamples(); }
	void cancelInverseTransforms() noexcept { stft.cancelInverseTransforms(); }
#endif
	void setSynthesisLane(unsigned lane) noexcept]=])
cw_half_replace("void setSynthesisLane(unsigned lane) noexcept" "${cw_inverse_hook}")
set(cw_inverse_copy_done [=[
					continue;
				}
				step -= 1;
				
				if (step < (_splitComputation ? stft.scheduledSynthesisSteps() : stft.synthesiseSteps())) {
]=])
set(cw_inverse_queue [=[
#ifdef CW_TEMPO_INVERSE_WORKER
					if (_splitComputation && !pairedPorts) stft.queueInverseTransforms();
#endif
					continue;
				}
				step -= 1;
				
				if (step < (_splitComputation ? stft.scheduledSynthesisSteps() : stft.synthesiseSteps())) {
]=])
cw_half_replace("${cw_inverse_copy_done}" "${cw_inverse_queue}")
# A seek immediately after reset has no prior output phase to advance. The
# first spectrum only needs current input and energy for vertical prediction.
cw_half_replace("bool reanalysePrev = false;" [=[
bool reanalysePrev = false;
		bool initialZeroOutput = false;
]=])
cw_half_replace("bool didSeek = false;" [=[
bool didSeek = false;
	bool seekHasEmptyOutput = false;
]=])
cw_half_replace("freshReset = false;\n\t\tif (totalEnergy >= noiseFloor)" [=[
seekHasEmptyOutput = freshReset;
		freshReset = false;
		if (totalEnergy >= noiseFloor)]=])
cw_half_replace("blockProcess.newSpectrum = didSeek || (inputInterval > 0);" [=[
blockProcess.newSpectrum = didSeek || (inputInterval > 0);
				blockProcess.initialZeroOutput = didSeek && seekHasEmptyOutput && reusePrimingVerticalTwists &&
					!customFreqMap && formantMultiplier == 1 && !formantCompensation;
]=])
cw_half_replace("blockProcess.reanalysePrev = didSeek || inputInterval != int(stft.defaultInterval());" [=[
blockProcess.reanalysePrev = !blockProcess.initialZeroOutput &&
						(didSeek || inputInterval != int(stft.defaultInterval()));]=])
cw_half_replace("int channel = int(step);\n\t\t\t\tauto bins = bandsForChannel(channel);" [=[
if (blockProcess.initialZeroOutput) return;
				int channel = int(step);
				auto bins = bandsForChannel(channel);]=])
cw_half_replace("int startB = int(bands*piece/pieces); const int endB = int(bands*(piece + 1)/pieces);" [=[
int startB = int(bands*piece/pieces); const int endB = int(bands*(piece + 1)/pieces);
			if (blockProcess.initialZeroOutput) {
				if (blockProcess.mappedFrequencies) {
					for (int b = startB; b < endB; ++b) {
						const auto point = outputMap[b];
						const int low = _impl::floorIndex(point.inputBin);
						const auto fraction = point.inputBin - low;
						predictions[b].input = getFractional<&Band::input>(c, low, fraction);
						predictions[b].energy = getFractional<&Band::inputEnergy>(c, low, fraction)
							*std::max<Sample>(0, point.freqGrad);
					}
				} else {
					for (int b = startB; b < endB; ++b)
						predictions[b] = {bins[b].inputEnergy, bins[b].input};
				}
				return;
			}
]=])
# In a deterministic hop, the producer for a vertical twist runs earlier in
# the same ascending prediction pass. Identical channels always choose channel
# zero, so their steady path needs no tag check or recomputation.
cw_half_replace("int synthesisBias = 0;" [=[
int synthesisBias = 0;
	bool reusePrimingVerticalTwists = false;
	struct VerticalTwist {Complex value; int channel = -1;};
	std::array<VerticalTwist, 64> previousShortTwists, previousLongTwists;
	Complex sharedShortTwist{};
	std::array<Complex, 64> sharedLongTwists{};
]=])
cw_half_replace("void setSynthesisLane(unsigned lane) noexcept" [=[
void setPrimingVerticalReuse(bool enabled) noexcept { reusePrimingVerticalTwists = enabled; }
	void setSynthesisLane(unsigned lane) noexcept]=])
cw_half_replace("// Re-predict using phase differences between frequencies" [=[
// Re-predict using phase differences between frequencies
			const bool validTwistSpan = !randomTimeFactor && longVerticalStep > 0 &&
				longVerticalStep < int(previousLongTwists.size());
			auto predictBands = [&]<bool ReuseVertical, bool SharedChannel = false>() {
]=])
cw_half_replace([=[
					Complex downInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - binTimeFactor);
					Complex shortVerticalTwist = _impl::mul<true>(prediction.input, downInput);
]=] [=[
					Complex shortVerticalTwist;
					const auto computeShortTwist = [&] {
						Complex downInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - binTimeFactor);
						return _impl::mul<true>(prediction.input, downInput);
					};
					if constexpr (SharedChannel) shortVerticalTwist = sharedShortTwist;
					else if constexpr (ReuseVertical) {
						const auto &previous = previousShortTwists[b%previousShortTwists.size()];
						shortVerticalTwist = previous.channel == maxChannel ? previous.value : computeShortTwist();
					} else shortVerticalTwist = computeShortTwist();
]=])
cw_half_replace([=[
						Complex longDownInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - longVerticalStep*binTimeFactor);
						Complex longVerticalTwist = _impl::mul<true>(prediction.input, longDownInput);
]=] [=[
						Complex longVerticalTwist;
						const auto computeLongTwist = [&] {
							Complex longDownInput = getFractional<&Band::input>(maxChannel, mapPoint.inputBin - longVerticalStep*binTimeFactor);
							return _impl::mul<true>(prediction.input, longDownInput);
						};
						if constexpr (SharedChannel) longVerticalTwist = sharedLongTwists[b%sharedLongTwists.size()];
						else if constexpr (ReuseVertical) {
							const auto &previous = previousLongTwists[b%previousLongTwists.size()];
							longVerticalTwist = previous.channel == maxChannel ? previous.value : computeLongTwist();
						} else longVerticalTwist = computeLongTwist();
]=])
cw_half_replace([=[
					Complex shortVerticalTwist = _impl::mul<true>(upPrediction.input, downInput);
]=] [=[
					Complex shortVerticalTwist = _impl::mul<true>(upPrediction.input, downInput);
					if constexpr (SharedChannel) sharedShortTwist = shortVerticalTwist;
					else if constexpr (ReuseVertical)
						previousShortTwists[(b + 1)%previousShortTwists.size()] = {shortVerticalTwist, maxChannel};
]=])
cw_half_replace([=[
						Complex longVerticalTwist = _impl::mul<true>(longUpPrediction.input, longDownInput);
]=] [=[
						Complex longVerticalTwist = _impl::mul<true>(longUpPrediction.input, longDownInput);
						if constexpr (SharedChannel)
							sharedLongTwists[(b + longVerticalStep)%sharedLongTwists.size()] = longVerticalTwist;
						else if constexpr (ReuseVertical)
							previousLongTwists[(b + longVerticalStep)%previousLongTwists.size()] = {longVerticalTwist, maxChannel};
]=])
cw_half_replace("\t\t\treturn;\n\t\t}\n\t\tstep -= splitMainPrediction;" [=[
			};
			if (validTwistSpan && identicalInputChannels) predictBands.template operator()<true, true>();
			else if (validTwistSpan && reusePrimingVerticalTwists) predictBands.template operator()<true>();
			else predictBands.template operator()<false>();
			return;
		}
		step -= splitMainPrediction;]=])
# The sampler uses transpose factors and never installs custom/formant
# mappings. A cold start ends on a partial hop, so copy live predictor state
# and output rings, but do not copy FFT plans, cache ownership or lane bias.
cw_half_replace("void setPrimingVerticalReuse(bool enabled) noexcept" [=[
bool copyOnsetStateFrom(const SignalsmithStretch &other, size_t inputAdvance = SIZE_MAX) noexcept {
		if (customFreqMap || other.customFreqMap || formantCompensation || other.formantCompensation ||
				formantMultiplier != 1 || other.formantMultiplier != 1 || peaks.capacity() < other.peaks.size()) return false;
		// Only already equivalent render siblings provide a bounded advance.
		// The pending writes count tells how far each snapshot trails its live ring.
		const auto historyLimit = size_t(seekLength()) + 1;
		size_t snapshotAdvance = SIZE_MAX;
		if (inputAdvance < historyLimit && changedInputFrames < historyLimit &&
				other.changedInputFrames < historyLimit && inputAdvance + changedInputFrames >= other.changedInputFrames)
			snapshotAdvance = inputAdvance + changedInputFrames - other.changedInputFrames;
		stft.copyOnsetStateFrom(other.stft, inputAdvance);
		stft.copyInputTail(stashedInput, other.stashedInput, snapshotAdvance);
		blockProcess = other.blockProcess;
		processSpectrumSteps = other.processSpectrumSteps;
		freshReset = other.freshReset;
		silenceCounter = other.silenceCounter;
		silenceFirst = other.silenceFirst;
		freqMultiplier = other.freqMultiplier;
		freqTonalityLimit = other.freqTonalityLimit;
		requestedMultiplier = other.requestedMultiplier;
		requestedTonalityLimit = other.requestedTonalityLimit;
		sourceNext = other.sourceNext;
		sourceHistory = other.sourceHistory;
		changedInputFrames = other.changedInputFrames;
		std::copy(other.splitOutput.begin(), other.splitOutput.end(), splitOutput.begin());
		splitOutputRead = other.splitOutputRead;
		prevInputOffset = other.prevInputOffset;
		didSeek = other.didSeek;
		seekHasEmptyOutput = other.seekHasEmptyOutput;
		seekTimeFactor = other.seekTimeFactor;
		std::copy(other._channelBands.begin(), other._channelBands.end(), _channelBands.begin());
		std::copy(other.halfRateAnalysis.begin(), other.halfRateAnalysis.end(), halfRateAnalysis.begin());
		halfRateLastInterval = other.halfRateLastInterval;
		halfRateHistoryDepth = other.halfRateHistoryDepth;
		halfRateNextSlot = other.halfRateNextSlot;
		peaks.assign(other.peaks.begin(), other.peaks.end());
		std::copy(other.energy.begin(), other.energy.end(), energy.begin());
		std::copy(other.smoothedEnergy.begin(), other.smoothedEnergy.end(), smoothedEnergy.begin());
		smoothEnergyState = other.smoothEnergyState;
		std::copy(other.outputMap.begin(), other.outputMap.end(), outputMap.begin());
		std::copy(other.channelPredictions.begin(), other.channelPredictions.end(), channelPredictions.begin());
		// A reused onset may resume mid-hop at the next vertical prediction chunk.
		sharedShortTwist = other.sharedShortTwist;
		sharedLongTwists = other.sharedLongTwists;
		randomEngine = other.randomEngine;
		return true;
	}
	void setPrimingVerticalReuse(bool enabled) noexcept]=])
# Identical input spectra select channel zero for every phase-lock step.
# Other channels' preliminary outputs are overwritten without being read.
# Copy their input and energy predictions, and still synthesise their own PCM.
cw_half_replace("\t\t\tif (blockProcess.initialZeroOutput) {" [=[
			if (silentPort(c)) {
				std::fill_n(predictions + startB, endB - startB, Prediction{});
				return;
			}
			if (duplicateRight(c) || (identicalInputChannels && c > 0 && !customFreqMap && !blockProcess.processFormants)) {
				const auto *reference = predictionsForChannel(duplicateRight(c) ? c-1 : 0);
				std::copy_n(reference + startB, endB - startB, predictions + startB);
				return;
			}
			if (blockProcess.initialZeroOutput) {]=])
# Hop rotation depends only on the configured FFT size and interval. Use the
# original complex recurrence once during setup, including its rounding.
cw_half_replace("std::vector<Band> _channelBands;" [=[
std::vector<Band> _channelBands;
	std::vector<Complex> hopRotations;]=])
cw_half_replace("bands = int(stft.bands());" [=[
bands = int(stft.bands());
		hopRotations.resize(bands);
		Complex rotation = std::polar(Sample(1), bandToFreq(0)*stft.defaultInterval()*Sample(2*M_PI));
		const Sample frequencyStep = bandToFreq(1) - bandToFreq(0);
		const Complex stepRotation = std::polar(Sample(1), frequencyStep*stft.defaultInterval()*Sample(2*M_PI));
		for (auto &stored : hopRotations) {
			stored = rotation;
			rotation = _impl::mul(rotation, stepRotation);
		}]=])
cw_half_replace([=[
				Complex rot = std::polar(Sample(1), bandToFreq(0)*stft.defaultInterval()*Sample(2*M_PI));
				Sample freqStep = bandToFreq(1) - bandToFreq(0);
				Complex rotStep = std::polar(Sample(1), freqStep*stft.defaultInterval()*Sample(2*M_PI));
				 
				for (int b = 0; b < bands; ++b) {
					auto &bin = bins[b];
					bin.output = _impl::mul(bin.output, rot);
					bin.prevInput = _impl::mul(bin.prevInput, rot);
					rot = _impl::mul(rot, rotStep);
				}
]=] [=[
				// The phase-lock pass replaces secondary outputs, and
				// preliminary prediction reads channel zero in this mode.
				if (sharedPortWork(channel) || (channel > 0 && identicalInputChannels && !customFreqMap && !blockProcess.processFormants))
					return;
				for (int b = 0; b < bands; ++b) {
					auto &bin = bins[b];
					const auto rotation = hopRotations[b];
					bin.output = _impl::mul(bin.output, rotation);
					bin.prevInput = _impl::mul(bin.prevInput, rotation);
				}
]=])
# Keep the primary channel's vertical phase recurrence unchanged. On an
# identical stereo seek the secondary phase can be locked four bins at a time.
cw_half_replace("auto predictBands = [&]<bool ReuseVertical, bool SharedChannel = false>() {"
 "auto predictBands = [&]<bool ReuseVertical, bool SharedChannel = false, bool BatchStereo = false>() {")
cw_half_replace([=[
			int endB = int(bands*(chunk + 1)/splitMainPrediction);
			for (int b = startB; b < endB; ++b) {
]=] [=[
			int endB = int(bands*(chunk + 1)/splitMainPrediction);
			const auto lockBin = [&](int c, int b, const Prediction &dominant, const Complex &phase) {
				auto &secondary = predictionsForChannel(c)[b];
				const auto twist = _impl::mul<true>(secondary.input, dominant.input);
				const auto direction = _impl::mul(phase, twist);
				if (linkedOutputPorts) {
					// This product contains THREE spectral amplitudes. The
					// single-bin noise floor makes quiet sends fall back to
					// input phase much earlier than the main output.
					const auto power = _impl::norm(direction);
					if (power > Sample(1e-30) && power <= noiseFloor) {
						bandsForChannel(c)[b].output = direction*std::sqrt(secondary.energy/power);
						return;
					}
				}
				bandsForChannel(c)[b].output = secondary.makeOutput(direction);
			};
			for (int b = startB; b < endB; ++b) {
]=])
cw_half_replace([=[
				for (int c = 0; c < channels; ++c) {
					if (c != maxChannel) {
						auto &channelBin = bandsForChannel(c)[b];
						auto &channelPrediction = predictionsForChannel(c)[b];
						
						Complex channelTwist = _impl::mul<true>(channelPrediction.input, prediction.input);
						Complex channelPhase = _impl::mul(outputBin.output, channelTwist);
						channelBin.output = channelPrediction.makeOutput(channelPhase);
					}
				}
			}
			};
			if (validTwistSpan && identicalInputChannels) predictBands.template operator()<true, true>();
]=] [=[
				if constexpr (!BatchStereo) {
					for (int c = 0; c < channels; ++c) {
						if (c == maxChannel || silentPort(c)) continue;
						if (duplicateRight(c)) bandsForChannel(c)[b].output = bandsForChannel(c-1)[b].output;
						else lockBin(c, b, prediction, outputBin.output);
					}
				}
			}
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchStereo) {
				const auto *left = bandsForChannel(0);
				auto *right = bandsForChannel(1);
				const auto *predicted = predictionsForChannel(0);
				int b = startB;
				for (; b + 4 <= endB; b += 4) {
					cw::spectral::ComplexBatch primary, input;
					float energy[4];
					for (int lane = 0; lane < 4; ++lane) {
						const auto index = b + lane;
						primary.real[lane] = left[index].output.real();
						primary.imag[lane] = left[index].output.imag();
						input.real[lane] = predicted[index].input.real();
						input.imag[lane] = predicted[index].input.imag();
						energy[lane] = predicted[index].energy;
					}
					cw::spectral::lockIdenticalStereo4(primary, input, energy, noiseFloor);
					for (int lane = 0; lane < 4; ++lane)
						right[b + lane].output = Complex(primary.real[lane], primary.imag[lane]);
				}
				for (; b < endB; ++b) lockBin(1, b, predicted[b], left[b].output);
			}
#endif
			};
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchMappedPhase && std::is_same_v<Sample, float>) {
				if (validTwistSpan && identicalInputChannels && channels == 2 &&
					reusePrimingVerticalTwists && !customFreqMap && !blockProcess.processFormants) {
					predictBands.template operator()<true, true, true>();
					return;
				}
			}
#endif
			if (validTwistSpan && identicalInputChannels) predictBands.template operator()<true, true>();
]=])
# A fixed-source preparation records input analysis only. Replay leaves
# every pitch-dependent operation at the same sample deadline.
cw_half_replace("size_t analysisBinCount() const noexcept" [=[
	struct ColdSourcePrefix {
		struct SourcePeak { Sample band, frequency; };
		struct SourcePhase {
			Sample angle{},vectorAngle{};
			bool active=false;
		};
		struct Hop {
			size_t outputAt=SIZE_MAX, inputAt=0;
			int interval=0;
			unsigned spectrumMask=0, energyMask=0, phaseMask=0;
			bool peaksReady=false;
			std::vector<std::complex<Sample>> spectra;
			std::vector<Sample> inputEnergy;
			std::array<std::vector<Sample>,3> smoothed;
			std::array<Sample,3> energyState{};
			std::vector<SourcePeak> sourcePeaks;
			std::vector<SourcePhase> sourcePhase;
		};
		std::vector<Hop> hops;
	};
	bool allocateColdSourcePrefix(ColdSourcePrefix &prefix) const {
		const auto interval=stft.defaultInterval();
		const auto latency=outputLatency();
		if (!_splitComputation || channels<1 || channels>2 || bands<1 || !interval || latency<=0) return false;
		const auto bins=size_t(bands), lanes=size_t(channels);
		const auto fftLanes=identicalInputChannels?1:lanes;
		const auto hops=size_t(latency)/interval+1;
		constexpr size_t budget=2*1024*1024;
		const auto perHop=budget/hops;
		const auto bytesPerBin=2*fftLanes*sizeof(Complex)+(lanes+3)*sizeof(Sample)
			+sizeof(typename ColdSourcePrefix::SourcePeak);
		if (perHop<sizeof(typename ColdSourcePrefix::Hop)) return false;
		const auto binBudget=(perHop-sizeof(typename ColdSourcePrefix::Hop))/bins;
		if (binBudget<bytesPerBin) return false;
		const bool storePhase=binBudget>=bytesPerBin+fftLanes*sizeof(typename ColdSourcePrefix::SourcePhase);
		prefix.hops.resize(hops);
		for (auto &hop : prefix.hops) {
			hop.spectra.resize(bins*fftLanes*2);
			hop.inputEnergy.resize(bins*lanes);
			for (auto &pass : hop.smoothed) pass.resize(bins);
			hop.sourcePeaks.reserve(bins);
			if (storePhase) hop.sourcePhase.resize(bins*fftLanes);
		}
		return true;
	}
	void setColdSourcePrefix(ColdSourcePrefix *record,const ColdSourcePrefix *replay) noexcept {
		coldRecord=record;
		coldReplay=replay;
		recordHop=nullptr;
		replayHop=nullptr;
		coldHop=coldOutput=coldInput=0;
	}
	void copyColdPrimingPositionFrom(const SignalsmithStretch &other) noexcept {
		coldRecord=nullptr;
		recordHop=nullptr;
		coldReplay=other.coldReplay;
		replayHop=other.replayHop;
		coldHop=other.coldHop;
		coldOutput=other.coldOutput;
		coldInput=other.coldInput;
		synthesisBias=other.synthesisBias;
		reusePrimingVerticalTwists=other.reusePrimingVerticalTwists;
	}
	std::uint64_t coldSourceAnalysisHits() const noexcept { return coldSpectrumHits; }
	size_t analysisBinCount() const noexcept]=])
cw_half_replace("size_t changedInputFrames = 0;" [=[
	size_t changedInputFrames = 0;
	ColdSourcePrefix *coldRecord=nullptr;
	const ColdSourcePrefix *coldReplay=nullptr;
	typename ColdSourcePrefix::Hop *recordHop=nullptr;
	const typename ColdSourcePrefix::Hop *replayHop=nullptr;
	size_t coldHop=0,coldOutput=0,coldInput=0;
	std::uint64_t coldSpectrumHits=0;
]=])
cw_half_replace("const bool tagged = sourceAnalysis && sourceFirst != INT64_MIN;" [=[
		const bool tagged = sourceAnalysis && sourceFirst != INT64_MIN;
		const auto firstColdOutput=coldOutput, firstColdInput=coldInput;
		if (coldRecord || coldReplay) {
			coldOutput+=size_t(outputSamples);
			coldInput+=size_t(inputSamples);
		}
]=])
cw_half_replace("prevInputOffset = inputOffset;" [=[
				prevInputOffset = inputOffset;
				if (coldRecord || coldReplay) {
					const auto outputAt=firstColdOutput+size_t(outputIndex);
					const auto inputAt=firstColdInput+size_t(inputOffset);
					const auto index=coldHop++;
					recordHop=nullptr;
					replayHop=nullptr;
					if (coldRecord && index<coldRecord->hops.size()) {
						recordHop=&coldRecord->hops[index];
						recordHop->outputAt=outputAt;
						recordHop->inputAt=inputAt;
						recordHop->interval=inputInterval;
					}
					if (coldReplay && index<coldReplay->hops.size()) {
						const auto &hop=coldReplay->hops[index];
						if (hop.outputAt==outputAt && hop.inputAt==inputAt && hop.interval==inputInterval)
							replayHop=&hop;
					}
				}
]=])
cw_half_replace("blockProcess.mappedFrequencies = customFreqMap || freqMultiplier != 1;"
 "blockProcess.mappedFrequencies = coldRecord || customFreqMap || freqMultiplier != 1;")
cw_half_replace([=[
				if (step < processSpectrumSteps) {
					processSpectrum(step);
					continue;
				}
				step -= processSpectrumSteps;
]=] [=[
				if (step < processSpectrumSteps) {
					processSpectrum(step);
					continue;
				}
				if (coldRecord) continue;
				step -= processSpectrumSteps;
]=])
cw_half_replace("const bool share = sourceAnalysis && blockProcess.sourceHistory >= stft.blockSamples() + past;" [=[
        if (replayHop || recordHop) {
            const auto lane=step+(past?(identicalInputChannels?1:channels):0);
            const auto bit=1u<<lane;
            const auto index=lane*size_t(bands);
            if (replayHop && (replayHop->spectrumMask&bit)) {
                std::copy_n(replayHop->spectra.data()+index,bands,spectrum);
                stft.markCachedAnalysis(past);
                ++coldSpectrumHits;
                return;
            }
            if (recordHop) {
                stft.analyseStep(step,past);
                std::copy_n(spectrum,bands,recordHop->spectra.data()+index);
                recordHop->spectrumMask|=bit;
                return;
            }
        }
        const bool share = sourceAnalysis && blockProcess.sourceHistory >= stft.blockSamples() + past;
]=])
cw_half_replace("if (blockProcess.initialZeroOutput) return;" [=[
				if (coldRecord) {
					recordColdSourcePhase(int(step));
					return;
				}
				if (blockProcess.initialZeroOutput) return;
]=])
cw_half_replace("void processSpectrum(size_t step) {" [=[
	using SourcePhase = typename ColdSourcePrefix::SourcePhase;

	void recordColdSourcePhase(int channel) {
		if (identicalInputChannels && channel > 0) return;
		auto *bins=bandsForChannel(channel);
		if (!recordHop || recordHop->sourcePhase.empty() || blockProcess.initialZeroOutput) {
			for (int b=0; b<bands; ++b) bins[b].prevInput=bins[b].input;
			return;
		}
		auto *phases=recordHop->sourcePhase.data()+size_t(channel)*bands;
		for (int start=0; start<bands; start+=4) {
#if defined(_M_X64) || defined(__SSE2__)
			cw::spectral::ComplexBatch residualBatch{{1,1,1,1},{}};
#endif
			const int count=std::min(4,bands-start);
			for (int lane=0; lane<count; ++lane) {
				const int b=start+lane;
				auto &bin=bins[b];
				const auto previous=_impl::mul(bin.prevInput,hopRotations[b]);
				bin.prevInput=bin.input; // Carry the raw spectrum into the next record-only hop.
				if (!(_impl::norm(bin.input)>noiseFloor && _impl::norm(previous)>noiseFloor)) continue;
				const auto residual=_impl::mul<true>(bin.input,previous);
				phases[b].angle=std::arg(residual);
				phases[b].active=true;
#if defined(_M_X64) || defined(__SSE2__)
				if constexpr (BatchMappedPhase && std::is_same_v<Sample,float>) {
					residualBatch.real[lane]=residual.real();
					residualBatch.imag[lane]=residual.imag();
				}
#endif
			}
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchMappedPhase && std::is_same_v<Sample,float>) {
				float angles[4];
				_mm_storeu_ps(angles,cw::spectral::residualAngle(
					_mm_loadu_ps(residualBatch.real),_mm_loadu_ps(residualBatch.imag)));
				for (int lane=0; lane<count; ++lane) phases[start+lane].vectorAngle=angles[lane];
			}
#endif
		}
		recordHop->phaseMask|=1u<<channel;
	}

void processSpectrum(size_t step) {]=])
cw_half_replace([=[
			if (step < smoothEnergySteps) {
				smoothEnergy(step, smoothingBins);
				return;
			}
]=] [=[
			if (step < smoothEnergySteps) {
				const auto bit=1u<<step;
				if (replayHop && (replayHop->energyMask&bit)) {
					if (!step) {
						for (int c=0; c<channels; ++c) for (int b=0; b<bands; ++b)
							bandsForChannel(c)[b].inputEnergy=replayHop->inputEnergy[size_t(c)*bands+b];
						std::copy_n(replayHop->smoothed[0].data(),bands,energy.data());
					}
					std::copy_n(replayHop->smoothed[step].data(),bands,smoothedEnergy.data());
					smoothEnergyState=replayHop->energyState[step];
				} else {
					smoothEnergy(step,smoothingBins);
					if (recordHop) {
						if (!step) for (int c=0; c<channels; ++c) for (int b=0; b<bands; ++b)
							recordHop->inputEnergy[size_t(c)*bands+b]=bandsForChannel(c)[b].inputEnergy;
						std::copy_n(smoothedEnergy.data(),bands,recordHop->smoothed[step].data());
						recordHop->energyState[step]=smoothEnergyState;
						recordHop->energyMask|=bit;
					}
				}
				return;
			}
]=])
cw_half_replace("findPeaks();\n\t\t\t\treturn;\n\t\t\t}\n\t\t}\n\t\tif (step-- == 0)" [=[
				findPeaks();
				return;
			}
		}
		if (coldRecord) return;
		if (step-- == 0)]=])
cw_half_replace("void findPeaks() {\n\t\tpeaks.resize(0);" [=[
	void findPeaks() {
		peaks.resize(0);
		if (replayHop && replayHop->peaksReady && replayHop->sourcePeaks.size()<=peaks.capacity()) {
			for (const auto &peak : replayHop->sourcePeaks)
				peaks.emplace_back(Peak{peak.band,freqToBand(mapFreq(peak.frequency))});
			return;
		}
		if (recordHop) recordHop->peaksReady=true;
]=])
cw_half_replace("peaks.emplace_back(Peak{avgBand, freqToBand(mapFreq(avgFreq))});" [=[
				if (recordHop) recordHop->sourcePeaks.push_back({avgBand,avgFreq});
				else peaks.emplace_back(Peak{avgBand, freqToBand(mapFreq(avgFreq))});
]=])
cw_half_replace([=[
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchMappedPhase && std::is_same_v<Sample, float>) {
				// During priming, batch small mapped shifts at every playback speed.
]=] [=[
			const auto *sourcePhase=replayHop && (replayHop->phaseMask&(1u<<c))
				? replayHop->sourcePhase.data()+size_t(c)*bands : nullptr;
#if defined(_M_X64) || defined(__SSE2__)
			if constexpr (BatchMappedPhase && std::is_same_v<Sample, float>) {
				// During priming, batch small mapped shifts at every playback speed.
]=])
cw_half_replace("unsigned active = 0;" [=[
						float cachedAngle[4]{},cachedVectorAngle[4]{};
						unsigned active = 0;]=])
cw_half_replace([=[
							const auto &source = bins[nearest];
							if (!(_impl::norm(source.input) > noiseFloor && _impl::norm(source.prevInput) > noiseFloor)) continue;
							const auto residual = _impl::mul<true>(source.input, source.prevInput);
							residualInput.real[lane] = residual.real();
							residualInput.imag[lane] = residual.imag();
							sourceFreq[lane] = bandToFreq(Sample(nearest));
]=] [=[
							if (sourcePhase) {
								const auto &source=sourcePhase[nearest];
								if (!source.active) continue;
								cachedAngle[lane]=source.angle;
								cachedVectorAngle[lane]=source.vectorAngle;
							} else {
								const auto &source = bins[nearest];
								if (!(_impl::norm(source.input) > noiseFloor && _impl::norm(source.prevInput) > noiseFloor)) continue;
								const auto residual = _impl::mul<true>(source.input, source.prevInput);
								residualInput.real[lane] = residual.real();
								residualInput.imag[lane] = residual.imag();
							}
							sourceFreq[lane] = bandToFreq(Sample(nearest));]=])
cw_half_replace([=[
							auto scalar = active & cw::spectral::correctPhase4(residualInput, sourceFreq, outputFreq,
								twists, freqMultiplier, Sample(2*M_PI), Sample(interval));
]=] [=[
							const auto vectorAngle=sourcePhase?_mm_loadu_ps(cachedVectorAngle):
								cw::spectral::residualAngle(_mm_loadu_ps(residualInput.real),_mm_loadu_ps(residualInput.imag));
							auto scalar=active & cw::spectral::correctPhase4(vectorAngle,sourceFreq,outputFreq,
								twists,freqMultiplier,Sample(2*M_PI),Sample(interval));
]=])
cw_half_replace("const auto instantaneous = sourceFreq[lane] + std::arg(residual)/stepRadians;" [=[
								const auto angle=sourcePhase?cachedAngle[lane]:std::arg(residual);
								const auto instantaneous = sourceFreq[lane] + angle/stepRadians;]=])
cw_half_replace([=[
                    if (_impl::norm(point.input) > noiseFloor && _impl::norm(point.prevInput) > noiseFloor) {
                        Complex residual = _impl::mul<true>(point.input, point.prevInput);
                        Sample instantaneous = bandToFreq(Sample(nearest)) + std::arg(residual)/(Sample(2*M_PI)*stft.defaultInterval());
]=] [=[
                    if (sourcePhase ? sourcePhase[nearest].active
                                    : (_impl::norm(point.input) > noiseFloor && _impl::norm(point.prevInput) > noiseFloor)) {
                        const auto angle=sourcePhase ? sourcePhase[nearest].angle :
                            std::arg(_impl::mul<true>(point.input, point.prevInput));
                        const auto instantaneous=bandToFreq(Sample(nearest)) + angle/(Sample(2*M_PI)*stft.defaultInterval());
]=])
# Optional callback diagnostics. Instrument both consumers of the generated
# template in a probe build, with no calls or storage in the normal build.
if(CW_TEMPO_STAGE_TRACE)
 foreach(stage IN ITEMS Analysis Preliminary Prediction Synthesis)
  if(stage STREQUAL "Analysis")
   set(stage_anchor "void analyseInputStep(size_t step, size_t past=0) {")
  elseif(stage STREQUAL "Preliminary")
   set(stage_anchor "if (step < preliminarySteps) {")
  elseif(stage STREQUAL "Prediction")
   set(stage_anchor "if (step < splitMainPrediction) {")
  else()
   set(stage_anchor "if (step < (_splitComputation ? stft.scheduledSynthesisSteps() : stft.synthesiseSteps())) {")
  endif()
  cw_half_replace("${stage_anchor}" "${stage_anchor}\n\t\t\t\t::cw::tempoTrace::StageScope stageTimer(::cw::tempoTrace::Stage::${stage});")
 endforeach()
 string(PREPEND cw_stretch_header "#include \"engine/TempoStageTrace.h\"\n")
endif()
file(WRITE "${CW_PRECISE_STRETCH_INCLUDE}/signalsmith-stretch/signalsmith-stretch.h"
 "/*\n${cw_stretch_license}\nCentweave local changes: exact interval reanalysis, deterministic seek seed, equivalent floor indices, mapped phase correction, reset/full-silent-seek warmup, optional identical-channel input analysis, incremental input snapshots, direct single-frame output, hop-sized split output bounded preliminary prediction steps and exact half-rate analysis reuse, x64 batched mapped phase correction, and bounded onset-state copying.\n*/\n#include \"engine/SpectralPhaseBatch.h\"\n#include <array>\n#include <bit>\n#include <cstdint>\n${cw_stretch_header}")
