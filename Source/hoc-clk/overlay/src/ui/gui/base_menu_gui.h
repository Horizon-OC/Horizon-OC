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

#pragma once

#include "../../ipc.h"
#include "base_gui.h"

class BaseMenuGui : public BaseGui {
    protected:
        virtual std::string getJumpToItemName();
    public:
    // u8 dockedHighestAllowedRefreshRate = 60;
    HocClkContext *context;
    std::uint64_t lastContextUpdate;
    HocClkConfigValueList configList;
    bool g_hardwareModelCached = false;
    bool g_isMariko = false;
    bool g_isAula = false;
    bool g_isHoag = false;
    SetSysProductModel HWmodel = SetSysProductModel_Invalid;

    bool IsAula() {
        if (!g_hardwareModelCached) {
            setsysGetProductModel(&HWmodel);
            g_hardwareModelCached = true;
        }
        g_isAula = (HWmodel == SetSysProductModel_Aula);
        return g_isAula;
    }
    bool IsHoag() {
        if (!g_hardwareModelCached) {
            setsysGetProductModel(&HWmodel);
            g_hardwareModelCached = true;
        }
        g_isHoag = (HWmodel == SetSysProductModel_Hoag);
        return g_isHoag;
    }
    bool IsMariko() {
        if (!g_hardwareModelCached) {
            setsysGetProductModel(&HWmodel);
            g_hardwareModelCached = true;
        }
        g_isMariko = (HWmodel == SetSysProductModel_Iowa || HWmodel == SetSysProductModel_Hoag || HWmodel == SetSysProductModel_Calcio ||
                      HWmodel == SetSysProductModel_Aula);

        return g_isMariko;
    }

    bool IsErista() {
        return !IsMariko();
    }
    // Limits a handheld refresh rate to what the display can do.
    u32 limitHandheldRate(u32 rate) const {
        const u32 displayMax = this->context ? this->context->maxHandheldDisplayRate : 0;
        return (displayMax && displayMax < rate) ? displayMax : rate;
    }

    BaseMenuGui();
    ~BaseMenuGui();
    void preDraw(tsl::gfx::Renderer *renderer) override;
    tsl::elm::List *listElement;
    tsl::elm::Element *baseUI() override;
    void refresh() override;
    virtual void listUI() = 0;
    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState &touchPos, HidAnalogStickState leftJoyStick,
                      HidAnalogStickState rightJoyStick) override;
    u16 headerHeight() const override {
        return HOC_BOX_BOTTOM + 9;
    }

    private:
    char displayStrings[48][32];                         // Pre-formatted display strings
    tsl::Color tempColors[HocClkThermalSensor_EnumMax];  // Pre-computed temperature colors
};
