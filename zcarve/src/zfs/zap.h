#pragma once
/**
 * @file zap.h
 * @brief ZAP (ZFS Attribute Processor) 微数据库解析器
 *
 * ZFS 中的所有目录（以及 Dataset
 * 清单等）本质上都是一个名值对（Key-Value）数据库。 提供两种形态：MicroZAP
 * (微型，适合小目录) 和 FatZAP (用于海量文件的胖树)。 此处用于将 DNodeReader
 * 读取出来的原生二进制字节流转为易于访问的 std::map。
 */

#include "../disk/physical_drive.h"
#include <map>
#include <optional>
#include <string>
#include <vector>


namespace zcarve {
namespace zfs {

/// 表示一个目录中的一项或对象的属性
struct ZapEntry {
  std::string name; // 文件名或属性名
  uint64_t value;   // 对应的 Object ID（在同一个 ObjSet 中指向下一个 DNode）
};

class ZapParser {
public:
  /**
   * @brief 解析一份加载在内存中的 ZAP 数据流
   * @param data 完整的 DNode 解压后数据
   * @return 解析成功返回包含所有名值对的列表
   */
  static disk::Result<std::vector<ZapEntry>, disk::DriveError>
  Parse(const std::vector<uint8_t> &data);

private:
  // 解析 MicroZAP (只有一个块的小目录)
  static disk::Result<std::vector<ZapEntry>, disk::DriveError>
  ParseMicroZap(const std::vector<uint8_t> &data);

  // 解析 FatZAP (基于 B-Tree 的大目录)
  static disk::Result<std::vector<ZapEntry>, disk::DriveError>
  ParseFatZap(const std::vector<uint8_t> &data);
};

} // namespace zfs
} // namespace zcarve
