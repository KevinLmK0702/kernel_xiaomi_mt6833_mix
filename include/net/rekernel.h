#ifndef _NET_REKERNEL_H
#define _NET_REKERNEL_H

#include <linux/types.h>
#include <linux/sched.h>

struct binder_transaction_data;
struct task_struct;

/* Stable UAPI value; older 3.18-4.19 headers may not define TF_UPDATE_TXN. */
#ifndef REKERNEL_TF_UPDATE_TXN
#define REKERNEL_TF_UPDATE_TXN	0x40
#endif

#ifdef CONFIG_REKERNEL
extern void rekernel_binder_transaction(bool reply,
		pid_t src_pid, struct task_struct *src,
		pid_t dst_pid, struct task_struct *dst,
		const struct binder_transaction_data *tr);
extern void rekernel_binder_alloc_buf(pid_t target_pid,
		size_t free_async_space, size_t needed_size, int is_async);
extern void rekernel_signal_report(int sig,
		struct task_struct *killer, struct task_struct *dst);
extern bool rekernel_task_frozen(struct task_struct *task);
#else
static inline void rekernel_binder_transaction(bool reply,
		pid_t src_pid, struct task_struct *src,
		pid_t dst_pid, struct task_struct *dst,
		const struct binder_transaction_data *tr)
{
}

static inline void rekernel_binder_alloc_buf(pid_t target_pid,
		size_t free_async_space, size_t needed_size, int is_async)
{
}

static inline void rekernel_signal_report(int sig,
		struct task_struct *killer, struct task_struct *dst)
{
}

static inline bool rekernel_task_frozen(struct task_struct *task)
{
	return false;
}
#endif /* CONFIG_REKERNEL */

#endif /* _NET_REKERNEL_H */
