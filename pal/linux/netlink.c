// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Generic Netlink Error/Spam Reporting (netlink.rs)
 */

#define pr_fmt(fmt) "minder: " fmt

#include "minder_pal.h"
#include "linux_priv.h"

#include <linux/kernel.h>
#include <linux/module.h>
#include <net/genetlink.h>

static bool g_nl_registered;

static const struct genl_multicast_group minder_nl_mcgrps[] = {
	[0] = { .name = MINDER_NL_MCGRP_REPORT },
};

static struct genl_family minder_genl_family = {
	.name = MINDER_NL_FAMILY_NAME,
	.version = MINDER_NL_FAMILY_VERSION,
	.maxattr = MINDER_NL_A_REPORT_MAX,
	.module = THIS_MODULE,
	.mcgrps = minder_nl_mcgrps,
	.n_mcgrps = ARRAY_SIZE(minder_nl_mcgrps),
};

int minder_netlink_init(void)
{
	int rc = genl_register_family(&minder_genl_family);
	if (rc == -EEXIST) {
		pr_info("genl family '%s' already owned by built-in binder; netlink reporting disabled\n",
			MINDER_NL_FAMILY_NAME);
		g_nl_registered = false;
		return 0;
	}
	if (rc != 0) {
		pr_warn("genl_register_family failed (%d); netlink reporting disabled\n",
			rc);
		g_nl_registered = false;
		return 0;
	}
	g_nl_registered = true;
	return 0;
}

void minder_netlink_exit(void)
{
	if (g_nl_registered) {
		genl_unregister_family(&minder_genl_family);
		g_nl_registered = false;
	}
}

bool minder_pal_netlink_has_listeners(void)
{
	if (!g_nl_registered)
		return false;
	return genl_has_listeners(&minder_genl_family, &init_net, 0);
}

int minder_pal_netlink_report(const struct minder_nl_report *report)
{
	struct sk_buff *skb;
	void *hdr;
	int rc;

	if (!g_nl_registered || !report)
		return 0;

	skb = genlmsg_new(NLMSG_GOODSIZE, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;

	hdr = genlmsg_put(skb, 0, 0, &minder_genl_family, 0,
			  MINDER_NL_CMD_REPORT);
	if (!hdr) {
		nlmsg_free(skb);
		return -EMSGSIZE;
	}

	if (nla_put_u32(skb, MINDER_NL_A_REPORT_ERROR, report->error) ||
	    (report->context &&
	     nla_put_string(skb, MINDER_NL_A_REPORT_CONTEXT, report->context)) ||
	    nla_put_u32(skb, MINDER_NL_A_REPORT_FROM_PID, report->from_pid) ||
	    nla_put_u32(skb, MINDER_NL_A_REPORT_FROM_TID, report->from_tid) ||
	    (report->has_to_pid &&
	     nla_put_u32(skb, MINDER_NL_A_REPORT_TO_PID, report->to_pid)) ||
	    (report->has_to_tid &&
	     nla_put_u32(skb, MINDER_NL_A_REPORT_TO_TID, report->to_tid)) ||
	    (report->is_reply &&
	     nla_put_flag(skb, MINDER_NL_A_REPORT_IS_REPLY)) ||
	    nla_put_u32(skb, MINDER_NL_A_REPORT_FLAGS, report->flags) ||
	    nla_put_u32(skb, MINDER_NL_A_REPORT_CODE, report->code) ||
	    nla_put_u32(skb, MINDER_NL_A_REPORT_DATA_SIZE, report->data_size)) {
		genlmsg_cancel(skb, hdr);
		nlmsg_free(skb);
		return -EMSGSIZE;
	}

	genlmsg_end(skb, hdr);

	rc = genlmsg_multicast(&minder_genl_family, skb, 0, 0, GFP_KERNEL);
	if (rc == -ESRCH)
		return 0;
	return rc;
}
