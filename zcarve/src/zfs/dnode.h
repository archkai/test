#pragma once
/**
 * @file dnode.h
 * @brief ZFS 核心对象节点 (DNode) 及 ObjSet 定义
 *
 * DNode 是 ZFS 中的基本文件描述符，类似于 ext4 的 inode。
 * ObjSet 是存放一系列 DNode 的容器。
 */

#include "types.h"
#include <vector>

namespace zcarve {
namespace zfs {

// ============================================================
// 对象类型枚举 (dmu_object_type)
// ============================================================
enum class ObjectType : uint8_t {
  kNone = 0,
  kObjSet = 1,   // 对象集
  kZapMicro = 4, // 微型 ZAP 哈希表
  kZapFat = 5,   // 巨型 ZAP 哈希表
  kDNode = 14,   // DNode 数组
  kObjSetDir = 15,
  kPlainFile = 19,    // 普通文件数据
  kDirectory = 20,    // ZFS 目录 (其本质也是 ZAP)
  kSaMasterNode = 24, // 系统属性主节点
  kSaAttrRegistration = 25,
  kSaAttrLayouts = 26,
};

// ============================================================
// DNode 物理结构
// ============================================================
#pragma pack(push, 1)

struct DNodePhys {
  uint8_t dn_type;          // 对象类型 (ObjectType)
  uint8_t dn_indblkshift;   // log2(间接块大小，为 0 时表示无间接块)
  uint8_t dn_nlevels;       // 树深度 (1 = DNode直接指向数据)
  uint8_t dn_nblkptr;       // 块指针数量 (包含在结构体中的数量, 一般为 1~3)
  uint8_t dn_bonustype;     // bonus 区的类型
  uint8_t dn_checksum;      // 校验和算法
  uint8_t dn_compress;      // 压缩算法
  uint8_t dn_flags;         // 标志位
  uint16_t dn_datablkszsec; // 数据块大小 (单位: 512B扇区)
  uint16_t dn_bonuslen;     // bonus 区长度
  uint8_t dn_extra_slots;   // 占据多少个额外的 DNode 插槽 (1插槽=512B)
  uint8_t dn_pad2[3];
  uint64_t dn_maxblkid; // 最大的块ID
  uint64_t dn_used;     // 已使用字节数
  uint64_t dn_pad3[4];  // 填充 (32 字节)

  // 数据块指针区: 最大支持 3 个块指针 (384 字节)
  BlockPointer dn_blkptr[3];

  // Bonus 区: 用于存储轻量级微属性，最大 64 字节
  // (512 - 64 - 384 = 64)
  uint8_t dn_bonus[64];

  // 获取数据块以字节为单位的大小
  uint32_t GetBlockSize() const { return dn_datablkszsec << 9; }
};
static_assert(sizeof(DNodePhys) == 512, "DNode 必须严格等于 512 字节");

// ============================================================
// Object Set 物理结构
// ============================================================
struct ObjSetPhys {
  DNodePhys os_meta_dnode; // 自身的元数据 DNode
  uint64_t os_zil_header[16];
  uint64_t os_type;
  uint64_t os_flags;
  uint8_t os_pad[368]; // 补充到 1024 字节或以适应块
};
static_assert(offsetof(ObjSetPhys, os_meta_dnode) == 0, "DNode is first");

#pragma pack(pop)

} // namespace zfs
} // namespace zcarve
