/*
 *  Copyright (C) 2026 Team CoreELEC
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
namespace WINDOWING
{
namespace AML
{

/*!
 * \brief Which of three buffers is drawn next
 *
 * One buffer is on the screen, one waits for the next vsync and one is drawn. This holds as long
 * as a flip is only committed after the flip before it has reached the screen.
 */
class CAMLBufferRotation
{
public:
  static constexpr unsigned int COUNT = 3;
  //! That many failures in a row are not worth another try with the same picture
  static constexpr unsigned int MAX_FAILURES = 10;

  //! Index of the buffer to draw into
  unsigned int Current() const { return m_current; }

  //! Number of frames since the current buffer was drawn, 0 if that is not known
  int Age() const
  {
    // the last frame is still in the buffer; an unknown age would draw it again and again
    if (HasGivenUp())
      return 1;

    return m_shown >= COUNT ? static_cast<int>(COUNT) : 0;
  }

  unsigned int GetFailures() const { return m_failures; }
  bool HasGivenUp() const { return m_failures >= MAX_FAILURES; }

  //! The current buffer is on its way to the screen: go on to the next one
  void Shown()
  {
    m_current = (m_current + 1) % COUNT;
    if (m_shown < COUNT)
      ++m_shown;
    m_failures = 0;
  }

  /*!
   * \brief The current buffer didn't get to the screen
   *
   * It is drawn again, as the other two are still in use. They missed one frame more than usual,
   * so no age is known until each buffer has been drawn and shown once more.
   */
  void NotShown()
  {
    m_shown = 0;
    ++m_failures;
  }

  //! Start again with the current buffer, whatever is in the buffers
  void Restart()
  {
    m_shown = 0;
    m_failures = 0;
  }

  void Reset()
  {
    m_current = 0;
    Restart();
  }

private:
  unsigned int m_current{0};
  unsigned int m_shown{0}; ///< buffers shown in a row, up to COUNT
  unsigned int m_failures{0}; ///< failures in a row
};

} // namespace AML
} // namespace WINDOWING
} // namespace KODI
