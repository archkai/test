#include <iomanip>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>


void HexDump(const std::vector<uint8_t> &data, size_t size) {
  for (size_t i = 0; i < size; i += 16) {
    printf("%08X: ", (unsigned int)i);
    for (size_t j = 0; j < 16; ++j) {
      if (i + j < size)
        printf("%02X ", data[i + j]);
      else
        printf("   ");
    }
    printf("  ");
    for (size_t j = 0; j < 16; ++j) {
      if (i + j < size) {
        char c = data[i + j];
        printf("%c", (isprint(c) ? c : '.'));
      }
    }
    printf("\n");
  }
}

int main(int argc, char *argv[]) {
  int drive_idx = 1;
  if (argc > 1)
    drive_idx = atoi(argv[1]);

  std::string path = "\\\\.\\PhysicalDrive" + std::to_string(drive_idx);
  HANDLE hDrive = CreateFileA(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, 0, NULL);
  if (hDrive == INVALID_HANDLE_VALUE) {
    printf("Failed to open %s. Error: %lu\n", path.c_str(), GetLastError());
    return 1;
  }

  auto ReadLBA = [&](uint64_t lba, uint32_t count) -> std::vector<uint8_t> {
    LARGE_INTEGER pos;
    pos.QuadPart = lba * 512;
    SetFilePointerEx(hDrive, pos, NULL, FILE_BEGIN);
    std::vector<uint8_t> buf(count);
    DWORD read;
    ReadFile(hDrive, buf.data(), count, &read, NULL);
    return buf;
  };

  printf("--- Forensic Report: %s ---\n", path.c_str());

  // 1. 读取 LBA 0 (PMBR)
  auto mbr = ReadLBA(0, 512);
  printf("\n[LBA 0: PMBR Signature Check]\n");
  if (mbr[510] == 0x55 && mbr[511] == 0xAA)
    printf("-> PMBR Signature OK (55 AA)\n");

  // 2. 读取 LBA 1 (GPT Header)
  auto gpt_head = ReadLBA(1, 512);
  printf("\n[LBA 1: GPT Header Signature Check]\n");
  if (memcmp(gpt_head.data(), "EFI PART", 8) == 0) {
    printf("-> GPT Header Signature OK (EFI PART)\n");
  } else {
    printf("-> NO GPT Signature found at LBA 1!\n");
  }

  // 3. 读取分区表项 (通常从 LBA 2 开始)
  auto part_entries = ReadLBA(2, 128 * 4); // 读取前 4 个分区
  for (int i = 0; i < 4; ++i) {
    uint8_t *p = &part_entries[i * 128];
    uint64_t start_lba = 0;
    memcpy(&start_lba, p + 32, 8);
    uint64_t end_lba = 0;
    memcpy(&end_lba, p + 40, 8);

    if (start_lba != 0) {
      printf("\n[Partition %d Found]\n", i + 1);
      printf("-> Start LBA: %llu\n", start_lba);
      printf("-> Size     : %.2f GB\n",
             (double)(end_lba - start_lba + 1) * 512 / (1024 * 1024 * 1024));

      // 提取分区 2GB 处的 ZFS 头部信息 (TrueNAS 典型起点)
      auto zfs_data = ReadLBA(start_lba, 512);
      printf("-> HEX Dump of LBA %llu (Partition Start):\n", start_lba);
      HexDump(zfs_data, 256);

      // 检查 ZFS Label 关键字
      auto label_data =
          ReadLBA(start_lba + 32, 512); // LBA + 16KB 处 (16384/512 = 32)
      printf("-> HEX Dump of LBA %llu (16KB Offset - NVList Start):\n",
             start_lba + 32);
      HexDump(label_data, 256);
    }
  }

  CloseHandle(hDrive);
  return 0;
}
