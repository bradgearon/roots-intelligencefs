// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
#include <linux/errno.h>
#include <roots/llm_uapi.h>

/* v1: one client session and one broker, one transaction in flight.
 * All state changes and payload accesses are serialized by lock.
 * The generation ID prevents a late reply from reaching a new client.
 */
enum phase { IDLE, QUEUED, DISPATCHED, READY };
static DEFINE_MUTEX(lock);
static DECLARE_WAIT_QUEUE_HEAD(changed);
static enum phase phase = IDLE;
static bool client_open, broker_open;
static u64 generation;
static struct roots_llm_frame request, response;
static char request_data[ROOTS_LLM_MAX_PAYLOAD];
static char response_data[ROOTS_LLM_MAX_PAYLOAD];

static void notify(void) { wake_up_interruptible_all(&changed); }
static void reset(void)
{
    memset(&request, 0, sizeof(request));
    memset(&response, 0, sizeof(response));
    memzero_explicit(request_data, sizeof(request_data));
    memzero_explicit(response_data, sizeof(response_data));
    WRITE_ONCE(phase, IDLE);
}
static int client_start(struct inode *inode, struct file *f)
{
    int err = 0;
    mutex_lock(&lock);
    if (client_open) err = -EBUSY;
    else { reset(); client_open = true; }
    mutex_unlock(&lock);
    return err ? err : nonseekable_open(inode, f);
}
static int client_end(struct inode *inode, struct file *f)
{
    mutex_lock(&lock);
    reset(); client_open = false;
    mutex_unlock(&lock); notify();
    return 0;
}
static int broker_start(struct inode *inode, struct file *f)
{
    int err = 0;
    mutex_lock(&lock);
    if (broker_open) err = -EBUSY;
    else WRITE_ONCE(broker_open, true);
    mutex_unlock(&lock); notify();
    return err ? err : nonseekable_open(inode, f);
}
static int broker_end(struct inode *inode, struct file *f)
{
    mutex_lock(&lock);
    WRITE_ONCE(broker_open, false);
    if (phase == QUEUED || phase == DISPATCHED) {
        response.id = request.id;
        response.size = 0;
        response.status = -EPIPE;
        WRITE_ONCE(phase, READY);
    }
    mutex_unlock(&lock); notify();
    return 0;
}
static ssize_t client_write(struct file *f, const char __user *buf, size_t n, loff_t *pos)
{
    ssize_t rc;
    if (!n || n > ROOTS_LLM_MAX_PAYLOAD) return -EMSGSIZE;
    if (mutex_lock_interruptible(&lock)) return -ERESTARTSYS;
    if (!broker_open) rc = -ENOTCONN;
    else if (phase != IDLE) rc = -EBUSY;
    else if (copy_from_user(request_data, buf, n)) { reset(); rc = -EFAULT; }
    else {
        if (++generation == 0) ++generation;
        request.id = generation; request.size = n; request.status = 0;
        WRITE_ONCE(phase, QUEUED); rc = n;
    }
    mutex_unlock(&lock); notify(); return rc;
}
static ssize_t client_read(struct file *f, char __user *buf, size_t n, loff_t *pos)
{
    ssize_t rc;
    if (!n) return 0;
    for (;;) {
        if (mutex_lock_interruptible(&lock)) return -ERESTARTSYS;
        if (phase == READY) {
            if (response.status) { rc = response.status; reset(); }
            else if (n < response.size) rc = -EMSGSIZE;
            else if (copy_to_user(buf, response_data, response.size)) rc = -EFAULT;
            else { rc = response.size; reset(); }
            mutex_unlock(&lock); notify(); return rc;
        }
        if (phase == IDLE) { mutex_unlock(&lock); return -ENODATA; }
        mutex_unlock(&lock);
        if (f->f_flags & O_NONBLOCK) return -EAGAIN;
        rc = wait_event_interruptible(changed, READ_ONCE(phase) == READY || READ_ONCE(phase) == IDLE);
        if (rc) return rc;
    }
}
static ssize_t broker_read(struct file *f, char __user *buf, size_t n, loff_t *pos)
{
    ssize_t rc;
    if (!n) return 0;
    for (;;) {
        if (mutex_lock_interruptible(&lock)) return -ERESTARTSYS;
        if (phase == QUEUED) {
            size_t total = sizeof(request) + request.size;
            if (n < total) rc = -EMSGSIZE;
            else if (copy_to_user(buf, &request, sizeof(request)) ||
                     copy_to_user(buf + sizeof(request), request_data, request.size)) rc = -EFAULT;
            else { WRITE_ONCE(phase, DISPATCHED); rc = total; }
            mutex_unlock(&lock); notify(); return rc;
        }
        mutex_unlock(&lock);
        if (f->f_flags & O_NONBLOCK) return -EAGAIN;
        rc = wait_event_interruptible(changed, READ_ONCE(phase) == QUEUED);
        if (rc) return rc;
    }
}
static ssize_t broker_write(struct file *f, const char __user *buf, size_t n, loff_t *pos)
{
    struct roots_llm_frame hdr;
    ssize_t rc;
    if (n < sizeof(hdr) || n > sizeof(hdr) + ROOTS_LLM_MAX_PAYLOAD) return -EMSGSIZE;
    if (copy_from_user(&hdr, buf, sizeof(hdr))) return -EFAULT;
    if (hdr.size != n - sizeof(hdr) || hdr.status > 0 || hdr.status < -4095 ||
        (hdr.status && hdr.size)) return -EINVAL;
    if (mutex_lock_interruptible(&lock)) return -ERESTARTSYS;
    if (phase != DISPATCHED || request.id != hdr.id) rc = -ESTALE;
    else if (copy_from_user(response_data, buf + sizeof(hdr), hdr.size)) rc = -EFAULT;
    else { response = hdr; WRITE_ONCE(phase, READY); rc = n; }
    mutex_unlock(&lock); notify(); return rc;
}
static __poll_t client_poll(struct file *f, poll_table *pt)
{
    __poll_t mask = 0;
    poll_wait(f, &changed, pt);
    mutex_lock(&lock);
    if (phase == READY) mask |= EPOLLIN | EPOLLRDNORM;
    if (phase == IDLE && broker_open) mask |= EPOLLOUT | EPOLLWRNORM;
    if (!broker_open && phase != READY) mask |= EPOLLERR;
    mutex_unlock(&lock); return mask;
}
static __poll_t broker_poll(struct file *f, poll_table *pt)
{
    __poll_t mask = 0;
    poll_wait(f, &changed, pt);
    mutex_lock(&lock);
    if (phase == QUEUED) mask |= EPOLLIN | EPOLLRDNORM;
    if (phase == DISPATCHED) mask |= EPOLLOUT | EPOLLWRNORM;
    mutex_unlock(&lock); return mask;
}
static const struct file_operations client_ops = {
    .owner = THIS_MODULE, .open = client_start, .release = client_end,
    .read = client_read, .write = client_write, .poll = client_poll,
};
static const struct file_operations broker_ops = {
    .owner = THIS_MODULE, .open = broker_start, .release = broker_end,
    .read = broker_read, .write = broker_write, .poll = broker_poll,
};
static struct miscdevice client = { .minor = MISC_DYNAMIC_MINOR, .name = "llm-1", .fops = &client_ops, .mode = 0600 };
static struct miscdevice broker = { .minor = MISC_DYNAMIC_MINOR, .name = "llm-broker", .fops = &broker_ops, .mode = 0600 };
static int __init roots_init(void)
{
    int rc = misc_register(&broker);
    if (rc) return rc;
    rc = misc_register(&client);
    if (rc) misc_deregister(&broker);
    return rc;
}
static void __exit roots_exit(void) { misc_deregister(&client); misc_deregister(&broker); }
module_init(roots_init); module_exit(roots_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Roots intelligence character device, single-flight ABI v1");
