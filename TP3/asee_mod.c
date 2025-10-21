#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/slab.h>      
#include <linux/kobject.h>   
#include <linux/mutex.h>   
#include <linux/wait.h>   


#define DEVICE_NAME "asee_mod"

static DECLARE_WAIT_QUEUE_HEAD(read_queue);
static DECLARE_WAIT_QUEUE_HEAD(write_queue);
static DEFINE_MUTEX(lock);

static int major;
static struct class *asee_class;
static struct kobject *asee_kobj;

// Variables configurables
static size_t asee_buf_size = 16;  
static size_t asee_buf_count = 0;   

// Buffer circulaire dynamique
static char *circ_buf;
static size_t head = 0;
static size_t tail = 0;

// Prototypes
static ssize_t asee_read(struct file *filp, char __user *buf, size_t len, loff_t *off);
static ssize_t asee_write(struct file *filp, const char __user *buf, size_t len, loff_t *off);

static const struct file_operations asee_fops = {
    .owner = THIS_MODULE,
    .read = asee_read,
    .write = asee_write,
};

// Fonctions sysfs

// Lecture de asee_buf_size
static ssize_t buf_size_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf){
    return sprintf(buf, "%zu\n", asee_buf_size);
}

// Écriture dans asee_buf_size
static ssize_t buf_size_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count){
    size_t new_size;
    int ret;

    unsigned long tmp;
	ret = kstrtoul(buf, 10, &tmp);
	if (ret) return ret;
	new_size = (size_t)tmp;

    if (ret) return ret;

    if (new_size == 0)return -EINVAL;

    if (new_size < asee_buf_count) {
        pr_err("asee_mod: cannot shrink buffer below current count (%zu < %zu)\n", new_size, asee_buf_count);
        return -EINVAL;
    }

    // Allouer un nouveau buffer
    char *new_buf = kmalloc(new_size, GFP_KERNEL);
    if (!new_buf) return -ENOMEM;

    // Copier les données existantes dans le nouveau buffer
    for (size_t i = 0; i < asee_buf_count; ++i) new_buf[i] = circ_buf[(tail + i) % asee_buf_size];

    kfree(circ_buf);
    circ_buf = new_buf;
    asee_buf_size = new_size;
    head = asee_buf_count;
    tail = 0;

    pr_info("asee_mod: buffer resized to %zu bytes\n", asee_buf_size);
    return count;
}

// Lecture de asee_buf_count
static ssize_t buf_count_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf){
    return sprintf(buf, "%zu\n", asee_buf_count);
}

// Déclaration sysfs
static struct kobj_attribute buf_size_attr = __ATTR(asee_buf_size, 0664, buf_size_show, buf_size_store);
static struct kobj_attribute buf_count_attr = __ATTR(asee_buf_count, 0444, buf_count_show, NULL);

static struct attribute *asee_attrs[] = {
    &buf_size_attr.attr,
    &buf_count_attr.attr,
    NULL,
};

static const struct attribute_group asee_attr_group = {
    .attrs = asee_attrs,
};

// Fonctions read et write
static ssize_t asee_read(struct file *filp, char __user *buf, size_t len, loff_t *off)
{
    size_t to_read, i;
    char *tmp;
    int ret = 0;

    // Bloquer si le buffer est vide 
    if (wait_event_interruptible(read_queue, asee_buf_count > 0)) return -ERESTARTSYS;
    mutex_lock(&lock);

    if (asee_buf_count == 0) { // vérifie à nouveau après réveil
        mutex_unlock(&lock);
        return 0;
    }

    to_read = min(len, asee_buf_count);
    tmp = kmalloc(to_read, GFP_KERNEL);
    if (!tmp) {
        mutex_unlock(&lock);
        return -ENOMEM;
    }

    for (i = 0; i < to_read; ++i) {
        tmp[i] = circ_buf[tail];
        tail = (tail + 1) % asee_buf_size;
    }
    asee_buf_count -= to_read;

    mutex_unlock(&lock);

    if (copy_to_user(buf, tmp, to_read))
        ret = -EFAULT;
    else
        ret = to_read;

    kfree(tmp);

    // Réveiller : il y a de la place 
    wake_up_interruptible(&write_queue);

    return ret;
}


static ssize_t asee_write(struct file *filp, const char __user *buf, size_t len, loff_t *off)
{
    size_t i;
    char *kbuf;
    int ret = 0;

    kbuf = kmalloc(len, GFP_KERNEL);
    if (!kbuf)
        return -ENOMEM;

    if (copy_from_user(kbuf, buf, len)) {
        kfree(kbuf);
        return -EFAULT;
    }

    for (i = 0; i < len; ++i) {
        // Attendre une place libre 
        if (wait_event_interruptible(write_queue, asee_buf_count < asee_buf_size)) {
            kfree(kbuf);
            return -ERESTARTSYS;
        }

        mutex_lock(&lock);

        // Vérifier à nouveau après réveil
        if (asee_buf_count < asee_buf_size) {
            circ_buf[head] = kbuf[i];
            head = (head + 1) % asee_buf_size;
            asee_buf_count++;
        }

        mutex_unlock(&lock);

        // Réveiller : il y a quelque chose à lire
        wake_up_interruptible(&read_queue);
    }

    kfree(kbuf);
    return len;
}

// Fonctions init et exit

static int __init asee_init(void){
    int retval;

    major = register_chrdev(0, DEVICE_NAME, &asee_fops);
    if (major < 0) return major;

    asee_class = class_create(DEVICE_NAME);
    if (IS_ERR(asee_class)) {
        unregister_chrdev(major, DEVICE_NAME);
        return PTR_ERR(asee_class);
    }

    device_create(asee_class, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);

    circ_buf = kmalloc(asee_buf_size, GFP_KERNEL);
    if (!circ_buf) return -ENOMEM;

    head = tail = asee_buf_count = 0;

    asee_kobj = kobject_create_and_add("asee_mod", kernel_kobj);
    if (!asee_kobj) return -ENOMEM;

    retval = sysfs_create_group(asee_kobj, &asee_attr_group);
    if (retval) kobject_put(asee_kobj);

    pr_info("asee_mod: loaded (major=%d)\n", major);
    return 0;
}

static void __exit asee_exit(void){
    kobject_put(asee_kobj);
    kfree(circ_buf);
    device_destroy(asee_class, MKDEV(major, 0));
    class_destroy(asee_class);
    unregister_chrdev(major, DEVICE_NAME);
    pr_info("asee_mod: unloaded\n");
}

module_init(asee_init);
module_exit(asee_exit);

MODULE_LICENSE("GPL");