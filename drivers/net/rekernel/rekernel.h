#ifndef REKERNEL_H
#define REKERNEL_H

/* Re:Kernel version, single source of truth (used in logs and the version query). */
#define REKERNEL_MAJOR_VERSION		"11.7"

#define MIN_USERAPP_UID			(10000)
#define MAX_SYSTEM_UID			(2000)
#define SYSTEM_APP_UID			(1000)
#define RESERVE_ORDER			17
#define WARN_AHEAD_SPACE		(1 << RESERVE_ORDER)
#define INTERFACETOKEN_BUFF_SIZE	(140)
#define PARCEL_OFFSET			(16) /* sync with the writeInterfaceToken */
#define LINE_ERROR			(-1)
#define LINE_SUCCESS			(0)

/*
 * Legacy raw-netlink protocol commands from userspace.
 */
enum rekernel_cmd_type {
	REKERNEL_CMD_REMOVE_PROC = 1,
	REKERNEL_CMD_ADD_MONITOR_NET = 2,
	REKERNEL_CMD_DEL_MONITOR_NET = 3,
};

struct rekernel_cmd {
	int type;
};

struct rekernel_monitor_net_args {
	int uid;
};

/*
 * Generic Netlink protocol ABI (v10+/v11+).
 */
#define REKERNEL_GENL_FAMILY_NAME	"rekernel"
#define REKERNEL_GENL_VERSION		1
#define REKERNEL_GENL_MCGRP_NAME	"events"

/* generic netlink commands */
enum rekernel_genl_cmd {
	REKERNEL_C_UNSPEC,
	REKERNEL_C_EVENT,		/* kernel -> user, multicast event (REKERNEL_A_MSG) */
	REKERNEL_C_ADD_MONITOR_NET,	/* user -> kernel, add uid (carries REKERNEL_A_UID) */
	REKERNEL_C_DEL_MONITOR_NET,	/* user -> kernel, remove uid (carries REKERNEL_A_UID) */
	REKERNEL_C_GET_VERSION,		/* user -> kernel, query version; replies unicast with REKERNEL_A_MSG */
	__REKERNEL_C_MAX,
};
#define REKERNEL_C_MAX (__REKERNEL_C_MAX - 1)

/* generic netlink attributes */
enum rekernel_genl_attr {
	REKERNEL_A_UNSPEC,
	REKERNEL_A_MSG,		/* string: event payload in "key=value,...;" format */
	REKERNEL_A_UID,		/* u32: uid to monitor for MONITOR_NET */
	REKERNEL_A_PID,		/* u32: pid */
	__REKERNEL_A_MAX,
};
#define REKERNEL_A_MAX (__REKERNEL_A_MAX - 1)

#endif /* REKERNEL_H */
