/// \file
/// \brief Sound filtering code

#include "types.h"

#include "sound.h"
#include "x6502.h"
#include "fceu.h"
#include "filter.h"

#include "fcoeffs.h"

#include <cmath>
#include <cstdio>

static int32 sq2coeffs[SQ2NCOEFFS];
static int32 coeffs[NCOEFFS];

static uint32 mrindex;
static uint32 mrratio;

// Phase 2: the pan-delta buses use the same filters as the legacy mono bus,
// but keep independent IIR state so panning cannot disturb mono output.
static int64 stereo_acc1[2] = { 0, 0 };
static int64 stereo_acc2[2] = { 0, 0 };
static int64 stereo_lowpass_acc[2] = { 0, 0 };

// Phase 2.0.3: keep the legacy mono resampler/filter path authoritative.
// Stereo/Pan only supplies a side-delta layer.  These pointers let high-level
// expansion audio (notably VRC7) add its base sample and pan deltas during the
// exact same post-resample point used by the original mono engine.
static int32* stereo_post_left = NULL;
static int32* stereo_post_right = NULL;
static int stereo_post_active = 0;

void ResetStereoFilterState(void)
{
	stereo_acc1[0] = stereo_acc1[1] = 0;
	stereo_acc2[0] = stereo_acc2[1] = 0;
	stereo_lowpass_acc[0] = stereo_lowpass_acc[1] = 0;
}

void SexyFilterStereoDelta(int32 *in, int32 *out, int32 count, int side)
{
	if (side < 0 || side > 1) side = 0;
	int32 mul1 = (94 << 16) / FSettings.SndRate;
	int32 mul2 = (24 << 16) / FSettings.SndRate;
	int32 vmul = (FSettings.SoundVolume << 16) * 3 / 4 / 100;
	if (FSettings.soundq) vmul /= 4;
	else vmul *= 2;

	int64 &acc1 = stereo_acc1[side];
	int64 &acc2 = stereo_acc2[side];
	while (count--)
	{
		int64 ino = (int64)*in * vmul;
		acc1 += ((ino - acc1) * mul1) >> 16;
		acc2 += ((ino - acc1 - acc2) * mul2) >> 16;
		*in = 0;
		int32 t = (int32)((acc1 - ino + acc2) >> 16);
		if (t > 32767) t = 32767;
		if (t < -32768) t = -32768;
		*out = t;
		++in; ++out;
	}
}

void SexyFilter2StereoDelta(int32 *in, int32 count, int side)
{
	if (side < 0 || side > 1) side = 0;
	int64 &acc = stereo_lowpass_acc[side];
	while (count--)
	{
		int64 dropcurrent = (int32(uint32(*in) << 16) - acc) >> 3;
		acc += dropcurrent;
		*in = (int32)(acc >> 16);
		++in;
	}
}

void SexyFilter2(int32 *in, int32 count)
{
 #ifdef moo
 static int64 acc=0;
 double x,p;
 int64 c;

 x=2*M_PI*6000/FSettings.SndRate;
 p=((double)2-cos(x)) - sqrt(pow((double)2-cos(x),2) -1 );

 c=p*0x100000;
 //printf("%f\n",(double)c/0x100000);
 #endif
 static int64 acc=0;

 while(count--)
 {
  int64 dropcurrent;
  dropcurrent=( int32(uint32(*in)<<16)-acc)>>3;

  acc+=dropcurrent;
  *in=acc>>16;
  in++;
  //acc=((int64)0x100000-c)* *in + ((c*acc)>>20);
  //*in=acc>>20;
  //in++;
 }
}

void SexyFilter(int32 *in, int32 *out, int32 count)
{
 static int64 acc1=0,acc2=0;
 int32 mul1,mul2,vmul;

 mul1=(94<<16)/FSettings.SndRate;
 mul2=(24<<16)/FSettings.SndRate;
 vmul=(FSettings.SoundVolume<<16)*3/4/100;

 //FCEU_DispMessage("SoundVolume %d, vmul %d",0,FSettings.SoundVolume,vmul);
 if(FSettings.soundq) vmul/=4;
 else vmul*=2;			/* TODO:  Increase volume in low quality sound rendering code itself */

 while(count)
 {
  int64 ino=(int64)*in*vmul;
  acc1+=((ino-acc1)*mul1)>>16;
  acc2+=((ino-acc1-acc2)*mul2)>>16;
  //printf("%d ",*in);
  *in=0;
  {
   int32 t=(acc1-ino+acc2)>>16;
   //if(t>32767 || t<-32768) printf("Flow: %d\n",t);
   if(t>32767) t=32767;
   if(t<-32768) t=-32768;
   *out=t;
  }
  in++;
  out++;
  count--;
 }
}

/* Returns number of samples written to out. */
/* leftover is set to the number of samples that need to be copied
   from the end of in to the beginning of in.
*/

//static uint32 mva=1000;

/* This filtering code assumes that almost all input values stay below 32767.
   Do not adjust the volume in the wlookup tables and the expansion sound
   code to be higher, or you *might* overflow the FIR code.
*/

int32 NeoFilterSound(int32 *in, int32 *out, uint32 inlen, int32 *leftover)
{
	uint32 x;
	uint32 max;
	int32 *outsave=out;
	int32 count=0;

//	for(x=0;x<inlen;x++)
//	{
//	 if(in[x]>mva){ mva=in[x]; printf("%ld\n",in[x]);}
//	}
        max=(inlen-1)<<16;

	if(FSettings.soundq==2)
        for(x=mrindex;x<max;x+=mrratio)
        {
			int32 acc=0,acc2=0;
			unsigned int c;
			int32 *S,*D;

			for(c=SQ2NCOEFFS,S=&in[(x>>16)-SQ2NCOEFFS],D=sq2coeffs;c;c--,D++)
			{
				acc+=(S[c]**D)>>6;
				acc2+=(S[1+c]**D)>>6;
			}

			acc=((int64)acc*(65536-(x&65535))+(int64)acc2*(x&65535))>>(16+11);
			*out=acc;
			out++;
			count++;
        }
	else
		for(x=mrindex;x<max;x+=mrratio)
		{
			int32 acc=0,acc2=0;
			unsigned int c;
			const int32 *S,*D;

			for(c=NCOEFFS,S=&in[(x>>16)-NCOEFFS],D=coeffs;c;c--,D++)
			{
				acc+=(S[c]**D)>>6;
				acc2+=(S[1+c]**D)>>6;
			}

			acc=((int64)acc*(65536-(x&65535))+(int64)acc2*(x&65535))>>(16+11);
			*out=acc;
			out++;
			count++;
		}

	mrindex=x-max;

	if(FSettings.soundq==2)
	{
         mrindex+=SQ2NCOEFFS*65536;
         *leftover=SQ2NCOEFFS+1;
	}
	else
	{
         mrindex+=NCOEFFS*65536;
         *leftover=NCOEFFS+1;
	}

	if (stereo_post_active && GameExpSound.NeoFillStereo)
	 GameExpSound.NeoFillStereo(outsave, stereo_post_left, stereo_post_right, count);
	else if(GameExpSound.NeoFill)
	 GameExpSound.NeoFill(outsave,count);

	SexyFilter(outsave,outsave,count);
	if(FSettings.lowpass)
	 SexyFilter2(outsave,count);
	return(count);
}

static int32 ResampleStereoDelta(const int32 *in, int32 *out, uint32 inlen, uint32 startIndex)
{
	uint32 x;
	uint32 max = (inlen - 1) << 16;
	int32 count = 0;

	if (FSettings.soundq == 2)
	{
		for (x = startIndex; x < max; x += mrratio)
		{
			int32 acc = 0, acc2 = 0;
			unsigned int c;
			const int32 *S = &in[(x >> 16) - SQ2NCOEFFS];
			int32 *D = sq2coeffs;
			for (c = SQ2NCOEFFS; c; --c, ++D)
			{
				acc += (S[c] * *D) >> 6;
				acc2 += (S[1 + c] * *D) >> 6;
			}
			const uint32 frac = x & 65535;
			*out++ = (int32)(((int64)acc * (65536 - frac) + (int64)acc2 * frac) >> (16 + 11));
			++count;
		}
	}
	else
	{
		for (x = startIndex; x < max; x += mrratio)
		{
			int32 acc = 0, acc2 = 0;
			unsigned int c;
			const int32 *S = &in[(x >> 16) - NCOEFFS];
			int32 *D = coeffs;
			for (c = NCOEFFS; c; --c, ++D)
			{
				acc += (S[c] * *D) >> 6;
				acc2 += (S[1 + c] * *D) >> 6;
			}
			const uint32 frac = x & 65535;
			*out++ = (int32)(((int64)acc * (65536 - frac) + (int64)acc2 * frac) >> (16 + 11));
			++count;
		}
	}
	return count;
}

int32 NeoFilterSoundStereo(int32 *in, int32 *deltaLIn, int32 *deltaRIn,
	int32 *out, int32 *deltaLOut, int32 *deltaROut, uint32 inlen, int32 *leftover)
{
	// Preserve the exact source phase used by the original mono resampler.
	// The delta buses are resampled from that phase without touching mrindex.
	const uint32 startIndex = mrindex;
	const int32 leftCount = ResampleStereoDelta(deltaLIn, deltaLOut, inlen, startIndex);
	const int32 rightCount = ResampleStereoDelta(deltaRIn, deltaROut, inlen, startIndex);

	// Run the original FCEUX mono path verbatim.  This is intentionally the
	// authoritative timing/filter path so enabling Stereo with centered pans
	// cannot change the base audio cadence.
	stereo_post_left = deltaLOut;
	stereo_post_right = deltaROut;
	stereo_post_active = 1;
	const int32 count = NeoFilterSound(in, out, inlen, leftover);
	stereo_post_active = 0;
	stereo_post_left = NULL;
	stereo_post_right = NULL;

	// Counts should be identical because all three buses use the same starting
	// phase and FIR ratio.  If a future filter changes that invariant, clear the
	// unmatched tail rather than exposing stale samples.
	for (int32 i = leftCount; i < count; ++i) deltaLOut[i] = 0;
	for (int32 i = rightCount; i < count; ++i) deltaROut[i] = 0;

	SexyFilterStereoDelta(deltaLOut, deltaLOut, count, 0);
	SexyFilterStereoDelta(deltaROut, deltaROut, count, 1);
	if (FSettings.lowpass)
	{
		SexyFilter2StereoDelta(deltaLOut, count, 0);
		SexyFilter2StereoDelta(deltaROut, count, 1);
	}
	return count;
}

void MakeFilters(int32 rate)
{
 ResetStereoFilterState();
 const int32 *tabs[6]={C44100NTSC,C44100PAL,C48000NTSC,C48000PAL,C96000NTSC,
        C96000PAL};
 const int32 *sq2tabs[6]={SQ2C44100NTSC,SQ2C44100PAL,SQ2C48000NTSC,SQ2C48000PAL,
	SQ2C96000NTSC,SQ2C96000PAL};

 const int32 *tmp;
 int32 x;
 uint32 nco;

 if(FSettings.soundq==2)
  nco=SQ2NCOEFFS;
 else
  nco=NCOEFFS;

 mrindex=(nco+1)<<16;
 mrratio=(PAL?(int64)(PAL_CPU*65536):(int64)(NTSC_CPU*65536))/rate;

 if(FSettings.soundq==2)
  tmp=sq2tabs[(PAL?1:0)|(rate==48000?2:0)|(rate==96000?4:0)];
 else
  tmp=tabs[(PAL?1:0)|(rate==48000?2:0)|(rate==96000?4:0)];

 if(FSettings.soundq==2)
  for(x=0;x<SQ2NCOEFFS>>1;x++)
   sq2coeffs[x]=sq2coeffs[SQ2NCOEFFS-1-x]=tmp[x];
 else
  for(x=0;x<NCOEFFS>>1;x++)
   coeffs[x]=coeffs[NCOEFFS-1-x]=tmp[x];

 #ifdef MOO
 /* Some tests involving precision and error. */
 {
  static int64 acc=0;
  int x;
  for(x=0;x<SQ2NCOEFFS;x++)
   acc+=(int64)32767*sq2coeffs[x];
  printf("Foo: %lld\n",acc);
 }
 #endif
}
