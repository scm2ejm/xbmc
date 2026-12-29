/*
 *  Copyright (C) 2026 Team CoreELEC
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AMLBufferRotation.h"

#include <array>
#include <cstdint>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include "system_gl.h"

namespace KODI
{
namespace WINDOWING
{
namespace AML
{

/*!
 * \brief Three compressed buffers that Kodi renders into and hands to the display itself
 *
 * They replace the buffers of the EGL window surface: Mali's eglSwapBuffers waits until the GPU
 * has finished the frame, and the memory it takes its buffers from holds only two of them in 4K.
 * With own buffers a flush and a fence are enough, and the CPU starts the next frame while the
 * GPU still draws the last one.
 *
 * The display shows row 0 of these buffers at the top and can't turn them, see
 * CRenderSystemBase::IsTopRowFirst.
 *
 * All methods have to be called from the render thread. Destroy() has to be called before the
 * EGL display is terminated.
 */
class CAMLScreenBuffers
{
public:
  CAMLScreenBuffers() = default;
  CAMLScreenBuffers(const CAMLScreenBuffers&) = delete;
  CAMLScreenBuffers& operator=(const CAMLScreenBuffers&) = delete;

  /*!
   * \brief Make the buffers and bind the first one, needs a current GL context
   *
   * Buffers that already have the wanted size and format are kept.
   * \param format DRM format of the pixels
   * \param depth whether rendering needs a depth buffer
   * \return false if there are no buffers now, framebuffer 0 is bound then
   */
  bool Create(EGLDisplay display, int drmFd, int width, int height, uint32_t format, bool depth);

  /*!
   * \brief Free the buffers
   *
   * Without a current GL context the GL objects are left to the end of the context.
   */
  void Destroy();

  bool IsActive() const { return m_active; }

  //! GL framebuffer to render into, 0 without buffers
  GLuint GetFramebuffer() const { return m_active ? Current().framebuffer : 0; }
  //! DRM framebuffer of the same buffer
  uint32_t GetFBId() const { return Current().fbId; }
  int GetBufferAge() const { return m_rotation.Age(); }
  //! Number of frames in a row that didn't get to the screen
  unsigned int GetFailures() const { return m_rotation.GetFailures(); }

  //! Go on to the next buffer if the current one was shown, else draw it again
  void Next(bool shown);

private:
  struct Buffer
  {
    int fd{-1};
    uint32_t fbId{0};
    EGLImageKHR image{EGL_NO_IMAGE_KHR};
    GLuint texture{0};
    GLuint framebuffer{0};
  };

  const Buffer& Current() const { return m_buffers[m_rotation.Current()]; }
  bool CreateBuffers();
  bool CreateBuffer(int heapFd, Buffer& buffer);

  std::array<Buffer, CAMLBufferRotation::COUNT> m_buffers;
  CAMLBufferRotation m_rotation;
  GLuint m_depthBuffer{0};
  bool m_active{false};

  EGLDisplay m_display{EGL_NO_DISPLAY};
  int m_drmFd{-1};
  int m_width{0};
  int m_height{0};
  uint32_t m_format{0};
  bool m_depth{false};

  PFNEGLCREATEIMAGEKHRPROC m_eglCreateImageKHR{nullptr};
  PFNEGLDESTROYIMAGEKHRPROC m_eglDestroyImageKHR{nullptr};
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC m_glEGLImageTargetTexture2DOES{nullptr};
};

} // namespace AML
} // namespace WINDOWING
} // namespace KODI
