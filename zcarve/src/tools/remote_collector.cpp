#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>

void HexToLog(std::ofstream &log, const std::vector<uint8_t> &data,
              uint64_t lba) {
  log << "\n--- HEX DUMP LBA: " << lba << " (Offset: " << lba * 512
      << ") ---\n";
  for (size_t i = 0; i < data.size(); i += 16) {
    log << std::setw(8) << std::setfill('0') << std::hex << i << ": ";
    for (size_t j = 0; j < 16; ++j) {
      if (i + j < data.size())
        log << std::setw(2) << std::setfill('0') << (int)data[i + j] << " ";
    }
    log << "  ";
    for (size_t j = 0; j < 16; ++j) {
      if (i + j < data.size()) {
        char c = (char)data[i + j];
        log << (isprint(c) ? c : '.');
      }
    }
    log << "\n";
  }
}

void CollectDiskInfo(int idx, std::ofstream &log) {
  std::string path = "\\\\.\\PhysicalDrive" + std::to_string(idx);
  HANDLE h = CreateFileA(path.c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    log << "\nFAILED TO OPEN DISK: " << path << "\n";
    return;
  }

  log << "\n===================================================\n";
  log << "DEEP SCANNING TARGET HDD: " << path << "\n";

  auto ReadSectors = [&](uint64_t lba, uint32_t count) {
    LARGE_INTEGER li;
    li.QuadPart = lba * 512;
    SetFilePointerEx(h, li, NULL, FILE_BEGIN);
    std::vector<uint8_t> buf(count * 512, 0);
    DWORD r;
    ReadFile(h, buf.data(), (uint32_t)buf.size(), &r, NULL);
    return buf;
  };

  // 在 2048MB (LBA 4194304) 附近进行 20MB 范围的特征搜索
  uint64_t center_lba = 4194304;
  uint64_t scan_count = 40000; // 约 20MB 范围
  uint64_t start_lba = center_lba - 20000;

  log << "Scanning 20MB window around 2GB mark (LBAs " << start_lba << " to "
      << start_lba + scan_count << ")...\n";

  std::vector<uint8_t> scan_buf(512);
  for (uint64_t lba = start_lba; lba < start_lba + scan_count; ++lba) {
    LARGE_INTEGER li;
    li.QuadPart = lba * 512;
    SetFilePointerEx(h, li, NULL, FILE_BEGIN);
    DWORD r;
    if (ReadFile(h, scan_buf.data(), 512, &r, NULL) && r == 512) {
      // 核心指纹 1: ZFS Magic (0x00ba110b) 小端序
      bool found_magic = false;
      for (int i = 0; i < 508; ++i) {
        if (scan_buf[i] == 0x0c && scan_buf[i + 1] == 0xba &&
            scan_buf[i + 2] == 0x11 && scan_buf[i + 3] == 0x00)
          found_magic = true; // UB Magic
        if (scan_buf[i] == 0x0b && scan_buf[i + 1] == 0x11 &&
            scan_buf[i + 2] == 0xba && scan_buf[i + 3] == 0x00)
          found_magic = true; // VDEV Magic
      }

      // 核心指纹 2: "pool_guid" 字符串
      bool found_text = false;
      for (int i = 0; i < 500; ++i) {
        if (memcmp(&scan_buf[i], "pool_guid", 9) == 0)
          found_text = true;
      }

      if (found_magic || found_text) {
        log << "\n!!! FOUND ZFS SIGNATURE AT LBA: " << lba << " !!!\n";
        log << (found_magic ? "[MAGIC MATCH] " : "")
            << (found_text ? "[TEXT MATCH] " : "") << "\n";
        HexToLog(log, scan_buf, lba);

        // 如果找到了特征，抓取接下来 2KB 看看详情
        HexToLog(log, ReadSectors(lba + 1, 4), lba + 1);
      }
    }
  }

  CloseHandle(h);
}

int main() {
  std::ofstream log("zfs_hdd_metadata_report.txt");
  log << "ZFS HDD Metadata Collector v2.0\n";
  log << "Target: 4x 6TB ST6000VN001 (Disks 1, 2, 3, 4)\n";
  log << "-------------------------------------------\n";

  // 仅扫描我们要恢复的磁盘 1, 2, 3, 4
  for (int i = 1; i <= 4; ++i) {
    std::cout << "Collecting from Disk " << i << "..." << std::endl;
    CollectDiskInfo(i, log);
  }

  std::cout << "Done! Please run the tool and send "
               "'zfs_hdd_metadata_report.txt' back.\n";
  return 0;
}
