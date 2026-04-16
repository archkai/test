#pragma once

#include "block_reader.h"
#include "dnode.h"
#include <memory>
#include <optional>
#include <vector>


namespace zcarve {
namespace zfs {

/**
 * @class DNodeReader
 * @brief 解析并提取 DNode 的所有完整数据记录
 *
 * 处理 ZFS 的 Indirect Blocks（间接块树），将分散在多个
 * 块指针及多级树结构中的文件内容拼装重组为连续的逻辑文件流。
 */
class DNodeReader {
public:
  DNodeReader(const BlockReader &block_reader);

  /**
   * @brief 提取给定 DNode 的完整文件内容 (注意: 大文件请使用 StreamTo)
   * @param dnode DNode 物理数据
   * @return 成功返回重组后的明文字节流，失败返回内部错误码
   */
  disk::Result<std::vector<uint8_t>, disk::DriveError>
  ReadAll(const DNodePhys &dnode) const;

  /**
   * @brief (NEW) 将给定 DNode 的所有文件块按顺序流式输出到特定的输出流 (适合 GB
   * 级文件)
   * @param dnode DNode 物理数据
   * @param out 输出流目标 (如 std::ofstream)
   * @param actual_limit_bytes 强制读取的文件字节上限 (可选，用于截断)
   * @return 错误码，成功则返回 kSuccess
   */
  disk::DriveError StreamTo(const DNodePhys &dnode, std::ostream &out,
                            uint64_t actual_limit_bytes = 0) const;

private:
  const BlockReader &reader_;

  /**
   * @brief 递归解析间接块树
   * @param bp 块指针
   * @param level 当前树的层级 (从 dn_nlevels 开始递减，=1 时为数据块)
   * @param out_data 用于追加数据的缓冲区
   */
  disk::DriveError ReadTreeRecursive(const BlockPointer &bp, uint8_t level,
                                     std::vector<uint8_t> &out_data) const;

  disk::DriveError StreamTreeRecursive(const BlockPointer &bp, uint8_t level,
                                       std::ostream &out,
                                       uint64_t &bytes_written,
                                       uint64_t limit) const;
};

} // namespace zfs
} // namespace zcarve
