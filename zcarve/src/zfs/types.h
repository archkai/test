#pragma once
/**
 * @file types.h
 * @brief ZFS 磁盘数据结构定义
 *
 * 所有结构体严格按照 OpenZFS 的 On-Disk 格式定义，
 * 字段顺序和大小必须与磁盘逐字节匹配。
 * 
 * 参考来源:
 *   - ZFS On-Disk Specification (Sun Microsystems)
 *   - OpenZFS: include/sys/spa.h, include/sys/vdev_impl.h
 */

#include <cstdint>
#include <cstring>
#include <array>

namespace zcarve {
namespace zfs {

// ============================================================
// 基础常量定义
// ============================================================

/// ZFS Uberblock 魔法数 (小端序存储值为 0x00bab10c)
constexpr uint64_t kUbMagic = 0x00bab10c;

/// Vdev Label 的大小：256 KB
constexpr uint32_t kVdevLabelSize = 256 * 1024;

/// 每块磁盘有 4 个 Vdev Label (L0, L1 在开头; L2, L3 在结尾)
constexpr uint32_t kVdevLabelCount = 4;

/// Boot Block 区域大小：3.5 MB (位于前两个 Label 和 Uberblock 数组之间)
constexpr uint32_t kBootBlockSize = 3584 * 1024;

/// Uberblock 数组在 Vdev Label 内部的偏移量（相对于 Label 起始）：128 KB
constexpr uint32_t kUberblockOffset = 128 * 1024;

/// 单个 Uberblock 的大小：1 KB (默认值, ashift=9 时)
constexpr uint32_t kUberblockSize = 1024;

/// 每个 Vdev Label 中的 Uberblock 数量：128
constexpr uint32_t kUberblockCount = 128;

/// 磁盘默认扇区大小
constexpr uint32_t kDefaultSectorSize = 512;

/// ZFS 块指针中嵌入式校验和数组的长度
constexpr uint32_t kChecksumWords = 4;

// ============================================================
// ZFS 校验和 (ZIO Checksum)
// ============================================================

/// ZFS 校验和值 (256 位, 4 个 64 位字)
struct ZioChecksum {
    uint64_t words[kChecksumWords];

    bool operator==(const ZioChecksum& other) const {
        return std::memcmp(words, other.words, sizeof(words)) == 0;
    }

    bool IsZero() const {
        for (auto w : words) {
            if (w != 0) return false;
        }
        return true;
    }
};

// ============================================================
// DVA (Data Virtual Address): 数据虚拟地址
// ============================================================

/// DVA 占用 128 位 (16 字节)
struct Dva {
    uint64_t word[2];

    /// 获取 vdev ID
    uint32_t GetVdev() const { return static_cast<uint32_t>(word[0] >> 32); }

    /// 获取 GRID (目前保留)
    uint8_t GetGrid() const { return static_cast<uint8_t>((word[0] >> 24) & 0xFF); }

    /// 获取 asize (分配大小, 单位: 512 字节扇区)
    uint32_t GetAsize() const { return static_cast<uint32_t>(word[0] & 0x00FFFFFF); }

    /// 获取偏移量 (单位: 512 字节扇区)
    uint64_t GetOffset() const { return word[1] & 0x7FFFFFFFFFFFFFFF; }

    /// 是否为 Gang Block
    bool IsGang() const { return (word[1] >> 63) & 1; }
};

// ============================================================
// Block Pointer (块指针): ZFS 的核心数据引用结构
// ============================================================

/// 块指针占用 128 字节
struct BlockPointer {
    Dva         dva[3];                // 3 份 DVA 副本 (48 字节)
    uint64_t    prop;                  // 属性字段 (8 字节)
    uint64_t    pad[2];               // 填充 (16 字节)
    uint64_t    phys_birth;           // 物理出生事务组号 (8 字节)
    uint64_t    birth;                // 逻辑出生事务组号 (8 字节)
    uint64_t    fill;                 // 填充计数 (8 字节)
    ZioChecksum cksum;                // 校验和 (32 字节)

    /// 获取逻辑大小 (LSIZE), 单位: 字节
    uint32_t GetLsize() const {
        return (static_cast<uint32_t>((prop >> 0) & 0xFFFF) + 1) << 9;
    }

    /// 获取物理大小 (PSIZE), 单位: 字节
    uint32_t GetPsize() const {
        return (static_cast<uint32_t>((prop >> 16) & 0xFFFF) + 1) << 9;
    }

    /// 获取压缩算法类型
    uint8_t GetCompression() const {
        return static_cast<uint8_t>((prop >> 32) & 0x7F);
    }

    /// 获取校验和类型
    uint8_t GetChecksumType() const {
        return static_cast<uint8_t>((prop >> 40) & 0xFF);
    }

    /// 获取对象类型
    uint8_t GetType() const {
        return static_cast<uint8_t>((prop >> 48) & 0xFF);
    }

    /// 获取间接层级
    uint8_t GetLevel() const {
        return static_cast<uint8_t>((prop >> 56) & 0x7F);
    }

    /// 是否为嵌入式块指针
    bool IsEmbedded() const { return (prop >> 39) & 1; }

    /// 是否为空洞 (全0)
    bool IsHole() const {
        return dva[0].word[0] == 0 && dva[0].word[1] == 0 &&
               dva[1].word[0] == 0 && dva[1].word[1] == 0 &&
               dva[2].word[0] == 0 && dva[2].word[1] == 0;
    }
};

static_assert(sizeof(BlockPointer) == 128, "BlockPointer 必须严格为 128 字节");

// ============================================================
// Uberblock (超级块): ZFS 存储池的根入口
// ============================================================

/// Uberblock 至少 1024 字节 (ashift=9 时)
struct Uberblock {
    uint64_t        ub_magic;              // 魔法数: 0x00bab10c
    uint64_t        ub_version;            // SPA 版本号
    uint64_t        ub_txg;                // 事务组号 (越大越新)
    uint64_t        ub_guid_sum;           // 所有磁盘 GUID 之和
    uint64_t        ub_timestamp;          // UTC 时间戳 (秒)
    BlockPointer    ub_rootbp;             // 指向 MOS (Meta-Object Set) 的根块指针

    /// 检查魔法数是否匹配
    bool HasValidMagic() const { return ub_magic == kUbMagic; }
};

// ============================================================
// Vdev Label 的 NV-List 头部 (用于解析磁盘标签中的名值对列表)
// ============================================================

/// NV-List 编码类型
enum class NvEncoding : uint8_t {
    kNative = 0,
    kXdr = 1,
};

// ============================================================
// ZFS 压缩算法编号
// ============================================================
enum class ZfsCompression : uint8_t {
    kInherit    = 0,
    kOn         = 1,    // 默认 (等同于 LZ4)
    kOff        = 2,
    kLzjb       = 3,
    kEmpty      = 4,
    kGzip1      = 5,
    kGzip2      = 6,
    kGzip3      = 7,
    kGzip4      = 8,
    kGzip5      = 9,
    kGzip6      = 10,
    kGzip7      = 11,
    kGzip8      = 12,
    kGzip9      = 13,
    kZle        = 14,
    kLz4        = 15,
    kZstd       = 16,
};

// ============================================================
// ZFS 校验和类型编号
// ============================================================
enum class ZfsChecksumType : uint8_t {
    kInherit    = 0,
    kOn         = 1,
    kOff        = 2,
    kLabel      = 3,
    kGangHeader = 4,
    kZilog      = 5,
    kFletcher2  = 6,
    kFletcher4  = 7,
    kSha256     = 8,
    kZilog2     = 9,
    kNoparity   = 10,
    kSha512     = 11,
    kSkein      = 12,
    kEdonr      = 13,
    kBlake3     = 14,
};

} // namespace zfs
} // namespace zcarve
