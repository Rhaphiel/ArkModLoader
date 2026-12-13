#include "ark/core/aot_static_bridge.hpp"
#include "support/test_assert.hpp"

void test_aot_static_bridge() {
    using namespace ark::core;

    struct LegacyBlob {
        ArkStaticBridgeHeaderV1 header{};
        ArkStaticGateEntry gate{};
    } legacy;
    legacy.header.magic = kStaticBridgeMagic;
    legacy.header.version = kStaticBridgeLegacyVersion;
    legacy.header.header_size = sizeof(legacy.header);
    legacy.header.gate_count = 1;
    legacy.header.gate_offset = offsetof(LegacyBlob, gate);
    legacy.header.text_rva = 0x4000;
    legacy.header.text_size = 0x4000;
    legacy.header.target_uuid[0] = 1;
    legacy.gate = {0, 0x100, 1, 2};

    constexpr uintptr_t kBase = 0x10000;
    StaticBridgeTable table;
    ARK_CHECK(table.bind(kBase, &legacy, sizeof(legacy), "01000000000000000000000000000000", kStaticBridgeMachO));
    ARK_CHECK(table.version() == 1 && table.platform() == kStaticBridgeMachO);
    const CodeWordChange change{kBase + 0x100, 1, 2};
    ARK_CHECK(table.replace_code_words(std::span{&change, 1u}));
    ARK_CHECK(table.read_effective_code_word(change.address) == 2);
    ARK_CHECK(!table.bind(kBase, &legacy, sizeof(legacy), "02000000000000000000000000000000", kStaticBridgeMachO));
    ARK_CHECK(!table.valid());

    struct ElfBlob {
        ArkStaticBridgeHeader header{};
        ArkStaticImmEntry imm{};
    } elf;
    elf.header.magic = kStaticBridgeMagic;
    elf.header.version = kStaticBridgeVersion;
    elf.header.header_size = sizeof(elf.header);
    elf.header.bridge_flags = kStaticBridgeElf;
    elf.header.imm_count = 1;
    elf.header.imm_offset = offsetof(ElfBlob, imm);
    elf.header.text_rva = 0x4000;
    elf.header.text_size = 0x4000;
    elf.header.target_build_id_len = 20;
    elf.header.target_build_id[19] = 0xAB;
    elf.imm = {0, 0x100, 0x52800020, static_cast<uint32_t>(StaticImmKind::MovzW)};
    constexpr std::string_view kBuildId = "00000000000000000000000000000000000000ab";
    ARK_CHECK(table.bind(kBase, &elf, sizeof(elf), kBuildId, kStaticBridgeElf));
    const CodeWordChange imm{kBase + 0x100, 0x52800020, 0x52800080};
    ARK_CHECK(table.replace_code_words(std::span{&imm, 1u}));
    ARK_CHECK(elf.imm.delta == 3 && table.read_effective_code_word(imm.address) == imm.replacement);
    ARK_CHECK(!table.bind(kBase, &elf, sizeof(elf), kBuildId, kStaticBridgeMachO));
    elf.header.imm_offset = sizeof(ArkStaticBridgeHeaderV1);
    ARK_CHECK(!table.bind(kBase, &elf, sizeof(elf), kBuildId, kStaticBridgeElf));

    // Mach-O v2 + AOT Static VTable Bridge extension (header_size == 88)
    struct VTableBlob {
        ArkStaticBridgeHeader header{};
        ArkStaticVTableBridgeExt vtable_ext{};
        ArkStaticVTableEntry vtables[2]{};
    } vt_blob;
    vt_blob.header.magic = kStaticBridgeMagic;
    vt_blob.header.version = kStaticBridgeVersion;
    vt_blob.header.header_size = kStaticBridgeHeaderWithVTableSize;
    vt_blob.header.bridge_flags = kStaticBridgeMachO;
    vt_blob.header.text_rva = 0x8000;
    vt_blob.header.text_size = 0x4000;
    vt_blob.header.target_build_id_len = 16;
    vt_blob.header.target_build_id[0] = 0xDE;
    vt_blob.header.target_build_id[15] = 0xEF;
    vt_blob.vtable_ext.vtable_offset = offsetof(VTableBlob, vtables);
    vt_blob.vtable_ext.vtable_count = 2;
    vt_blob.vtables[0] = {0, 0x2000, 0x100};
    vt_blob.vtables[1] = {0, 0x2008, 0x140};

    constexpr std::string_view kIosUuid = "de0000000000000000000000000000ef";
    ARK_CHECK(table.bind(kBase, &vt_blob, sizeof(vt_blob), kIosUuid, kStaticBridgeMachO));
    ARK_CHECK(table.vtable_count() == 2u);
    ARK_CHECK(table.covers_vtable_slot(kBase + 0x2000));
    ARK_CHECK(table.covers_vtable_slot(kBase + 0x2008));
    ARK_CHECK(!table.covers_vtable_slot(kBase + 0x2004));
    ARK_CHECK(!table.covers_vtable_slot(kBase + 0x2010));
    ARK_CHECK(table.read_pristine_vtable_slot(kBase + 0x2000) == kBase + 0x100);
    ARK_CHECK(table.read_pristine_vtable_slot(kBase + 0x2008) == kBase + 0x140);

    auto** fake_slot = reinterpret_cast<void**>(kBase + 0x2000);
    void* detour1 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x300000));
    void* detour2 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x400000));
    auto orig = table.install_vtable_slot(fake_slot, detour1);
    ARK_CHECK(orig.has_value() && *orig == reinterpret_cast<void*>(kBase + 0x100));
    ARK_CHECK(vt_blob.vtables[0].detour_fn_ptr == reinterpret_cast<uintptr_t>(detour1));
    ARK_CHECK(table.patch_vtable_slot(fake_slot, detour2));
    ARK_CHECK(vt_blob.vtables[0].detour_fn_ptr == reinterpret_cast<uintptr_t>(detour2));
    ARK_CHECK(table.clear_vtable_slot(fake_slot));
    ARK_CHECK(vt_blob.vtables[0].detour_fn_ptr == 0u);

    // Reject misaligned slot_rva and duplicate slot_rva
    vt_blob.vtables[1].slot_rva = 0x2004;
    ARK_CHECK(!table.bind(kBase, &vt_blob, sizeof(vt_blob), kIosUuid, kStaticBridgeMachO));
    vt_blob.vtables[1].slot_rva = 0x2000;
    ARK_CHECK(!table.bind(kBase, &vt_blob, sizeof(vt_blob), kIosUuid, kStaticBridgeMachO));
}

ARK_REGISTER_TEST(binding_profiles, test_aot_static_bridge);
