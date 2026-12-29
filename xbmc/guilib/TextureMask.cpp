/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TextureMask.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace
{
constexpr uint32_t WHITE = 0xffffffff;
} // unnamed namespace

namespace KODI::GUILIB::TEXTUREMASK
{

CRect FindPlainArea(const uint32_t* pixels,
                    unsigned int stride,
                    unsigned int width,
                    unsigned int height)
{
  if (width == 0 || height == 0)
    return {};

  // width of the edge that is not plain; about half of the mask has to be plain each way
  const unsigned int maxInset = (std::min(width, height) - 1) / 4;
  unsigned int inset = 0;

  // start with the row in the middle: a picture that is no mask is out within this row
  for (unsigned int i = 0; i < height; ++i)
  {
    const unsigned int y = (i + height / 2) % height;
    const uint32_t* row = pixels + static_cast<size_t>(y) * stride;
    const unsigned int distanceY = std::min(y, height - 1 - y);
    for (unsigned int x = 0; x < width; ++x)
    {
      if (row[x] == WHITE)
        continue;

      inset = std::max(inset, std::min({x, width - 1 - x, distanceY}) + 1);
      if (inset + 1 > maxInset)
        return {};
    }
  }

  // linear filtering reads one pixel further
  ++inset;
  if (inset > maxInset)
    return {};

  return CRect(static_cast<float>(inset), static_cast<float>(inset),
               static_cast<float>(width - inset), static_cast<float>(height - inset));
}

std::optional<SplitQuad> Split(float width,
                               float height,
                               const CRect& mask,
                               const CRect& plainArea)
{
  // mirrored masks are not worth the trouble
  if (width <= 0.0f || height <= 0.0f || mask.x2 <= mask.x1 || mask.y2 <= mask.y1 ||
      plainArea.IsEmpty())
    return {};

  const float scaleX = width / mask.Width();
  const float scaleY = height / mask.Height();
  const float x1 = std::clamp(std::ceil((plainArea.x1 - mask.x1) * scaleX), 0.0f, width);
  const float x2 = std::clamp(std::floor((plainArea.x2 - mask.x1) * scaleX), 0.0f, width);
  const float y1 = std::clamp(std::ceil((plainArea.y1 - mask.y1) * scaleY), 0.0f, height);
  const float y2 = std::clamp(std::floor((plainArea.y2 - mask.y1) * scaleY), 0.0f, height);
  if (x2 <= x1 || y2 <= y1)
    return {};

  SplitQuad quad;
  quad.masked = {CRect(0.0f, 0.0f, width, y1), CRect(0.0f, y1, x1, y2), CRect(x2, y1, width, y2),
                 CRect(0.0f, y2, width, height)};
  quad.plain = CRect(x1, y1, x2, y2);
  return quad;
}

CRect GetVisiblePart(const CRect& vertex,
                     const CRect& box,
                     const CPoint& scale,
                     const CPoint& offset)
{
  const float scaleX = scale.x / vertex.Width();
  const float scaleY = scale.y / vertex.Height();
  return CRect((box.x1 - vertex.x1) * scaleX + offset.x, (box.y1 - vertex.y1) * scaleY + offset.y,
               (box.x2 - vertex.x1) * scaleX + offset.x, (box.y2 - vertex.y1) * scaleY + offset.y);
}

CRect GetCoordsInPart(const CRect& coords, const CRect& part)
{
  return CRect((coords.x1 - part.x1) / part.Width(), (coords.y1 - part.y1) / part.Height(),
               (coords.x2 - part.x1) / part.Width(), (coords.y2 - part.y1) / part.Height());
}

bool IsSamePart(const CRect& a, const CRect& b, int width, int height)
{
  if (width <= 0 || height <= 0)
    return false;

  const float maxX = std::abs(b.Width()) / width / 4;
  const float maxY = std::abs(b.Height()) / height / 4;
  return std::abs(a.x1 - b.x1) <= maxX && std::abs(a.x2 - b.x2) <= maxX &&
         std::abs(a.y1 - b.y1) <= maxY && std::abs(a.y2 - b.y2) <= maxY;
}

} // namespace KODI::GUILIB::TEXTUREMASK
