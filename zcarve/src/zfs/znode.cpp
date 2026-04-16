#include "znode.h"
#include <cstring>
#include <iostream>


namespace zcarve {
namespace zfs {

FileMetadata ZNodeParser::Parse(uint64_t object_id, const DNodePhys &dnode) {
  FileMetadata meta;
  meta.object_id = object_id;

  // 根据 dn_type 判断对象类型
  if (dnode.dn_type == static_cast<uint8_t>(ObjectType::kPlainFile) ||
      dnode.dn_type == 12 || // DMU_OT_ZNODE (旧版 ZFS)
      dnode.dn_type == 17)   // 其他老版本可能的文件类型标志
  {
    meta.is_directory = false;
  } else if (dnode.dn_type == static_cast<uint8_t>(ObjectType::kDirectory) ||
             dnode.dn_type == 21) { // DMU_OT_OBJSET
    meta.is_directory = true;
  } else {
    // 其他类型的树遍历时默认也是当子路径处理（或忽略）
    meta.is_directory = true;
  }

  // 重点：尝试提取文件真实大小 (Size)
  // 情况 1: Bonus 区存放的是原始 ZNODE (DMU_OT_ZNODE / DMU_OT_OLDZNODE)
  if (dnode.dn_bonustype == 12 || dnode.dn_bonustype == 17) {
    if (dnode.dn_bonuslen >= sizeof(ZnodePhys)) {
      const auto *zp = reinterpret_cast<const ZnodePhys *>(dnode.dn_bonus);
      meta.size = zp->zp_size;
      meta.parent_id = zp->zp_parent;
    }
  }
  // 情况 2: System Attributes (SA)
  else if (dnode.dn_bonustype ==
               static_cast<uint8_t>(ObjectType::kSaMasterNode) ||
           dnode.dn_bonustype == 44 /* DMU_OT_SA */) {
    // 这里需要更复杂的解析，先通过预定义的偏移或魔法数进行暴力抓取
    const auto *sa_hdr = reinterpret_cast<const SaHdrPhys *>(dnode.dn_bonus);
    if (sa_hdr->sa_magic == 0x2F505A00 ||
        sa_hdr->sa_magic == 0x005A502F) { // ZSA magic (endianness)
      // SA 的尺寸解析稍微繁琐。在这个迭代中，我们可以用 dn_used 或者推断来托底
      // 理论上 SA 以数组存储，需要读取外置布局字典
    }

    // 托底策略 (通过占据的磁盘物理字节数倒推大小，文件末尾可能有零填充)
    meta.size = dnode.dn_used;
  } else {
    meta.size = dnode.dn_used;
  }

  return meta;
}

} // namespace zfs
} // namespace zcarve
