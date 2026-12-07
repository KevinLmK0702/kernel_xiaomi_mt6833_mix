/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_signal.c
 * Description: Re:Kernel signal event handler (v11.7 logic, NonGKI 3.18-5.4).
 *              Called from kernel/signal.c do_send_sig_info() and dispatched
 *              asynchronously through the netlink workqueue.
 */
#include <linux/signal.h>
#include "rekernel_internal.h"

void rekernel_signal_report(int sig, struct task_struct *killer,
			    struct task_struct *dst)
{
	char binder_kmsg[PACKET_SIZE];
	int len;

	if (!dst || !killer)
		return;

	if (sig != SIGKILL && sig != SIGTERM &&
	    sig != SIGABRT && sig != SIGQUIT)
		return;

	if (!rekernel_netlink_ready())
		return;

	if (!line_is_frozen(dst))
		return;

#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("[Re-Kernel] Process Signal! signal=%d\n", sig);
#endif
	len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
		"type=Signal,signal=%d,killer_pid=%d,killer=%d,dst_pid=%d,dst=%d;",
		sig, task_tgid_nr(killer), task_uid(killer).val,
		task_tgid_nr(dst), task_uid(dst).val);
	sendMessage(binder_kmsg, len);
}
EXPORT_SYMBOL_GPL(rekernel_signal_report);
