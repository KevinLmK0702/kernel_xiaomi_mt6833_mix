/*
 * Copyright (c) Sakion Team. All rights reserved.
 *
 * File name: rekernel_main.c
 * Description: Re:Kernel built-in init/exit for NonGKI Linux 3.18-5.4.
 */
#include "rekernel_internal.h"

bool rekernel_task_frozen(struct task_struct *task)
{
	return line_is_frozen(task);
}
EXPORT_SYMBOL_GPL(rekernel_task_frozen);

static int __init start_rekernel(void)
{
	pr_info("Thank you for choosing Re:Kernel!\n");
#ifdef CONFIG_REKERNEL_DEBUG
	pr_info("Debug mode is enabled!\n");
#endif
#ifdef CONFIG_REKERNEL_NETWORK
	pr_info("NetFilter is enabled!\n");
#endif

	if (rekernel_netlink_start() != LINE_SUCCESS)
		return -ENODEV;

	if (register_netfilter() != LINE_SUCCESS) {
		pr_err("%s: Failed to hook netfilter!\n", __func__);
		rekernel_netlink_stop();
		return -ENODEV;
	}

	pr_info("Re:Kernel v%s initialized!\n", REKERNEL_MAJOR_VERSION);
	return 0;
}

static void __exit exit_rekernel(void)
{
	pr_info("Re:Kernel closing...\n");
	unregister_netfilter();
	rekernel_netlink_stop();
}

module_init(start_rekernel);
module_exit(exit_rekernel);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Sakion Team");
MODULE_DESCRIPTION("Make tombstone users get a better experience.");
