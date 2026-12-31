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
 */

#pragma once

#include "../oc_common.hpp"
#include "../pcv/pcv_asm.hpp"
#include "../hook/hook.hpp"

DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvpayload);

/* Aula has its own payload. There is no free space that is large enough for all of it, so every function is placed separately. */
DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_hook);
DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_reconfigure);
DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_run);
DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_read);
DECLARE_HOOK_PAYLOAD_SECTION(hoc_nvsrvaula_offset);

/* Optimized for size, there is very little space on some firmwares. */
#define NVSRV_PAYLOAD_FN HOOK_PAYLOAD_SECTION_FN(hoc_nvsrvpayload) __attribute__((optimize("Os", "omit-frame-pointer")))

#define NVSRV_AULA_FN(name) HOOK_PAYLOAD_SECTION_FN(hoc_nvsrvaula_##name) __attribute__((optimize("Os", "omit-frame-pointer")))

/* Stand-in for a function in nvservices, gets replaced with a branch to it. */
/* noipa keeps the compiler from looking at the empty body. */
#define NVSRV_IMPORT_FN NVSRV_PAYLOAD_FN __attribute__((noipa))

namespace ams::ldr::hoc::nvsrv {

    namespace _asm = pcv::_asm;

    /* Hardware registers. */
    constexpr u32 DcDispSyncWidth  = 0x101C;
    constexpr u32 DsiTrigger       = 0x4C;
    constexpr u32 DsiInitSeqData3  = 0x78;

    /* Panel init table entry. */
    constexpr u32 PanelEntryCmd    = 0x0;  /* type, command   */
    constexpr u32 PanelEntrySize   = 0x8;  /* size or delay   */
    constexpr u32 PanelEntryData   = 0x10;
    constexpr u32 PanelEntryIsLong = 0x18;

    /* Search windows, in instructions. */
    constexpr u32 CallArgWindow      = 8;
    constexpr u32 GlobalLoadWindow   = 8;
    constexpr u32 ModeCopyWindow     = 0x60;
    constexpr u32 PanelInitMargin    = 0x100;
    constexpr u32 ResizeEntryWindow  = 12;
    constexpr u32 DestructorMargin   = 0x20;
    constexpr u32 IsAulaCallWindow   = 6;
    constexpr u32 PhyPrepareWindow   = 12;

    /* Send call of the panel init loop, everything it sends comes from the same table entry. */
    /*
      FW 23.0.1                                     FW 19.0.x
      710003b294 ldr  x3, [x8, #0x10]               7100039bf0 ldr  x3, [x9, #0x10]
      710003b298 cbz  x3, loc_710003b264            7100039bf4 cbz  x3, loc_7100039bc0
      710003b29c ldp  w1, w2, [x8]                  7100039bf8 ldp  w1, w2, [x9]
      710003b2a0 mov  x0, x19                       7100039bfc mov  x0, x19
      710003b2a4 ldr  w4, [x8, #0x8]                7100039c00 ldr  w4, [x9, #0x8]
      710003b2a8 ldrb w5, [x8, #0x18]               7100039c04 ldrb w5, [x9, #0x18]
      710003b2ac bl   DsiWrite                      7100039c08 bl   DsiWrite            Anchor
    */
    inline bool PanelInitPatternFn(u32 *ptr) {
        return _asm::IsOp(*ptr, _asm::op::Bl, _asm::field::Imm26);
    }

    /* Horizontal sync width being written to the display controller. */
    /*
      7100027604 ldp  w9, w10, [x1, #0x20]
      7100027608 and  w9, w9, #0x1fff
      710002760c bfi  w9, w10, #16, #13
      7100027610 str  w9, [x8, #0x101c]             Anchor
    */
    inline bool DisplayModePatternFn(u32 *ptr) {
        return _asm::IsOp(*ptr, _asm::op::StrImm32, _asm::field::Rt, _asm::field::Rn, _asm::field::Off4)
            && _asm::Get(*ptr, _asm::field::Off4) == DcDispSyncWidth;
    }

    /* Destructor of an object pool, calls Resize(0). Nothing uses it. */
    /*
      71000aa758 mov  x0, x19
      71000aa75c mov  w1, wzr                       Anchor
      71000aa760 bl   Resize
    */
    inline bool DeadPoolPatternFn(u32 *ptr) {
        constexpr u32 Pattern = _asm::Encode(_asm::op::OrrShifted32, {_asm::field::Rd, 1}, {_asm::field::Rn, _asm::reg::Wzr}, {_asm::field::Rm, _asm::reg::Wzr});
        return ptr[0] == Pattern && _asm::IsOp(ptr[1], _asm::op::Bl, _asm::field::Imm26);
    }

    void Patch(uintptr_t mapped_nso, size_t module_size, size_t text_size, uintptr_t cave, size_t cave_size, uintptr_t nso_address);

}
