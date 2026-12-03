# EGO-XZ7 (ZYNQ-7020) PetaLinux 運行 Character Device Driver

Demo影片：

## 階段一：Vivado 2018.3 硬體設計
### 1. ZYNQ IP Core 基本設定：

此次作業將 HW2 的中斷 LED 控制功能製成 Character Device Driver，在 PetaLinux 環境運作。  

Block Design Diagram： 
<img width="1193" height="518" alt="Block Design Diagram" src="https://github.com/user-attachments/assets/10bb8437-9f7b-4ce4-ac4a-119070806a78" />

### 2. 驗證與匯出：

執行 Validate Design 通過後，產生 HDL Wrapper。  
點選 Generate Bitstream -> Export Hardware（勾選 Include bitstream），產出 .hdf 檔。  
到 Project 資料夾，找到 Project.sdk 資料夾，裡面會有剛剛產出的 .hdf 檔案。  

## 階段二：Character Device Driver 實作
### 以下指令在容器內執行：

### 1. 切換至 puser 並載入環境變數
```
su - puser
export LC_ALL=en_US.UTF-8  
export LANG=en_US.UTF-8  
source /opt/pkg/petalinux/settings.sh
cd /workspace/ego_xz7_petalinux
```

### 2. 更新 PetaLinux 硬體描述

將 .hdf 檔案放到 /workspace 目錄，更新硬體描述：  
```petalinux-config --get-hw-description=/workspace```

出現 menuconfig 直接儲存離開。  

### 3. 於專案目錄建立模組 "ego-led-cdev"：
```cd /workspace/ego_xz7_petalinux
petalinux-create -t modules --name ego-led-cdev --enable
```

會在專案資料夾下的目錄 /project-spec/meta-user/recipes-modules/ego-led-cdev/files/ 產生 驅動程式 "ego-led-cdev.c" 與 Makefile。  
  
驅動程式由 SDK 的 main.c 改寫成符合 Character Device Driver 規格，寫入 ego-led-cdev.c。  
  
寫完驅動程式後，嘗試編譯：  
```petalinux-build -c ego-led-cdev```

### 4. 在 Device Tree 新增節點

在 Vivado 的 Address Editor 找到 button_debouncer_axi_ip 的起始位址為 0x43C00000。  
  
接著在 /project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi 的 &gem0 （Ethernet）底下加入：

```
&amba_pl {
	button_debouncer_axi_ip@43c00000 {
		interrupt-parent = <&intc>;
		interrupts = <0 29 4>, <0 30 4>, <0 31 4>, <0 32 4>, <0 33 4>;
	};
};
```

interrupts 宣告意義：  
第一個參數是中斷類型，0 代表 SPI 共享周邊中斷。  
第二個參數是中斷編號，29 ~ 33 是 GIC number 61 ~ 65 各減 32。  
(第一個參數已經宣告這是一個 SPI 中斷，Linux 核心的 GIC 驅動程式在解析時，會自動幫這個數字加上 SPI 的基準值 32。)  
第三個參數是觸發方式，4 是高電位觸發。  
  
寫完 Device Tree 後，嘗試編譯：  
```petalinux-build -c device-tree```

### 5. 編譯 Kernel Module 並打包開機檔
編譯開機檔：  
```petalinux-build```

打包開機檔案：  
```petalinux-package --boot --fsbl images/linux/zynq_fsbl.elf --fpga images/linux/system.bit --u-boot --force```

將 images/linux/ 裡面的 BOOT.BIN 與 image.ub 放入 SD 卡開機。  

## 階段三：上機載入模組、按鍵測試與查看中斷計數
### 以下指令在 ZYNQ 板的 UART 視窗執行：
### 1. 確認環境是否有 ego-led-cdev Kernel Object 檔案：  
列出所有的 Kernel Object：  
```find /lib/modules/$(uname -r) -name "*.ko"```  
  
確認是否有出現 ego-led-cdev.ko。

### 2. 用 insmod 載入此 Kernel Module 驅動程式：  
```insmod /lib/modules/4.14.0-xilinx-v2018.3/extra/ego-led-cdev.ko```

這時八顆 LED 會亮起，並且注意出現的五個中斷是否有被設定好：  
```
root@ego_xz7_petalinux:~# insmod /lib/modules/4.14.0-xilinx-v2018.3/extra/ego-led-cdev.ko
ego_led_cdev: loading out-of-tree module taints kernel.
ego_led: btn0 -> virq 45
ego_led: btn1 -> virq 46
ego_led: btn2 -> virq 47
ego_led: btn3 -> virq 48
ego_led: btn4 -> virq 49
ego_led: loaded (/dev/ego_led)
```

可以看到 Linux Kernel 分配了虛擬中斷編號 45 ~ 49 給五個中斷來源按鈕。  
Device Tree 裡面寫 29 ~ 33，Linux Kernel GIC 會自動加上 SPI 的基準值 32，剛好可對照 Vivado 環境所表示的 61 ~ 65。  
使用 cat /proc/interrupts 查看環境下的所有中斷資源：  
```
root@ego_xz7_petalinux:~# cat /proc/interrupts
           CPU0       CPU1
 16:          1          0     GIC-0  27 Edge      gt
 17:          0          0     GIC-0  43 Level     ttc_clockevent
 18:       8762      13349     GIC-0  29 Edge      twd
 19:          0          0     GIC-0  37 Level     arm-pmu
 20:          0          0     GIC-0  38 Level     arm-pmu
 21:         43          0     GIC-0  39 Level     f8007100.adc
 24:          0          0     GIC-0  35 Level     f800c000.ocmc
 25:         65          0     GIC-0  82 Level     xuartps
 26:          0          0     GIC-0  54 Level     eth0
 27:        171          0     GIC-0  56 Level     mmc0
 28:          0          0     GIC-0  45 Level     f8003000.dmac
 29:          0          0     GIC-0  46 Level     f8003000.dmac
 30:          0          0     GIC-0  47 Level     f8003000.dmac
 31:          0          0     GIC-0  48 Level     f8003000.dmac
 32:          0          0     GIC-0  49 Level     f8003000.dmac
 33:          0          0     GIC-0  72 Level     f8003000.dmac
 34:          0          0     GIC-0  73 Level     f8003000.dmac
 35:          0          0     GIC-0  74 Level     f8003000.dmac
 36:          0          0     GIC-0  75 Level     f8003000.dmac
 37:          0          0     GIC-0  40 Level     f8007000.devcfg
 43:          0          0     GIC-0  41 Edge      f8005000.watchdog
 45:          3          0     GIC-0  61 Level                                   .......對應btn0
 46:          3          0     GIC-0  62 Level                                   .......對應btn1
 47:          3          0     GIC-0  63 Level                                   .......對應btn2
 48:          3          0     GIC-0  64 Level                                   .......對應btn3
 49:          3          0     GIC-0  65 Level                                   .......對應btn4
IPI1:          0          0  Timer broadcast interrupts
IPI2:        873        767  Rescheduling interrupts
IPI3:          1          1  Function call interrupts
IPI4:          0          0  CPU stop interrupts
IPI5:          0          0  IRQ work interrupts
IPI6:          0          0  completion interrupts
Err:          0
```
  
輪流按下五顆按鈕，LED 顯示花樣會有所變化。

### 2. 用 rmmod 關閉此 Kernel Module 驅動程式：  
```rmmod /lib/modules/4.14.0-xilinx-v2018.3/extra/ego-led-cdev.ko```  
  
驅動程式被關掉，這時 LED 與按鈕都不會有功能了。
