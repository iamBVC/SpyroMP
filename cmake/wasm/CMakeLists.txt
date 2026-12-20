# cmake/wasm/CMakeLists.txt — the wasm32 half of the native build.
#
# Configured by the top-level CMakeLists.txt as an ExternalProject with the
# wasi-sdk toolchain file; never configure it directly. Produces spyro.wasm:
# the game C (src/main, src/overlays, src/native/game), the translated
# hand-written asm (src/native/handasm), PsyZ core and the wasm-side runtime
# (src/native/wasm, including the disc-free stub scene).
#
# The module is position-independent (-fPIC, -pie) so undefined game globals
# become GOT.mem imports that the host resolves to PS1 addresses
# (spyrotool got-table). No libc is linked: wasi-libc's libc.a is not PIC; the
# module carries its own (src/native/wasm/libc.c). Headers still come from the
# wasi sysroot.

cmake_minimum_required(VERSION 3.21)
project(spyromp_wasm C)

if(NOT SPYROMP_ROOT)
  message(FATAL_ERROR "configure the top-level project, not cmake/wasm")
endif()
set(ROOT ${SPYROMP_ROOT})
set(PSYZ_ROOT ${ROOT}/third_party/psyz)
set(PSYZ ${PSYZ_ROOT}/psyz)

# --no-wasm-opt: clang otherwise runs any wasm-opt it finds on PATH after
# linking, which makes the output depend on the machine and strips the name
# section. The host compiler optimizes the wasm2c output anyway.
set(PIC_LINK
    --no-wasm-opt -nostdlib -Wl,--no-entry -Wl,--experimental-pic -Wl,-pie
    -Wl,--unresolved-symbols=import-dynamic -Wl,--import-memory
    -Wl,--export=__wasm_call_ctors -Wl,--export=__wasm_apply_data_relocs)

# PsyZ core (the PSY-Q SDK reimplementation): platform-independent parts.
add_library(psyz_core OBJECT
    ${PSYZ_ROOT}/decomp/src/libc2/rand.c
    ${PSYZ_ROOT}/decomp/src/libcard/card.c
    ${PSYZ_ROOT}/decomp/src/libcard/init.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_002.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_003.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_004.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_005.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_007.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_008.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_009.c
    ${PSYZ_ROOT}/decomp/src/libcd/c_010.c
    ${PSYZ_ROOT}/decomp/src/libcd/cdread2.c
    ${PSYZ_ROOT}/decomp/src/libcd/cdrom.c
    ${PSYZ_ROOT}/decomp/src/libcd/iso9660.c
    ${PSYZ_ROOT}/decomp/src/libcd/sys.c
    ${PSYZ_ROOT}/decomp/src/libcd/toc.c
    ${PSYZ_ROOT}/decomp/src/libcd/type.c
    ${PSYZ_ROOT}/decomp/src/libgpu/ext.c
    ${PSYZ_ROOT}/decomp/src/libgpu/font.c
    ${PSYZ_ROOT}/decomp/src/libgpu/otag.c
    ${PSYZ_ROOT}/decomp/src/libgpu/prim.c
    ${PSYZ_ROOT}/decomp/src/libgpu/sys.c
    ${PSYZ_ROOT}/decomp/src/libgpu/tmd.c
    ${PSYZ_ROOT}/decomp/src/libgs/gs_002.c
    ${PSYZ_ROOT}/decomp/src/libgs/gs_003.c
    ${PSYZ_ROOT}/decomp/src/libgte/geo_03.c
    ${PSYZ_ROOT}/decomp/src/libgte/msc02.c
    ${PSYZ_ROOT}/decomp/src/libgte/ratan.c
    ${PSYZ_ROOT}/decomp/src/libgte/sqrtbl.c
    ${PSYZ_ROOT}/decomp/src/libpress/libpress.c
    ${PSYZ_ROOT}/decomp/src/libsnd/cres.c
    ${PSYZ_ROOT}/decomp/src/libsnd/decres.c
    ${PSYZ_ROOT}/decomp/src/libsnd/miditime.c
    ${PSYZ_ROOT}/decomp/src/libsnd/pause.c
    ${PSYZ_ROOT}/decomp/src/libsnd/play.c
    ${PSYZ_ROOT}/decomp/src/libsnd/playmode.c
    ${PSYZ_ROOT}/decomp/src/libsnd/replay.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sepinit.c
    ${PSYZ_ROOT}/decomp/src/libsnd/seqinit.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sscall.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssclose.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sscres.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssend.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssinit.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssinit_c.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssinit_h.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssloop.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssopenp.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssopenpj.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssopenq.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssopenqj.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssplay.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssquit.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sssattr.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sssmv.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssstart.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssstop.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sssv.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sstable.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sstick.c
    ${PSYZ_ROOT}/decomp/src/libsnd/sstickcb.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ssvol.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_ako.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_autop.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_cadsr.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_gpa.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_gva.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_key.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_keyv.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_rdel.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_rdep.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_rev.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_roff.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_ron.c
    ${PSYZ_ROOT}/decomp/src/libsnd/ut_vvol.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_aloc1.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_aloc2.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_autop.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_doff.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_f.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_g.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_init.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_n2p.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_noff.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_nowof.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_nowon.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_seq.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vm_vsu.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vol.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_mono.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_srv.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_vab.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_vh.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_vtb.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_vtbp.c
    ${PSYZ_ROOT}/decomp/src/libsnd/vs_vtc.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_cb.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_crwa.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_dcb.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_f.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_gks.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_grmp.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_gtm.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_gva.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_gvv.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_i.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_ih.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_ini.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_it.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_itc.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_f.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_init.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_int.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_m.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_util.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_m_wsa.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_n2p.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_q.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_r.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_rmp.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sav.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sca.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_si.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sia.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sic.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sk.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_snc.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_snv.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_splv.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sr.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sra.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_srd.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_srmp.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_srv.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_stc.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_stm.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_stsa.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_sva.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svara.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svdr.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svlsa.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svp.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svrra.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svsa.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svsl.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svsra.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_svv.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_w.c
    ${PSYZ_ROOT}/decomp/src/libspu/s_wp.c
    ${PSYZ_ROOT}/decomp/src/libspu/spu.c
    ${PSYZ_ROOT}/decomp/src/libspu/sr_gaks.c
    ${PSYZ_ROOT}/decomp/src/libspu/sr_sv.c
    ${PSYZ_ROOT}/psyz/src/platform/psyz.c
    ${PSYZ_ROOT}/psyz/src/psyz/dma.c
    ${PSYZ_ROOT}/psyz/src/psyz/kernel.c
    ${PSYZ_ROOT}/psyz/src/psyz/libapi.c
    ${PSYZ_ROOT}/psyz/src/psyz/libcard.c
    ${PSYZ_ROOT}/psyz/src/psyz/libcd.c
    ${PSYZ_ROOT}/psyz/src/psyz/libetc.c
    ${PSYZ_ROOT}/psyz/src/psyz/libgpu.c
    ${PSYZ_ROOT}/psyz/src/psyz/libgs.c
    ${PSYZ_ROOT}/psyz/src/psyz/libgte.c
    ${PSYZ_ROOT}/psyz/src/psyz/libgte_sw_sqrt.c
    ${PSYZ_ROOT}/psyz/src/psyz/libsn.c
    ${PSYZ_ROOT}/psyz/src/psyz/libsnd.c
    ${PSYZ_ROOT}/psyz/src/psyz/libspu.c
    ${PSYZ_ROOT}/psyz/src/psyz/mdec.c
    ${PSYZ_ROOT}/psyz/src/psyz/psyz_spu.c
    ${PSYZ_ROOT}/psyz/src/psyz/vlc.c)
target_compile_options(psyz_core PRIVATE -O2 -fPIC -Wno-everything)
target_compile_definitions(psyz_core PUBLIC __psyz PRIVATE _FILE_OFFSET_BITS=64)
target_include_directories(psyz_core PUBLIC ${PSYZ}/include PRIVATE ${PSYZ}/src)
set_target_properties(psyz_core PROPERTIES C_STANDARD 11)
# Calls whose declaration in the calling file differs from PsyZ's definition
# go through an adapter with the caller's signature (src/native/wasm/
# psyz_fixups.c): wasm traps on a mismatched call.
set_source_files_properties(${PSYZ_ROOT}/decomp/src/libspu/s_crwa.c PROPERTIES
    COMPILE_DEFINITIONS "WaitEvent=PsyzFix_WaitEvent")
set_source_files_properties(${PSYZ_ROOT}/decomp/src/libcard/init.c PROPERTIES
    COMPILE_DEFINITIONS "StartCARD2=PsyzFix_StartCARD2;StopCARD2=PsyzFix_StopCARD2")
set_source_files_properties(${PSYZ_ROOT}/decomp/src/libcd/sys.c PROPERTIES
    COMPILE_DEFINITIONS "CD_datasync=PsyzFix_CD_datasync;CD_getsector2=PsyzFix_CD_getsector2")

# The wasm-side runtime: libc, the PsyZ platform bridge, the SDK shim and
# libmcrd (memcard.c), the entry points (game_main.c; stub_main.c, the
# disc-free smoke test).
add_library(native_runtime OBJECT
    ${ROOT}/src/native/wasm/libc.c
    ${ROOT}/src/native/wasm/psyz_bridge.c
    ${ROOT}/src/native/wasm/sdk_shim.c
    ${ROOT}/src/native/wasm/shim_helpers.c
    ${ROOT}/src/native/wasm/memcard.c
    ${ROOT}/src/native/wasm/psyz_fixups.c
    ${ROOT}/src/native/wasm/game_main.c
    ${ROOT}/src/native/wasm/stub_main.c)
target_compile_options(native_runtime PRIVATE -O2 -fPIC -Wall -Wno-macro-redefined)
target_link_libraries(native_runtime PRIVATE psyz_core)
target_include_directories(native_runtime PRIVATE ${ROOT}/src/native/wasm)
set_target_properties(native_runtime PROPERTIES C_STANDARD 11)

# Game C. ILP32 matches the PS1 data model; -DM2CTX blanks INCLUDE_ASM /
# SDATA; __psyz selects the native side of include/port.h and match_asm.h.
# -fwrapv / -fno-strict-aliasing: the original compiler did neither
# optimization, and the C relies on that.
# Left out: files whose PS1 C is register tricks with no native meaning
# (src/native/game holds their replacements) and the overlays' OverlayEnd
# markers (natively their address is a GOT.mem import like any other).
file(GLOB_RECURSE game_sources CONFIGURE_DEPENDS ${ROOT}/src/main/*.c ${ROOT}/src/overlays/*.c)
list(FILTER game_sources EXCLUDE REGEX "/src/main/render/(ot|static_regs)\\.c$")
list(FILTER game_sources EXCLUDE REGEX "/src/overlays/[^/]+/overlay_end\\.c$")
file(GLOB_RECURSE native_game_sources CONFIGURE_DEPENDS ${ROOT}/src/native/game/*.c)
add_library(game_c OBJECT ${game_sources} ${native_game_sources})
target_compile_options(game_c PRIVATE
    -O2 -fPIC -std=gnu89 -nostdinc -funsigned-char -fno-strict-aliasing
    -fwrapv -Wno-everything -Werror=implicit-function-declaration
    -include ${ROOT}/src/native/wasm/game_prelude.h)
target_compile_definitions(game_c PRIVATE M2CTX __psyz)
target_include_directories(game_c PRIVATE ${ROOT}/include ${ROOT}/asm)

# The hand-written asm, translated to C.
file(GLOB handasm_sources CONFIGURE_DEPENDS ${ROOT}/src/native/handasm/*.c)
add_library(handasm OBJECT ${handasm_sources})
target_compile_options(handasm PRIVATE -O2 -fPIC -fwrapv -fno-strict-aliasing -Wno-everything)
target_compile_definitions(handasm PRIVATE __psyz)
target_include_directories(handasm PRIVATE ${ROOT}/src/native/handasm ${ROOT}/include)

add_executable(spyro
    $<TARGET_OBJECTS:psyz_core> $<TARGET_OBJECTS:native_runtime>
    $<TARGET_OBJECTS:game_c> $<TARGET_OBJECTS:handasm>)
# Every call must resolve: an unresolved function would become an import the
# host does not provide, and a call through a mismatched signature traps.
target_link_options(spyro PRIVATE ${PIC_LINK} -Wl,--fatal-warnings)
set_target_properties(spyro PROPERTIES LINKER_LANGUAGE C SUFFIX .wasm)
