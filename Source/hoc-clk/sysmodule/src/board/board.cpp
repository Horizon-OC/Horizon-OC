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

#include <battery.h>
#include <hocclk.h>
#include <i2c.h>
#include <max17050.h>
#include <notification.h>
#include <pwm.h>
#include <registers.h>
#include <switch.h>
#include <tmp451.h>

#include "../display/display_refresh_rate.hpp"
#include "../file/file_utils.hpp"
#include "../hos/apm_ext.h"
#include "../hos/integrations.hpp"
#include "../hos/rgltr_services.h"
#include "../tsensor/aotag.hpp"
#include "../tsensor/soctherm.hpp"
#include "board.hpp"
#include "board_fuse.hpp"
#include "board_load.hpp"
#include "board_misc.hpp"
#include "board_volt.hpp"
#include "switch/services/psc.h"
#include <ipc_server.h>
#include <lockable_mutex.h>
#include "../mapping/mem_map.hpp"
#include "../soc/dram_mrr.hpp"
#include "../i2c/max77620_wdt.hpp"
#include "../mgr/clock_manager.hpp"
#include "../file/config.hpp"
#include "../file/kip.hpp"

namespace board {

    u64 clkVirtAddr, dsiVirtAddr, apbVirtAddr, fuseVirtAddr;

    HocClkSocType gSocType;
    u8 gDramID;
    HocClkConsoleType gConsoleType = HocClkConsoleType_Icosa;
    FuseData fuseData;
    u8 speedoBracket;
    u8 cpuSpeedoBracket;
    PwmChannelSession iCon;

    u32 fd = 0, fd2 = 0;

    #define PMC_BASE 0x7000E400
    #define APB_MISC_GP_HIDREV 0x804
    #define GP_HIDREV_MAJOR_T210 0x1
    #define GP_HIDREV_MAJOR_T210B01 0x2
    #define APB_BASE 0x70000000
    #define FUSE_RESERVED_ODMX(x) (0x1C8 + 4 * (x))
    #define FUSE_OFFSET 0x800

    constexpr u32 pscDependencies[] = { PscPmModuleId_Olsc };
    constexpr PscPmModuleId PscModuleId = (PscPmModuleId)705;

    PscPmModule s_pscModule;
    bool s_pscPrepared = false;
    Thread s_pscThread;
    bool s_pscExit = false;

    void PscThreadFunc(void *) {
        while (!s_pscExit) {
            Result rc = eventWait(&s_pscModule.event, 1'000'000'000ULL);
            if (R_FAILED(rc)) {
                continue; // Timeout
            }

            PscPmState state;
            u32 flags;
            rc = pscPmModuleGetRequest(&s_pscModule, &state, &flags);
            if (R_SUCCEEDED(rc)) {
                tsensor::SetSocthermAllowed(state == PscPmState_Awake);

                /* required to avoid a race */
                if (state == PscPmState_Awake) {
                    display::Resume();
                } else if (state == PscPmState_ReadySleep || state == PscPmState_ReadyShutdown) {
                    display::Suspend();
                }

                if (state == PscPmState_ReadyAwaken) {
                    i2c::wdt::ResetWdtEnableState();
                    i2c::wdt::Pet();

                    if(board::GetSocType() == HocClkSocType_Mariko &&
                       file::config::GetConfigValue(HocClkConfigValue_CPUDVFSMode) == CPUDVFSMode_Modify) {
                        s32 cpuDvfsOffset = file::config::GetConfigValue(HocClkConfigValue_CPUDVFSOffset);
                        cpuDvfsOffset = std::max(cpuDvfsOffset, -80);
                        u32 cpuVmin = GetMinimumCpuVmin(mgr::GetNearestOverrideHz(HocClkModule_MEM) / 1000000, GetCpuSpeedoBracket());

                        if (cpuVmin) {
                            cpuVmin += cpuDvfsOffset;
                        }

                        ApplyCpuMinVolt(cpuVmin, true);
                    }

                    file::utils::LogLine("[brd]: Ready to awaken");
                } else if (state == PscPmState_ReadySleep) {
                    i2c::wdt::Disarm();

                    ResetToStockMem();
                    ResetToStockCpu();
                    ApplyCpuMinVolt(0, true);

                    file::utils::LogLine("[brd]: Ready to sleep");
                } else if (state == PscPmState_ReadyShutdown) {
                    i2c::wdt::Disarm();

                    ResetToStockMem();
                    ResetToStockCpu();
                    ApplyCpuMinVolt(0, true);

                    file::utils::LogLine("[brd]: Ready to shutdown");
                }

                pscPmModuleAcknowledge(&s_pscModule, state);
            }
        }
    }

    void FetchHardwareInfos() {
        ReadFuses(fuseData, fuseVirtAddr);
        SetGpuBracket(fuseData.gpuSpeedo, speedoBracket);
        SetCpuBracket(fuseData.cpuSpeedo, cpuSpeedoBracket);

        u32 hidrev = *(u32 *)(apbVirtAddr + APB_MISC_GP_HIDREV);
        if (((hidrev >> 4) & 0xF) >= GP_HIDREV_MAJOR_T210B01) {
            gSocType = HocClkSocType_Mariko;
        } else {
            gSocType = HocClkSocType_Erista;
        }

        u32 odm4 = *(u32 *)(fuseVirtAddr + FUSE_OFFSET + FUSE_RESERVED_ODMX(4));

        if (gSocType == HocClkSocType_Mariko) {
            switch ((odm4 & 0xF0000) >> 16) {
                case 2:
                    gConsoleType = HocClkConsoleType_Hoag;
                    break;
                case 4:
                    gConsoleType = HocClkConsoleType_Aula;
                    break;
                case 1:
                default:
                    gConsoleType = HocClkConsoleType_Iowa;
            }
        } else {
            gConsoleType = HocClkConsoleType_Icosa;
        }

        gDramID = (odm4 & 0xF8) >> 3;
        // Get extended dram id info.
        if (gSocType == HocClkSocType_Mariko) {
            gDramID |= (odm4 & 0x7000) >> 7;
        }
    }

    /* TODO: Check for config */
    void Initialize() {
        Result rc = 0;

        if (HOSSVC_HAS_CLKRST) {
            rc = clkrstInitialize();
            ASSERT_RESULT_OK(rc, "clkrstInitialize");
        } else {
            rc = pcvInitialize();
            ASSERT_RESULT_OK(rc, "pcvInitialize");
        }

        rc = apmExtInitializeSys();
        ASSERT_RESULT_OK(rc, "apmExtInitialize");

        rc = psmInitialize();
        ASSERT_RESULT_OK(rc, "psmInitialize");

        if (HOSSVC_HAS_TC) {
            rc = tcInitialize();
            ASSERT_RESULT_OK(rc, "tcInitialize");
        }

        rc = max17050Initialize();
        ASSERT_RESULT_OK(rc, "max17050Initialize");

        rc = tmp451Initialize();
        ASSERT_RESULT_OK(rc, "tmp451Initialize");

        rc = pmdmntInitialize();
        ASSERT_RESULT_OK(rc, "pmdmntInitialize");

        rc = rgltrInitialize();
        ASSERT_RESULT_OK(rc, "rgltrInitialize");

        rc = QueryMemoryMapping(&clkVirtAddr, 0x60006000, 0x1000);
        ASSERT_RESULT_OK(rc, "QueryMemoryMapping (clk)");

        rc = QueryMemoryMapping(&dsiVirtAddr, 0x54300000, 0x40000);
        ASSERT_RESULT_OK(rc, "QueryMemoryMapping (dsi)");

        rc = QueryMemoryMapping(&apbVirtAddr, 0x70000000, 0x1000);
        ASSERT_RESULT_OK(rc, "QueryMemoryMapping (apb)");

        rc = QueryMemoryMapping(&fuseVirtAddr, 0x7000F000, 0x1000);
        ASSERT_RESULT_OK(rc, "QueryMemoryMapping (fuse)");

        FetchHardwareInfos();

        Result nvCheck = 1;
        if (R_SUCCEEDED(nvInitialize())) {
            nvCheck = nvOpen(&fd, "/dev/nvhost-ctrl-gpu");
            Result nvCheck_sched = nvOpen(&fd2, "/dev/nvsched-ctrl");
            /* This can be improved. */
            NvSchedSucceed(nvCheck_sched);

            if (R_SUCCEEDED(nvCheck_sched)) {
                SchedSetFD2(fd2);
            }
        }

        StartLoad(nvCheck, fd);

        batteryInfoInitialize();

        tsensor::InitializeSoctherm();  // SOCTHERM must be init before AOTAG

        // PMC exosphere check
        SecmonArgs args = {};
        args.X[0] = 0xF0000002;
        args.X[1] = PMC_BASE;
        svcCallSecureMonitor(&args);

        if (args.X[1] != PMC_BASE) {  // if param 1 is identical read failed
            tsensor::InitializeAotag(GetSocType() == HocClkSocType_Mariko);
        }

        Result pwmCheck = 1;
        if (hosversionAtLeast(6, 0, 0) && R_SUCCEEDED(pwmInitialize())) {
            pwmCheck = pwmOpenSession2(&iCon, 0x3D000001);
        }

        StartMiscThread(pwmCheck, &iCon);

        display::DisplayRefreshConfig cfg = { .clkVirtAddr = clkVirtAddr,
                                              .dsiVirtAddr = dsiVirtAddr,
                                              .isLite = (GetConsoleType() == HocClkConsoleType_Hoag),
                                              .isAula = (GetConsoleType() == HocClkConsoleType_Aula),
                                              .isRetroSUPER = false };
        display::Initialize(&cfg);

        CacheDfllData();
        InitializeCpuLut(file::kip::IsKipLoaded());
        CacheGpuVoltTable();

        rc = pscmInitialize();
        ASSERT_RESULT_OK(rc, "pscmInitialize");

        rc = pscmGetPmModule(&s_pscModule, PscModuleId, pscDependencies, sizeof(pscDependencies) / sizeof(u32), true);
        ASSERT_RESULT_OK(rc, "pscmGetPmModule");

        rc = threadCreate(&s_pscThread, PscThreadFunc, nullptr, NULL, 0x2000, 0x10, 3);
        ASSERT_RESULT_OK(rc, "threadCreate");

        rc = threadStart(&s_pscThread);
        ASSERT_RESULT_OK(rc, "threadStart");
    }

    void Exit() {
        if (HOSSVC_HAS_CLKRST) {
            clkrstExit();
        } else {
            pcvExit();
        }

        apmExtExitSys();
        psmExit();
        rgltrExit();
        if (HOSSVC_HAS_TC) {
            tcExit();
        }

        max17050Exit();
        tmp451Exit();
        display::Shutdown();

        ExitLoad();

        ExitMiscThread();

        pwmChannelSessionClose(&iCon);
        pwmExit();
        batteryInfoExit();
        pmdmntExit();
        nvExit();

        eventFire(&s_pscModule.event);
        threadWaitForExit(&s_pscThread);
        threadClose(&s_pscThread);

        pscPmModuleFinalize(&s_pscModule);
        pscPmModuleClose(&s_pscModule);
        pscmExit();

        i2c::wdt::Disarm();
    }

    HocClkSocType GetSocType() {
        return gSocType;
    }

    HocClkConsoleType GetConsoleType() {
        return gConsoleType;
    }

    u8 GetDramID() {
        return soc::IdentifyDramId();
    }

    u8 GetFuseDramId() {
        return gDramID;
    }

    bool IsDram8GB() {
        SecmonArgs args = {};
        args.X[0] = 0xF0000002;
        args.X[1] = MC_REGISTER_BASE + MC_EMEM_CFG_0;
        svcCallSecureMonitor(&args);

        if (args.X[1] == (MC_REGISTER_BASE + MC_EMEM_CFG_0)) {  // if param 1 is identical read failed
            hos::WriteNotification("Horizon OC\nSecmon read failed!\n This may be a hardware issue!");
            return false;
        }

        return args.X[1] == 0x00002000 ? true : false;
    }

    /* TODO: Put this into a different file. */
    void SetDisplayRefreshDockedState(bool docked) {
        if (GetConsoleType() != HocClkConsoleType_Hoag) {
            display::SetDockedState(docked);
        }
    }

    FuseData *GetFuseData() {
        return &fuseData;
    }

    u8 GetGpuSpeedoBracket() {
        return speedoBracket;
    }

    u8 GetCpuSpeedoBracket() {
        return cpuSpeedoBracket;
    }

}  // namespace board
