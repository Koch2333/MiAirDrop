// SPDX-License-Identifier: GPL-2.0
/*
 * Wonder consumer for Xiaomi's WonderTap provider (interface version 1.6.5).
 *
 * Based on the Wonder driver in AOSP kernel/common (android-mainline,
 * drivers/android/wonder/), written for and tested only on GKI 6.12
 * (android16-6.12, 6.12.69). The kernel API used is 6.12's: mac80211
 * sta_rc_update and config(hw, changed), a void platform_driver.remove and a
 * const struct ctl_table in sysctl handlers. Other kernels need those
 * adapted. The provider ABI is checked by the BUILD_BUG_ONs in
 * xiaomi_wonder_init.
 */
#include <linux/component.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sysctl.h>
#include <linux/version.h>
#include <net/net_namespace.h>

#include "core.h"
#include "mac80211.h"

struct xiaomi_wonder_provider {
	u32 version;
	const struct wondertap_ops *ops;
};

struct xiaomi_wonder {
	struct device_node *provider_node;
	struct wonder_data *wonder;
	struct mutex lock;
	/* Before 6.6 register_net_sysctl() walked the table up to an empty
	 * entry; since then it takes the array size and rejects empty entries. */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 6, 0)
	struct ctl_table table[2];
#else
	struct ctl_table table[1];
#endif
	struct ctl_table_header *sysctl;
	int enabled;
};

static atomic_t wonder_claimed = ATOMIC_INIT(0);
static struct platform_device *explicit_master;
/* 17 Pro Max's DT has the CNSS provider node but no Wonder master node. */
static char *provider_path = "/soc/qcom,cnss-vendor-wlan-wonder";
module_param(provider_path, charp, 0444);
MODULE_PARM_DESC(provider_path, "Provider DT path used when the master DT node is absent");
module_param(physical_name, charp, 0444);

static int xiaomi_wonder_compare_of(struct device *dev, void *node)
{
	return dev->of_node == node;
}

static void xiaomi_wonder_release_of(struct device *dev, void *node)
{
	of_node_put(node);
}

static int xiaomi_wonder_enable(const struct ctl_table *table, int write,
				void *buffer, size_t *lenp, loff_t *ppos)
{
	struct xiaomi_wonder *ctx = container_of(table->data,
					       struct xiaomi_wonder, enabled);
	struct ctl_table local = *table;
	int value;
	int ret;

	mutex_lock(&ctx->lock);
	value = ctx->wonder && READ_ONCE(ctx->wonder->provider_ready) ? ctx->enabled : 0;
	local.data = &value;
	ret = proc_dointvec_minmax(&local, write, buffer, lenp, ppos);
	if (!ret && write) {
		if (value && (!ctx->wonder || !READ_ONCE(ctx->wonder->provider_ready)))
			ret = -ENODEV;
		else if (!value && xiaomi_wonder_writer_is_system())
			/* This module exists to enable AirDrop: ignore the cloud
			 * switch turning it off, but report success to the framework. */
			pr_info("ignored wonder_enable=0 from system_server\n");
		else
			ctx->enabled = value;
	}
	mutex_unlock(&ctx->lock);
	return ret;
}

static bool xiaomi_wonder_ops_complete(const struct wondertap_ops *ops)
{
	return ops && ops->init && ops->deinit && ops->set_freq &&
		ops->set_filter && ops->set_fixed_tx_rate && ops->set_tx_rate_mask &&
		ops->get_capabilities && ops->channel_schedule_request &&
		ops->get_mac_tsf && ops->get_channel_status_report && ops->set_station_info;
}

static int xiaomi_wonder_bind(struct device *dev)
{
	struct xiaomi_wonder *ctx = dev_get_drvdata(dev);
	struct xiaomi_wonder_provider *provider;
	struct platform_device *pdev;
	int ret;

	if (atomic_cmpxchg(&wonder_claimed, 0, 1))
		return -EBUSY;
	ret = component_bind_all(dev, NULL);
	if (ret)
		goto release_claim;
	pdev = of_find_device_by_node(ctx->provider_node);
	if (!pdev) {
		ret = -ENODEV;
		goto unbind;
	}
	provider = platform_get_drvdata(pdev);
	if (!provider || provider->version != WONDER_VERSION_XIAOMI_1_6_5 ||
	    !xiaomi_wonder_ops_complete(provider->ops)) {
		ret = -EPROTONOSUPPORT;
		goto put_provider;
	}
	/* Only the provider ops change; the wiphy and wonder_enable persist. */
	ret = wonder_attach_provider(ctx->wonder, provider->ops, provider->version);
	if (ret)
		goto put_provider;
	put_device(&pdev->dev);
	return 0;

put_provider:
	put_device(&pdev->dev);
unbind:
	component_unbind_all(dev, NULL);
release_claim:
	atomic_set(&wonder_claimed, 0);
	return ret;
}

static void xiaomi_wonder_unbind(struct device *dev)
{
	struct xiaomi_wonder *ctx = dev_get_drvdata(dev);

	wonder_detach_provider(ctx->wonder);
	component_unbind_all(dev, NULL);
	atomic_set(&wonder_claimed, 0);
}

static const struct component_master_ops xiaomi_wonder_master_ops = {
	.bind = xiaomi_wonder_bind,
	.unbind = xiaomi_wonder_unbind,
};

static int xiaomi_wonder_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node **explicit_node = dev_get_platdata(dev);
	struct component_match *match = NULL;
	struct xiaomi_wonder *ctx;
	int ret;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	mutex_init(&ctx->lock);
	ctx->provider_node = dev->of_node ?
		of_parse_phandle(dev->of_node, "wondertap-provider", 0) :
		(explicit_node ? of_node_get(*explicit_node) : NULL);
	if (!ctx->provider_node)
		return -ENODEV;
	ctx->wonder = wonder_mac80211_init();
	if (IS_ERR(ctx->wonder)) {
		ret = PTR_ERR(ctx->wonder);
		goto put_node;
	}
	platform_set_drvdata(pdev, ctx);
	component_match_add_release(dev, &match, xiaomi_wonder_release_of,
				    xiaomi_wonder_compare_of, of_node_get(ctx->provider_node));
	ret = component_master_add_with_match(dev, &xiaomi_wonder_master_ops, match);
	if (ret)
		goto free_wonder;
	ctx->table[0] = (struct ctl_table) {
		.procname = "wonder_enable",
		.data = &ctx->enabled,
		.maxlen = sizeof(ctx->enabled),
		.mode = 0644,
		.proc_handler = xiaomi_wonder_enable,
		.extra1 = SYSCTL_ZERO,
		.extra2 = SYSCTL_ONE,
	};
	ctx->sysctl = register_net_sysctl(&init_net, "net/wonder", ctx->table);
	if (!ctx->sysctl) {
		ret = -ENOMEM;
		component_master_del(dev, &xiaomi_wonder_master_ops);
		goto free_wonder;
	}
	return 0;

free_wonder:
	wonder_mac80211_exit(ctx->wonder);
put_node:
	of_node_put(ctx->provider_node);
	return ret;
}

static void xiaomi_wonder_remove(struct platform_device *pdev)
{
	struct xiaomi_wonder *ctx = platform_get_drvdata(pdev);

	unregister_net_sysctl_table(ctx->sysctl);
	component_master_del(&pdev->dev, &xiaomi_wonder_master_ops);
	wonder_mac80211_exit(ctx->wonder);
	of_node_put(ctx->provider_node);
}

static const struct of_device_id xiaomi_wonder_of_match[] = {
	{ .compatible = "google,wonder-drv-v1" },
	{},
};
MODULE_DEVICE_TABLE(of, xiaomi_wonder_of_match);

static struct platform_driver xiaomi_wonder_driver = {
	.probe = xiaomi_wonder_probe,
	.remove = xiaomi_wonder_remove,
	.driver = {
		.name = "xiaomi-wonder",
		.of_match_table = xiaomi_wonder_of_match,
	},
};

static int __init xiaomi_wonder_init(void)
{
	struct device_node *node;
	int ret;

	BUILD_BUG_ON(offsetof(struct xiaomi_wonder_provider, ops) != 8);
	BUILD_BUG_ON(sizeof(struct wondertap_ops) != 11 * sizeof(void *));
	BUILD_BUG_ON(sizeof(struct wondertap_capability) != 12);
	BUILD_BUG_ON(sizeof(struct wondertap_init_params) != 56);
	ret = platform_driver_register(&xiaomi_wonder_driver);
	if (ret || !provider_path || !*provider_path)
		return ret;
	node = of_find_node_by_path(provider_path);
	if (!node) {
		ret = -ENODEV;
		goto unregister_driver;
	}
	explicit_master = platform_device_register_data(NULL, "xiaomi-wonder",
							PLATFORM_DEVID_NONE, &node, sizeof(node));
	if (IS_ERR(explicit_master)) {
		ret = PTR_ERR(explicit_master);
		explicit_master = NULL;
		of_node_put(node);
		goto unregister_driver;
	}
	return 0;

unregister_driver:
	platform_driver_unregister(&xiaomi_wonder_driver);
	return ret;
}

static void __exit xiaomi_wonder_exit(void)
{
	if (explicit_master) {
		struct device_node *node =
			*(struct device_node **)explicit_master->dev.platform_data;

		platform_device_unregister(explicit_master);
		of_node_put(node);
	}
	platform_driver_unregister(&xiaomi_wonder_driver);
}

module_init(xiaomi_wonder_init);
module_exit(xiaomi_wonder_exit);
MODULE_DESCRIPTION("Xiaomi component Wonder consumer adaptation");
MODULE_LICENSE("GPL");
