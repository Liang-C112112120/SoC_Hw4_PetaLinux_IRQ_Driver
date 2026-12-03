#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/timer.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/uaccess.h>
#include <linux/slab.h>

#define DEV_NAME        "ego_led"
#define GPIO_BASE_ADDR  0x41200000U
#define GPIO_MAP_SIZE   0x10000U
#define BTN_BASE_ADDR   0x43C00000U
#define BTN_MAP_SIZE    0x10000U

/* Button Debouncer IP registers */
#define REG_CTRL        0x00U
#define REG_STATE       0x04U
#define REG_PENDING     0x08U
#define REG_IRQ_EN      0x0CU
#define BTN_MASK_ALL    0x1FU
#define NUM_BTN         5

/* AXI GPIO offsets */
#define GPIO_DATA_OFF   0x00U
#define GPIO_TRI_OFF    0x04U

struct ego_led_dev {
    dev_t dev_num;
    struct cdev cdev;
    struct class *cls;
    struct device *dev;

    void __iomem *gpio_base;
    void __iomem *btn_base;

    int irq[NUM_BTN];
    int irq_requested[NUM_BTN];

    struct timer_list tick_timer;
    spinlock_t lock;
    wait_queue_head_t wq;

    int mode;
    int tick;
    int last_btn;
    int event_count;
    int event_ready;
};

static struct ego_led_dev *g_led_dev;

static u8 render_pattern(int m, int t)
{
    switch (m) {
    case 0:
        return (u8)(t & 0xFF);
    case 1:
        return (u8)(1U << (t % 8));
    case 2:
        return (u8)(0x80U >> (t % 8));
    case 3:
        return (t & 1) ? 0xFFU : 0x00U;
    case 4: {
        int p = t % 14;
        if (p > 7)
            p = 14 - p;
        return (u8)(1U << p);
    }
    default:
        return 0x00U;
    }
}

static void update_led_hw(struct ego_led_dev *d, int m, int t)
{
    if (d->gpio_base)
        iowrite32((u32)render_pattern(m, t), d->gpio_base + GPIO_DATA_OFF);
}

static void tick_timer_fn(struct timer_list *t)
{
    struct ego_led_dev *d = from_timer(d, t, tick_timer);
    unsigned long flags;
    int cur_mode, cur_tick;

    spin_lock_irqsave(&d->lock, flags);
    d->tick++;
    cur_mode = d->mode;
    cur_tick = d->tick;
    spin_unlock_irqrestore(&d->lock, flags);

    update_led_hw(d, cur_mode, cur_tick);
    mod_timer(&d->tick_timer, jiffies + (HZ / 5));
}

static irqreturn_t btn_irq_handler(int irq, void *dev_id)
{
    /* dev_id 傳入的是 (i + 1)，減 1 還原出按鍵索引 0..4 */
    unsigned long token = (unsigned long)dev_id;
    unsigned long idx = token - 1;
    struct ego_led_dev *d = g_led_dev;
    u32 pending;
    unsigned long flags;

    if (!d || !d->btn_base || idx >= NUM_BTN)
        return IRQ_NONE;

    pending = ioread32(d->btn_base + REG_PENDING);
    if (!(pending & (1U << idx)))
        return IRQ_NONE;

    /* 寫 1 清除中斷旗標 */
    iowrite32(1U << idx, d->btn_base + REG_PENDING);

    spin_lock_irqsave(&d->lock, flags);
    d->mode = (int)idx;
    d->tick = 0;
    d->last_btn = (int)idx;
    d->event_count++;
    d->event_ready = 1;
    spin_unlock_irqrestore(&d->lock, flags);

    update_led_hw(d, (int)idx, 0);
    wake_up_interruptible(&d->wq);

    return IRQ_HANDLED;
}

static int ego_led_open(struct inode *inode, struct file *file)
{
    file->private_data = g_led_dev;
    return 0;
}

static ssize_t ego_led_read(struct file *file, char __user *buf, size_t count, loff_t *ppos)
{
    struct ego_led_dev *d = file->private_data;
    char msg[128];
    int len, ret;
    unsigned long flags;
    int m, btn, cnt;

    if (!d)
        return -ENODEV;

    if (!(file->f_flags & O_NONBLOCK)) {
        ret = wait_event_interruptible(d->wq, d->event_ready != 0);
        if (ret)
            return ret;
    } else if (!d->event_ready) {
        return -EAGAIN;
    }

    spin_lock_irqsave(&d->lock, flags);
    m = d->mode;
    btn = d->last_btn;
    cnt = d->event_count;
    d->event_ready = 0;
    spin_unlock_irqrestore(&d->lock, flags);

    len = scnprintf(msg, sizeof(msg), "mode=%d last_btn=%d count=%d\n", m, btn, cnt);
    if (count < (size_t)len)
        return -EINVAL;
    if (copy_to_user(buf, msg, len))
        return -EFAULT;
    return len;
}

static ssize_t ego_led_write(struct file *file, const char __user *buf, size_t count, loff_t *ppos)
{
    struct ego_led_dev *d = file->private_data;
    char kbuf[16];
    long new_mode;
    unsigned long flags;

    if (!d || count == 0)
        return -EINVAL;
    if (count >= sizeof(kbuf))
        count = sizeof(kbuf) - 1;

    if (copy_from_user(kbuf, buf, count))
        return -EFAULT;
    kbuf[count] = '\0';

    if (kstrtol(kbuf, 10, &new_mode) != 0)
        return -EINVAL;
    if (new_mode < 0 || new_mode >= NUM_BTN)
        return -EINVAL;

    spin_lock_irqsave(&d->lock, flags);
    d->mode = (int)new_mode;
    d->tick = 0;
    spin_unlock_irqrestore(&d->lock, flags);

    update_led_hw(d, (int)new_mode, 0);
    return (ssize_t)count;
}

static const struct file_operations ego_led_fops = {
    .owner = THIS_MODULE,
    .open = ego_led_open,
    .read = ego_led_read,
    .write = ego_led_write,
};

static int __init ego_led_init(void)
{
    struct ego_led_dev *d;
    struct device_node *np;
    int ret, i;

    d = kzalloc(sizeof(*d), GFP_KERNEL);
    if (!d)
        return -ENOMEM;

    spin_lock_init(&d->lock);
    init_waitqueue_head(&d->wq);
    d->mode = 0;
    d->tick = 0;
    d->last_btn = -1;
    g_led_dev = d;

    ret = alloc_chrdev_region(&d->dev_num, 0, 1, DEV_NAME);
    if (ret < 0)
        goto err_free;

    cdev_init(&d->cdev, &ego_led_fops);
    d->cdev.owner = THIS_MODULE;
    ret = cdev_add(&d->cdev, d->dev_num, 1);
    if (ret < 0)
        goto err_unreg_chrdev;

    d->cls = class_create(THIS_MODULE, DEV_NAME);
    if (IS_ERR(d->cls)) {
        ret = PTR_ERR(d->cls);
        goto err_cdev_del;
    }

    d->dev = device_create(d->cls, NULL, d->dev_num, NULL, DEV_NAME);
    if (IS_ERR(d->dev)) {
        ret = PTR_ERR(d->dev);
        goto err_class_del;
    }

    d->gpio_base = ioremap(GPIO_BASE_ADDR, GPIO_MAP_SIZE);
    d->btn_base = ioremap(BTN_BASE_ADDR, BTN_MAP_SIZE);
    if (!d->gpio_base || !d->btn_base) {
        ret = -ENOMEM;
        goto err_iounmap;
    }

    /* 設定 AXI GPIO CH1 為全部輸出 */
    iowrite32(0x00U, d->gpio_base + GPIO_TRI_OFF);
    iowrite32(0xAAU, d->gpio_base + GPIO_DATA_OFF);

    /* 關閉按鈕 IP 中斷遮罩並清除舊旗標 */
    iowrite32(0x00U, d->btn_base + REG_IRQ_EN);
    iowrite32(BTN_MASK_ALL, d->btn_base + REG_PENDING);

    /* 從 Device Tree 動態解析按鈕 IP 的 Linux 虛擬 IRQ 編號 */
    np = of_find_compatible_node(NULL, NULL, "xlnx,button-debouncer-axi-ip-1.0");
    if (!np) {
        pr_err("ego_led: DT node not found\n");
        ret = -ENODEV;
        goto err_iounmap;
    }

    for (i = 0; i < NUM_BTN; i++) {
        char irq_name[16];
        int virq = irq_of_parse_and_map(np, i);

        if (virq <= 0) {
            pr_err("ego_led: no interrupt #%d in DT\n", i);
            ret = -ENODEV;
            goto err_irq;
        }
        d->irq[i] = virq;
        snprintf(irq_name, sizeof(irq_name), "ego_btn%d", i);

        ret = request_irq(virq, btn_irq_handler, 0, irq_name, (void *)(uintptr_t)(i + 1));
        if (ret) {
            pr_err("ego_led: request_irq(%d) failed (%d)\n", virq, ret);
            goto err_irq;
        }
        d->irq_requested[i] = 1;
        pr_info("ego_led: btn%d -> virq %d\n", i, virq);
    }
    of_node_put(np);

    timer_setup(&d->tick_timer, tick_timer_fn, 0);
    mod_timer(&d->tick_timer, jiffies + (HZ / 5));

    /* 開啟 5 顆按鈕的中斷遮罩 */
    iowrite32(BTN_MASK_ALL, d->btn_base + REG_IRQ_EN);

    pr_info("ego_led: loaded (/dev/%s)\n", DEV_NAME);
    return 0;
	
err_irq:
    while (--i >= 0)
        free_irq(d->irq[i], (void *)(uintptr_t)(i + 1));
    of_node_put(np);
err_iounmap:
    if (d->btn_base)
        iounmap(d->btn_base);
    if (d->gpio_base)
        iounmap(d->gpio_base);
    device_destroy(d->cls, d->dev_num);
err_class_del:
    class_destroy(d->cls);
err_cdev_del:
    cdev_del(&d->cdev);
err_unreg_chrdev:
    unregister_chrdev_region(d->dev_num, 1);
err_free:
    kfree(d);
    g_led_dev = NULL;
    return ret;
}

static void __exit ego_led_exit(void)
{
    struct ego_led_dev *d = g_led_dev;
    int i;

    if (!d)
        return;

    if (d->btn_base)
        iowrite32(0x00U, d->btn_base + REG_IRQ_EN);

    del_timer_sync(&d->tick_timer);

    for (i = 0; i < NUM_BTN; i++) {
        if (d->irq_requested[i])
            free_irq(d->irq[i], (void *)(uintptr_t)(i + 1));
    }

    if (d->gpio_base) {
        iowrite32(0x00U, d->gpio_base + GPIO_DATA_OFF);
        iounmap(d->gpio_base);
    }
    if (d->btn_base)
        iounmap(d->btn_base);

    device_destroy(d->cls, d->dev_num);
    class_destroy(d->cls);
    cdev_del(&d->cdev);
    unregister_chrdev_region(d->dev_num, 1);
    kfree(d);
    g_led_dev = NULL;

    pr_info("ego_led: unloaded\n");
}

module_init(ego_led_init);
module_exit(ego_led_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("EGO-XZ7 Lab");
MODULE_DESCRIPTION("Zynq-7000 Character Device Driver for Button IRQ and LED Pattern");