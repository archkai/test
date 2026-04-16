#pragma once
#include "types.h"
#include <vector>

namespace zcarve {
namespace zfs {

struct RaidZChunk {
  uint32_t dev_idx;      // 该切片落在哪个实际物理盘 (列)
  uint64_t offset_bytes; // 该盘上的字节偏移量
  uint64_t size_bytes;   // 切片大小
  bool is_parity;        // 是否是校验位切片 (P/Q/R)
  uint8_t parity_idx;    // 校验块索引: 0=P, 1=Q, 2=R (仅 is_parity=true 时有效)
};

class RaidZMap {
public:
  static std::vector<RaidZChunk> Calculate(uint64_t logical_offset_bytes,
                                           uint64_t logical_asize_bytes,
                                           uint32_t dcols, uint32_t ashift = 9,
                                           uint32_t nparity = 1);

  static uint8_t GfMul2(uint8_t x);
  static uint8_t GfMul4(uint8_t x);
  static uint8_t GfMul(uint8_t a, uint8_t b);
  static void RaidZRecover(const std::vector<RaidZChunk> &chunks,
                           const std::vector<std::vector<uint8_t>> &col_data,
                           const std::vector<bool> &col_valid,
                           std::vector<uint8_t> &output_data);
};

} // namespace zfs
} // namespace zcarve
