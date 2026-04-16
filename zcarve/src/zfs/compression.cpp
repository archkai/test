#include "compression.h"
#include <iostream>

// 第三方压缩库
#include <lz4.h>
#include <zstd.h>

namespace zcarve {
namespace zfs {

disk::Result<std::vector<uint8_t>, disk::DriveError>
Compression::Decompress(CompressAlgo algo,
                        const std::vector<uint8_t> &input_data,
                        uint32_t logical_size) {
  using Ret = disk::Result<std::vector<uint8_t>, disk::DriveError>;

  // 1. 无压缩 (或算法为Off)
  if (algo == CompressAlgo::kOff || input_data.size() == logical_size) {
    return input_data;
  }

  // 准备输出缓冲区
  std::vector<uint8_t> output(logical_size);

  auto try_lz4 = [&]() -> bool {
    if (input_data.size() <= 4)
      return false;
    const char *src_ptr = reinterpret_cast<const char *>(input_data.data() + 4);
    int src_size = static_cast<int>(input_data.size() - 4);
    char *dst_ptr = reinterpret_cast<char *>(output.data());
    int dst_size = static_cast<int>(logical_size);
    int result = LZ4_decompress_safe(src_ptr, dst_ptr, src_size, dst_size);
    return result >= 0 && result == dst_size;
  };

  auto try_zstd = [&]() -> bool {
    size_t result = ZSTD_decompress(output.data(), logical_size,
                                    input_data.data(), input_data.size());
    return !ZSTD_isError(result) && result == logical_size;
  };

  switch (algo) {
  case CompressAlgo::kInherit:
  case CompressAlgo::kOn:
    if (try_lz4() || try_zstd()) {
      break;
    }
    if (input_data.size() == logical_size) {
      return input_data;
    }
    return Ret::Err(disk::DriveError::kReadFailed);

  case CompressAlgo::kLz4:
    if (!try_lz4()) {
      return Ret::Err(disk::DriveError::kReadFailed);
    }
    break;

  case CompressAlgo::kZstd:
    if (!try_zstd()) {
      return Ret::Err(disk::DriveError::kReadFailed);
    }
    break;

  default:
    std::cerr << "[!] 警告: 未支持的压缩算法 ID: " << static_cast<int>(algo)
              << "\n";
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  return output;
}

} // namespace zfs
} // namespace zcarve
