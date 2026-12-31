/*
 * Copyright (c) Souldbminer, Lightos and Horizon OC Contributors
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
 */

#include "nvsrv.hpp"

namespace ams::ldr::hoc::nvsrv {

    namespace {

        constinit hook::HookContext g_hooks;

        u32 *g_text_start         = nullptr;
        u32 *g_text_end           = nullptr;
        uintptr_t g_module_end    = 0;

        struct {
            u32 *site          = nullptr; /* Send call of the panel init loop.  */
            u32 *write         = nullptr;
            u32 *read          = nullptr;
            u32 *sleep         = nullptr;
            uintptr_t display  = 0;       /* Pointer to the display state (GOT). */
        } panelCache;

        struct {
            u32 hsync_offset   = 0;       /* In the display state. */
        } modeCache;

        struct {
            u32 *site          = nullptr;
            u32 *end           = nullptr;
            u32 *dtor          = nullptr;
            u32 *dtor_end      = nullptr;
        } deadCache;

        /* Loads the display state's hsync width, then jumps to the payload. */
        constexpr u32 PanelStubWords = 4;

        constexpr u32 PanelTimingCount = 22;

        /* Read by hoc-clk. */
        enum PanelResult : u32 {
            PanelResult_Ok            = 1,
            PanelResult_ReadFailed    = 2,
            PanelResult_UnknownTiming = 3,
            PanelResult_WriteFailed   = 4,
        };

        /* Hsync width of the lines that need a reconfigured panel. Only used by hoc-clk. */
        constexpr u32 ShortLineHsync = 8;
        constexpr u32 AulaLineHsync  = 68; /* The line is as long as the stock one. */

        /* Flags of a step, together with the size of its data. */
        constexpr u8 AulaStepSize    = 0x1F;
        constexpr u8 AulaStepVerify  = 0x20;  /* Write, then read back.                        */
        constexpr u8 AulaStepGates   = 0x40;  /* Same, but only changes bit 1 of the register. */
        constexpr u8 AulaStepRaw     = 0x80;  /* Write without setting the register offset.    */
        constexpr u8 AulaStepCheck   = AulaStepVerify | AulaStepRaw; /* Only read. */

        constexpr u8 AulaCmdUpdate   = 0xF7;

        /* AMS699VC01 sequence for up to 90 Hz, same as in hekate. Command, offset, flags | size, data. */
        struct AulaSequence {
            u8 unlock[10];
            u8 lock[22];
            u8 reconfigure[126];
        };

        constexpr AulaSequence AulaSteps = {
            .unlock = {
                0xE2, 0x00, AulaStepRaw | 6, 0x5A, 0x5A, 0x5A, 0x5A, 0xA5, 0xA5,
                0,
            },
            .lock = {
                0xB0, 0x00, AulaStepRaw | 2, 0x00, 0x00,
                0xE2, 0x00, AulaStepRaw | 6, 0x5A, 0x5A, 0x5A, 0x5A, 0xA5, 0xA5,
                0xE2, 0x00, AulaStepRaw | 4, 0x5A, 0x5A, 0xA5, 0xA5,
                0,
            },
            .reconfigure = {
                0xE2, 0x00, AulaStepRaw | 6, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A,
                0xCD, 0x00, AulaStepGates | 1, 0x02,
                AulaCmdUpdate, 0x00, 1, 0x03,
                /* Timings */
                0xCC, 0x3C, AulaStepVerify |  6, 0x11, 0x34, 0xC4, 0x02, 0x5E, 0xA6,
                0xCC, 0x4A, AulaStepVerify | 12, 0x00, 0x02, 0x8E, 0x00, 0x0E, 0xDB, 0x00, 0x9A, 0x86, 0x00, 0xF7, 0xDB,
                0xCC, 0x66, AulaStepVerify |  6, 0x20, 0x2D, 0x3A, 0x20, 0x17, 0x9F,
                0xCC, 0x6D, AulaStepVerify |  6, 0x11, 0x2A, 0x6F, 0x01, 0xE0, 0xDB,
                0xCD, 0x62, AulaStepVerify | 27, 0xA2, 0xB3, 0xBB, 0x00, 0x98, 0xA0, 0x11, 0x28, 0x30,
                                                 0x20, 0xB3, 0x97, 0x01, 0x98, 0x27, 0x12, 0x28, 0xB2,
                                                 0x20, 0xB3, 0x97, 0x01, 0x98, 0x27, 0x12, 0x28, 0xB2,
                0xCD, 0x57, AulaStepVerify |  7, 0xF0, 0xFF, 0xFF, 0xFF, 0x13, 0x03, 0x14,
                0xE0, 0x43, AulaStepVerify |  1, 0x1A,
                0xCE, 0x52, AulaStepVerify |  1, 0x16,
                AulaCmdUpdate, 0x00, 1, 0x03,
                0xCD, 0x00, AulaStepGates | 1, 0x00,
                AulaCmdUpdate, 0x00, 1, 0x03,
                0xDD, 0x00, AulaStepCheck | 3, 0x50, 0x9B, 0x20,
                0,
            },
        };

        constexpr u32 AulaFactoryCrc = 0xC41DF5EF;

        struct PhyTimings {
            u32 hs_exit, hs_trail, hs_zero, hs_prepare;
            u32 clk_trail, clk_post, clk_zero, lpx;
            u32 clk_prepare, clk_pre;
        };

        constexpr PhyTimings PhyTimings60 = { 6, 7, 6, 1, 4, 10, 14, 5, 3, 1 };
        constexpr PhyTimings PhyTimings90 = { 9, 7, 7, 1, 5, 12, 24, 4, 3, 1 };

        constexpr u32 PhyPrepare60 = 3;
        constexpr u32 PhyPrepare90 = 4; /* Also used for LPX. */
        constexpr u32 AulaReadSize   = 48;

    }

    NVSRV_IMPORT_FN u32 DsiWrite(void *dsi, u32, u32, const void *, u32, u32) { return static_cast<u32>(reinterpret_cast<uintptr_t>(dsi)); }
    NVSRV_IMPORT_FN u32 DsiRead(void *dsi, u32, void *, u32, u64, u32 *)      { return static_cast<u32>(reinterpret_cast<uintptr_t>(dsi)); }
    NVSRV_IMPORT_FN void SleepMs(u32)                                         { /* ... */ }

    NVSRV_PAYLOAD_FN void PanelWriteLong(void *dsi, u32 size, u32 cmd, const void *data) {
        DsiWrite(dsi, 0x39, cmd, data, size, 1);
        SleepMs(5);
    }

    NVSRV_PAYLOAD_FN u32 PanelReadTimings(void *dsi, u8 *timings, u32 min) {
        u32 error;
        if (DsiRead(dsi, 0xB4, timings, PanelTimingCount, PanelTimingCount, &error) | error) {
            return PanelResult_ReadFailed;
        }

        for (u32 i = 0; i < 18; ++i) {
            /* Bytes 6 - 11 are something else. */
            if (i == 6) {
                i = 12;
            }

            const u32 value = timings[i];
            if (value - min > 0x1F) {
                return PanelResult_UnknownTiming;
            }
            timings[i] = value * 2 / 3;
        }

        return 0;
    }

    NVSRV_PAYLOAD_FN u32 PanelDisplayOnShortLine(void *dsi) {
        u8 timings[PanelTimingCount];

        u32 key = 0x9483FF;
        PanelWriteLong(dsi, 3, 0xB9, &key); /* Unlock */

        u32 result = PanelReadTimings(dsi, timings, 0x60);
        if (result == 0) {
            PanelWriteLong(dsi, PanelTimingCount, 0xB4, timings);
            result = PanelReadTimings(dsi, timings, 0x40) ? PanelResult_WriteFailed : PanelResult_Ok;
        }

        key = 0;
        PanelWriteLong(dsi, 3, 0xB9, &key); /* Lock */

        /* Unused register, notify the result */
        *reinterpret_cast<volatile u32 *>(*reinterpret_cast<uintptr_t *>(dsi) + DsiInitSeqData3) = result;

        return DsiWrite(dsi, 5, 0x29, &key, 1, 0);
    }

    NVSRV_PAYLOAD_FN u32 PanelWriteImpl(void *dsi, u32 type, u32 cmd, const void *data, u32 size, u32 is_long, u32 hsync_width) {
        if (cmd != 0x29 || hsync_width != ShortLineHsync) {
            return DsiWrite(dsi, type, cmd, data, size, is_long);
        }

        return PanelDisplayOnShortLine(dsi);
    }

    NVSRV_AULA_FN(offset) void AulaSetOffset(void *dsi, u32 offset) {
        DsiWrite(dsi, 0x39, 0xB0, &offset, 2, 1);
    }

    NVSRV_AULA_FN(read) u32 AulaRead(void *dsi, u32 cmd, u32 offset, u8 *data) {
        u32 error;
        __builtin_memset(data, 0, AulaReadSize);
        AulaSetOffset(dsi, offset);
        return DsiRead(dsi, cmd, data, AulaReadSize, AulaReadSize, &error) | error;
    }

    NVSRV_AULA_FN(run) u32 AulaRun(void *dsi, const u8 *step, bool crc_only) {
        u8 data[AulaReadSize];
        u8 gates;
        u32 crc = ~0u;

        for (u32 cmd; (cmd = step[0]) != 0;) {
            const u32 offset = step[1];
            const u32 size   = step[2] & AulaStepSize;
            const u32 flags  = step[2] & ~AulaStepSize;
            const u8 *value  = step + 3;
            step = value + size;

            if (crc_only && flags != AulaStepVerify) {
                continue;
            }

            if (flags & AulaStepGates) {
                if (AulaRead(dsi, cmd, offset, data)) {
                    return 0;
                }
                gates = (data[0] & ~2) | value[0];
                value = &gates;
            }

            if (!crc_only && flags != AulaStepCheck) {
                if (!(flags & AulaStepRaw)) {
                    AulaSetOffset(dsi, offset);
                }

                DsiWrite(dsi, size == 1 ? 0x15 : 0x39, cmd, value, size, size != 1);

                if (!(flags & AulaStepRaw)) {
                    AulaSetOffset(dsi, 0);
                }
                if (cmd == AulaCmdUpdate) {
                    SleepMs(50);
                }
            }

            if (flags & (AulaStepVerify | AulaStepGates)) {
                if (AulaRead(dsi, cmd, offset, data)) {
                    return 0;
                }

                for (u32 i = 0; i < size; ++i) {
                    if (!crc_only && data[i] != value[i]) {
                        return 0;
                    }
                    crc = __builtin_aarch64_crc32b(crc, data[i]);
                }
            }
        }

        return crc;
    }

    NVSRV_AULA_FN(reconfigure) u32 AulaReconfigure(void *dsi, const AulaSequence *steps) {
        AulaRun(dsi, steps->unlock, false);

        u32 result    = PanelResult_UnknownTiming;
        const u32 crc = AulaRun(dsi, steps->reconfigure, true);
        if (crc == 0) {
            result = PanelResult_ReadFailed;
        } else if (crc == ~AulaFactoryCrc) {
            result = AulaRun(dsi, steps->reconfigure, false) ? PanelResult_Ok : PanelResult_WriteFailed;
        }

        AulaRun(dsi, steps->lock, false);
        return result;
    }

    NVSRV_AULA_FN(hook) u32 AulaWriteImpl(void *dsi, u32 type, u32 cmd, const void *data, u32 size, u32 is_long, u32 hsync_width, const AulaSequence *steps) {
        if (cmd != 0x29 || hsync_width != AulaLineHsync) {
            return DsiWrite(dsi, type, cmd, data, size, is_long);
        }

        const u32 result = AulaReconfigure(dsi, steps);

        /* Unused register, notify the result */
        *reinterpret_cast<volatile u32 *>(*reinterpret_cast<uintptr_t *>(dsi) + DsiInitSeqData3) = result;

        /* Unknown state, keep the display off. hoc-clk goes back to the stock line, which resets the panel. */
        if (result == PanelResult_WriteFailed) {
            return 0;
        }

        const u32 param = 0;
        return DsiWrite(dsi, 5, 0x29, &param, 1, 0);
    }

    namespace {

        u32 *GetCallTarget(u32 *ptr) {
            u32 *target = reinterpret_cast<u32 *>(_asm::Target26(*ptr, reinterpret_cast<uintptr_t>(ptr)));
            return (target >= g_text_start && target < g_text_end) ? target : nullptr;
        }

        /* Finds an instruction before ptr. */
        template <typename... Fs>
        u32 *ScanBack(u32 *ptr, u32 *start, u32 scanLimit, u32 pattern, Fs... ignoreFields) {
            for (u32 i = 1; i <= scanLimit && ptr - i >= start; ++i) {
                if (_asm::Ignoring(ptr[-static_cast<s32>(i)], pattern, ignoreFields...)) {
                    return ptr - i;
                }
            }
            return nullptr;
        }

        bool IsPanelEntrySend(u32 *call) {
            u32 *data = ScanBack(call, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdrImm64, {_asm::field::Rt, 3}, {_asm::field::Off8, PanelEntryData}), _asm::field::Rn);
            if (data == nullptr) {
                return false;
            }

            const u32 rn = _asm::Get(*data, _asm::field::Rn);
            return ScanBack(call, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdpImm32, {_asm::field::Rt, 1}, {_asm::field::Rt2, 2}, {_asm::field::Rn, rn}, {_asm::field::PairOff4, PanelEntryCmd})) != nullptr
                && ScanBack(call, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rt, 4}, {_asm::field::Rn, rn}, {_asm::field::Off4, PanelEntrySize})) != nullptr
                && ScanBack(call, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdrbImm, {_asm::field::Rt, 5}, {_asm::field::Rn, rn}, {_asm::field::Off1, PanelEntryIsLong})) != nullptr;
        }

        /* Reads command 4 */
        bool IsPanelIdRead(u32 *call, u32 *start) {
            return ScanBack(call, start, CallArgWindow, _asm::Encode(_asm::op::MovzW, {_asm::field::Rd, 1}, {_asm::field::Imm16, 4})) != nullptr
                && ScanBack(call, start, CallArgWindow, _asm::Encode(_asm::op::MovzW, {_asm::field::Rd, 3}, {_asm::field::Imm16, 3})) != nullptr
                && ScanBack(call, start, CallArgWindow, _asm::Encode(_asm::op::AddImm64, {_asm::field::Rd, 2}), _asm::field::Rn, _asm::field::Imm12) != nullptr
                && ScanBack(call, start, CallArgWindow, _asm::Encode(_asm::op::AddImm64, {_asm::field::Rd, 5}), _asm::field::Rn, _asm::field::Imm12) != nullptr;
        }

        bool IsDsiFunction(u32 *fn) {
            u32 *end = _asm::FindFnEnd(fn, g_text_end);
            for (u32 *ptr = fn; end != nullptr && ptr < end; ++ptr) {
                if (_asm::IsOp(ptr[0], _asm::op::LdrImm64, _asm::field::Rt, _asm::field::Rn)
                    && _asm::Ignoring(ptr[1], _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rn, _asm::Get(ptr[0], _asm::field::Rt)}, {_asm::field::Off4, DsiTrigger}), _asm::field::Rt)) {
                    return true;
                }
            }
            return false;
        }

        /* Gets the address of the pointer that points to the display state (state = *ptr + index * size) */
        /*
          710003afc8 adrp   x8, 71000e9000
          710003afcc mov    w9, #0x10e0
          710003afd0 ldr    x8, [x8, #0xfe0]
          710003afd8 umaddl x20, w0, w9, x8
        */
        uintptr_t FindDisplayStatePtr(u32 *start, u32 *end) {
            for (u32 *ptr = start; ptr < end; ++ptr) {
                if (!_asm::IsOp(*ptr, _asm::op::Umaddl, _asm::field::Rd, _asm::field::Rn, _asm::field::Rm, _asm::field::Ra)
                    || (_asm::Get(*ptr, _asm::field::Rn) != 0 && _asm::Get(*ptr, _asm::field::Rm) != 0)) {
                    continue;
                }

                u32 *ldr = ScanBack(ptr, start, GlobalLoadWindow, _asm::Encode(_asm::op::LdrImm64, {_asm::field::Rt, _asm::Get(*ptr, _asm::field::Ra)}), _asm::field::Rn, _asm::field::Off8);
                if (ldr == nullptr) {
                    return 0;
                }

                u32 *adrp = ScanBack(ldr, start, GlobalLoadWindow, _asm::Encode(_asm::op::Adrp, {_asm::field::Rd, _asm::Get(*ldr, _asm::field::Rn)}), _asm::field::ImmAdrpHi, _asm::field::ImmAdrpLo);
                if (adrp == nullptr) {
                    return 0;
                }

                return _asm::TargetAdrp(*adrp, reinterpret_cast<uintptr_t>(adrp)) + _asm::Get(*ldr, _asm::field::Off8);
            }
            return 0;
        }

        Result PanelInitFind(u32 *ptr) {
            R_UNLESS(IsPanelEntrySend(ptr), ldr::ResultInvalidNvsrvPanelPattern());

            u32 *start = _asm::FindFnPrologue(ptr, PanelInitMargin, g_text_start);
            R_UNLESS(start != nullptr, ldr::ResultInvalidNvsrvPanelPattern());

            u32 *end = _asm::FindFnEnd(start, g_text_end);
            R_UNLESS(end != nullptr && ptr < end, ldr::ResultInvalidNvsrvPanelPattern());

            u32 *read  = nullptr;
            u32 *sleep = nullptr;
            for (u32 *call = start + 1; call < end; ++call) {
                if (!_asm::IsOp(*call, _asm::op::Bl, _asm::field::Imm26)) {
                    continue;
                }

                u32 *target = GetCallTarget(call);
                if (IsPanelIdRead(call, start)) {
                    R_UNLESS(read == nullptr || read == target, ldr::ResultInvalidNvsrvPanelPattern());
                    read = target;
                } else if (_asm::Ignoring(call[-1], _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rt, 0}, {_asm::field::Off4, PanelEntrySize}), _asm::field::Rn)) {
                    R_UNLESS(sleep == nullptr || sleep == target, ldr::ResultInvalidNvsrvPanelPattern());
                    sleep = target;
                }
            }

            u32 *write              = GetCallTarget(ptr);
            const uintptr_t display = FindDisplayStatePtr(start, ptr);
            R_UNLESS(write != nullptr && read != nullptr && sleep != nullptr && display != 0, ldr::ResultInvalidNvsrvPanelPattern());
            R_UNLESS(IsDsiFunction(write), ldr::ResultInvalidNvsrvPanelPattern());

            panelCache.site    = ptr;
            panelCache.write   = write;
            panelCache.read    = read;
            panelCache.sleep   = sleep;
            panelCache.display = display;

            R_SUCCEED();
        }

        Result DisplayModeFind(u32 *ptr) {
            u32 *load = ScanBack(ptr, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdpImm32, {_asm::field::Rt, _asm::Get(*ptr, _asm::field::Rt)}), _asm::field::Rt2, _asm::field::Rn, _asm::field::PairOff4);
            R_UNLESS(load != nullptr, ldr::ResultInvalidNvsrvPanelPattern());

            const u32 mode = _asm::Get(*load, _asm::field::Rn);

            /* The mode is copied to the display state right before. */
            /*
              710002756c ldp  x9, x10, [x1]
              7100027570 add  x8, x19, #0x114
              7100027574 stp  x9, x10, [x8]
            */
            for (u32 *add = load - 1; add - 1 >= g_text_start && load - add <= ModeCopyWindow; --add) {
                if (!_asm::IsOp(add[0], _asm::op::AddImm64, _asm::field::Rd, _asm::field::Rn, _asm::field::Imm12)
                    || !_asm::Ignoring(add[1], _asm::Encode(_asm::op::StpImm64, {_asm::field::Rn, _asm::Get(add[0], _asm::field::Rd)}), _asm::field::Rt, _asm::field::Rt2)
                    || ScanBack(add, g_text_start, CallArgWindow, _asm::Encode(_asm::op::LdpImm64, {_asm::field::Rn, mode}), _asm::field::Rt, _asm::field::Rt2) == nullptr) {
                    continue;
                }

                const u32 offset = _asm::Get(add[0], _asm::field::Imm12) + _asm::Get(*load, _asm::field::PairOff4);
                R_UNLESS(util::IsAligned(offset, sizeof(u32)), ldr::ResultInvalidNvsrvPanelPattern());

                modeCache.hsync_offset = offset;
                R_SUCCEED();
            }

            R_THROW(ldr::ResultInvalidNvsrvPanelPattern());
        }

        /* Checks for branches, address calculations and pointers to a function */
        bool IsReferenced(u32 *fn, const u32 *from = nullptr, const u32 *from_end = nullptr) {
            const uintptr_t target = reinterpret_cast<uintptr_t>(fn);

            for (u32 *ptr = g_text_start; ptr < g_text_end; ++ptr) {
                if (ptr >= from && ptr < from_end) {
                    continue;
                }

                const u32 ins      = *ptr;
                const uintptr_t pc = reinterpret_cast<uintptr_t>(ptr);

                if (_asm::IsOp(ins, _asm::op::B, _asm::field::Imm26) || _asm::IsOp(ins, _asm::op::Bl, _asm::field::Imm26)) {
                    if (_asm::Target26(ins, pc) == target) {
                        return true;
                    }
                } else if (_asm::IsCondBranch(ins) || _asm::IsCompareBranch(ins)) {
                    if (_asm::Target19(ins, pc) == target) {
                        return true;
                    }
                } else if (_asm::IsTestBranch(ins)) {
                    if (pc + _asm::SignExtend(static_cast<u64>(_asm::GetField(ins, 5, 14)) << 2, 16) == target) {
                        return true;
                    }
                } else if (_asm::IsOp(ins, _asm::op::Adr, _asm::field::Rd, _asm::field::ImmAdrpHi, _asm::field::ImmAdrpLo)) {
                    if (_asm::TargetAdr(ins, pc) == target) {
                        return true;
                    }
                } else if (_asm::IsOp(ins, _asm::op::Adrp, _asm::field::Rd, _asm::field::ImmAdrpHi, _asm::field::ImmAdrpLo)) {
                    if (_asm::TargetAdrp(ins, pc) != util::AlignDown(target, os::MemoryPageSize)) {
                        continue;
                    }

                    const u32 add = _asm::Encode(_asm::op::AddImm64, {_asm::field::Rn, _asm::Get(ins, _asm::field::Rd)}, {_asm::field::Imm12, target & 0xFFF});
                    for (u32 *next = ptr + 1; next < g_text_end && next <= ptr + GlobalLoadWindow; ++next) {
                        if (_asm::Ignoring(*next, add, _asm::field::Rd)) {
                            return true;
                        }
                    }
                }
            }

            /* Not relocated yet */
            const u64 offset = target - reinterpret_cast<uintptr_t>(g_text_start);
            for (uintptr_t ptr = util::AlignUp(reinterpret_cast<uintptr_t>(g_text_end), sizeof(u64)); ptr + sizeof(u64) <= g_module_end; ptr += sizeof(u64)) {
                if (*reinterpret_cast<const u64 *>(ptr) == offset) {
                    return true;
                }
            }

            return false;
        }

        /* More dead code for freespace */
        Result DeadPoolCaveFind(u32 *ptr) {
            u32 *site = GetCallTarget(ptr + 1);
            R_UNLESS(site != nullptr && (_asm::IsFramePushPre(site[0]) || (_asm::IsSpSubImm(site[0]) && _asm::IsFramePushOffset(site[1]))), ldr::ResultInvalidHookCave());

            /* diff = new_count - this->count */
            u32 *count = _asm::ScanAssembly(site, ResizeEntryWindow, _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rn, 0}), _asm::field::Rt, _asm::field::Off4);
            R_UNLESS(count != nullptr, ldr::ResultInvalidHookCave());
            R_UNLESS(_asm::ScanAssembly(count, ResizeEntryWindow, _asm::Encode(_asm::op::SubsShifted32, {_asm::field::Rn, 1}, {_asm::field::Rm, _asm::Get(*count, _asm::field::Rt)}), _asm::field::Rd) != nullptr, ldr::ResultInvalidHookCave());

            u32 *end = _asm::FindFnEnd(site, g_text_end);
            R_UNLESS(end != nullptr, ldr::ResultInvalidHookCave());

            u32 *dtor = _asm::FindFnPrologue(ptr, DestructorMargin, g_text_start);
            R_UNLESS(dtor != nullptr, ldr::ResultInvalidHookCave());

            /* Skip if this ever gets used. */
            R_UNLESS(!IsReferenced(dtor),               ldr::ResultInvalidHookCave());
            R_UNLESS(!IsReferenced(site, dtor, ptr + 2), ldr::ResultInvalidHookCave());

            deadCache.site     = site;
            deadCache.end      = end;
            deadCache.dtor     = dtor;
            deadCache.dtor_end = _asm::FindFnEnd(dtor, g_text_end);

            R_SUCCEED();
        }

        /* The end of .text could be in use already */
        bool IsCaveFree(uintptr_t start, uintptr_t end, size_t size) {
            if (start + size > end) {
                return false;
            }

            for (uintptr_t ptr = start; ptr < start + size; ptr += sizeof(u32)) {
                if (*reinterpret_cast<const u32 *>(ptr) != 0) {
                    return false;
                }
            }
            return true;
        }

        /* Copies the payload to the end of .text, or over the dead function if it doesn't fit */
        Result CaveInstall(uintptr_t cave, size_t cave_size, u32 **out_stub) {
            const uintptr_t start     = util::AlignUp(cave, sizeof(u32));
            const uintptr_t end       = cave + cave_size;
            const size_t payload_size = g_hooks.PayloadSize();
            const size_t stub_size    = PanelStubWords * sizeof(u32);

            if (IsCaveFree(start, end, payload_size + stub_size)) {
                g_hooks.SetCave(start, end - start);
            } else {
                R_UNLESS(deadCache.site != nullptr, ldr::ResultNvsrvCaveUnavailable());

                const bool stub_free   = IsCaveFree(start, end, stub_size);
                const size_t dead_size = static_cast<size_t>(deadCache.end - (deadCache.site + 1)) * sizeof(u32);
                R_UNLESS(dead_size >= payload_size + (stub_free ? 0 : stub_size), ldr::ResultNvsrvCaveUnavailable());

                /* Should never run. */
                PATCH_OFFSET(deadCache.site, _asm::BrkIns);
                g_hooks.SetCave(reinterpret_cast<uintptr_t>(deadCache.site + 1), dead_size);

                if (stub_free) {
                    *out_stub = reinterpret_cast<u32 *>(start);
                }
            }

            R_TRY(g_hooks.CopyPayload());

            if (*out_stub == nullptr) {
                *out_stub = g_hooks.Reserve(PanelStubWords);
            }
            R_UNLESS(*out_stub != nullptr, ldr::ResultHookArenaOutOfMemory());

            R_SUCCEED();
        }

        template <typename Fn>
        void BindImport(Fn &fn, const u32 *target) {
            PATCH_OFFSET(reinterpret_cast<u32 *>(g_hooks.PayloadCopyOf(fn)), hook::EncodeB(g_hooks.PayloadVa(reinterpret_cast<const void *>(fn)), g_hooks.ToVa(target)));
        }

        Result PanelInstallHooks(uintptr_t cave, size_t cave_size) {
            u32 *stub = nullptr;
            R_TRY(CaveInstall(cave, cave_size, &stub));
            R_TRY(g_hooks.ValidatePayloadFn(reinterpret_cast<const void *>(&PanelWriteLong)));
            R_TRY(g_hooks.ValidatePayloadFn(reinterpret_cast<const void *>(&PanelReadTimings)));
            R_TRY(g_hooks.ValidatePayloadFn(reinterpret_cast<const void *>(&PanelDisplayOnShortLine)));
            R_TRY(g_hooks.ValidatePayloadFn(reinterpret_cast<const void *>(&PanelWriteImpl)));

            BindImport(DsiWrite, panelCache.write);
            BindImport(DsiRead,  panelCache.read);
            BindImport(SleepMs,  panelCache.sleep);

            constexpr u32 ArgReg = 6;
            const uintptr_t display_va = g_hooks.ToVa(reinterpret_cast<const void *>(panelCache.display));
            stub[0] = _asm::RetargetAdrp(_asm::Encode(_asm::op::Adrp, {_asm::field::Rd, ArgReg}), g_hooks.ToVa(&stub[0]), display_va);
            stub[1] = _asm::Encode(_asm::op::LdrImm64, {_asm::field::Rt, ArgReg}, {_asm::field::Rn, ArgReg}, {_asm::field::Off8, display_va & 0xFFF});
            stub[2] = _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rt, ArgReg}, {_asm::field::Rn, ArgReg}, {_asm::field::Off4, modeCache.hsync_offset});
            stub[3] = hook::EncodeB(g_hooks.ToVa(&stub[3]), g_hooks.PayloadVa(reinterpret_cast<const void *>(&PanelWriteImpl)));

            PATCH_OFFSET(panelCache.site, hook::EncodeBL(g_hooks.ToVa(panelCache.site), g_hooks.ToVa(stub)));

            R_SUCCEED();
        }

        /* Unused code that can be overwritten. */
        struct FreeSpace {
            u32 *start = nullptr;
            u32 *end   = nullptr;

            size_t Size() const { return static_cast<size_t>(end - start) * sizeof(u32); }
        };

        /* LCD power supply code. Some branches are dead on Aula, so we can reclaim them as freespace */
        /*
          FW 23.0.1                                     The other function also resets the panel
          710003b000 bl   IsAula                        7100051268 mov  w19, w0
          710003b004 mov  w8, #0x1                      ...
          710003b008 bic  w0, w8, w0                    71000512a0 tbz  w19, #0, loc_710005132c
          710003b00c bl   PanelPowerOn                  71000512a4 ...                              Unused on Aula
          ...                                           7100051328 b    loc_7100051338              Unused on Aula
          71000510e0 tbz  w0, #0, loc_7100051178        710005132c mov  w0, #0xc380
          71000510e4 ...            Unused on Aula
          7100051178 ret
        */
        FreeSpace FindLcdPowerCode(u32 *call, u32 *is_aula) {
            constexpr u32 NotAula = _asm::Encode(_asm::op::Bic32, {_asm::field::Rd, 0}, {_asm::field::Rm, 0});
            if (!_asm::IsOp(call[0], _asm::op::Bl, _asm::field::Imm26) || !_asm::Ignoring(call[-1], NotAula, _asm::field::Rn)) {
                return {};
            }

            /* The last call before has to be the hardware type check. */
            u32 *check = ScanBack(call, g_text_start, IsAulaCallWindow, _asm::op::Bl, _asm::field::Imm26);
            u32 *fn    = GetCallTarget(call);
            if (check == nullptr || GetCallTarget(check) != is_aula || fn == nullptr || IsReferenced(fn, call, call + 1)) {
                return {};
            }

            u32 *end = _asm::FindFnEnd(fn, g_text_end);
            u32 arg  = 0;
            for (u32 *ptr = fn; end != nullptr && ptr < end; ++ptr) {
                if (_asm::Ignoring(*ptr, _asm::Encode(_asm::op::OrrShifted32, {_asm::field::Rn, _asm::reg::Wzr}, {_asm::field::Rm, 0}), _asm::field::Rd)) {
                    arg = _asm::Get(*ptr, _asm::field::Rd);
                }

                if (!_asm::Ignoring(*ptr, _asm::Encode(_asm::op::Tbz, {_asm::field::Rt, arg}), _asm::field::Imm14)) {
                    continue;
                }

                const FreeSpace space = { ptr + 1, reinterpret_cast<u32 *>(_asm::Target14(*ptr, reinterpret_cast<uintptr_t>(ptr))) };
                if (space.end <= space.start || space.end >= end) {
                    return {};
                }

                /* Nothing else in the function may jump into it. */
                for (u32 *other = fn; other < end; ++other) {
                    if (other >= space.start && other < space.end) {
                        continue;
                    }

                    const u32 ins      = *other;
                    const uintptr_t pc = reinterpret_cast<uintptr_t>(other);
                    uintptr_t target   = 0;
                    if (_asm::IsOp(ins, _asm::op::B, _asm::field::Imm26)) {
                        target = _asm::Target26(ins, pc);
                    } else if (_asm::IsCondBranch(ins) || _asm::IsCompareBranch(ins)) {
                        target = _asm::Target19(ins, pc);
                    } else if (_asm::IsTestBranch(ins)) {
                        target = _asm::Target14(ins, pc);
                    }

                    if (target >= reinterpret_cast<uintptr_t>(space.start) && target < reinterpret_cast<uintptr_t>(space.end)) {
                        return {};
                    }
                }

                return space;
            }
            return {};
        }

        class AulaPayload {
            private:
                static constexpr size_t MaxSpaces = 5;

                struct Function {
                    const void *fn;
                    hook::PayloadSection section;
                    u32 *copy = nullptr;
                };

                struct Import {
                    const void *fn;
                    const u32 *target;
                };

                /* Largest first. */
                Function m_functions[5] = {
                    { reinterpret_cast<const void *>(&AulaRun),         HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_run)         },
                    { reinterpret_cast<const void *>(&AulaWriteImpl),   HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_hook)        },
                    { reinterpret_cast<const void *>(&AulaReconfigure), HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_reconfigure) },
                    { reinterpret_cast<const void *>(&AulaRead),        HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_read)        },
                    { reinterpret_cast<const void *>(&AulaSetOffset),   HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_offset)      },
                };

                const Import m_imports[3] = {
                    { reinterpret_cast<const void *>(&DsiWrite), panelCache.write },
                    { reinterpret_cast<const void *>(&DsiRead),  panelCache.read  },
                    { reinterpret_cast<const void *>(&SleepMs),  panelCache.sleep },
                };

                FreeSpace m_spaces[MaxSpaces];
                size_t m_space_count = 0;

                /* Address of a function in nvservices */
                uintptr_t Resolve(uintptr_t fn) const {
                    for (const auto &function : m_functions) {
                        if (reinterpret_cast<uintptr_t>(function.fn) == fn) {
                            return g_hooks.ToVa(function.copy);
                        }
                    }
                    for (const auto &import : m_imports) {
                        if (reinterpret_cast<uintptr_t>(import.fn) == fn) {
                            return g_hooks.ToVa(import.target);
                        }
                    }
                    return 0;
                }

                Result Copy(const Function &function) const {
                    const u32 *code = reinterpret_cast<const u32 *>(function.section.start);
                    for (size_t i = 0; i < function.section.Size() / sizeof(u32); ++i) {
                        const uintptr_t pc = reinterpret_cast<uintptr_t>(code + i);
                        u32 ins            = code[i];

                        /* Data in the loader can't be used. */
                        R_UNLESS(!_asm::IsOp(ins, _asm::op::Adrp, _asm::field::Rd, _asm::field::ImmAdrpHi, _asm::field::ImmAdrpLo), ldr::ResultHookPayloadEscapes());
                        R_UNLESS(!_asm::IsOp(ins, _asm::op::Adr,  _asm::field::Rd, _asm::field::ImmAdrpHi, _asm::field::ImmAdrpLo), ldr::ResultHookPayloadEscapes());

                        if (_asm::IsOp(ins, _asm::op::B, _asm::field::Imm26) || _asm::IsOp(ins, _asm::op::Bl, _asm::field::Imm26)) {
                            const uintptr_t target = _asm::Target26(ins, pc);
                            if (target < reinterpret_cast<uintptr_t>(function.section.start) || target >= reinterpret_cast<uintptr_t>(function.section.stop)) {
                                const uintptr_t resolved = this->Resolve(target);
                                R_UNLESS(resolved != 0, ldr::ResultHookPayloadEscapes());
                                ins = _asm::Retarget26(ins, g_hooks.ToVa(function.copy + i), resolved);
                            }
                        }

                        PATCH_OFFSET(function.copy + i, ins);
                    }
                    R_SUCCEED();
                }
            public:
                void AddSpace(const FreeSpace &space) {
                    if (space.start != nullptr && space.end > space.start && m_space_count < MaxSpaces) {
                        m_spaces[m_space_count++] = space;
                    }
                }

                u32 *Allocate(size_t size) {
                    FreeSpace *best = nullptr;
                    for (size_t i = 0; i < m_space_count; ++i) {
                        if (m_spaces[i].Size() >= size && (best == nullptr || m_spaces[i].Size() < best->Size())) {
                            best = std::addressof(m_spaces[i]);
                        }
                    }
                    if (best == nullptr) {
                        return nullptr;
                    }

                    u32 *ptr = best->start;
                    best->start += util::DivideUp(size, sizeof(u32));
                    return ptr;
                }

                Result Install() {
                    for (auto &function : m_functions) {
                        R_UNLESS(function.section.Size() != 0, ldr::ResultUninitializedPatcher());
                        function.copy = this->Allocate(function.section.Size());
                        R_UNLESS(function.copy != nullptr, ldr::ResultNvsrvCaveUnavailable());
                    }
                    for (const auto &function : m_functions) {
                        R_TRY(this->Copy(function));
                    }
                    R_SUCCEED();
                }

                uintptr_t EntryVa() const { return this->Resolve(reinterpret_cast<uintptr_t>(&AulaWriteImpl)); }
        };

        PhyTimings *FindPhyTimings() {
            for (uintptr_t addr = util::AlignUp(reinterpret_cast<uintptr_t>(g_text_end), sizeof(u32)); addr + sizeof(PhyTimings) <= g_module_end; addr += sizeof(u32)) {
                if (std::memcmp(reinterpret_cast<const void *>(addr), std::addressof(PhyTimings60), sizeof(PhyTimings)) == 0) {
                    return reinterpret_cast<PhyTimings *>(addr);
                }
            }
            return nullptr;
        }

        /*
          7100039a38 mov   w24, #0x3                    Result
          7100039a4c cmp   w8, #0x2
          7100039a50 csinc w8, w24, wzr, eq
          7100039a54 str   w8, [x9, #0xc]
        */
        u32 *FindPhyPrepare() {
            constexpr u32 Csinc   = _asm::Encode(_asm::op::Csinc32, {_asm::field::Rm, _asm::reg::Wzr}, {_asm::field::Cond, _asm::cond::Eq});
            constexpr u32 Prepare = _asm::Encode(_asm::op::MovzW, {_asm::field::Imm16, PhyPrepare60});

            for (u32 *ptr = g_text_start; ptr + 1 < g_text_end; ++ptr) {
                if (!_asm::Ignoring(ptr[0], Csinc, _asm::field::Rd, _asm::field::Rn)
                    || !_asm::Ignoring(ptr[1], _asm::Encode(_asm::op::StrImm32, {_asm::field::Rt, _asm::Get(ptr[0], _asm::field::Rd)}, {_asm::field::Off4, offsetof(PhyTimings, hs_prepare)}), _asm::field::Rn)) {
                    continue;
                }

                u32 *mov = ScanBack(ptr, g_text_start, PhyPrepareWindow, _asm::Encode(Prepare, {_asm::field::Rd, _asm::Get(ptr[0], _asm::field::Rn)}));
                if (mov != nullptr) {
                    return mov;
                }
            }
            return nullptr;
        }

        Result AulaInstallHooks(uintptr_t cave, size_t cave_size) {
            AulaPayload payload;

            PhyTimings *phy_timings = FindPhyTimings();
            u32 *phy_prepare        = FindPhyPrepare();
            R_UNLESS(phy_timings != nullptr && phy_prepare != nullptr, ldr::ResultInvalidNvsrvPanelPattern());

            /* End of .text */
            const uintptr_t start = util::AlignUp(cave, sizeof(u32));
            const uintptr_t end   = util::AlignDown(cave + cave_size, sizeof(u32));
            if (start < end && IsCaveFree(start, end, end - start)) {
                payload.AddSpace({ reinterpret_cast<u32 *>(start), reinterpret_cast<u32 *>(end) });
            }

            /* Object pool */
            if (deadCache.site != nullptr) {
                payload.AddSpace({ deadCache.site, deadCache.end });
                payload.AddSpace({ deadCache.dtor, deadCache.dtor_end });
            }

            /* LCD power supplies. */
            u32 *init    = _asm::FindFnPrologue(panelCache.site, PanelInitMargin, g_text_start);
            u32 *is_aula = nullptr;
            for (u32 *ptr = init; is_aula == nullptr && ptr != nullptr && ptr < panelCache.site; ++ptr) {
                if (_asm::IsOp(*ptr, _asm::op::Bl, _asm::field::Imm26)) {
                    is_aula = GetCallTarget(ptr);
                }
            }
            for (u32 *ptr = g_text_start + 1; is_aula != nullptr && ptr < g_text_end; ++ptr) {
                payload.AddSpace(FindLcdPowerCode(ptr, is_aula));
            }

            /* x6 and x7 are not used by DSI write. */
            constexpr u32 StubWords = 5;
            u32 *stub = payload.Allocate(StubWords * sizeof(u32) + sizeof(AulaSteps));
            R_UNLESS(stub != nullptr, ldr::ResultNvsrvCaveUnavailable());
            R_TRY(payload.Install());

            std::memcpy(stub + StubWords, std::addressof(AulaSteps), sizeof(AulaSteps));

            const uintptr_t display_va = g_hooks.ToVa(reinterpret_cast<const void *>(panelCache.display));
            stub[0] = _asm::RetargetAdrp(_asm::Encode(_asm::op::Adrp, {_asm::field::Rd, 6}), g_hooks.ToVa(&stub[0]), display_va);
            stub[1] = _asm::Encode(_asm::op::LdrImm64, {_asm::field::Rt, 6}, {_asm::field::Rn, 6}, {_asm::field::Off8, display_va & 0xFFF});
            stub[2] = _asm::Encode(_asm::op::LdrImm32, {_asm::field::Rt, 6}, {_asm::field::Rn, 6}, {_asm::field::Off4, modeCache.hsync_offset});
            stub[3] = _asm::Encode(_asm::op::Adr, {_asm::field::Rd, 7}, {_asm::field::ImmAdrpHi, StubWords - 3});
            stub[4] = hook::EncodeB(g_hooks.ToVa(&stub[4]), payload.EntryVa());

            PATCH_OFFSET(panelCache.site, hook::EncodeBL(g_hooks.ToVa(panelCache.site), g_hooks.ToVa(stub)));

            *phy_timings = PhyTimings90;
            PATCH_OFFSET(phy_prepare, _asm::Set(*phy_prepare, _asm::field::Imm16, PhyPrepare90));

            R_SUCCEED();
        }

    #if 0 /* Not stable. */
        /* NvServices device names */
        constexpr char DbgGpuPath[]  = "/dev/nvhost-dbg-gpu";
        constexpr char ProfGpuPath[] = "/dev/nvhost-prof-gpu";
        
        /* Permission offset to patch */
        constexpr size_t DevTablePermOffset = 0x68;

        uintptr_t FindBytes(uintptr_t start, uintptr_t end, const void *needle, size_t len) {
            const u8 *pat = reinterpret_cast<const u8 *>(needle);
            for (uintptr_t addr = start; addr + len <= end; ++addr) {
                if (std::memcmp(reinterpret_cast<const void *>(addr), pat, len) == 0) {
                    return addr;
                }
            }
            return 0;
        }

        /* Unlock the devices */
        Result UnlockDevicePermission(uintptr_t mapped_nso, size_t nso_size, uintptr_t nso_address, const char *path, [[maybe_unused]] const char *description) {
            const size_t path_len = std::strlen(path) + 1;

            const uintptr_t str_addr = FindBytes(mapped_nso, mapped_nso + nso_size, path, path_len);
            if (str_addr == 0) {
                LOGGING("nvsrv: %s path string not found (nso_size=%lx)", description, static_cast<unsigned long>(nso_size));
                R_THROW(ldr::ResultInvalidNvsrvDevTable());
            }

            const uintptr_t str_offset  = str_addr - mapped_nso;
            const uintptr_t candidates[] = { str_offset, nso_address + str_offset };

            uintptr_t entry_addr = 0;
            for (uintptr_t ptr = mapped_nso; entry_addr == 0 && ptr + sizeof(uintptr_t) <= mapped_nso + nso_size; ptr += sizeof(uintptr_t)) {
                const uintptr_t val = *reinterpret_cast<const uintptr_t *>(ptr);
                for (uintptr_t cand : candidates) {
                    if (val == cand) {
                        entry_addr = ptr;
                        break;
                    }
                }
            }
            if (entry_addr == 0) {
                LOGGING("nvsrv: %s str@+%lx has no referencing table entry", description,
                        static_cast<unsigned long>(str_offset));
                R_THROW(ldr::ResultInvalidNvsrvDevTable());
            }

            const uintptr_t perm_addr = entry_addr + DevTablePermOffset;
            if (perm_addr + sizeof(uintptr_t) > mapped_nso + nso_size) {
                LOGGING("nvsrv: %s entry@+%lx perm field out of bounds", description, static_cast<unsigned long>(entry_addr - mapped_nso));
                R_THROW(ldr::ResultInvalidNvsrvDevTable());
            }

            uintptr_t *perm = reinterpret_cast<uintptr_t *>(perm_addr);
            LOGGING("nvsrv: %s entry@+%lx perm@+%lx was %lx", description,
                    static_cast<unsigned long>(entry_addr - mapped_nso),
                    static_cast<unsigned long>(perm_addr - mapped_nso),
                    static_cast<unsigned long>(*perm));

            PATCH_OFFSET(perm, static_cast<uintptr_t>(0));
            R_SUCCEED();
        }
    #endif

    }

    /*
     * Lets hoc-clk use shorter line for 90hz
     * for aula the sequence is a lot more complex (reprogram timing)
     */
    void Patch(uintptr_t mapped_nso, size_t module_size, size_t text_size, uintptr_t cave, size_t cave_size, uintptr_t nso_address) {
        g_text_start = reinterpret_cast<u32 *>(mapped_nso);
        g_text_end   = g_text_start + text_size / sizeof(u32);
        g_module_end = mapped_nso + module_size;

        g_hooks.Initialize(HOOK_PAYLOAD_SECTION(hoc_nvsrvpayload), mapped_nso, nso_address, 0, 0);

        PatcherEntry<u32> patches[] = {
            { "Panel Init",   &PanelInitFind,    1, &PanelInitPatternFn   },
            { "Display Mode", &DisplayModeFind,  1, &DisplayModePatternFn },
            { "Hook Cave",    &DeadPoolCaveFind, 1, &DeadPoolPatternFn,   0, 0, true },
        };

        for (u32 *ptr = g_text_start; ptr + 1 < g_text_end; ++ptr) {
            for (auto &entry : patches) {
                if (R_SUCCEEDED(entry.SearchAndApply(ptr))) {
                    break;
                }
            }
        }

        /* These patches are not mandatory */
        for (auto &entry : patches) {
            LOGGING("%s Count: %zu", entry.description, entry.patched_count);
            if (R_FAILED(entry.CheckResult())) {
                return;
            }
        }

        const bool is_aula = spl::GetHardwareType() == spl::HardwareType::Aula;
        if (R_FAILED(is_aula ? AulaInstallHooks(cave, cave_size) : PanelInstallHooks(cave, cave_size))) {
            LOGGING("nvsrv: can't apply 90hz patch");
        }
    }

}
