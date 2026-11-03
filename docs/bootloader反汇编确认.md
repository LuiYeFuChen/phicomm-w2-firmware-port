# 原厂 bootloader 反汇编确认：下载模式到底在哪一层

> 本文回答一个问题：**"USB / BROM 下载模式"这套功能，是硬件自带的，还是固件里写的？**
>
> 方法：把启动链上工程量最大的那份代码 —— flash 里的 bootloader —— 反汇编，
> 逐层确认它有没有这套功能。

---

## 0. 先说素材边界（必须先讲清楚）

> **2026-11-03 更新：这一节已被实证推翻，结论升级为"已证明"。**
>
> 当天通过 BROM 握手（`tools/brom_probe.py`）+ `READ32(0xD1)` 回读（`tools/brom_dump.py`）
> 实际读出了 W2 flash 的 `0x08000000~0x08010000`：64KB / 0.2 秒 / md5 `764442ebbc68b1f498054561af7228f7`。
>
> 回读镜像里包含 `Jump to addr`、`mt2523_hdk`、`FOTA update success`、`system reset by WDT`
> 四条只属于这份 bootloader 的字符串 —— **W2 出厂的就是 MTK 这份，只是重编过**（多了一条 `cpsid i`，
> 字面量池整体后移 3 条指令，非逐字节相同）。
>
> 因此下文对 SDK 二进制的全部分析，**直接适用于 W2**，不再是"推定"。
> 只有一小段仍然只能靠 SDK 版本说明：W2 那份的构建时间戳（未在 64KB 里检索到同样格式）。
>
> 原始回读件不入库（`*.bin` 已在 `.gitignore`），只记录 md5 与关键偏移。

以下保留最初的边界说明，作为过程记录。

**手上没有 W2 出厂 bootloader 的原始镜像。** U 盘模式只暴露 `SYSTEM` 一个分区，
flash `0x08000000` 那 64KB 读不到（见 `救砖流程.md` §前提）。

所以本文反汇编的是 **MediaTek 随 LinkIt SDK 一起发布的、可直接烧写的 bootloader 二进制**：
`third_party/linkit_sdk/project/mt2523_hdk/apps/bootloader/` 下三个 IDE 各一份，**都是预编译产物，不是源码现编**：

| 文件 | 大小 | MD5 |
| --- | --- | --- |
| `GCC/bootloader.bin` | 34 596 = 0x8724 | `6a82179c2386b32d5be87bdaef681d85` |
| `MDK-ARM/bootloader.bin` | 49 112 = 0xBFD8 | `5d47de19fb5f78c16f6445efe861c3f9` |
| `EWARM/bootloader.bin` | 34 312 = 0x8608 | `434af488297db3cd9753ee6213bd338b` |

`project/mt2523_hdk/apps/iot_sdk_demo/GCC/Build/mt2523_bootloader.bin` 与 GCC 那份
**MD5 完全相同**（`6a8217…`），说明 GCC 构建是整个 SDK 的默认烧写件。

**证据等级标记**（全文通用）：

| 标记 | 含义 |
| --- | --- |
| 【已证明】 | 二进制 / 反汇编 / 源码直接可见，可复现 |
| 【推定】 | 由已证明事实 + 官方 datasheet 推出，未在 W2 上取到 flash |
| 【待证】 | 必须回读 `0x08000000` 才能定论 |

---

## 1. 布局：它管哪一段地址（【已证明】）

链接脚本 `GCC/bootloader.ld`：

```ld
MEMORY
{
  TCM (rwx)    : ORIGIN = 0x04006000, LENGTH = 136K   /* 运行时 */
  ROM_BL(rx)   : ORIGIN = 0x08000000, LENGTH = 64K    /* 烧写位 */
}
```

所有段都是 `>TCM AT >ROM_BL`（VMA 在 TCM，LMA 在 flash）。

反汇编里直接读出来的常量（常量池原文，MDK 版带符号）：

| 函数 | 返回 | 含义 |
| --- | --- | --- |
| `bl_custom_cm4_start_address` | `0x08010000` | **交给应用的入口地址** |
| `bl_custom_fota_start_address` | `0x08260000` | FOTA 暂存区 |
| `bl_custom_fota_size` | `0x180000`（1.5 MB） | FOTA 区大小 |
| `bl_custom_rom_baseaddr` | `0x08000000` | flash 基址 |

`0x08010000` 与本工程固件的链接入口**完全一致**（`Reset_Handler` = 0x08010000，
entry = 0x8010001）。这不是巧合，是同一套分区约定：**bootloader 占 `0x08000000`+64K，
应用从 `0x08010000` 开始。**

GCC 那份实际只有 34 596 字节（0x8724），占 64K 窗口的 **52.8%**，余量充足。

---

## 2. `bl_main` 反汇编：一条直线，没有任何模式判断（【已证明】）

```
0400a0d0 <bl_main>:
 400a0d0:  b510        push  {r4, lr}
 400a0d2:  f7ff fea1   bl    4009e18 <bl_hardware_init>
 400a0d6:  f7ff fc5b   bl    4009990 <bl_fota_process>
 400a0da:  f001 f8b5   bl    400b248 <bl_set_usb_sleep>
 400a0de:  f001 f8ef   bl    400b2c0 <bl_start_user_code>
 400a0e2:  2000        movs  r0, #0
 400a0e4:  bd10        pop   {r4, pc}
```

四个调用，**无分支、无返回值判断、无循环、无轮询**。

`bl_start_user_code`：

```
0400b2c0 <bl_start_user_code>:
 400b2c0:  b510        push  {r4, lr}
 400b2c2:  f7fd fd25   bl    4008d10 <bl_custom_cm4_start_address>   @ r0 = 0x08010000
 400b2c6:  4604        mov   r4, r0
 400b2c8:  4602        mov   r2, r0
 400b2ca:  a104        add   r1, pc, #16        @ "Jump to addr %x\n\r"
 400b2cc:  2000        movs  r0, #0
 400b2ce:  f7ff f95a   bl    400a586 <bl_print>
 400b2d2:  4620        mov   r0, r4
 400b2d4:  e8bd 4010   ldmia.w sp!, {r4, lr}
 400b2d8:  f7fb b918   b.w   400650c <JumpCmd>

0400650c <JumpCmd>:
 400650c:  f040 0001   orr.w r0, r0, #1     @ 置 bit0 选 Thumb 态
 4006510:  4700        bx    r0
```

**如果 bootloader 有"进下载模式"这个功能，它必然出现在这 4 步之间的某处**
（判断 strap 电平 / 等主机握手 / 超时分支）。这里一步都没有 —— 它拿到地址就直接 `bx` 过去。

启动链因此是：

```
上电
 └─ 片内 mask ROM（BROM）  ← 决定走下载模式还是正常启动
     └─ [正常启动] flash 0x08000000 的 bootloader
         ├─ bl_hardware_init   时钟 / EFUSE CAPID / PMIC / EMI / PLL / NOR
         ├─ bl_fota_process    eMMC FAT 里的 FOTA.bin → LZMA 解压 → 写 flash → SHA-1 校验
         ├─ bl_set_usb_sleep   USB PHY 进省电态、关 USB 时钟门（就这一件事）
         └─ bl_start_user_code bx 0x08010000   ← 换成本工程的固件
```

---

## 3. 符号表：这份 bootloader 里没有 USB 设备栈（【已证明】）

MDK 那份 `.axf` 是带完整符号表 + debug info 的 ELF，函数符号 **452 个**
（`nm` 共 630 个符号，剔除 `$v0` / `__aeabi_*` 编译器辅助后）。**和 USB 相关的只有三个**：

| 符号 | 作用 |
| --- | --- |
| `hal_usbphy_poweron_initialize` | PHY 上电、开 A2D LVSH |
| `hal_usbphy_save_current` | 把 DP/DM 拉到省电态、关 OTG 比较器 |
| `bl_usb_low_power_setting` | 上面两个的封装，顺带关 usbsif 时钟门 |

**没有** `musb_*`、**没有** `usbd_*`、**没有** `USB_Setup`、**没有** `ep0`、
**没有** `cdc_*`、**没有** `scsi_*`。

也就是说：它连"被枚举成一个 USB 设备"的能力都不具备。
顺带一提，符号表里有完整的 eMMC 栈（`msdc_*` / `mmc_*` / `sd_*`）、FAT 栈（`f_*` / `disk_*`）、
LZMA 解码器、`mbedtls_sha1` —— 这些全是给 FOTA 用的，不是给下载用的。

---

## 4. 寄存器证据：从不碰 USB 控制器（【已证明】）

`driver/CMSIS/Device/MTK/mt2523/Include/mt2523.h:188-189`：

```c
#define USB_BASE             0xA0900000  /* USB 控制器（MUSB） */
#define USB_SIFSLV_BASE      0xA0910000  /* USB SIFSLV（UTMI PHY） */
```

在全镜像里按小端常量搜这两个地址：

| 常量 | `GCC/bootloader.bin` | `MDK-ARM/bootloader.bin` |
| --- | --- | --- |
| `0xA0900000`（**控制器**） | **0 次** | **0 次** |
| `0xA0910000`（PHY） | 2 次（偏移 0x2FD8 / 0x30E8） | 1 次（偏移 0xBEC4） |

`hal_usbphy_poweron_initialize` 的反汇编也印证基址是 PHY：它写的是 `+0x800` / `+0x81C` /
`+0x820` / `+0x868` / `+0x86C`，**全是 `USBPHY_REGISTER_T` 块内偏移**。

> 结论：bootloader 只给 PHY 做过"省电收尾"，**从未写过控制器寄存器**。
> 不写控制器 → 不上拉 DP → 不会枚举 → 不可能收到、也不可能响应下载命令。

---

## 5. 字符串证据：171 条全量字符串，没有一条和下载有关（【已证明】）

GCC 那份 34.5KB 里可读字符串（≥8 字符）共 **171 条**，去噪后分类：

| 类别 | 代表字符串 |
| --- | --- |
| FOTA | `LZMA decode begin:` / `FOTA update success` / `integrity check pass` / `updating marker exist` / `fota_head_buf.m_bin_info[0].m_sig_length = %x` |
| PMIC | `Find MT6385 PMIC CHIP ID` / `Find MAX14745 PMIC CHIP ID` / `ERROR : not Find any PMIC CHIP ID` |
| 时钟 / DCXO | `EFUSE CAPID = %u` / `[HFOSC] Before K = %d` / `UPLL freq measured by LFOSC = %d` |
| flash / EMI | `NOR_init` / `custom_setEMI` / `EMI_CONM = %x` / `PSRAM Memory Test Pass!!` |
| 调试 | `Jump to addr %x` / `set CP10 and CP11 Full Access` / `bl_uart_init` |
| 构建戳 | `2017/05/17 14:44:10 GMT +08:00` / `mt2523_hdk` |

**没有** `download`、`BROM`、`handshake`、`preloader`、`Download Agent` 任何一条。
唯一带 "usb" 字样的，是 PHY 省电那条 `bl_usb_low_power_setting start`。

### 5.1 两个容易误读的字符串，先排除掉

**（a）`sig_len = %d` / `dump sig = ` —— 不是签名验证**

FOTA 头里确实有 `m_sig_length` / `m_sig_offset` 字段，但全镜像的密码学符号**只有 `mbedtls_sha1_*`**：

```
mbedtls_sha1 / _starts / _update / _finish / _process / _clone / _free / _init
```

**没有任何 RSA / ECDSA / AES 符号**。所以那个 "sig" 是 SHA-1 摘要（完整性校验），
不是公钥签名验证。这与之前"MT2523 走 LEGACY DA、无签名墙"的判断一致。

**（b）`system reset by WDT` —— 不是启动路径判断**

看 `bl_pmic.c:60-68`，这是 MAX14745 PMIC 的 **MT2533 WDT 挂死 workaround**：

```c
/*Workaround for MT2533 WDT issue: If Vcore!=1.2V, WDT reset will make system hang...*/
/*0xa205000c is the register address for WDT status register on MT2533*/
wdt_status = *(volatile unsigned int *)(0xa205000c);
if (wdt_status != 0) {
    bl_print(LOG_DEBUG, "system reset by WDT \n\r");
    bl_pmic_set_register_value(BL_PMIC_I2C_ADDR_max14745, 1, 0x1f, 0xff, 0, 0xc3);
}
```

读 WDT 状态 → 若非 0 就写 PMIC 寄存器复位。**和"要不要进下载模式"毫无关系。**

---

## 6. 于是"下载模式在哪一层"变成一道反证题（【推定】，但闭合）

三条互相独立的事实：

1. **启动顺序**：上电先跑片内 mask ROM，由它决定"进下载模式"还是"从 flash 拷 bootloader 起来"。
   这是 datasheet §2.2 的原文，也是任何 MCU 的固有顺序（【已证明】）。
2. **flash 侧没有下载代码**：本文 §2/§3/§4/§5 从控制流、符号表、寄存器、字符串四个角度都指向同一个结论（【已证明】）。
3. **实机已观测到**：插线即出现 `VID_0E8D & PID_0003`（BROM 的 CDC-ACM），超时 4~15 秒后跳正常启动。
   这次枚举发生在 bootloader 运行**之前**（`真机测试记录.md` §7，5 次窗口实测）（【已证明】）。

⇒ 实现了 USB 下载模式的代码，**既不在 flash 侧，又确实存在于启动链上**，那它只能在 BROM 里。

BROM 是芯片出厂掩膜 ROM，datasheet 原文 *"its content is unchangeable"*：
**不可读、不可改、不属于任何固件工程，也就无法被任何固件"打开"或"关闭"。**

### 结论

> **这个功能是芯片 ROM 自带的，属于硬件层。**
> 不是谁的固件写的，不可能是我们固件的一部分，也不受我们固件影响。

### 旁证：SDK 里那组 USBDL 宏是死代码

`driver/board/mt25x3_hdk/bootloader/core/inc/bl_mtk_bb_reg.h:48-50`：

```c
#define BL_RETN_USBDL_TYPE_MASK        0x00000002  /* 0: BROM USBDL; 1: BL USBDL */
#define BL_RETN_USBDL_BY_FLAG_EN       0x00000004  /* 0: Disabled; 1: Enabled */
#define BL_RETN_USBDL_TRIGGERED_BY_BL  0x00000080
```

全 SDK 检索：这三行**除定义外零引用**，连寄存器基址都没给（同文件的 `BL_GPT_BASE` 有地址，它们没有）。
这是从别的平台抄过来的残留。它恰好说明：MT2523 这条产品线上"由 BL 触发 USBDL"这条路径**没人实现**。

---

## 7. 对本工程的实际影响

| 问题 | 结论 |
| --- | --- |
| 我们的固件需要实现下载模式吗？ | **不需要**。BROM 在 flash 代码之前就已决定，固件写什么都没用。 |
| 刷了自制固件后还能进 BROM 吗？ | **能**。BROM 与 flash 内容无关；且实测"插线即触发"是 USB 自动检测，不依赖按键或 strap。 |
| 刷坏了怎么救？ | 见 `救砖流程.md`：BROM 只读 dump 优先，因为**没有官方镜像可写回**。 |
| 固件该链到哪个地址？ | `0x08010000`，与 `bl_custom_cm4_start_address` 一致（本工程已如此）。 |
| 固件要不要自己做 FOTA？ | bootloader 已经有一套（eMMC FAT 找 `FOTA.bin` → LZMA → 写 flash → SHA-1）。自制固件可以直接复用，也可以用满 `0x08010000 + 2.375MB` 的整段。 |

一句话：**自制固件只占 `0x08010000` 之后的应用段，`0x08000000` 那 64KB 归 MTK 的 bootloader，
再往前归芯片 ROM —— 三层边界清清楚楚。**

---

## 8. 已证实：W2 出厂的 bootloader 就是这一份

2026-11-03 完成回读，两件事都落地了。

**（一）确认是同一个 bootloader**

| 证据 | 内容 |
| --- | --- |
| 特征字符串 | `Jump to addr` @ `0xBF17`、`mt2523_hdk` @ `0xFA95`、`FOTA update success` @ `0xD07E`、`system reset by WDT` @ `0xC4EC` 全部命中 |
| 代码结构 | `Reset_Handler` 与 SDK 版同构：`ldr.w sp` → 拷贝 `.data` 循环（`ldr r3,[r3,r1]` / `str r3,[r0,r1]` / `adds r1,#4`）|
| 差异 | W2 版在偏移 4 处多一条 `cpsid i`，字面量池整体后移 3 条指令；不是逐字节相同，属重编 |

**（二）确认应用从 `0x08010000` 开始**

在 W2 自己的 flash 里反汇编到这两个函数（`0x08004F94`）：

```asm
8004f94:  mov.w r0, #0x08000000    @ bl_custom_rom_baseaddr
8004f98:  bx    lr
8004f9c:  ldr   r0, [pc, #0]       @ bl_custom_cm4_start_address
8004f9e:  bx    lr
8004fa0:  .word 0x08010000         @ ← 跳转目标
```

同时 bootloader 镜像一直占用到 `0xFFED`，尾部只有 19 字节 `FF` ——
**恰好填满 64KB 窗口**，下一个字节就是应用区起点。

这解决了整份验证清单里**唯一能造成不可逆后果**的风险：往 `0x08010000` 写不会踩到 bootloader。

---

*本文所有反汇编均可用以下命令复现：*

```bash
export PATH=/c/w2tc-arm/mingw64/bin:$PATH
cd third_party/linkit_sdk/project/mt2523_hdk/apps/bootloader

# 带符号反汇编（MDK ELF）
arm-none-eabi-objdump -d --no-show-raw-insn MDK-ARM/bootloader.axf > /tmp/bl.asm

# 裸二进制反汇编（GCC 烧写件，LMA 0x08000000，Thumb）
arm-none-eabi-objdump -D -b binary -marm -M force-thumb \
  --adjust-vma=0x08000000 GCC/bootloader.bin
```
