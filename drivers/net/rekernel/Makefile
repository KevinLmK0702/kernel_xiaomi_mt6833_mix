obj-$(CONFIG_REKERNEL) += rekernel.o
rekernel-y := rekernel_main.o rekernel_netlink.o rekernel_binder.o rekernel_signal.o
rekernel-$(CONFIG_REKERNEL_NETWORK) += rekernel_netfilter.o

ifneq ($(shell grep -qs 'cgroup_task_frozen' $(srctree)/include/linux/cgroup.h && echo y),)
ccflags-y += -DREKERNEL_HAS_CGROUP_TASK_FROZEN
endif
ifneq ($(shell grep -qs 'cgroup_task_freeze' $(srctree)/include/linux/cgroup.h && echo y),)
ccflags-y += -DREKERNEL_HAS_CGROUP_TASK_FREEZE
endif
