/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_netlink.c
 * Description: Re:Kernel netlink transport (v11.7, NonGKI 3.18-5.4 compatible).
 *              Supports Generic Netlink ("rekernel" family) and Legacy Raw
 *              Netlink (units 22-25 + /proc/rekernel) independently or
 *              simultaneously. Events are queued via a lock-safe ring buffer
 *              and dispatched on a dedicated high-priority workqueue so
 *              senders in signal/softirq/binder paths never sleep or deadlock.
 */
#include <linux/skbuff.h>
#include <linux/netlink.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <net/sock.h>
#include <net/netlink.h>
#ifdef CONFIG_REKERNEL_GENL
#include <net/genetlink.h>
#endif
#include "rekernel_internal.h"

extern struct net init_net;

/* ---- Lock-safe async dispatch ring buffer ---- */
#define REKERNEL_RING_SIZE	128
#define REKERNEL_RING_MASK	(REKERNEL_RING_SIZE - 1)

struct rekernel_msg_slot {
	uint16_t len;
	char data[PACKET_SIZE];
};

static struct rekernel_msg_slot rk_ring[REKERNEL_RING_SIZE];
static unsigned int rk_ring_head;
static unsigned int rk_ring_tail;
static DEFINE_SPINLOCK(rk_ring_lock);
static struct workqueue_struct *rk_send_wq;
static struct work_struct rk_send_work;

/* ---- Generic Netlink transport (v10+/v11+) ---- */
#ifdef CONFIG_REKERNEL_GENL
static bool rekernel_genl_registered;
static struct genl_family rekernel_genl_family;

static int rekernel_genl_add_monitor_net(struct sk_buff *skb, struct genl_info *info)
{
	uid_t muid;

	if (!info->attrs[REKERNEL_A_UID])
		return -EINVAL;

	muid = (uid_t)nla_get_u32(info->attrs[REKERNEL_A_UID]);
#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("Re-Kernel monitorNet uid=%u\n", muid);
#endif
	net_uid_add(muid);
	return 0;
}

static int rekernel_genl_del_monitor_net(struct sk_buff *skb, struct genl_info *info)
{
	uid_t muid;

	if (!info->attrs[REKERNEL_A_UID])
		return -EINVAL;

	muid = (uid_t)nla_get_u32(info->attrs[REKERNEL_A_UID]);
#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("Re-Kernel delMonitorNet uid=%u\n", muid);
#endif
	net_uid_del(muid);
	return 0;
}

static int rekernel_genl_get_version(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *reply;
	void *msg_head;

	reply = genlmsg_new(nla_total_size(sizeof(REKERNEL_MAJOR_VERSION)), GFP_KERNEL);
	if (!reply)
		return -ENOMEM;

	msg_head = genlmsg_put(reply, info->snd_portid, info->snd_seq,
			       &rekernel_genl_family, 0, REKERNEL_C_GET_VERSION);
	if (!msg_head) {
		nlmsg_free(reply);
		return -ENOMEM;
	}

	if (nla_put_string(reply, REKERNEL_A_MSG, REKERNEL_MAJOR_VERSION)) {
		genlmsg_cancel(reply, msg_head);
		nlmsg_free(reply);
		return -EMSGSIZE;
	}

	genlmsg_end(reply, msg_head);
	return genlmsg_reply(reply, info);
}

static const struct nla_policy rekernel_genl_policy[REKERNEL_A_MAX + 1] = {
	[REKERNEL_A_MSG] = { .type = NLA_NUL_STRING, .len = PACKET_SIZE - 1 },
	[REKERNEL_A_UID] = { .type = NLA_U32 },
	[REKERNEL_A_PID] = { .type = NLA_U32 },
};

static const struct genl_ops rekernel_genl_ops[] = {
	{
		.cmd    = REKERNEL_C_ADD_MONITOR_NET,
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 2, 0)
		.policy = rekernel_genl_policy,
#endif
		.doit   = rekernel_genl_add_monitor_net,
	},
	{
		.cmd    = REKERNEL_C_DEL_MONITOR_NET,
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 2, 0)
		.policy = rekernel_genl_policy,
#endif
		.doit   = rekernel_genl_del_monitor_net,
	},
	{
		.cmd    = REKERNEL_C_GET_VERSION,
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 2, 0)
		.policy = rekernel_genl_policy,
#endif
		.doit   = rekernel_genl_get_version,
	},
};

static const struct genl_multicast_group rekernel_genl_mcgrps[] = {
	{ .name = REKERNEL_GENL_MCGRP_NAME },
};

static struct genl_family rekernel_genl_family = {
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 10, 0)
	.id       = GENL_ID_GENERATE,
#endif
	.name     = REKERNEL_GENL_FAMILY_NAME,
	.version  = REKERNEL_GENL_VERSION,
	.maxattr  = REKERNEL_A_MAX,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 2, 0)
	.policy   = rekernel_genl_policy,
#endif
	.module   = THIS_MODULE,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 10, 0)
	.ops      = rekernel_genl_ops,
	.n_ops    = ARRAY_SIZE(rekernel_genl_ops),
	.mcgrps   = rekernel_genl_mcgrps,
	.n_mcgrps = ARRAY_SIZE(rekernel_genl_mcgrps),
#endif
};

static void rekernel_genl_send(const char *packet_buffer, uint16_t len)
{
	struct sk_buff *socket_buffer;
	void *msg_head;
	int rc;

	if (!rekernel_genl_registered)
		return;

	socket_buffer = genlmsg_new(nla_total_size(len), GFP_KERNEL);
	if (!socket_buffer) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_err("Re-Kernel: genlmsg alloc failure!\n");
#endif
		return;
	}

	msg_head = genlmsg_put(socket_buffer, 0, 0, &rekernel_genl_family, 0,
			       REKERNEL_C_EVENT);
	if (!msg_head) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_err("Re-Kernel: genlmsg_put failure!\n");
#endif
		nlmsg_free(socket_buffer);
		return;
	}

	if (nla_put(socket_buffer, REKERNEL_A_MSG, len, packet_buffer)) {
		genlmsg_cancel(socket_buffer, msg_head);
		nlmsg_free(socket_buffer);
		return;
	}

	genlmsg_end(socket_buffer, msg_head);

	/* genlmsg_multicast consumes socket_buffer; -ESRCH means no listeners. */
	rc = genlmsg_multicast(&rekernel_genl_family, socket_buffer, 0, 0, GFP_KERNEL);
	if (rc && rc != -ESRCH) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_err("Re-Kernel: genlmsg_multicast failed, rc=%d\n", rc);
#endif
	}
}
#endif /* CONFIG_REKERNEL_GENL */

/* ---- Legacy Raw Netlink transport (units 22-25 + /proc/rekernel) ---- */
#ifdef CONFIG_REKERNEL_LEGACY_NETLINK
#define NETLINK_REKERNEL_MAX	26
#define NETLINK_REKERNEL_MIN	22

static struct sock *netlink_socket;
static int netlink_unit = NETLINK_REKERNEL_MIN;
#ifdef CONFIG_PROC_FS
static DEFINE_MUTEX(rekernel_proc_mutex);
static struct proc_dir_entry *rekernel_dir;
static struct proc_dir_entry *rekernel_unit_entry;
static struct proc_dir_entry *rekernel_version_entry;

static void rekernel_remove_proc(void)
{
	mutex_lock(&rekernel_proc_mutex);
	if (rekernel_unit_entry) {
		proc_remove(rekernel_unit_entry);
		rekernel_unit_entry = NULL;
	}
	if (rekernel_version_entry) {
		proc_remove(rekernel_version_entry);
		rekernel_version_entry = NULL;
	}
	if (rekernel_dir) {
		proc_remove(rekernel_dir);
		rekernel_dir = NULL;
	}
	mutex_unlock(&rekernel_proc_mutex);
}

static int rekernel_unit_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", netlink_unit);
	return 0;
}

static int rekernel_unit_open(struct inode *inode, struct file *file)
{
	return single_open(file, rekernel_unit_show, NULL);
}

static int rekernel_version_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%s\n", REKERNEL_MAJOR_VERSION);
	return 0;
}

static int rekernel_version_open(struct inode *inode, struct file *file)
{
	return single_open(file, rekernel_version_show, NULL);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops rekernel_unit_fops = {
	.proc_open    = rekernel_unit_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

static const struct proc_ops rekernel_version_fops = {
	.proc_open    = rekernel_version_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};
#else
static const struct file_operations rekernel_unit_fops = {
	.open    = rekernel_unit_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

static const struct file_operations rekernel_version_fops = {
	.open    = rekernel_version_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};
#endif
#endif /* CONFIG_PROC_FS */

static void netlink_rcv_msg(struct sk_buff *socket_buffer)
{
	struct nlmsghdr *nlhdr;
	struct rekernel_cmd *cmd;
	const char *umsg;
	int payload_len;

	if (!socket_buffer || socket_buffer->len < nlmsg_total_size(0))
		return;

	nlhdr = nlmsg_hdr(socket_buffer);
	payload_len = nlmsg_len(nlhdr);
	if (payload_len <= 0)
		return;

	umsg = nlmsg_data(nlhdr);

	/* Legacy v8.x/librekernel string command: "#proc_remove" */
	if (payload_len >= 12 && !memcmp(umsg, "#proc_remove", 12)) {
#ifdef CONFIG_PROC_FS
		rekernel_remove_proc();
#endif
		return;
	}

	if (payload_len < (int)sizeof(struct rekernel_cmd))
		return;

	cmd = (struct rekernel_cmd *)umsg;

#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("Re-Kernel_netlink recv cmd type=%d\n", cmd->type);
#endif

	switch (cmd->type) {
	case REKERNEL_CMD_REMOVE_PROC:
#ifdef CONFIG_PROC_FS
		rekernel_remove_proc();
#endif
		break;
	case REKERNEL_CMD_ADD_MONITOR_NET:
	case REKERNEL_CMD_DEL_MONITOR_NET:
	{
		struct rekernel_monitor_net_args *args;
		uid_t muid;

		if (payload_len < (int)(sizeof(struct rekernel_cmd) +
					sizeof(struct rekernel_monitor_net_args))) {
#ifdef CONFIG_REKERNEL_DEBUG
			pr_warn("Re-Kernel monitorNet error: payload too small\n");
#endif
			break;
		}
		args = (struct rekernel_monitor_net_args *)((char *)cmd + sizeof(struct rekernel_cmd));
		muid = (uid_t)args->uid;
#ifdef CONFIG_REKERNEL_DEBUG
		pr_info("Re-Kernel %sMonitorNet uid=%u\n",
			cmd->type == REKERNEL_CMD_DEL_MONITOR_NET ? "del" : "", muid);
#endif
		if (cmd->type == REKERNEL_CMD_DEL_MONITOR_NET)
			net_uid_del(muid);
		else
			net_uid_add(muid);
		break;
	}
	default:
#ifdef CONFIG_REKERNEL_DEBUG
		pr_warn("Re-Kernel unknown cmd type=%d\n", cmd->type);
#endif
		break;
	}
}

static struct netlink_kernel_cfg rekernel_legacy_cfg = {
	.input = netlink_rcv_msg,
};

static void rekernel_legacy_send(const char *packet_buffer, uint16_t len)
{
	struct sk_buff *socket_buffer;
	struct nlmsghdr *netlink_hdr;

	if (!netlink_socket)
		return;

	socket_buffer = nlmsg_new(len, GFP_KERNEL);
	if (!socket_buffer) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_err("Re-Kernel: legacy netlink alloc failure!\n");
#endif
		return;
	}

	netlink_hdr = nlmsg_put(socket_buffer, 0, 0, netlink_unit, len, 0);
	if (!netlink_hdr) {
#ifdef CONFIG_REKERNEL_DEBUG
		pr_err("Re-Kernel: legacy nlmsg_put failure!\n");
#endif
		nlmsg_free(socket_buffer);
		return;
	}

	memcpy(nlmsg_data(netlink_hdr), packet_buffer, len);
	netlink_unicast(netlink_socket, socket_buffer, USER_PORT, MSG_DONTWAIT);
}
#endif /* CONFIG_REKERNEL_LEGACY_NETLINK */

static void rekernel_send_worker(struct work_struct *work)
{
	struct rekernel_msg_slot slot;
	unsigned long flags;

	for (;;) {
		spin_lock_irqsave(&rk_ring_lock, flags);
		if (rk_ring_tail == rk_ring_head) {
			spin_unlock_irqrestore(&rk_ring_lock, flags);
			break;
		}
		slot = rk_ring[rk_ring_tail & REKERNEL_RING_MASK];
		rk_ring_tail++;
		spin_unlock_irqrestore(&rk_ring_lock, flags);

#ifdef CONFIG_REKERNEL_GENL
		rekernel_genl_send(slot.data, slot.len);
#endif
#ifdef CONFIG_REKERNEL_LEGACY_NETLINK
		rekernel_legacy_send(slot.data, slot.len);
#endif
	}
}

bool rekernel_netlink_ready(void)
{
	if (!rk_send_wq)
		return false;
#ifdef CONFIG_REKERNEL_GENL
	if (rekernel_genl_registered)
		return true;
#endif
#ifdef CONFIG_REKERNEL_LEGACY_NETLINK
	if (netlink_socket != NULL)
		return true;
#endif
	return false;
}

int sendMessage(const char *packet_buffer, uint16_t len)
{
	unsigned long flags;
	struct rekernel_msg_slot *slot;

	if (!rekernel_netlink_ready() || !packet_buffer || !len)
		return LINE_ERROR;

	if (len >= PACKET_SIZE)
		len = PACKET_SIZE - 1;

	spin_lock_irqsave(&rk_ring_lock, flags);
	if (rk_ring_head - rk_ring_tail >= REKERNEL_RING_SIZE) {
		spin_unlock_irqrestore(&rk_ring_lock, flags);
		return LINE_ERROR;
	}
	slot = &rk_ring[rk_ring_head & REKERNEL_RING_MASK];
	memcpy(slot->data, packet_buffer, len);
	slot->data[len] = '\0';
	slot->len = len;
	rk_ring_head++;
	spin_unlock_irqrestore(&rk_ring_lock, flags);

	queue_work(rk_send_wq, &rk_send_work);
	return LINE_SUCCESS;
}

int rekernel_netlink_start(void)
{
	bool any_ready = false;

	rk_send_wq = alloc_workqueue("rekernel_wq",
				     WQ_UNBOUND | WQ_HIGHPRI | WQ_MEM_RECLAIM, 1);
	if (!rk_send_wq) {
		pr_err("Re-Kernel: failed to allocate workqueue!\n");
		return LINE_ERROR;
	}
	INIT_WORK(&rk_send_work, rekernel_send_worker);

#ifdef CONFIG_REKERNEL_GENL
	pr_info("Re:Kernel v%s | DEVELOPER: Sakion Team | GENL FAMILY: %s\n",
		REKERNEL_MAJOR_VERSION, REKERNEL_GENL_FAMILY_NAME);
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 10, 0)
	if (genl_register_family_with_ops_groups(&rekernel_genl_family,
						 rekernel_genl_ops,
						 rekernel_genl_mcgrps) != 0) {
#else
	if (genl_register_family(&rekernel_genl_family) != 0) {
#endif
		pr_err("Failed to register Re:Kernel genl family!\n");
	} else {
		rekernel_genl_registered = true;
		any_ready = true;
		pr_info("Registered Re:Kernel genl family! ID: %d\n",
			(int)rekernel_genl_family.id);
	}
#endif /* CONFIG_REKERNEL_GENL */

#ifdef CONFIG_REKERNEL_LEGACY_NETLINK
	pr_info("Re:Kernel v%s | DEVELOPER: Sakion Team | USER PORT: %d\n",
		REKERNEL_MAJOR_VERSION, USER_PORT);
	for (netlink_unit = NETLINK_REKERNEL_MIN;
	     netlink_unit < NETLINK_REKERNEL_MAX; netlink_unit++) {
		netlink_socket = netlink_kernel_create(&init_net, netlink_unit,
						       &rekernel_legacy_cfg);
		if (netlink_socket != NULL)
			break;
	}

	if (netlink_socket == NULL) {
		pr_err("Failed to create legacy Re:Kernel netlink server!\n");
	} else {
		any_ready = true;
		pr_info("Created Re:Kernel legacy server! NETLINK UNIT: %d\n",
			netlink_unit);
#ifdef CONFIG_PROC_FS
		mutex_lock(&rekernel_proc_mutex);
		rekernel_dir = proc_mkdir("rekernel", NULL);
		if (!rekernel_dir) {
			pr_err("create /proc/rekernel failed!\n");
		} else {
			char buff[32];

			scnprintf(buff, sizeof(buff), "%d", netlink_unit);
			rekernel_unit_entry = proc_create(buff, 0644,
							  rekernel_dir,
							  &rekernel_unit_fops);
			if (!rekernel_unit_entry) {
				pr_err("create /proc/rekernel/%s failed!\n", buff);
			} else {
				rekernel_version_entry = proc_create("version", 0644,
								     rekernel_dir,
								     &rekernel_version_fops);
			}
		}
		mutex_unlock(&rekernel_proc_mutex);
#endif /* CONFIG_PROC_FS */
	}
#endif /* CONFIG_REKERNEL_LEGACY_NETLINK */

	if (!any_ready) {
		destroy_workqueue(rk_send_wq);
		rk_send_wq = NULL;
		return LINE_ERROR;
	}

	return LINE_SUCCESS;
}

void rekernel_netlink_stop(void)
{
	if (rk_send_wq) {
		flush_workqueue(rk_send_wq);
		destroy_workqueue(rk_send_wq);
		rk_send_wq = NULL;
	}

#ifdef CONFIG_REKERNEL_GENL
	if (rekernel_genl_registered) {
		genl_unregister_family(&rekernel_genl_family);
		rekernel_genl_registered = false;
	}
#endif

#ifdef CONFIG_REKERNEL_LEGACY_NETLINK
#ifdef CONFIG_PROC_FS
	rekernel_remove_proc();
#endif
	if (netlink_socket) {
		netlink_kernel_release(netlink_socket);
		netlink_socket = NULL;
	}
#endif
}
