/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

// Don't pass more than about 40ms worth of audio data to Resample()
// at a time.

#include <mednafen/mednafen.h>
#include <mednafen/state.h>
#include "OwlResampler.h"
#include <compat/msvc.h>

#define _USE_MATH_DEFINES
#include <math.h>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
 #define OWL_SSE2
 #include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
 #define OWL_NEON64
 #include <arm_neon.h>
#elif defined(__ARM_NEON__)
 #include <arm_neon.h>
#endif

#ifdef __FAST_MATH__
 #error "OwlResampler.cpp not compatible with unsafe math optimizations!"
#endif

OwlBuffer::OwlBuffer()
{
 assert(sizeof(I32_F_Pudding) == 4);
 assert(sizeof(float) == 4);

 memset(HRBuf, 0, sizeof(HRBuf));

 accum = 0;
 filter_state[0] = 0;
 filter_state[1] = 0;

 leftover = 0;

 InputIndex = 0;
 InputPhase = 0;

 debias = 0;
}


OwlBuffer::~OwlBuffer()
{



}

void OwlBuffer::StateAction(StateMem* sm, const unsigned load, const bool data_only, const char* sname_prefix, const unsigned scount)
{
 unsigned InBuf = scount;

 SFORMAT StateRegs[] =
 {
  SFVAR(accum),
  SFVAR(leftover),

  SFARRAY64(filter_state, 2),

  SFVAR(InputIndex),

  SFVAR(InputPhase),

  SFVAR(debias),

  SFVAR(InBuf),

  SFEND
 };

 MDFNSS_StateAction(sm, load, data_only, StateRegs, sname_prefix, false);

 if(load)
 {
  if(leftover < 0)
   leftover = 0;

  if(leftover > HRBUF_LEFTOVER_PADDING)
   leftover = HRBUF_LEFTOVER_PADDING;

  if(InBuf > 65536)
   InBuf = 65536;
 }

 char lod_sname[256];
 snprintf(lod_sname, sizeof(lod_sname), "%s_LOD", sname_prefix);

 SFORMAT StateRegs_LOD[] =
 {
  SFARRAY32(Buf() - leftover, leftover + InBuf + HRBUF_OVERFLOW_PADDING),
  SFEND
 };

 MDFNSS_StateAction(sm, load, data_only, StateRegs_LOD, lod_sname, false);
}

template<unsigned DoExMix, bool Integrate, unsigned IntegrateShift, bool Lowpass, bool Highpass, bool FloatOutput>
static INLINE int32 ProcessLoop(unsigned count, int32 a, int32* b, int32* exmix0 = NULL, int32* exmix1 = NULL, unsigned lp_shift = 0, unsigned hp_shift = 0, int64* f_in = NULL)
{
 int64 lp_f;
 int64 hp_f;

 if(Lowpass)
 {
  lp_f = f_in[0];
 }

 if(Highpass)
 {
  hp_f = f_in[1];
 }

 while(count--)
 {
  int32 tmp;

  if(Integrate)
  {
   a += *b;
   tmp = a >> IntegrateShift;
  }
  else
   tmp = *b;

  if(Lowpass)
  {
   lp_f += ((int64)((uint64)(int64)tmp << 16) - lp_f) >> lp_shift;
   tmp = lp_f >> 16;
  }

  if(Highpass)
  {
   hp_f += ((int64)((uint64)(int64)tmp << 16) - hp_f) >> hp_shift;
   tmp = tmp - (hp_f >> 16);
  }

  if(DoExMix >= 1)
  {
   tmp += *exmix0;
   exmix0++;
  }

  if(DoExMix >= 2)
  {
   tmp += *exmix1;
   exmix1++;
  }

  if(FloatOutput)
   *(float*)b = tmp;
  else
   *b = tmp;

  b++;
 }

 if(Lowpass)
  f_in[0] = lp_f;

 if(Highpass)
  f_in[1] = hp_f;

 return(a);
}

void OwlBuffer::ResampleSkipped(unsigned count)
{
 memmove(HRBuf, &HRBuf[count], HRBUF_OVERFLOW_PADDING * sizeof(HRBuf[0]));
 memset(&HRBuf[HRBUF_OVERFLOW_PADDING], 0, count * sizeof(HRBuf[0]));
}

void OwlBuffer::Integrate(unsigned count, RavenBuffer* mixin0, RavenBuffer* mixin1)
{
 // Lower lp_shift = less lowpass effect, higher hp_shift = less highpass effect.
 const unsigned lp_shift = 2;
 const unsigned hp_shift = 14;

 if(mixin0 && mixin1)
  accum = ProcessLoop<2, true, 3, true, true, true>(count, accum, Buf(), mixin0->Buf(), mixin1->Buf(),	lp_shift, hp_shift, filter_state);
 else if(mixin0)
  accum = ProcessLoop<1, true, 3, true, true, true>(count, accum, Buf(), mixin0->Buf(), NULL,		lp_shift, hp_shift, filter_state);
 else
  accum = ProcessLoop<0, true, 3, true, true, true>(count, accum, Buf(), NULL, 	 NULL,		lp_shift, hp_shift, filter_state);
}

//
//
//

RavenBuffer::RavenBuffer()
{
 memset(BB, 0, sizeof(BB));

 accum = 0;

 filter_state[0] = 0;
 filter_state[1] = 0;
}


RavenBuffer::~RavenBuffer()
{



}



void RavenBuffer::Finish(unsigned count)
{
 memmove(BB, &BB[count], OwlBuffer::HRBUF_OVERFLOW_PADDING * sizeof(BB[0]));
 memset(&BB[OwlBuffer::HRBUF_OVERFLOW_PADDING], 0, count * sizeof(BB[0]));
}



static void kaiser_window( double* io, int count, double beta )
{
        int const accuracy = 16; //12;

        double* end = io + count;

        double beta2    = beta * beta * (double) -0.25;
        double to_fract = beta2 / ((double) count * count);
        double i        = 0;
        double rescale = 0; // Doesn't need an initializer, to shut up gcc

        for ( ; io < end; ++io, i += 1 )
        {
                double x = i * i * to_fract - beta2;
                double u = x;
                double k = x + 1;

                double n = 2;
                do
                {
                        u *= x / (n * n);
                        n += 1;
                        k += u;
                }
                while ( k <= u * (1 << accuracy) );

                if ( !i )
                        rescale = 1 / k; // otherwise values get large

                *io *= k * rescale;
        }
}

static void gen_sinc( double* out, int size, double cutoff, double kaiser )
{
	assert( size % 2 == 0 ); // size must be enev
 
	int const half_size = size / 2;
	double* const mid = &out [half_size];
 
	// Generate right half of sinc
	for ( int i = 0; i < half_size; i++ )
	{
		double angle = (i * 2 + 1) * (M_PI / 2);
		mid [i] = sin( angle * cutoff ) / angle;
	}
 
	kaiser_window( mid, half_size, kaiser );
 
	// Mirror for left half
	for ( int i = 0; i < half_size; i++ )
		out [i] = mid [half_size - 1 - i];
}
 
static void normalize( double* io, int size, double gain = 1.0 )
{
	double sum = 0;
	for ( int i = 0; i < size; i++ )
		sum += io [i];

	double scale = gain / sum;
	for ( int i = 0; i < size; i++ )
		io [i] *= scale;
}


#if defined(__ARM_NEON__) && !defined(OWL_NEON64)
 #include "OwlResampler_neon.inc"

 // The NEON loop does 16 MACs per iteration.
 #define OWL_MAC_GRANULARITY 16
#else
 // The other loops keep four running sums, whatever the instruction set, so
 // they all add up in the same order.
 #define OWL_MAC_GRANULARITY 4
#endif

static INLINE void DoMAC(const float *wave, const float *coeffs, int32 count, int32 *accum_output)
{
#if defined(OWL_SSE2)
 __m128 acc = _mm_setzero_ps();

 for(int c = 0; c < count; c += 4)
  acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(wave + c), _mm_load_ps(coeffs + c)));

 acc = _mm_add_ps(acc, _mm_movehl_ps(acc, acc));
 acc = _mm_add_ss(acc, _mm_shuffle_ps(acc, acc, 1));
 *accum_output = _mm_cvttss_si32(acc);
#elif defined(OWL_NEON64)
 float32x4_t acc = vdupq_n_f32(0);
 float32x2_t sum;

 for(int c = 0; c < count; c += 4)
  acc = vfmaq_f32(acc, vld1q_f32(wave + c), vld1q_f32(coeffs + c));

 sum = vadd_f32(vget_low_f32(acc), vget_high_f32(acc));
 *accum_output = (int32)vget_lane_f32(vpadd_f32(sum, sum), 0);
#elif defined(__ARM_NEON__)
 DoMAC_NEON((float*)wave, (float*)coeffs, count, accum_output);
#else
 float acc[4] = { 0, 0, 0, 0 };

 for(int c = 0; MDFN_LIKELY(c < count); c += 4)
 {
  acc[0] += wave[c + 0] * coeffs[c + 0];
  acc[1] += wave[c + 1] * coeffs[c + 1];
  acc[2] += wave[c + 2] * coeffs[c + 2];
  acc[3] += wave[c + 3] * coeffs[c + 3];
 }

 *accum_output = (acc[0] + acc[2]) + (acc[1] + acc[3]);
#endif
}

// Four samples side by side, so that the additions of one do not wait for each
// other. Every sample comes out as DoMAC() would give it.
static INLINE void DoMAC4(const float *const *wave, const float *const *coeffs, int32 count, int32 *accum_output)
{
#if defined(OWL_SSE2)
 const float *w0 = wave[0], *w1 = wave[1], *w2 = wave[2], *w3 = wave[3];
 const float *c0 = coeffs[0], *c1 = coeffs[1], *c2 = coeffs[2], *c3 = coeffs[3];
 __m128 a0 = _mm_setzero_ps();
 __m128 a1 = a0, a2 = a0, a3 = a0;
 __m128 t0, t1, t2, t3;

 for(int c = 0; c < count; c += 4)
 {
  a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(w0 + c), _mm_load_ps(c0 + c)));
  a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(w1 + c), _mm_load_ps(c1 + c)));
  a2 = _mm_add_ps(a2, _mm_mul_ps(_mm_loadu_ps(w2 + c), _mm_load_ps(c2 + c)));
  a3 = _mm_add_ps(a3, _mm_mul_ps(_mm_loadu_ps(w3 + c), _mm_load_ps(c3 + c)));
 }

 // (lane 0 + lane 2) + (lane 1 + lane 3), for all four at once
 t0 = _mm_unpacklo_ps(a0, a1);
 t1 = _mm_unpackhi_ps(a0, a1);
 t2 = _mm_unpacklo_ps(a2, a3);
 t3 = _mm_unpackhi_ps(a2, a3);
 t0 = _mm_add_ps(t0, t1);
 t2 = _mm_add_ps(t2, t3);
 _mm_storeu_si128((__m128i*)accum_output, _mm_cvttps_epi32(
    _mm_add_ps(_mm_movelh_ps(t0, t2), _mm_movehl_ps(t2, t0))));
#elif defined(OWL_NEON64)
 const float *w0 = wave[0], *w1 = wave[1], *w2 = wave[2], *w3 = wave[3];
 const float *c0 = coeffs[0], *c1 = coeffs[1], *c2 = coeffs[2], *c3 = coeffs[3];
 float32x4_t a0 = vdupq_n_f32(0);
 float32x4_t a1 = a0, a2 = a0, a3 = a0;
 float32x4_t t0, t2;

 for(int c = 0; c < count; c += 4)
 {
  a0 = vfmaq_f32(a0, vld1q_f32(w0 + c), vld1q_f32(c0 + c));
  a1 = vfmaq_f32(a1, vld1q_f32(w1 + c), vld1q_f32(c1 + c));
  a2 = vfmaq_f32(a2, vld1q_f32(w2 + c), vld1q_f32(c2 + c));
  a3 = vfmaq_f32(a3, vld1q_f32(w3 + c), vld1q_f32(c3 + c));
 }

 t0 = vaddq_f32(vzip1q_f32(a0, a1), vzip2q_f32(a0, a1));
 t2 = vaddq_f32(vzip1q_f32(a2, a3), vzip2q_f32(a2, a3));
 vst1q_s32(accum_output, vcvtq_s32_f32(vaddq_f32(
    vcombine_f32(vget_low_f32(t0), vget_low_f32(t2)),
    vcombine_f32(vget_high_f32(t0), vget_high_f32(t2)))));
#else
 for(int i = 0; i < 4; i++)
  DoMAC(wave[i], coeffs[i], count, &accum_output[i]);
#endif
}


template<typename T, unsigned sa>
static T SDP2(T v)
{
 T tmp;

 tmp = (v >> ((sizeof(T) * 8) - 1)) & (((T)1 << sa) - 1);
 
 return ((v + tmp) >> sa);
}

int32 OwlResampler::Resample(OwlBuffer* in, const uint32 in_count, int16* out, const uint32 max_out_count, const bool reverse)
{
	if(reverse)
	{
	 int32* a = in->Buf();
	 int32* b = in->Buf() + in_count - 1;

	 while(MDFN_LIKELY(a < b))
	 {
	  swap_T<int32>(*a, *b);
	  a++;
	  b--;
	 }
	}

	//
	//
	//
	uint32 count = 0;
	const uint32 in_count_WLO = in->leftover + in_count;
	const uint32 max = max_T<int64>(0, (int64)in_count_WLO - NumCoeffs);
	const PhaseInfo* phases = &PInfos[0];
	const float* InSamps = &(in->BufPudding() - in->leftover)->f;
	const int32 coeff_count = NumCoeffs;
	const int64 debias_mult = debias_multiplier;
        uint32 InputPhase = in->InputPhase;
        uint32 InputIndex = in->InputIndex;
	int64 debias = in->debias;
	int32 leftover;

	if(MDFN_UNLIKELY(InputPhase >= NumPhases))
	 InputPhase = 0;

        while(InputIndex < max)
        {
	 const float* wave[4];
	 const float* coeffs[4];
	 int32 samples[4];
	 unsigned n = 0;

	 do
	 {
	  wave[n]   = &InSamps[InputIndex];
	  coeffs[n] = phases[InputPhase].Coeffs;
	  n++;

	  InputPhase = phases[InputPhase].Next;
	  InputIndex += phases[InputPhase].Step;
	 } while(n < 4 && InputIndex < max);

	 if(n == 4)
	  DoMAC4(wave, coeffs, coeff_count, samples);
	 else
	 {
	  for(unsigned i = 0; i < n; i++)
	   DoMAC(wave[i], coeffs[i], coeff_count, &samples[i]);
	 }

	 for(unsigned i = 0; i < n; i++)
	 {
	  const int32 sample = samples[i];
	  int32 s;

          debias += (((int64)((uint64)(int64)sample << 16) - debias) * debias_mult) >> 16;
          s = SDP2<int32, 8>(sample - (debias >> 16));
	  if(s < -32768)
	   s = -32768;
	  else if(s > 32767)
	   s = 32767;
	  out[count * 2] = s;
	  count++;
	 }
        }

	in->debias = debias;

        if(InputIndex > in_count_WLO)
	{
	 leftover = 0;
	 InputIndex -= in_count_WLO;
	}
	else
	{
	 leftover = (int32)in_count_WLO - (int32)InputIndex;
	 InputIndex = 0;
	}

        memmove(in->Buf() - leftover,
	        in->Buf() + in_count - leftover,
		sizeof(int32) * (leftover + OwlBuffer::HRBUF_OVERFLOW_PADDING));

        memset(in->Buf() + OwlBuffer::HRBUF_OVERFLOW_PADDING, 0, sizeof(int32) * in_count);

	in->leftover = leftover;
	in->InputPhase = InputPhase;
	in->InputIndex = InputIndex;

	return count;
}

void OwlResampler::ResetBufResampState(OwlBuffer* buf)
{
 memset(buf->HRBuf, 0, sizeof(buf->HRBuf[0]) * OwlBuffer::HRBUF_LEFTOVER_PADDING);
 buf->InputPhase = 0;
}


OwlResampler::~OwlResampler()
{

}

//
// Flush denormals, and coefficients that could lead to denormals, to zero.
//
static float FilterDenormal(float v)
{
 union
 {
  float f;
  uint32 i;
 } cat_pun;

 cat_pun.f = v;

 if(((cat_pun.i >> 23) & 0xFF) <= 24)	// Maybe < 24 is more correct?
  return(0);

 return(v);
}

OwlResampler::OwlResampler(double input_rate, double output_rate, double rate_error, double debias_corner, int quality, double nyq_fudge)
{
 double* FilterBuf;
 double cutoff;
 double required_bandwidth;
 double k_beta;
 double k_d;

 for(int i = 0; i < 256; i++)
 {
  int a = SDP2<int32, 3>(i);
  int b = SDP2<int32, 3>(-i);
  int c = i / (1 << 3);

  assert(a == -b && a == c);
 }

 assert(sizeof(OwlBuffer::I32_F_Pudding) == 4);

 InputRate = input_rate;
 OutputRate = output_rate;
 RateError = rate_error;
 DebiasCorner = debias_corner;
 Quality = quality;

 // Get the number of phases required, and adjust ratio.
 {
  double s_ratio = (double)input_rate / output_rate;
  double findo = 0;
  uint32 count = 0;
  uint32 findo_i;

  do
  {
   count++;
   findo += s_ratio;
  } while( fabs(1.0 - ((floor(0.5 + findo) / count) / s_ratio)) > rate_error);

  s_ratio = floor(0.5 + findo) / count;
  findo_i = (uint32) floor(0.5 + findo);
  NumPhases = count;

  PInfos.resize(NumPhases);

  uint32 last_indoo = 0;
  for(unsigned int i = 0; i < NumPhases; i++)
  {
   uint32 index_pos = i * findo_i / NumPhases;

   PInfos[i].Next = (i + 1) % (NumPhases);
   PInfos[i].Step = index_pos - last_indoo;
   last_indoo = index_pos;
  }
  PInfos[0].Step = findo_i - last_indoo;

  Ratio_Dividend = findo_i;
  Ratio_Divisor = NumPhases;
 }

 static const struct
 {
  double beta;
  double d;
  double obw;
 } QualityTable[7] =
 {
  {  5.658, 3.62,  0.65 },
  {  6.764, 4.32,  0.70 },
  {  7.865, 5.00,  0.75 },
  {  8.960, 5.70,  0.80 },
  { 10.056, 6.40,  0.85 },
  { 10.056, 6.40,  0.90 },

  { 10.056, 6.40,  0.9333 }, // 1.0 - (6.40 / 96)
 };

 assert(quality >= 0 && quality <= 6);

 k_beta = QualityTable[quality].beta;
 k_d = QualityTable[quality].d;


 //
 // As far as filter frequency response design goes, we clamp the output rate parameter
 // to keep PCE CD and PC-FX CD-DA sample amplitudes from going wild since we're not resampling CD-DA totally properly.
 //
#define OWLRESAMP_FCALC_RATE_CLAMP 48000.0 //128000.0 //192000.0 //96000.0

 // A little SOMETHING to widen the transition band a bit to reduce computational complexity with higher output rates.
 const double something = min_T<double>(OWLRESAMP_FCALC_RATE_CLAMP, (48000.0 + min_T<double>(OWLRESAMP_FCALC_RATE_CLAMP, output_rate)) / 2 / QualityTable[quality].obw);

 //
 // Note: Cutoff calculation is performed again(though slightly differently) down below after the SIMD check.
 //
 cutoff = QualityTable[quality].obw * (min_T<double>(something, min_T<double>(input_rate, output_rate)) / input_rate);

 required_bandwidth = (min_T<double>(OWLRESAMP_FCALC_RATE_CLAMP, min_T<double>(input_rate, output_rate)) / input_rate) - cutoff;

 NumCoeffs = ceil(k_d / required_bandwidth);

 //
 // Put this lower limit BEFORE the SIMD stuff, otherwise the NumCoeffs calculation will be off.
 //
 if(NumCoeffs < 16)
  NumCoeffs = 16;

 NumCoeffs = (NumCoeffs + OWL_MAC_GRANULARITY - 1) &~ (OWL_MAC_GRANULARITY - 1);

 //
 // Don't alter NumCoeffs anymore from here on.
 //

 //
 // Adjust cutoff now that NumCoeffs may have been increased.
 //
 cutoff = min_T<double>(QualityTable[quality].obw * something / input_rate, (min_T<double>(input_rate, output_rate) / input_rate - ((double)k_d / NumCoeffs)));

 cutoff *= nyq_fudge;
 if(ceil(cutoff) > 1.0)
  cutoff = 1.0;  

 assert(NumCoeffs <= OwlBuffer::HRBUF_LEFTOVER_PADDING);

 CoeffsBuffer.resize((256 / sizeof(float)) + NumCoeffs * NumPhases);

 for(unsigned int i = 0; i < NumPhases; i++)
  PInfos[i].Coeffs = (float *)(((uintptr_t)&CoeffsBuffer[0] + 0xFF) &~ 0xFF) + (i * NumCoeffs);

 FilterBuf = new double[NumCoeffs * NumPhases];
 gen_sinc(&FilterBuf[0], NumCoeffs * NumPhases, cutoff / NumPhases, k_beta);
 normalize(&FilterBuf[0], NumCoeffs * NumPhases); 

 for(unsigned int phase = 0; phase < NumPhases; phase++)
 {
  const unsigned sp = (NumPhases - 1 - (((uint64)phase * Ratio_Dividend) % NumPhases));
  const unsigned tp = phase;

  for(unsigned int i = 0; i < NumCoeffs; i++)
  {
   double tmpcod = FilterBuf[i * NumPhases + sp] * NumPhases;	// Tasty cod.

   PInfos[tp].Coeffs[i] = FilterDenormal(tmpcod);
  }

 }

 assert(debias_corner < (output_rate / 16));
 debias_multiplier = (uint32)(((uint64)1 << 16) * debias_corner / output_rate);

 delete[] FilterBuf;
}
