// The game's own log2f: the same answer on every PC.
//
// The recompiled code calls log2f for the Xbox instruction vlogefp (252 places). It is the only maths
// function the game code takes from Windows. Windows picks a version by processor and may change it in
// an update, and online play needs both PCs to compute exactly the same match: one different last bit
// puts them out of step. This one uses only +, -, * and / on doubles, which IEEE 754 defines to the
// last bit, so it can't differ.
//
// How it takes over: the calls go through the import pointer __imp_log2f. Defining that pointer here
// makes the linker use it instead of the one from the Windows library. This file must be compiled
// without link-time optimization (CMakeLists.txt), so that the pointer is there when the linker looks.

#include <bit>
#include <cstdint>

#pragma STDC FP_CONTRACT OFF

extern "C" float nhl_fixed_log2f(float x) {
  uint32_t u = std::bit_cast<uint32_t>(x);
  if ((u & 0x7FFFFFFFu) > 0x7F800000u) return std::bit_cast<float>(u | 0x00400000u);  // not a number
  if ((u & 0x7FFFFFFFu) == 0) return std::bit_cast<float>(0xFF800000u);               // 0: -infinity
  if (u & 0x80000000u) return std::bit_cast<float>(0x7FC00000u);                       // negative
  if (u == 0x7F800000u) return x;                                                      // infinity

  // x = 2^e * m with m between sqrt(1/2) and sqrt(2)
  int e = -127;
  if (u < 0x00800000u) {  // a tiny number without the usual leading 1: shift it up first
    const int shift = std::countl_zero(u) - 8;
    u <<= shift;
    e -= shift - 1;
    u &= 0x007FFFFFu;
  } else {
    e += static_cast<int>(u >> 23);
  }
  uint32_t mant = (u & 0x007FFFFFu) | 0x3F800000u;
  if (mant > 0x3FB504F3u) {
    mant -= 0x00800000u;
    e++;
  }
  const double m = static_cast<double>(std::bit_cast<float>(mant));
  // log2(m) = 2/ln(2) * (s + s^3/3 + s^5/5 + ...), s = (m-1)/(m+1)
  const double s = (m - 1.0) / (m + 1.0);
  const double z = s * s;
  double p = 1.0 / 19.0;
  p = p * z + 1.0 / 17.0;
  p = p * z + 1.0 / 15.0;
  p = p * z + 1.0 / 13.0;
  p = p * z + 1.0 / 11.0;
  p = p * z + 1.0 / 9.0;
  p = p * z + 1.0 / 7.0;
  p = p * z + 1.0 / 5.0;
  p = p * z + 1.0 / 3.0;
  p = p * z + 1.0;
  return static_cast<float>(static_cast<double>(e) + 2.8853900817779268 * s * p);
}

extern "C" {
extern float (*const __imp_log2f)(float);
float (*const __imp_log2f)(float) = &nhl_fixed_log2f;
}
