/*
 * Copyright (c) Souldbminer, based on reasearch by MasaGratoR and Cooler3D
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

#include <algorithm>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <lockable_mutex.h>
#include <mutex>
#include <string.h>
#include <switch.h>

#include "../file/file_utils.hpp"
#include "display_refresh_rate.hpp"

namespace display {
#define DSI_CLOCK_HZ 234000000llu
#define NVDISP_GET_MODE2 0x803C021B
#define NVDISP_SET_MODE2 0x403C021C
#define NVDISP_VALIDATE_MODE2 0xC03C021D
#define NVDISP_GET_MODE_DB2 0xEF20021E
#define NVDISP_GET_PANEL_DATA 0xC01C0226
#define NVDISP_PANEL_GET_VENDOR_ID 0xC003021A

#define MAX_REFRESH_RATE 72

    static DisplayRefreshConfig g_config = { 0 };
    static bool g_initialized = false;

    static LockableMutex g_mutex;
    static bool g_suspended = false;
    
    static uint8_t g_dockedHighestRefreshRate = 60;
    static uint8_t g_dockedLinkRate = 10;
    static bool g_wasRetroSuperTurnedOff = false;
    static uint32_t g_lastVActive = 1080;
    static bool g_canChangeRefreshRateDocked = false;
    static uint8_t g_lastVActiveSet = 0;

    static const uint8_t g_dockedRefreshRates[] = { 40,  45,  50,  55,  60,  70,  72,  75,  80,  90,  95,  100, 110, 120,
                                                    130, 140, 144, 150, 160, 165, 170, 180, 190, 200, 210, 220, 230, 240 };
    // Calculate with this tool:

    // https://tomverbeure.github.io/video_timings_calculator?horiz_pixels=1920&vert_pixels=1080&refresh_rate=240&margins=false&interlaced=false&bpc=8&color_fmt=rgb444&video_opt=false&custom_hblank=80&custom_vblank=6

    /*
    typedef struct {
        uint16_t hFrontPorch;
        uint8_t hSyncWidth;
        uint8_t hBackPorch;
        uint8_t vFrontPorch;
        uint8_t vSyncWidth;
        uint8_t vBackPorch;
        uint8_t VIC;
        uint32_t pixelClock_kHz;
    } DockedTimings;
    */
    static const DockedTimings g_dockedTimings1080p[] = {
        { 8, 32, 40, 7, 8, 6, 0, 88080 },        // 40Hz
        { 8, 32, 40, 9, 8, 6, 0, 99270 },        // 45Hz
        { 528, 44, 148, 4, 5, 36, 31, 148500 },  // 50Hz
        { 8, 32, 40, 15, 8, 6, 0, 121990 },      // 55Hz
        { 88, 44, 148, 4, 5, 36, 16, 148500 },   // 60Hz
        { 8, 32, 40, 22, 8, 6, 0, 156240 },      // 70Hz
        { 8, 32, 40, 23, 8, 6, 0, 160848 },      // 72Hz
        { 8, 32, 40, 25, 8, 6, 0, 167850 },      // 75Hz
        { 8, 32, 40, 28, 8, 6, 0, 179520 },      // 80Hz
        { 8, 32, 40, 33, 8, 6, 0, 202860 },      // 90Hz
        { 8, 32, 40, 36, 8, 6, 0, 214700 },      // 95Hz
        { 528, 44, 148, 4, 5, 36, 64, 297000 },  // 100Hz
        { 8, 32, 40, 44, 8, 6, 0, 250360 },      // 110Hz
        { 88, 44, 148, 4, 5, 36, 63, 297000 },   // 120Hz
        { 8, 32, 40, 55, 8, 6, 0, 298750 },      // 130Hz CVT-RBv2
        { 8, 32, 40, 61, 8, 6, 0, 323400 },      // 140Hz CVT-RBv2
        { 8, 32, 40, 63, 8, 6, 0, 333216 },      // 144Hz CVT-RBv2
        { 8, 32, 40, 67, 8, 6, 0, 348300 },      // 150Hz CVT-RBv2
        { 8, 32, 40, 72, 8, 6, 0, 373120 },      // 160Hz CVT-RBv2
        { 8, 32, 40, 75, 8, 6, 0, 385770 },      // 165Hz CVT-RBv2
        { 8, 32, 40, 78, 8, 6, 0, 398480 },      // 170Hz CVT-RBv2
        { 8, 32, 40, 84, 8, 6, 0, 424080 },      // 180Hz CVT-RBv2
        { 8, 32, 40, 90, 8, 6, 0, 449920 },      // 190Hz CVT-RBv2
        { 8, 32, 40, 96, 8, 6, 0, 476000 },      // 200Hz CVT-RBv2
        { 8, 32, 40, 102, 8, 6, 0, 502320 },     // 210Hz CVT-RBv2
        { 8, 32, 40, 108, 8, 6, 0, 528880 },     // 220Hz CVT-RBv2
        { 8, 32, 40, 114, 8, 6, 0, 555680 },     // 230Hz CVT-RBv2
        { 8, 32, 40, 121, 8, 6, 0, 583200 },     // 240Hz CVT-RBv2
        // technically you can go to 476hz, but in practice, why would you?
    };

    // These timings *should* work but are untested
    static const HandheldTimings g_handheldTimingsRETRO[] = {
        { 72, 136, 72, 1, 660, 9, 78000 },  // 40Hz
        { 72, 136, 72, 1, 612, 9, 77982 },  // 41Hz
        { 72, 136, 72, 1, 567, 9, 77994 },  // 42Hz
        { 72, 136, 72, 1, 524, 9, 78002 },  // 43Hz
        { 72, 136, 72, 1, 483, 9, 78012 },  // 44Hz
        { 72, 136, 72, 1, 443, 9, 77985 },  // 45Hz
        { 72, 136, 72, 1, 406, 9, 78016 },  // 46Hz
        { 72, 136, 72, 1, 370, 9, 78020 },  // 47Hz
        { 72, 136, 72, 1, 335, 9, 78000 },  // 48Hz
        { 72, 136, 72, 1, 302, 9, 78008 },  // 49Hz
        { 72, 136, 72, 1, 270, 9, 78000 },  // 50Hz
        { 72, 136, 72, 1, 239, 9, 77979 },  // 51Hz
        { 72, 136, 72, 1, 210, 9, 78000 },  // 52Hz
        { 72, 136, 72, 1, 182, 9, 78016 },  // 53Hz
        { 72, 136, 72, 1, 154, 9, 77976 },  // 54Hz
        { 72, 136, 72, 1, 128, 9, 77990 },  // 55Hz
        { 72, 136, 72, 1, 103, 9, 78008 },  // 56Hz
        { 72, 136, 72, 1, 78, 9, 77976 },   // 57Hz
        { 72, 136, 72, 1, 55, 9, 78010 },   // 58Hz
        { 72, 136, 72, 1, 32, 9, 77998 },   // 59Hz
        { 72, 136, 72, 1, 10, 9, 78000 },   // 60Hz
    };

    static const MinMaxRefreshRate g_handheldModeRefreshRate = { 40, 80 };

    #define HANDHELD_LINE_SHORT_MAX_HZ 90
    #define HANDHELD_LINE_NO_PATCH_MAX_HZ 75
    #define HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA 64

    #define PANEL_VENDOR_JDI 0x10           // LPM062M326A and LAM062M109A

    #define DSI_INIT_SEQ_DATA_3 0x1E        // Unused by HOS
    #define SHORT_LINE_RESULT_OK 1          // 0 hook missing, 2 read failed, 3 unexpected panel timings, 4 write failed.

    #define HANDHELD_V_TOTAL 1300
    #define AULA_RATE_STEP 5

    #define CLK_RST_DEVICES_H 0x8
    #define CLK_OUT_ENB_H 0x14
    #define CLK_H_DSI (1u << 16)

    typedef struct {
        uint32_t hSyncWidth;
        uint32_t hFrontPorch;
        uint32_t hBackPorch;
        uint32_t hTotal;
    } HandheldLine;

    static const HandheldLine g_handheldLineStock = { 72, 136, 72, 1000 };
    static const HandheldLine g_handheldLineShort = { 8, 36, 24, 788 };
    static const HandheldLine g_handheldLineAula = { 68, 136, 76, 1000 };

    static bool g_handheldLineFast = false;  // Short line, or the Aula one.
    static uint32_t g_handheldHTotal = 1000;
    static bool g_handheldLineKnown = false;
    static uint32_t g_handheldLineRate = 0;
    static uint32_t g_handheldLineBreakPoint = 71;  // Above this, the short line is used.
    static bool g_shortLineUnavailable = false;
    static bool g_panelKnown = false;

    static uint8_t _getDockedRefreshRateIterator(uint32_t refreshRate) {
        for (size_t i = 0; i < sizeof(g_dockedRefreshRates) / sizeof(g_dockedRefreshRates[0]); i++) {
            if (g_dockedRefreshRates[i] == refreshRate)
                return i;
        }
        return 0xFF;
    }

    static void _changeOledElvssSettings(const uint32_t *offsets, const uint32_t *value, uint32_t size, uint32_t start) {
        if (!g_config.dsiVirtAddr || !value || !size)
            return;

        volatile uint32_t *dsi = (uint32_t *)g_config.dsiVirtAddr;

#define DSI_VIDEO_MODE_CONTROL 0x4E
#define DSI_WR_DATA 0xA
#define DSI_TRIGGER 0x13
#define MIPI_DSI_DCS_SHORT_WRITE_PARAM 0x15
#define MIPI_DSI_DCS_LONG_WRITE 0x39
#define MIPI_DCS_PRIV_SM_SET_REG_OFFSET 0xB0
#define MIPI_DCS_PRIV_SM_SET_ELVSS 0xB1

        dsi[DSI_VIDEO_MODE_CONTROL] = true;
        svcSleepThread(20000000);

        dsi[DSI_WR_DATA] = MIPI_DSI_DCS_LONG_WRITE | (5 << 8);
        dsi[DSI_WR_DATA] = 0x5A5A5AE2;
        dsi[DSI_WR_DATA] = 0x5A;
        dsi[DSI_TRIGGER] = 0;

        for (size_t i = start; i < size; i++) {
            dsi[DSI_WR_DATA] = ((MIPI_DCS_PRIV_SM_SET_REG_OFFSET | ((offsets[i] % 0x100) << 8)) << 8) | MIPI_DSI_DCS_SHORT_WRITE_PARAM;
            dsi[DSI_TRIGGER] = 0;
            dsi[DSI_WR_DATA] = ((MIPI_DCS_PRIV_SM_SET_ELVSS | (value[i] << 8)) << 8) | MIPI_DSI_DCS_SHORT_WRITE_PARAM;
            dsi[DSI_TRIGGER] = 0;
        }

        dsi[DSI_WR_DATA] = MIPI_DSI_DCS_LONG_WRITE | (5 << 8);
        dsi[DSI_WR_DATA] = 0xA55A5AE2;
        dsi[DSI_WR_DATA] = 0xA5;
        dsi[DSI_TRIGGER] = 0;

        dsi[DSI_VIDEO_MODE_CONTROL] = false;
        svcSleepThread(20000000);
    }
    void SetHandheldLineRate(uint32_t maxRate) {
        g_handheldLineRate = maxRate;
    }

    void SetHandheldLineBreakPoint(uint32_t rate) {
        g_handheldLineBreakPoint = rate;
    }

    static const HandheldLine *_getFastLine() {
        return g_config.isAula ? &g_handheldLineAula : &g_handheldLineShort;
    }

    static uint32_t _getNoPatchMaxRate() {
        return g_config.isAula ? HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA : HANDHELD_LINE_NO_PATCH_MAX_HZ;
    }

    static bool _isHandheldLine(const NvdcMode2 *mode, const HandheldLine *line) {
        return mode->hActive == 720 && mode->vActive == 1280 && mode->hSyncWidth == line->hSyncWidth &&
               mode->hFrontPorch == line->hFrontPorch && mode->hBackPorch == line->hBackPorch;
    }

    static void _detectPanel() {
        if (g_panelKnown || g_config.isAula)
            return;

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp0"))
            return;

        struct {
            uint8_t vendor;
            uint8_t model;
            uint8_t board;
        } id = { 0 };

        if (nvIoctl(fd, NVDISP_PANEL_GET_VENDOR_ID, &id) == 0 && id.vendor) {
            g_panelKnown = true;
            if (id.vendor == PANEL_VENDOR_JDI)
                g_shortLineUnavailable = true;

            file::utils::LogLine("[display] Panel ID: %02X %02X %02X, short line %s", id.vendor, id.model, id.board,
                                 g_shortLineUnavailable ? "disabled" : "allowed");
        }
        nvClose(fd);
    }

    static void _updateHandheldLine() {
        if (g_config.isRetroSUPER || (g_handheldLineKnown && !g_handheldLineFast))
            return;

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp0"))
            return;

        NvdcMode2 mode = { 0 };
        if (nvIoctl(fd, NVDISP_GET_MODE2, &mode) == 0 && mode.hActive == 720) {
            g_handheldLineFast = _isHandheldLine(&mode, _getFastLine());
            g_handheldHTotal = g_handheldLineFast ? _getFastLine()->hTotal : g_handheldLineStock.hTotal;
            g_handheldLineKnown = true;
        }
        nvClose(fd);
    }

    static bool _isDsiPowered() {
        uint32_t enb = *(volatile uint32_t *)(g_config.clkVirtAddr + CLK_OUT_ENB_H);
        uint32_t rst = *(volatile uint32_t *)(g_config.clkVirtAddr + CLK_RST_DEVICES_H);
        return (enb & CLK_H_DSI) && !(rst & CLK_H_DSI);
    }

    static void _writeHandheldPLLD(uint32_t refreshRate) {
        PLLD_BASE base = { 0 };
        PLLD_MISC misc = { 0 };
        memcpy(&base, (void *)(g_config.clkVirtAddr + 0xD0), 4);
        memcpy(&misc, (void *)(g_config.clkVirtAddr + 0xDC), 4);

        uint32_t clockRate = (refreshRate * g_handheldHTotal) / g_handheldLineStock.hTotal;

        uint8_t base_refreshRate = clockRate - (clockRate % 5);
        base.PLLD_DIVN = (4 * base_refreshRate) / 10;
        base.PLLD_DIVM = 1;

        uint64_t expected_pixel_clock = (DSI_CLOCK_HZ * refreshRate * g_handheldHTotal) / (60 * g_handheldLineStock.hTotal);

        // Nearest divider, like HOS does it. This keeps SDM small.
        if (g_config.isAula && g_handheldLineFast)
            base.PLLD_DIVN = ((8 * base.PLLD_DIVM * expected_pixel_clock) / 9375) / 8192;

        // 32 is what PLLD is set to while docked, it's used to detect that. SDM makes up for the difference.
        if (base.PLLD_DIVN == 32)
            base.PLLD_DIVN = 33;

        misc.PLLD_SDM_DIN = ((8 * base.PLLD_DIVM * expected_pixel_clock) / 9375) - (4096 * ((2 * base.PLLD_DIVN) + 1));

        memcpy((void *)(g_config.clkVirtAddr + 0xD0), &base, 4);
        memcpy((void *)(g_config.clkVirtAddr + 0xDC), &misc, 4);
    }

    static uint32_t _getHandheldRateFromClock(uint32_t pixelClock) {
        if (g_handheldHTotal == g_handheldLineStock.hTotal)
            return pixelClock / (DSI_CLOCK_HZ / 60);

        uint64_t divider = (DSI_CLOCK_HZ / 60) * g_handheldHTotal / g_handheldLineStock.hTotal;
        return (pixelClock + divider / 2) / divider;
    }

    static bool _waitForBacklight(LblBacklightSwitchStatus expected) {
        for (int i = 0; i < 25; i++) {
            LblBacklightSwitchStatus status;
            if (R_SUCCEEDED(lblGetBacklightSwitchStatus(&status)) && status == expected)
                return true;
            svcSleepThread(20000000);
        }
        return false;
    }

    static void _oledBacklightOn() {
        if (R_FAILED(lblSwitchBacklightOn(0)) || !_waitForBacklight(LblBacklightSwitchStatus_Enabled))
            file::utils::LogLine("[display] Failed to turn the backlight on");
        lblExit();
    }

    // The OLED brightness is set in the panel, so it's lost once the panel is turned off and on.
    // Do the same as sleep mode: switch it off before, HOS sends the brightness again once it's switched on.
    static bool _oledBacklightOff() {
        if (R_FAILED(lblInitialize()))
            return false;

        // Don't turn on later what something else has turned off
        LblBacklightSwitchStatus status;
        if (R_FAILED(lblGetBacklightSwitchStatus(&status)) || status != LblBacklightSwitchStatus_Enabled) {
            lblExit();
            return false;
        }

        if (R_FAILED(lblSwitchBacklightOff(0)) || !_waitForBacklight(LblBacklightSwitchStatus_Disabled)) {
            _oledBacklightOn();
            return false;
        }
        return true;
    }

    // HOS sets PLLD from the mode, also after sleep mode. Near 80 Hz it would use the divider that means docked.
    static uint32_t _getAulaPixelClock(const HandheldLine *line, uint32_t refreshRate) {
        if (refreshRate >= 79 && refreshRate <= 81)
            refreshRate = 78;
        return line->hTotal * HANDHELD_V_TOTAL * refreshRate / 1000;
    }

    static bool _applyHandheldLine(uint32_t fd, NvdcMode2 *mode, const HandheldLine *line, uint32_t refreshRate) {
        // The Aula panel needs the video to start at the refresh rate it was set up for.
        if (g_config.isAula)
            mode->pclkKHz = _getAulaPixelClock(line, refreshRate);

        mode->hSyncWidth = line->hSyncWidth;
        mode->hFrontPorch = line->hFrontPorch;
        mode->hBackPorch = line->hBackPorch;

        // This turns the panel off and on.
        if (nvIoctl(fd, NVDISP_SET_MODE2, mode) != 0)
            return false;

        NvdcMode2 current = { 0 };
        return nvIoctl(fd, NVDISP_GET_MODE2, &current) == 0 && _isHandheldLine(&current, line);
    }

    static bool _setHandheldLine(bool useShort, uint32_t refreshRate, bool keepBacklight = false) {
        const HandheldLine *line = useShort ? _getFastLine() : &g_handheldLineStock;
        const HandheldLine *previous = useShort ? &g_handheldLineStock : _getFastLine();

        if (!g_config.dsiVirtAddr)
            return false;

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp0"))
            return false;

        NvdcMode2 mode = { 0 };
        if (nvIoctl(fd, NVDISP_GET_MODE2, &mode) != 0 || !_isHandheldLine(&mode, previous) || !_isDsiPowered()) {
            nvClose(fd);
            return false;
        }

        // Tried again the next time
        bool switchBacklight = g_config.isAula && !keepBacklight;
        if (switchBacklight && !_oledBacklightOff()) {
            nvClose(fd);
            return false;
        }

        g_handheldLineFast = false;
        g_handheldHTotal = g_handheldLineStock.hTotal;
        _writeHandheldPLLD(60);

        volatile uint32_t *dsi = (volatile uint32_t *)g_config.dsiVirtAddr;
        if (useShort)
            dsi[DSI_INIT_SEQ_DATA_3] = 0;

        bool res = _applyHandheldLine(fd, &mode, line, useShort ? refreshRate : 60);

        if (useShort) {
            uint32_t report = (res && _isDsiPowered()) ? dsi[DSI_INIT_SEQ_DATA_3] : 0;
            if (report != SHORT_LINE_RESULT_OK) {
                file::utils::LogLine("[display] Short line not available (set: %d, report: %u), staying at %d Hz max", res, report,
                                     _getNoPatchMaxRate());
                g_shortLineUnavailable = true;
                res = false;
                if (!_applyHandheldLine(fd, &mode, &g_handheldLineStock, 60))
                    file::utils::LogLine("[display] Failed to restore the stock line");
            }
        }
        nvClose(fd);

        if (switchBacklight)
            _oledBacklightOn();

        g_handheldLineKnown = false;
        _updateHandheldLine();
        return res;
    }

    static void _checkShortLineReport() {
        if (g_shortLineUnavailable || !g_config.dsiVirtAddr || !_isDsiPowered())
            return;

        uint32_t err = ((volatile uint32_t *)g_config.dsiVirtAddr)[DSI_INIT_SEQ_DATA_3];
        if (err > SHORT_LINE_RESULT_OK) {
            file::utils::LogLine("[display] Short line failed (err: %u), staying at %d Hz max", err, _getNoPatchMaxRate());
            g_shortLineUnavailable = true;
        }
    }

    uint32_t GetHandheldMaxRate() {
        return g_shortLineUnavailable ? _getNoPatchMaxRate() : HANDHELD_LINE_SHORT_MAX_HZ;
    }

    // Lowest rate for VRR. The Aula panel flickers and changes colors when it's too slow for its high refresh rate timings.
    uint32_t GetHandheldMinRate(uint32_t maxRate) {
        if (!g_config.isAula)
            return 40;
        return maxRate > HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA ? HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA + 1 : 45;
    }

    static uint32_t _prepareHandheldLine(uint32_t refreshRate) {
        _detectPanel();
        _updateHandheldLine();

        bool isShort = g_handheldLineFast;
        if (isShort)
            _checkShortLineReport();

        // The Aula panel is out of spec above 64 Hz without the new timings, so it's not adjustable there.
        uint32_t breakPoint = g_config.isAula ? HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA : g_handheldLineBreakPoint;
        uint32_t lineRate = g_handheldLineRate ? g_handheldLineRate : refreshRate;
        bool wantShort = !g_shortLineUnavailable && lineRate > breakPoint;

        if (g_handheldLineKnown && isShort != wantShort) {
            _setHandheldLine(wantShort, lineRate);
            isShort = g_handheldLineFast;
        }

        if ((!isShort || g_shortLineUnavailable) && refreshRate > _getNoPatchMaxRate())
            return _getNoPatchMaxRate();

        // Never go below what the panel can do with these timings, e.g. when VRR goes back to 60 Hz.
        if (g_config.isAula && isShort && refreshRate <= HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA)
            return std::max<uint32_t>(lineRate, HANDHELD_LINE_NO_PATCH_MAX_HZ_AULA + 1);

        return refreshRate;
    }

    void SetDockedState(bool isDocked) {
        g_config.isDocked = isDocked;
    }

    bool Initialize(const DisplayRefreshConfig *config) {
        if (!config)
            return false;

        g_config = *config;
        g_initialized = true;
        _detectPanel();
        return true;
    }

    void CorrectOledGamma(uint32_t refresh_rate) {
        static uint32_t last_refresh_rate = 60;
        static int counter = 0;

        if (g_config.isDocked || refresh_rate < 45 || refresh_rate > 60) {
            last_refresh_rate = 60;
            return;
        }

        if (counter != 9) {
            counter++;
            return;
        }
        counter = 0;

        uint32_t offsets[] = { 0x1A, 0x24, 0x25 };
        uint32_t values[] = { 2, 0, 0x83 };

        if (refresh_rate == 60) {
            if (last_refresh_rate == 60)
                return;
        } else if (refresh_rate == 45) {
            if (last_refresh_rate == 45)
                return;
            uint32_t vals[] = { 4, 1, 0 };
            memcpy(values, vals, sizeof(vals));
        } else if (refresh_rate == 50) {
            if (last_refresh_rate == 50)
                return;
            uint32_t vals[] = { 3, 1, 0 };
            memcpy(values, vals, sizeof(vals));
        } else if (refresh_rate == 55) {
            if (last_refresh_rate == 55)
                return;
            uint32_t vals[] = { 3, 1, 0 };
            memcpy(values, vals, sizeof(vals));
        } else {
            return;
        }

        for (int i = 0; i < 5; i++) {
            _changeOledElvssSettings(offsets, values, 3, 0);
        }
        last_refresh_rate = refresh_rate;
    }

    void SetAllowedDockedRatesIPC(uint32_t refreshRates, bool is720p) {
        // Function kept for API compatibility but does nothing
        (void)refreshRates;
        (void)is720p;
    }

    uint8_t GetDockedHighestAllowed(void) {
        return (g_dockedHighestRefreshRate > 60) ? g_dockedHighestRefreshRate : 60;
    }

    static void _getDockedHighestRefreshRate(uint32_t fd_in) {
        uint8_t highestRefreshRate = 60;
        uint32_t fd = fd_in;

        if (!fd)
            nvOpen(&fd, "/dev/nvdisp-disp1");
        NvdcModeDB2 db2 = { 0 };
        int rc = nvIoctl(fd, NVDISP_GET_MODE_DB2, &db2);

        if (rc == 0) {
            for (size_t i = 0; i < db2.num_modes; i++) {
                if (db2.modes[i].hActive < 1920 || db2.modes[i].vActive < 1080)
                    continue;

                uint32_t v_total = db2.modes[i].vActive + db2.modes[i].vSyncWidth + db2.modes[i].vFrontPorch + db2.modes[i].vBackPorch;
                uint32_t h_total = db2.modes[i].hActive + db2.modes[i].hSyncWidth + db2.modes[i].hFrontPorch + db2.modes[i].hBackPorch;
                double refreshRate = round((double)(db2.modes[i].pclkKHz * 1000) / (double)(v_total * h_total));

                if (highestRefreshRate < (uint8_t)refreshRate)
                    highestRefreshRate = (uint8_t)refreshRate;
            }
        } else {
            g_dockedHighestRefreshRate = 60;
        }

        const size_t numRates = sizeof(g_dockedRefreshRates) / sizeof(g_dockedRefreshRates[0]);
        if (highestRefreshRate > g_dockedRefreshRates[numRates - 1])
            highestRefreshRate = g_dockedRefreshRates[numRates - 1];

        NvdcMode2 display_b = { 0 };
        rc = nvIoctl(fd, NVDISP_GET_MODE2, &display_b);

        struct dpaux_read_0x100 {
            uint32_t cmd;
            uint32_t addr;
            uint32_t size;
            struct {
                unsigned char link_rate;
                unsigned int lane_count : 5;
                unsigned int unk1 : 2;
                unsigned int isFramingEnhanced : 1;
                unsigned char downspread;
                unsigned char training_pattern;
                unsigned char lane_pattern[4];
                unsigned char unk2[8];
            } set;
        } dpaux = { 6, 0x100, 0x10 };

        rc = nvIoctl(fd, NVDISP_GET_PANEL_DATA, &dpaux);
        if (rc == 0) {
            g_dockedLinkRate = dpaux.set.link_rate;
            // if (display_b.hActive == 1920 && display_b.vActive == 1080 && highestRefreshRate > 75 && dpaux.set.link_rate < 20 && )
            //     highestRefreshRate = 75;
        }

        if (!fd_in)
            nvClose(fd);
        g_dockedHighestRefreshRate = highestRefreshRate;
    }

    static bool _setPLLDHandheldRefreshRate(uint32_t new_refreshRate) {
        // The screen can still be off when everything else is awake.
        if (!g_config.clkVirtAddr || !_isDsiPowered())
            return false;

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp0")) {
            return false;
        }

        struct dpaux_read {
            uint32_t cmd;
            uint32_t addr;
            uint32_t size;
            struct {
                unsigned int rev_minor : 4;
                unsigned int rev_major : 4;
                unsigned char link_rate;
                unsigned int lane_count : 5;
                unsigned int unk1 : 2;
                unsigned int isFramingEnhanced : 1;
                unsigned char unk2[13];
            } DPCD;
        } dpaux = { 6, 0, 0x10 };

        int rc = nvIoctl(fd, NVDISP_GET_PANEL_DATA, &dpaux);
        nvClose(fd);
        if (rc != 0x75c)
            return false;

        PLLD_BASE base = { 0 };
        PLLD_MISC misc = { 0 };
        memcpy(&base, (void *)(g_config.clkVirtAddr + 0xD0), 4);
        memcpy(&misc, (void *)(g_config.clkVirtAddr + 0xDC), 4);

        uint32_t value = ((base.PLLD_DIVN / base.PLLD_DIVM) * 10) / 4;
        if (value == 0 || value == 80)
            return false;

        uint32_t maxRefreshRate = GetHandheldMaxRate();
        if (new_refreshRate > maxRefreshRate) {
            new_refreshRate = maxRefreshRate;
        } else if (new_refreshRate < g_handheldModeRefreshRate.min) {
            bool skip = false;
            for (size_t i = 2; i <= 4; i++) {
                if (new_refreshRate * i == 60) {
                    skip = true;
                    new_refreshRate = 60;
                    break;
                }
            }
            if (!skip) {
                for (size_t i = 2; i <= 4; i++) {
                    if (((new_refreshRate * i) >= g_handheldModeRefreshRate.min) && ((new_refreshRate * i) <= g_handheldModeRefreshRate.max)) {
                        skip = true;
                        new_refreshRate *= i;
                        break;
                    }
                }
            }
            if (!skip)
                new_refreshRate = 60;
        }

        new_refreshRate = _prepareHandheldLine(new_refreshRate);

        memcpy(&base, (void *)(g_config.clkVirtAddr + 0xD0), 4);
        memcpy(&misc, (void *)(g_config.clkVirtAddr + 0xDC), 4);

        uint32_t pixelClock = (9375 * ((4096 * ((2 * base.PLLD_DIVN) + 1)) + misc.PLLD_SDM_DIN)) / (8 * base.PLLD_DIVM);
        uint16_t refreshRateNow = _getHandheldRateFromClock(pixelClock);

        if (refreshRateNow == new_refreshRate) {
            return true;
        }

        // The Aula panel gets there in small steps.
        while (g_config.isAula && g_handheldLineFast && abs((int)new_refreshRate - refreshRateNow) > AULA_RATE_STEP) {
            refreshRateNow += new_refreshRate > refreshRateNow ? AULA_RATE_STEP : -AULA_RATE_STEP;
            _writeHandheldPLLD(refreshRateNow);
            svcSleepThread(20000000);
        }

        _writeHandheldPLLD(new_refreshRate);
        return true;
    }

    static bool _setNvDispDockedRefreshRate(uint32_t new_refreshRate) {
        if (g_config.isLite || !g_canChangeRefreshRateDocked)
            return false;

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp1")) {
            return false;
        }

        NvdcMode2 display_b = { 0 };
        int rc = nvIoctl(fd, NVDISP_GET_MODE2, &display_b);
        if (rc != 0) {
            nvClose(fd);
            return false;
        }

        if (!display_b.pclkKHz) {
            nvClose(fd);
            return false;
        }

        if (!((display_b.vActive == 480 && display_b.hActive == 720) || (display_b.vActive == 720 && display_b.hActive == 1280) ||
              (display_b.vActive == 1080 && display_b.hActive == 1920))) {
            nvClose(fd);
            return false;
        }

        if (display_b.vActive != g_lastVActiveSet) {
            g_lastVActiveSet = display_b.vActive;
        }

        uint32_t h_total = display_b.hActive + display_b.hFrontPorch + display_b.hSyncWidth + display_b.hBackPorch;
        uint32_t v_total = display_b.vActive + display_b.vFrontPorch + display_b.vSyncWidth + display_b.vBackPorch;
        uint32_t refreshRateNow = ((display_b.pclkKHz) * 1000 + 999) / (h_total * v_total);

        int8_t itr = -1;
        const size_t numRates = sizeof(g_dockedRefreshRates) / sizeof(g_dockedRefreshRates[0]);

        // Find closest matching refresh rate
        if ((new_refreshRate <= 60) && ((60 % new_refreshRate) == 0)) {
            itr = _getDockedRefreshRateIterator(60);
        }

        if (itr == -1) {
            for (size_t i = 0; i < numRates; i++) {
                uint8_t val = g_dockedRefreshRates[i];
                if ((val % new_refreshRate) == 0) {
                    itr = i;
                    break;
                }
            }
        }

        if (itr == -1) {
            if (!g_config.matchLowestDocked) {
                itr = _getDockedRefreshRateIterator(60);
            } else {
                for (size_t i = 0; i < numRates; i++) {
                    if (new_refreshRate < g_dockedRefreshRates[i]) {
                        itr = i;
                        break;
                    }
                }
            }
        }

        if (itr == -1)
            itr = _getDockedRefreshRateIterator(60);

        // Clamp to highest allowed refresh rate
        if (g_dockedRefreshRates[itr] > g_dockedHighestRefreshRate) {
            for (int8_t i = itr; i >= 0; i--) {
                if (g_dockedRefreshRates[i] <= g_dockedHighestRefreshRate) {
                    itr = i;
                    break;
                }
            }
        }

        if (refreshRateNow == g_dockedRefreshRates[itr]) {
            nvClose(fd);
            return true;
        }

        if (itr >= 0 && itr < (int8_t)numRates) {
            if (display_b.vActive == 720) {
                uint32_t clock = ((h_total * v_total) * g_dockedRefreshRates[itr]) / 1000;
                display_b.pclkKHz = clock;
            } else {
                display_b.hFrontPorch = g_dockedTimings1080p[itr].hFrontPorch;
                display_b.hSyncWidth = g_dockedTimings1080p[itr].hSyncWidth;
                display_b.hBackPorch = g_dockedTimings1080p[itr].hBackPorch;
                display_b.vFrontPorch = g_dockedTimings1080p[itr].vFrontPorch;
                display_b.vSyncWidth = g_dockedTimings1080p[itr].vSyncWidth;
                display_b.vBackPorch = g_dockedTimings1080p[itr].vBackPorch;
                display_b.pclkKHz = g_dockedTimings1080p[itr].pixelClock_kHz;
                display_b.vmode = (g_dockedRefreshRates[itr] >= 100 ? 0x400000 : 0x200000);
                display_b.unk1 = (g_dockedRefreshRates[itr] >= 100 ? 0x80 : 0);
                display_b.sync = 3;
                display_b.bitsPerPixel = 24;
            }

            rc = nvIoctl(fd, NVDISP_VALIDATE_MODE2, &display_b);
            if (rc == 0) {
                rc = nvIoctl(fd, NVDISP_SET_MODE2, &display_b);
            }
        }

        nvClose(fd);
        return true;
    }

    static bool _setNvDispHandheldRefreshRate(uint32_t new_refreshRate) {
        if (!g_config.isRetroSUPER)
            return false;

        if (!g_config.displaySync) {
            g_wasRetroSuperTurnedOff = false;
        } else if (g_wasRetroSuperTurnedOff) {
            svcSleepThread(2000000000);
            g_wasRetroSuperTurnedOff = false;
        }

        svcSleepThread(1000000000);

        uint32_t fd = 0;
        if (nvOpen(&fd, "/dev/nvdisp-disp0")) {
            return false;
        }

        NvdcMode2 display_b = { 0 };
        int rc = nvIoctl(fd, NVDISP_GET_MODE2, &display_b);
        if (rc != 0) {
            nvClose(fd);
            return false;
        }

        if (!display_b.pclkKHz) {
            nvClose(fd);
            return false;
        }

        if ((display_b.vActive == 1280 && display_b.hActive == 720) == false) {
            nvClose(fd);
            return false;
        }

        uint32_t h_total = display_b.hActive + display_b.hFrontPorch + display_b.hSyncWidth + display_b.hBackPorch;
        uint32_t v_total = display_b.vActive + display_b.vFrontPorch + display_b.vSyncWidth + display_b.vBackPorch;
        uint32_t refreshRateNow = ((display_b.pclkKHz) * 1000 + 999) / (h_total * v_total);

        if (new_refreshRate > g_handheldModeRefreshRate.max) {
            new_refreshRate = g_handheldModeRefreshRate.max;
        } else if (new_refreshRate < g_handheldModeRefreshRate.min) {
            bool skip = false;
            for (size_t i = 2; i <= 4; i++) {
                if (new_refreshRate * i == 60) {
                    skip = true;
                    new_refreshRate = 60;
                    break;
                }
            }
            if (!skip) {
                for (size_t i = 2; i <= (sizeof(g_handheldTimingsRETRO) / sizeof(g_handheldTimingsRETRO[0])); i++) {
                    if (((new_refreshRate * i) >= g_handheldModeRefreshRate.min) && ((new_refreshRate * i) <= g_handheldModeRefreshRate.max)) {
                        skip = true;
                        new_refreshRate *= i;
                        break;
                    }
                }
            }
            if (!skip)
                new_refreshRate = 60;
        }

        if (new_refreshRate == refreshRateNow) {
            nvClose(fd);
            return true;
        }

        uint32_t itr = (new_refreshRate - 40) / 5;
        display_b.hFrontPorch = g_handheldTimingsRETRO[itr].hFrontPorch;
        display_b.hSyncWidth = g_handheldTimingsRETRO[itr].hSyncWidth;
        display_b.hBackPorch = g_handheldTimingsRETRO[itr].hBackPorch;
        display_b.vFrontPorch = g_handheldTimingsRETRO[itr].vFrontPorch;
        display_b.vSyncWidth = g_handheldTimingsRETRO[itr].vSyncWidth;
        display_b.vBackPorch = g_handheldTimingsRETRO[itr].vBackPorch;
        display_b.pclkKHz = g_handheldTimingsRETRO[itr].pixelClock_kHz;

        rc = nvIoctl(fd, NVDISP_VALIDATE_MODE2, &display_b);
        if (rc == 0) {
            for (size_t i = 0; i < 5; i++) {
                nvIoctl(fd, NVDISP_SET_MODE2, &display_b);
            }
        }

        nvClose(fd);
        return true;
    }

    bool IsPanelReady() {
        return g_initialized && !g_suspended && g_config.clkVirtAddr && _isDsiPowered();
    }

    void Suspend() {
        std::scoped_lock lock{ g_mutex };
        if (!g_initialized || g_suspended)
            return;

        g_suspended = true;
        if (g_config.isRetroSUPER || !g_config.clkVirtAddr || !_isDsiPowered())
            return;

        g_handheldLineKnown = false;
        _updateHandheldLine();
        // HOS handles the backlight here
        if (g_handheldLineFast && !_setHandheldLine(false, 60, true))
            file::utils::LogLine("[display] Failed to restore the stock line before sleep");
    }

    void Resume() {
        std::scoped_lock lock{ g_mutex };
        g_suspended = false;
        g_handheldLineKnown = false;
    }

    bool SetRate(uint32_t new_refreshRate) {
        std::scoped_lock lock{ g_mutex };
        if (!new_refreshRate || !g_initialized || g_suspended)
            return false;

        uint32_t fd = 0;

        if (g_config.isRetroSUPER && !g_config.isDocked) {
            return _setNvDispHandheldRefreshRate(new_refreshRate);
        }

        else if ((!g_config.isRetroSUPER && g_config.isLite) || R_FAILED(nvOpen(&fd, "/dev/nvdisp-disp1"))) {
            if (_setPLLDHandheldRefreshRate(new_refreshRate) == false)
                return false;
        } else {
            struct dpaux_read {
                uint32_t cmd;
                uint32_t addr;
                uint32_t size;
                struct {
                    unsigned int rev_minor : 4;
                    unsigned int rev_major : 4;
                    unsigned char link_rate;
                    unsigned int lane_count : 5;
                    unsigned int unk1 : 2;
                    unsigned int isFramingEnhanced : 1;
                    unsigned char unk2[13];
                } DPCD;
            } dpaux = { 6, 0, 0x10 };

            int rc = nvIoctl(fd, NVDISP_GET_PANEL_DATA, &dpaux);
            nvClose(fd);

            if (rc != 0) {
                if (!g_config.isRetroSUPER) {
                    return _setPLLDHandheldRefreshRate(new_refreshRate);
                } else {
                    return _setNvDispHandheldRefreshRate(new_refreshRate);
                }
            } else {
                if (g_config.isDocked)
                    return _setNvDispDockedRefreshRate(new_refreshRate);
                else
                    return true;
            }
        }
        return false;
    }

    bool GetRate(uint32_t *out_refreshRate, bool internal) {
        if (!out_refreshRate || !g_initialized || !g_config.clkVirtAddr)
            return false;
        static uint32_t value = 60;

        std::scoped_lock lock{ g_mutex };
        if (g_suspended) {
            *out_refreshRate = value;
            return true;
        }

        if (g_config.isRetroSUPER && !g_config.isDocked) {
            uint32_t fd = 0;
            PLLD_BASE temp = { 0 };
            PLLD_MISC misc = { 0 };
            memcpy(&temp, (void *)(g_config.clkVirtAddr + 0xD0), 4);
            memcpy(&misc, (void *)(g_config.clkVirtAddr + 0xDC), 4);

            value = ((temp.PLLD_DIVN / temp.PLLD_DIVM) * 10) / 4;

            if (value != 0 && value != 80) {
                if (!nvOpen(&fd, "/dev/nvdisp-disp0")) {
                    NvdcMode2 display_b = { 0 };
                    if (nvIoctl(fd, NVDISP_GET_MODE2, &display_b) == 0) {
                        uint64_t h_total = display_b.hActive + display_b.hFrontPorch + display_b.hSyncWidth + display_b.hBackPorch;
                        uint64_t v_total = display_b.vActive + display_b.vFrontPorch + display_b.vSyncWidth + display_b.vBackPorch;
                        uint64_t pixelClock = display_b.pclkKHz * 1000 + 999;
                        value = (u32)(pixelClock / (h_total * v_total));
                    }
                    nvClose(fd);
                } else {
                    return false;
                }
            } else {
                g_wasRetroSuperTurnedOff = true;
            }
        } else if ((!g_config.isPossiblySpoofedRetro) || (g_config.isPossiblySpoofedRetro && !g_config.isRetroSUPER)) {
            PLLD_BASE temp = { 0 };
            PLLD_MISC misc = { 0 };
            memcpy(&temp, (void *)(g_config.clkVirtAddr + 0xD0), 4);
            memcpy(&misc, (void *)(g_config.clkVirtAddr + 0xDC), 4);

            value = ((temp.PLLD_DIVN / temp.PLLD_DIVM) * 10) / 4;

            if (value == 0 || value == 80) {
                // Docked mode
                if (g_config.isLite)
                    return false;

                g_config.isDocked = true;
                g_handheldLineKnown = false;

                if (!g_canChangeRefreshRateDocked) {
                    uint32_t fd = 0;
                    if (!nvOpen(&fd, "/dev/nvdisp-disp1")) {
                        struct dpaux_read_0x100 {
                            uint32_t cmd;
                            uint32_t addr;
                            uint32_t size;
                            struct {
                                unsigned char link_rate;
                                unsigned int lane_count : 5;
                                unsigned int unk1 : 2;
                                unsigned int isFramingEnhanced : 1;
                                unsigned char downspread;
                                unsigned char training_pattern;
                                unsigned char lane_pattern[4];
                                unsigned char unk2[8];
                            } set;
                        } dpaux = { 6, 0x100, 0x10 };

                        int rc = nvIoctl(fd, NVDISP_GET_PANEL_DATA, &dpaux);
                        nvClose(fd);

                        if (rc == 0) {
                            _getDockedHighestRefreshRate(0);
                            g_canChangeRefreshRateDocked = true;
                        } else {
                            svcSleepThread(1000000000);
                            return false;
                        }
                    } else {
                        return false;
                    }
                }
                if (internal) {
                    *out_refreshRate = value;
                    return true;
                }
                uint32_t fd = 0;
                if (!nvOpen(&fd, "/dev/nvdisp-disp1")) {
                    NvdcMode2 display_b = { 0 };
                    if (nvIoctl(fd, NVDISP_GET_MODE2, &display_b) == 0) {
                        if (!display_b.pclkKHz) {
                            nvClose(fd);
                            return false;
                        }

                        if (g_lastVActive != display_b.vActive) {
                            g_lastVActive = display_b.vActive;
                            _getDockedHighestRefreshRate(fd);
                        }

                        uint64_t h_total = display_b.hActive + display_b.hFrontPorch + display_b.hSyncWidth + display_b.hBackPorch;
                        uint64_t v_total = display_b.vActive + display_b.vFrontPorch + display_b.vSyncWidth + display_b.vBackPorch;
                        uint64_t pixelClock = display_b.pclkKHz * 1000 + 999;
                        value = (u32)(pixelClock / (h_total * v_total));
                    } else {
                        value = 60;
                    }
                    nvClose(fd);
                } else {
                    value = 60;
                }
            } else if (!g_config.isRetroSUPER) {
                // Handheld mode
                g_config.isDocked = false;
                g_canChangeRefreshRateDocked = false;

                uint32_t pixelClock = (9375ULL * ((4096 * ((2 * temp.PLLD_DIVN) + 1)) + misc.PLLD_SDM_DIN)) / (8 * temp.PLLD_DIVM);
                _updateHandheldLine();
                value = _getHandheldRateFromClock(pixelClock);
            } else {
                return false;
            }
        }

        *out_refreshRate = value;
        return true;
    }

    void Shutdown(void) {
        g_initialized = false;
        memset(&g_config, 0, sizeof(g_config));
    }
}  // namespace display