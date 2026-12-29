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
| `0x05` | get_onu_state | 8 | 0x58c | `u32 status, u32 count, u32 working`，随后 `count` 条 0x2c 字节记录（`record[0..7]=SN`，`record[8]=state`） |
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
