/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_netfilter.c
 * Description: Re:Kernel inbound-network monitor (v11.7 logic, NonGKI 3.18-5.4).
 *              Uses an RCU-protected UID hashmap with an atomic empty fast-path;
 *              only emits events for UIDs registered via ADD_MONITOR_NET.
 */
#include <linux/atomic.h>
#include <linux/skbuff.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#ifdef CONFIG_IPV6
#include <linux/netfilter_ipv6.h>
#include <net/ipv6.h>
#endif
#include <linux/hashtable.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/rculist.h>
#include <net/sock.h>
#include <net/ip.h>
#include <net/tcp.h>
#include <net/net_namespace.h>
#include "rekernel_internal.h"

/* hashmap for net monitor uids */
#define REKERNEL_NET_UID_HASH_BITS 6
static DEFINE_HASHTABLE(rekernel_net_uid_map, REKERNEL_NET_UID_HASH_BITS);
static atomic_t rekernel_net_uid_count = ATOMIC_INIT(0);

struct uid_info {
	uid_t uid;
	struct hlist_node hnode;
	struct rcu_head rcu;
};

static DEFINE_MUTEX(rekernel_net_uid_mutex);

static bool net_uid_monitored(uid_t uid)
{
	struct uid_info *entry;

	hash_for_each_possible_rcu(rekernel_net_uid_map, entry, hnode, uid) {
		if (entry->uid == uid)
			return true;
	}
	return false;
}

void net_uid_add(uid_t uid)
{
	mutex_lock(&rekernel_net_uid_mutex);
	if (!net_uid_monitored(uid)) {
		struct uid_info *entry = kmalloc(sizeof(*entry), GFP_KERNEL);

		if (entry) {
			entry->uid = uid;
			hash_add_rcu(rekernel_net_uid_map, &entry->hnode, uid);
			atomic_inc(&rekernel_net_uid_count);
		}
	}
	mutex_unlock(&rekernel_net_uid_mutex);
}

void net_uid_del(uid_t uid)
{
	struct uid_info *entry;

	mutex_lock(&rekernel_net_uid_mutex);
	hash_for_each_possible(rekernel_net_uid_map, entry, hnode, uid) {
		if (entry->uid == uid) {
			hash_del_rcu(&entry->hnode);
			atomic_dec(&rekernel_net_uid_count);
			kfree_rcu(entry, rcu);
			break;
		}
	}
	mutex_unlock(&rekernel_net_uid_mutex);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 4, 0)
static unsigned int rekernel_pkg_ipv4_ipv6_in(void *priv,
					      struct sk_buff *socket_buffer,
					      const struct nf_hook_state *state)
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(4, 1, 0)
static unsigned int rekernel_pkg_ipv4_ipv6_in(const struct nf_hook_ops *ops,
					      struct sk_buff *socket_buffer,
					      const struct nf_hook_state *state)
#else
static unsigned int rekernel_pkg_ipv4_ipv6_in(const struct nf_hook_ops *ops,
					      struct sk_buff *socket_buffer,
					      const struct net_device *in,
					      const struct net_device *out,
					      int (*okfn)(struct sk_buff *))
#endif
{
	struct sock *sk;
#ifdef CONFIG_IPV6
	unsigned int thoff = 0;
	unsigned short frag_off = 0;
#endif
	uid_t uid;
	unsigned int hook;
	const struct net_device *dev = NULL;
	struct tcphdr *th;
	int data_len = 0;
	bool monitored;
	u8 ip_ver;

	/* Zero-overhead fast path when no UIDs are being monitored. */
	if (likely(atomic_read(&rekernel_net_uid_count) == 0))
		return NF_ACCEPT;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 1, 0)
	if (!socket_buffer || !socket_buffer->len || !state)
		return NF_ACCEPT;
	hook = state->hook;
	if (hook == NF_INET_LOCAL_IN)
		dev = state->in;
#else
	if (!socket_buffer || !socket_buffer->len || !ops)
		return NF_ACCEPT;
	hook = ops->hooknum;
	if (hook == NF_INET_LOCAL_IN)
		dev = in;
#endif

	if (!dev)
		return NF_ACCEPT;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 4, 0)
	sk = skb_to_full_sk(socket_buffer);
	if (!sk || !sk_fullsock(sk))
		return NF_ACCEPT;
#else
	sk = socket_buffer->sk;
	if (!sk || sk->sk_state == TCP_TIME_WAIT)
		return NF_ACCEPT;
#endif

	uid = sock_i_uid(sk).val;
	if (uid < MIN_USERAPP_UID)
		return NF_ACCEPT;

	rcu_read_lock();
	monitored = net_uid_monitored(uid);
	rcu_read_unlock();
	if (!monitored)
		return NF_ACCEPT;

	if (!pskb_may_pull(socket_buffer, 1))
		return NF_ACCEPT;

	ip_ver = ip_hdr(socket_buffer)->version;
	if (ip_ver == 4) {
		struct iphdr *iph4;
		unsigned int ip_hdr_len;

		if (!pskb_may_pull(socket_buffer, sizeof(struct iphdr)))
			return NF_ACCEPT;

		iph4 = ip_hdr(socket_buffer);
		if (iph4->protocol != IPPROTO_TCP)
			return NF_ACCEPT;

		ip_hdr_len = iph4->ihl << 2;
		if (ip_hdr_len < sizeof(struct iphdr))
			return NF_ACCEPT;
		if (!pskb_may_pull(socket_buffer, ip_hdr_len + sizeof(struct tcphdr)))
			return NF_ACCEPT;

		iph4 = ip_hdr(socket_buffer);
		th = (struct tcphdr *)((unsigned char *)iph4 + ip_hdr_len);
		data_len = ntohs(iph4->tot_len) - ip_hdr_len - (th->doff << 2);
#ifdef CONFIG_IPV6
	} else if (ip_ver == 6) {
		struct ipv6hdr *iph6;

		if (!pskb_may_pull(socket_buffer, sizeof(struct ipv6hdr)))
			return NF_ACCEPT;

		if (ipv6_find_hdr(socket_buffer, &thoff, -1, &frag_off, NULL) != IPPROTO_TCP)
			return NF_ACCEPT;

		if (!pskb_may_pull(socket_buffer, thoff + sizeof(struct tcphdr)))
			return NF_ACCEPT;

		iph6 = ipv6_hdr(socket_buffer);
		th = (struct tcphdr *)(skb_network_header(socket_buffer) + thoff);
		data_len = ntohs(iph6->payload_len) - (thoff - sizeof(struct ipv6hdr)) - (th->doff << 2);
#endif
	} else {
		return NF_ACCEPT;
	}

	if (data_len <= 0 && !th->syn && !th->fin && !th->rst)
		return NF_ACCEPT;

#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("[Re-Kernel] Receive net data! target=%u\n", uid);
#endif
	if (rekernel_netlink_ready()) {
		char binder_kmsg[PACKET_SIZE];
		int len;

		if (ip_ver == 4) {
			len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
				"type=Network,target=%d,proto=ipv4,data_len=%d;",
				uid, data_len);
#ifdef CONFIG_IPV6
		} else if (ip_ver == 6) {
			len = scnprintf(binder_kmsg, sizeof(binder_kmsg),
				"type=Network,target=%d,proto=ipv6,data_len=%d;",
				uid, data_len);
#endif
		} else {
			return NF_ACCEPT;
		}
		sendMessage(binder_kmsg, len);
	}

	return NF_ACCEPT;
}

/* Only monitor input network packages */
static struct nf_hook_ops rekernel_nf_ops[] = {
	{
		.hook     = rekernel_pkg_ipv4_ipv6_in,
		.pf       = NFPROTO_IPV4,
		.hooknum  = NF_INET_LOCAL_IN,
		.priority = NF_IP_PRI_SELINUX_LAST + 1,
	},
#ifdef CONFIG_IPV6
	{
		.hook     = rekernel_pkg_ipv4_ipv6_in,
		.pf       = NFPROTO_IPV6,
		.hooknum  = NF_INET_LOCAL_IN,
		.priority = NF_IP6_PRI_SELINUX_LAST + 1,
	},
#endif
};

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 3, 0)
static int __net_init rekernel_net_init(struct net *net)
{
	return nf_register_net_hooks(net, rekernel_nf_ops, ARRAY_SIZE(rekernel_nf_ops));
}

static void __net_exit rekernel_net_exit(struct net *net)
{
	nf_unregister_net_hooks(net, rekernel_nf_ops, ARRAY_SIZE(rekernel_nf_ops));
}

static struct pernet_operations rekernel_net_ops = {
	.init = rekernel_net_init,
	.exit = rekernel_net_exit,
};
#endif

void unregister_netfilter(void)
{
	struct uid_info *entry;
	struct hlist_node *tmp;
	int bkt;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 3, 0)
	unregister_pernet_subsys(&rekernel_net_ops);
#else
	nf_unregister_hooks(rekernel_nf_ops, ARRAY_SIZE(rekernel_nf_ops));
#endif

	synchronize_rcu();
	mutex_lock(&rekernel_net_uid_mutex);
	hash_for_each_safe(rekernel_net_uid_map, bkt, tmp, entry, hnode) {
		hash_del(&entry->hnode);
		kfree(entry);
	}
	atomic_set(&rekernel_net_uid_count, 0);
	mutex_unlock(&rekernel_net_uid_mutex);
}

int register_netfilter(void)
{
	int rc;

	hash_init(rekernel_net_uid_map);
	atomic_set(&rekernel_net_uid_count, 0);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 3, 0)
	rc = register_pernet_subsys(&rekernel_net_ops);
#else
	rc = nf_register_hooks(rekernel_nf_ops, ARRAY_SIZE(rekernel_nf_ops));
#endif
	if (rc != 0) {
		pr_err("register netfilter hooks failed, rc=%d\n", rc);
		return LINE_ERROR;
	}

	return LINE_SUCCESS;
}
