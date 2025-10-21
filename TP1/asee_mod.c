#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>

#define DEVICE_NAME "asee_mod"
#define CIRC_BUF_SIZE 17

static int major;
static struct class *asee_class;

// Buffer initialisation
static char circ_buf[CIRC_BUF_SIZE];
static size_t head = 0;   
static size_t tail = 0;   
static size_t count = 0;  

// Prototypes
static ssize_t asee_read(struct file *filp, char __user *buf, size_t len, loff_t *off);
static ssize_t asee_write(struct file *filp, const char __user *buf, size_t len, loff_t *off);

static const struct file_operations asee_fops = {
	.owner = THIS_MODULE,
	.read = asee_read,
	.write = asee_write,
};

// Fonctions read et write
static ssize_t asee_read(struct file *filp, char __user *buf, size_t len, loff_t *off)
{
	size_t to_read;
	size_t i;
	char tmp[CIRC_BUF_SIZE];

	if (len == 0) return 0;

	if (count == 0) return 0; 

	to_read = (len < count) ? len : count;

	for (i = 0; i < to_read; ++i) {
		tmp[i] = circ_buf[tail];
		tail = (tail + 1) % CIRC_BUF_SIZE;
	}
	count -= to_read;

	if (copy_to_user(buf, tmp, to_read))
		return -EFAULT;

	return to_read;
}

static ssize_t asee_write(struct file *filp, const char __user *buf, size_t len, loff_t *off)
{
	size_t i;
	char kbuf[256];
	size_t chunk;
	size_t processed = 0;

	while (processed < len) {
		chunk = min(len - processed, (size_t)sizeof(kbuf));

		if (copy_from_user(kbuf, buf + processed, chunk)) return -EFAULT;

		for (i = 0; i < chunk; ++i) {
			// Buffer plein : on écrase le début
			if (count == CIRC_BUF_SIZE) {
				tail = (tail + 1) % CIRC_BUF_SIZE;
				count--; 
			}
			circ_buf[head] = kbuf[i];
			head = (head + 1) % CIRC_BUF_SIZE;
			count++;
		}

		processed += chunk;
	}

	return (ssize_t)processed;
}

//Fonctions init et exit
static int __init asee_init(void)
{
	major = register_chrdev(0, DEVICE_NAME, &asee_fops);
	if (major < 0) {
		pr_alert("asee_mod: failed to register chrdev (err %d)\n", major);
		return major;
	}

	asee_class = class_create(DEVICE_NAME);
	if (IS_ERR(asee_class)) {
		unregister_chrdev(major, DEVICE_NAME);
		pr_alert("asee_mod: failed to create class\n");
		return PTR_ERR(asee_class);
	}

	device_create(asee_class, NULL, MKDEV(major, 0), NULL, DEVICE_NAME);
	pr_info("asee_mod: device created /dev/%s (major %d)\n", DEVICE_NAME, major);

	head = tail = count = 0;

	return 0;
}

static void __exit asee_exit(void){
	device_destroy(asee_class, MKDEV(major, 0));
	class_destroy(asee_class);
	unregister_chrdev(major, DEVICE_NAME);
	pr_info("asee_mod: unloaded\n");
}

module_init(asee_init);
module_exit(asee_exit);

MODULE_LICENSE("GPL");