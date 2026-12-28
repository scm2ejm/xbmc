// Runs the real CAMLDRMUtils against a libdrm that is replaced here. The "kernel" reads the request when it is committed
// and gives the out fence through the pointer of OUT_FENCE_PTR, as drm_atomic_set_property and complete_signaling do.
#include "Fakes.h"
#include "utils/StringUtils.h"
#include "windowing/amlogic/AMLDisplay.h"

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

namespace
{
constexpr uint32_t CONNECTOR = 10;
constexpr uint32_t CRTC = 20;
constexpr uint32_t PLANE = 30;
constexpr int FENCE_OF_THE_FLIP = 4242;

const std::vector<const char*> PROPERTIES{
    "type",   "FB_ID",  "CRTC_ID", "SRC_X",  "SRC_Y",         "SRC_W",       "SRC_H",
    "CRTC_X", "CRTC_Y", "CRTC_W",  "CRTC_H", "OUT_FENCE_PTR", "IN_FENCE_FD", "UPDATE"};

using Values = std::map<std::string, uint64_t>;
Values g_request, g_committed, g_legacy;
const int* g_validPointer;
int g_fences;

std::string Key(uint32_t object, uint32_t property)
{
  return std::to_string(object) + " " + PROPERTIES.at(property - 1);
}
} // namespace

extern "C"
{
drmModeObjectPropertiesPtr drmModeObjectGetProperties(int, uint32_t, uint32_t)
{
  auto* p = new drmModeObjectProperties{};
  p->count_props = PROPERTIES.size();
  p->props = new uint32_t[p->count_props];
  p->prop_values = new uint64_t[p->count_props]{};
  for (uint32_t i = 0; i < p->count_props; i++)
    p->props[i] = i + 1;
  return p;
}
void drmModeFreeObjectProperties(drmModeObjectPropertiesPtr p)
{
  delete[] p->props;
  delete[] p->prop_values;
  delete p;
}
drmModePropertyPtr drmModeGetProperty(int, uint32_t id)
{
  auto* p = new drmModePropertyRes{};
  p->prop_id = id;
  std::strcpy(p->name, PROPERTIES.at(id - 1));
  return p;
}
void drmModeFreeProperty(drmModePropertyPtr p)
{
  delete p;
}
drmModeAtomicReqPtr drmModeAtomicAlloc()
{
  g_request.clear();
  return reinterpret_cast<drmModeAtomicReqPtr>(&g_request);
}
void drmModeAtomicFree(drmModeAtomicReqPtr)
{
}
int drmModeAtomicAddProperty(drmModeAtomicReqPtr, uint32_t object, uint32_t property, uint64_t value)
{
  g_request[Key(object, property)] = value;
  return g_request.size();
}
int drmModeAtomicCommit(int, drmModeAtomicReqPtr, uint32_t, void*)
{
  if (const auto it = g_request.find(std::to_string(CRTC) + " OUT_FENCE_PTR"); it != g_request.end())
  {
    // the kernel answers an address that isn't mapped with -EFAULT
    if (it->second != reinterpret_cast<uint64_t>(g_validPointer))
      return -EFAULT;
    *reinterpret_cast<int*>(it->second) = FENCE_OF_THE_FLIP + g_fences++;
  }
  g_committed = g_request;
  return 0;
}
int drmModeObjectSetProperty(int, uint32_t object, uint32_t, uint32_t property, uint64_t value)
{
  g_legacy[Key(object, property)] = value;
  return 0;
}
}

bool KODI::UTILS::StringUtils::EqualsNoCase(std::string_view a, std::string_view b) noexcept
{
  return a.size() == b.size() && strncasecmp(a.data(), b.data(), a.size()) == 0;
}

class TestAMLDisplay : public ::testing::Test
{
protected:
  void SetUp() override
  {
    g_committed.clear();
    g_legacy.clear();
    g_fences = 0;
    FAKES::TakeLog();

    // an address above 4 GB, where the heap of a PIE program and that of any other thread lies. The constructor looks for
    // a real display, so the members that FlipPage uses are set here
    m_memory = mmap(reinterpret_cast<void*>(0x7a0012340000), sizeof(CAMLDRMUtils),
                    PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ASSERT_NE(MAP_FAILED, m_memory);
    ASSERT_GT(reinterpret_cast<uint64_t>(m_memory), 0xffffffffULL);
    m_drm = static_cast<CAMLDRMUtils*>(m_memory);
    m_drm->m_fd = 3;
    m_drm->m_inFenceFd = m_drm->m_outFenceFd = -1;
    m_drm->m_connection = DRM_MODE_CONNECTED;
    m_drm->m_plane = &m_plane;
    m_drm->m_crtc = &m_crtc;
    m_drm->m_connector = &m_connector;
    m_drm->m_width = m_drm->m_ScreenWidth = 3840;
    m_drm->m_height = m_drm->m_ScreenHeight = 2160;
    m_plane.plane_id = PLANE;
    m_crtc.crtc_id = CRTC;
    m_connector.connector_id = CONNECTOR;
    g_validPointer = &m_drm->m_outFenceFd;
  }
  void TearDown() override { munmap(m_memory, sizeof(CAMLDRMUtils)); }

  void* m_memory{};
  CAMLDRMUtils* m_drm{};
  drmModePlane m_plane{};
  drmModeCrtc m_crtc{};
  drmModeConnector m_connector{};
};

TEST_F(TestAMLDisplay, FlipWithAFenceIsAcceptedAndReturnsItsOutFence)
{
  for (int i = 0; i < 3; i++)
  {
    const int in = open("/dev/null", O_RDONLY);
    m_drm->SetInFenceFd(in);
    m_drm->FlipPage(77 + i);
    EXPECT_EQ(77u + i, g_committed["30 FB_ID"]);
    EXPECT_EQ(static_cast<uint64_t>(in), g_committed["30 IN_FENCE_FD"]);
    EXPECT_EQ(FENCE_OF_THE_FLIP + i, m_drm->TakeOutFenceFd());
    EXPECT_EQ(-1, fcntl(in, F_GETFD)) << "the in fence was not closed";
  }
  EXPECT_EQ(std::string::npos, FAKES::TakeLog().find("failed to make drmDevice atomic commit"));
}

TEST_F(TestAMLDisplay, FlipWithoutAFenceAsksForNone)
{
  m_drm->FlipPage(77);
  EXPECT_EQ((Values{{"30 FB_ID", 77},
                    {"30 CRTC_ID", CRTC},
                    {"30 SRC_X", 0},
                    {"30 SRC_Y", 0},
                    {"30 SRC_W", 3840 << 16},
                    {"30 SRC_H", 2160 << 16},
                    {"30 CRTC_X", 0},
                    {"30 CRTC_Y", 0},
                    {"30 CRTC_W", 3840},
                    {"30 CRTC_H", 2160}}),
            g_committed);
  EXPECT_EQ(-1, m_drm->TakeOutFenceFd());
}

TEST_F(TestAMLDisplay, PropertySetWithoutARequestKeepsItsValue)
{
  m_drm->set_drmProp(CONNECTOR, "UPDATE", DRM_MODE_OBJECT_CONNECTOR, 1, nullptr);
  EXPECT_EQ((Values{{"10 UPDATE", 1}}), g_legacy);
}
