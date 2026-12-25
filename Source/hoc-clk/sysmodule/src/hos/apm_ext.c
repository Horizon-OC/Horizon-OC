/*
 * Copyright (c) Souldbminer, Lightos_ and Horizon OC Contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

/* --------------------------------------------------------------------------
 * "THE BEER-WARE LICENSE" (Revision 42):
 * <p-sam@d3vs.net>, <natinusala@gmail.com>, <m4x@m4xw.net>
 * wrote this file. As long as you retain this notice you can do whatever you
 * want with this stuff. If you meet any of us some day, and you think this
 * stuff is worth it, you can buy us a beer in return.  - The sys-clk authors
 * --------------------------------------------------------------------------
 */

#include <stdatomic.h>
#include "switch/kernel/mutex.h"
#include "switch/result.h"
#include "switch/sf/service.h"

#include "apm_ext.h"

static Service g_apmSrv;
static Service g_apmSysSrv;
static atomic_size_t g_refCnt;
static Mutex g_apm_mutex;

Result apmExtInitializeSys(void) {
    g_refCnt++;

    if (serviceIsActive(&g_apmSysSrv)) {
        return 0;
    }

    Result rc = smGetService(&g_apmSysSrv, "apm:sys");

    if (R_FAILED(rc)) {
        serviceClose(&g_apmSysSrv);
    }

    return rc;
}

void apmExtExitSys(void) {
    if (--g_refCnt == 0) {
        serviceClose(&g_apmSysSrv);
    }
}

static Result _apmExtDispatch(u32 cmd_id, const void *in, const u32 in_size, void *out, const u32 out_size) {
    mutexLock(&g_apm_mutex);
    Service apm_service;

    Result rc = smGetService(&apm_service, "apm");

    if (R_SUCCEEDED(rc)) {
        rc = serviceDispatchImpl(&apm_service, cmd_id, in, in_size, out, out_size, (SfDispatchParams){0});
    }

    serviceClose(&apm_service);

    mutexUnlock(&g_apm_mutex);

    return rc;
}

Result apmExtGetPerformanceMode(u32 *out_mode) {
    return _apmExtDispatch(1, NULL, 0, out_mode, sizeof(*out_mode));
}

Result apmExtSysRequestPerformanceMode(u32 mode) {
    return serviceDispatchIn(&g_apmSysSrv, 0, mode);
}

Result apmExtGetCurrentPerformanceConfiguration(u32 *out_conf) {
    return serviceDispatchOut(&g_apmSysSrv, 7, *out_conf);
}
