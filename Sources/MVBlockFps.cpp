#include "cpu.h"
// MVTOOLS plugin for Avisynth
// Block motion interpolation function
// Copyright(c)2005-2016 A.G.Balakhnin aka Fizick

// See legal notice in Copying.txt for more information

// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program; if not, write to the Free Software
// Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA, or visit
// http://www.gnu.org/copyleft/gpl.html .

#include "ClipFnc.h"
#include "commonfunctions.h"
#include "MaskFun.h"
#include "MVBlockFps.h"
#include "MVFrame.h"
#include	"MVGroupOfFrames.h"
#include "MVPlane.h"
#include "Padding.h"
#include "profile.h"
#include "SuperParams.h"
#include "PlaneExtend.h"
#include <algorithm>
#include "Time256ProviderCst.h"
#include "D3D12FlowSynthesis.h"

//#include <intrin.h>
#include "math.h"

MVBlockFps::MVBlockFps(
  PClip _child, PClip _super, PClip mvbw, PClip mvfw,
  unsigned int _num, unsigned int _den, int _mode, double _ml, bool _blend,
  sad_t nSCD1, int nSCD2, bool _isse2, bool mt_flag,
  IScriptEnvironment* env
)
  : GenericVideoFilter(_child)
  , MVFilter(mvbw, "MBlockFps", env, 1, 0, true) // edge blocks supported
  , mvClipB(mvbw, nSCD1, nSCD2, env, 1, 0)
  , mvClipF(mvfw, nSCD1, nSCD2, env, 1, 0)
  , super(_super)
{

  _mt_flag = mt_flag;

  has_at_least_v8 = true;
  try { env->CheckVersion(8); }
  catch (const AvisynthError&) { has_at_least_v8 = false; }

  cpuFlags = _isse2 ? get_simd_cpu_flags(env->GetCPUFlags()) : 0;

  numeratorOld = vi.fps_numerator;
  denominatorOld = vi.fps_denominator;

  if (_num != 0 && _den != 0)
  {
    numerator = _num;
    denominator = _den;
  }
  else if (numeratorOld < (1 << 30))
  {
    numerator = (numeratorOld << 1); // double fps by default
    denominator = denominatorOld;
  }
  else // very big numerator
  {
    numerator = numeratorOld;
    denominator = (denominatorOld >> 1);// double fps by default
  }

  //  safe for big numbers since v2.1
  fa = int64_t(denominator)*int64_t(numeratorOld);
  fb = int64_t(numerator)*int64_t(denominatorOld);
  int64_t fgcd = gcd(fa, fb); // general common divisor
  fa /= fgcd;
  fb /= fgcd;

  vi.SetFPS(numerator, denominator);

  vi.num_frames = (int)(1 + int64_t(vi.num_frames - 1) * fb / fa);

  mode = _mode;
  if (mode < 0 || mode >8)
    env->ThrowError("MBlockFps: mode from 0 to 8");
  ml = _ml;
  blend = _blend;

  // the forward vectors are read by the block index of the backward grid: same block layout needed
  CheckSimilarity(mvClipB, "mvbw", env);
  CheckSimilarity(mvClipF, "mvfw", env);
  CheckDeltaPair(mvClipB, mvClipF, env);

  // get parameters of prepared super clip - v2.0
  const SuperParams params = GetSuperParams(super->GetVideoInfo());
  int nHeightS = params.nHeight;
  nSuperHPad = params.nHPad;
  nSuperVPad = params.nVPad;
  int nSuperPel = params.nPel;
  nSuperModeYUV = params.nModeYUV;
  int nSuperLevels = params.nLevels;

  // actual format can differ from the base clip of vectors
  pixelsize_super = super->GetVideoInfo().ComponentSize();
  bits_per_pixel_super = super->GetVideoInfo().BitsPerComponent();
  pixelsize_super_shift = ilog2(pixelsize_super);
  // 16 bit float (half): the input frames are widened to float, the float code writes a float work frame that is
  // rounded to half once at the end: the float result of the widened clips, rounded (FLOAT16_PLAN.md)
  half_flag = super->GetVideoInfo().IsFloat16();
  if (half_flag) {
    pixelsize_super = sizeof(float);
    bits_per_pixel_super = 32;
    pixelsize_super_shift = ilog2(pixelsize_super);
    vi_work = ClipFnc::float_twin(vi);
    vi_in_work = ClipFnc::float_twin(super->GetVideoInfo());
  }

  planecount = ClipFnc::nbr_planes_processed(vi);

  xRatioUVs[0] = xRatioUVs[1] = xRatioUVs[2] = 1;
  yRatioUVs[0] = yRatioUVs[1] = yRatioUVs[2] = 1;

  if (!ClipFnc::is_grey(vi) && !vi.IsRGB()) {
    xRatioUVs[1] = xRatioUVs[2] = (1 << vi.GetPlaneWidthSubsampling(PLANAR_U));
    yRatioUVs[1] = yRatioUVs[2] = (1 << vi.GetPlaneHeightSubsampling(PLANAR_U));
  }

  for (int i = 0; i < 3; i++) { // all planes, also for Y-only clips (ratio 1), the chroma function lookups use [1]
    nLogxRatioUVs[i] = ilog2(xRatioUVs[i]);
    nLogyRatioUVs[i] = ilog2(yRatioUVs[i]);
  }

  is444 = vi.Is444();
  isGrey = ClipFnc::is_grey(vi);
  isRGB = vi.IsPlanarRGB() || vi.IsPlanarRGBA(); // planar only
  //needDistinctChroma = !is444 && !isGrey && !isRGB;

  // the super planes are built for the layout size: the frame plus the MSuper edgepad extension (SuperParams.h)
  pRefBGOF = new MVGroupOfFrames(nSuperLevels, params.LayoutWidth(), params.LayoutHeight(), nSuperPel, nSuperHPad, nSuperVPad, nSuperModeYUV, cpuFlags, xRatioUVs[1], yRatioUVs[1], pixelsize_super, bits_per_pixel_super, mt_flag);
  pRefFGOF = new MVGroupOfFrames(nSuperLevels, params.LayoutWidth(), params.LayoutHeight(), nSuperPel, nSuperHPad, nSuperVPad, nSuperModeYUV, cpuFlags, xRatioUVs[1], yRatioUVs[1], pixelsize_super, bits_per_pixel_super, mt_flag);

  if (!super->GetVideoInfo().IsSameColorspace(child->GetVideoInfo()))
    env->ThrowError("MBlockFPS: input and super clip format is different");

  // params.nWidth / nHeight: the real frame size, without the edgepad extension of the super planes
  if (nHeight != nHeightS
    || nHeight != vi.height
    || nWidth != params.nWidth
    || nWidth != vi.width
    || nPel != nSuperPel)
  {
    env->ThrowError("MBlockFps : wrong source or super frame size");
  }

  // Blocks beyond the frame edge (MOTION_EDGE_BLOCKS): their blocks reach into the edge padding of the super clip;
  // without enough padding only the blocks inside the frame are processed.
  {
    const int grid_w = nBlkX * (nBlkSizeX - nOverlapX) + nOverlapX;
    const int grid_h = nBlkY * (nBlkSizeY - nOverlapY) + nOverlapY;
    edge_ext = false;
    nBlkXE = nBlkX;
    nBlkYE = nBlkY;
    if (grid_w > nWidth || grid_h > nHeight)
    {
      if (params.nEdgePadX >= grid_w - nWidth && params.nEdgePadY >= grid_h - nHeight)
        edge_ext = true;
      else
      {
        nBlkXE = std::min(nBlkX, (nWidth - nOverlapX) / (nBlkSizeX - nOverlapX));
        nBlkYE = std::min(nBlkY, (nHeight - nOverlapY) / (nBlkSizeY - nOverlapY));
      }
    }
    nWidthE = edge_ext ? grid_w : nWidth;
    nHeightE = edge_ext ? grid_h : nHeight;
    vi_dst_ext = half_flag ? vi_work : vi;
    vi_dst_ext.width = nWidthE;
    vi_dst_ext.height = nHeightE;
  }

  // in overlaps.h
  // OverlapsFunction
  // in M(V)DegrainX: DenoiseXFunction
  arch_t arch;
#ifdef NEON_INTRINSICS
  if ((cpuFlags & CPUF_ARM_NEON) != 0)
    arch = USE_NEON;
  else
#endif
  if ((cpuFlags & CPUF_AVX2) != 0)
    arch = USE_AVX2;
  else if ((cpuFlags & CPUF_AVX) != 0)
    arch = USE_AVX;
  else if ((cpuFlags & CPUF_SSE4_1) != 0)
    arch = USE_SSE41;
  else if ((cpuFlags & CPUF_SSE2) != 0)
    arch = USE_SSE2;
  /*  else if ((pixelsize_super == 1) && _isse_flag) // PF no MMX support
  arch = USE_MMX;*/
  else
    arch = NO_SIMD;

  OVERSLUMA = get_overlaps_function(nBlkSizeX, nBlkSizeY, pixelsize_super, arch);
  OVERSCHROMA = get_overlaps_function(nBlkSizeX / xRatioUVs[1], nBlkSizeY / yRatioUVs[1], pixelsize_super, arch);
  BLITLUMA = get_copy_function(nBlkSizeX, nBlkSizeY, pixelsize_super, arch);
  BLITCHROMA = get_copy_function(nBlkSizeX / xRatioUVs[1], nBlkSizeY / yRatioUVs[1], pixelsize_super, arch);
  // 161115
  OVERSLUMA16 = get_overlaps_function(nBlkSizeX, nBlkSizeY, sizeof(uint16_t), arch);
  OVERSCHROMA16 = get_overlaps_function(nBlkSizeX >> nLogxRatioUVs[1], nBlkSizeY >> nLogyRatioUVs[1], sizeof(uint16_t), arch);

  OVERSLUMA32 = get_overlaps_function(nBlkSizeX, nBlkSizeY, sizeof(float), arch);
  OVERSCHROMA32 = get_overlaps_function(nBlkSizeX >> nLogxRatioUVs[1], nBlkSizeY >> nLogyRatioUVs[1], sizeof(float), arch);

  if (nBlkSizeX % xRatioUVs[1] || nBlkSizeY % yRatioUVs[1])
    env->ThrowError("MBlockFps: block size %dx%d is not a multiple of the chroma subsampling (%dx%d)", nBlkSizeX, nBlkSizeY, xRatioUVs[1], yRatioUVs[1]);
  // only the overlap path uses these; a missing size would be a null call
  if (nOverlapX > 0 || nOverlapY > 0) {
    const bool ovr_ok = pixelsize_super == 1 ? OVERSLUMA && OVERSCHROMA : pixelsize_super == 2 ? OVERSLUMA16 && OVERSCHROMA16 : OVERSLUMA32 && OVERSCHROMA32;
    if (!ovr_ok)
      env->ThrowError("MBlockFps: no valid overlap function for block size %dx%d (chroma %dx%d)", nBlkSizeX, nBlkSizeY, nBlkSizeX >> nLogxRatioUVs[1], nBlkSizeY >> nLogyRatioUVs[1]);
  }

  // may be padded for full frame cover
  /*
  nBlkXP = (nBlkX*(nBlkSizeX - nOverlapX) + nOverlapX < nWidth) ? nBlkX + 1 : nBlkX;
  nBlkYP = (nBlkY*(nBlkSizeY - nOverlapY) + nOverlapY < nHeight) ? nBlkY + 1 : nBlkY;
  */
  // 2.7.27- sometimes +1 is not enough 
  nBlkXP = nBlkX;
  while (nBlkXP*(nBlkSizeX - nOverlapX) + nOverlapX < nWidth)
    nBlkXP++;
  nBlkYP = nBlkY;
  while (nBlkYP*(nBlkSizeY - nOverlapY) + nOverlapY < nHeight)
    nBlkYP++;

  nWidthP = nBlkXP*(nBlkSizeX - nOverlapX) + nOverlapX;
  nHeightP = nBlkYP*(nBlkSizeY - nOverlapY) + nOverlapY;
  if (!isGrey) {
    nWidthPUV = nWidthP / xRatioUVs[1];
    nHeightPUV = nHeightP / yRatioUVs[1];
    nHeightUV = nHeight / yRatioUVs[1];
    nWidthUV = nWidth / xRatioUVs[1];
  }

  nPitchY = AlignNumber(nWidthP, 16);
  nPitchUV = AlignNumber(nWidthPUV, 16);

  // PF remark: masks are 8 bits (elided for modes 0..2)
  MaskFullYB = nullptr;
  MaskFullYF = nullptr;
  MaskFullUVB = nullptr;
  MaskFullUVF = nullptr;
  MaskOccY = nullptr;
  MaskOccUV = nullptr;
  smallMaskF = nullptr;
  smallMaskB = nullptr;
  smallMaskO = nullptr;
  upsizer = nullptr;
  upsizerUV = nullptr;

  if (mode >= 3 && mode <= 8) {
    MaskFullYB = new BYTE[nHeightP*nPitchY];
    MaskFullYF = new BYTE[nHeightP*nPitchY];
    if (!isGrey) {
      MaskFullUVB = new BYTE[nHeightPUV*nPitchUV];
      MaskFullUVF = new BYTE[nHeightPUV*nPitchUV];
    }

    MaskOccY = new BYTE[nHeightP*nPitchY];
    if (!isGrey) {
      MaskOccUV = new BYTE[nHeightPUV*nPitchUV];
    }

    smallMaskF = new BYTE[nBlkXP*nBlkYP];
    smallMaskB = new BYTE[nBlkXP*nBlkYP];
    smallMaskO = new BYTE[nBlkXP*nBlkYP];

    upsizer = new SimpleResize(nWidthP, nHeightP, nBlkXP, nBlkYP, cpuFlags);
    if (!isGrey)
      upsizerUV = new SimpleResize(nWidthPUV, nHeightPUV, nBlkXP, nBlkYP, cpuFlags);
  }

  const int tmpBlkAlign = 16;

  nBlkPitch = AlignNumber(nBlkSizeX, tmpBlkAlign); // padded to 16 , 2.5.11.22

  if (nOverlapY > 0)
    _boundary_cnt_arr.resize(nBlkYE);


  const int tmpDstAlign = 16;
  dstShortPitch = AlignNumber(nWidthE, tmpDstAlign); // 2.5.11.22
  dstShortPitchUV = AlignNumber(nWidthE / xRatioUVs[1], tmpDstAlign);

  DestBufElementSize = 0;
  if (nOverlapX > 0 || nOverlapY > 0)
  {
    OverWins = new OverlapWindows(nBlkSizeX, nBlkSizeY, nOverlapX, nOverlapY);
    if (!isGrey)
      OverWinsUV = new OverlapWindows(nBlkSizeX / xRatioUVs[1], nBlkSizeY / yRatioUVs[1], nOverlapX / xRatioUVs[1], nOverlapY / yRatioUVs[1]);
    // *pixelsize_super: allow reuse DstShort for DstInt
    // todo: rename to DstTemp and make BYTE *, cast later.
    // DstInt can hold 32 bit floats as well
    DestBufElementSize = pixelsize_super == 1 ? sizeof(short) : pixelsize_super == 2 ? sizeof(int) : sizeof(float);
    DstShort = (uint16_t *)_aligned_malloc(dstShortPitch*nHeightE * DestBufElementSize, tmpDstAlign); // PF aligned
    if (!isGrey) {
      DstShortU = (uint16_t *)_aligned_malloc(dstShortPitchUV*nHeightE * DestBufElementSize, tmpDstAlign);
      DstShortV = (uint16_t *)_aligned_malloc(dstShortPitchUV*nHeightE * DestBufElementSize, tmpDstAlign);
    }
  }
}

MVBlockFps::~MVBlockFps()
{
  delete upsizer;
  if (!isGrey)
    delete upsizerUV;

  delete[] MaskFullYB;
  delete[] MaskFullYF;
  if (!isGrey) {
    delete[] MaskFullUVB;
    delete[] MaskFullUVF;
  }
  delete[] MaskOccY;
  if (!isGrey)
    delete[] MaskOccUV;
  delete[] smallMaskF;
  delete[] smallMaskB;
  delete[] smallMaskO;




  delete pRefBGOF;
  delete pRefFGOF;
  if (nOverlapX > 0 || nOverlapY > 0)
  {
    delete OverWins;
    if (!isGrey)
      delete OverWinsUV;
    _aligned_free(DstShort); // PF 161116
    if (!isGrey) {
      _aligned_free(DstShortU);
      _aligned_free(DstShortV);
    }
  }
}

/*
void MVBlockFps::MakeSmallMask(BYTE *image, int imagePitch, BYTE *smallmask, int nBlkX, int nBlkY, int nBlkSizeX, int nBlkSizeY, int threshold)
{
  // it can be MMX

  // count occlusions in blocks
  BYTE *psmallmask = smallmask;

  for (int ny = 0; ny <nBlkY; ny++)
  {
    for (int nx = 0; nx <nBlkX; nx++)
    {
      psmallmask[nx] = 0;
      for (int j=0; j<nBlkSizeY; j++)
      {
        for (int i=0; i<nBlkSizeX; i++)
        {
          if(image[i]==0) // 0 is mark of occlusion
            psmallmask[nx]++; // count
        }
        image += imagePitch;
      }
      image += -imagePitch*nBlkSizeY + nBlkSizeX - nOverlapX;
    }
    image += imagePitch*(nBlkSizeY - nOverlapY) -nBlkX*(nBlkSizeX-nOverlapX);
    psmallmask += nBlkX;
  }

  // make small binary mask
  psmallmask = smallmask;

  for (int ny = 0; ny <nBlkY; ny++)
  {
    for (int nx = 0; nx <nBlkX; nx++)
    {
      if (psmallmask[nx] >= threshold)
        psmallmask[nx] = 255;
      else
        psmallmask[nx] = 0;

    }
    psmallmask += nBlkX;
  }

}

void MVBlockFps::InflateMask(BYTE *smallmask, int nBlkX, int nBlkY)
{

  // inflate mask
  BYTE *psmallmask = smallmask + nBlkX;

  for (int ny = 1; ny <nBlkY-1; ny++) // skip edges
  {
    for (int nx = 1; nx <nBlkX-1; nx++)// skip edges
    {
      if (psmallmask[nx] == 255)
      {
        psmallmask[nx-1] = 192;
        psmallmask[nx+1] = 192;
        psmallmask[nx-nBlkX-1] = 144;
        psmallmask[nx-nBlkX] = 192;
        psmallmask[nx-nBlkX+1] = 144;
        psmallmask[nx+nBlkX-1] = 144;
        psmallmask[nx+nBlkX] = 192;
        psmallmask[nx+nBlkX+1] = 144;
      }
    }
    psmallmask += nBlkX;
  }

}
*/

// masks are 8 bit
void MVBlockFps::MultMasks(BYTE *smallmaskF, BYTE *smallmaskB, BYTE *smallmaskO, int nBlkX, int nBlkY)
{
  for (int j = 0; j < nBlkY; j++)
  {
    for (int i = 0; i < nBlkX; i++) {
      smallmaskO[i] = (smallmaskF[i] * smallmaskB[i]) / 255;
    }
    smallmaskF += nBlkX;
    smallmaskB += nBlkX;
    smallmaskO += nBlkX;
  }
}

template<typename pixel_t>
inline pixel_t MEDIAN(pixel_t a, pixel_t b, pixel_t c)
{
  pixel_t			mn = std::min(a, b);
  pixel_t			mx = std::max(a, b);
  pixel_t			m = std::min(mx, c);
  m = std::max(mn, m);

  return m;
}

#if defined(__ARM_NEON) || defined(_M_ARM64) || defined(__aarch64__)
#include <arm_neon.h>

static MV_FORCEINLINE void ResultBlock_Mode0_NEON(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const uint16_t t = (uint16_t)time256;
    const uint16_t inv_t = (uint16_t)(256 - time256);

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            uint8x16_t vMCB = vld1q_u8(pMCB + w);
            uint8x16_t vMCF = vld1q_u8(pMCF + w);

            uint16x8_t mcb_lo = vmovl_u8(vget_low_u8(vMCB));
            uint16x8_t mcf_lo = vmovl_u8(vget_low_u8(vMCF));
            uint16x8_t mca_lo = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_lo, t), mcf_lo, inv_t), 8);

            uint16x8_t mcb_hi = vmovl_u8(vget_high_u8(vMCB));
            uint16x8_t mcf_hi = vmovl_u8(vget_high_u8(vMCF));
            uint16x8_t mca_hi = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_hi, t), mcf_hi, inv_t), 8);

            uint8x16_t vMca = vcombine_u8(vmovn_u16(mca_lo), vmovn_u16(mca_hi));
            vst1q_u8(pDst + w, vMca);
        }
        if (w + 8 <= nBlkSizeX)
        {
            uint8x8_t vMCB = vld1_u8(pMCB + w);
            uint8x8_t vMCF = vld1_u8(pMCF + w);

            uint16x8_t mcb_w = vmovl_u8(vMCB);
            uint16x8_t mcf_w = vmovl_u8(vMCF);
            uint16x8_t mca_w = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_w, t), mcf_w, inv_t), 8);

            vst1_u8(pDst + w, vmovn_u16(mca_w));
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            pDst[w] = (uint8_t)((pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8);
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
    }
}

static MV_FORCEINLINE void ResultBlock_Mode1_NEON(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const uint16_t t = (uint16_t)time256;
    const uint16_t inv_t = (uint16_t)(256 - time256);

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            uint8x16_t vRef = vld1q_u8(pRef + w);
            uint8x16_t vSrc = vld1q_u8(pSrc + w);
            uint8x16_t vMCB = vld1q_u8(pMCB + w);
            uint8x16_t vMCF = vld1q_u8(pMCF + w);

            uint16x8_t mcb_lo = vmovl_u8(vget_low_u8(vMCB));
            uint16x8_t mcf_lo = vmovl_u8(vget_low_u8(vMCF));
            uint16x8_t mca_lo = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_lo, t), mcf_lo, inv_t), 8);

            uint16x8_t mcb_hi = vmovl_u8(vget_high_u8(vMCB));
            uint16x8_t mcf_hi = vmovl_u8(vget_high_u8(vMCF));
            uint16x8_t mca_hi = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_hi, t), mcf_hi, inv_t), 8);

            uint8x16_t vMca = vcombine_u8(vmovn_u16(mca_lo), vmovn_u16(mca_hi));

            uint8x16_t min_rs = vminq_u8(vRef, vSrc);
            uint8x16_t max_rs = vmaxq_u8(vRef, vSrc);
            uint8x16_t vSta   = vminq_u8(vmaxq_u8(vMca, min_rs), max_rs);

            vst1q_u8(pDst + w, vSta);
        }
        if (w + 8 <= nBlkSizeX)
        {
            uint8x8_t vRef = vld1_u8(pRef + w);
            uint8x8_t vSrc = vld1_u8(pSrc + w);
            uint8x8_t vMCB = vld1_u8(pMCB + w);
            uint8x8_t vMCF = vld1_u8(pMCF + w);

            uint16x8_t mcb_w = vmovl_u8(vMCB);
            uint16x8_t mcf_w = vmovl_u8(vMCF);
            uint16x8_t mca_w = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(mcb_w, t), mcf_w, inv_t), 8);

            uint8x8_t vMca = vmovn_u16(mca_w);
            uint8x8_t min_rs = vmin_u8(vRef, vSrc);
            uint8x8_t max_rs = vmax_u8(vRef, vSrc);
            uint8x8_t vSta   = vmin_u8(vmax_u8(vMca, min_rs), max_rs);

            vst1_u8(pDst + w, vSta);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int mca = (pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8;
            pDst[w] = (uint8_t)MEDIAN<uint8_t>(pRef[w], pSrc[w], (uint8_t)mca);
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
}

static MV_FORCEINLINE void ResultBlock_Mode2_NEON(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const uint16_t t = (uint16_t)time256;
    const uint16_t inv_t = (uint16_t)(256 - time256);

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            uint8x16_t vRef = vld1q_u8(pRef + w);
            uint8x16_t vSrc = vld1q_u8(pSrc + w);
            uint8x16_t vMCB = vld1q_u8(pMCB + w);
            uint8x16_t vMCF = vld1q_u8(pMCF + w);

            uint16x8_t ref_lo = vmovl_u8(vget_low_u8(vRef));
            uint16x8_t src_lo = vmovl_u8(vget_low_u8(vSrc));
            uint16x8_t avg_lo = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(ref_lo, t), src_lo, inv_t), 8);

            uint16x8_t ref_hi = vmovl_u8(vget_high_u8(vRef));
            uint16x8_t src_hi = vmovl_u8(vget_high_u8(vSrc));
            uint16x8_t avg_hi = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(ref_hi, t), src_hi, inv_t), 8);

            uint8x16_t vAvg = vcombine_u8(vmovn_u16(avg_lo), vmovn_u16(avg_hi));

            uint8x16_t min_bf = vminq_u8(vMCB, vMCF);
            uint8x16_t max_bf = vmaxq_u8(vMCB, vMCF);
            uint8x16_t vDyn   = vminq_u8(vmaxq_u8(vAvg, min_bf), max_bf);

            vst1q_u8(pDst + w, vDyn);
        }
        if (w + 8 <= nBlkSizeX)
        {
            uint8x8_t vRef = vld1_u8(pRef + w);
            uint8x8_t vSrc = vld1_u8(pSrc + w);
            uint8x8_t vMCB = vld1_u8(pMCB + w);
            uint8x8_t vMCF = vld1_u8(pMCF + w);

            uint16x8_t ref_w = vmovl_u8(vRef);
            uint16x8_t src_w = vmovl_u8(vSrc);
            uint16x8_t avg_w = vshrq_n_u16(vmlaq_n_u16(vmulq_n_u16(ref_w, t), src_w, inv_t), 8);

            uint8x8_t vAvg = vmovn_u16(avg_w);
            uint8x8_t min_bf = vmin_u8(vMCB, vMCF);
            uint8x8_t max_bf = vmax_u8(vMCB, vMCF);
            uint8x8_t vDyn   = vmin_u8(vmax_u8(vAvg, min_bf), max_bf);

            vst1_u8(pDst + w, vDyn);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int avg = (pRef[w] * time256 + pSrc[w] * (256 - time256)) >> 8;
            pDst[w] = (uint8_t)MEDIAN<uint8_t>((uint8_t)avg, pMCB[w], pMCF[w]);
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
}
#endif

#if defined(INTEL_INTRINSICS)
#include <emmintrin.h>
#include <immintrin.h>

static MV_FORCEINLINE void ResultBlock_Mode0_SSE2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i vT = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT), _mm_mullo_epi16(mcf_lo, vInvT)), 8);

            __m128i mcb_hi = _mm_unpackhi_epi8(vMCB, zero);
            __m128i mcf_hi = _mm_unpackhi_epi8(vMCF, zero);
            __m128i mca_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_hi, vT), _mm_mullo_epi16(mcf_hi, vInvT)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, mca_hi);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vMca);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT), _mm_mullo_epi16(mcf_lo, vInvT)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, zero);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vMca);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            pDst[w] = static_cast<uint8_t>((pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8);
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
    }
}

static MV_FORCEINLINE void ResultBlock_Mode0_AVX2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    if (nBlkSizeX < 32)
    {
        ResultBlock_Mode0_SSE2(pDst, dst_pitch, pMCB, MCB_pitch, pMCF, MCF_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
    }

    const __m256i zero256 = _mm256_setzero_si256();
    const __m256i vT256 = _mm256_set1_epi16(static_cast<short>(time256));
    const __m256i vInvT256 = _mm256_set1_epi16(static_cast<short>(256 - time256));
    const __m128i zero128 = _mm_setzero_si128();
    const __m128i vT128 = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT128 = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 32 <= nBlkSizeX; w += 32)
        {
            __m256i vMCB = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCB + w));
            __m256i vMCF = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCF + w));

            __m256i mcb_lo = _mm256_unpacklo_epi8(vMCB, zero256);
            __m256i mcf_lo = _mm256_unpacklo_epi8(vMCF, zero256);
            __m256i mca_lo = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(mcb_lo, vT256), _mm256_mullo_epi16(mcf_lo, vInvT256)), 8);

            __m256i mcb_hi = _mm256_unpackhi_epi8(vMCB, zero256);
            __m256i mcf_hi = _mm256_unpackhi_epi8(vMCF, zero256);
            __m256i mca_hi = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(mcb_hi, vT256), _mm256_mullo_epi16(mcf_hi, vInvT256)), 8);

            __m256i vMca = _mm256_packus_epi16(mca_lo, mca_hi);
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(pDst + w), vMca);
        }
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero128);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero128);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT128), _mm_mullo_epi16(mcf_lo, vInvT128)), 8);

            __m128i mcb_hi = _mm_unpackhi_epi8(vMCB, zero128);
            __m128i mcf_hi = _mm_unpackhi_epi8(vMCF, zero128);
            __m128i mca_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_hi, vT128), _mm_mullo_epi16(mcf_hi, vInvT128)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, mca_hi);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vMca);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero128);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero128);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT128), _mm_mullo_epi16(mcf_lo, vInvT128)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, zero128);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vMca);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            pDst[w] = static_cast<uint8_t>((pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8);
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
    }
    _mm256_zeroupper();
}

static MV_FORCEINLINE void ResultBlock_Mode1_SSE2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i vT = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vRef = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT), _mm_mullo_epi16(mcf_lo, vInvT)), 8);

            __m128i mcb_hi = _mm_unpackhi_epi8(vMCB, zero);
            __m128i mcf_hi = _mm_unpackhi_epi8(vMCF, zero);
            __m128i mca_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_hi, vT), _mm_mullo_epi16(mcf_hi, vInvT)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, mca_hi);

            __m128i min_rs = _mm_min_epu8(vRef, vSrc);
            __m128i max_rs = _mm_max_epu8(vRef, vSrc);
            __m128i vSta   = _mm_min_epu8(_mm_max_epu8(vMca, min_rs), max_rs);

            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vSta);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vRef = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT), _mm_mullo_epi16(mcf_lo, vInvT)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, zero);

            __m128i min_rs = _mm_min_epu8(vRef, vSrc);
            __m128i max_rs = _mm_max_epu8(vRef, vSrc);
            __m128i vSta   = _mm_min_epu8(_mm_max_epu8(vMca, min_rs), max_rs);

            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vSta);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int mca = (pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8;
            pDst[w] = static_cast<uint8_t>(MEDIAN<uint8_t>(pRef[w], pSrc[w], static_cast<uint8_t>(mca)));
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
}

static MV_FORCEINLINE void ResultBlock_Mode1_AVX2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    if (nBlkSizeX < 32)
    {
        ResultBlock_Mode1_SSE2(pDst, dst_pitch, pMCB, MCB_pitch, pMCF, MCF_pitch, pRef, ref_pitch, pSrc, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
    }

    const __m256i zero256 = _mm256_setzero_si256();
    const __m256i vT256 = _mm256_set1_epi16(static_cast<short>(time256));
    const __m256i vInvT256 = _mm256_set1_epi16(static_cast<short>(256 - time256));
    const __m128i zero128 = _mm_setzero_si128();
    const __m128i vT128 = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT128 = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 32 <= nBlkSizeX; w += 32)
        {
            __m256i vRef = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pRef + w));
            __m256i vSrc = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pSrc + w));
            __m256i vMCB = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCB + w));
            __m256i vMCF = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCF + w));

            __m256i mcb_lo = _mm256_unpacklo_epi8(vMCB, zero256);
            __m256i mcf_lo = _mm256_unpacklo_epi8(vMCF, zero256);
            __m256i mca_lo = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(mcb_lo, vT256), _mm256_mullo_epi16(mcf_lo, vInvT256)), 8);

            __m256i mcb_hi = _mm256_unpackhi_epi8(vMCB, zero256);
            __m256i mcf_hi = _mm256_unpackhi_epi8(vMCF, zero256);
            __m256i mca_hi = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(mcb_hi, vT256), _mm256_mullo_epi16(mcf_hi, vInvT256)), 8);

            __m256i vMca = _mm256_packus_epi16(mca_lo, mca_hi);

            __m256i min_rs = _mm256_min_epu8(vRef, vSrc);
            __m256i max_rs = _mm256_max_epu8(vRef, vSrc);
            __m256i vSta   = _mm256_min_epu8(_mm256_max_epu8(vMca, min_rs), max_rs);

            _mm256_storeu_si256(reinterpret_cast<__m256i *>(pDst + w), vSta);
        }
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vRef = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero128);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero128);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT128), _mm_mullo_epi16(mcf_lo, vInvT128)), 8);

            __m128i mcb_hi = _mm_unpackhi_epi8(vMCB, zero128);
            __m128i mcf_hi = _mm_unpackhi_epi8(vMCF, zero128);
            __m128i mca_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_hi, vT128), _mm_mullo_epi16(mcf_hi, vInvT128)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, mca_hi);

            __m128i min_rs = _mm_min_epu8(vRef, vSrc);
            __m128i max_rs = _mm_max_epu8(vRef, vSrc);
            __m128i vSta   = _mm_min_epu8(_mm_max_epu8(vMca, min_rs), max_rs);

            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vSta);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vRef = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i mcb_lo = _mm_unpacklo_epi8(vMCB, zero128);
            __m128i mcf_lo = _mm_unpacklo_epi8(vMCF, zero128);
            __m128i mca_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(mcb_lo, vT128), _mm_mullo_epi16(mcf_lo, vInvT128)), 8);

            __m128i vMca = _mm_packus_epi16(mca_lo, zero128);

            __m128i min_rs = _mm_min_epu8(vRef, vSrc);
            __m128i max_rs = _mm_max_epu8(vRef, vSrc);
            __m128i vSta   = _mm_min_epu8(_mm_max_epu8(vMca, min_rs), max_rs);

            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vSta);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int mca = (pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8;
            pDst[w] = static_cast<uint8_t>(MEDIAN<uint8_t>(pRef[w], pSrc[w], static_cast<uint8_t>(mca)));
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
    _mm256_zeroupper();
}

static MV_FORCEINLINE void ResultBlock_Mode2_SSE2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i vT = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vRef = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i ref_lo = _mm_unpacklo_epi8(vRef, zero);
            __m128i src_lo = _mm_unpacklo_epi8(vSrc, zero);
            __m128i avg_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_lo, vT), _mm_mullo_epi16(src_lo, vInvT)), 8);

            __m128i ref_hi = _mm_unpackhi_epi8(vRef, zero);
            __m128i src_hi = _mm_unpackhi_epi8(vSrc, zero);
            __m128i avg_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_hi, vT), _mm_mullo_epi16(src_hi, vInvT)), 8);

            __m128i vAvg = _mm_packus_epi16(avg_lo, avg_hi);

            __m128i min_bf = _mm_min_epu8(vMCB, vMCF);
            __m128i max_bf = _mm_max_epu8(vMCB, vMCF);
            __m128i vDyn   = _mm_min_epu8(_mm_max_epu8(vAvg, min_bf), max_bf);

            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vDyn);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vRef = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i ref_lo = _mm_unpacklo_epi8(vRef, zero);
            __m128i src_lo = _mm_unpacklo_epi8(vSrc, zero);
            __m128i avg_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_lo, vT), _mm_mullo_epi16(src_lo, vInvT)), 8);

            __m128i vAvg = _mm_packus_epi16(avg_lo, zero);

            __m128i min_bf = _mm_min_epu8(vMCB, vMCF);
            __m128i max_bf = _mm_max_epu8(vMCB, vMCF);
            __m128i vDyn   = _mm_min_epu8(_mm_max_epu8(vAvg, min_bf), max_bf);

            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vDyn);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int avg = (pRef[w] * time256 + pSrc[w] * (256 - time256)) >> 8;
            pDst[w] = static_cast<uint8_t>(MEDIAN<uint8_t>(static_cast<uint8_t>(avg), pMCB[w], pMCF[w]));
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
}

static MV_FORCEINLINE void ResultBlock_Mode2_AVX2(
    uint8_t *pDst, int dst_pitch,
    const uint8_t *pMCB, int MCB_pitch,
    const uint8_t *pMCF, int MCF_pitch,
    const uint8_t *pRef, int ref_pitch,
    const uint8_t *pSrc, int src_pitch,
    int nBlkSizeX, int nBlkSizeY, int time256)
{
    if (nBlkSizeX < 32)
    {
        ResultBlock_Mode2_SSE2(pDst, dst_pitch, pMCB, MCB_pitch, pMCF, MCF_pitch, pRef, ref_pitch, pSrc, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
    }

    const __m256i zero256 = _mm256_setzero_si256();
    const __m256i vT256 = _mm256_set1_epi16(static_cast<short>(time256));
    const __m256i vInvT256 = _mm256_set1_epi16(static_cast<short>(256 - time256));
    const __m128i zero128 = _mm_setzero_si128();
    const __m128i vT128 = _mm_set1_epi16(static_cast<short>(time256));
    const __m128i vInvT128 = _mm_set1_epi16(static_cast<short>(256 - time256));

    for (int h = 0; h < nBlkSizeY; h++)
    {
        int w = 0;
        for (; w + 32 <= nBlkSizeX; w += 32)
        {
            __m256i vRef = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pRef + w));
            __m256i vSrc = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pSrc + w));
            __m256i vMCB = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCB + w));
            __m256i vMCF = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(pMCF + w));

            __m256i ref_lo = _mm256_unpacklo_epi8(vRef, zero256);
            __m256i src_lo = _mm256_unpacklo_epi8(vSrc, zero256);
            __m256i avg_lo = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(ref_lo, vT256), _mm256_mullo_epi16(src_lo, vInvT256)), 8);

            __m256i ref_hi = _mm256_unpackhi_epi8(vRef, zero256);
            __m256i src_hi = _mm256_unpackhi_epi8(vSrc, zero256);
            __m256i avg_hi = _mm256_srli_epi16(_mm256_add_epi16(_mm256_mullo_epi16(ref_hi, vT256), _mm256_mullo_epi16(src_hi, vInvT256)), 8);

            __m256i vAvg = _mm256_packus_epi16(avg_lo, avg_hi);

            __m256i min_bf = _mm256_min_epu8(vMCB, vMCF);
            __m256i max_bf = _mm256_max_epu8(vMCB, vMCF);
            __m256i vDyn   = _mm256_min_epu8(_mm256_max_epu8(vAvg, min_bf), max_bf);

            _mm256_storeu_si256(reinterpret_cast<__m256i *>(pDst + w), vDyn);
        }
        for (; w + 16 <= nBlkSizeX; w += 16)
        {
            __m128i vRef = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i ref_lo = _mm_unpacklo_epi8(vRef, zero128);
            __m128i src_lo = _mm_unpacklo_epi8(vSrc, zero128);
            __m128i avg_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_lo, vT128), _mm_mullo_epi16(src_lo, vInvT128)), 8);

            __m128i ref_hi = _mm_unpackhi_epi8(vRef, zero128);
            __m128i src_hi = _mm_unpackhi_epi8(vSrc, zero128);
            __m128i avg_hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_hi, vT128), _mm_mullo_epi16(src_hi, vInvT128)), 8);

            __m128i vAvg = _mm_packus_epi16(avg_lo, avg_hi);

            __m128i min_bf = _mm_min_epu8(vMCB, vMCF);
            __m128i max_bf = _mm_max_epu8(vMCB, vMCF);
            __m128i vDyn   = _mm_min_epu8(_mm_max_epu8(vAvg, min_bf), max_bf);

            _mm_storeu_si128(reinterpret_cast<__m128i *>(pDst + w), vDyn);
        }
        if (w + 8 <= nBlkSizeX)
        {
            __m128i vRef = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pRef + w));
            __m128i vSrc = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pSrc + w));
            __m128i vMCB = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCB + w));
            __m128i vMCF = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pMCF + w));

            __m128i ref_lo = _mm_unpacklo_epi8(vRef, zero128);
            __m128i src_lo = _mm_unpacklo_epi8(vSrc, zero128);
            __m128i avg_lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ref_lo, vT128), _mm_mullo_epi16(src_lo, vInvT128)), 8);

            __m128i vAvg = _mm_packus_epi16(avg_lo, zero128);

            __m128i min_bf = _mm_min_epu8(vMCB, vMCF);
            __m128i max_bf = _mm_max_epu8(vMCB, vMCF);
            __m128i vDyn   = _mm_min_epu8(_mm_max_epu8(vAvg, min_bf), max_bf);

            _mm_storel_epi64(reinterpret_cast<__m128i *>(pDst + w), vDyn);
            w += 8;
        }
        for (; w < nBlkSizeX; w++)
        {
            int avg = (pRef[w] * time256 + pSrc[w] * (256 - time256)) >> 8;
            pDst[w] = static_cast<uint8_t>(MEDIAN<uint8_t>(static_cast<uint8_t>(avg), pMCB[w], pMCF[w]));
        }
        pDst += dst_pitch;
        pMCB += MCB_pitch;
        pMCF += MCF_pitch;
        pRef += ref_pitch;
        pSrc += src_pitch;
    }
    _mm256_zeroupper();
}
#endif

template<typename pixel_t>
void MVBlockFps::ResultBlock(BYTE *pDst8, int dst_pitch, const BYTE * pMCB8, int MCB_pitch, const BYTE * pMCF8, int MCF_pitch,
  const BYTE * pRef8, int ref_pitch, const BYTE * pSrc8, int src_pitch, BYTE *maskB, int mask_pitch, BYTE *maskF,
  BYTE *pOcc, int nBlkSizeX, int nBlkSizeY, int time256, int mode, int bits_per_pixel)
{
#if defined(__ARM_NEON) || defined(_M_ARM64) || defined(__aarch64__)
  if constexpr (sizeof(pixel_t) == 1)
  {
    if (mode == 2)
    {
      ResultBlock_Mode2_NEON(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                             pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
      return;
    }
    else if (mode == 1)
    {
      ResultBlock_Mode1_NEON(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                             pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
      return;
    }
    else if (mode == 0)
    {
      ResultBlock_Mode0_NEON(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                             nBlkSizeX, nBlkSizeY, time256);
      return;
    }
  }
#elif defined(INTEL_INTRINSICS)
  if constexpr (sizeof(pixel_t) == 1)
  {
    if ((cpuFlags & CPUF_AVX2) != 0)
    {
      if (mode == 2)
      {
        ResultBlock_Mode2_AVX2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
      }
      else if (mode == 1)
      {
        ResultBlock_Mode1_AVX2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
      }
      else if (mode == 0)
      {
        ResultBlock_Mode0_AVX2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               nBlkSizeX, nBlkSizeY, time256);
        return;
      }
    }
    else if ((cpuFlags & CPUF_SSE2) != 0)
    {
      if (mode == 2)
      {
        ResultBlock_Mode2_SSE2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
      }
      else if (mode == 1)
      {
        ResultBlock_Mode1_SSE2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               pRef8, ref_pitch, pSrc8, src_pitch, nBlkSizeX, nBlkSizeY, time256);
        return;
      }
      else if (mode == 0)
      {
        ResultBlock_Mode0_SSE2(pDst8, dst_pitch, pMCB8, MCB_pitch, pMCF8, MCF_pitch,
                               nBlkSizeX, nBlkSizeY, time256);
        return;
      }
    }
  }
#endif
  pixel_t *pDst = reinterpret_cast<pixel_t *>(pDst8);
  const pixel_t *pMCB = reinterpret_cast<const pixel_t *>(pMCB8);
  const pixel_t *pMCF = reinterpret_cast<const pixel_t *>(pMCF8);
  const pixel_t *pRef = reinterpret_cast<const pixel_t *>(pRef8);
  const pixel_t *pSrc = reinterpret_cast<const pixel_t *>(pSrc8);
  dst_pitch /= sizeof(pixel_t);
  src_pitch /= sizeof(pixel_t);
  ref_pitch /= sizeof(pixel_t);
  MCB_pitch /= sizeof(pixel_t);
  MCF_pitch /= sizeof(pixel_t);

  const float time256_f = time256 / 256.0f;

  if (mode == 0)
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        if constexpr (sizeof(pixel_t) == 4) {
          float mca = pMCB[w] * time256_f + pMCF[w] * (1.0f - time256_f); // MC fetched average
          pDst[w] = mca;
        }
        else {
          int mca = (pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8; // MC fetched average
          pDst[w] = mca;
        }
      }
      pDst += dst_pitch;
      pMCB += MCB_pitch;
      pMCF += MCF_pitch;
    }
  }
  else if (mode == 1) // default, best working mode
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        if constexpr (sizeof(pixel_t) == 4) {
          float mca = pMCB[w] * time256_f + pMCF[w] * (1.0f - time256_f); // MC fetched average
          float sta = MEDIAN<pixel_t>(pRef[w], pSrc[w], mca); // static median
          pDst[w] = sta;
        } else {
          int mca = (pMCB[w] * time256 + pMCF[w] * (256 - time256)) >> 8; // MC fetched average
          int sta = MEDIAN<pixel_t>(pRef[w], pSrc[w], mca); // static median
          pDst[w] = sta;
        }

      }
      pDst += dst_pitch;
      pMCB += MCB_pitch;
      pMCF += MCF_pitch;
      pRef += ref_pitch;
      pSrc += src_pitch;
    }
  }
  else if (mode == 2) // default, best working mode
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        if constexpr (sizeof(pixel_t) == 4) {
          float avg = pRef[w] * time256_f + pSrc[w] * (1.0f - time256_f); // simple temporal non-MC average
          float dyn = MEDIAN<pixel_t>(avg, pMCB[w], pMCF[w]); // dynamic median
          pDst[w] = dyn;
        }
        else {
          int avg = (pRef[w] * time256 + pSrc[w] * (256 - time256)) >> 8; // simple temporal non-MC average
          int dyn = MEDIAN<pixel_t>(avg, pMCB[w], pMCF[w]); // dynamic median
          pDst[w] = dyn;
        }
      }
      pDst += dst_pitch;
      pMCB += MCB_pitch;
      pMCF += MCF_pitch;
      pRef += ref_pitch;
      pSrc += src_pitch;
    }
  }
  else if (mode == 3 || mode == 6)
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        if constexpr (sizeof(pixel_t) == 4) {
          const float maskF_f = maskF[w] / 255.0f;
          const float maskB_f = maskB[w] / 255.0f;
          const float rounder_why = 255 / 256.0f / 256.0f;
          // remark: maskF/maskB are 8 bits!
          pDst[w] = 
            ((maskB_f * pMCF[w] + (1.0f - maskB_f)*pMCB[w] + rounder_why))*time256_f +
            ((maskF_f * pMCB[w] + (1.0f - maskF_f)*pMCF[w] + rounder_why))*(1.0f - time256_f);
        }
        else {
          // remark: maskF/maskB are 8 bits!
          pDst[w] = (((maskB[w] * pMCF[w] + (255 - maskB[w])*pMCB[w] + 255) >> 8)*time256 +
            ((maskF[w] * pMCB[w] + (255 - maskF[w])*pMCF[w] + 255) >> 8)*(256 - time256)) >> 8;
        }
      }
      pDst += dst_pitch;
      pMCB += MCB_pitch;
      pMCF += MCF_pitch;
//			pRef += ref_pitch;
//			pSrc += src_pitch;
      maskB += mask_pitch;
      maskF += mask_pitch;
    }
  }
  else if (mode == 4 || mode == 7)
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        if constexpr (sizeof(pixel_t) == 4) {
          const float maskF_f = maskF[w] / 255.0f;
          const float maskB_f = maskB[w] / 255.0f;
          const float pOcc_f = pOcc[w] / 255.0f;
          const float rounder_why = 255 / 256.0f / 256.0f;
          float f = (maskF_f * pMCB[w] + (1.0f - maskF_f)*pMCF[w] + rounder_why);
          float b = (maskB_f * pMCF[w] + (1.0f - maskB_f)*pMCB[w] + rounder_why);
          float avg = (pRef[w] * time256_f + pSrc[w] * (1.0f - time256_f) + rounder_why); // simple temporal non-MC average
          float m = b*time256_f + f * (1.0f - time256_f);
          pDst[w] = (avg * pOcc_f + m * (1.0f - pOcc_f) + rounder_why);
        }
        else {
          // remark: maskF/maskB,pOcc are 8 bits!
          int f = (maskF[w] * pMCB[w] + (255 - maskF[w])*pMCF[w] + 255) >> 8;
          int b = (maskB[w] * pMCF[w] + (255 - maskB[w])*pMCB[w] + 255) >> 8;
          int avg = (pRef[w] * time256 + pSrc[w] * (256 - time256) + 255) >> 8; // simple temporal non-MC average
          int m = (b*time256 + f * (256 - time256)) >> 8;
          pDst[w] = (avg * pOcc[w] + m * (255 - pOcc[w]) + 255) >> 8;
        }
      }
      pDst += dst_pitch;
      pMCB += MCB_pitch;
      pMCF += MCF_pitch;
      pRef += ref_pitch;
      pSrc += src_pitch;
      maskB += mask_pitch;
      maskF += mask_pitch;
      pOcc += mask_pitch;
    }
  }
  else if (mode == 5 || mode == 8) // debug modes show mask
  {
    for (int h = 0; h < nBlkSizeY; h++)
    {
      for (int w = 0; w < nBlkSizeX; w++)
      {
        // remark: maskF/maskB,pOcc are 8 bits!
        if constexpr(sizeof(pixel_t) == 1)
          pDst[w] = pOcc[w];
        else if constexpr (sizeof(pixel_t) == 2)
          pDst[w] = (pixel_t)(pOcc[w]) << (bits_per_pixel - 8);
        else
          pDst[w] = (pixel_t)(pOcc[w]*(1/255.0f));
      }
      pDst += dst_pitch;
      pOcc += mask_pitch;
    }
  }
}


void MVBlockFps::compensate_overlap_slice(Slicer::TaskData &td)
{
  if (nOverlapY == 0
    || (td._y_beg == 0 && td._y_end == nBlkYE))
  {
    compensate_overlap_slice(td._y_beg, td._y_end);
  }
  else
  {
    assert(td._y_end - td._y_beg >= 2);

    compensate_overlap_slice(td._y_beg, td._y_end - 1);

    const conc::AioAdd <int> inc_ftor(+1);

    const int cnt_top = conc::AtomicIntOp::exec_new(
      _boundary_cnt_arr[td._y_beg],
      inc_ftor
    );
    if (td._y_beg > 0 && cnt_top == 2)
    {
      compensate_overlap_slice(td._y_beg - 1, td._y_beg);
    }

    int cnt_bot = 2;
    if (td._y_end < nBlkYE)
    {
      cnt_bot = conc::AtomicIntOp::exec_new(
        _boundary_cnt_arr[td._y_end],
        inc_ftor
      );
    }
    if (cnt_bot == 2)
    {
      compensate_overlap_slice(td._y_end - 1, td._y_end);
    }
  }
}

void MVBlockFps::compensate_overlap_slice(int y_beg, int y_end)
{
  const int cpStepX = nBlkSizeX - nOverlapX;
  const int cpStepY = nBlkSizeY - nOverlapY;
  const int cpStepX_UV = cpStepX >> nLogxRatioUVs[1];
  const int cpStepY_UV = cpStepY >> nLogyRatioUVs[1];
  const int nBlkSizeX_UV = nBlkSizeX >> nLogxRatioUVs[1];
  const int nBlkSizeY_UV = nBlkSizeY >> nLogyRatioUVs[1];

  BYTE *myTmpBlock = (BYTE *)_aligned_malloc(nBlkPitch * nBlkSizeY * pixelsize_super, 16);

  short *winOver;
  short *winOverUV;

  for (int by = y_beg; by < y_end; by++)
  {
    // indexing overlap windows weighting table: top=0 middle=3 bottom=6
    const int wby = (by == 0) ? 0 * 3 : (by == nBlkYE - 1) ? 2 * 3 : 1 * 3;

    for (int bx = 0; bx < nBlkXE; bx++)
    {
      const int wbx = (bx == 0) ? 0 : (bx == nBlkXE - 1) ? 2 : 1;
      winOver = OverWins->GetWindow(wby + wbx);
      if (!isGrey)
        winOverUV = OverWinsUV->GetWindow(wby + wbx);

      const int i = by*nBlkX + bx;

      const FakeBlockData &blockB = mvClipB.GetBlock(0, i);
      const FakeBlockData &blockF = mvClipF.GetBlock(0, i);

      const int refxB = blockB.GetX() * nPel + ((blockB.GetMV().x*(256 - _cpTime256)) >> 8);
      const int refyB = blockB.GetY() * nPel + ((blockB.GetMV().y*(256 - _cpTime256)) >> 8);
      const int refxF = blockF.GetX() * nPel + ((blockF.GetMV().x*_cpTime256) >> 8);
      const int refyF = blockF.GetY() * nPel + ((blockF.GetMV().y*_cpTime256) >> 8);

      const int xx = bx * cpStepX;
      const int xxUV = bx * cpStepX_UV;

      for (int p = 0; p < 3; p++)
      {
        if (_cpNeedProcessPlanes[p]) {
          const int current_xx = (p == 0) ? xx : xxUV;
          const int curStepY = (p == 0) ? cpStepY : cpStepY_UV;
          const int curPitch = (p == 0) ? nPitchY : nPitchUV;
          BYTE *pMaskB = (p == 0 ? _cpPMaskFullYB : _cpPMaskFullUVB) + (int64_t)by * curStepY * curPitch + current_xx;
          BYTE *pMaskF = (p == 0 ? _cpPMaskFullYF : _cpPMaskFullUVF) + (int64_t)by * curStepY * curPitch + current_xx;
          BYTE *pOcc = (p == 0 ? _cpPMaskOccY : _cpPMaskOccUV) + (int64_t)by * curStepY * curPitch + current_xx;
          const BYTE *pRefP = _cpPRef[p] + (int64_t)by * curStepY * _cpNRefPitches[p] + (int64_t)current_xx * pixelsize_super;
          const BYTE *pSrcP = _cpPSrc[p] + (int64_t)by * curStepY * _cpNSrcPitches[p] + (int64_t)current_xx * pixelsize_super;

          if (pixelsize_super == 1) {
            ResultBlock<uint8_t>(myTmpBlock, nBlkPitch*pixelsize_super,
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefP, _cpNRefPitches[p],
              pSrcP, _cpNSrcPitches[p],
              pMaskB, curPitch,
              pMaskF,
              pOcc,
              (p == 0 ? nBlkSizeX : nBlkSizeX_UV),
              (p == 0 ? nBlkSizeY : nBlkSizeY_UV),
              _cpTime256, _cpMode, bits_per_pixel_super);
            switch (p) {
            case 0: OVERSLUMA((uint16_t *)(DstShort) + (int64_t)by * cpStepY * dstShortPitch + current_xx, dstShortPitch, myTmpBlock, nBlkPitch * pixelsize_super, winOver, nBlkSizeX); break;
            case 1: OVERSCHROMA((uint16_t *)(DstShortU) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx, dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            case 2: OVERSCHROMA((uint16_t *)(DstShortV) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx, dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            }
          }
          else if (pixelsize_super == 2)
          {
            ResultBlock<uint16_t>(myTmpBlock, nBlkPitch*pixelsize_super,
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefP, _cpNRefPitches[p],
              pSrcP, _cpNSrcPitches[p],
              pMaskB, curPitch,
              pMaskF,
              pOcc,
              (p == 0 ? nBlkSizeX : nBlkSizeX_UV),
              (p == 0 ? nBlkSizeY : nBlkSizeY_UV),
              _cpTime256, _cpMode, bits_per_pixel_super);
            switch (p) {
            case 0: OVERSLUMA16((uint16_t *)((int *)(DstShort) + (int64_t)by * cpStepY * dstShortPitch + current_xx), dstShortPitch, myTmpBlock, nBlkPitch * pixelsize_super, winOver, nBlkSizeX); break;
            case 1: OVERSCHROMA16((uint16_t *)((int *)(DstShortU) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx), dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            case 2: OVERSCHROMA16((uint16_t *)((int *)(DstShortV) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx), dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            }
          }
          else if (pixelsize_super == 4)
          {
            ResultBlock<float>(myTmpBlock, nBlkPitch*pixelsize_super,
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefP, _cpNRefPitches[p],
              pSrcP, _cpNSrcPitches[p],
              pMaskB, curPitch,
              pMaskF,
              pOcc,
              (p == 0 ? nBlkSizeX : nBlkSizeX_UV),
              (p == 0 ? nBlkSizeY : nBlkSizeY_UV),
              _cpTime256, _cpMode, bits_per_pixel_super);
            switch (p) {
            case 0: OVERSLUMA32((uint16_t *)((float *)(DstShort) + (int64_t)by * cpStepY * dstShortPitch + current_xx), dstShortPitch, myTmpBlock, nBlkPitch * pixelsize_super, winOver, nBlkSizeX); break;
            case 1: OVERSCHROMA32((uint16_t *)((float *)(DstShortU) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx), dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            case 2: OVERSCHROMA32((uint16_t *)((float *)(DstShortV) + (int64_t)by * cpStepY_UV * dstShortPitchUV + current_xx), dstShortPitchUV, myTmpBlock, nBlkPitch * pixelsize_super, winOverUV, nBlkSizeX_UV); break;
            }
          }
        }
      }
    }
  }

  _aligned_free(myTmpBlock);
}

void MVBlockFps::compensate_normal_slice(Slicer::TaskData &td)
{
  const int nBlkSizeX_UV = nBlkSizeX >> nLogxRatioUVs[1];
  const int nBlkSizeY_UV = nBlkSizeY >> nLogyRatioUVs[1];

  for (int by = td._y_beg; by < td._y_end; ++by)
  {
    const int cur_y_Y = by * nBlkSizeY;
    const int cur_y_UV = by * nBlkSizeY_UV;

    BYTE *pDstRow[3];
    const BYTE *pRefRow[3];
    const BYTE *pSrcRow[3];
    BYTE *pMaskBRow[3];
    BYTE *pMaskFRow[3];
    BYTE *pOccRow[3];

    for (int p = 0; p < 3; ++p)
    {
      const int rowY = (p == 0) ? cur_y_Y : cur_y_UV;
      const int pitchMask = (p == 0) ? nPitchY : nPitchUV;
      pDstRow[p] = _cpPDst[p] + (int64_t)rowY * _cpNDstPitches[p];
      pRefRow[p] = _cpPRef[p] + (int64_t)rowY * _cpNRefPitches[p];
      pSrcRow[p] = _cpPSrc[p] + (int64_t)rowY * _cpNSrcPitches[p];
      if (_cpMode >= 3)
      {
        pMaskBRow[p] = (p == 0 ? _cpPMaskFullYB : _cpPMaskFullUVB) + (int64_t)rowY * pitchMask;
        pMaskFRow[p] = (p == 0 ? _cpPMaskFullYF : _cpPMaskFullUVF) + (int64_t)rowY * pitchMask;
        pOccRow[p] = (_cpPMaskOccY != nullptr) ? ((p == 0 ? _cpPMaskOccY : _cpPMaskOccUV) + (int64_t)rowY * pitchMask) : nullptr;
      }
      else
      {
        pMaskBRow[p] = nullptr;
        pMaskFRow[p] = nullptr;
        pOccRow[p] = nullptr;
      }
    }

    for (int bx = 0; bx < nBlkXE; ++bx)
    {
      const int i = by * nBlkX + bx;
      const FakeBlockData &blockB = mvClipB.GetBlock(0, i);
      const FakeBlockData &blockF = mvClipF.GetBlock(0, i);

      const int refxB = blockB.GetX() * nPel + ((blockB.GetMV().x * (256 - _cpTime256)) >> 8);
      const int refyB = blockB.GetY() * nPel + ((blockB.GetMV().y * (256 - _cpTime256)) >> 8);
      const int refxF = blockF.GetX() * nPel + ((blockF.GetMV().x * _cpTime256) >> 8);
      const int refyF = blockF.GetY() * nPel + ((blockF.GetMV().y * _cpTime256) >> 8);

      const int xx_Y = bx * nBlkSizeX;
      const int xx_UV = bx * nBlkSizeX_UV;

      for (int p = 0; p < 3; ++p)
      {
        if (_cpNeedProcessPlanes[p])
        {
          const int xx = (p == 0) ? xx_Y : xx_UV;
          const int blkX = (p == 0) ? nBlkSizeX : nBlkSizeX_UV;
          const int blkY = (p == 0) ? nBlkSizeY : nBlkSizeY_UV;
          const int maskPitch = (p == 0) ? nPitchY : nPitchUV;

          BYTE *pDstBlock = pDstRow[p] + (int64_t)xx * pixelsize_super;
          const BYTE *pRefBlock = pRefRow[p] + (int64_t)xx * pixelsize_super;
          const BYTE *pSrcBlock = pSrcRow[p] + (int64_t)xx * pixelsize_super;
          BYTE *pMaskB = (_cpMode >= 3) ? (pMaskBRow[p] + xx) : nullptr;
          BYTE *pMaskF = (_cpMode >= 3) ? (pMaskFRow[p] + xx) : nullptr;
          BYTE *pOcc = (pOccRow[p] != nullptr) ? (pOccRow[p] + xx) : nullptr;

          if (pixelsize_super == 1)
          {
            ResultBlock<uint8_t>(pDstBlock, _cpNDstPitches[p],
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefBlock, _cpNRefPitches[p],
              pSrcBlock, _cpNSrcPitches[p],
              pMaskB, maskPitch,
              pMaskF,
              pOcc,
              blkX, blkY,
              _cpTime256, _cpMode, bits_per_pixel_super);
          }
          else if (pixelsize_super == 2)
          {
            ResultBlock<uint16_t>(pDstBlock, _cpNDstPitches[p],
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefBlock, _cpNRefPitches[p],
              pSrcBlock, _cpNSrcPitches[p],
              pMaskB, maskPitch,
              pMaskF,
              pOcc,
              blkX, blkY,
              _cpTime256, _cpMode, bits_per_pixel_super);
          }
          else if (pixelsize_super == 4)
          {
            ResultBlock<float>(pDstBlock, _cpNDstPitches[p],
              _cpPPlanesB[p]->GetPointer(p == 0 ? refxB : pos_to_chroma(blockB.GetX() * nPel, refxB - blockB.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyB : pos_to_chroma(blockB.GetY() * nPel, refyB - blockB.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesB[p]->GetPitch(),
              _cpPPlanesF[p]->GetPointer(p == 0 ? refxF : pos_to_chroma(blockF.GetX() * nPel, refxF - blockF.GetX() * nPel, nLogxRatioUVs[1]), p == 0 ? refyF : pos_to_chroma(blockF.GetY() * nPel, refyF - blockF.GetY() * nPel, nLogyRatioUVs[1])),
              _cpPPlanesF[p]->GetPitch(),
              pRefBlock, _cpNRefPitches[p],
              pSrcBlock, _cpNSrcPitches[p],
              pMaskB, maskPitch,
              pMaskF,
              pOcc,
              blkX, blkY,
              _cpTime256, _cpMode, bits_per_pixel_super);
          }
        }
      }
    }

    // Blend rest right edge for this row (use edge-extended chroma width to match block grid)
    const int nWidthEUV = nWidthE / xRatioUVs[1];
    const int restRightY = nWidthE - nBlkSizeX * nBlkXE;
    const int restRightUV = nWidthEUV - nBlkSizeX_UV * nBlkXE;
    if (restRightY > 0)
    {
      const int rightOffset_Y = nBlkSizeX * nBlkXE;
      const int rightOffset_UV = nBlkSizeX_UV * nBlkXE;

      for (int p = 0; p < 3; ++p)
      {
        if (_cpNeedProcessPlanes[p])
        {
          const int rightOffset = (p == 0) ? rightOffset_Y : rightOffset_UV;
          const int blkY = (p == 0) ? nBlkSizeY : nBlkSizeY_UV;
          const int restRight = (p == 0) ? restRightY : restRightUV;

          BYTE *pDstRight = pDstRow[p] + (int64_t)rightOffset * pixelsize_super;
          const BYTE *pSrcRight = pSrcRow[p] + (int64_t)rightOffset * pixelsize_super;
          const BYTE *pRefRight = pRefRow[p] + (int64_t)rightOffset * pixelsize_super;

          if (pixelsize_super == 1)
          {
            Blend<uint8_t>(pDstRight, pSrcRight, pRefRight,
              blkY, restRight,
              _cpNDstPitches[p], _cpNSrcPitches[p], _cpNRefPitches[p],
              _cpTime256, cpuFlags);
          }
          else if (pixelsize_super == 2)
          {
            Blend<uint16_t>(pDstRight, pSrcRight, pRefRight,
              blkY, restRight,
              _cpNDstPitches[p], _cpNSrcPitches[p], _cpNRefPitches[p],
              _cpTime256, cpuFlags);
          }
          else if (pixelsize_super == 4)
          {
            Blend<float>(pDstRight, pSrcRight, pRefRight,
              blkY, restRight,
              _cpNDstPitches[p], _cpNSrcPitches[p], _cpNRefPitches[p],
              _cpTime256, cpuFlags);
          }
        }
      }
    }
  }
}

PVideoFrame __stdcall MVBlockFps::GetFrame(int n, IScriptEnvironment* env)
{
  int nWidth_B = nBlkXE*(nBlkSizeX - nOverlapX) + nOverlapX;
  int nHeight_B = nBlkYE*(nBlkSizeY - nOverlapY) + nOverlapY;
  // chroma size of the block grid frame (edge_ext); the members nHeightUV/nWidthUV are the real
  // frame size, used where dst itself is written (blend fallback on bad vectors)
  int nHeightEUV = nHeightE / yRatioUVs[1];
  int nWidthEUV = nWidthE / xRatioUVs[1];

  // intermediate product may be very large! Now I know how to multiply int64
  int nleft = (int)(int64_t(n)* fa / fb);
  int time256 = int((double(n)*double(fa) / double(fb) - nleft) * 256 + 0.5);

  PVideoFrame dst;
  BYTE *pDst[3];
  const BYTE *pRef[3], *pSrc[3];
  int nDstPitches[3], nRefPitches[3], nSrcPitches[3];


  int off = mvClipB.GetDeltaFrame(); // integer offset of reference frame
  if (off <= 0)
  {
    env->ThrowError("MBlockFps: cannot use motion vectors with absolute frame references.");
  }
  // usually off must be = 1
  if (off > 1)
    time256 = time256 / off;

  int nright = nleft + off;


  // v2.0
  if (time256 == 0) {
    dst = child->GetFrame(nleft, env); // simply left
    return dst;
  }
  else if (time256 == 256) {
    dst = child->GetFrame(nright, env); // simply right
    return dst;
  }

  PVideoFrame mvF = mvClipF.GetFrame(nright, env);
  mvClipF.Update(mvF, env);// forward from current to next
  mvF = 0;

  PVideoFrame mvB = mvClipB.GetFrame(nleft, env);
  mvClipB.Update(mvB, env);// backward from next to current
  mvB = 0;

  PVideoFrame src = super->GetFrame(nleft, env);
  PVideoFrame ref = super->GetFrame(nright, env);//  ref for backward compensation

  dst = has_at_least_v8 ? env->NewVideoFrameP(vi, &src) : env->NewVideoFrame(vi); // frame property support
  // half: the input frames widened, the float work frame (with the frame properties), rounded at the end
  PVideoFrame dstHalf;
  if (half_flag) {
    src = ClipFnc::widen_half_frame(src, vi_in_work, env, cpuFlags);
    ref = ClipFnc::widen_half_frame(ref, vi_in_work, env, cpuFlags);
    dstHalf = dst;
    dst = has_at_least_v8 ? env->NewVideoFrameP(vi_work, &dstHalf) : env->NewVideoFrame(vi_work);
  }

  bool needProcessPlanes[3] = { true, !!(nSuperModeYUV & UPLANE) && !isGrey, !!(nSuperModeYUV & VPLANE) && !isGrey};


  if (mvClipB.IsUsable() && mvClipF.IsUsable())
  {
    PVideoFrame dstExt;
    if (edge_ext)
      dstExt = env->NewVideoFrame(vi_dst_ext);
    const PVideoFrame& target = edge_ext ? dstExt : dst;

    int planes_y[4] = { PLANAR_Y, PLANAR_U, PLANAR_V, PLANAR_A };
    int planes_r[4] = { PLANAR_G, PLANAR_B, PLANAR_R, PLANAR_A };
    int *planes = (vi.IsYUV() || vi.IsYUVA()) ? planes_y : planes_r;
    planecount = ClipFnc::nbr_planes_processed(vi);
    for (int p = 0; p < planecount; ++p) {
      const int plane = planes[p];
      pSrc[p] = src->GetReadPtr(plane);
      nSrcPitches[p] = src->GetPitch(plane);

      pRef[p] = ref->GetReadPtr(plane);
      nRefPitches[p] = ref->GetPitch(plane);

      pDst[p] = target->GetWritePtr(plane);
      nDstPitches[p] = target->GetPitch(plane);
    }

    // Direct3D 12 GPU Gather-Based Frame Synthesis Offload (8-bit integer only; 16-bit float/half falls back to CPU)
    if (!half_flag && pixelsize_super == 1 && D3D12FlowSynthesis::GetInstance().IsAvailable())
    {
      const uint8_t* pGpuSrc[3] = {
        pSrc[0] + nSuperHPad + nSrcPitches[0] * nSuperVPad,
        pSrc[1] + (nSuperHPad >> nLogxRatioUVs[1]) + nSrcPitches[1] * (nSuperVPad >> nLogyRatioUVs[1]),
        pSrc[2] + (nSuperHPad >> nLogxRatioUVs[1]) + nSrcPitches[2] * (nSuperVPad >> nLogyRatioUVs[1])
      };
      const uint8_t* pGpuRef[3] = {
        pRef[0] + nSuperHPad + nRefPitches[0] * nSuperVPad,
        pRef[1] + (nSuperHPad >> nLogxRatioUVs[1]) + nRefPitches[1] * (nSuperVPad >> nLogyRatioUVs[1]),
        pRef[2] + (nSuperHPad >> nLogxRatioUVs[1]) + nRefPitches[2] * (nSuperVPad >> nLogyRatioUVs[1])
      };
      uint8_t* pGpuDst[3] = {
        dst->GetWritePtr(planes[0]),
        planecount > 1 ? dst->GetWritePtr(planes[1]) : nullptr,
        planecount > 2 ? dst->GetWritePtr(planes[2]) : nullptr
      };
      int nGpuDstPitches[3] = {
        dst->GetPitch(planes[0]),
        planecount > 1 ? dst->GetPitch(planes[1]) : 0,
        planecount > 2 ? dst->GetPitch(planes[2]) : 0
      };

      int widthUV = nWidth >> nLogxRatioUVs[1];
      int heightUV = nHeight >> nLogyRatioUVs[1];

      bool gpuSuccess = D3D12FlowSynthesis::GetInstance().SynthesizeFrame(
        pGpuSrc, nSrcPitches,
        pGpuRef, nRefPitches,
        pGpuDst, nGpuDstPitches,
        nWidth, nHeight,
        widthUV, heightUV,
        planecount,
        time256,
        nPel,
        nBlkX, nBlkY,
        mvClipB, mvClipF,
        mode,
        nBlkSizeX, nBlkSizeY,
        0, // flowMode = 0 (MBlockFps block-based dynamic median)
        nleft, nright
      );

      if (gpuSuccess)
      {
        return dst;
      }
    }

    BYTE *pDstSave[3];
    pDstSave[0] = pDst[0];
    pDstSave[1] = pDst[1];
    pDstSave[2] = pDst[2];

    pRefBGOF->Update(YUVPLANES, (BYTE*)pRef[0], nRefPitches[0], (BYTE*)pRef[1], nRefPitches[1], (BYTE*)pRef[2], nRefPitches[2]);// v2.0
    pRefFGOF->Update(YUVPLANES, (BYTE*)pSrc[0], nSrcPitches[0], (BYTE*)pSrc[1], nSrcPitches[1], (BYTE*)pSrc[2], nSrcPitches[2]);

    MVPlane *pPlanesB[3];
    MVPlane *pPlanesF[3];

    pPlanesB[0] = pRefBGOF->GetFrame(0)->GetPlane(YPLANE);
    pPlanesB[1] = pRefBGOF->GetFrame(0)->GetPlane(UPLANE);
    pPlanesB[2] = pRefBGOF->GetFrame(0)->GetPlane(VPLANE);

    pPlanesF[0] = pRefFGOF->GetFrame(0)->GetPlane(YPLANE);
    pPlanesF[1] = pRefFGOF->GetFrame(0)->GetPlane(UPLANE);
    pPlanesF[2] = pRefFGOF->GetFrame(0)->GetPlane(VPLANE);

    PROFILE_START(MOTION_PROFILE_COMPENSATION);
    int blocks = mvClipB.GetBlkCount();

    // int maxoffset = nPitchY*(nHeightP-nBlkSizeY)-nBlkSizeX; not used

    if (mode >= 3 && mode <= 8) {
      // Masks are 8 bit (only required for modes 3..8)
      MemZoneSet(MaskFullYB, 0, nWidthP, nHeightP, 0, 0, nPitchY); // put zeros
      MemZoneSet(MaskFullYF, 0, nWidthP, nHeightP, 0, 0, nPitchY);

      PROFILE_START(MOTION_PROFILE_MASK);
      if (mode <= 5)
        MakeVectorOcclusionMaskTime(mvClipF, nBlkX, nBlkY, ml, 1.0, nPel, smallMaskF, nBlkXP, time256, nBlkSizeX - nOverlapX, nBlkSizeY - nOverlapY);
      else // 6 to 8  // PF 161115 bits_per_pixel scale through dSADNormFactor
        MakeSADMaskTime(mvClipF, nBlkX, nBlkY, 4.0 / (ml*nBlkSizeX*nBlkSizeY) / (1 << (bits_per_pixel - 8)), 1.0, nPel, smallMaskF, nBlkXP, time256, nBlkSizeX - nOverlapX, nBlkSizeY - nOverlapY);
      // bits_per_pixel is used: of the clip from which vectors were calculated (not bits_per_pixel_super)

      CheckAndPadMaskSmall(smallMaskF, nBlkXP, nBlkYP, nBlkX, nBlkY);

      PROFILE_STOP(MOTION_PROFILE_MASK);

      PROFILE_START(MOTION_PROFILE_RESIZE);
      // upsize (bilinear interpolate) vector masks to fullframe size
      upsizer->SimpleResizeDo_uint8(MaskFullYF, nWidthP, nHeightP, nPitchY, smallMaskF, nBlkXP, nBlkXP);
      if (!isGrey)
        upsizerUV->SimpleResizeDo_uint8(MaskFullUVF, nWidthPUV, nHeightPUV, nPitchUV, smallMaskF, nBlkXP, nBlkXP);
      // now we have forward fullframe blured occlusion mask in maskF arrays
      PROFILE_STOP(MOTION_PROFILE_RESIZE);
      PROFILE_START(MOTION_PROFILE_MASK);
      if (mode <= 5)
        MakeVectorOcclusionMaskTime(mvClipB, nBlkX, nBlkY, ml, 1.0, nPel, smallMaskB, nBlkXP, (256 - time256), nBlkSizeX - nOverlapX, nBlkSizeY - nOverlapY);
      else // 6 to 8  // PF 161115 bits_per_pixel scale through dSADNormFactor
        MakeSADMaskTime(mvClipB, nBlkX, nBlkY, 4.0 / (ml*nBlkSizeX*nBlkSizeY) / (1 << (bits_per_pixel - 8)), 1.0, nPel, smallMaskB, nBlkXP, 256 - time256, nBlkSizeX - nOverlapX, nBlkSizeY - nOverlapY);
      // bits_per_pixel is used: of the clip from which vectors were calculated (not bits_per_pixel_super)

      CheckAndPadMaskSmall(smallMaskB, nBlkXP, nBlkYP, nBlkX, nBlkY);

      PROFILE_STOP(MOTION_PROFILE_MASK);
      PROFILE_START(MOTION_PROFILE_RESIZE);
      // upsize (bilinear interpolate) vector masks to fullframe size
      upsizer->SimpleResizeDo_uint8(MaskFullYB, nWidthP, nHeightP, nPitchY, smallMaskB, nBlkXP, nBlkXP);
      if (!isGrey)
        upsizerUV->SimpleResizeDo_uint8(MaskFullUVB, nWidthPUV, nHeightPUV, nPitchUV, smallMaskB, nBlkXP, nBlkXP);
      PROFILE_STOP(MOTION_PROFILE_RESIZE);
    }
    if (mode == 4 || mode == 5 || mode == 7 || mode == 8)
    {
      // make final (both directions) occlusion mask
      MultMasks(smallMaskF, smallMaskB, smallMaskO, nBlkXP, nBlkYP);
      //InflateMask(smallMaskO, nBlkXP, nBlkYP);
      // upsize small mask to full frame size
      upsizer->SimpleResizeDo_uint8(MaskOccY, nWidthP, nHeightP, nPitchY, smallMaskO, nBlkXP, nBlkXP);
      if (!isGrey)
        upsizerUV->SimpleResizeDo_uint8(MaskOccUV, nWidthPUV, nHeightPUV, nPitchUV, smallMaskO, nBlkXP, nBlkXP);
    }

    // pointers
    BYTE * pMaskFullYB = MaskFullYB;
    BYTE * pMaskFullYF = MaskFullYF;
    BYTE * pMaskFullUVB = MaskFullUVB;
    BYTE * pMaskFullUVF = MaskFullUVF;
    BYTE * pMaskOccY = MaskOccY;
    BYTE * pMaskOccUV = MaskOccUV;

    pSrc[0] += nSuperHPad*pixelsize_super + nSrcPitches[0] * nSuperVPad; // add offset source in super
    if (!isGrey) {
      pSrc[1] += (nSuperHPad >> nLogxRatioUVs[1])*pixelsize_super + nSrcPitches[1] * (nSuperVPad >> nLogyRatioUVs[1]);
      pSrc[2] += (nSuperHPad >> nLogxRatioUVs[1])*pixelsize_super + nSrcPitches[2] * (nSuperVPad >> nLogyRatioUVs[1]);
    }
    pRef[0] += nSuperHPad*pixelsize_super + nRefPitches[0] * nSuperVPad;
    if (!isGrey) {
      pRef[1] += (nSuperHPad >> nLogxRatioUVs[1])*pixelsize_super + nRefPitches[1] * (nSuperVPad >> nLogyRatioUVs[1]);
      pRef[2] += (nSuperHPad >> nLogxRatioUVs[1])*pixelsize_super + nRefPitches[2] * (nSuperVPad >> nLogyRatioUVs[1]);
    }

    // -----------------------------------------------------------------------------
    const int nBlkSizeX_UV = nBlkSizeX >> nLogxRatioUVs[1];
    const int nBlkSizeY_UV = nBlkSizeY >> nLogyRatioUVs[1];
    
    if (nOverlapX == 0 && nOverlapY == 0)
    {
      _cpNeedProcessPlanes[0] = needProcessPlanes[0];
      _cpNeedProcessPlanes[1] = needProcessPlanes[1];
      _cpNeedProcessPlanes[2] = needProcessPlanes[2];
      _cpTime256 = time256;
      _cpMode = mode;
      for (int p = 0; p < 3; ++p)
      {
        _cpPDst[p] = pDst[p];
        _cpPRef[p] = pRef[p];
        _cpPSrc[p] = pSrc[p];
        _cpNDstPitches[p] = nDstPitches[p];
        _cpNRefPitches[p] = nRefPitches[p];
        _cpNSrcPitches[p] = nSrcPitches[p];
        _cpPPlanesB[p] = pPlanesB[p];
        _cpPPlanesF[p] = pPlanesF[p];
      }
      _cpPMaskFullYB = pMaskFullYB;
      _cpPMaskFullYF = pMaskFullYF;
      _cpPMaskFullUVB = pMaskFullUVB;
      _cpPMaskFullUVF = pMaskFullUVF;
      _cpPMaskOccY = pMaskOccY;
      _cpPMaskOccUV = pMaskOccUV;

      Slicer slicer(_mt_flag);
      slicer.start(nBlkYE, *this, &MVBlockFps::compensate_normal_slice, 2);
      slicer.wait();

      // blend rest bottom with time weight
      const int restBottomY = nHeightE - nBlkSizeY * nBlkYE;
      const int restBottomUV = nHeightEUV - nBlkSizeY_UV * nBlkYE;
      if (restBottomY > 0)
      {
        for (int p = 0; p < 3; p++)
        {
          if (needProcessPlanes[p]) {
            const int rowOffset = (p == 0) ? nBlkSizeY * nBlkYE : nBlkSizeY_UV * nBlkYE;
            const int bottomOffset = (int64_t)rowOffset * nDstPitches[p];
            const int bottomSrcOffset = (int64_t)rowOffset * nSrcPitches[p];
            const int bottomRefOffset = (int64_t)rowOffset * nRefPitches[p];
            const int bottomHeight = (p == 0) ? restBottomY : restBottomUV;
            const int planeWidth = (p == 0) ? nWidthE : nWidthEUV;

            if (pixelsize_super == 1)
              Blend<uint8_t>(pDst[p] + bottomOffset, pSrc[p] + bottomSrcOffset, pRef[p] + bottomRefOffset,
                bottomHeight, planeWidth,
                nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
            else if (pixelsize_super == 2)
              Blend<uint16_t>(pDst[p] + bottomOffset, pSrc[p] + bottomSrcOffset, pRef[p] + bottomRefOffset,
                bottomHeight, planeWidth,
                nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
            else if (pixelsize_super == 4)
              Blend<float>(pDst[p] + bottomOffset, pSrc[p] + bottomSrcOffset, pRef[p] + bottomRefOffset,
                bottomHeight, planeWidth,
                nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          }
        }
      }
    } // overlapx,y == 0
    else // overlap
    {
      const int nWidth_B_UV = nWidth_B >> nLogxRatioUVs[1];
      const int nHeight_B_UV = nHeight_B >> nLogyRatioUVs[1];

      for (int p = 0; p < 3; p++)
      {
        if (needProcessPlanes[p]) {
          if (pixelsize_super == 1)
            Blend<uint8_t>(pDst[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              pSrc[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              pRef[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              p == 0 ? nHeight_B : nHeight_B_UV,
              p == 0 ? nWidthE - nWidth_B : nWidthEUV - nWidth_B_UV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          else if (pixelsize_super == 2)
            Blend<uint16_t>(pDst[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              pSrc[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              pRef[p] + pixelsize_super *(p == 0 ? nWidth_B : nWidth_B_UV),
              p == 0 ? nHeight_B : nHeight_B_UV,
              p == 0 ? nWidthE - nWidth_B : nWidthEUV - nWidth_B_UV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          else if (pixelsize_super == 4)
            Blend<float>(pDst[p] + pixelsize_super * (p == 0 ? nWidth_B : nWidth_B_UV),
              pSrc[p] + pixelsize_super * (p == 0 ? nWidth_B : nWidth_B_UV),
              pRef[p] + pixelsize_super * (p == 0 ? nWidth_B : nWidth_B_UV),
              p == 0 ? nHeight_B : nHeight_B_UV,
              p == 0 ? nWidthE - nWidth_B : nWidthEUV - nWidth_B_UV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
        }
      }

      for (int p = 0; p < 3; p++)
      {
        if (needProcessPlanes[p]) {
          if (pixelsize_super == 1)
            Blend<uint8_t>(pDst[p] + nDstPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pSrc[p] + nSrcPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pRef[p] + nRefPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              p == 0 ? nHeightE - nHeight_B : nHeightEUV - nHeight_B_UV,
              p == 0 ? nWidthE : nWidthEUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          else if (pixelsize_super == 2)
            Blend<uint16_t>(pDst[p] + nDstPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pSrc[p] + nSrcPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pRef[p] + nRefPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              p == 0 ? nHeightE - nHeight_B : nHeightEUV - nHeight_B_UV,
              p == 0 ? nWidthE : nWidthEUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          else if (pixelsize_super == 4)
            Blend<float>(pDst[p] + nDstPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pSrc[p] + nSrcPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              pRef[p] + nRefPitches[p] * (p == 0 ? nHeight_B : nHeight_B_UV),
              p == 0 ? nHeightE - nHeight_B : nHeightEUV - nHeight_B_UV,
              p == 0 ? nWidthE : nWidthEUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
        }
      }

      MemZoneSet(reinterpret_cast<unsigned char*>(DstShort), 0, nWidth_B * DestBufElementSize, nHeight_B, 0, 0, dstShortPitch * DestBufElementSize);
      if (!isGrey) {
        if (nSuperModeYUV & UPLANE) MemZoneSet(reinterpret_cast<unsigned char*>(DstShortU), 0, nWidth_B_UV * DestBufElementSize, nHeight_B_UV, 0, 0, dstShortPitchUV * DestBufElementSize);
        if (nSuperModeYUV & VPLANE) MemZoneSet(reinterpret_cast<unsigned char*>(DstShortV), 0, nWidth_B_UV * DestBufElementSize, nHeight_B_UV, 0, 0, dstShortPitchUV * DestBufElementSize);
      }
      
      _cpNeedProcessPlanes[0] = needProcessPlanes[0];
      _cpNeedProcessPlanes[1] = needProcessPlanes[1];
      _cpNeedProcessPlanes[2] = needProcessPlanes[2];
      _cpTime256 = time256;
      _cpMode = mode;
      for (int p = 0; p < 3; ++p)
      {
        _cpPRef[p] = pRef[p];
        _cpPSrc[p] = pSrc[p];
        _cpNRefPitches[p] = nRefPitches[p];
        _cpNSrcPitches[p] = nSrcPitches[p];
        _cpPPlanesB[p] = pPlanesB[p];
        _cpPPlanesF[p] = pPlanesF[p];
      }
      _cpPMaskFullYB = pMaskFullYB;
      _cpPMaskFullYF = pMaskFullYF;
      _cpPMaskFullUVB = pMaskFullUVB;
      _cpPMaskFullUVF = pMaskFullUVF;
      _cpPMaskOccY = pMaskOccY;
      _cpPMaskOccUV = pMaskOccUV;

      if (nOverlapY > 0)
      {
        for (int i = 0; i < nBlkYE; ++i)
        {
          _boundary_cnt_arr[i] = 0;
        }
      }

      Slicer slicer(_mt_flag);
      slicer.start(nBlkYE, *this, &MVBlockFps::compensate_overlap_slice, 2);
      slicer.wait();

      if (pixelsize_super == 1) {
#if defined(_M_ARM64) || defined(__aarch64__)
        Short2Bytes_neon(pDstSave[0], nDstPitches[0], DstShort, dstShortPitch, nWidth_B, nHeight_B);
        if (!isGrey) {
          Short2Bytes_neon(pDstSave[1], nDstPitches[1], DstShortU, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
          Short2Bytes_neon(pDstSave[2], nDstPitches[2], DstShortV, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
        }
#else
        Short2Bytes_sse2(pDstSave[0], nDstPitches[0], DstShort, dstShortPitch, nWidth_B, nHeight_B);
        if (!isGrey) {
          Short2Bytes_sse2(pDstSave[1], nDstPitches[1], DstShortU, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
          Short2Bytes_sse2(pDstSave[2], nDstPitches[2], DstShortV, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
        }
#endif
      }
      else if (pixelsize_super == 2)
      {
        Short2Bytes_Int32toWord16((uint16_t *)(pDstSave[0]), nDstPitches[0], (int *)DstShort, dstShortPitch, nWidth_B, nHeight_B, bits_per_pixel_super);
        if (!isGrey) {
          Short2Bytes_Int32toWord16((uint16_t *)(pDstSave[1]), nDstPitches[1], (int *)DstShortU, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV, bits_per_pixel_super);
          Short2Bytes_Int32toWord16((uint16_t *)(pDstSave[2]), nDstPitches[2], (int *)DstShortV, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV, bits_per_pixel_super);
        }
      }
      else if (pixelsize_super == 4)
      {
        Short2Bytes_FloatInInt32ArrayToFloat((float *)(pDstSave[0]), nDstPitches[0], (float *)DstShort, dstShortPitch, nWidth_B, nHeight_B);
        if (!isGrey) {
          Short2Bytes_FloatInInt32ArrayToFloat((float *)(pDstSave[1]), nDstPitches[1], (float *)DstShortU, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
          Short2Bytes_FloatInInt32ArrayToFloat((float *)(pDstSave[2]), nDstPitches[2], (float *)DstShortV, dstShortPitchUV, nWidth_B_UV, nHeight_B_UV);
        }
      }
    }
    PROFILE_STOP(MOTION_PROFILE_COMPENSATION);

    if (edge_ext)
      crop_frame_into(dst, dstExt, nWidth, nHeight, isGrey ? 1 : 3, nLogxRatioUVs[1], nLogyRatioUVs[1], pixelsize_super, env);

    if (half_flag) {
      if (has_at_least_v8) env->copyFrameProps(dst, dstHalf);
      ClipFnc::narrow_to_half(dstHalf, dst, vi, cpuFlags);
      dst = dstHalf;
    }
    ClipFnc::copy_alpha_from(dst, child, time256 < 128 ? nleft : nright, vi, env); // alpha of the nearest frame
    return dst;
  }

  else // bad
  {
    PVideoFrame src = child->GetFrame(nleft, env); // it is easy to use child here - v2.0
    if (has_at_least_v8) env->copyFrameProps(src, dst); // frame property support (interface V8+)

    if (blend) //let's blend src with ref frames like ConvertFPS
    {
      PVideoFrame ref = child->GetFrame(nright, env);
      if (half_flag) { // the child frames widened, as the finest frames above
        src = ClipFnc::widen_half_frame(src, vi_work, env, cpuFlags);
        ref = ClipFnc::widen_half_frame(ref, vi_work, env, cpuFlags);
      }
      PROFILE_START(MOTION_PROFILE_FLOWINTER);
      int planes_y[4] = { PLANAR_Y, PLANAR_U, PLANAR_V, PLANAR_A };
      int planes_r[4] = { PLANAR_G, PLANAR_B, PLANAR_R, PLANAR_A };
      int *planes = (vi.IsYUV() || vi.IsYUVA()) ? planes_y : planes_r;
      planecount = ClipFnc::nbr_planes_processed(vi);
      for (int p = 0; p < planecount; ++p) {
        const int plane = planes[p];
        pSrc[p] = src->GetReadPtr(plane);
        nSrcPitches[p] = src->GetPitch(plane);

        pRef[p] = ref->GetReadPtr(plane);
        nRefPitches[p] = ref->GetPitch(plane);

        pDst[p] = dst->GetWritePtr(plane);
        nDstPitches[p] = dst->GetPitch(plane);
      }
      // blend with time weight

      for (int p = 0; p < 3; p++)
      {
        if (needProcessPlanes[p]) {
          if (pixelsize_super == 1) {
            Blend<uint8_t>(pDst[p], pSrc[p], pRef[p],
              p == 0 ? nHeight : nHeightUV,
              p == 0 ? nWidth : nWidthUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          }
          else if (pixelsize_super == 2) {
            Blend<uint16_t>(pDst[p], pSrc[p], pRef[p],
              p == 0 ? nHeight : nHeightUV,
              p == 0 ? nWidth : nWidthUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          }
          else if (pixelsize_super == 4) {
            Blend<float>(pDst[p], pSrc[p], pRef[p],
              p == 0 ? nHeight : nHeightUV,
              p == 0 ? nWidth : nWidthUV,
              nDstPitches[p], nSrcPitches[p], nRefPitches[p], time256, cpuFlags);
          }
        }
      }
      PROFILE_STOP(MOTION_PROFILE_FLOWINTER);

      if (half_flag) {
        if (has_at_least_v8) env->copyFrameProps(dst, dstHalf);
        ClipFnc::narrow_to_half(dstHalf, dst, vi, cpuFlags);
        dst = dstHalf;
      }
      ClipFnc::copy_alpha_from(dst, child, time256 < 128 ? nleft : nright, vi, env); // alpha of the nearest frame
      return dst;
    }
    else
    {
      return src; // like ChangeFPS
    }
  }

}
