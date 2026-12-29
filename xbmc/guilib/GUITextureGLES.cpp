/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUITextureGLES.h"

#include "ServiceBroker.h"
#include "TextureGLES.h"
#include "TextureMask.h"
#include "guilib/GUIComponent.h"
#include "guilib/TextureFormats.h"
#include "guilib/TextureManager.h"
#include "rendering/MatrixGL.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "threads/CriticalSection.h"
#include "utils/GLUtils.h"
#include "utils/MathUtils.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <vector>

using namespace KODI::GUILIB;

/*!
 * \brief The texture of a picture and its shade, and what it was made from
 */
class CGUITextureGLES::CFlatTexture
{
public:
  CFlatTexture()
  {
    std::unique_lock lock(m_section);
    m_all.push_back(this);
  }

  ~CFlatTexture()
  {
    {
      std::unique_lock lock(m_section);
      std::erase(m_all, this);
    }
    // at once if possible: it is big, and the texture manager only cleans up twice a second
    if (m_texture && CServiceBroker::GetWinSystem()->HasContext())
      glDeleteTextures(1, &m_texture);
    else if (m_texture)
      CServiceBroker::GetGUI()->GetTextureManager().ReleaseHwTexture(m_texture);
  }

  CFlatTexture(const CFlatTexture&) = delete;
  CFlatTexture& operator=(const CFlatTexture&) = delete;

  /*!
   * \brief Check if there is room for another one, take it from a hidden picture if necessary
   */
  static bool MakeRoom()
  {
    // without a context the old one can't be deleted and no new one can be made
    if (!CServiceBroker::GetWinSystem()->HasContext())
      return false;

    std::unique_lock lock(m_section);
    if (m_all.size() < MAX_COUNT)
      return true;

    CFlatTexture* oldest = *std::min_element(m_all.begin(), m_all.end(),
                                             [](const CFlatTexture* a, const CFlatTexture* b)
                                             { return a->m_lastUsed < b->m_lastUsed; });
    if (CTimeUtils::GetFrameTime() - oldest->m_lastUsed < UNUSED_TIME_MS)
      return false;

    if (oldest->m_texture)
      glDeleteTextures(1, &oldest->m_texture);
    oldest->m_texture = 0;
    oldest->m_width = 0; // makes its picture ask for a new one when it is shown again
    std::erase(m_all, oldest);
    return true;
  }

  /*!
   * \brief Check if it was made from these parts of these textures
   */
  bool IsMadeFrom(const std::shared_ptr<CTexture>& texture,
                  const std::shared_ptr<CTexture>& diffuse,
                  const CRect& textureCoords,
                  const CRect& diffuseCoords) const
  {
    return m_sourceTexture.lock() == texture && m_sourceDiffuse.lock() == diffuse &&
           TEXTUREMASK::IsSamePart(textureCoords, m_textureCoords, m_width, m_height) &&
           TEXTUREMASK::IsSamePart(diffuseCoords, m_diffuseCoords, m_width, m_height);
  }

  std::weak_ptr<CTexture> m_sourceTexture;
  std::weak_ptr<CTexture> m_sourceDiffuse;
  CRect m_textureCoords; ///< the part of the picture that is in it
  CRect m_diffuseCoords; ///< the part of the shade that is in it
  int m_width{0};
  int m_height{0};
  GLuint m_texture{0}; ///< 0 if it could not be made
  unsigned int m_lastUsed{CTimeUtils::GetFrameTime()}; ///< frame time of the last Prepare

private:
  // A cross-fade needs two, more pictures are on their way out if they change fast. In 4K each
  // takes 32 MB, so draw the rest the usual way.
  static constexpr size_t MAX_COUNT = 4;
  static constexpr unsigned int UNUSED_TIME_MS = 1000;

  static CCriticalSection m_section;
  static std::vector<CFlatTexture*> m_all;
};

CCriticalSection CGUITextureGLES::CFlatTexture::m_section;
std::vector<CGUITextureGLES::CFlatTexture*> CGUITextureGLES::CFlatTexture::m_all;

void CGUITextureGLES::Register()
{
  CGUITexture::Register(CGUITextureGLES::CreateTexture, CGUITextureGLES::DrawQuad);
}

CGUITexture* CGUITextureGLES::CreateTexture(
    float posX, float posY, float width, float height, const CTextureInfo& texture)
{
  return new CGUITextureGLES(posX, posY, width, height, texture);
}

CGUITextureGLES::CGUITextureGLES(
    float posX, float posY, float width, float height, const CTextureInfo& texture)
  : CGUITexture(posX, posY, width, height, texture)
{
  m_renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  m_isGLES20 = !m_renderSystem->SupportsTextureSwizzle();
}

CGUITextureGLES* CGUITextureGLES::Clone() const
{
  return new CGUITextureGLES(*this);
}

void CGUITextureGLES::Begin(KODI::UTILS::COLOR::Color color)
{
  CTexture* texture = m_texture.m_textures[m_currentFrame].get();
  texture->LoadToGPU();
  if (m_diffuse.size())
    m_diffuse.m_textures[0]->LoadToGPU();

  // Setup Colors
  m_col[0] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::R, color);
  m_col[1] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::G, color);
  m_col[2] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::B, color);
  m_col[3] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::A, color);

  bool hasAlpha = m_texture.m_textures[m_currentFrame]->HasAlpha() || m_col[3] < 255;
  const bool hasBlendColor =
      m_col[0] != 255 || m_col[1] != 255 || m_col[2] != 255 || m_col[3] != 255;

  m_useFlat = IsFlatTextureValid();
  if (m_useFlat)
  {
    m_renderSystem->EnableGUIShader(hasBlendColor ? ShaderMethodGLES::SM_TEXTURE
                                                  : ShaderMethodGLES::SM_TEXTURE_NOBLEND);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_flat->m_texture);
  }
  else if (m_diffuse.size())
  {
    if (m_isGLES20 && (texture->GetSwizzle() == KD_TEX_SWIZ_111R ||
                       m_diffuse.m_textures[0]->GetSwizzle() == KD_TEX_SWIZ_111R))
    {
      if (texture->GetSwizzle() == KD_TEX_SWIZ_111R &&
          m_diffuse.m_textures[0]->GetSwizzle() == KD_TEX_SWIZ_111R)
        m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI_111R_111R_BLENDCOLOR);
      else if (hasBlendColor)
        m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI_RGBA_111R_BLENDCOLOR);
      else
        m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI_RGBA_111R);
    }
    else if (hasBlendColor)
    {
      m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI_BLENDCOLOR);
    }
    else
    {
      m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI);
    }

    hasAlpha |= m_diffuse.m_textures[0]->HasAlpha();

    // We don't need a 111R_RGBA version of the GLES 2.0 shaders, so in the
    // unlikely event of having an alpha-only texture, switch with the
    // diffuse.
    if (texture->GetSwizzle() == KD_TEX_SWIZ_111R)
    {
      texture->BindToUnit(1);
      m_diffuse.m_textures[0]->BindToUnit(0);
    }
    else
    {
      texture->BindToUnit(0);
      m_diffuse.m_textures[0]->BindToUnit(1);
    }
  }
  else
  {
    if (m_isGLES20 && texture->GetSwizzle() == KD_TEX_SWIZ_111R)
    {
      m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE_111R);
    }
    else if (hasBlendColor)
    {
      m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE);
    }
    else
    {
      m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE_NOBLEND);
    }

    texture->BindToUnit(0);
  }

  if (hasAlpha)
  {
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_ONE);
    glEnable( GL_BLEND );
  }
  else
  {
    glDisable(GL_BLEND);
  }

  m_packedVertices.clear();
  m_plainVertices.clear();
  m_split = !m_useFlat && CanSplit(hasBlendColor);
}

void CGUITextureGLES::Free()
{
  m_flat.reset();
}

bool CGUITextureGLES::GetFlatCoords(CRect& texture, CRect& diffuse) const
{
  // the picture has to fill its box
  constexpr float TOLERANCE = 0.5f;
  const CRect box(m_posX, m_posY, m_posX + m_width, m_posY + m_height);
  if (box.x2 <= box.x1 || box.y2 <= box.y1 || m_vertex.x1 > box.x1 + TOLERANCE ||
      m_vertex.y1 > box.y1 + TOLERANCE || m_vertex.x2 < box.x2 - TOLERANCE ||
      m_vertex.y2 < box.y2 - TOLERANCE)
    return false;

  // as in CGUITexture::Render
  texture = TEXTUREMASK::GetVisiblePart(
      m_vertex, box, CPoint(m_frameWidth * m_texCoordsScaleU, m_frameHeight * m_texCoordsScaleV),
      CPoint());
  diffuse = TEXTUREMASK::GetVisiblePart(m_vertex, box, CPoint(m_diffuseScaleU, m_diffuseScaleV),
                                        m_diffuseOffset);
  return texture.x2 > texture.x1 && texture.y2 > texture.y1;
}

bool CGUITextureGLES::IsFlatTextureValid() const
{
  if (!m_flat || !m_flat->m_texture || m_texture.size() != 1 || !m_diffuse.size())
    return false;

  CRect texture;
  CRect diffuse;
  return GetFlatCoords(texture, diffuse) &&
         m_flat->IsMadeFrom(m_texture.m_textures[0], m_diffuse.m_textures[0], texture, diffuse);
}

void CGUITextureGLES::Prepare()
{
  CRect textureCoords;
  CRect diffuseCoords;

  // only for an opaque picture with an opaque shade
  const CRect& border = m_info.border;
  if (m_isGLES20 || !m_visible || m_texture.size() != 1 || !m_diffuse.size() ||
      m_texture.m_textures[0]->HasAlpha() || m_diffuse.m_textures[0]->HasAlpha() || border.x1 ||
      border.y1 || border.x2 || border.y2 || !m_info.m_infill || m_info.orientation ||
      GetOrientation() || !GetFlatCoords(textureCoords, diffuseCoords))
  {
    m_flat.reset();
    return;
  }

  const CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  const int width = static_cast<int>(std::lround(m_width / context.GetGUIScaleX()));
  const int height = static_cast<int>(std::lround(m_height / context.GetGUIScaleY()));

  if (m_flat && m_flat->m_width == width && m_flat->m_height == height &&
      m_flat->IsMadeFrom(m_texture.m_textures[0], m_diffuse.m_textures[0], textureCoords,
                         diffuseCoords))
  {
    m_flat->m_lastUsed = CTimeUtils::GetFrameTime();
    return;
  }

  m_flat.reset();

  // a small picture doesn't cost enough to be worth the memory; the colours are only right
  // without a conversion, as it is done when the flat texture is drawn
  const int maxSize = static_cast<int>(m_renderSystem->GetMaxTextureSize());
  if (width > maxSize || height > maxSize ||
      static_cast<int64_t>(width) * height <
          static_cast<int64_t>(context.GetWidth()) * context.GetHeight() / 4 ||
      !m_renderSystem->HasPlainGUIShaders() || !CFlatTexture::MakeRoom())
    return;

  // kept without a texture if it fails, so that it is not tried again for every frame
  m_flat = std::make_shared<CFlatTexture>();
  m_flat->m_sourceTexture = m_texture.m_textures[0];
  m_flat->m_sourceDiffuse = m_diffuse.m_textures[0];
  m_flat->m_textureCoords = textureCoords;
  m_flat->m_diffuseCoords = diffuseCoords;
  m_flat->m_width = width;
  m_flat->m_height = height;
  RenderFlatTexture(*m_flat);
}

void CGUITextureGLES::RenderFlatTexture(CFlatTexture& flat)
{
#if defined(GL_ES_VERSION_3_0)
  CTexture& texture = *m_texture.m_textures[0];
  CTexture& diffuse = *m_diffuse.m_textures[0];
  texture.LoadToGPU();
  diffuse.LoadToGPU();

  GLint framebuffer{0};
  GLint viewport[4]{};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
  glGetIntegerv(GL_VIEWPORT, viewport);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

  GLuint flatTexture{0};
  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &flatTexture);
  glBindTexture(GL_TEXTURE_2D, flatTexture);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, flat.m_width, flat.m_height);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  GLuint flatFramebuffer{0};
  glGenFramebuffers(1, &flatFramebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, flatFramebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, flatTexture, 0);

  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
  {
    // row 0 of the texture is the top row, as in a picture
    const CRect& t = flat.m_textureCoords;
    const CRect& d = flat.m_diffuseCoords;
    const std::array<PackedVertex, 4> vertices{{{-1.0f, -1.0f, 0.0f, t.x1, t.y1, d.x1, d.y1},
                                                {1.0f, -1.0f, 0.0f, t.x2, t.y1, d.x2, d.y1},
                                                {-1.0f, 1.0f, 0.0f, t.x1, t.y2, d.x1, d.y2},
                                                {1.0f, 1.0f, 0.0f, t.x2, t.y2, d.x2, d.y2}}};

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glViewport(0, 0, flat.m_width, flat.m_height);
    glMatrixProject.Push();
    glMatrixProject->LoadIdentity();
    glMatrixProject.Load();
    glMatrixModview.Push();
    glMatrixModview->LoadIdentity();
    glMatrixModview.Load();

    m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_MULTI);
    texture.BindToUnit(0);
    diffuse.BindToUnit(1);

    const GLint posLoc = m_renderSystem->GUIShaderGetPos();
    const GLint tex0Loc = m_renderSystem->GUIShaderGetCoord0();
    const GLint tex1Loc = m_renderSystem->GUIShaderGetCoord1();
    glUniform1f(m_renderSystem->GUIShaderGetDepth(), 0.0f);
    glVertexAttribPointer(posLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex), &vertices[0].x);
    glVertexAttribPointer(tex0Loc, 2, GL_FLOAT, 0, sizeof(PackedVertex), &vertices[0].u1);
    glVertexAttribPointer(tex1Loc, 2, GL_FLOAT, 0, sizeof(PackedVertex), &vertices[0].u2);
    glEnableVertexAttribArray(posLoc);
    glEnableVertexAttribArray(tex0Loc);
    glEnableVertexAttribArray(tex1Loc);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, vertices.size());

    glDisableVertexAttribArray(posLoc);
    glDisableVertexAttribArray(tex0Loc);
    glDisableVertexAttribArray(tex1Loc);
    m_renderSystem->DisableGUIShader();

    glMatrixModview.PopLoad();
    glMatrixProject.PopLoad();
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    if (scissor)
      glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);

    flat.m_texture = flatTexture;
  }
  else
  {
    CLog::LogF(LOGWARNING, "no framebuffer of {}x{} for a shaded picture", flat.m_width,
               flat.m_height);
    glDeleteTextures(1, &flatTexture);
  }

  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glDeleteFramebuffers(1, &flatFramebuffer);
  glActiveTexture(GL_TEXTURE0);
#endif
}

bool CGUITextureGLES::CanSplit(bool hasBlendColor) const
{
  // the inside is drawn without a mask and without blending, so nothing else may need either
  const CTexture& texture = *m_texture.m_textures[m_currentFrame];
  return m_diffuse.size() && !m_isGLES20 && !hasBlendColor && !texture.HasAlpha() &&
         texture.GetSwizzle() != KD_TEX_SWIZ_111R && m_info.orientation == 0 &&
         !static_cast<const CGLESTexture&>(*m_diffuse.m_textures[0]).GetPlainArea().IsEmpty();
}

void CGUITextureGLES::End()
{
  if (!m_packedVertices.empty())
  {
    GLint posLoc  = m_renderSystem->GUIShaderGetPos();
    GLint tex0Loc = m_renderSystem->GUIShaderGetCoord0();
    GLint tex1Loc = m_renderSystem->GUIShaderGetCoord1();
    GLint uniColLoc = m_renderSystem->GUIShaderGetUniCol();
    GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

    if(uniColLoc >= 0)
    {
      glUniform4f(uniColLoc,(m_col[0] / 255.0f), (m_col[1] / 255.0f), (m_col[2] / 255.0f), (m_col[3] / 255.0f));
    }

    glUniform1f(depthLoc, m_depth);

    if (m_diffuse.size() && !m_useFlat)
    {
      if (m_texture.m_textures[m_currentFrame]->GetSwizzle() == KD_TEX_SWIZ_111R)
        std::swap(tex0Loc, tex1Loc);
      glVertexAttribPointer(tex1Loc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                            (char*)m_packedVertices.data() + offsetof(PackedVertex, u2));
      glEnableVertexAttribArray(tex1Loc);
    }
    glVertexAttribPointer(posLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex),
                          (char*)m_packedVertices.data() + offsetof(PackedVertex, x));
    glEnableVertexAttribArray(posLoc);
    glVertexAttribPointer(tex0Loc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                          (char*)m_packedVertices.data() + offsetof(PackedVertex, u1));
    glEnableVertexAttribArray(tex0Loc);

    glDrawElements(GL_TRIANGLES, m_packedVertices.size()*6 / 4, GL_UNSIGNED_SHORT, m_idx.data());
    CRenderSystemBase::m_GUIElementCount++;

    if (m_diffuse.size() && !m_useFlat)
      glDisableVertexAttribArray(tex1Loc);

    glDisableVertexAttribArray(posLoc);
    glDisableVertexAttribArray(tex0Loc);
  }

  if (m_diffuse.size())
    glActiveTexture(GL_TEXTURE0);

  if (!m_plainVertices.empty())
    DrawPlainQuads();

  glEnable(GL_BLEND);

  m_renderSystem->DisableGUIShader();
}

void CGUITextureGLES::DrawPlainQuads()
{
  m_renderSystem->DisableGUIShader();
  m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE_NOBLEND);
  glDisable(GL_BLEND);

  const GLint posLoc = m_renderSystem->GUIShaderGetPos();
  const GLint tex0Loc = m_renderSystem->GUIShaderGetCoord0();
  glUniform1f(m_renderSystem->GUIShaderGetDepth(), m_depth);

  glVertexAttribPointer(posLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex), &m_plainVertices[0].x);
  glEnableVertexAttribArray(posLoc);
  glVertexAttribPointer(tex0Loc, 2, GL_FLOAT, 0, sizeof(PackedVertex), &m_plainVertices[0].u1);
  glEnableVertexAttribArray(tex0Loc);

  glDrawElements(GL_TRIANGLES, m_plainVertices.size() * 6 / 4, GL_UNSIGNED_SHORT, m_idx.data());
  CRenderSystemBase::m_GUIElementCount++;

  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(tex0Loc);
}

void CGUITextureGLES::AddIndices(size_t quads)
{
  while (m_idx.size() / 6 < quads)
  {
    const size_t i = m_idx.size() / 6 * 4;
    for (const size_t corner : {0, 1, 2, 2, 3, 0})
      m_idx.push_back(static_cast<GLushort>(i + corner));
  }
}

void CGUITextureGLES::AddQuad(PackedVertices& vertices,
                              const CRect& vertex,
                              float z,
                              const CRect& texture,
                              const CRect& diffuse)
{
  if (vertex.IsEmpty())
    return;

  vertices.push_back(
      {vertex.x1, vertex.y1, z, texture.x1, texture.y1, diffuse.x1, diffuse.y1});
  vertices.push_back(
      {vertex.x2, vertex.y1, z, texture.x2, texture.y1, diffuse.x2, diffuse.y1});
  vertices.push_back(
      {vertex.x2, vertex.y2, z, texture.x2, texture.y2, diffuse.x2, diffuse.y2});
  vertices.push_back(
      {vertex.x1, vertex.y2, z, texture.x1, texture.y2, diffuse.x1, diffuse.y2});
  AddIndices(vertices.size() / 4);
}

void CGUITextureGLES::Draw(float* x,
                           float* y,
                           float* z,
                           const CRect& textureCoords,
                           const CRect& diffuse,
                           int orientation)
{
  // the flat texture only contains the part of the picture that can be seen
  const CRect texture =
      m_useFlat ? TEXTUREMASK::GetCoordsInPart(textureCoords, m_flat->m_textureCoords)
                : textureCoords;

  // only a picture that lies flat on the screen can be cut into rectangles
  const bool isRect = x[0] == x[3] && x[1] == x[2] && y[0] == y[1] && y[2] == y[3] &&
                      z[0] == z[1] && z[0] == z[2] && z[0] == z[3];
  if (m_split && orientation == 0 && isRect)
  {
    const float width = x[2] - x[0];
    const float height = y[2] - y[0];
    const auto split = TEXTUREMASK::Split(
        width, height, diffuse,
        static_cast<const CGLESTexture&>(*m_diffuse.m_textures[0]).GetPlainArea());
    if (split)
    {
      const auto cut = [width, height](const CRect& coords, const CRect& part)
      {
        const float scaleX = coords.Width() / width;
        const float scaleY = coords.Height() / height;
        return CRect(coords.x1 + part.x1 * scaleX, coords.y1 + part.y1 * scaleY,
                     coords.x1 + part.x2 * scaleX, coords.y1 + part.y2 * scaleY);
      };
      const auto add = [&](PackedVertices& vertices, const CRect& part)
      {
        const CRect vertex(x[0] + part.x1, y[0] + part.y1, x[0] + part.x2, y[0] + part.y2);
        AddQuad(vertices, vertex, z[0], cut(texture, part), cut(diffuse, part));
      };
      for (const CRect& part : split->masked)
        add(m_packedVertices, part);
      add(m_plainVertices, split->plain);
      return;
    }
  }

  PackedVertex vertices[4];

  // Setup texture coordinates
  // TopLeft
  vertices[0].u1 = texture.x1;
  vertices[0].v1 = texture.y1;

  // TopRight
  if (orientation & 4)
  {
    vertices[1].u1 = texture.x1;
    vertices[1].v1 = texture.y2;
  }
  else
  {
    vertices[1].u1 = texture.x2;
    vertices[1].v1 = texture.y1;
  }

  // BottomRight
  vertices[2].u1 = texture.x2;
  vertices[2].v1 = texture.y2;

  // BottomLeft
  if (orientation & 4)
  {
    vertices[3].u1 = texture.x2;
    vertices[3].v1 = texture.y1;
  }
  else
  {
    vertices[3].u1 = texture.x1;
    vertices[3].v1 = texture.y2;
  }

  if (m_diffuse.size() && !m_useFlat)
  {
    // TopLeft
    vertices[0].u2 = diffuse.x1;
    vertices[0].v2 = diffuse.y1;

    // TopRight
    if (m_info.orientation & 4)
    {
      vertices[1].u2 = diffuse.x1;
      vertices[1].v2 = diffuse.y2;
    }
    else
    {
      vertices[1].u2 = diffuse.x2;
      vertices[1].v2 = diffuse.y1;
    }

    // BottomRight
    vertices[2].u2 = diffuse.x2;
    vertices[2].v2 = diffuse.y2;

    // BottomLeft
    if (m_info.orientation & 4)
    {
      vertices[3].u2 = diffuse.x2;
      vertices[3].v2 = diffuse.y1;
    }
    else
    {
      vertices[3].u2 = diffuse.x1;
      vertices[3].v2 = diffuse.y2;
    }
  }

  for (int i=0; i<4; i++)
  {
    vertices[i].x = x[i];
    vertices[i].y = y[i];
    vertices[i].z = z[i];
    m_packedVertices.push_back(vertices[i]);
  }

  AddIndices(m_packedVertices.size() / 4);
}

void CGUITextureGLES::DrawQuad(const CRect& rect,
                               KODI::UTILS::COLOR::Color color,
                               CTexture* texture,
                               const CRect* texCoords,
                               const float depth,
                               const bool blending)
{
  CRenderSystemGLES *renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  if (texture)
  {
    texture->LoadToGPU();
    texture->BindToUnit(0);
  }

  if (blending)
  {
    if (CServiceBroker::GetWinSystem()->IsHdrComposite())
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_ONE);
    else
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_BLEND);
  }
  else
  {
    glDisable(GL_BLEND);
  }

  VerifyGLState();

  GLubyte col[4];
  GLfloat ver[4][3];
  GLfloat tex[4][2];
  GLubyte idx[4] = {0, 1, 3, 2}; // Determines order of triangle strip

  if (texture)
    renderSystem->EnableGUIShader(ShaderMethodGLES::SM_TEXTURE);
  else
    renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);

  GLint posLoc   = renderSystem->GUIShaderGetPos();
  GLint tex0Loc  = renderSystem->GUIShaderGetCoord0();
  GLint uniColLoc= renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = renderSystem->GUIShaderGetDepth();

  glVertexAttribPointer(posLoc,  3, GL_FLOAT, 0, 0, ver);
  if (texture)
    glVertexAttribPointer(tex0Loc, 2, GL_FLOAT, 0, 0, tex);

  glEnableVertexAttribArray(posLoc);
  if (texture)
    glEnableVertexAttribArray(tex0Loc);

  // Setup Colors
  col[0] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::R, color);
  col[1] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::G, color);
  col[2] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::B, color);
  col[3] = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::A, color);

  glUniform4f(uniColLoc, col[0] / 255.0f, col[1] / 255.0f, col[2] / 255.0f, col[3] / 255.0f);
  glUniform1f(depthLoc, depth);

  ver[0][0] = ver[3][0] = rect.x1;
  ver[0][1] = ver[1][1] = rect.y1;
  ver[1][0] = ver[2][0] = rect.x2;
  ver[2][1] = ver[3][1] = rect.y2;
  ver[0][2] = ver[1][2] = ver[2][2] = ver[3][2]= 0;

  if (texture)
  {
    // Setup texture coordinates
    CRect coords = texCoords ? *texCoords : CRect(0.0f, 0.0f, 1.0f, 1.0f);
    tex[0][0] = tex[3][0] = coords.x1;
    tex[0][1] = tex[1][1] = coords.y1;
    tex[1][0] = tex[2][0] = coords.x2;
    tex[2][1] = tex[3][1] = coords.y2;
  }

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
  CRenderSystemBase::m_GUIElementCount++;

  glDisableVertexAttribArray(posLoc);
  if (texture)
    glDisableVertexAttribArray(tex0Loc);

  renderSystem->DisableGUIShader();
}
