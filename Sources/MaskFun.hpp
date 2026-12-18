// Create an overlay mask with the motion vectors
// Copyright(c)2006 A.G.Balakhnin aka Fizick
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

#include "CopyCode.h"
#include "MVClip.h"

#include	<algorithm>

#include <cmath>
#include "types.h"
#ifdef INTEL_INTRINSICS
#include <emmintrin.h>
#endif
#if defined(NEON_INTRINSICS) || defined(__ARM_NEON) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

MV_FORCEINLINE void ByteOccMask(uint8_t *occMask, int occlusion, double occnorm, double fGamma)
{
  if (fGamma == 1.0)
  {
    *occMask = std::max(
      int(*occMask),
      std::min(int(255 * occlusion*occnorm), 255)
    );
  }
  else
  {
    *occMask = std::max(
      int(*occMask),
      std::min(int(255 * pow(occlusion*occnorm, fGamma)), 255)
    );
  }
}

template <class OP>
void MakeVectorOcclusionMaskTimePlane(MVClip &mvClip, int nBlkX, int nBlkY, double dMaskNormFactor, int nPel, uint8_t * occMask, int occMaskPitch, const uint8_t *pt256, int t256_pitch, int blkSizeX, int blkSizeY)
{
  pt256 += t256_pitch * (blkSizeY / 2) + (blkSizeX / 2);

  MemZoneSet(occMask, 0, nBlkX, nBlkY, 0, 0, nBlkX);
#if defined(INTEL_INTRINSICS) && !defined(_M_X64)
  _mm_empty();
#endif
  double occnorm = 10 / dMaskNormFactor / nPel;
  int occlusion;

  for (int by = 0; by < nBlkY; by++)
  {
    for (int bx = 0; bx < nBlkX; bx++)
    {
      const int		time256 = OP::compute(pt256[bx * blkSizeX]);

      int i = bx + by * nBlkX; // current block
      const FakeBlockData &block = mvClip.GetBlock(0, i);
      int vx = block.GetMV().x;
      int vy = block.GetMV().y;
      if (bx < nBlkX - 1) // right neighbor
      {
        int i1 = i + 1;
        const FakeBlockData &block1 = mvClip.GetBlock(0, i1);
        int vx1 = block1.GetMV().x;
        //int vy1 = block1.GetMV().y;
        if (vx1 < vx) {
          occlusion = vx - vx1;
          const int		time4096X = time256 * 16 / blkSizeX;
          for (int bxi = bx + vx1 * time4096X / 4096; bxi <= bx + vx * time4096X / 4096 + 1 && bxi >= 0 && bxi < nBlkX; bxi++)
            ByteOccMask(&occMask[bxi + by * occMaskPitch], occlusion, occnorm, 1.0);
        }
      }
      if (by < nBlkY - 1) // bottom neighbor
      {
        int i1 = i + nBlkX;
        const FakeBlockData &block1 = mvClip.GetBlock(0, i1);
        //int vx1 = block1.GetMV().x;
        int vy1 = block1.GetMV().y;
        if (vy1 < vy) {
          occlusion = vy - vy1;
          const int		time4096Y = time256 * 16 / blkSizeY;
          for (int byi = by + vy1 * time4096Y / 4096; byi <= by + vy * time4096Y / 4096 + 1 && byi >= 0 && byi < nBlkY; byi++)
            ByteOccMask(&occMask[bx + byi * occMaskPitch], occlusion, occnorm, 1.0);
        }
      }
    }

    pt256 += t256_pitch * blkSizeY;
  }
}

// FIND MEDIAN OF 3 ELEMENTS
//
MV_FORCEINLINE int Median3(int a, int b, int c)
{
  // b a c || c a b
  if (((b <= a) && (a <= c)) || ((c <= a) && (a <= b))) return a;

  // a b c || c b a
  else if (((a <= b) && (b <= c)) || ((c <= b) && (b <= a))) return b;

  // b c a || a c b
  else return c;

}

template<typename T>
MV_FORCEINLINE T Median3r(T a, T b, T c)
{
  // reduced median - if it is known that a <= c: branchless clamp
  return std::min(std::max(b, a), c);
}

// The flow blends of 8-16 bit pixels are computed in float, the formulas of the float pixels with this order of the
// operations (the same in MaskFun_avx2.cpp, no fused multiply-add), the masks (8 bit at every bit depth) as m / 255,
// the time as t / 256, then rounded once, half up: (int)(v + 0.5f).
// No fused multiply-add on any platform: the files instantiating these kernels are compiled with
// -ffp-contract=off (MaskFun_flow.cpp, MaskFun_neon.cpp; CMake) or switch contraction off with a pragma
// (MaskFun_avx2.cpp, MaskFun_avx512b.cpp: x86, where Clang obeys it). MSVC does not contract (/fp:precise).
// So the C, the x86 SIMD and the NEON kernels give the same results on x86 and aarch64.
// Up to 2.7.49 integer with (... + 255) >> 8 for the scale-255 mask weights: 10-16 bit was scaled by 255/256.
// An exact integer version (rounded divisions by 65280, 65025 and 510) was measured in 2.7.50: FlowInter rounded
// twice there (8-9 % of the pixels 1 off), float rounds once and is as fast or faster in AVX2.

template <typename pixel_t, int NPELL2>
static void FlowInter_NPel(
  uint8_t * pdst8, int dst_pitch, const uint8_t *prefB8, const uint8_t *prefF8, int ref_pitch,
  short *VXFullB, short *VXFullF, short *VYFullB, short *VYFullF, uint8_t *MaskB, uint8_t *MaskF,
  int VPitch, int width, int height, int time256)
{
  dst_pitch /= sizeof(pixel_t);
  ref_pitch /= sizeof(pixel_t);
  pixel_t *pdst = reinterpret_cast<pixel_t *>(pdst8);
  const pixel_t *prefB = reinterpret_cast<const pixel_t *>(prefB8);
  const pixel_t *prefF = reinterpret_cast<const pixel_t *>(prefF8);

  const float time256_f = time256 / 256.0f;

  for (int h = 0; h < height; h++)
  {
    for (int w = 0; w < width; w++)
    {
      int vxF = (VXFullF[w] * time256) >> 8; // 2.5.11.22
      int vyF = (VYFullF[w] * time256) >> 8; // 2.5.11.22
      pixel_t dstF = prefF[vyF*ref_pitch + vxF + (w << NPELL2)];
      pixel_t dstF0 = prefF[(w << NPELL2)]; // zero

      int vxB = (VXFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
      int vyB = (VYFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
      pixel_t dstB = prefB[vyB*ref_pitch + vxB + (w << NPELL2)];
      pixel_t dstB0 = prefB[(w << NPELL2)]; // zero

      if constexpr (sizeof(pixel_t) == 4) {
        constexpr float maskScale = 1.0f / 255.0f;
        const float MaskF_f = MaskF[w] * maskScale;
        const float MaskB_f = MaskB[w] * maskScale;
        pdst[w] =
          (dstF*(1.0f - MaskF_f) + MaskF_f * (dstB*(1.0f - MaskB_f) + MaskB_f * dstF0))*(1.0f - time256_f) +
          (dstB*(1.0f - MaskB_f) + MaskB_f * (dstF*(1.0f - MaskF_f) + MaskF_f * dstB0))*        time256_f;
      }
      else {
        // float inside, the operations in this order (the same in the SIMD code), rounded half up
        const float mF = MaskF[w] * (1.0f / 255.0f), mB = MaskB[w] * (1.0f / 255.0f);
        const float a = 1.0f - mF, c = 1.0f - mB, it = 1.0f - time256_f;
        const float fF = dstF, fB = dstB;
        const float x1 = fB * c + mB * (float)dstF0;
        const float x2 = fF * a + mF * (float)dstB0;
        const float sF = fF * a + mF * x1;
        const float sB = fB * c + mB * x2;
        pdst[w] = (pixel_t)(int)(sF * it + sB * time256_f + 0.5f);
      }
    }
    pdst += dst_pitch;
    prefB += ref_pitch << NPELL2;
    prefF += ref_pitch << NPELL2;
    VXFullB += VPitch;
    VYFullB += VPitch;
    VXFullF += VPitch;
    VYFullF += VPitch;
    MaskB += VPitch;
    MaskF += VPitch;
  }
}

// NPELL2 = Log2(NPEL) (shift needed)
template <typename pixel_t, int NPELL2>
static void FlowInterExtra_NPel(
  uint8_t * pdst8, int dst_pitch, const uint8_t *prefB8, const uint8_t *prefF8, int ref_pitch,
  short *VXFullB, short *VXFullF, short *VYFullB, short *VYFullF, uint8_t *MaskB, uint8_t *MaskF,
  int VPitch, int width, int height, int time256,
  short *VXFullBB, short *VXFullFF, short *VYFullBB, short *VYFullFF)
{
  dst_pitch /= sizeof(pixel_t);
  ref_pitch /= sizeof(pixel_t);
  pixel_t *pdst = reinterpret_cast<pixel_t *>(pdst8);
  const pixel_t *prefB = reinterpret_cast<const pixel_t *>(prefB8);
  const pixel_t *prefF = reinterpret_cast<const pixel_t *>(prefF8);

  const float time256_f = time256 / 256.0f;

#if defined(NEON_INTRINSICS) || defined(__ARM_NEON) || defined(_M_ARM64)
  if constexpr (sizeof(pixel_t) == 1) {
    const int tF = time256;
    const int tB = 256 - time256;
    const uint8x8_t v_255_u8 = vdup_n_u8(255);
    const uint16x8_t v_255_u16 = vdupq_n_u16(255);

    for (int h = 0; h < height; h++) {
      int w = 0;
      for (; w + 8 <= width; w += 8) {
        uint8_t dstF_arr[8], dstFF_arr[8], dstB_arr[8], dstBB_arr[8];
        for (int i = 0; i < 8; ++i) {
          int wi = w + i;
          int vxF = (VXFullF[wi] * tF) >> 8;
          int vyF = (VYFullF[wi] * tF) >> 8;
          dstF_arr[i] = prefF[vyF * ref_pitch + vxF + (wi << NPELL2)];

          int vxFF = (VXFullFF[wi] * tF) >> 8;
          int vyFF = (VYFullFF[wi] * tF) >> 8;
          dstFF_arr[i] = prefF[vyFF * ref_pitch + vxFF + (wi << NPELL2)];

          int vxB = (VXFullB[wi] * tB) >> 8;
          int vyB = (VYFullB[wi] * tB) >> 8;
          dstB_arr[i] = prefB[vyB * ref_pitch + vxB + (wi << NPELL2)];

          int vxBB = (VXFullBB[wi] * tB) >> 8;
          int vyBB = (VYFullBB[wi] * tB) >> 8;
          dstBB_arr[i] = prefB[vyBB * ref_pitch + vxBB + (wi << NPELL2)];
        }

        uint8x8_t v_dstF  = vld1_u8(dstF_arr);
        uint8x8_t v_dstFF = vld1_u8(dstFF_arr);
        uint8x8_t v_dstB  = vld1_u8(dstB_arr);
        uint8x8_t v_dstBB = vld1_u8(dstBB_arr);
        uint8x8_t v_maskB = vld1_u8(&MaskB[w]);
        uint8x8_t v_maskF = vld1_u8(&MaskF[w]);

        uint8x8_t v_minfb = vmin_u8(v_dstF, v_dstB);
        uint8x8_t v_maxfb = vmax_u8(v_dstF, v_dstB);
        uint8x8_t v_medBB = vmin_u8(vmax_u8(v_dstBB, v_minfb), v_maxfb);
        uint8x8_t v_medFF = vmin_u8(vmax_u8(v_dstFF, v_minfb), v_maxfb);

        uint8x8_t v_invMaskF = vsub_u8(v_255_u8, v_maskF);
        uint8x8_t v_invMaskB = vsub_u8(v_255_u8, v_maskB);

        uint16x8_t v_prodF = vmlal_u8(vmull_u8(v_medBB, v_maskF), v_dstF, v_invMaskF);
        uint8x8_t v_partF  = vshrn_n_u16(vaddq_u16(v_prodF, v_255_u16), 8);

        uint16x8_t v_prodB = vmlal_u8(vmull_u8(v_medFF, v_maskB), v_dstB, v_invMaskB);
        uint8x8_t v_partB  = vshrn_n_u16(vaddq_u16(v_prodB, v_255_u16), 8);

        uint16x8_t v_final = vaddq_u16(vmulq_n_u16(vmovl_u8(v_partF), tB), vmulq_n_u16(vmovl_u8(v_partB), tF));
        uint8x8_t v_dst    = vshrn_n_u16(v_final, 8);

        vst1_u8(&pdst[w], v_dst);
      }

      for (; w < width; w++) {
        int vxF = (VXFullF[w] * tF) >> 8;
        int vyF = (VYFullF[w] * tF) >> 8;
        uint8_t dstF = prefF[vyF * ref_pitch + vxF + (w << NPELL2)];
        int vxFF = (VXFullFF[w] * tF) >> 8;
        int vyFF = (VYFullFF[w] * tF) >> 8;
        uint8_t dstFF = prefF[vyFF * ref_pitch + vxFF + (w << NPELL2)];
        int vxB = (VXFullB[w] * tB) >> 8;
        int vyB = (VYFullB[w] * tB) >> 8;
        uint8_t dstB = prefB[vyB * ref_pitch + vxB + (w << NPELL2)];
        int vxBB = (VXFullBB[w] * tB) >> 8;
        int vyBB = (VYFullBB[w] * tB) >> 8;
        uint8_t dstBB = prefB[vyBB * ref_pitch + vxBB + (w << NPELL2)];
        uint8_t minfb = std::min(dstF, dstB);
        uint8_t maxfb = std::max(dstF, dstB);
        uint8_t medBB = std::min(std::max(dstBB, minfb), maxfb);
        uint8_t medFF = std::min(std::max(dstFF, minfb), maxfb);

        pdst[w] = (
          ((medBB * MaskF[w] + dstF * (255 - MaskF[w]) + 255) >> 8) * tB +
          ((medFF * MaskB[w] + dstB * (255 - MaskB[w]) + 255) >> 8) * tF
        ) >> 8;
      }

      pdst += dst_pitch;
      prefB += ref_pitch << NPELL2;
      prefF += ref_pitch << NPELL2;
      VXFullB += VPitch; VYFullB += VPitch;
      VXFullF += VPitch; VYFullF += VPitch;
      MaskB += VPitch; MaskF += VPitch;
      VXFullBB += VPitch; VYFullBB += VPitch;
      VXFullFF += VPitch; VYFullFF += VPitch;
    }
    return;
  }
#endif

  for (int h = 0; h < height; h++)
  {
    for (int w = 0; w < width; w++)
    {
      int vxF = (VXFullF[w] * time256) >> 8; // 2.5.11.22
      int vyF = (VYFullF[w] * time256) >> 8; // 2.5.11.22
      int adrF = vyF * ref_pitch + vxF + (w << NPELL2);
      pixel_t dstF = prefF[adrF];
      int vxFF = (VXFullFF[w] * time256) >> 8; // is it correct time?
      int vyFF = (VYFullFF[w] * time256) >> 8;  // 2.5.11.22
      int adrFF = vyFF * ref_pitch + vxFF + (w << NPELL2);
      pixel_t dstFF = prefF[adrFF];
      int vxB = (VXFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
      int vyB = (VYFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
      int adrB = vyB * ref_pitch + vxB + (w << NPELL2);
      pixel_t dstB = prefB[adrB];
      int vxBB = (VXFullBB[w] * (256 - time256)) >> 8;
      int vyBB = (VYFullBB[w] * (256 - time256)) >> 8;
      int adrBB = vyBB * ref_pitch + vxBB + (w << NPELL2);
      pixel_t dstBB = prefB[adrBB];
      pixel_t minfb;
      pixel_t maxfb;
      if (dstF > dstB) {
        minfb = dstB;
        maxfb = dstF;
      }
      else {
        maxfb = dstB;
        minfb = dstF;
      }

      if constexpr (sizeof(pixel_t) == 4) {
        constexpr float maskScale = 1.0f / 255.0f;
        const float MaskF_f = MaskF[w] * maskScale;
        const float MaskB_f = MaskB[w] * maskScale;
        pdst[w] =
          (Median3r(minfb, dstBB, maxfb)*MaskF_f + dstF * (1.0f - MaskF_f))*(1.0f - time256_f) +
          (Median3r(minfb, dstFF, maxfb)*MaskB_f + dstB * (1.0f - MaskB_f))*        time256_f
          ;
      }
      else {
        const float mF = MaskF[w] * (1.0f / 255.0f), mB = MaskB[w] * (1.0f / 255.0f);
        const float sF = (float)Median3r(minfb, dstBB, maxfb) * mF + (float)dstF * (1.0f - mF);
        const float sB = (float)Median3r(minfb, dstFF, maxfb) * mB + (float)dstB * (1.0f - mB);
        pdst[w] = (pixel_t)(int)(sF * (1.0f - time256_f) + sB * time256_f + 0.5f);
      }
    }
    pdst += dst_pitch;
    prefB += ref_pitch << NPELL2;
    prefF += ref_pitch << NPELL2;
    VXFullB += VPitch;
    VYFullB += VPitch;
    VXFullF += VPitch;
    VYFullF += VPitch;
    MaskB += VPitch;
    MaskF += VPitch;
    VXFullBB += VPitch;
    VYFullBB += VPitch;
    VXFullFF += VPitch;
    VYFullFF += VPitch;
  }
}

// todo SSE2
template <typename pixel_t, int NPELL2>
static void FlowInterSimple_NPel(
  uint8_t * pdst8, int dst_pitch, const uint8_t *prefB8, const uint8_t *prefF8, int ref_pitch,
  short *VXFullB, short *VXFullF, short *VYFullB, short *VYFullF, uint8_t *MaskB, uint8_t *MaskF,
  int VPitch, int width, int height, int time256 /* T256P &t256_provider*/)
{
  dst_pitch /= sizeof(pixel_t);
  ref_pitch /= sizeof(pixel_t);
  pixel_t *pdst = reinterpret_cast<pixel_t *>(pdst8);
  const pixel_t *prefB = reinterpret_cast<const pixel_t *>(prefB8);
  const pixel_t *prefF = reinterpret_cast<const pixel_t *>(prefF8);

  const float time256_f = time256 / 256.0f;

  if (time256 == 128) // special case double fps - fastest
  {
    for (int h = 0; h < height; h++)
    {
      for (int w = 0; w < width; w += 1)
      {
        int vxF = (VXFullF[w]) >> 1; // 2.5.11.22
        int vyF = (VYFullF[w]) >> 1; // 2.5.11.22
        int adrF = vyF * ref_pitch + vxF + (w << NPELL2);
        pixel_t dstF = prefF[adrF];

        int vxB = (VXFullB[w]) >> 1; // 2.5.11.22
        int vyB = (VYFullB[w]) >> 1; // 2.5.11.22
        int adrB = vyB * ref_pitch + vxB + (w << NPELL2);
        pixel_t dstB = prefB[adrB];

        if constexpr (sizeof(pixel_t) == 4)
        {
          constexpr float maskScale = 1.0f / 255.0f;
          const float MaskF_f = MaskF[w] * maskScale;
          const float MaskB_f = MaskB[w] * maskScale;

          pdst[w] = (((dstF + dstB)) + (dstB - dstF)*(MaskF_f - MaskB_f)) * 0.5f;
        }
        else {
          const float mF = MaskF[w] * (1.0f / 255.0f), mB = MaskB[w] * (1.0f / 255.0f);
          const float fF = dstF, fB = dstB;
          pdst[w] = (pixel_t)(int)(((fF + fB) + (fB - fF) * (mF - mB)) * 0.5f + 0.5f);
        }
      }
      pdst += dst_pitch;
      prefB += ref_pitch << NPELL2;
      prefF += ref_pitch << NPELL2;
      VXFullB += VPitch;
      VYFullB += VPitch;
      VXFullF += VPitch;
      VYFullF += VPitch;
      MaskB += VPitch;
      MaskF += VPitch;
    }
  }

  else // general case
  {
    for (int h = 0; h < height; h++)
    {
      for (int w = 0; w < width; w += 1)
      {
        int vxF = (VXFullF[w] * time256) >> 8; // 2.5.11.22
        int vyF = (VYFullF[w] * time256) >> 8; // 2.5.11.22
        int adrF = vyF * ref_pitch + vxF + (w << NPELL2);
        pixel_t dstF = prefF[adrF];
        int vxB = (VXFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
        int vyB = (VYFullB[w] * (256 - time256)) >> 8; // 2.5.11.22
        int adrB = vyB * ref_pitch + vxB + (w << NPELL2);
        pixel_t dstB = prefB[adrB];

        if constexpr(sizeof(pixel_t) == 4)
        {
          constexpr float maskScale = 1.0f / 255.0f;
          const float MaskF_f = MaskF[w] * maskScale;
          const float MaskB_f = MaskB[w] * maskScale;

          pdst[w] =
            (dstF*(1.0f - MaskF_f) + dstB * MaskF_f)*(1.0f - time256_f) +
            (dstB*(1.0f - MaskB_f) + dstF * MaskB_f)*        time256_f;
        }
        else {
          const float mF = MaskF[w] * (1.0f / 255.0f), mB = MaskB[w] * (1.0f / 255.0f);
          const float fF = dstF, fB = dstB;
          const float p1 = fF * (1.0f - mF) + fB * mF;
          const float p2 = fB * (1.0f - mB) + fF * mB;
          pdst[w] = (pixel_t)(int)(p1 * (1.0f - time256_f) + p2 * time256_f + 0.5f);
        }
      }
      pdst += dst_pitch;
      prefB += ref_pitch << NPELL2;
      prefF += ref_pitch << NPELL2;
      VXFullB += VPitch;
      VYFullB += VPitch;
      VXFullF += VPitch;
      VYFullF += VPitch;
      MaskB += VPitch;
      MaskF += VPitch;
    }
  }
}

// MFlowBlur, one pixel (prow: the reference row, x: the pixel column): the average of the centre and the samples
// along the forward and backward vector, scaled by blur256 / 256. The C kernel (MVFlowBlur::FlowBlur), the row tails
// of the SIMD kernels and their fallback for huge vectors (MaskFun_avx2.cpp, MaskFun_avx512b.cpp).
template<typename pixel_t, int nLOGPEL>
static MV_FORCEINLINE pixel_t FlowBlurPixel(const pixel_t *prow, int ref_pitch, int x,
  int vxFull_F, int vyFull_F, int vxFull_B, int vyFull_B, int blur256, int prec)
{
  // type for sum of pixel_t pixels
  typedef typename std::conditional < sizeof(pixel_t) == 4, float, int>::type accum_t;
  const pixel_t *p = prow + (x << nLOGPEL);
  accum_t bluredsum = p[0];
  int nSamples = 1;
  // one side: m samples at the steps v * blur256 / m (8 bit fraction), m from the larger component
  auto side = [&](int rel_x, int rel_y) {
    int vx0 = rel_x * blur256;
    int vy0 = rel_y * blur256;
    const int m = (std::max(abs(vx0), abs(vy0)) / prec) >> 8;
    if (m > 0)
    {
      vx0 /= m;
      vy0 /= m;
      int vx = vx0;
      int vy = vy0;
      for (int i = 0; i < m; i++)
      {
        bluredsum += p[(vy >> 8) * ref_pitch + (vx >> 8)];
        vx += vx0;
        vy += vy0;
      }
      nSamples += m;
    }
  };
  side(vxFull_F, vyFull_F); // forward
  side(vxFull_B, vyFull_B); // backward
  // average of the centre and the mF + mB path samples; integer: rounded (+ half divisor), float: exact
  // (16 bit sum: <= 65535 * (mF + mB + 1), the samples are limited to the frame: fits int)
  if constexpr (sizeof(pixel_t) == 4)
    return bluredsum / nSamples;
  else
    return (pixel_t)((bluredsum + nSamples / 2) / nSamples);
}
