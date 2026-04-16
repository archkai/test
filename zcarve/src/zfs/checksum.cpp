/**
 * @file checksum.cpp
/**
 * @file checksum.cpp
 * @brief ZFS Fletcher-2 / Fletcher-4 校验和算法实现
 *
 * 移植自 OpenZFS 源码: module/zfs/zio_checksum.c
 * 这两个算法是 ZFS 用于 Vdev Label 数据完整性验证的核心算法。
 */

#include "checksum.h"
#include <cassert>
#include <iostream>

namespace zcarve {
namespace zfs {

static uint64_t ByteSwap64(uint64_t x) {
  return ((x & 0x00000000000000FFULL) << 56) |
         ((x & 0x000000000000FF00ULL) << 40) |
         ((x & 0x0000000000FF0000ULL) << 24) |
         ((x & 0x00000000FF000000ULL) << 8) |
         ((x & 0x000000FF00000000ULL) >> 8) |
         ((x & 0x0000FF0000000000ULL) >> 24) |
         ((x & 0x00FF000000000000ULL) >> 40) |
         ((x & 0xFF00000000000000ULL) >> 56);
}

// ============================================================
// Fletcher-2 校验和
// ============================================================
ZioChecksum Fletcher2(const uint8_t *data, size_t size) {
  assert(size % 8 == 0 && "Fletcher-2 要求输入大小是 8 的倍数");

  uint64_t a0 = 0, b0 = 0, a1 = 0, b1 = 0;
  const uint64_t *ip = reinterpret_cast<const uint64_t *>(data);
  const uint64_t *end = ip + (size / sizeof(uint64_t));

  // 每次处理两个 uint64_t (16 字节)
  for (; ip < end; ip += 2) {
    a0 += ip[0];
    a1 += ip[1];
    b0 += a0;
    b1 += a1;
  }

  ZioChecksum result{};
  result.words[0] = a0;
  result.words[1] = a1;
  result.words[2] = b0;
  result.words[3] = b1;
  return result;
}

// ============================================================
// Fletcher-4 校验和
// ============================================================
ZioChecksum Fletcher4(const uint8_t *data, size_t size) {
  assert(size % 4 == 0 && "Fletcher-4 要求输入大小是 4 的倍数");

  uint64_t a = 0, b = 0, c = 0, d = 0;
  const uint32_t *ip = reinterpret_cast<const uint32_t *>(data);
  const uint32_t *end = ip + (size / sizeof(uint32_t));

  for (; ip < end; ++ip) {
    a += *ip;
    b += a;
    c += b;
    d += c;
  }

  ZioChecksum result{};
  result.words[0] = a;
  result.words[1] = b;
  result.words[2] = c;
  result.words[3] = d;
  return result;
}

// ============================================================
// 通用校验和验证
// ============================================================
bool VerifyChecksum(const uint8_t *data, size_t size,
                    const ZioChecksum &expected,
                    ZfsChecksumType checksum_type) {

  ZioChecksum computed{};

  switch (checksum_type) {
  case ZfsChecksumType::kFletcher2:
    computed = Fletcher2(data, size);
    break;

  case ZfsChecksumType::kFletcher4:
    computed = Fletcher4(data, size);
    break;

  case ZfsChecksumType::kSha256:
    // TODO: 第二阶段集成 OpenSSL SHA-256
    std::cerr << "[Checksum] SHA-256 not implemented. Skipping verification "
                 "(risky).\n";
    return true;

  case ZfsChecksumType::kBlake3:
    // TODO: 后续版本支持
    std::cerr << "[Checksum] BLAKE3 not implemented. Skipping verification "
                 "(risky).\n";
    return true;

  case ZfsChecksumType::kOff:
  case ZfsChecksumType::kNoparity:
    // 无校验：直接通过
    return true;

  default:
    // 不支持的校验和类型，暂时跳过验证
    std::cerr << "[Checksum] Unknown type. Skipping verification (risky).\n";
    return true;
  }

  if (computed == expected) {
    return true;
  }

  ZioChecksum swapped_expected{};
  swapped_expected.words[0] = ByteSwap64(expected.words[0]);
  swapped_expected.words[1] = ByteSwap64(expected.words[1]);
  swapped_expected.words[2] = ByteSwap64(expected.words[2]);
  swapped_expected.words[3] = ByteSwap64(expected.words[3]);
  return computed == swapped_expected;
}

} // namespace zfs
} // namespace zcarve
