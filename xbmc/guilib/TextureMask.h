/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <array>
#include <cstdint>
#include <optional>

/*!
 * \brief Helpers for diffuse textures that only change the edges of a picture
 *
 * The usual case is a mask for rounded corners: it is plain white except near its edges, and a
 * picture multiplied with plain white stays as it is.
 */
namespace KODI::GUILIB::TEXTUREMASK
{

/*!
 * \brief Find the plain white inside of a mask
 * \param pixels 32 bit pixels with alpha
 * \param stride pixels from one row to the next
 * \return the area in pixels in which the mask can be left out, also with linear filtering, or an
 *         empty one if it is too small to be worth it
 */
CRect FindPlainArea(const uint32_t* pixels,
                    unsigned int stride,
                    unsigned int width,
                    unsigned int height);

struct SplitQuad
{
  //! What needs the mask: above, left, right and below. Unused ones are empty.
  std::array<CRect, 4> masked;
  CRect plain;
};

/*!
 * \brief Split a picture into the edges that need the mask and the inside that doesn't
 *
 * The parts are cut at whole pixels, so that they meet without a gap or an overlap.
 * \param width width of the picture on the screen
 * \param height height of the picture on the screen
 * \param mask the part of the mask that lies over the picture
 * \param plainArea the plain area of the mask, in the same coordinates as mask
 * \return the parts, relative to the top left corner of the picture, or nothing if there is no
 *         plain part
 */
std::optional<SplitQuad> Split(float width,
                               float height,
                               const CRect& mask,
                               const CRect& plainArea);

} // namespace KODI::GUILIB::TEXTUREMASK
