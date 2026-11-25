# FAT32 BPB 布局：为什么安装出来的分区在外部工具里“无法使用”

## 症状

`install` 提示成功，CatOS 自己 `ls /`、`ls /bin` 全部正常，但同一个分区：
- 7-Zip / Windows「无法识别的文件系统」
- Linux `mount -t vfat` 报 `can't find a valid FAT filesystem`
- GRUB 报 `unknown filesystem`

## 根因

`fat_mkfs()` 把**整个扩展 BPB 写到了偏移 +0x18 的位置**：ext_flags 0x40、
fs_version 0x42、root_cluster 0x44、FSInfo 0x48、backup 0x4A、卷标 0x60、
类型 0x6B。CatOS 的挂载代码按同一套错位规则读，所以内部一切自洽；标准驱动则
在 0x2C 读到 root_cluster = 0、在 0x42 读不到 0x29、在 0x52 读不到 "FAT32"，
直接拒绝挂载。

而且 0x40..0x4B 并不是空位：它们是 drive number / boot signature / volume id /
label。写“兼容副本”会把这些标准字段覆盖成垃圾（本项目的 0x42 就因此变成 0x00）。

## 唯一正确的偏移表

| 偏移 | 长度 | 字段 | 本项目取值 |
|---|---|---|---|
| 0x0B | 2 | bytes/sector | 512 |
| 0x0D | 1 | sectors/cluster | 1 / 8 / 16 … |
| 0x0E | 2 | reserved sectors | 32 |
| 0x10 | 1 | number of FATs | 2 |
| 0x11 | 2 | root entries | 0（FAT32 必须为 0） |
| 0x13 | 2 | total16 | 0 |
| 0x15 | 1 | media | 0xF8 |
| 0x16 | 2 | fatsz16 | 0 |
| 0x1C | 4 | hidden sectors | 2048（= 分区起始 LBA） |
| 0x20 | 4 | total32 | 分区扇区数 |
| 0x24 | 4 | fatsz32 | 见表大小 |
| 0x28 | 2 | ext_flags | 0 |
| 0x2A | 2 | fs_version | 0 |
| **0x2C** | 4 | **root_cluster** | 2 |
| **0x30** | 2 | **FSInfo sector** | 1 |
| **0x32** | 2 | **backup boot sector** | 6 |
| **0x40** | 1 | drive number | 0x80 |
| **0x42** | 1 | **boot signature** | **0x29** |
| 0x43 | 4 | volume serial | 0x12345678 |
| **0x47** | 11 | **volume label** | "CATOSVOL   " |
| **0x52** | 8 | **fs type** | "FAT32   " |

## 代码约束

- `fat_mkfs()`：上表每个字段**只写一次**，不要再写“给 CatOS 自己看的副本”。
- `fat_mount_at()`：**先读 0x2C**（标准），簇号不合理时才回退 0x44（历史卷的
  副本）。顺序反过来会让 CatOS 读错 Windows/Linux 建的卷——0x44 落在 volume id
  中间，很容易被当成一个“看起来合法”的簇号。
- 读回校验里增加了 0x2C / 0x42 / 0x52 的检查：格式化成非标准卷时立刻失败，
  而不是产出一个只有 CatOS 能读的卷。

## 旧卷自动修复（bpb_repair）

挂载成功后调用：如果 0x42 != 0x29 或 0x52 不是 "FAT32"，就地把扩展 BPB 补成
标准值（0x00..0x27 与 0xAA55 原样保留），并
- 用 “RRaA … rrAa” 签名判断 FSInfo 到底在保留区哪个扇区，据此修正 0x30；
- 备份引导扇区（0x32 指向的扇区）若签名不是 0x55AA，用主 DBR 复制一份。

所以**用新内核把旧盘启动一次**，该盘就能被 7-Zip / Windows / Linux 读取，
不需要重装。

## 扇区写入顺序（另一个坑）

原实现先写备份 DBR 到扇区 6，随后又把保留扇区 3..31 清零，等于把刚写的备份
抹掉。现在的顺序：清零 3..31 → 写 FSInfo(1) 与 FSInfo 备份(7) → 读回主 DBR
并写到扇区 6。

## 验证方法

1. **主机侧（最严格）**：把分区从 MBR 切出来，用 7-Zip 的 FAT 处理器直接列目录。
   注意必须传**分区镜像**，不能传整盘镜像（7-Zip 不会自己下钻 MBR）。
   ```python
   # 见 build/t_install_verify.py 的 fat_report()
   ```
   ```sh
   "C:/Program Files/7-Zip/7z.exe" l build/v6_fat.img
   ```
   能列出 `BIN\… / HOME\USER\README.TXT` 就说明是标准卷。
2. **系统内**：从该盘启动后 `ls /`、`ls /bin`、`cat /home/user/readme.txt`。
3. 现成脚本：
   - `build/t_install_verify.py <disk.img> [--ide]`：从 ISO 装到指定盘，
     轮询磁盘判断完成（图形安装面板不写文本 VGA，只能看磁盘），最后打印
     BPB / 根目录 / /bin 条目 / SYSTEM.TXT 大小 / 内核 magic。
   - `build/t_boot_check.py <disk.img> [--ide] --cmd "ls /" …`：启动后逐条
     执行命令并回读 0xb8000 文本缓冲。

## 顺带修掉的两个小 bug

- `install.c` 写 `/SYSTEM.TXT` 时长度传了 `0`：文件建出来是 0 字节，
  内容全丢。改为 `sizeof(...) - 1`。
- 新装系统的 `/home/user` 是空目录，`ls` 一看像“分区是空的”。安装时写入
  `README.TXT`（298 B），里面有常用命令提示。
