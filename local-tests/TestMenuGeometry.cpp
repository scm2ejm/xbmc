// The parts of the 4K menu patches that only calculate: the plain inside of a mask, the split of a picture, the coordinates of the
// flat texture, and the rotation of the three screen buffers (checked against a model of the display with flips that fail).
#include "guilib/TextureMask.h"
#include "windowing/amlogic/AMLBufferRotation.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::GUILIB::TEXTUREMASK;
using KODI::WINDOWING::AML::CAMLBufferRotation;

namespace
{
constexpr uint32_t WHITE = 0xffffffff;

//! White with round corners, transparent outside, in rows that are longer than the picture
std::vector<uint32_t> RoundMask(int stride, int width, int height, double radius)
{
  std::vector<uint32_t> p(stride * height, 0x12345678);
  for (int y = 0; y < height; y++)
    for (int x = 0; x < width; x++)
    {
      const double dx = std::max({radius - x - 0.5, x + 0.5 - (width - radius), 0.0});
      const double dy = std::max({radius - y - 0.5, y + 0.5 - (height - radius), 0.0});
      const double a = std::clamp(radius - std::hypot(dx, dy) + 0.5, 0.0, 1.0);
      p[y * stride + x] = static_cast<uint32_t>(a * 255) << 24 | 0xffffff;
    }
  return p;
}
} // namespace

TEST(TestTextureMask, PlainAreaHasOnlyWhiteAlsoWithLinearFilter)
{
  for (const auto& [w, h, r] : {std::array{200, 300, 20}, {300, 200, 40}, {64, 64, 12}, {101, 77, 9}})
  {
    const auto p = RoundMask(w + 8, w, h, r);
    const CRect a = FindPlainArea(p.data(), w + 8, w, h);
    ASSERT_FALSE(a.IsEmpty()) << w << "x" << h;
    ASSERT_GT(a.Width() * a.Height(), 0.25 * w * h);
    for (int y = static_cast<int>(a.y1) - 1; y <= static_cast<int>(a.y2); y++)
      for (int x = static_cast<int>(a.x1) - 1; x <= static_cast<int>(a.x2); x++)
        ASSERT_EQ(WHITE, p[y * (w + 8) + x]) << x << "," << y;
  }
}

TEST(TestTextureMask, NoPlainAreaInOtherPictures)
{
  std::vector<uint32_t> p(100 * 100, WHITE);
  EXPECT_FALSE(FindPlainArea(p.data(), 100, 100, 100).IsEmpty());
  p[50 * 100 + 50] = 0xfffffffe; // one pixel in the middle
  EXPECT_TRUE(FindPlainArea(p.data(), 100, 100, 100).IsEmpty());
  std::fill(p.begin(), p.end(), 0x80ffffff);
  EXPECT_TRUE(FindPlainArea(p.data(), 100, 100, 100).IsEmpty());
  EXPECT_TRUE(FindPlainArea(p.data(), 100, 0, 0).IsEmpty());
  std::fill(p.begin(), p.end(), WHITE);
  for (int size = 1; size < 5; size++)
    EXPECT_TRUE(FindPlainArea(p.data(), 100, size, size).IsEmpty()) << size;
}

TEST(TestTextureMask, PartsCoverEveryPixelOnce)
{
  std::mt19937 random(1);
  auto number = [&](double a, double b) { return static_cast<float>(std::uniform_real_distribution<double>(a, b)(random)); };
  int split = 0;
  for (int n = 0; n < 2000; n++)
  {
    const int w = 1 + random() % 90, h = 1 + random() % 90;
    const CRect mask(number(0, 0.4), number(0, 0.4), number(0.5, 1), number(0.5, 1)); // clipped now and then
    const float inset = number(0.01, 0.3);
    const CRect plain(inset, inset, 1 - inset, 1 - inset);
    const auto quad = Split(w, h, mask, plain);
    if (!quad)
      continue;
    split++;
    std::vector<int> drawn(w * h);
    auto draw = [&](const CRect& r)
    {
      for (float v : {r.x1, r.y1, r.x2, r.y2})
        EXPECT_EQ(v, std::floor(v));
      for (int y = r.y1; y < r.y2; y++)
        for (int x = r.x1; x < r.x2; x++)
          drawn.at(y * w + x)++;
    };
    for (const CRect& r : quad->masked)
      draw(r);
    draw(quad->plain);
    ASSERT_EQ(w * h, std::count(drawn.begin(), drawn.end(), 1)) << w << "x" << h;
    // the mask is plain over the whole plain part
    const CRect& q = quad->plain;
    EXPECT_GE(mask.x1 + q.x1 / w * mask.Width(), plain.x1 - 1e-4);
    EXPECT_LE(mask.x1 + q.x2 / w * mask.Width(), plain.x2 + 1e-4);
    EXPECT_GE(mask.y1 + q.y1 / h * mask.Height(), plain.y1 - 1e-4);
    EXPECT_LE(mask.y1 + q.y2 / h * mask.Height(), plain.y2 + 1e-4);
  }
  EXPECT_GT(split, 1000);
}

TEST(TestTextureMask, NothingToSplit)
{
  const CRect plain(0.2f, 0.2f, 0.8f, 0.8f);
  EXPECT_FALSE(Split(100, 100, CRect(0, 0, 1, 1), CRect()));
  EXPECT_FALSE(Split(100, 100, CRect(1, 0, 0, 1), plain)); // mirrored
  EXPECT_FALSE(Split(100, 100, CRect(0, 1, 1, 0), plain));
  EXPECT_FALSE(Split(0, 100, CRect(0, 0, 1, 1), plain));
  EXPECT_FALSE(Split(100, 100, CRect(0, 0, 0.1f, 1), plain)); // only the edge can be seen
}

TEST(TestTextureMask, CoordinatesOfAPart)
{
  // a picture 200 wide in a box 100 wide: its middle half can be seen
  const CRect vertex(-50, 0, 150, 100);
  const CRect part = GetVisiblePart(vertex, CRect(0, 0, 100, 100), CPoint(0.8f, 1), CPoint(0.1f, 0));
  EXPECT_NEAR(0.3, part.x1, 1e-6);
  EXPECT_NEAR(0.7, part.x2, 1e-6);
  EXPECT_NEAR(0, part.y1, 1e-6);
  EXPECT_NEAR(1, part.y2, 1e-6);
  const CRect all = GetCoordsInPart(part, part);
  EXPECT_NEAR(0, all.x1, 1e-6);
  EXPECT_NEAR(1, all.x2, 1e-6);
  const CRect left = GetCoordsInPart(CRect(0.3f, 0, 0.5f, 0.25f), part);
  EXPECT_NEAR(0.5, left.x2, 1e-6);
  EXPECT_NEAR(0.25, left.y2, 1e-6);
}

TEST(TestTextureMask, SamePart)
{
  const CRect part(0.25f, 0, 0.75f, 1); // half of a picture on 1000x500 pixels: a pixel is 0.0005 and 0.002
  EXPECT_TRUE(IsSamePart(part, part, 1000, 500));
  EXPECT_TRUE(IsSamePart(CRect(0.2501f, 0.0004f, 0.7499f, 1), part, 1000, 500));
  EXPECT_FALSE(IsSamePart(CRect(0.2502f, 0, 0.75f, 1), part, 1000, 500));
  EXPECT_FALSE(IsSamePart(CRect(0.25f, 0, 0.7498f, 1), part, 1000, 500));
  EXPECT_FALSE(IsSamePart(CRect(0.25f, 0.0006f, 0.75f, 1), part, 1000, 500));
  EXPECT_FALSE(IsSamePart(CRect(0.25f, 0, 0.75f, 0.9994f), part, 1000, 500));
  EXPECT_FALSE(IsSamePart(part, part, 0, 0)); // of a texture that was taken away
}

TEST(TestBufferRotation, RestartForgetsFailures)
{
  CAMLBufferRotation rotation;
  rotation.Shown();
  for (unsigned int i = 0; i < CAMLBufferRotation::MAX_FAILURES; i++)
    rotation.NotShown();
  EXPECT_EQ(1, rotation.Age());
  rotation.Restart(); // the buffers are used for a new window
  EXPECT_EQ(0, rotation.Age());
  EXPECT_EQ(1u, rotation.Current());
}

//! failures in 1000 flips
class TestBufferRotationModel : public ::testing::TestWithParam<int>
{
};

TEST_P(TestBufferRotationModel, AgeIsRightAndTheScreenIsLeftAlone)
{
  std::mt19937 random(2);
  CAMLBufferRotation rotation;
  std::array<int, CAMLBufferRotation::COUNT> drawn;
  drawn.fill(-1);
  int onScreen = -1, pending = -1, known = 0;
  for (int frame = 0; frame < 20000; frame++)
  {
    const int current = rotation.Current();
    ASSERT_NE(onScreen, current) << frame;
    ASSERT_NE(pending, current) << frame;
    if (const int age = rotation.Age())
    {
      ASSERT_EQ(frame - drawn[current], age) << frame;
      known++;
    }
    drawn[current] = frame;
    // the window system waits for the flip before this one, then commits
    if (pending != -1)
      onScreen = pending;
    pending = -1;
    if (static_cast<int>(random() % 1000) < GetParam())
      rotation.NotShown();
    else
    {
      pending = current;
      rotation.Shown();
    }
  }
  if (GetParam() < 100)
    EXPECT_GT(known, 10000);
}
INSTANTIATE_TEST_SUITE_P(Failures, TestBufferRotationModel, ::testing::Values(0, 10, 90, 500, 1000));
