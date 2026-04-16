#pragma once
/**
 * @file checksum.h
 * @brief ZFS 校验和算法接口
 *
 * 实现 ZFS 使用的 Fletcher2 和 Fletcher4 校验和算法。
 * 这两种算法是 ZFS 在 Vdev Label 和元数据中默认使用的校验和。
 *
 * 参考来源:
 *   - OpenZFS: module/zfs/zio_checksum.c
 *   - OpenZFS: include/zfs/zio_checksum.h
 */

#include "types.h"

namespace zcarve {
namespace zfs {

/**
 * @brief 计算 Fletcher-2 校验和
 * @param data   数据缓冲区
 * @param size   数据大小 (字节, 必须是 8 的倍数)
 * @return 256 位校验和
 */
ZioChecksum Fletcher2(const uint8_t *data, size_t size);

/**
 * @brief 计算 Fletcher-4 校验和
 * @param data   数据缓冲区
 * @param size   数据大小 (字节, 必须是 4 的倍数)
 * @return 256 位校验和
 *
 * @note Fletcher-4 是 ZFS Vdev Label 区域的默认校验和算法，
 *       在扫描 Uberblock 和 Label NVList 时必须使用此算法验证。
 */
ZioChecksum Fletcher4(const uint8_t *data, size_t size);

/**
 * @brief 验证数据块的校验和
 * @param data           数据缓冲区
 * @param size           数据大小
 * @param expected       期望的校验和值
 * @param checksum_type  校验和类型
 * @return 校验和是否匹配
 */
bool VerifyChecksum(const uint8_t *data, size_t size,
                    const ZioChecksum &expected, ZfsChecksumType checksum_type);

} // namespace zfs
} // namespace zcarve
