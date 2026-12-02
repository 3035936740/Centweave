// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>

namespace cw::spectral {

struct ComplexBatch {
    float real[4], imag[4];
};

inline __m128 select(__m128 mask, __m128 yes, __m128 no) noexcept {
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
}

// The octant reduction limits the argument of the odd polynomial to
// [-tan(pi/8), tan(pi/8)]. Inactive lanes are supplied with (1, 0).
inline __m128 residualAngle(__m128 real, __m128 imag) noexcept {
    const auto sign = _mm_set1_ps(-0.f);
    const auto x = _mm_andnot_ps(sign, real);
    const auto y = _mm_andnot_ps(sign, imag);
    const auto swap = _mm_cmpgt_ps(y, x);
    const auto small = _mm_min_ps(x, y), large = _mm_max_ps(x, y);
    const auto diagonal = _mm_cmpgt_ps(small, _mm_mul_ps(large, _mm_set1_ps(0.41421356237f)));
    const auto reduced = _mm_div_ps(
        select(diagonal, _mm_sub_ps(small, large), small),
        select(diagonal, _mm_add_ps(small, large), large));
    const auto z = _mm_mul_ps(reduced, reduced);
    auto p = _mm_set1_ps(1.f/17);
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(-1.f/15));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(1.f/13));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(-1.f/11));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(1.f/9));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(-1.f/7));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(1.f/5));
    p = _mm_add_ps(_mm_mul_ps(p,z), _mm_set1_ps(-1.f/3));
    auto angle = _mm_add_ps(reduced, _mm_mul_ps(_mm_mul_ps(reduced,z),p));
    angle = _mm_add_ps(angle, _mm_and_ps(diagonal, _mm_set1_ps(0.78539816339f)));
    angle = select(swap, _mm_sub_ps(_mm_set1_ps(1.57079632679f), angle), angle);
    const auto negativeReal = _mm_castsi128_ps(_mm_srai_epi32(_mm_castps_si128(real), 31));
    angle = select(negativeReal, _mm_sub_ps(_mm_set1_ps(3.14159265359f), angle), angle);
    return _mm_xor_ps(angle, _mm_and_ps(sign, imag));
}

inline unsigned correctPhase4(__m128 angle, const float *source,
    const float *output, ComplexBatch &twists, float multiplier, float twoPi, float interval) noexcept {
    const auto radians = twoPi*interval;
    const auto residual = _mm_div_ps(angle, _mm_set1_ps(radians));
    const auto sourceFreq = _mm_loadu_ps(source);
    const auto instant = _mm_add_ps(sourceFreq, residual);
    // If the error bound crosses a float rounding boundary for the recovered
    // frequency, the scalar argument decides which frequency to use.
    const auto error = _mm_set1_ps(6e-7f/radians);
    const auto lower = _mm_add_ps(sourceFreq, _mm_sub_ps(residual, error));
    const auto upper = _mm_add_ps(sourceFreq, _mm_add_ps(residual, error));
    const auto stableInstant = _mm_cmpeq_ps(lower, upper);
    const auto phase = _mm_mul_ps(_mm_mul_ps(
        _mm_sub_ps(_mm_mul_ps(instant, _mm_set1_ps(multiplier)), _mm_loadu_ps(output)),
        _mm_set1_ps(twoPi)), _mm_set1_ps(interval));
    const auto half = _mm_set1_ps(.5f);
    const auto sign = _mm_set1_ps(-0.f);
    const auto absPhase = _mm_andnot_ps(sign, phase);
    // Leave boundary classifications to the exact scalar implementation.
    const auto edge = _mm_set1_ps(0.000001f);
    const auto internal = _mm_and_ps(_mm_cmpgt_ps(instant, edge),
        _mm_cmplt_ps(instant, _mm_sub_ps(half, edge)));
    const auto nearSource = _mm_and_ps(_mm_cmpge_ps(instant, _mm_sub_ps(_mm_setzero_ps(), edge)),
        _mm_cmple_ps(instant, _mm_add_ps(half, edge)));
    const auto useVector = _mm_and_ps(stableInstant,
        _mm_and_ps(internal, _mm_cmple_ps(absPhase, _mm_set1_ps(128.f))));
    const auto useScalar = _mm_andnot_ps(useVector,
        _mm_or_ps(nearSource, _mm_cmpunord_ps(instant, instant)));

    // Nearest quadrant is sufficient even when the product rounds at a tie.
    // Split pi/2 into high and low terms to retain precision after reduction.
    const auto safePhase = _mm_and_ps(phase, useVector);
    const auto turns = _mm_mul_ps(safePhase, _mm_set1_ps(0.63661977237f));
    const auto offset = _mm_or_ps(_mm_set1_ps(.5f), _mm_and_ps(turns, sign));
    const auto quadrant = _mm_cvttps_epi32(_mm_add_ps(turns, offset));
    const auto q = _mm_cvtepi32_ps(quadrant);
    const auto a = _mm_sub_ps(_mm_sub_ps(safePhase, _mm_mul_ps(q, _mm_set1_ps(1.5703125f))),
        _mm_mul_ps(q, _mm_set1_ps(4.83826794897e-4f)));
    const auto z = _mm_mul_ps(a, a);
    auto sine = _mm_set1_ps(1.f/362880);
    sine = _mm_add_ps(_mm_mul_ps(sine,z), _mm_set1_ps(-1.f/5040));
    sine = _mm_add_ps(_mm_mul_ps(sine,z), _mm_set1_ps(1.f/120));
    sine = _mm_add_ps(_mm_mul_ps(sine,z), _mm_set1_ps(-1.f/6));
    sine = _mm_add_ps(a, _mm_mul_ps(_mm_mul_ps(a,z),sine));
    auto cosine = _mm_set1_ps(1.f/40320);
    cosine = _mm_add_ps(_mm_mul_ps(cosine,z), _mm_set1_ps(-1.f/720));
    cosine = _mm_add_ps(_mm_mul_ps(cosine,z), _mm_set1_ps(1.f/24));
    cosine = _mm_add_ps(_mm_mul_ps(cosine,z), _mm_set1_ps(-.5f));
    cosine = _mm_add_ps(_mm_set1_ps(1.f), _mm_mul_ps(z,cosine));
    const auto one = _mm_set1_epi32(1);
    const auto two = _mm_set1_epi32(2);
    const auto swap = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(quadrant,one),one));
    const auto flipReal = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(_mm_add_epi32(quadrant,one),two),30));
    const auto flipImag = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(quadrant,two),30));
    const auto originalReal = _mm_loadu_ps(twists.real);
    const auto originalImag = _mm_loadu_ps(twists.imag);
    const auto magnitude = _mm_sqrt_ps(
        _mm_add_ps(_mm_mul_ps(originalReal, originalReal), _mm_mul_ps(originalImag, originalImag)));

    const auto correctedReal = _mm_mul_ps(magnitude, _mm_xor_ps(select(swap,sine,cosine),flipReal));
    const auto correctedImag = _mm_mul_ps(magnitude, _mm_xor_ps(select(swap,cosine,sine),flipImag));
    _mm_storeu_ps(twists.real, select(useVector, correctedReal, originalReal));
    _mm_storeu_ps(twists.imag, select(useVector, correctedImag, originalImag));
    return unsigned(_mm_movemask_ps(useScalar));
}

inline unsigned correctPhase4(const ComplexBatch &residualInput, const float *source,
    const float *output, ComplexBatch &twists, float multiplier, float twoPi, float interval) noexcept {
    return correctPhase4(residualAngle(_mm_loadu_ps(residualInput.real), _mm_loadu_ps(residualInput.imag)),
                         source, output, twists, multiplier, twoPi, interval);
}

// Match two complex interpolations with identical endpoint weights.
inline void interpolateInputs(float *result, __m128 lower, __m128 upper, float fraction) noexcept {
    _mm_storeu_ps(result, _mm_add_ps(lower, _mm_mul_ps(_mm_sub_ps(upper, lower), _mm_set1_ps(fraction))));
}

// The primary channel has already committed its vertical phase. When both
// predictions use identical input, the second lock is independent per bin.
inline void lockIdenticalStereo4(ComplexBatch &primary, const ComplexBatch &input,
    const float *energy,float floor) noexcept {
    const auto inReal = _mm_loadu_ps(input.real);
    const auto inImag = _mm_loadu_ps(input.imag);
    const auto inputNorm = _mm_add_ps(_mm_mul_ps(inReal,inReal),_mm_mul_ps(inImag,inImag));
    const auto twistImag = _mm_sub_ps(_mm_mul_ps(inReal,inImag),_mm_mul_ps(inImag,inReal));
    const auto leftReal = _mm_loadu_ps(primary.real);
    const auto leftImag = _mm_loadu_ps(primary.imag);
    auto phaseReal = _mm_sub_ps(_mm_mul_ps(leftReal,inputNorm),_mm_mul_ps(leftImag,twistImag));
    auto phaseImag = _mm_add_ps(_mm_mul_ps(leftReal,twistImag),_mm_mul_ps(leftImag,inputNorm));
    auto phaseNorm = _mm_add_ps(_mm_mul_ps(phaseReal,phaseReal),_mm_mul_ps(phaseImag,phaseImag));
    const auto noiseFloor = _mm_set1_ps(floor);
    const auto weak = _mm_cmple_ps(phaseNorm,noiseFloor);
    phaseReal = select(weak,inReal,phaseReal);
    phaseImag = select(weak,inImag,phaseImag);
    phaseNorm = select(weak,_mm_add_ps(inputNorm,noiseFloor),phaseNorm);
    const auto scale = _mm_sqrt_ps(_mm_div_ps(_mm_loadu_ps(energy),phaseNorm));
    _mm_storeu_ps(primary.real,_mm_mul_ps(phaseReal,scale));
    _mm_storeu_ps(primary.imag,_mm_mul_ps(phaseImag,scale));
}

inline void mixPhase4(ComplexBatch &output, const ComplexBatch &twists,
    const float *previousEnergy, const float *currentEnergy, float floor) noexcept {
    const auto real = _mm_loadu_ps(output.real);
    const auto imag = _mm_loadu_ps(output.imag);
    const auto twistReal = _mm_loadu_ps(twists.real);
    const auto twistImag = _mm_loadu_ps(twists.imag);
    const auto energy = _mm_add_ps(
        _mm_max_ps(_mm_loadu_ps(currentEnergy), _mm_loadu_ps(previousEnergy)), _mm_set1_ps(floor));
    const auto phaseReal = _mm_sub_ps(_mm_mul_ps(real, twistReal), _mm_mul_ps(imag, twistImag));
    const auto phaseImag = _mm_add_ps(_mm_mul_ps(real, twistImag), _mm_mul_ps(imag, twistReal));
    _mm_storeu_ps(output.real, _mm_div_ps(phaseReal, energy));
    _mm_storeu_ps(output.imag, _mm_div_ps(phaseImag, energy));
}

}
#endif
