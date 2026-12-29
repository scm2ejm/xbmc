/*
 *  Copyright (C) 2026 Team CoreELEC
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AMLScreenBuffers.h"

#include "utils/EGLUtils.h"
#include "utils/log.h"

#include <cerrno>
#include <cstring>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

using namespace KODI::WINDOWING::AML;

namespace
{
// the heap the console takes its framebuffer from; it has room for three 4K buffers
constexpr const char* HEAP = "/dev/dma_heap/heap-fb";

// The display accepts other layouts too, but in 4K it only shows this one without errors
constexpr uint64_t MODIFIER =
    DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 | AFBC_FORMAT_MOD_SPARSE |
                            AFBC_FORMAT_MOD_SPLIT | AFBC_FORMAT_MOD_YTR);

// a multiple of the block size in both directions
constexpr uint32_t ALIGNMENT = 32;
constexpr uint32_t BYTES_PER_PIXEL = 4;

constexpr uint64_t Align(uint64_t value, uint64_t alignment)
{
  return (value + alignment - 1) / alignment * alignment;
}

constexpr uint64_t GetBufferSize(uint32_t width, uint32_t height)
{
  // room for uncompressed blocks, behind a header of 16 bytes for every block of 256 pixels
  const uint64_t pixels = Align(width, ALIGNMENT) * Align(height, ALIGNMENT);
  return Align(pixels / 256 * 16, 1024 * 1024) + pixels * BYTES_PER_PIXEL;
}
} // unnamed namespace

bool CAMLScreenBuffers::Create(
    EGLDisplay display, int drmFd, int width, int height, uint32_t format, bool depth)
{
  if (!m_active || display != m_display || drmFd != m_drmFd || width != m_width ||
      height != m_height || format != m_format || depth != m_depth)
  {
    Destroy();

    m_display = display;
    m_drmFd = drmFd;
    m_width = width;
    m_height = height;
    m_format = format;
    m_depth = depth;

    if (!CreateBuffers())
    {
      Destroy();
      return false;
    }

    m_rotation.Reset();
    m_active = true;
    CLog::LogF(LOGINFO, "rendering into {} buffers of {}x{}", m_buffers.size(), width, height);
  }
  else
  {
    // frames drawn without a display were not counted
    m_rotation.Restart();
  }

  glBindFramebuffer(GL_FRAMEBUFFER, GetFramebuffer());
  return true;
}

bool CAMLScreenBuffers::CreateBuffers()
{
  // the layout above contains a colour transform that only exists for this order of the colours
  if (m_format != DRM_FORMAT_ABGR8888 && m_format != DRM_FORMAT_XBGR8888)
  {
    CLog::LogF(LOGWARNING, "pixel format {:#x} is not supported", m_format);
    return false;
  }

  if (!CEGLUtils::HasExtension(m_display, "EGL_EXT_image_dma_buf_import_modifiers"))
  {
    CLog::LogF(LOGWARNING, "EGL_EXT_image_dma_buf_import_modifiers is not supported");
    return false;
  }

  m_eglCreateImageKHR =
      reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  m_eglDestroyImageKHR =
      reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  m_glEGLImageTargetTexture2DOES = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
      eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  if (!m_eglCreateImageKHR || !m_eglDestroyImageKHR || !m_glEGLImageTargetTexture2DOES)
  {
    CLog::LogF(LOGWARNING, "EGL images are not supported");
    return false;
  }

  const int heapFd = open(HEAP, O_RDWR | O_CLOEXEC);
  if (heapFd < 0)
  {
    CLog::LogF(LOGWARNING, "failed to open {}: {}", HEAP, strerror(errno));
    return false;
  }

  if (m_depth)
  {
    glGenRenderbuffers(1, &m_depthBuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, m_depthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, m_width, m_height);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
  }

  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);

  bool created{true};
  for (Buffer& buffer : m_buffers)
  {
    created = CreateBuffer(heapFd, buffer);
    if (!created)
      break;
  }

  if (scissor)
    glEnable(GL_SCISSOR_TEST);

  close(heapFd);
  return created;
}

bool CAMLScreenBuffers::CreateBuffer(int heapFd, Buffer& buffer)
{
  dma_heap_allocation_data allocation{};
  allocation.len = GetBufferSize(m_width, m_height);
  allocation.fd_flags = O_RDWR | O_CLOEXEC;
  if (ioctl(heapFd, DMA_HEAP_IOCTL_ALLOC, &allocation) < 0)
  {
    CLog::LogF(LOGWARNING, "failed to allocate {} bytes: {}",
               static_cast<uint64_t>(allocation.len), strerror(errno));
    return false;
  }
  buffer.fd = static_cast<int>(allocation.fd);

  uint32_t handles[4]{};
  if (drmPrimeFDToHandle(m_drmFd, buffer.fd, &handles[0]))
  {
    CLog::LogF(LOGWARNING, "failed to import the buffer into DRM: {}", strerror(errno));
    return false;
  }

  const uint32_t pitches[4]{static_cast<uint32_t>(Align(m_width, ALIGNMENT)) * BYTES_PER_PIXEL};
  const uint32_t offsets[4]{};
  const uint64_t modifiers[4]{MODIFIER};
  const int error =
      drmModeAddFB2WithModifiers(m_drmFd, m_width, m_height, m_format, handles, pitches, offsets,
                                 modifiers, &buffer.fbId, DRM_MODE_FB_MODIFIERS);

  // the DRM framebuffer keeps the memory
  drm_gem_close gemClose{};
  gemClose.handle = handles[0];
  drmIoctl(m_drmFd, DRM_IOCTL_GEM_CLOSE, &gemClose);

  if (error)
  {
    CLog::LogF(LOGWARNING, "failed to add the DRM framebuffer: {}", strerror(-error));
    buffer.fbId = 0;
    return false;
  }

  const EGLint attributes[] = {EGL_WIDTH,
                               m_width,
                               EGL_HEIGHT,
                               m_height,
                               EGL_LINUX_DRM_FOURCC_EXT,
                               static_cast<EGLint>(m_format),
                               EGL_DMA_BUF_PLANE0_FD_EXT,
                               buffer.fd,
                               EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                               0,
                               EGL_DMA_BUF_PLANE0_PITCH_EXT,
                               static_cast<EGLint>(pitches[0]),
                               EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                               static_cast<EGLint>(MODIFIER & 0xffffffff),
                               EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                               static_cast<EGLint>(MODIFIER >> 32),
                               EGL_NONE};
  buffer.image =
      m_eglCreateImageKHR(m_display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
  if (buffer.image == EGL_NO_IMAGE_KHR)
  {
    CLog::LogF(LOGWARNING, "failed to import the buffer into EGL: {:#x}", eglGetError());
    return false;
  }

  glGenTextures(1, &buffer.texture);
  glBindTexture(GL_TEXTURE_2D, buffer.texture);
  m_glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, buffer.image);
  glBindTexture(GL_TEXTURE_2D, 0);

  glGenFramebuffers(1, &buffer.framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, buffer.framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, buffer.texture, 0);
  if (m_depthBuffer)
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_depthBuffer);

  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (status != GL_FRAMEBUFFER_COMPLETE)
  {
    CLog::LogF(LOGWARNING, "the framebuffer is not complete: {:#x}", status);
    return false;
  }

  // fresh memory is not a valid compressed picture
  glClear(GL_COLOR_BUFFER_BIT);
  return true;
}

void CAMLScreenBuffers::Destroy()
{
  const bool hasContext = eglGetCurrentContext() != EGL_NO_CONTEXT;

  if (hasContext && m_buffers[0].framebuffer)
  {
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }

  for (Buffer& buffer : m_buffers)
  {
    if (hasContext)
    {
      if (buffer.framebuffer)
        glDeleteFramebuffers(1, &buffer.framebuffer);
      if (buffer.texture)
        glDeleteTextures(1, &buffer.texture);
    }
    if (buffer.image != EGL_NO_IMAGE_KHR)
      m_eglDestroyImageKHR(m_display, buffer.image);
    // the kernel turns the plane off if it still shows this one, until the next flip
    if (buffer.fbId)
      drmModeRmFB(m_drmFd, buffer.fbId);
    if (buffer.fd >= 0)
      close(buffer.fd);
    buffer = {};
  }

  if (hasContext && m_depthBuffer)
    glDeleteRenderbuffers(1, &m_depthBuffer);
  m_depthBuffer = 0;

  m_active = false;
}

void CAMLScreenBuffers::Next(bool shown)
{
  if (shown)
    m_rotation.Shown();
  else
    m_rotation.NotShown();

  glBindFramebuffer(GL_FRAMEBUFFER, GetFramebuffer());
}
