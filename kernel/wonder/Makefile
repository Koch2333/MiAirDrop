# SPDX-License-Identifier: GPL-2.0-only

obj-$(CONFIG_ANDROID_WONDER) += wonder.o
wonder-objs := \
	main.o			\
	mac80211.o		\
	wondertap.o		\
	nl80211_ven_cmd.o	\
	ssr.o			\
	band_config.o

wonder-$(CONFIG_DEBUG_FS) += debugfs.o
