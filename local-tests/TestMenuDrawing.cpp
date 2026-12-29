// Draws pictures with the real CGUITextureGLES, shaders and CRenderSystemGLES into a framebuffer, with Mesa's software renderer and
// without a display, and compares split masks and flat backdrops with the usual drawing. The window system is the real
// CWinSystemAmlogicGLESContext too; for the tests of the flips, the display, the fences and the video steps are replaced.
#include "Fakes.h"
#include "ServiceBroker.h"
#include "application/ApplicationPlayer.h"
#include "application/IApplicationComponent.h"
#include "cores/VideoPlayer/DVDCodecs/Video/AMLCodec.h"
#include "filesystem/File.h"
#include "filesystem/IFile.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUITextureGLES.cpp" // with the class CFlatTexture
#include "guilib/GUIWindowManager.h"
#include "guilib/TextureGLES.h"
#include "guilib/TextureManager.h"
#include "rendering/MatrixGL.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/SettingsComponent.h"
#include "utils/ComponentContainer.h"
#include "utils/EGLFence.h"
#include "utils/EGLUtils.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/amlogic/WinSystemAmlogicGLESContext.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gtest/gtest.h>

using KODI::WINDOWING::AML::CWinSystemAmlogicGLESContext;
using Pixel = std::array<uint8_t, 4>;
using Picture = std::vector<Pixel>;
using Calls = std::vector<std::string>;

extern "C" void* _ZTVN4KODI9WINDOWING3AML28CWinSystemAmlogicGLESContextE[];
extern "C" void* _ZTV17CRenderSystemGLES[];

namespace
{
constexpr int WIDTH = 320, HEIGHT = 180;

// The constructors of these classes start half of Kodi. The tests only need the virtual functions and the members set here
alignas(CWinSystemAmlogicGLESContext) char g_winSystem[sizeof(CWinSystemAmlogicGLESContext)]{};
alignas(CAdvancedSettings) char g_advancedSettings[sizeof(CAdvancedSettings)]{};
alignas(CSettingsComponent) char g_settingsComponent[sizeof(CSettingsComponent)]{};
alignas(CGUITextureManager) char g_textureManager[sizeof(CGUITextureManager)]{};
alignas(CGUIWindowManager) char g_windowManager[sizeof(CGUIWindowManager)]{};
alignas(CGUIComponent) char g_gui[sizeof(CGUIComponent)]{};
alignas(CAMLDisplay) char g_display[sizeof(CAMLDisplay)]{};
alignas(CAMLDRMUtils) char g_drm[sizeof(CAMLDRMUtils)]{};
CWinSystemAmlogicGLESContext& WinSystem() { return reinterpret_cast<CWinSystemAmlogicGLESContext&>(g_winSystem); }
CRenderSystemGLES& RenderSystem() { return WinSystem(); }

unsigned int g_frameTime = 100000;
Calls g_calls;
bool g_flipFails, g_paused, g_noFence;
struct Components : CComponentContainer<IApplicationComponent>
{
  Components() { m_components.emplace(typeid(CApplicationPlayer), std::shared_ptr<IApplicationComponent>(std::shared_ptr<void>(), reinterpret_cast<IApplicationComponent*>(m_player))); }
  alignas(CApplicationPlayer) char m_player[sizeof(CApplicationPlayer)]{};
};
} // namespace

CWinSystemBase* CServiceBroker::GetWinSystem() { return &WinSystem(); }
CRenderSystemBase* CServiceBroker::GetRenderSystem() { return &RenderSystem(); }
CGUIComponent* CServiceBroker::GetGUI() { return reinterpret_cast<CGUIComponent*>(g_gui); }
CGUITextureManager& CGUIComponent::GetTextureManager() { return reinterpret_cast<CGUITextureManager&>(g_textureManager); }
CGUIWindowManager& CGUIComponent::GetWindowManager() { return reinterpret_cast<CGUIWindowManager&>(g_windowManager); }
void CGUIWindowManager::MarkDirty() { g_calls.emplace_back("dirty"); }
std::shared_ptr<CSettingsComponent> CServiceBroker::GetSettingsComponent() { return {std::shared_ptr<void>(), reinterpret_cast<CSettingsComponent*>(g_settingsComponent)}; }
std::shared_ptr<CAdvancedSettings> CSettingsComponent::GetAdvancedSettings() const { return {std::shared_ptr<void>(), reinterpret_cast<CAdvancedSettings*>(g_advancedSettings)}; }
RESOLUTION_INFO::RESOLUTION_INFO(int, int, float, const std::string&) : fPixelRatio(1) {}
CDisplaySettings& CDisplaySettings::GetInstance()
{
  alignas(CDisplaySettings) static char settings[sizeof(CDisplaySettings)];
  return reinterpret_cast<CDisplaySettings&>(settings);
}
RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(RESOLUTION)
{
  static RESOLUTION_INFO info(WIDTH, HEIGHT, 0, "");
  return info;
}
const RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(RESOLUTION r) const { return const_cast<CDisplaySettings*>(this)->GetResolutionInfo(r); }
CGraphicContext& CWinSystemBase::GetGfxContext() const { return *m_gfxContext; }
unsigned int CTimeUtils::GetFrameTime() { return g_frameTime; }
bool CWinSystemBase::UseLimitedColor() { return false; }
float CWinSystemAmlogic::GetGuiSdrPeakLuminance() const { return 0.58f; }
std::unique_ptr<CAMLDisplay> CWinSystemAmlogic::m_amlDisplay;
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

// special://xbmc/system/shaders/ is the folder in the source tree
XFILE::CFileStreamBuffer::CFileStreamBuffer(int) : m_file(nullptr), m_buffer(nullptr), m_backsize(0) {}
XFILE::CFileStreamBuffer::~CFileStreamBuffer() { delete[] m_buffer; }
XFILE::CFileStreamBuffer::int_type XFILE::CFileStreamBuffer::underflow() { return traits_type::eof(); }
std::streamsize XFILE::CFileStreamBuffer::showmanyc() { return 0; }
XFILE::CFileStreamBuffer::pos_type XFILE::CFileStreamBuffer::seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) { return -1; }
XFILE::CFileStreamBuffer::pos_type XFILE::CFileStreamBuffer::seekpos(pos_type, std::ios_base::openmode) { return -1; }
XFILE::CFileStream::CFileStream(int) : std::istream(&m_buffer), m_buffer(0) {}
XFILE::CFileStream::~CFileStream() = default;
bool XFILE::CFileStream::Open(const std::string& name)
{
  const std::string prefix = "special://xbmc/system/shaders/";
  std::ifstream file(std::getenv("KODI_SHADERS") + name.substr(prefix.size()));
  const std::string text{std::istreambuf_iterator<char>(file), {}};
  m_buffer.m_buffer = new char[text.size()];
  std::copy(text.begin(), text.end(), m_buffer.m_buffer);
  m_buffer.setg(m_buffer.m_buffer, m_buffer.m_buffer, m_buffer.m_buffer + text.size());
  return !text.empty();
}

// what a flip needs
KODI::UTILS::EGL::CEGLFence::CEGLFence(EGLDisplay) {}
void KODI::UTILS::EGL::CEGLFence::CreateKMSFence(int) { g_calls.emplace_back("last flip"); }
void KODI::UTILS::EGL::CEGLFence::CreateGPUFence() {}
EGLint KODI::UTILS::EGL::CEGLFence::FlushFence() { return g_noFence ? -1 : dup(1); }
void KODI::UTILS::EGL::CEGLFence::WaitSyncGPU() {}
void KODI::UTILS::EGL::CEGLFence::WaitSyncCPU() { g_calls.emplace_back("wait"); }
CAMLDRMUtils::~CAMLDRMUtils() = default;
void CAMLDRMUtils::aml_drmDevice_vsync() { g_calls.emplace_back("vsync"); }
bool CAMLDRMUtils::FlipPage(uint32_t fb)
{
  g_calls.emplace_back((g_flipFails ? "no flip " : "flip ") + std::to_string(fb));
  SetInFenceFd(-1);
  if (!g_flipFails)
    m_outFenceFd = dup(1);
  return !g_flipFails;
}
uint64_t CAMLCodec::PresentSteps() { return 0; }
bool CAMLCodec::WaitPresentStep(uint64_t&, int) { g_calls.emplace_back("step"); return true; }
bool CApplicationPlayer::IsPausedPlayback() const { return g_paused; }
CComponentContainer<IApplicationComponent>& CServiceBroker::GetAppComponents()
{
  static Components components;
  return components;
}
// it only waits when a flip failed or without a display
extern "C" int __wrap_nanosleep(const timespec*, timespec*) { g_calls.emplace_back("sleep"); return 0; }
extern "C" int __wrap_clock_nanosleep(clockid_t, int, const timespec*, timespec*) { g_calls.emplace_back("sleep"); return 0; }

class TestMenuDrawing : public ::testing::TestWithParam<bool>
{
protected:
  static void SetUpTestSuite()
  {
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
    *reinterpret_cast<void***>(g_winSystem) = _ZTVN4KODI9WINDOWING3AML28CWinSystemAmlogicGLESContextE + 2;
    *reinterpret_cast<void***>(&RenderSystem()) = _ZTV17CRenderSystemGLES + 2;
    new (&WinSystem().m_gfxContext) std::unique_ptr<CGraphicContext>(std::make_unique<CGraphicContext>());
    new (&WinSystem().m_pGLContext) std::unique_ptr<CEGLContextUtils>(std::make_unique<CEGLContextUtils>(EGL_PLATFORM_SURFACELESS_MESA, "EGL_MESA_platform_surfaceless"));
    new (&WinSystem().m_screenBuffers) KODI::WINDOWING::AML::CAMLScreenBuffers();
    CEGLContextUtils& egl = *WinSystem().m_pGLContext;
    ASSERT_TRUE(egl.CreatePlatformDisplay(EGL_DEFAULT_DISPLAY, EGL_DEFAULT_DISPLAY));
    ASSERT_TRUE(egl.InitializeDisplay(EGL_OPENGL_ES_API));
    const EGLint a[]{EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint count = 0;
    ASSERT_TRUE(eglChooseConfig(egl.GetEGLDisplay(), a, &egl.m_eglConfig, 1, &count) && count == 1);
    CEGLAttributesVec attributes;
    attributes.Add({{EGL_CONTEXT_CLIENT_VERSION, 3}});
    ASSERT_TRUE(egl.CreateContext(attributes));
    ASSERT_TRUE(eglMakeCurrent(egl.GetEGLDisplay(), EGL_NO_SURFACE, EGL_NO_SURFACE, egl.GetEGLContext()));

    CRenderSystemGLES& r = RenderSystem();
    new (&r.m_RenderExtensions) std::string(" ");
    std::construct_at(&r.m_pShader);
    r.m_bRenderCreated = r.m_bVsyncInit = r.m_bVSync = true;
    r.m_RenderVersionMajor = 3;
    r.m_maxTextureSize = 4096;
    r.m_width = WIDTH;
    r.m_height = HEIGHT;
    CGraphicContext& g = WinSystem().GetGfxContext();
    g.m_iScreenWidth = WIDTH;
    g.m_iScreenHeight = HEIGHT;
    g.m_finalTransform.scaleX = g.m_finalTransform.scaleY = 1;
    g.m_finalTransform.matrix.Reset();
    g.m_layer = 1;
    r.InitialiseShaders();
    for (auto method : {ShaderMethodGLES::SM_TEXTURE, ShaderMethodGLES::SM_TEXTURE_NOBLEND, ShaderMethodGLES::SM_MULTI, ShaderMethodGLES::SM_MULTI_BLENDCOLOR})
      ASSERT_TRUE(r.m_pShader[method]) << FAKES::TakeLog();
  }

  void SetUp() override
  {
    CRenderSystemGLES& r = RenderSystem();
    glGenTextures(1, &m_target);
    glBindTexture(GL_TEXTURE_2D, m_target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, WIDTH, HEIGHT);
    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_target, 0);
    ASSERT_EQ(static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE), glCheckFramebufferStatus(GL_FRAMEBUFFER));
    r.m_screenFramebuffer = m_framebuffer;
    r.m_topRowFirst = GetParam();
    r.m_limitedColorRange = r.m_transferPQ = false;
    r.SetViewPort(CRect(0, 0, WIDTH, HEIGHT));
    r.SetCameraPosition(CPoint(WIDTH / 2.0f, HEIGHT / 2.0f), WIDTH, HEIGHT, 0);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    g_frameTime += 100000;
    FAKES::TakeLog();
  }
  void TearDown() override
  {
    glDeleteFramebuffers(1, &m_framebuffer);
    glDeleteTextures(1, &m_target);
    EXPECT_EQ(static_cast<GLenum>(GL_NO_ERROR), glGetError());
    EXPECT_EQ("", FAKES::TakeLog());
  }

  static std::shared_ptr<CTexture> Texture(int w, int h, const std::function<uint32_t(int, int)>& argb)
  {
    std::vector<uint32_t> p(w * h);
    bool alpha = false;
    for (int i = 0; i < w * h; i++)
    {
      p[i] = argb(i % w, i / w);
      alpha |= p[i] >> 24 != 0xff;
    }
    auto t = std::make_shared<CGLESTexture>();
    t->LoadFromMemory(w, h, 0, XB_FMT_A8R8G8B8, alpha, reinterpret_cast<const unsigned char*>(p.data()));
    return t;
  }
  //! a smooth picture in which every place has another colour
  static std::shared_ptr<CTexture> Photo(int w, int h, int n = 0)
  {
    return Texture(w, h, [=](int x, int y) { return 0xff000000u | (x * 255 / w) << 16 | (y * 255 / h) << 8 | ((x + y + n * 40) & 0x7f); });
  }
  static std::shared_ptr<CTexture> Shade(int w, int h)
  {
    return Texture(w, h, [=](int x, int y) { const uint32_t v = 40 + 200 * (h - 1 - y) / h; return 0xff000000u | v << 16 | v << 8 | (v * (w + x) / (2 * w)); });
  }
  static std::shared_ptr<CTexture> RoundMask(int w, int h, double radius)
  {
    return Texture(w, h, [=](int x, int y) {
      const double dx = std::max({radius - x - 0.5, x + 0.5 - (w - radius), 0.0}), dy = std::max({radius - y - 0.5, y + 0.5 - (h - radius), 0.0});
      return static_cast<uint32_t>(std::clamp(radius - std::hypot(dx, dy) + 0.5, 0.0, 1.0) * 255) << 24 | 0xffffff; });
  }

  static void Set(CTextureArray& array, const std::shared_ptr<CTexture>& t)
  {
    array.Reset();
    array.Set(t, t->GetWidth(), t->GetHeight());
    array.m_texWidth = t->GetTextureWidth();
    array.m_texHeight = t->GetTextureHeight();
  }
  static void Load(CGUITextureGLES& t, std::shared_ptr<CTexture> picture, std::shared_ptr<CTexture> diffuse)
  {
    Set(t.m_texture, picture);
    Set(t.m_diffuse, diffuse);
    t.m_frameWidth = picture->GetWidth();
    t.m_frameHeight = picture->GetHeight();
    t.m_isAllocated = CGUITexture::NORMAL;
    t.m_invalid = true;
  }
  static std::unique_ptr<CGUITextureGLES> Image(float x, float y, float w, float h, const std::shared_ptr<CTexture>& picture, const std::shared_ptr<CTexture>& diffuse, CAspectRatio::AspectRatio aspect = CAspectRatio::STRETCH)
  {
    auto t = std::make_unique<CGUITextureGLES>(x, y, w, h, CTextureInfo());
    t->m_aspect.ratio = aspect;
    t->m_aspect.scaleDiffuse = false;
    Load(*t, picture, diffuse);
    return t;
  }
  Picture Draw(CGUITextureGLES& t)
  {
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.2f, 0.4f, 0.6f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    const auto count = CRenderSystemBase::m_GUIElementCount;
    t.Render();
    EXPECT_GT(CRenderSystemBase::m_GUIElementCount, count);
    Picture p(WIDTH * HEIGHT);
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
    if (!GetParam())
      for (int y = 0; y < HEIGHT / 2; y++)
        std::swap_ranges(p.begin() + y * WIDTH, p.begin() + (y + 1) * WIDTH, p.end() - (y + 1) * WIDTH);
    return p;
  }
  static int Difference(const Picture& a, const Picture& b)
  {
    int max = 0;
    for (size_t i = 0; i < a.size(); i++)
      for (int c = 0; c < 4; c++)
        max = std::max(max, std::abs(a[i][c] - b[i][c]));
    return max;
  }
  static CRect& PlainArea(CGUITextureGLES& t) { return static_cast<CGLESTexture&>(*t.m_diffuse.m_textures[0]).m_plainArea; }

  GLuint m_target{0}, m_framebuffer{0};
};

TEST_P(TestMenuDrawing, SplitMaskLooksTheSame)
{
  const auto photo = Photo(100, 150), mask = RoundMask(200, 300, 20);
  struct Case { float x, y, w, h; CAspectRatio::AspectRatio aspect; };
  for (const Case& c : {Case{20, 10, 100, 150, CAspectRatio::STRETCH}, {20.3f, 10.6f, 73.4f, 111.2f, CAspectRatio::STRETCH}, {40, 5, 200, 170, CAspectRatio::SCALE},
                        {-30, -20, 100, 150, CAspectRatio::STRETCH}, {200, 100, 150, 150, CAspectRatio::SCALE}, {30, 20, 200, 100, CAspectRatio::KEEP}})
  {
    auto t = Image(c.x, c.y, c.w, c.h, photo, mask, c.aspect);
    t->Process(0);
    const Picture split = Draw(*t);
    EXPECT_FALSE(t->m_plainVertices.empty());
    const CRect area = std::exchange(PlainArea(*t), CRect());
    ASSERT_FALSE(area.IsEmpty());
    const Picture usual = Draw(*t);
    EXPECT_TRUE(t->m_plainVertices.empty());
    PlainArea(*t) = area;
    EXPECT_LE(Difference(split, usual), 1) << c.x << "," << c.y << " " << c.w << "x" << c.h;
  }
}

TEST_P(TestMenuDrawing, SplitMaskLooksTheSameWhereItIsClipped)
{
  auto t = Image(20, 10, 100, 150, Photo(100, 150), RoundMask(200, 300, 20));
  t->Process(0);
  CGraphicContext& g = WinSystem().GetGfxContext();
  for (const CRect& clip : {CRect(50, 40, 90, 120), CRect(0, 100, 320, 180), CRect(100, 0, 320, 60)})
  {
    ASSERT_TRUE(g.SetClipRegion(clip.x1, clip.y1, clip.Width(), clip.Height()));
    const Picture split = Draw(*t);
    const CRect area = std::exchange(PlainArea(*t), CRect());
    const Picture usual = Draw(*t);
    PlainArea(*t) = area;
    g.RestoreClipRegion();
    EXPECT_LE(Difference(split, usual), 1) << clip.x1 << "," << clip.y1;
  }
}

TEST_P(TestMenuDrawing, NoSplitForTransparentPicturesOrColours)
{
  auto t = Image(20, 10, 100, 150, Photo(100, 150), RoundMask(200, 300, 20));
  t->Process(0);
  t->m_alpha = 128;
  Draw(*t);
  EXPECT_TRUE(t->m_plainVertices.empty());
  t = Image(20, 10, 100, 150, RoundMask(100, 150, 30), RoundMask(200, 300, 20));
  t->Process(0);
  Draw(*t);
  EXPECT_TRUE(t->m_plainVertices.empty());
}

TEST_P(TestMenuDrawing, FlatBackdropLooksTheSame)
{
  const auto shade = Shade(64, 36);
  struct Case { float x, y, w, h; int pw, ph; CAspectRatio::AspectRatio aspect; };
  for (const Case& c : {Case{0, 0, WIDTH, HEIGHT, 320, 180, CAspectRatio::STRETCH}, {0, 0, WIDTH, HEIGHT, 400, 180, CAspectRatio::SCALE}, {0, 0, WIDTH, HEIGHT, 200, 300, CAspectRatio::SCALE},
                        {100, 20, 200, 140, 300, 200, CAspectRatio::SCALE}, {-40, -20, 300, 200, 320, 180, CAspectRatio::STRETCH}})
  {
    auto t = Image(c.x, c.y, c.w, c.h, Photo(c.pw, c.ph), shade, c.aspect);
    t->Process(0);
    ASSERT_TRUE(t->m_flat && t->m_flat->m_texture);
    for (const int alpha : {255, 100})
    {
      t->m_alpha = alpha;
      const auto saved = t->m_flat;
      const Picture flat = Draw(*t);
      EXPECT_TRUE(t->m_useFlat);
      t->m_flat.reset();
      const Picture usual = Draw(*t);
      EXPECT_FALSE(t->m_useFlat);
      t->m_flat = saved;
      EXPECT_LE(Difference(flat, usual), 2) << c.x << "," << c.y << " " << c.w << "x" << c.h << " alpha " << alpha;
    }
  }
}

TEST_P(TestMenuDrawing, MakingTheFlatTextureLeavesTheStateAlone)
{
  auto t = Image(0, 0, WIDTH, HEIGHT, Photo(320, 180), Shade(64, 36));
  glViewport(3, 4, 50, 60);
  GLfloat before[16], after[16];
  memcpy(before, glMatrixModview.Get(), sizeof(before));
  t->Process(0);
  memcpy(after, glMatrixModview.Get(), sizeof(after));
  ASSERT_TRUE(t->m_flat);
  GLint framebuffer, viewport[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
  glGetIntegerv(GL_VIEWPORT, viewport);
  EXPECT_EQ(static_cast<GLint>(m_framebuffer), framebuffer);
  EXPECT_EQ((std::array{3, 4, 50, 60}), std::to_array(viewport));
  EXPECT_TRUE(glIsEnabled(GL_SCISSOR_TEST));
  EXPECT_TRUE(glIsEnabled(GL_BLEND));
  EXPECT_EQ(0, memcmp(before, after, sizeof(before)));
}

TEST_P(TestMenuDrawing, FlatTextureFollowsThePicture)
{
  const auto shade = Shade(64, 36);
  auto t = Image(0, 0, WIDTH, HEIGHT, Photo(320, 180), shade);
  t->Process(0);
  const auto first = t->m_flat;
  ASSERT_TRUE(first);
  t->Process(0);
  EXPECT_EQ(first, t->m_flat); // not again for every frame
  auto check = [&](const char* what)
  {
    EXPECT_FALSE(t->IsFlatTextureValid()) << what; // not even before the next Process
    const auto old = t->m_flat;
    t->Process(0);
    ASSERT_TRUE(t->m_flat) << what;
    EXPECT_NE(old, t->m_flat) << what;
    const Picture flat = Draw(*t);
    EXPECT_TRUE(t->m_useFlat) << what;
    const auto saved = std::exchange(t->m_flat, nullptr);
    EXPECT_LE(Difference(flat, Draw(*t)), 2) << what;
    t->m_flat = saved;
  };
  Load(*t, Photo(320, 180, 1), shade);
  check("picture");
  Load(*t, t->m_texture.m_textures[0], Photo(64, 36));
  check("shade");
  t->SetWidth(200);
  t->m_aspect.ratio = CAspectRatio::SCALE;
  t->CalculateSize();
  check("size");
  t->Free();
  EXPECT_FALSE(t->m_flat);
}

TEST_P(TestMenuDrawing, NoFlatTexture)
{
  const auto photo = Photo(320, 180), shade = Shade(64, 36);
  auto small = Image(0, 0, WIDTH / 2.0f - 1, HEIGHT / 2.0f, photo, shade);
  small->Process(0);
  EXPECT_FALSE(small->m_flat);
  auto mask = Image(0, 0, WIDTH, HEIGHT, photo, RoundMask(64, 36, 5));
  mask->Process(0);
  EXPECT_FALSE(mask->m_flat);
  auto gaps = Image(0, 0, WIDTH, HEIGHT, Photo(100, 100), shade, CAspectRatio::KEEP);
  gaps->Process(0);
  EXPECT_FALSE(gaps->m_flat);
  auto hdr = Image(0, 0, WIDTH, HEIGHT, photo, shade);
  RenderSystem().m_limitedColorRange = true;
  hdr->Process(0);
  EXPECT_FALSE(hdr->m_flat);
  RenderSystem().m_limitedColorRange = false;
  hdr->Process(0);
  EXPECT_TRUE(hdr->m_flat);
  hdr->SetVisible(false);
  hdr->Process(0);
  EXPECT_FALSE(hdr->m_flat);
}

TEST_P(TestMenuDrawing, AtMostFourFlatTextures)
{
  const auto shade = Shade(64, 36);
  std::vector<std::unique_ptr<CGUITextureGLES>> images;
  for (int i = 0; i < 6; i++)
    images.push_back(Image(0, 0, WIDTH, HEIGHT, Photo(320, 180, i), shade));
  // all are shown: the first ones keep theirs
  for (int frame = 0; frame < 3; frame++, g_frameTime += 16)
    for (auto& t : images)
      t->Process(0);
  auto flat = [&] { std::string s; for (auto& t : images) s += t->IsFlatTextureValid() ? '1' : '0'; return s; };
  EXPECT_EQ("111100", flat());
  // the second one is hidden for some time: the fifth gets its place
  for (int frame = 0; frame < 100; frame++, g_frameTime += 16)
    for (int i : {0, 2, 3, 4})
      images[i]->Process(0);
  EXPECT_EQ("101110", flat());
  // and it still looks right when it is back, with and without a place of its own
  const auto evicted = images[1]->m_flat;
  EXPECT_EQ(0u, evicted->m_texture);
  images[1]->Process(0);
  EXPECT_EQ("101110", flat());
  Draw(*images[1]);
  images[0].reset();
  images[1]->Process(0);
  EXPECT_EQ(nullptr, images[0]);
  EXPECT_TRUE(images[1]->IsFlatTextureValid());
}

TEST_P(TestMenuDrawing, FadingCopySharesTheFlatTexture)
{
  const auto photo = Photo(320, 180), shade = Shade(64, 36);
  auto t = Image(0, 0, WIDTH, HEIGHT, photo, shade);
  t->Process(0);
  const auto flat = t->m_flat;
  std::unique_ptr<CGUITextureGLES> copy(t->Clone());
  copy->m_aspect = t->m_aspect;
  Load(*copy, photo, shade);
  copy->Process(0);
  EXPECT_EQ(flat, copy->m_flat);
  t.reset();
  Draw(*copy);
  EXPECT_TRUE(copy->m_useFlat);
}

TEST_P(TestMenuDrawing, PartOfTheScreen)
{
  // green on the left, blue on the right, the upper half brighter
  const auto photo = Texture(80, 60, [](int x, int y) { return 0xff000000u | (y < 30 ? 255 : 100) << (x < 40 ? 8 : 0); });
  auto t = Image(0, 0, 80, 60, photo, RoundMask(80, 60, 4));
  t->Process(0);
  CRenderSystemGLES& r = RenderSystem();
  r.SetViewPort(CRect(40, 20, 120, 80));
  CRect viewPort;
  r.GetViewPort(viewPort);
  EXPECT_EQ(CRect(40, 20, 120, 80), viewPort);
  r.SetCameraPosition(CPoint(40, 30), 80, 60, 0);
  const Pixel background{51, 102, 153, 255};
  Picture p = Draw(*t);
  auto at = [&](int x, int y) { return p[y * WIDTH + x]; };
  EXPECT_EQ((Pixel{0, 255, 0, 255}), at(60, 20));
  EXPECT_EQ((Pixel{0, 0, 255, 255}), at(100, 49));
  EXPECT_EQ((Pixel{0, 100, 0, 255}), at(60, 51));
  EXPECT_EQ((Pixel{0, 0, 100, 255}), at(100, 79));
  EXPECT_EQ(background, at(60, 19));
  EXPECT_EQ(background, at(60, 80));
  EXPECT_EQ(background, at(39, 50));
  r.SetScissors(CRect(50, 30, 70, 60));
  p = Draw(*t);
  EXPECT_EQ((Pixel{0, 255, 0, 255}), at(60, 30));
  EXPECT_EQ((Pixel{0, 100, 0, 255}), at(60, 59));
  EXPECT_EQ(background, at(60, 29));
  EXPECT_EQ(background, at(60, 60));
}

// sizes, positions, borders, clipping, rotation and zoom by chance: the new ways against the usual one
TEST_P(TestMenuDrawing, RandomGeometry)
{
  std::mt19937 rng(4711);
  auto r = [&](double a, double b) { return static_cast<float>(std::uniform_real_distribution<double>(a, b)(rng)); };
  auto n = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); };
  CGraphicContext& g = WinSystem().GetGfxContext();
  const TransformMatrix identity = g.m_finalTransform.matrix;
  auto smooth = [](int w, int h) { return Texture(w, h, [=](int x, int y) { return 0xff000000u | (x * 255 / w) << 16 | (y * 255 / h) << 8 | ((x * 100 / w + y * 100 / h)); }); };
  int splits = 0, flats = 0, bad = 0;
  for (int i = 0; i < 1500; i++)
  {
    const bool backdrop = i % 2;
    const auto aspect = std::array{CAspectRatio::STRETCH, CAspectRatio::SCALE, CAspectRatio::KEEP, CAspectRatio::CENTER}[n(0, 3)];
    const int pw = n(20, 400), ph = n(20, 300);
    const int mw = n(12, 300), mh = n(12, 300);
    float w = backdrop ? r(120, 420) : r(4, 330), h = backdrop ? r(90, 260) : r(4, 230);
    auto t = Image(r(-60, 200), r(-60, 120), w, h, smooth(pw, ph), backdrop ? Shade(mw, mh) : RoundMask(mw, mh, r(1, std::min(mw, mh) / 3.0)), aspect);
    t->m_aspect.scaleDiffuse = n(0, 3) == 0;
    t->m_aspect.align = n(0, 15);
    if (n(0, 3) == 0)
      const_cast<CTextureInfo&>(t->m_info).border = CRect(n(0, 6), n(0, 6), n(0, 6), n(0, 6));
    if (n(0, 5) == 0)
      const_cast<CTextureInfo&>(t->m_info).orientation = n(0, 7);
    if (n(0, 5) == 0)
      t->m_texture.m_orientation = n(0, 7);
    if (n(0, 4) == 0)
      t->m_alpha = n(1, 254);
    g.m_finalTransform.matrix = identity;
    float zoom = 1;
    const int kind = n(0, 4);
    if (kind == 1 || kind == 2)
      g.m_finalTransform.matrix = TransformMatrix::CreateTranslation(r(-50, 50), r(-50, 50));
    if (kind == 2)
      g.m_finalTransform.matrix = g.m_finalTransform.matrix * TransformMatrix::CreateScaler(zoom = r(0.4, 1.8), zoom);
    if (kind == 3)
      g.m_finalTransform.matrix = TransformMatrix::CreateZRotation(r(-1, 1), 160, 90, 1);
    t->Process(0);
    const bool clip = n(0, 2) == 0;
    if (clip && !g.SetClipRegion(r(0, 150), r(0, 80), r(10, 170), r(10, 100)))
      continue;
    glDisable(GL_SCISSOR_TEST);
    auto draw = [&] { glClearColor(0.2f, 0.4f, 0.6f, 1); glDisable(GL_SCISSOR_TEST); glClear(GL_COLOR_BUFFER_BIT); glEnable(GL_SCISSOR_TEST); t->Render();
      Picture p(WIDTH * HEIGHT); glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, p.data()); return p; };
    const Picture fresh = draw();
    const bool didSplit = !t->m_plainVertices.empty(), didFlat = t->m_useFlat;
    const auto flat = std::exchange(t->m_flat, nullptr);
    const CRect area = std::exchange(PlainArea(*t), CRect());
    const Picture usual = draw();
    PlainArea(*t) = area;
    if (clip)
      g.RestoreClipRegion();
    if (!didSplit && !didFlat)
    {
      EXPECT_EQ(0, Difference(fresh, usual));
      continue;
    }
    (didSplit ? splits : flats)++;
    const int d = Difference(fresh, usual);
    if (d > 2 && bad++ < 12)
    {
      int count = 0, fx = -1, fy = -1;
      for (int k = 0; k < WIDTH * HEIGHT; k++)
        for (int c = 0; c < 4; c++)
          if (std::abs(fresh[k][c] - usual[k][c]) > 2) { count++; if (fx < 0) { fx = k % WIDTH; fy = k / WIDTH; } break; }
      std::printf("%s case %d: diff %d, %d pixels, first %d,%d box %.2f,%.2f %.2fx%.2f vertex %.2f,%.2f-%.2f,%.2f pic %dx%d mask %dx%d aspect %d scaleDiffuse %d clip %d kind %d zoom %.2f alpha %d border %.0f,%.0f,%.0f,%.0f orient %d\n", didSplit ? "split" : "flat", i, d, count, fx, fy,
        t->m_posX, t->m_posY, t->m_width, t->m_height, t->m_vertex.x1, t->m_vertex.y1, t->m_vertex.x2, t->m_vertex.y2, pw, ph, mw, mh, int(aspect), t->m_aspect.scaleDiffuse, clip, kind, zoom, int(t->m_alpha), t->m_info.border.x1, t->m_info.border.y1, t->m_info.border.x2, t->m_info.border.y2, t->m_info.orientation);
    }
  }
  g.m_finalTransform.matrix = identity;
  EXPECT_EQ(0, bad);
  EXPECT_GT(splits, 200);
  EXPECT_GT(flats, 150);
}

// the picture is moved a little in every frame, as an animation of the position does
TEST_P(TestMenuDrawing, MovedBackdropIsNotMadeAgain)
{
  for (auto aspect : {CAspectRatio::STRETCH, CAspectRatio::SCALE})
  {
    auto t = Image(0, 0, WIDTH, HEIGHT, Photo(400, 180), Shade(64, 36), aspect);
    t->Process(0);
    const auto first = t->m_flat;
    ASSERT_TRUE(first);
    for (int i = 0; i < 100; i++)
    {
      t->SetPosition(i * 0.37f, i * 0.11f);
      t->Process(0);
      ASSERT_EQ(first, t->m_flat) << "aspect " << int(aspect) << " move " << i;
      ASSERT_TRUE(t->IsFlatTextureValid());
    }
  }
}

TEST_P(TestMenuDrawing, NoFlatTextureIsDeletedWithoutAContext)
{
  const auto shade = Shade(64, 36);
  std::vector<std::unique_ptr<CGUITextureGLES>> images;
  for (int i = 0; i < 4; i++)
  {
    images.push_back(Image(0, 0, WIDTH, HEIGHT, Photo(320, 180, i), shade));
    images.back()->Process(0);
    ASSERT_TRUE(images.back()->m_flat);
  }
  g_frameTime += 100000; // all are hidden
  CEGLContextUtils& egl = *WinSystem().m_pGLContext;
  ASSERT_TRUE(eglMakeCurrent(egl.GetEGLDisplay(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
  EXPECT_FALSE(CGUITextureGLES::CFlatTexture::MakeRoom());
  ASSERT_TRUE(eglMakeCurrent(egl.GetEGLDisplay(), EGL_NO_SURFACE, EGL_NO_SURFACE, egl.GetEGLContext()));
  for (auto& t : images)
    EXPECT_TRUE(t->m_flat->m_texture && glIsTexture(t->m_flat->m_texture));
  EXPECT_TRUE(CGUITextureGLES::CFlatTexture::MakeRoom());
}

// a loader thread uploads a picture before its control sets the scaling method
TEST_P(TestMenuDrawing, ScalingMethodSetAfterTheUpload)
{
  for (bool mipmaps : {false, true})
    for (bool early : {false, true})
    {
      SCOPED_TRACE(testing::Message() << "mipmaps " << mipmaps << " early " << early);
      auto t = Texture(4, 4, [](int x, int y) { return 0xff000000u | ((x + y) % 2 ? 0xffffff : 0); });
      if (mipmaps)
        t->SetMipmapping();
      if (early)
        t->LoadToGPU(); // as LoadToGPUAsync does
      auto use = [&](TEXTURE_SCALING method)
      {
        t->SetScalingMethod(method); // as CGUITexture::AllocResources does
        t->LoadToGPU(); // as Begin does
        t->BindToUnit(0);
        GLint min, mag;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &min);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag);
        return std::pair{min, mag};
      };
      EXPECT_EQ((std::pair{mipmaps ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST, GL_NEAREST}), use(TEXTURE_SCALING::NEAREST));
      EXPECT_EQ((std::pair{mipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR, GL_LINEAR}), use(TEXTURE_SCALING::LINEAR));
      EXPECT_EQ((std::pair{mipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR, GL_LINEAR}), use(TEXTURE_SCALING::UNKNOWN));
    }
}

INSTANTIATE_TEST_SUITE_P(BottomAndTopRowFirst, TestMenuDrawing, ::testing::Bool());

class TestPresent : public TestMenuDrawing
{
protected:
  void SetUp() override
  {
    TestMenuDrawing::SetUp();
    CWinSystemAmlogicGLESContext& w = WinSystem();
    auto& drm = reinterpret_cast<CAMLDRMUtils&>(g_drm);
    drm.m_inFenceFd = drm.m_outFenceFd = -1;
    new (&reinterpret_cast<CAMLDisplay&>(g_display).m_amlDRMUtils) std::unique_ptr<CAMLDRMUtils>(&drm);
    w.m_amlDisplay.reset(reinterpret_cast<CAMLDisplay*>(g_display));
    w.m_eglFence = std::make_unique<KODI::UTILS::EGL::CEGLFence>(EGL_NO_DISPLAY);
    w.m_presentationReady = true;
    w.m_hotplugPending = false;
    auto& s = w.m_screenBuffers;
    s.m_rotation.Reset();
    s.m_active = true;
    for (int i = 0; i < 3; i++)
    {
      glGenFramebuffers(1, &s.m_buffers[i].framebuffer);
      s.m_buffers[i].fbId = i + 1;
    }
    w.UpdateScreenFramebuffer();
    g_flipFails = g_paused = g_noFence = false;
    g_calls.clear();
  }
  void TearDown() override
  {
    CWinSystemAmlogicGLESContext& w = WinSystem();
    for (auto& b : w.m_screenBuffers.m_buffers)
      glDeleteFramebuffers(1, &b.framebuffer);
    w.m_screenBuffers.m_active = false;
    w.m_amlDisplay.release();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    TestMenuDrawing::TearDown();
  }
  static Calls Present(bool rendered, bool video)
  {
    g_calls.clear();
    WinSystem().PresentRender(rendered, video);
    return g_calls;
  }
  static void ExpectBuffer(unsigned int n)
  {
    GLint bound;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    EXPECT_EQ(static_cast<GLint>(WinSystem().m_screenBuffers.m_buffers[n - 1].framebuffer), bound);
    EXPECT_EQ(bound, static_cast<GLint>(WinSystem().m_screenFramebuffer));
    EXPECT_TRUE(WinSystem().m_topRowFirst);
  }
};

TEST_P(TestPresent, BuffersTakeTurns)
{
  EXPECT_EQ((Calls{"wait", "flip 1", "step"}), Present(true, false));
  ExpectBuffer(2);
  EXPECT_EQ(0, WinSystem().GetBufferAge());
  EXPECT_EQ((Calls{"last flip", "wait", "flip 2", "step"}), Present(true, false));
  EXPECT_EQ((Calls{"last flip", "wait", "flip 3", "step"}), Present(true, false));
  ExpectBuffer(1);
  EXPECT_EQ(3, WinSystem().GetBufferAge());
  EXPECT_EQ((Calls{"vsync", "step"}), Present(false, false));
  ExpectBuffer(1);
}

TEST_P(TestPresent, FailedFlipDrawsTheSameBufferAgain)
{
  for (int i = 0; i < 4; i++)
    Present(true, false);
  g_flipFails = true;
  const Calls calls = Present(true, false);
  EXPECT_EQ((Calls{"last flip", "wait", "no flip 2", "dirty", "sleep", "step"}), calls);
  ExpectBuffer(2);
  EXPECT_EQ(0, WinSystem().GetBufferAge());
  g_flipFails = false;
  EXPECT_EQ((Calls{"wait", "flip 2", "step"}), Present(true, false));
  ExpectBuffer(3);
  EXPECT_EQ(0, WinSystem().GetBufferAge());
}

TEST_P(TestPresent, GivesUpWhenEveryFlipFails)
{
  for (int i = 0; i < 4; i++)
    Present(true, false);
  FAKES::TakeLog();
  for (int streak = 0; streak < 2; streak++)
  {
    g_flipFails = true;
    int tries = 0;
    while (++tries < 100)
    {
      const Calls calls = Present(true, false);
      EXPECT_EQ(1, std::count(calls.begin(), calls.end(), "sleep"));
      if (std::find(calls.begin(), calls.end(), "dirty") == calls.end())
        break;
      EXPECT_EQ(0, WinSystem().GetBufferAge());
    }
    EXPECT_EQ(10, tries);
    EXPECT_NE(std::string::npos, FAKES::TakeLog().find("10 flips failed"));
    // from now on only what changes is drawn, into the buffer that has the last frame: an age of 0 would draw all the time
    EXPECT_EQ(1, WinSystem().GetBufferAge());
    for (int i = 0; i < 20; i++)
    {
      const Calls calls = Present(true, false);
      EXPECT_EQ(calls.end(), std::find(calls.begin(), calls.end(), "dirty"));
      EXPECT_EQ(1, WinSystem().GetBufferAge());
    }
    EXPECT_EQ("", FAKES::TakeLog());
    // it works again: the other two buffers are out of date
    g_flipFails = false;
    Present(true, false);
    EXPECT_EQ(0, WinSystem().GetBufferAge());
    Present(true, false);
    EXPECT_EQ(0, WinSystem().GetBufferAge());
    Present(true, false);
    EXPECT_EQ(3, WinSystem().GetBufferAge());
  }
}

TEST_P(TestPresent, NoWaitForVideoStepsOverAPausedVideo)
{
  EXPECT_EQ((Calls{"wait", "flip 1", "step"}), Present(true, true));
  g_paused = true;
  EXPECT_EQ((Calls{"last flip", "wait", "flip 2"}), Present(true, true));
  EXPECT_EQ((Calls{"step"}), Present(false, true)); // nothing drawn: wait, or the loop spins
}

TEST_P(TestPresent, KeepsTheBufferWithoutADisplay)
{
  Present(true, false);
  WinSystem().m_hotplugPending = true;
  EXPECT_EQ((Calls{"sleep"}), Present(true, false));
  ExpectBuffer(2);
  EXPECT_NE(0, WinSystem().GetBufferAge()); // or everything is drawn all the time
  WinSystem().m_hotplugPending = false;
  g_noFence = true;
  EXPECT_EQ((Calls{"last flip", "wait", "flip 2", "step"}), Present(true, false));
}

INSTANTIATE_TEST_SUITE_P(BottomAndTopRowFirst, TestPresent, ::testing::Values(true));
