/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_internal.h
 * Description: kernel-internal glue shared between Re:Kernel translation units.
 *              Supports NonGKI Linux 3.18-5.4 (both legacy Cgroup v1 and
 *              backported/native Cgroup v2 freezer).
 */
#ifndef REKERNEL_INTERNAL_H
#define REKERNEL_INTERNAL_H

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/version.h>
#include <linux/types.h>
#include <linux/sched.h>
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 11, 0)
#include <linux/sched/signal.h>
#include <linux/sched/jobctl.h>
#endif
#include <linux/cred.h>
#include <linux/freezer.h>
#include <linux/cgroup.h>
#include <net/rekernel.h>
#include "rekernel.h"

#define USER_PORT			100
#define PACKET_SIZE			256

/* ---- freeze-state predicate (compatible with Cgroup v1 & v2, 3.18-5.4+) ---- */

static inline bool rekernel_is_frozen_state_compatible(struct task_struct *task)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
	return (READ_ONCE(task->__state) & TASK_FROZEN) != 0;
#else
	return frozen(task);
#endif
}

static inline bool rekernel_is_cgroup_v2_frozen(struct task_struct *task)
{
#if defined(REKERNEL_HAS_CGROUP_TASK_FROZEN) || (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 2, 0))
	if (cgroup_task_frozen(task))
		return true;
#endif
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
	if ((task->jobctl & JOBCTL_TRAP_FREEZE) != 0)
		return true;
#elif defined(REKERNEL_HAS_CGROUP_TASK_FREEZE) || (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 2, 0))
	if (cgroup_task_freeze(task))
		return true;
#elif defined(JOBCTL_TRAP_FREEZE)
	if ((task->jobctl & JOBCTL_TRAP_FREEZE) != 0)
		return true;
#endif
	return false;
}

static inline bool line_is_frozen(struct task_struct *task)
{
	struct task_struct *leader;

	if (!task)
		return false;

	if (rekernel_is_cgroup_v2_frozen(task))
		return true;

#ifdef CONFIG_CGROUP_FREEZER
	if (cgroup_freezing(task))
		return true;
#endif

	leader = task->group_leader;
	if (!leader)
		return true;

	return rekernel_is_frozen_state_compatible(leader) || freezing(leader);
}

/* ---- netlink transport (rekernel_netlink.c) ---- */
int sendMessage(const char *packet_buffer, uint16_t len);
bool rekernel_netlink_ready(void);
int rekernel_netlink_start(void);
void rekernel_netlink_stop(void);

/* ---- network-monitor uid map (rekernel_netfilter.c) ---- */
#ifdef CONFIG_REKERNEL_NETWORK
void net_uid_add(uid_t uid);
void net_uid_del(uid_t uid);
int register_netfilter(void);
void unregister_netfilter(void);
#else
static inline void net_uid_add(uid_t uid) { }
static inline void net_uid_del(uid_t uid) { }
static inline int register_netfilter(void) { return LINE_SUCCESS; }
static inline void unregister_netfilter(void) { }
#endif

#endif /* REKERNEL_INTERNAL_H */
