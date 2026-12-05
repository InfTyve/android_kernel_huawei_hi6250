# ci/ —— hi6250（荣耀 9i / LLD-AL20）内核构建

## 为什么不用 `merge_hi6250_defconfig`

开源包里那份 defconfig **不等于 ROM 实际使用的内核配置**。实测两者差 80 多项，其中几项直接影响能不能开 WiFi：

| 配置 | 出厂内核 | 开源 defconfig |
|---|---|---|
| `CONFIG_LOCALVERSION` | `""` | `"-TeYun@114514"` |
| `CONFIG_CRYPTO_RSA` | `y` | `n` |
| `CONFIG_DM_SNAPSHOT` | `y` | `n` |
| `CONFIG_HW_VOWIFI` | `y` | `n` |
| `CONFIG_GCC_PLUGIN_RANDSTRUCT` | `y` | `n` |
| `CONFIG_BPF_JIT` / `CONFIG_MEMCG` | `n` | `y` |

`ci/configs/kernel-orig.config` 是**从原厂 `kernel.img` 里直接提取**的（镜像带 `IKCONFIG`，gzip 解压后找 `IKCFG_ST`），只做了两处必要删减：

- `MODULE_SIG*` —— 原厂用 `huawei_signing_key.pem` 签名，私钥不在开源包里，留着编不过
- `GCC_PLUGIN_RANDSTRUCT/STRUCTLEAK` —— 需要 GCC 插件头文件，AOSP 4.9 工具链没带

## vermagic 是 WiFi 能不能用的关键

```
4.9.148 SMP preempt mod_unload modversions aarch64
```

`/vendor/lib/modules/*.ko` 是华为用私钥签好、按上面这串编译的。内核的 `vermagic` 只要差一个字符，模块全部拒绝加载（`dmesg` 里刷 `version magic ... should be`），WiFi 就会「能开能扫、一连就断」。

`vermagic` = `uname -r` + `SMP` + `preempt` + `mod_unload` + `modversions` + `aarch64`。

所以 **`CONFIG_LOCALVERSION` 不能写任何东西**，写了就进 `uname -r`，进而进 `vermagic`。想在内核里留名字，写在 `KBUILD_BUILD_USER` / `KBUILD_BUILD_HOST` 上——它们只出现在 `/proc/version` 的括号里，不进 `vermagic`：

```
Linux version 4.9.148 (TeYun@114514) (gcc version 4.9.x ...) #1 SMP PREEMPT
```

## 三个构建目标

| target | 源码 | uname -r | KernelSU | 用途 |
|---|---|---|---|---|
| `stock` | `original-4.9.148` 分支（原厂源码） | 4.9.148 | 无 | 行为等同官方内核，救砖 / 对照 |
| `ksu` | `master`（4.9.171 + KSU） | 4.9.171 | 有 | 新内核，vendor 模块不匹配 |
| `ksu-compat` | `master`（4.9.171 + KSU） | 4.9.148 | 有 | 新内核 + 让 vendor 模块继续加载 |

`ksu-compat` 的做法是在编译前把 `Makefile` 的 `SUBLEVEL` 改回 148，源码内容仍是 4.9.171。`CONFIG_MODVERSIONS` 的 CRC 由头文件声明算出，stable 补丁多数只改 `.c` 实现，所以 CRC 大概率不变——但这只是「大概率」，刷完要用 `adb shell dmesg | grep -E 'version magic|disagrees'` 验证。

## KernelSU：必须用 manual hook

4.9 不能用 `KSU_KPROBES_HOOK`。它的 syscall tracepoint 回调运行在关抢占的 RCU 上下文里，但 KSU 会在回调中调用 `prepare_creds()` / `commit_creds()` / `GFP_KERNEL` 分配这类可睡眠函数；init 在 `post-fs-data` 阶段 exec `ksud` 时命中，表现就是卡开机第二屏（无 KSU 的 stock/noksu 能正常开机）。

因此 KSU 目标固定 `CONFIG_KSU_MANUAL_HOOK=y`，并在以下 5 处插桩：

| 文件 | 函数 | 调用 |
|---|---|---|
| `fs/exec.c` | `do_execveat_common` | `ksu_handle_execveat(&fd, &filename, &argv, &envp, &flags)` |
| `fs/open.c` | `SYSCALL_DEFINE3(faccessat)` | `ksu_handle_faccessat(&dfd, &filename, &mode, NULL)` |
| `fs/read_write.c` | `vfs_read` | `ksu_handle_vfs_read(&file, &buf, &count, &pos)` |
| `fs/stat.c` | `SYSCALL_DEFINE4(newfstatat)` | `ksu_handle_stat(&dfd, &filename, &flag)` |
| `kernel/reboot.c` | `SYSCALL_DEFINE4(reboot)` | `ksu_handle_sys_reboot(magic1, magic2, cmd, &arg)` |

`setresuid` 走 manual 模式下的 LSM `task_fix_setuid`，不需要额外改 `kernel/sys.c`。

## 刷入

```bash
fastboot --disable-verification flash vbmeta ven/vbmeta.img
fastboot flash kernel kernel-4.9.148-stock.img
fastboot -w          # 换 config 后建议清数据，首次开机慢
```

镜像尾部 AVB 签名无法重签（没有华为私钥），所以必须先关验证。
