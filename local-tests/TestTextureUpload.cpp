// Uploads textures through the real CTexture::LoadToGPUAsync, CGLESTexture, CWinSystemAmlogicGLESContext and CEGLContextUtils
// with Mesa's software renderer, without a display (EGL_MESA_platform_surfaceless), and reads them in the main context.
#include "Fakes.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/TextureGLES.h"
#include "guilib/TextureManager.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/EGLUtils.h"
#include "utils/StringUtils.h"
#include "windowing/amlogic/WinSystemAmlogicGLESContext.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gtest/gtest.h>

using KODI::WINDOWING::AML::CWinSystemAmlogicGLESContext;
using Calls = std::vector<std::string>;

extern "C" void* _ZTVN4KODI9WINDOWING3AML28CWinSystemAmlogicGLESContextE[];
extern "C" void* _ZTV17CRenderSystemGLES[];

namespace
{
// The constructors of these classes start half of Kodi. The tests only need the virtual functions and the members set here
template<class T>
struct Bare
{
  alignas(T) char memory[sizeof(T)]{};
  explicit Bare(void** vtable) { *reinterpret_cast<void***>(memory) = vtable + 2; }
  T* operator->() { return reinterpret_cast<T*>(memory); }
  T* Get() { return reinterpret_cast<T*>(memory); }
};

Bare<CWinSystemAmlogicGLESContext> g_winSystem(_ZTVN4KODI9WINDOWING3AML28CWinSystemAmlogicGLESContextE);
Bare<CRenderSystemGLES> g_renderSystem(_ZTV17CRenderSystemGLES);
alignas(CAdvancedSettings) char g_advancedSettings[sizeof(CAdvancedSettings)];
alignas(CSettingsComponent) char g_settingsComponent[sizeof(CSettingsComponent)];
alignas(CGUITextureManager) char g_textureManager[sizeof(CGUITextureManager)];
alignas(CGUIComponent) char g_gui[sizeof(CGUIComponent)];

std::mutex g_mutex;
Calls g_calls; // of the threads other than the main one
std::vector<unsigned int> g_released;
const std::thread::id g_main = std::this_thread::get_id();
EGLContext g_uploadContext;
bool g_failUploadContext;
bool g_failWithoutSurface;

void Record(const char* name)
{
  std::lock_guard lock(g_mutex);
  if (std::this_thread::get_id() != g_main)
    g_calls.emplace_back(name);
}
Calls TakeCalls()
{
  std::lock_guard lock(g_mutex);
  return std::exchange(g_calls, {});
}
} // namespace

CWinSystemBase* CServiceBroker::GetWinSystem() { return g_winSystem.Get(); }
CRenderSystemBase* CServiceBroker::GetRenderSystem() { return g_renderSystem.Get(); }
CGUIComponent* CServiceBroker::GetGUI() { return reinterpret_cast<CGUIComponent*>(g_gui); }
CGUITextureManager& CGUIComponent::GetTextureManager() { return reinterpret_cast<CGUITextureManager&>(g_textureManager); }
void CGUITextureManager::ReleaseHwTexture(unsigned int texture)
{
  std::lock_guard lock(g_mutex);
  g_released.push_back(texture);
}
std::shared_ptr<CSettingsComponent> CServiceBroker::GetSettingsComponent()
{
  return {std::shared_ptr<void>(), reinterpret_cast<CSettingsComponent*>(g_settingsComponent)};
}
std::shared_ptr<CAdvancedSettings> CSettingsComponent::GetAdvancedSettings() const
{
  return {std::shared_ptr<void>(), reinterpret_cast<CAdvancedSettings*>(g_advancedSettings)};
}
std::vector<std::string> KODI::UTILS::StringUtils::Split(std::string_view input, std::string_view delimiter, unsigned int)
{
  std::vector<std::string> result;
  for (size_t end; !input.empty(); input.remove_prefix(std::min(end, input.size() - 1) + 1))
  {
    end = input.find(delimiter);
    result.emplace_back(input.substr(0, end));
  }
  return result;
}

extern "C"
{
void __real_glFinish();
void __real_glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
EGLBoolean __real_eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
EGLContext __real_eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
EGLBoolean __real_eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);

void __wrap_glFinish()
{
  Record("finish");
  __real_glFinish();
}
void __wrap_glTexImage2D(GLenum a, GLint b, GLint c, GLsizei d, GLsizei e, GLint f, GLenum g, GLenum h, const void* i)
{
  Record("upload");
  __real_glTexImage2D(a, b, c, d, e, f, g, h, i);
}
EGLBoolean __wrap_eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context)
{
  Record(context == EGL_NO_CONTEXT ? "release" : context == g_uploadContext ? "bind" : "bind another context");
  if (g_failWithoutSurface && context != EGL_NO_CONTEXT && draw == EGL_NO_SURFACE)
    return EGL_FALSE; // as without EGL_KHR_surfaceless_context
  return __real_eglMakeCurrent(display, draw, read, context);
}
EGLContext __wrap_eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share, const EGLint* attributes)
{
  if (share == EGL_NO_CONTEXT)
    return __real_eglCreateContext(display, config, share, attributes);
  return g_uploadContext = g_failUploadContext ? EGL_NO_CONTEXT : __real_eglCreateContext(display, config, share, attributes);
}
EGLBoolean __wrap_eglChooseConfig(EGLDisplay display, const EGLint* attributes, EGLConfig* configs, EGLint size, EGLint* count)
{
  // without a display there are no windows
  std::vector<EGLint> a;
  for (; *attributes != EGL_NONE; attributes += 2)
    a.insert(a.end(), {attributes[0], attributes[0] == EGL_SURFACE_TYPE ? EGL_PBUFFER_BIT : attributes[1]});
  a.push_back(EGL_NONE);
  return __real_eglChooseConfig(display, a.data(), configs, size, count);
}
}

class TestTextureUpload : public ::testing::TestWithParam<int>
{
protected:
  static constexpr unsigned int WIDTH = 256;
  static constexpr unsigned int HEIGHT = 144;

  void SetUp() override
  {
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
    g_failUploadContext = g_failWithoutSurface = false;
    Create();
  }
  void Create()
  {
    m_egl = new (&g_winSystem->m_pGLContext) std::unique_ptr<CEGLContextUtils>(
        std::make_unique<CEGLContextUtils>(EGL_PLATFORM_SURFACELESS_MESA, "EGL_MESA_platform_surfaceless"));
    CEGLContextUtils& egl = **m_egl;
    ASSERT_TRUE(egl.CreatePlatformDisplay(EGL_DEFAULT_DISPLAY, EGL_DEFAULT_DISPLAY));
    ASSERT_TRUE(egl.InitializeDisplay(EGL_OPENGL_ES_API));
    ASSERT_TRUE(egl.ChooseConfig(GetParam() == 3 ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_ES2_BIT));
    CEGLAttributesVec attributes;
    attributes.Add({{EGL_CONTEXT_CLIENT_VERSION, GetParam()}});
    ASSERT_TRUE(egl.CreateContext(attributes));
    const EGLint size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    m_surface = eglCreatePbufferSurface(egl.GetEGLDisplay(), egl.GetEGLConfig(), size);
    ASSERT_TRUE(eglMakeCurrent(egl.GetEGLDisplay(), m_surface, m_surface, egl.GetEGLContext()));
    g_renderSystem->m_RenderVersionMajor = GetParam();
    g_renderSystem->m_maxTextureSize = 4096;
    TakeCalls();
    FAKES::TakeLog();
  }
  void TearDown() override
  {
    EXPECT_EQ(static_cast<GLenum>(GL_NO_ERROR), glGetError());
    eglDestroySurface((*m_egl)->GetEGLDisplay(), m_surface);
    m_egl->reset();
  }

  // red and blue are the same, as only GLES 3 stores the picture as RGBA with a swizzle
  static std::vector<uint32_t> Picture(uint32_t n)
  {
    std::vector<uint32_t> p(WIDTH * HEIGHT);
    for (uint32_t i = 0; i < p.size(); i++)
    {
      const uint32_t c = (i * 7 + n * 31) & 0xff;
      p[i] = 0xff000000 | c << 16 | ((i / WIDTH + n) & 0xff) << 8 | c;
    }
    return p;
  }
  static std::unique_ptr<CGLESTexture> Decoded(uint32_t n)
  {
    auto texture = std::make_unique<CGLESTexture>();
    const auto picture = Picture(n);
    texture->LoadFromMemory(WIDTH, HEIGHT, 0, XB_FMT_A8R8G8B8, false, reinterpret_cast<const unsigned char*>(picture.data()));
    return texture;
  }
  static std::vector<uint32_t> Read(const CGLESTexture& texture)
  {
    std::vector<uint32_t> p(WIDTH * HEIGHT);
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.m_texture, 0);
    EXPECT_EQ(static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE), glCheckFramebufferStatus(GL_FRAMEBUFFER));
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return p;
  }
  template<class F>
  static void InAnotherThread(F&& f)
  {
    std::thread(std::forward<F>(f)).join();
  }
  // still to be uploaded by the main thread when it is drawn, as without asynctextureupload
  static void ExpectLeftToTheMainThread(CGLESTexture& texture, uint32_t n)
  {
    EXPECT_NE(nullptr, texture.GetPixels());
    texture.LoadToGPU();
    EXPECT_EQ(nullptr, texture.GetPixels());
    EXPECT_EQ(Picture(n), Read(texture));
  }

  std::unique_ptr<CEGLContextUtils>* m_egl{};
  EGLSurface m_surface{};
};

TEST_P(TestTextureUpload, AnotherThreadUploadsAndTheMainContextHasThePicture)
{
  const auto texture = Decoded(1);
  InAnotherThread([&] { texture->LoadToGPUAsync(); });
  EXPECT_EQ(nullptr, texture->GetPixels());
  ASSERT_NE(0u, texture->m_texture);
  EXPECT_EQ(Picture(1), Read(*texture));
}

TEST_P(TestTextureUpload, UploadIsCompleteBeforeTheContextIsReleased)
{
  const auto texture = Decoded(2);
  InAnotherThread([&] { texture->LoadToGPUAsync(); });
  EXPECT_EQ((Calls{"bind", "upload", "finish", "release"}), TakeCalls());
}

TEST_P(TestTextureUpload, MainThreadLeavesItsContextAlone)
{
  const auto texture = Decoded(3);
  const EGLContext context = eglGetCurrentContext();
  ASSERT_TRUE(CServiceBroker::GetWinSystem()->HasContext());
  texture->LoadToGPUAsync();
  EXPECT_EQ(context, eglGetCurrentContext());
  ExpectLeftToTheMainThread(*texture, 3);
}

TEST_P(TestTextureUpload, SeveralThreadsWhileTheMainThreadDraws)
{
  constexpr int THREADS = 5; // as many as the job manager starts
  constexpr int PICTURES = 40;
  std::vector<std::future<std::vector<std::unique_ptr<CGLESTexture>>>> jobs;
  for (int t = 0; t < THREADS; t++)
    jobs.push_back(std::async(std::launch::async,
                              [t]
                              {
                                std::vector<std::unique_ptr<CGLESTexture>> done;
                                for (int i = 0; i < PICTURES; i++)
                                {
                                  done.push_back(Decoded(t * PICTURES + i));
                                  done.back()->LoadToGPUAsync();
                                }
                                return done;
                              }));
  const auto own = Decoded(9999);
  own->LoadToGPU();
  for (int i = 0; i < 50; i++)
    ASSERT_EQ(Picture(9999), Read(*own));
  for (int t = 0; t < THREADS; t++)
  {
    const auto done = jobs[t].get();
    for (int i = 0; i < PICTURES; i++)
    {
      ASSERT_EQ(nullptr, done[i]->GetPixels()) << "thread " << t << " picture " << i;
      ASSERT_EQ(Picture(t * PICTURES + i), Read(*done[i])) << "thread " << t << " picture " << i;
    }
  }
  // one at a time: the calls of two uploads are never mixed
  const Calls calls = TakeCalls();
  ASSERT_EQ(static_cast<size_t>(THREADS * PICTURES * 4), calls.size());
  for (size_t i = 0; i < calls.size(); i += 4)
    ASSERT_EQ((Calls{"bind", "upload", "finish", "release"}), Calls(calls.begin() + i, calls.begin() + i + 4)) << i;
}

TEST_P(TestTextureUpload, WithoutAnUploadContextTheMainThreadUploads)
{
  TearDown();
  g_failUploadContext = true;
  Create();
  for (uint32_t n = 4; n < 6; n++) // twice: the lock is not kept
  {
    const auto texture = Decoded(n);
    InAnotherThread([&] { texture->LoadToGPUAsync(); });
    EXPECT_EQ(Calls{}, TakeCalls());
    ExpectLeftToTheMainThread(*texture, n);
  }
}

TEST_P(TestTextureUpload, IfTheContextNeedsASurfaceTheMainThreadUploads)
{
  g_failWithoutSurface = true;
  for (uint32_t n = 6; n < 8; n++)
  {
    const auto texture = Decoded(n);
    InAnotherThread([&] { texture->LoadToGPUAsync(); });
    EXPECT_NE(std::string::npos, FAKES::TakeLog().find("Couldn't bind texture upload context"));
    EXPECT_EQ(Calls{"bind"}, TakeCalls());
    ExpectLeftToTheMainThread(*texture, n);
  }
}

TEST_P(TestTextureUpload, ContextDestroyedDuringAnUploadKeepsNoLock)
{
  std::promise<void> bound, destroyed;
  std::thread upload(
      [&]
      {
        const bool ok = CServiceBroker::GetWinSystem()->BindTextureUploadContext();
        EXPECT_TRUE(ok);
        bound.set_value();
        destroyed.get_future().wait();
        if (ok)
          EXPECT_FALSE(CServiceBroker::GetWinSystem()->UnbindTextureUploadContext());
      });
  bound.get_future().wait();
  (*m_egl)->DestroyContext();
  destroyed.set_value();
  upload.join();

  const auto texture = Decoded(8);
  InAnotherThread([&] { texture->LoadToGPUAsync(); });
  EXPECT_NE(nullptr, texture->GetPixels());
}

INSTANTIATE_TEST_SUITE_P(GLES, TestTextureUpload, ::testing::Values(2, 3));
