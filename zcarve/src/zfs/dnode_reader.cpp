#include "dnode_reader.h"
#include <iostream>

namespace zcarve {
namespace zfs {

DNodeReader::DNodeReader(const BlockReader &block_reader)
    : reader_(block_reader) {}

disk::Result<std::vector<uint8_t>, disk::DriveError>
DNodeReader::ReadAll(const DNodePhys &dnode) const {
  using Ret = disk::Result<std::vector<uint8_t>, disk::DriveError>;

  std::vector<uint8_t> result_data;
  // 预分配可能用到的最大大小以减少重分配 (虽然难以完全预估大文件)
  // dnode.dn_used 会包含树结构的开销，但作为参考足够了
  if (dnode.dn_used > 0 && dnode.dn_used < 100 * 1024 * 1024) {
    result_data.reserve(dnode.dn_used);
  }

  uint8_t levels = dnode.dn_nlevels;
  uint8_t nblkptr = dnode.dn_nblkptr;

  for (uint8_t i = 0; i < nblkptr; ++i) {
    const BlockPointer &bp = dnode.dn_blkptr[i];

    // 如果指针为空且这已经是末尾块，可以直接跳过。
    // 但对于包含空洞(Hole)的稀疏文件，ZFS 允许指针为全 0
    if (bp.IsHole() && levels > 1) {
      continue;
    }

    auto err = ReadTreeRecursive(bp, levels, result_data);
    if (err != disk::DriveError::kSuccess) {
      std::cerr << "[DNodeReader] Failed at building tree branch " << (int)i
                << "\n";
      return Ret::Err(err);
    }
  }

  return result_data;
}

disk::DriveError
DNodeReader::ReadTreeRecursive(const BlockPointer &bp, uint8_t level,
                               std::vector<uint8_t> &out_data) const {
  if (bp.IsHole()) {
    // 空洞文件: 逻辑存在，但物理上全零
    uint32_t fill_size = bp.GetLsize();
    out_data.insert(out_data.end(), fill_size, 0);
    return disk::DriveError::kSuccess;
  }

  // 通过底层的 BlockReader 读取并解压出当前指针对应的这块数据
  auto read_res = reader_.ReadBlock(bp);
  if (!read_res.has_value()) {
    return read_res.error();
  }
  const std::vector<uint8_t> &block_data = read_res.value();

  if (level == 1) {
    // 叶子节点：数据块，直接追加
    out_data.insert(out_data.end(), block_data.begin(), block_data.end());
  } else {
    // 间接块：其内容是一组子 BlockPointer
    const BlockPointer *child_bps =
        reinterpret_cast<const BlockPointer *>(block_data.data());
    size_t child_count = block_data.size() / sizeof(BlockPointer);

    for (size_t i = 0; i < child_count; ++i) {
      const BlockPointer &child_bp = child_bps[i];

      // 跳过空指针
      if (child_bp.IsHole())
        continue;

      auto err = ReadTreeRecursive(child_bp, level - 1, out_data);
      if (err != disk::DriveError::kSuccess) {
        return err; // 只要遇到坏块，当前按失败处理（未来可改进为残缺返回）
      }
    }
  }

  return disk::DriveError::kSuccess;
}

disk::DriveError DNodeReader::StreamTo(const DNodePhys &dnode,
                                       std::ostream &out,
                                       uint64_t limit) const {
  uint64_t bytes_written = 0;
  for (int i = 0; i < dnode.dn_nblkptr; ++i) {
    auto err = StreamTreeRecursive(dnode.dn_blkptr[i], dnode.dn_nlevels, out,
                                   bytes_written, limit);
    if (err != disk::DriveError::kSuccess)
      return err;
    if (limit > 0 && bytes_written >= limit)
      break;
  }
  return disk::DriveError::kSuccess;
}

disk::DriveError DNodeReader::StreamTreeRecursive(const BlockPointer &bp,
                                                  uint8_t level,
                                                  std::ostream &out,
                                                  uint64_t &bytes_written,
                                                  uint64_t limit) const {
  if (level == 0)
    return disk::DriveError::kSuccess; // 正常不应发生

  if (bp.IsHole()) {
    uint32_t fill_size = bp.GetLsize();
    if (limit > 0 && bytes_written + fill_size > limit) {
      fill_size = static_cast<uint32_t>(limit - bytes_written);
    }
    if (fill_size > 0) {
      std::vector<char> zeros(fill_size, 0);
      out.write(zeros.data(), fill_size);
      bytes_written += fill_size;
    }
    return disk::DriveError::kSuccess;
  }

  auto res = reader_.ReadBlock(bp);
  if (!res.has_value())
    return res.error();

  const auto &data = res.value();

  if (level == 1) {
    // 数据块，直接输出
    size_t to_write = data.size();
    if (limit > 0 && bytes_written + to_write > limit) {
      to_write = static_cast<size_t>(limit - bytes_written);
    }

    if (to_write > 0) {
      out.write(reinterpret_cast<const char *>(data.data()), to_write);
      bytes_written += to_write;
    }
    return disk::DriveError::kSuccess;
  }

  // 间接块：解析并深入下一层
  const auto *child_bps = reinterpret_cast<const BlockPointer *>(data.data());
  size_t count = data.size() / sizeof(BlockPointer);

  for (size_t i = 0; i < count; ++i) {
    if (child_bps[i].IsHole())
      continue;
    auto err =
        StreamTreeRecursive(child_bps[i], level - 1, out, bytes_written, limit);
    if (err != disk::DriveError::kSuccess)
      return err;
    if (limit > 0 && bytes_written >= limit)
      break;
  }

  return disk::DriveError::kSuccess;
}

} // namespace zfs
} // namespace zcarve
