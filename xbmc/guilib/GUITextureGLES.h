/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUITexture.h"
#include "utils/ColorUtils.h"

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

#include "system_gl.h"

struct PackedVertex
{
  float x, y, z;
  float u1, v1;
  float u2, v2;
};
typedef std::vector<PackedVertex> PackedVertices;

class CRenderSystemGLES;

class CGUITextureGLES : public CGUITexture
{
public:
  static void Register();
  static CGUITexture* CreateTexture(
      float posX, float posY, float width, float height, const CTextureInfo& texture);

  static void DrawQuad(const CRect& coords,
                       KODI::UTILS::COLOR::Color color,
                       CTexture* texture = nullptr,
                       const CRect* texCoords = nullptr,
                       const float depth = 1.0,
                       const bool blending = true);

  CGUITextureGLES(float posX, float posY, float width, float height, const CTextureInfo& texture);
  ~CGUITextureGLES() override = default;

  CGUITextureGLES* Clone() const override;

protected:
  void Begin(KODI::UTILS::COLOR::Color color) override;
  void Draw(float* x, float* y, float* z, const CRect& texture, const CRect& diffuse, int orientation) override;
  void End() override;
  void Prepare() override;
  void Free() override;

private:
  class CFlatTexture;

  // a copy that fades out goes on with the flat texture of the original
  CGUITextureGLES(const CGUITextureGLES& texture) = default;

  bool GetFlatCoords(CRect& texture, CRect& diffuse) const;
  bool IsFlatTextureValid() const;
  void RenderFlatTexture(CFlatTexture& flat);

  bool CanSplit(bool hasBlendColor) const;
  void AddQuad(PackedVertices& vertices,
               const CRect& vertex,
               float z,
               const CRect& texture,
               const CRect& diffuse);
  void AddIndices(size_t quads);
  void DrawPlainQuads();

  std::array<GLubyte, 4> m_col;

  PackedVertices m_packedVertices;
  PackedVertices m_plainVertices; ///< parts that are drawn without the diffuse texture
  /*!
   * A large picture with its shade already in it, as big as it is on the screen, or nullptr.
   * Drawing it takes one texture lookup instead of two.
   */
  std::shared_ptr<CFlatTexture> m_flat;
  bool m_useFlat{false}; ///< whether the flat texture is used for this frame
  bool m_split{false}; ///< whether the parts that don't need the diffuse texture are split off
  std::vector<GLushort> m_idx;
  CRenderSystemGLES *m_renderSystem;
  bool m_isGLES20{true};
};

