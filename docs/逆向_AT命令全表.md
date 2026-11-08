# 原厂固件 AT 命令全表（运行时 + 静态交叉验证）

来源：`_dumps/flash_4m.bin` 中 `AT+` 字符串静态提取（71 个），
用法由真机原厂固件 `AT+XXX=?` 实测（COM5 ATCI，115200）。

> 命令间隔需 ≥0.2 s，发太快会导致 ATCI 缓冲堆积、后续命令无响应。
> `AT+EMMC=?` 有 unmount 副作用，查询后会看到 `emmc unmount success`，需 `AT+EMMC=1` 重新挂载。

## 显示 / 触摸 / 输入

| 命令 | 用法 / 说明 |
|---|---|
| `AT+ELCM` | +ELCM:("0: red","1: green","2: blue","3: WB","10: black","11: white","12: WB")  /  OK |
| `AT+LCMTEST` | （未逐一实测，见固件字符串） |
| `AT+ECTP` | AT+ECTP=(<X1>,<Y1>):<action_index>;(<X1>,<Y1>):<action_index> |
| `AT+TPDEBUG` | +TPDEBUG=("0: close tp debug","1: open tp debug |
| `AT+EPENURC` | +EPENURC=(0,1)  /  OK |
| `AT+EKEYURC` | +EKEYURC=(0,1)  /  OK |
| `AT+EKP` | AT+EKP=<key_number>:<action_index> |
| `AT+EPOWERKEY` | <action index>=1, simulate POWERKEY short press |
| `AT+LONGPRESS` | +LONGPRESS=("1: enable longpress","0: disable longpress |
| `AT+ELED` | +ELED=("1: R LED turn off","2: G LED turn off","3: B LED turn off","4: R LED turn on","5: G LED turn on","2: B LED turn on")  /  OK |

## 电源 / 电池 / 时钟

| 命令 | 用法 / 说明 |
|---|---|
| `AT+EPMUREG` | +EPMUREG=(0,1)  /  OK |
| `AT+EREG` | +EREG=(0,1)  /  OK |
| `AT+ERTCREG` | +ERTCREG=(0,1)  /  OK |
| `AT+ERTC` | +ERTCREG=(0,1)  /  OK |
| `AT+ERTC32K` | （未逐一实测，见固件字符串） |
| `AT+RTCTEST` | （未逐一实测，见固件字符串） |
| `AT+ECHAR` | +ECHAR=(0,1)  /  OK |
| `AT+BATPERCENT` | +BATPERCENT=("1: get battery percent" |
| `AT+ENTERSLEEP` | （未逐一实测，见固件字符串） |
| `AT+EWDT` | （未逐一实测，见固件字符串） |

## 传感器 / GPS

| 命令 | 用法 / 说明 |
|---|---|
| `AT+ESENSOR` | CWM SDK-VER: v15.1804A110 FW-VER: hw type: 5254 hw ver: 0001 bl ver: 0000 os ver: 0015 variant ver: 1804a190 |
| `AT+ESENSOR2` | （未逐一实测，见固件字符串） |
| `AT+ESENSORTEST` | （未逐一实测，见固件字符串） |
| `AT+EGPSC` | （未逐一实测，见固件字符串） |
| `AT+EGPSS` | （未逐一实测，见固件字符串） |
| `AT+GPSTEST` | （未逐一实测，见固件字符串） |
| `AT+POWERGPS` | （未逐一实测，见固件字符串） |

## 蓝牙 / 网络

| 命令 | 用法 / 说明 |
|---|---|
| `AT+EBTADDR` | ERROR |
| `AT+EBTAT` | （未逐一实测，见固件字符串） |
| `AT+EBTEDL` | （未逐一实测，见固件字符串） |
| `AT+EBTER` | （未逐一实测，见固件字符串） |
| `AT+EBTPW` | （未逐一实测，见固件字符串） |
| `AT+EBTSHC` | （未逐一实测，见固件字符串） |
| `AT+EBTTB` | （未逐一实测，见固件字符串） |
| `AT+EBLT` | （未逐一实测，见固件字符串） |
| `AT+BTAPP` | atci_cmd_btapp  test OK |
| `AT+HOGP` | （未逐一实测，见固件字符串） |
| `AT+WIFI` | （未逐一实测，见固件字符串） |
| `AT+WIFIEM` | （未逐一实测，见固件字符串） |
| `AT+IPERF` | （未逐一实测，见固件字符串） |
| `AT+PING` | （未逐一实测，见固件字符串） |

## 存储 / 升级 / 日志

| 命令 | 用法 / 说明 |
|---|---|
| `AT+EMMC` | +EMMC:("0: unmount","1: mount","2: query")  /  OK  /  +EMMC:0  /  emmc unmount success  OK |
| `AT+EMSDC` | （未逐一实测，见固件字符串） |
| `AT+OPENDISK` | （未逐一实测，见固件字符串） |
| `AT+FOTA` | （未逐一实测，见固件字符串） |
| `AT+FT` | （未逐一实测，见固件字符串） |
| `AT+MRIP` | （未逐一实测，见固件字符串） |
| `AT+ENVDM` | AT+ENVDM - Read, write or reset value of data item according to NVDM.  /  usage:  /     Read value of data item: AT+ENVDM=0,<group>,<data_item>  /    … |
| `AT+SYSLOG` | +SYSLOG:  /  (AT+SYSLOG?, query for the current setting)  /  (AT+SYSLOG=<module>,<log_switch>,<print_level>, config module's setting)  /  (<log_switch… |
| `AT+OPENSYSLOG` | （未逐一实测，见固件字符串） |
| `AT+ATLOG` | （未逐一实测，见固件字符串） |
| `AT+UTILIZATION` | （未逐一实测，见固件字符串） |
| `AT+MEM` | （未逐一实测，见固件字符串） |
| `AT+EPORT` | AT+EPORT - show or modify serial port assignment and switch.  /  usage:  /     Serial port show:   AT+EPORT=0  /     Serial port assign: AT+EPORT=1,<o… |
| `AT+EVERINFO` | ERROR |

## 系统 / 测试

| 命令 | 用法 / 说明 |
|---|---|
| `AT+CLOCK` | （未逐一实测，见固件字符串） |
| `AT+CPUFGET` | （未逐一实测，见固件字符串） |
| `AT+CPUFSET` | （未逐一实测，见固件字符串） |
| `AT+DVFSDBG` | （未逐一实测，见固件字符串） |
| `AT+EAUDIO` | （未逐一实测，见固件字符串） |
| `AT+ECRYPTO` | （未逐一实测，见固件字符串） |
| `AT+SM` | （未逐一实测，见固件字符串） |
| `AT+TEST` | （未逐一实测，见固件字符串） |
| `AT+TESTCMD` | （未逐一实测，见固件字符串） |
| `AT+MONKEY` | （未逐一实测，见固件字符串） |
| `AT+MONEKY` | （未逐一实测，见固件字符串） |
| `AT+SENDCMD` | （未逐一实测，见固件字符串） |
| `AT+RESTOREFAC` | （未逐一实测，见固件字符串） |
| `AT+CAPID` | （未逐一实测，见固件字符串） |

## 其余

`AT+EGPIO`、`AT+EVIB`

## 关键实测片段

```
AT+ESENSOR=?   -> CWM SDK-VER: v15.1804A110 FW-VER: hw type: 5254 ...
AT+BATPERCENT=1 -> Battery Percent:1
AT+EVIB=?      -> 0:off / 1:2.8V / 2:3.0V / 3:3.3V
AT+EWDT=?      -> 1: trigger wdt reset
AT+OPENSYSLOG=1 -> write nv OK
AT+EPORT=0     -> syslog = 5 ; atci = 4
```
