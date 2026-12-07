/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_binder.c
 * Description: Re:Kernel binder event handlers (v11.7 logic, NonGKI 3.18-5.4).
 *              Invoked directly from in-tree binder.c / binder_alloc.c hooks
 *              without relying on GKI vendor hooks or binder_proc internals.
 */
#include <linux/uaccess.h>
#include <linux/rcupdate.h>
#ifdef CONFIG_ANDROID_BINDER_IPC_32BIT
#define BINDER_IPC_32BIT 1
#endif
#include <uapi/linux/android/binder.h>
#include "rekernel_internal.h"

void rekernel_binder_alloc_buf(pid_t target_pid, size_t free_async_space,
			       size_t needed_size, int is_async)
{
	struct task_struct *p;
	char binder_kmsg[PACKET_SIZE];
	int len;

	if (!is_async)
		return;

	if (!(free_async_space < 3 * needed_size ||
	      free_async_space < WARN_AHEAD_SPACE))
		return;

	if (!rekernel_netlink_ready())
		return;

	rcu_read_lock();
	p = find_task_by_vpid(target_pid);
	if (p && line_is_frozen(p)) {
		len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
			"type=Binder,bindertype=free_buffer_full,oneway=1,from_pid=%d,from=%d,target_pid=%d,target=%d,rpc_name=%s,code=%d;",
			task_tgid_nr(current), task_uid(current).val,
			task_tgid_nr(p), task_uid(p).val,
			"FREE_BUFFER_FULL", -1);
		rcu_read_unlock();
#ifdef CONFIG_REKERNEL_DEBUG
		pr_info("[Re-Kernel] Binder Free buffer full! from=%u | target_pid=%d\n",
			task_uid(current).val, target_pid);
#endif
		sendMessage(binder_kmsg, len);
		return;
	}
	rcu_read_unlock();
}
EXPORT_SYMBOL_GPL(rekernel_binder_alloc_buf);

void rekernel_binder_transaction(bool reply,
				 pid_t src_pid, struct task_struct *src,
				 pid_t dst_pid, struct task_struct *dst,
				 const struct binder_transaction_data *tr)
{
	char binder_kmsg[PACKET_SIZE];
	int len;

	if (!src || !dst || !tr)
		return;

	if (src_pid == dst_pid)
		return;

	if (!rekernel_netlink_ready())
		return;

	if (reply) {
		if (task_uid(dst).val <= MAX_SYSTEM_UID &&
		    line_is_frozen(dst)) {
#ifdef CONFIG_REKERNEL_DEBUG
			pr_info("[Re-Kernel] Sync Binder Reply! from=%u | target=%u\n",
				task_uid(src).val, task_uid(dst).val);
#endif
			len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
				"type=Binder,bindertype=reply,oneway=0,from_pid=%d,from=%d,target_pid=%d,target=%d,rpc_name=%s,code=%d;",
				task_tgid_nr(src), task_uid(src).val,
				task_tgid_nr(dst), task_uid(dst).val,
				"SYNC_BINDER_REPLY", -1);
			sendMessage(binder_kmsg, len);
		}
		return;
	}

	if (task_uid(dst).val <= MIN_USERAPP_UID)
		return;

	if (!line_is_frozen(dst))
		return;

	if (!(tr->flags & TF_ONE_WAY)) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_info("[Re-Kernel] Sync Binder Transaction! from=%u | target=%u\n",
			task_uid(src).val, task_uid(dst).val);
#endif
		len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
			"type=Binder,bindertype=transaction,oneway=0,from_pid=%d,from=%d,target_pid=%d,target=%d,rpc_name=%s,code=%d;",
			task_tgid_nr(src), task_uid(src).val,
			task_tgid_nr(dst), task_uid(dst).val,
			"SYNC_BINDER", -1);
		sendMessage(binder_kmsg, len);
	} else {
		char buf_data[INTERFACETOKEN_BUFF_SIZE];
		char buf[INTERFACETOKEN_BUFF_SIZE] = { 0 };
		size_t buf_data_size;
		int i = 0;
		int j = 0;

		buf_data_size = tr->data_size > INTERFACETOKEN_BUFF_SIZE ?
				INTERFACETOKEN_BUFF_SIZE : tr->data_size;
		if (!copy_from_user(buf_data,
				    (const void __user *)(uintptr_t)tr->data.ptr.buffer,
				    buf_data_size)) {
			if (buf_data_size > PARCEL_OFFSET) {
				char *p = buf_data + PARCEL_OFFSET;

				j = PARCEL_OFFSET + 1;
				while (i < INTERFACETOKEN_BUFF_SIZE - 1 &&
				       j < buf_data_size && *p != '\0') {
					buf[i++] = *p;
					j += 2;
					p += 2;
				}
				buf[i] = '\0';
			}
#ifdef CONFIG_REKERNEL_DEBUG
			pr_info("[Re-Kernel] ASync Binder Transaction! from=%u | target=%u\n",
				task_uid(src).val, task_uid(dst).val);
#endif
			len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
				"type=Binder,bindertype=transaction,oneway=1,from_pid=%d,from=%d,target_pid=%d,target=%d,rpc_name=%s,code=%d;",
				task_tgid_nr(src), task_uid(src).val,
				task_tgid_nr(dst), task_uid(dst).val,
				buf, tr->code);
			sendMessage(binder_kmsg, len);
		}
	}
}
EXPORT_SYMBOL_GPL(rekernel_binder_transaction);
