# D2R 改写器来源

上游：https://github.com/jhaizhou-ops/d2r-mobile

固定提交：`9f0c25768ac4b231c6f4cb0a9f182ded68d0e7cf`

复制文件：`dm/tools/patch_nso.py`、`dm/verify/structck.py`、
`dm/verify/equiv.py`、`dm/verify/nsoimg.py`。MIT 许可证见同目录 LICENSE。
`call_window.py` 为本工程新增的调用窗口编码器。

本地改动：

1. 识别 `br x18` 跳转表时，向前查看的指令数量从 8 增加到 32。
《王国之泪》v0 的 `main+0x590574` 在地址计算与跳转之间插入了浮点指令，
原来的八条窗口无法读到 `main+0x590550` 的 `adr x18`。
2. 为 `main+0x9c9858: blr x18` 增加两字 C 窗口：重放前一条栈存储，
   保存/恢复借用寄存器，通过 K18 线程槽准备 x30，然后回到原调用位置执行
   `blr x30`。因此原 SP、参数和产生 LR 的 PC 保持一致。检查已知直接分支、
   函数入口、动态定义与相对重定位，拒绝绕过准备字进入第二字的情况。
3. 独占窗口出口表的第一个条目改为默认落空出口 hi，修复两个外部分支窗口
   条件未成立时落入条件成立出口的问题。
4. 结构检查器理解 C 窗口并逐指令核对其模板和出口；无游戏专用宿主门时不要求
   D2R 的 hle.h，涉及宿主门的 CUTS 仍需显式提供已登记接口。
5. 等价检查器在 C 窗口内继续执行原调用位置的 BLR，再比较被调用函数入口状态。
   其余判据保持原有方式；独占访问仍使用原有 deexcl 测试模型。

main/sdk/subsdk0 均已使用本地版本重新生成并完成全量结构和逐站点等价检查。
新增调用方式另有递归、异常目标、负对照与 M4 原生多线程测试；修复的独占窗口
另有未简化的 LDXR/STXR 成功路径与注入失败状态测试。
复现入口：`make verify`，完整范围说明见项目 README 与 claude.md。

`../../runtime/gate.S` adapts the register-preserving `dm_gate` section of
`dm/host/entry.S` from the same pinned upstream commit, under the included MIT
license. The loader and service dispatch are separate TOTK-specific code.

## Pokémon Legends: Z-A additions (the LZA project)

Copied from totk-android `games/totk/third_party/d2r` at `e3c915f`, then:

1. `patch_nso.py` `site_sp`: an x18 site whose destination is sp (`mov sp, x18`, Z-A 2.0.2 `main+0x778f8`) saves its
   scratch pair at the old sp and restores it through a copy of that sp. From nxnative `dm/tools/patch_nso.py`
   `site_sp` (MIT, seedds/nxnative `028a263`), with this rewriter's host-register read.
2. `structck.py` ⑨: a restore through a register that holds the block's entry sp (`add xT, sp, #0` before sp is written)
   counts as the same red-zone slot as the save through sp.

## Mario Kart World 1.8.0 additions (the MKW project, 2026-11-20)

1. `call_window.py` `register_move` / `movable_store` and `structck.py`'s C-window check: the replayed head of a
   `blr x18` window may also be a register move of general registers other than x18, x30 and sp (`mov xD, xS`).
   MKW 1.8.0 main has 11 `blr x18`; 4 of them (main+0x2b5290, +0x2b5324, +0x2b53b8, +0x2b544c) are
   `mov x0, x8 ; blr x18`. Replayed first, the move has the same effect: the window saves the borrowed register (x0)
   after it and restores the moved value before `blr x30`. `equiv.py` runs the original pair against the window and
   needs no change.
2. `equiv.py` emulates unicorn's MAX CPU (`cpu=UC_CPU_ARM64_MAX`). The default model, a Cortex-A72 (ARMv8.0), has
   neither FEAT_LSE (CAS, CASP, SWP, LD<op>) nor FEAT_LRCPC (LDAPR). Switch 1 code (Cortex-A57) never uses them, but
   Switch 2 code does. MKW main had 74 x18 sites of that kind, and each one diverged in every trial with fields
   [0, 6]: both sides stopped on `UC_ERR_EXCEPTION`, the original at the site and the patch block halfway through with
   its borrowed registers live. The patch blocks are correct: a static check and an ARM ARM reference model both
   agree with them.
3. `equiv.py` `cpu_exception`: a CPU exception that the memory hook does not see counts as a fault. The original code
   swallowed it (`except UcError: pass`) and compared the half-run state. Unicorn raises an LSE atomic's alignment
   fault this way, as well as UNDEF, and leaves FAR_EL1 at 0. The fault is recorded as base + offset of the access,
   or as the mnemonic for an instruction that does not access memory. As with an unmapped access, a trial where both
   sides fault compares only that value and is not effective, and a fault on one side is a divergence. An instruction
   the emulator cannot run therefore shows up as a site with no effective trial (FAIL), never as a pass.
4. `equiv.py` `cas_match`: each CAS / CASP site gets a fourth trial in which the memory at [Rn] holds Rs, so the compare
   succeeds and Rt is stored. Random memory practically never matches. Before this, a CAS with x18 as Rt (17 of the
   74 in MKW main) never ran the path that uses x18.
5. `equiv.py` negative control (mutation kind `raw18`, counted in 变异 / 抓到): it builds an extra image in which every
   plain LSE / LRCPC site has its original word put back in the patch block, i.e. a rewriter that left an x18 field
   unsubstituted. Every one of these sites must diverge. MKW: main 74/74, sdk 32/32, subsdk0 1/1, subsdk1 1/1. A
   hand-made control was also run on a copy of main with four atomic blocks broken in four different ways: the
   substitution undone on `casal w2, w18, [x1]`, the slot write-back dropped on `ldadd w13, w18, [x17]`, the width
   narrowed on `ldapr x18, [x16]`, and the slot pointer used as the base of `casal w1, w17, [x18]`. All four were
   reported as DIFF; without item 4 the first one passed.
6. `equiv.py` mutation self-check: `prfm` / `prfum` sites take only the exit+4 mutation, and a hint site without an
   exit b is not drawn. A prefetch changes no register, memory or flag and raises no synchronous exception (QEMU runs
   it as a nop), so a nop mutation of such a site cannot be observed. MKW main's 4 MUTMISS were all of this kind.

With items 2-6 the four MKW modules pass `equiv` (seed 1, min-eff 2, max-extra 16), and `patch_nso.py` and
`structck.py` are unchanged. These items are generic: they apply equally to OoT and Z-A if their rewrites run
`equiv.py`.

Samurai Warriors 5 (2026-12-03): `patch_nso.py`'s `br x18` jump-table reader takes the index register of
`add x18, x18, <idx>, lsl #2` through capstone's register name, which is `fp` for x29 (`lr` for x30), so `num()` gave
None and main+0x1cdd88 (`adr x18` / `ldrb w29, [x12, x10]` / `add x18, x18, x29, lsl #2`) stopped the rewrite with
"jump table". That one read now maps the two aliases; `num()` itself is unchanged, so the other games' rewrites (which
had no such table: they would have stopped at the same assertion) are unaffected.

Samurai Warriors 5 (2026-12-03), `equiv.py` mutation self-check: a mutated site keeps drawing extra trials (up to
`--max-extra`) until it diverges. SW5 main's one MUTMISS was a nop mutation of `csel x18, x14, x18, hi`
(main+0x101a754): its false path leaves x18 as it is, so a nop is only seen when `hi` holds (about one random state in
four) and the 3 trials drawn missed it. This makes the control more sensitive; the equivalence check (mutated == 0)
draws exactly as before.
