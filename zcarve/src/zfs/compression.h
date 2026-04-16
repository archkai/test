#pragma once
/**
 * @file compression.h
 * @brief ZFS 数据解压缩模块
 *
 * 目前支持：
 * - OFF (无压缩)
 * - LZ4
 * - ZSTD
 *
 * 后续可扩展支持 LZJB, ZLE, GZIP 等。
 */

#include "../disk/physical_drive.h" // 复用 Result 错误类型
#include <cstdint>
#include <optional>
#include <vector>


namespace zcarve {
namespace zfs {

enum class CompressAlgo : uint8_t {
  kInherit = 0,
  kOn = 1,
  kOff = 2,
  kLzjb = 3,
  kEmpty = 4,
  kGzip1 = 5,
  kGzip2 = 6,
  kGzip3 = 7,
  kGzip4 = 8,
  kGzip5 = 9,
  kGzip6 = 10,
  kGzip7 = 11,
  kGzip8 = 12,
  kGzip9 = 13,
  kZle = 14,
  kLz4 = 15,
  kZstd = 16,
};

class Compression {
public:
  /**
   * @brief 解压 ZFS 数据块
   * @param algo        压缩算法
   * @param input_data  压缩前的原始数据
   * @param logical_size 解压缩后的目标大小 (LSIZE)
   * @return 成功返回解压后的数据，大小必定等于 logical_size
   */
  static disk::Result<std::vector<uint8_t>, disk::DriveError>
  Decompress(CompressAlgo algo, const std::vector<uint8_t> &input_data,
             uint32_t logical_size);
};

} // namespace zfs
} // namespace zcarve
