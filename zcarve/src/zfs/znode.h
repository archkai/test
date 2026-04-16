#pragma once

#include "dnode.h"
#include "types.h"
#include <cstdint>
#include <string>


namespace zcarve {
namespace zfs {

// ZFS 的文件元数据有两种主要存在形式：
// 1. 旧版 ZNODE 物理结构直接存储于 DNode bonus 区
// 2. 新版 System Attributes (SA) 动态存储于 bonus 区或外部块

struct ZnodePhys {
  uint64_t zp_atime[2];  // 最后访问时间
  uint64_t zp_mtime[2];  // 最后修改时间
  uint64_t zp_ctime[2];  // 最后状态改变时间
  uint64_t zp_crtime[2]; // 创建时间
  uint64_t zp_gen;       // 世代号
  uint64_t zp_mode;      // 权限
  uint64_t zp_size;      // 真实文件大小 (Bytes)
  uint64_t zp_parent;    // 父目录对象 ID
  uint64_t zp_links;     // 链接数
  uint64_t zp_xattr;     // 扩展属性
  uint64_t zp_rdev;
  uint64_t zp_flags;
  uint64_t zp_uid;
  uint64_t zp_gid;
};

// 系统属性标准头部标示
struct SaHdrPhys {
  uint32_t sa_magic; // 通常是 0x2F505A  "ZSA"
  uint16_t sa_layout_info;
  uint16_t sa_lengths[1];
};

struct FileMetadata {
  uint64_t object_id = 0;
  uint64_t size = 0;
  uint64_t created_time = 0;
  uint64_t parent_id = 0;
  bool is_directory = false;
};

class ZNodeParser {
public:
  // 解析任意 DNode 以获取其文件的基础元数据 (如大小、类型等)
  static FileMetadata Parse(uint64_t object_id, const DNodePhys &dnode);
};

} // namespace zfs
} // namespace zcarve
