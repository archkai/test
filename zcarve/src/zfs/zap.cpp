#include "zap.h"
#include <iostream>

namespace zcarve {
namespace zfs {

// ZAP 块类型常量
constexpr uint64_t kZapTypeMicro = 1ULL;
constexpr uint64_t kZapTypeHeader = 2ULL;
constexpr uint64_t kZapTypeLeaf = 3ULL;

// MicroZAP 相关的头部 (占据块的前 64 字节)
#pragma pack(push, 1)
struct MicroZapPhys {
  uint64_t mz_block_type; // 必定为 kZapTypeMicro (1)
  uint64_t mz_salt;
  uint64_t mz_normflags;
  uint64_t mz_pad[5];
};

// MicroZAP 的具体键值对条目 (恰好也是 64 字节)
struct MicroZapEntryPhys {
  uint64_t mz_value; // 对应 Object ID 或整数值
  uint32_t mz_cd;    // 冲突辨识符 (用于哈希碰撞)
  uint16_t mz_pad;   // 填充补齐
  char mz_name[50];  // C 风格的名称字符串，最大限制为 50 字符
};
#pragma pack(pop)

static_assert(sizeof(MicroZapPhys) == 64, "MicroZAP Header must be 64 bytes");
static_assert(sizeof(MicroZapEntryPhys) == 64,
              "MicroZAP Entry must be 64 bytes");

// FatZAP 的指针表头部 (Zap Header)
struct ZapPhys {
  uint64_t zap_block_type; // kZapTypeHeader (2)
  uint64_t zap_magic;      // 0x2F52AB2AB
                           // ... 后续有大量动态指针表
};

// FatZAP 的叶子节点 (Zap Leaf) 相关结构
struct ZapLeafHeader {
  uint64_t lh_block_type; // kZapTypeLeaf (3)
  uint64_t lh_pad1;
  uint64_t lh_prefix;   // hash prefix
  uint32_t lh_magic;    // 0x2AB1EAF
  uint16_t lh_nfree;    // 剩余 chunk
  uint16_t lh_nentries; // 包含的名值对数
  uint16_t lh_prefix_len;
  uint16_t lh_freelist; // 链表头
  uint8_t lh_pad2[12];
};
#pragma pack(pop)

disk::Result<std::vector<ZapEntry>, disk::DriveError>
ZapParser::Parse(const std::vector<uint8_t> &data) {
  using Ret = disk::Result<std::vector<ZapEntry>, disk::DriveError>;

  if (data.size() < 64) {
    std::cerr << "[ZapParser] Data too small to be a ZAP object.\n";
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  // 第一个 64 位整型指示了 ZAP 的具体类型
  const uint64_t *block_type = reinterpret_cast<const uint64_t *>(data.data());

  if (*block_type == kZapTypeMicro) {
    return ParseMicroZap(data);
  } else if (*block_type == kZapTypeHeader) {
    return ParseFatZap(data);
  }

  std::cerr << "[ZapParser] Unknown ZAP block type: " << *block_type << "\n";
  return Ret::Err(disk::DriveError::kInvalidParameter);
}

disk::Result<std::vector<ZapEntry>, disk::DriveError>
ZapParser::ParseMicroZap(const std::vector<uint8_t> &data) {
  using Ret = disk::Result<std::vector<ZapEntry>, disk::DriveError>;
  std::vector<ZapEntry> entries;

  if (data.size() < sizeof(MicroZapPhys)) {
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  // 第一个 64 字节是头部，其后是不断重复的 MicroZapEntryPhys 块
  size_t entry_count =
      (data.size() - sizeof(MicroZapPhys)) / sizeof(MicroZapEntryPhys);
  const auto *entry_array = reinterpret_cast<const MicroZapEntryPhys *>(
      data.data() + sizeof(MicroZapPhys));

  for (size_t i = 0; i < entry_count; ++i) {
    const auto &entry = entry_array[i];

    // mz_name 的第一个字节为空，代表这是一个空（或者已删除）的槽位
    if (entry.mz_name[0] == '\0') {
      continue;
    }

    // 以安全的方式构造 std::string（以防没有恰当截断）
    std::string name(entry.mz_name, strnlen_s(entry.mz_name, 50));

    entries.push_back({name, entry.mz_value});
  }

  std::cout << "[ZapParser] MicroZAP parsed successfully, found "
            << entries.size() << " valid entries.\n";
  return entries;
}

disk::Result<std::vector<ZapEntry>, disk::DriveError>
ZapParser::ParseFatZap(const std::vector<uint8_t> &data) {
  using Ret = disk::Result<std::vector<ZapEntry>, disk::DriveError>;
  std::vector<ZapEntry> entries;

  if (data.size() < sizeof(ZapPhys)) {
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  const auto *header = reinterpret_cast<const ZapPhys *>(data.data());

  // ZAP_MAGIC (0x2F52AB2AB)
  if (header->zap_magic != 0x2F52AB2ABULL) {
    std::cerr << "[ZapParser] Invalid FatZAP magic number.\n";
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  std::cerr << "[ZapParser] FatZAP detected. B-Tree block traversal not yet "
               "fully implemented.\n";
  // TODO: 解析 B-Tree 指针表并定位到关联的 Leaf 块

  return entries;
}

} // namespace zfs
} // namespace zcarve
