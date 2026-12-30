// The frame headers must compile after system headers that define ordinary words as macros. The standard headers come
// first, because they are not protected against these macros either.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// X11/X.h and X11/Xlib.h
#undef Above
#undef Always
#undef Below
#undef Bool
#undef Complex
#undef CursorShape
#undef Expose
#undef False
#undef None
#undef Status
#undef Success
#undef True
#undef Unsorted
#define Above 0
#define Always 2
#define Below 1
#define Bool int
#define Complex 0
#define CursorShape 0
#define Expose 12
#define False 0
#define None 0L
#define Status int
#define Success 0
#define True 1
#define Unsorted 0

// windows.h and the headers that it includes
#undef DELETE
#undef ERROR
#undef IN
#undef OUT
#undef far
#undef interface
#undef max
#undef min
#undef near
#undef small
#define DELETE 0x00010000L
#define ERROR 0
#define IN
#define OUT
#define far
#define interface struct
#define max(a, b) (((a) > (b)) ? (a) : (b))
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define near
#define small char

#include <GraphicsEngine/GraphicsFrame.h>

static_assert(static_cast<int>(GraphicsFrameError::NoError) == 0);
static_assert(static_cast<int>(GraphicsClock::NoClock) == 0);
static_assert(static_cast<int>(GraphicsDistortionModel::NoDistortion) == 1);
