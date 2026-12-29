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
 * \brief Helpers to draw pictures with a diffuse texture faster
 *
 * A mask for rounded corners is plain white except near its edges, and a picture multiplied with
 * plain white stays as it is: only the edges need the mask. A shade over a whole background
 * changes every pixel, but it can be drawn into a copy once.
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

/*!
 * \brief Get the coordinates of the part of a texture that a box shows
 * \param vertex where the whole texture is drawn
 * \param box the part of it that can be seen
 * \param scale coordinates of the bottom right corner of the texture
 * \param offset added to the result
 */
CRect GetVisiblePart(const CRect& vertex,
                     const CRect& box,
                     const CPoint& scale,
                     const CPoint& offset);

/*!
 * \brief Turn coordinates in a texture into those in a copy of a part of it
 * \param coords coordinates in the texture
 * \param part the part that was copied, in the same coordinates
 */
CRect GetCoordsInPart(const CRect& coords, const CRect& part);

/*!
 * \brief Check if two parts of a texture look the same on the screen
 *
 * Coordinates that are calculated from another position differ a little by rounding.
 * \param width width in pixels on the screen
 * \param height height in pixels on the screen
 * \return true if no edge is more than a quarter of a pixel away
 */
bool IsSamePart(const CRect& a, const CRect& b, int width, int height);

} // namespace KODI::GUILIB::TEXTUREMASK
