# ZTE ZXHN G7615 V1（电信 CT `vid=91` / `vid=141`）原厂分区固件适配与刷机教程

> 本文档对应本仓库基于**实机 Shell 采集**新增的 Profile：`zte_g7615_v1_oem`。
> 与主线 `zte_g7615`（Syzygy `prod-single-104` 分区方案）相互独立，不改动原有 `zte_g7615` 配置与教程（[`ttl-flash-g7615.md`](ttl-flash-g7615.md) 继续保留给已刷/准备刷 Syzygy U-Boot 的方案）。

---

## 一、本机硬件与固件真值（原厂 Shell 实采）

| 项目 | 实测值 |
| :--- | :--- |
| 型号 / 设备树标识 | ZTE ZXHN G7615 V1（电信 CT，`vid=91`（`0x5b`）与 `vid=141`（`0x8d`）共用同一原厂分区表） |
| 原厂设备树节点 | `/proc/device-tree/model` = `ZTE 132S`，compatible = `zte,132s` |
| SoC | ZTE `ZX279132`（四核 Cortex-A53，aarch64） |
| 原厂固件版本 | `SoftwareVer=V2.0.0P1N50`，`SoftwareVerExtent=07e7P1N500460`，构建日期 `Mon Nov 20 2023` |
| 原厂内核 | Linux `4.19.136`（gcc 5.3.1 Buildroot 2017.05） |
| 原厂 U-Boot | `U-Boot 2016.01-rc3`（SecBoot 验签，识别 ZTE `0x99999999` 包装头） |
| 启动参数 | `console=ttyAMA0,115200n8 swiotlb=128 root=/dev/mtdblock13 ro rootfstype=jffs2 pcie_pme=nomsi vid=91 mem=512M patch=9ef80000` |
| 内存 | 512 MiB DDR @ `0x80000000`（EL3 `secmon` 预留 `patch=9ef80000`），32 MiB Wi-Fi WOE 预留 `0x93000000` |
| 闪存 | 256 MiB SPI-NAND（`mtd0` 总长 `0x10000000`，擦除块 `0x20000` = 128 KiB） |
| 2.5G 网口 | Realtek `RTL8221B`（C45，MDIO0 PHY1 → XMAC1/XPCS1/UNI SerDes Lane1，`lan1`） |
| 千兆网口 | 3× 内置 GE PHY（MDIO0 `0xb..0xd` → `lan2..lan4`） |
| 无线 | MT7976CN + MT7916AN AX3000（PCIe0/PCIe1 + 0-CPU WOE，32 MiB WOE 内存预留） |
| 上行光口 | 多制式 10G PON / 自适应 BOSA（`i2c0` p0-7/p0-8，`GN28L95`） |
| 下行光（FTTR 子猫口） | **外置 SRAM FPGA + UX3326 BoB**（不是 `ZX279201`！SPI 上无 `zx279201` 芯片，只有 `rohm,dh2228fv` spidev0/1 与 `spi-nand`） |

### 1. 原厂 `/proc/mtd` 与闪存物理布局（来自本机 `/proc/mtd`、DT `part@256` 及 `/dev/mtd0` 魔数读取）

| 偏移 | 大小 | 原厂 MTD 名称 | 说明与实测内容 |
| :--- | :--- | :--- | :--- |
| `0x00000000` | `0x00300000`（3M） | `u-boot` | 原厂 U-Boot 2016.01-rc3 |
| `0x00300000` | `0x00200000`（2M） | `others` | |
| `0x00500000` | `0x00400000`（4M） | `parameter tags` | 4 MiB，挂载 `/tagparam`；本机 CT 光校准 `paramtag`/`bob` 物理地址 `0x008c0208` 正好落在该 4M 分区尾部（分区内偏移 `0x3c0208`），**严禁擦除** |
| `0x00900000` | `0x00400000`（4M） | `wlan` | 4 MiB，挂载 `/wlan`（含 MT7916 无线 `caldata` 等），**严禁擦除** |
| `0x00d00000` | `0x00800000`（8M） | `usercfg` | 挂载 `/userconfig` |
| `0x01500000` | `0x00200000`（2M） | `dbus` | 挂载于 `/kmodule/usr/local/ct` |
| `0x01700000` | `0x03000000`（48M） | `kernel1`（槽 A） | 起始字节实测 `99 99 99 99 44 44 44 44 55 55 55 55 aa aa aa aa`（ZTE 签名包装内核槽） |
| `0x04700000` | `0x03000000`（48M） | `kernel2`（槽 B） | 同样 `0x99999999` 头；当前运行槽（`root=/dev/mtdblock13` 指向槽 B 内 rootfs2，起始物理地址 `0x04c40000`） |
| `0x07700000` | `0x01000000`（16M） | `framework` | SquashFS（魔数 `hsqs`），挂载 `/opt/upt/framework` |
| `0x08700000` | `0x01000000`（16M） | `framework1` | |
| `0x09700000` | `0x06800000`（104M） | `plugin_data` | UBI 插件数据区 |
| `0x0ff00000` | `0x00100000`（1M） | 尾部保留 | BBT/尾部保留区 |

### 2. ZWRT `zte_g7615_v1_oem` 分区规划（复用原厂 0x17M 起始内核槽，不碰前 23 MiB）

| ZWRT MTD label | 偏移 | 大小 | 内容 |
| :--- | :--- | :--- | :--- |
| `u-boot`（只读） | `0x00000000` | 3 MiB | 原封不动保留 |
| `others`（只读） | `0x00300000` | 2 MiB | 原封不动保留 |
| `parameter tags`（只读） | `0x00500000` | 4 MiB | 原封不动保留（光校准 `paramtag`） |
| `wlan`（只读） | `0x00900000` | 4 MiB | 原封不动保留（CT 光校准尾部 + MT7916 `caldata`） |
| `usercfg`（只读） | `0x00d00000` | 8 MiB | 原封不动保留 |
| `dbus`（只读） | `0x01500000` | 2 MiB | 原封不动保留 |
| `kernel`（可写） | `0x01700000` | 48 MiB（`49152k`） | 裸 64-bit FIT（`fit-64bit`，`conf@132SG`） |
| `ubi`（可写，`linux,ubi`） | `0x04700000` | 184 MiB（`0x0b800000`） | 合并原 `kernel2`+`framework`+`framework1`+`plugin_data` 作为单个 `linux,ubi` 卷（`rootfs` + `rootfs_data`） |
| `bbt_reserved`（只读） | `0x0ff00000` | 1 MiB | 原封不动保留 |

> **为什么 label 用 `kernel` 而不是 `kernel1`**：`platform.sh` 若检测到 MTD 名 `kernel1` + `ubi`，会走 `zte_zxboot_ubi_do_upgrade`，强制要求内核前 16 字节为 ZTE `0x99999999` 签名魔数，纯 FIT 会被拒绝（`invalid ZTE ONU kernel-slot magic`）。改用 `kernel` label 后，`platform.sh` 走标准 `CI_KERNPART="kernel" CI_UBIPART="ubi"` → `nand_do_upgrade` 裸 FIT 刷写路径（与 `zte-xgpon-onu-nand-ubi` 模板完全一致）。

---

## 二、原厂 telnet 开启（刷机与备份前必做）

网卡与 IP 要求：
- 电脑用网线直连光猫 LAN 口（本机实测网卡名 **`NIC2`**，静态 IPv4 **`192.168.1.100/24`**，网关留空或填 `192.168.1.1`）。
- 光猫地址 **`192.168.1.1`**，Web 管理端口（HTTP/8080 均可，`zteOnu` 默认用 **8080**）。

在 Windows PowerShell 里执行（工具在桌面）：
```powershell
& "D:\Administrators\Desktop\zteOnu.exe" --iface "NIC2" -i 192.168.1.1 --port 8080 --telnet
```
或用已写好的一键脚本（自动校验网卡、运行工具、回读 `TelnetCfg` 验证 `root` 登录）：
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "D:\Administrators\Documents\deepseek-harness\default-workspace\enable-g7615-telnet.ps1"
```

开启成功后参数（已在本机实测并 `reboot` 断电重启验证固化）：
- 连接：`telnet 192.168.1.1 23`
- 用户名：`root`
- 密码：`Zte521`

> 注意：`zteOnu` 流程会执行一次 `reset factory` 并进入工厂模式，设备业务配置会回到出厂基线；它是唯一已实测可固化进 DB 的 telnet 开启方式。登录后 shell 为 BusyBox `ash`（提示符 `/ #`）。

---

## 三、动手前先做分区备份（不占用光猫内存）

光猫 `/tmp` tmpfs 可用仅约 **60 MB**，**绝对不要**把 256 MB 整盘 `cat /dev/mtd0 > /tmp/...`（会撑爆内存）。把关键校准分区**直接通过网络传到电脑**。

电脑端（Windows PowerShell，准备一个接收 HTTP PUT 的脚本并允许防火墙 TCP 8888）：
```python
# save as put_server.py and run: python put_server.py
from http.server import BaseHTTPRequestHandler, HTTPServer
import os
os.makedirs('onu-backup', exist_ok=True)
class H(BaseHTTPRequestHandler):
    def do_PUT(self):
        name = os.path.basename(self.path)
        data = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        with open(os.path.join('onu-backup', name), 'wb') as f:
            f.write(data)
        print(name, len(data))
        self.send_response(200); self.end_headers(); self.wfile.write(b'OK')
HTTPServer(('0.0.0.0', 8888), H).serve_forever()
```
（本机自带 `curl -T` 已实测支持 PUT 上传，返回 `200`。）

在光猫 telnet 里逐块上传（`mtdblock` 块设备有固定大小，可直接 PUT）：
```sh
cat /proc/mtd > /tmp/mtd-map.txt
curl -s -T /tmp/mtd-map.txt http://192.168.1.100:8888/mtd-map.txt
curl -s -T /dev/mtdblock1  http://192.168.1.100:8888/g7615-mtd1-u-boot.bin
curl -s -T /dev/mtdblock3  http://192.168.1.100:8888/g7615-mtd3-parameter-tags.bin
curl -s -T /dev/mtdblock4  http://192.168.1.100:8888/g7615-mtd4-wlan.bin
curl -s -T /dev/mtdblock5  http://192.168.1.100:8888/g7615-mtd5-usercfg.bin
```
每个文件核对电脑端收到的大小：3M=`3145728`、4M=`4194304`、8M=`8388608` 字节。**`parameter tags`（mtd3）和 `wlan`（mtd4）是恢复光校准与 Wi-Fi 校准的唯一凭证，务必备份两份到不同位置。**

---

## 四、Linux 编译本机型固件

### 1. 修复 Windows 来源代码的脚本执行位（若目录曾在 Windows 操作/拷贝过）
Windows 下 Git `core.filemode=false` 或 ZIP 解压会让脚本丢失 `+x`，导致 `./scripts/feeds` 或 `./config/check-uname.sh` 报 `Permission denied`（`Config.in` 还会跟着报 `syntax error`）：
```bash
cd ~/zwrt-7615v1   # 或你的源码目录
python3 - <<'EOF'
import os, stat
for root in ('scripts', 'config', 'tools', 'include', 'target', 'package'):
    for d, _, files in os.walk(root):
        for f in files:
            p = os.path.join(d, f)
            try:
                with open(p, 'rb') as fp: h = fp.read(64)
                if (f.endswith(('.sh', '.pl')) or f == 'feeds' or h.startswith(b'#!')
                    or (root == 'config' and os.path.dirname(p) == 'config')
                    or '/init.d/' in p or '/hotplug.d/' in p or f.endswith('.init')):
                    os.chmod(p, os.stat(p).st_mode | 0o111)
            except OSError:
                pass
EOF
git config core.filemode false   # 仅在拷贝来源非原生 git checkout 时需要；纯 git clone 原生 Linux 仓库可省略
```
（上游 `xiaojing110/zwrt-7615v1` 已推送提交 `389d214` 把 633 个带 `#!` 脚本恢复为 `100755`，`git pull` 可自动还原执行位；无 `#!` 的 `config/check-*.sh` 靠上面脚本补齐。）

### 2. feeds 与配置
```bash
./scripts/feeds update -a
./scripts/feeds install -a
make defconfig
make menuconfig
```
在 `menuconfig` 中设置：
- `Target System` → **`ZTE SoCs`**
- `Subtarget` → **`ZX279133 / ZX279132 based boards`**（`zx279133`）
- `Target Profile` → **`ZXHN G7615 V1 (stock layout)`**（内部标识 `zte_g7615_v1_oem`）

确认以下默认/附带包被勾选（该 profile 已自带 `DEVICE_PACKAGES`）：
- Wi-Fi 驱动与校准：`kmod-mt7915e`、`kmod-mt7916-firmware`、`wpad-openssl`、`zte-wlan-caldata`
- 有线加速默认组件（全子目标默认包）：`kmod-zte-npu`、`kmod-zte-fnoffload`、`kmod-nf-flow`、`kmod-nft-offload`、`ZTE_NPU_VLAN_OFFLOAD=y`
- 网口/PON 驱动：`kmod-zte-direct-ge`、`kmod-zte-npu-pon`
- 下行 FTTR 下联光支持包：**`zte-g7615-fttr-olt`**（位于 `package/zte/zte-g7615-fttr-olt/`，`DEVICE_PACKAGES` 已默认包含）

编译：
```bash
make -j$(nproc) target/linux/compile
make -j$(nproc)
```
产物位置（`bin/targets/zte/zx279133/`）：
- 内存引导包：`zwrt-zte-zx279132-zte_g7615-v1-oem-initramfs.itb`（64-bit FIT，配置 `conf@132SG`，文件名前缀以实际 `VERSION_DIST` 为准，如 `immortalwrt-` / `zwrt-`，用 `ls bin/targets/zte/zx279133/*initramfs.itb` 确认）
- 持久化刷机包：`zwrt-zte-zx279132-zte_g7615-v1-oem-squashfs-sysupgrade.bin`（同目录下 `*-squashfs-sysupgrade.bin`）

---

## 五、刷机流程（两步：先内存引导验证，再决定写闪存）

### 步骤 A：TTL + TFTP 内存启动 `initramfs.itb`（零闪存写入，断电即回原厂）

串口硬件连接：
- **`3.3V` TTL** USB 转串口模块（CH340/CP2102/FT232），**只接 GND、TX、RX 三根线，严禁接 `VCC`**。
- 波特率 **`115200`**，数据位 `8`，停止位 `1`，无校验，流控 `None`（`115200 8N1`）。

网络与 TFTP 准备：
- 电脑网线插光猫 LAN 口，网卡静态 IP 设为 **`192.168.1.100/24`**。
- Windows 开 **Tftpd64/Tftpd32**（或 Linux `tftp-hpa` / `dnsmasq --enable-tftp`），根目录放入 `*-initramfs.itb`；关闭或放行防火墙 **UDP 69**（否则 U-Boot TFTP 一直 `T T T` 超时）。

1. 光猫断电上电，串口终端狂按任意键（或按 `Ctrl+C`）打断自启动进入 **`=>` U-Boot 提示符**。
2. 在 U-Boot 里**先 `printenv` 看一眼默认 `bootcmd`/`bootm` 加载方式**，然后执行单次 TFTP 内存引导（**不要执行 `saveenv`，不要改 `mtdparts` 和 `bootcmd`**）：
   ```text
   setenv ipaddr 192.168.1.1
   setenv serverip 192.168.1.100
   setenv initrd_high 0x8f800000
   tftpboot 0x88000000 zte-g7615-v1-oem-initramfs.itb
   bootm 0x88000000#conf@132SG
   ```
   - 把 `zte-g7615-v1-oem-initramfs.itb` 换成你 TFTP 目录里实际的文件名。
   - **`initrd_high 0x8f800000` 与 `#conf@132SG` 是原厂 U-Boot 硬性要求**：原厂 U-Boot 忽略 FDT `#address-cells`，按 64-bit 读 `load/entry`，缺了或误用 ZX279133 双核 FIT 会触发 `do_sync exception`。
3. 可选保存自定义宏（方便下次手动一键拉内存版，不会被原厂 `do_settings` 清除，也不会影响默认自启回原厂）：
   ```text
   setenv owrt 'setenv ipaddr 192.168.1.1; setenv serverip 192.168.1.100; setenv initrd_high 0x8f800000; tftpboot 0x88000000 <你的initramfs文件名>; bootm 0x88000000#conf@132SG'
   saveenv
   ```
   之后进入 U-Boot 手动敲 `run owrt` 即可重新 TFTP 引导。**光猫直接断电重启（不手动 `run owrt`）仍走原厂系统**——前提是还没执行下一步写 `ubi`。

   > 原厂 U-Boot 的 `main_loop` 在倒计时结束后**不读取 `bootcmd` 也不读取 `preboot`**，而是固定执行 `bootzpon` 搜索带 `0x99999999` 签名的 ZTE 内核槽；找不到就打印 `Failture: boot kernel` 并停在 `=>`。因此改 `bootcmd` 无法自启 ZWRT，但 `do_settings` 不会清除自定义宏变量（如 `nread`/`nboot`/`owrt`）。

进入 ZWRT 后的默认信息：
- 管理后台：`http://192.168.1.1`（用户 `root`，初始密码为空，进后台先改密码）
- 默认无线 SSID：`ZWRT-2G` / `ZWRT-5G`（首次进后台后配置 WPA2/WPA3 密码）

内存版自检清单：
```sh
cat /tmp/sysinfo/board_name          # 期望输出 zte,g7615-v1-oem
cat /proc/mtd                        # 期望看到 label 为 kernel（0x3000000）和 ubi（0x0b800000）
cat /proc/partitions
dmesg | grep -Ei 'mt7916|woe|rtl8221|npu|flowtable|fttr'
```
检查下行 FTTR 下联光组件（profile 默认包含 `zte-g7615-fttr-olt`）：
```sh
/etc/init.d/zte-g7615-fttr status 2>/dev/null || ps | grep -E 'xpondrvARM32|ux3326' | grep -v grep
cat /sys/devices/platform/14f06000.fttr-fpga/status
# 期望：busy=0 loaded=1 done=-1 bytes=3825788 err=0
logread | grep -E 'fttr|ux3326|xpon'
```
如果要把子猫接到下行光口联调，确认 `mini-olt` 网口已 UP、UX3326 校准打印 `programmed 0x00..0x27` 且回读一致（出厂 LOID/SN 或 OLT 侧子猫准入参数按实际局端或子猫固件要求配置）。

下行 FPGA 配置与校验要点（已按原厂 `fpga_download.ko` 的 `debugsw=0` 生产分支在本机实测）：
- FPGA 配置走 **SSP1 SPI**（`0x14f06000`）：下载期间把 pinmux bank0 的 `p0-2/p0-4/p0-5` 设为 mux 3，并把 LSP1 CRM `0x14f00018` 写为 `0x3010f81b`，下载完恢复 pinmux。
- `PROG_B = gpio3 15`（`p4-7`，驱动里以高电平脉冲释放）；`DONE = gpio1 12`（`p2-3`）已被上行 `pon_ben` 占用，拿不到，因此改用 SSP0 寄存器 `0x4035` 的 bit0 校验配置成功（实测读出 `0x01`）。
- 位流文件：`/lib/firmware/zte/g7615-v1-fpga/fpga_firmware.bin`（3,825,788 B，SHA-256 `887b2c80aebcf624c77925ed047aaf30779729cad6ad0d832a436ed71f4d6706`）；驱动加载时会校验长度与 SHA-256（`verify=0` 模块参数可临时关闭用于实验）。
- 配置完成后用 SSP0 CS0（`p1-0/p1-2/p1-3/p1-4`，枚举为 `spi1.0`，1 MHz mode 0）读 FPGA 寄存器确认（实测）：`0x0000` 版本 `0x20210528`（两次一致）、`0x0005 init_sta = 0x15`（掩码 `0x15` 满足）、`0x4035 gpon_initial_done = 0x01`（bit0 置位）、`0x4400 dtx_tx_cfg = 0x05`（TXEN 为 0，禁光）。
- 原厂代码里的 GPIO bit-bang 分支（`PROG_B p4-7 / DIN p1-7 / CCLK p1-9`，`debugsw=1`）在本机 vid=91 上**不能**完成配置（实测读寄存器全 `0xffffffff`），不要用它；上游 `docs/development/g7615-v1-fttr.md` 记录的 GPIO 引脚只适用于其 CT105 样机调试。

### 步骤 B：写入闪存持久化（`sysupgrade`）

> **写闪存前必须理解的硬事实（影响回退能力）**
> 1. 本机当前正在运行的原厂系统是**槽 B**（`kernel2` @ `0x04700000` + 内部 `rootfs2` @ `0x04c40000`）。
> 2. 本布局把 `0x01700000`（槽 A `kernel1`）用作 ZWRT `kernel`，把 `0x04700000..0x0ff00000`（包含槽 B 全部、`framework`、`framework1`、`plugin_data`）合并为 ZWRT `ubi`。
> 3. 因此执行 `sysupgrade` 后，**原厂槽 A 和槽 B 的签名内核头都会被 ZWRT 的裸 FIT 与 UBI 数据覆盖**。原厂 U-Boot `bootzpon` 既不会验签通过纯 FIT，也不能再指望槽 B 回退原厂——**它失去了靠 `bootzpon` 自动回原厂固件的能力**。
> 4. `u-boot`（`0x0..0x300000`）、`parameter tags`、`wlan` 均为只读且不会被 `sysupgrade` 擦除，所以**最坏情况也能进 U-Boot 命令行用 TFTP 拉内存版救砖**。

满足以下任一条件再执行写闪存：
- 你能随时用 **TTL + TFTP `initramfs.itb` 内存引导**进 ZWRT 系统（已亲测步骤 A 可用）；或
- 你已在 U-Boot 下确认有办法从闪存 `0x01700000` 读取 64-bit FIT 并 `bootm ...#conf@132SG`（可用 `printenv` 查看 `help nand` 核对本机 U-Boot 的 SPI-NAND 读取命令语法后再设置 `bootcmd`/自定义宏）。

确认执行持久化刷写：
1. 把 `*-squashfs-sysupgrade.bin` 上传到内存版的 `/tmp/`（光猫内存 512 MiB，用 `scp` 或 `curl` 传到电脑都行）：
   ```sh
   # 在电脑端推送（电脑设为 192.168.1.100，光猫 ZWRT 为 192.168.1.1，root 空密码或已设密码）
   scp -O bin/targets/zte/zx279133/*-squashfs-sysupgrade.bin root@192.168.1.1:/tmp/sysupgrade.bin
   ```
2. 先在光猫里做一次**不带 `-F`** 的正式刷写（让 `platform_check_image` 正常把关）：
   ```sh
   sysupgrade -n -v /tmp/sysupgrade.bin
   ```
   - `-n`：不保留原厂内存版临时配置，干净启动。
   - **切勿加 `-F`**：本仓库 `platform.sh` 明确对某些异常布局拒绝 `-F` 强刷；若 `sysupgrade` 校验失败，说明 `board_name` 或分区 label 不匹配，不要绕过校验，把报错原样贴出来排查。
   - 刷写过程中 `platform.sh` 会擦写 `kernel`（48M 裸 FIT 写入）与 `ubi`（184M UBI 卷重建），完成后自动重启。

3. 重启引导到闪存中的 ZWRT：
   - **TFTP 引导方式**：重启进 U-Boot，执行 `run owrt`（或重敲步骤 A 的 4 行 TFTP 命令）进入内存版后，确认系统从闪存 UBI 正常挂载 `rootfs_data`：
     ```sh
     mount | grep -E 'ubi|rootfs'
     cat /proc/mtd
     ```
   - **U-Boot 本地闪存引导（已在本机原厂 U-Boot 2016.01 验证）**：重启后原厂 `bootzpon` 会失败并停在 `=>`，此时执行：
     ```text
     nand read 0x88000000 0x1700000 0x2000000
     bootm 0x88000000#conf@132SG
     ```
     为了不用每次手敲，可以把这两步存成自定义宏（`saveenv` 保存；`do_settings` 不会清除它们）：
     ```text
     setenv nread nand read 0x88000000 0x1700000 0x2000000
     setenv nboot bootm 0x88000000#conf@132SG
     saveenv
     ```
     之后每次断电重启停在 `=>` 时输入 `run nread nboot` 即可从闪存启动 ZWRT。原厂 U-Boot 忽略 `bootcmd`，无法做到完全无人值守自启（需要换支持标准 `bootcmd` 的签名 U-Boot，如 Syzygy `M6.16-OPEN`）。
   - 后续系统内升级：在闪存里的 ZWRT 正常启动后，直接 LuCI「系统 → 备份与升级」或命令行 `sysupgrade /tmp/sysupgrade.bin`，`platform.sh` 识别到 `kernel` + `ubi` 会走标准 `nand_do_upgrade` 原位更新。

---

## 六、恢复与救砖

1. **只跑了步骤 A（没跑 `sysupgrade`）**：
   闪存一个字节都没动，直接拔掉电源重新上电，自动回原厂系统。
2. **跑了步骤 B（`sysupgrade` 已完成）想回原厂**：
   因为槽 A、槽 B 头部已被覆盖，`bootzpon` 无法直接启动原厂固件；需要先从 TFTP 内存版进 ZWRT（或 U-Boot `nand write`），把步骤三备份的原厂槽镜像写回对应偏移（或先恢复 `0x1700000`/`0x4700000` 的 ZTE `0x99999999` 槽头结构，再进原厂系统恢复分区表）。没有完整槽备份前，不建议在未确认恢复手段时随意擦写。
3. **U-Boot 还在但网络/参数异常**：
   进 U-Boot 检查 `printenv` 里 `ipaddr`/`serverip`，确认电脑 IP 为 `192.168.1.100`、TFTP 目录与文件名大小写一致、防火墙放行 UDP 69，重跑 `tftpboot 0x88000000 ...` + `bootm 0x88000000#conf@132SG`。
4. **光功率/注册校准异常**：
   严禁写 `parameter tags`、`wlan`、`others` 分区。若之前误擦，用步骤三保存的 `g7615-mtd3-parameter-tags.bin`、`g7615-mtd4-wlan.bin` 在同偏移恢复后再试。

### 已装 Syzygy M6.19-OPEN「不死 U-Boot」的机型（2026-12-31 实测）

用 `g7615-install-uboot-20261222`（G7615 V1 One-Command Dual-Slot Undying U-Boot Installer，内嵌 M6.19-OPEN）在 ZWRT 内存版里完成了三方 U-Boot 安装，原厂分区布局保持不变：

- 写入仅限 mtd1（u-boot 3 MiB）内 5 个白名单槽：Slot A/B（`0x1c0000`/`0x220000`，各 256 KiB 的 M6.19 uImage 双槽冗余）、env（`0x280000`，128 KiB，保留原厂 22 条变量）、S2 blk3/blk4（`0x60000`/`0x80000`，引导钩子）。原厂 S1（`0x0`）与校准区全部不动。
- 安装器自动备份原厂 3 MiB 到 `/tmp/mtd1-stock-backup.bin`（与本仓库备份 `mtd1-u-boot.bin` sha256 一致，`--rollback <backup>` 可整体回滚）。
- M6.19-OPEN 特性：EL3 PSCI、Web Recovery（任意 LAN 口 `http://192.168.1.1`，WPS 键长按强制进入）、`g7615boot auto` 直启、双槽不死升级、syzygy-cfg 零磨损配置池（mtd1 尾部，断电原子写入）、写保护围栏 `[0x00d00000..0x0ff00000)`（围栏外全部锁定）。
- **默认布局是 Syzygy `prod-single-104`（kernel @0xd00000），与本机 OEM 布局不符**，首次直启会报 `no_valid_kernel` 进入 Web Recovery。需在 Web Recovery Tab 3 保存自定义分区表（仅围栏内可写分区）：`kernel:0x1700000:0x3000000,ubi:0x4700000:0xb800000`（断电原子写入 syzygy-cfg），随后「直启 Linux」/冷启动即可自动引导 OEM ZWRT。已实测：软重启后无人值守自动进 ZWRT，闪存固件无需重刷。
- 后续刷新固件可直接用 Web Recovery：上传 `initramfs.itb`/`sysupgrade.bin` → RAM 引导或一键刷写（kernel/ubi 在围栏内可写）；U-Boot 升级包（.g76f/uImage）自动走双槽安全升级通道。
- 在 ZWRT 内存版下运行安装器的两个前提（原厂固件要求 `/dev/mtd0`=整片 256 MiB）：① 内核 DTB 去掉 u-boot 分区 `read-only`（内存版临时可写）；② 安装器二进制补丁：mtd0 几何检查接受 3 MiB（`0x401178: movz x0,#0x1000,lsl#16 → movz x0,#0x30,lsl#16`），`/dev/mtd1` 字符串改为 `/dev/mtd0`。产物 `g7615-install-uboot-zwrt`。

---

## 七、相关文件索引（本仓库）

- 设备树：`target/linux/zte/files/arch/arm64/boot/dts/zte/zx279132-zte-g7615-v1-oem.dts`
- 机型镜像定义：`target/linux/zte/image/boards/community/zte_g7615_v1_oem.mk`
- pinctrl（ZX279132 解锁 `i2c1` p0-9/p0-10 供 UX3326 BoB 使用）：上游 `110-pinctrl-zx279133.patch` 已内置（DT 属性 `zte,i2c1-on-p0-9-10`，本机 DTS 已声明；原独立 743 补丁已删除）
- 下行 FTTR 支持包（FPGA 加载驱动、`/dev/peripheral` 兼容驱动、UX3326 校准工具、ARM32 OLT 引擎打包）：`package/zte/zte-g7615-fttr-olt/`
- 一键开 telnet 脚本（Windows 侧）：`enable-g7615-telnet.ps1` / `enable-g7615-telnet.cmd`（生成于工作目录，拷入仓库可选）
