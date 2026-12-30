# G7615 V1 下行 FTTR 原厂写接口（反汇编记录）

本机为 ZTE ZXHN G7615 V1（CT，vid=91），下行 FTTR 由外置 SRAM FPGA +
UX3326 BoB + 原厂 `xpondrvARM32.bin` OLT 引擎组成，没有 ZX279201 芯片。
以下接口由原厂 `xpondrvARM32.bin`、`fpga_download.ko`、`peripheral.ko`
反汇编并在本机实测确认。

## 1. FPGA 寄存器写（/dev/peripheral ioctl 0x36）

`zte-g7615-periph.ko` 提供 `/dev/peripheral`，ABI 与原厂 `peripheral.ko`
一致（16 字节结构）：

- ioctl `0x35`（读）：`B[2] = (addr >> 8) & 0x7f`、`B[3] = addr & 0xff`，
  结果在偏移 12（FPGA 返回的 4 字节，按大端组合）。
- ioctl `0x36`（写）：`B[2] = ((addr >> 8) & 0x7f) | 0x80`、
  `B[3] = addr & 0xff`、`B[4..7] = value`（大端），驱动发出 7 字节 SPI 帧。

FPGA 字地址 `0x4400`（`dtx_tx_cfg`，原厂寄存器描述见 `g_ponmac_gpon_dtx_dtx_tx_cfg_reg`）：

| bit | 字段 | 说明 |
| --- | --- | --- |
| 0 | `pondis_soft` | 软件禁光；原厂上电默认 1 |
| 1 | `txen` | 发射使能；1 = 开 1490nm |
| 2 | `scren` | 加扰使能 |
| 3 | `fecen` | FEC 使能 |
| 4 | `aesen` | AES 使能 |
| 5 | `tx_bit_order_cfg` | 位序 |

实测：
- 上电/`xpondrv` 启动后读 `0x4400 = 0x05`（`pondis_soft=1`、`scren=1`、`txen=0`，禁光）。
- 写 `0x4400 = 0x06`（`txen=1`、`scren=1`）后读回 `0x02`（`txen=1`），
  UX3326 `tx_dbm = -2.62 dBm`、`bias_ma = 17.67 mA`，激光正常出光。
- 写 `0x4400 = 0x02` 同样可开光。

## 2. xpondrv 管理写接口（UDP 127.0.0.1:34567）

原厂 `xpondrvARM32.bin` 的 `msg_onu2olt_init()` 创建 UDP socket 并绑定
`127.0.0.1:34567`，由 `handle_onu_process_msg_task_func()` 循环处理。
报文格式（小端）：

```
请求: u32 msg_id | u32 in_len | payload[in_len]
应答: u32 msg_id | u32 out_len | payload[out_len]
```

`onu2miniolt_func_init()` 注册的写消息（`reg_onu2miniolt_msg_handle`）：

| msg_id | 名称 | in_len | 底层调用 | payload |
| --- | --- | --- | --- | --- |
| `0x0e` | set_dnopt_enable | 8 | `oltPonLinkSetOpticalInfo` → `configLinkTransceiverOperate` → `xpdrv_IOCtrl(0,0x61)` → `Drv_SetPonTxDis` | `u16 link_id, u16 pad, u32 tx_dis`（`tx_dis=0` 开光，`1` 关光） |
| `0x0f` | set_subonu_enable | 12 | `ponLinkOperationSn` | `u32 op, u8 sn[8]`（`op=0` 禁单个 SN，`1` 启单个 SN，`2` 启全部 SN，`3` 禁全部 SN） |
| `0x0a` | set_max_onu_cnt | 4 | `omci_set_max_onu_cnt` | `u32 count` |
| `0x0d` | set_roguedetect_enable | 1 | `set_roguedetect_enable` | `u8 enable` |
| `0x12` | set_OnuBlackSn | 12 | `set_OnuBlackSn` | SN/黑名单结构 |
| `0x13` | deactivate_onu_mac | 8 | `deactivate_onu_mac` | MAC |
| `0x11` | set_omci_remotedebug | 0x22 | `set_omci_remotedebug` | 见原厂结构 |

只读消息（用于状态查询）：

| msg_id | 名称 | in_len | out_len | 说明 |
| --- | --- | --- | --- | --- |
| `0x01` | omci_get_optical_info | 8（SN） | 0x18 | `u32 status` + 5 个 u32（OMCI 光信息查询，需 ONU 处于 O5） |
| `0x05` | get_onu_state | 8 | 0x58c | `u32 status, u32 count, u32 working`，随后 `count` 条 0x2c 字节记录（`record[0..7]=SN`，`record[8]=OLT MAC 状态`，`record[0x0c]=online/working 标志`，`record[0x18]=映射状态`） |
| `0x06` | get_miniolt_optical_module_info | 0 | 0x18 | 光模块信息 |
| `0x07` | get_miniolt_pm_info | 0 | 0x30 | PM 统计 |
| `0x09` | omci_get_onu_cpu_mem_usage | 8 | 0x0c | ONU CPU/内存 |
| `0x0b` | get_onu_delay_info | 8 | 0x0c | 测距/时延 |

实测结果（本机）：
- `msg 0x0e` payload `{link=0, tx_dis=1}`：`0x4400` 变为 `0x03`，`bias_ma=0`、
  `tx_dbm=null`（关光）。
- `msg 0x0e` payload `{link=0, tx_dis=0}`：`0x4400` 变为 `0x02`，
  `bias_ma=17.67 mA`、`tx_dbm=-2.62 dBm`（开光）。
- `msg 0x0f` payload `{op=2, sn=0}`：返回 `status=0`，底层执行
  `OltEnableAllOnuSn` → `EnableAllOnuSn` + `OltSnAcquisition`
  （`ponLinkStopSnAcquisition` + `ponLinkStartSnAcquisition`）。

## 3. 辅助工具 `fttr-ctl`

`package/zte/zte-g7615-fttr-olt/src/fttr-ctl.c` 封装了上述接口：

```sh
fttr-ctl tx on|off                 # msg 0x0e，开/关 1490nm 激光
fttr-ctl sn all|one on|off         # msg 0x0f，SN 准入控制
fttr-ctl reg-read <hex_addr>       # /dev/peripheral ioctl 0x35
fttr-ctl reg-write <hex_addr> <hex_val>  # ioctl 0x36
fttr-ctl query <msg_id> [hex]      # 任意 xpondrv 消息
fttr-ctl onus                      # msg 0x05，输出 ONU 列表 JSON
fttr-ctl init                      # 等 xpondrv 就绪后开光 + 开启全部 SN
```

`zte-g7615-fttr.init` 在启动 `xpondrv` 后调用 `fttr-ctl init`；
`luci.zte_fttr` 的 `olt_action` 将 `laser_on`/`laser_off` 映射到
`fttr-ctl tx on/off`，`rescan` 映射到 `fttr-ctl sn all on`，
`get_dashboard.onus` 通过 `fttr-ctl onus` 读取原厂 ONU 列表。

## 4. 尚未打通的部分

- 开光并执行 `msg 0x0f op=2` 后，`msg 0x05` 的 `count` 仍为 0；华为从猫尚未
  完成测距/注册。下一步需要确认原厂 `miniolt`/`fttr` 管理进程在启动时通过
  `libctsgw.so` 插件接口发送的 OLT 链路激活/协议配置序列（`oltPonLinkActive`、
  `oltPonLinkSetProtocolPara` 等），或确认华为从猫的 PON 制式是否与本机下行
  OLT 一致。

## 5. 子猫上线与 working 状态（后续实测）

使用未 strip 的 `xpondrvARM32.bin`（含 `.symtab`/`.strtab`，仓库里的
`files/blobs/xpondrvARM32.bin` 即为该版本）后，xpondrv 的 SysV 命令队列可以
通过内置 mini-C 符号解析器直接调用内部函数。关键发现：

- SysV 队列 key `1107492865`，`msqid` 动态；ARM32 的 `msgsnd` 系统调用号是
  **301**（不是 242）。命令格式：`:shell命令;` 走 `system()`，其他走 mini-C
  解析器（例如 `{Get_Chip_Name();}`、`{SetMacOnuStateActive(0,1);}`）。
- 符号解析器使用的当前符号表指针在 BSS `0x7d8948`，初始为 0；需要把它设为
  `0x7d8940`（已加载 ELF 链表头）才能解析符号。
- 原厂 `miniolt`/`fttr` 启动时会设置以下状态，缺失时 OLT MAC 虽能发现 SN
  （`msg 0x05` count=1），但 SN 事件不会进入加网/激活流程：
  - `GetLineCardStatus()` 全局字节 `0x7d8f48` = 1（`procOltRecvOnuSnMsg()`
    在 `GetLineCardStatus()!=1 && getMuxOnuRegTestMode()==0` 时直接丢弃 SN
    事件）；
  - `setAuthModeAllSn(1)` 全局字节 `0x7ef348` = 1；
  - `Sub_SetLinkConfigAddTmpOnu(link, 1)` 设置链路配置字节
    `0x82c964 + link*0x3e + 0x5ac01`（link 0 即 `0x887565`）= 1。
- 本地 ONU 表指针在 `0x7e9ff0`，每项 `0x1bc` 字节；host ONU 1 在表头。
  已实测 `addOnuToMacAndTable(0, sn, 0, 0)`（sn 为 8 字节 SN）会把子猫加入
  本地 ONU 表（SN 在项内 `+5`，used 在 `+0x1ad`），并且 `getWorkingOnuCnt(0)`
  会短暂变为 1；但 xpondrv 随后会崩溃/重启，本地项的状态字段
  `+0xf1`（6=working）、MAC ID `+0x19b`、有效标志 `+0x19d` 尚未被完整设置。
- `autoConfigOnuService(link, host_onu)` 是原厂自动配置 T-CONT/GEM/OMCI 的入口
  （内部调用 `add_tcont_mac`、`add_unicast_gemPort_mac`、
  `testCfgOnuOmciService`），但要求 `getMacIdByMuxMap(link, host_onu)` 返回
  非广播 MAC ID；目前本地项 `+0x19d=0`、`+0x19b=0xff`，所以直接调用会提前
  返回。手工补齐这两个字段后再调用 `autoConfigOnuService(0,1)` 仍会导致
  xpondrv 崩溃，说明还缺少原厂 `miniolt`/`fttr` 的完整 T-CONT/GEM/OMCI
  配置顺序。

当前设备状态：`xpondrv` 可稳定运行，华为 GPON 子猫可被发现（`msg 0x05`
count=1，SN `48575443d0c6e7b3`），但 `working=0`；需要继续复现原厂
`miniolt`/`fttr` 在子猫上线后的 T-CONT/GEM/OMCI 配置序列，才能让子猫进入
working 状态并稳定转发业务。

## 6. 启动时的状态复现与 watchdog

- `zte-g7615-fttr.init` 启动 xpondrv 后，由 `fttr-watchdog.sh`（独立 procd
  instance，避免 `( ... ) &` 子 shell 阻塞 rc.common 的 start 调用）轮询
  xpondrv PID：每次 PID 变化就写 `0x7d8f48=1`、`0x7ef348=1`、`0x887565=1`
  并执行 `fttr-ctl init`（msg 0x0e 开光 + msg 0x0f 全量 SN 许可）。
- 重启流程实测：service start 约 50 秒后 `msg 0x05` 重新出现子猫
  （count=1、state=255）。期间曾观察到一次 `getWorkingOnuCnt(0)` 返回 1
  （本地 ONU 项 `+0xf1` 短暂到 6，即 working），紧接着 xpondrv 崩到
  crash loop（7 crashes）被 procd 停止；之后再 restart，本地项 `+0xf1`
  仍为 0（used=1、macid=0xff）。说明补齐 line-card/auth/add-tmp-ONU 三元状态
  后，内部状态机能把子猫推进到 working，但随即崩溃——剩余缺口仍是原厂
  `miniolt`/`fttr` 的 T-CONT/GEM/OMCI 配置序列（缺它时 working 态不稳）。
  > 更正：见第 7 节——上面这次 `getWorkingOnuCnt()` 的返回值是 mini-C 符号
  > 地址偏差导致的误判（实际调到了别的函数），该次崩溃也是同一原因。

## 7. mini-C 符号地址偏差（+0x10000）与修正

- 用 procd 的 `procd_set_param limits core="unlimited"` 打开 core dump
  （`/proc/sys/kernel/core_pattern=/tmp/%e.%t.%p.%s.core`）后，触发了一次崩溃并
  拿到 core：崩溃线程 `pc=0xc94134`（落在 .rodata 字符串中）、`lr=0x1686a0`
  （`call_outer_fun` 的 `blx r4` 返回点）、`r4=0x476060`。
- 原因：`parse_symbol()` 的符号地址公式是
  `addr = st_value - node[0x34] + node[0x2c]`；xpondrv 的 ELF node 上
  `node[0x2c]=0x10000`（映射基址）而 `node[0x34]=0`，于是所有符号都被加上了
  `+0x10000`：`testSetOnuWorking`(0x466060) 被解析成 0x476060（rodata 字符串）
  → `blx` 跳到数据区 SIGSEGV。修正：把 node+0x34 写成 0x10000
  （`head=*(u32*)0x7d8940; *(u32*)(head+0x34)=0x10000`）后 `{Get_Chip_Name();}`
  返回 2（正确），`getWorkingOnuCnt(0)`=0、`isOltPonLinkActive(0)`=1、
  `isAuthModeAllSn()`=1、`getBroadCastOnuId(0)`=0xff、`getMacIdByMuxMap(0,1)`=0xff。
  此前所有 mini-C 调用的返回值都要按此更正（例如 `getWorkingOnuCnt` 实际调到了
  `checkIsTurnOffLaserAlwaysOn`、`isOltPonLinkActive` 实际调到了 `AddTcontParameter`）。
- 修正符号后用 mini-C 走通了「手工做 ONU 上线配置」的前几步（均在 1 台设备上实测）：
  1. `testSetOnuWorking(0,1)` → 本地 ONU 项 `+0xf1`=6，`getWorkingOnuCnt(0)`=1，
     `msg 0x05` 的 working=1；xpondrv 不崩。
  2. `testAddMuxOnu(0,1,1,sn_ptr)`（type=1，sn 为 8 字节）→ `getMacIdByMuxMap(0,1)`=1，
     `msg 0x05` 的 `record[8]`（OLT MAC 状态）从 0xff 变 1。
  3. `getFirstServiceAllocIdInOnuTbl(0,1,&out)`→ret 0、out=0x100；
     `getFirstGemportIdInOnuTbl(0,1,&out)`→ret 0、out=0x100。
  4. `autoConfigOnuService(0,1)` 真正执行 `testCfgOnuOmciService`：依次
     `Sub_ResetMib` → `Sub_CreateMacBdgSrvPrf` → `Sub_SetTcont` →
     `Sub_CreateGemPort` → `Sub_CreateGemItwTP` → `Sub_CreateMacBdgPortCfgData`
     → `Sub_CreateVlanTagFltData`，不崩。
  5. 再调 `testSetOnuWorking(0,1)` 后本地项 `+0xf1` 变 2（不再是 6），
     `getWorkingOnuCnt(0)`=0；`mini-olt` RX 仍为 0（ONU 侧 OMCI 没有回包）。
- 结论：此前“working 后崩”的观察是符号地址偏差造成的误操作；修正符号后
  xpondrv 可以稳定接受上述「手工配置」调用而不再崩溃。剩余问题变成：真正的
  OMCI 交互（`mini-olt` RX=0，OMCI 无回包）以及从当前中间态回到 working。
