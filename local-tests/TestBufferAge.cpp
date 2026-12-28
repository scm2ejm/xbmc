// Runs the real GetBufferAge of CEGLContextUtils (GBM, Wayland) and of CGLContextEGL (X11) with a replaced eglQuerySurface.
// build.sh fills uninitialised variables with a pattern, so that using one is not a matter of luck.
// before the headers of X11, which define None and Bool
#include <gtest/gtest.h>

#include "Fakes.h"
#include "utils/EGLUtils.h"
#include "windowing/X11/GLContextEGL.h"

#include <cstring>
#include <memory>

namespace
{
EGLBoolean g_result;
EGLint g_age;
EGLint g_asked;
} // namespace

extern "C" EGLBoolean __wrap_eglQuerySurface(EGLDisplay, EGLSurface, EGLint attribute, EGLint* value)
{
  g_asked = attribute;
  if (g_result)
    *value = g_age; // a failed query leaves the value alone
  return g_result;
}

class TestBufferAge : public ::testing::Test
{
protected:
  int Age(bool partialUpdate, bool bufferAge)
  {
    CEGLContextUtils egl;
    egl.m_partialUpdateSupport = partialUpdate;
    egl.m_bufferAgeSupport = bufferAge;
    return egl.GetBufferAge();
  }
  int AgeX11()
  {
    // only the members that hold the display and the surface are used, so no X server is needed
    alignas(CGLContextEGL) char memory[sizeof(CGLContextEGL)];
    std::memset(memory, 0, sizeof(memory));
    return reinterpret_cast<CGLContextEGL*>(memory)->CGLContextEGL::GetBufferAge();
  }
};

TEST_F(TestBufferAge, FailedQueryMeansUndefinedContent)
{
  g_result = EGL_FALSE;
  EXPECT_EQ(0, Age(true, false));
  EXPECT_EQ(0, Age(false, true));
  EXPECT_EQ(0, Age(true, true));
}

TEST_F(TestBufferAge, FailedQueryMeansUndefinedContentX11)
{
  g_result = EGL_FALSE;
  EXPECT_EQ(0, AgeX11());
}

TEST_F(TestBufferAge, AgeOfTheSurfaceIsReturned)
{
  g_result = EGL_TRUE;
  for (g_age = 0; g_age < 5; g_age++)
  {
    EXPECT_EQ(g_age, Age(true, false));
    EXPECT_EQ(EGL_BUFFER_AGE_KHR, g_asked);
    EXPECT_EQ(g_age, Age(false, true));
    EXPECT_EQ(EGL_BUFFER_AGE_EXT, g_asked);
    EXPECT_EQ(g_age, AgeX11());
  }
}

TEST_F(TestBufferAge, FixedAgeWithoutTheExtensions)
{
  g_asked = 0;
  EXPECT_EQ(2, Age(false, false));
  EXPECT_EQ(0, g_asked);
}
