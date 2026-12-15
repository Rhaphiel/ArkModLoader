# 原生 C-ABI v2.2 与 C++20 SDK 指南

ArkModLoader 的原生接口采用 **C-ABI `v2.2` (`0x00020002`)**（保持 `v2.0` 兼容，见 `ADR-005`），并提供纯头文件 C++20 封装 **`ark_sdk_cpp`**（`sdk/cpp/ark_sdk.hpp`）。`ArkShadowVTableAPI` v1.2 追加 Around 调用，`ArkHostLifecycleAPI` v1.1 追加场景初始化事件。

## 一、设计要点

1. **独立于内核静态库**：外部原生 Mod 与 8 个第一方扩展仅包含 `sdk/c_api/*.h`（及可选 `sdk/cpp/ark_sdk.hpp`），不静态链接 `ark_fabric`、`ark_loader`、`ark_runtime` 或 `lua54`。
2. **精简核心表 + ModBus 按需导入**：核心表 `ArkHostAPI` 包含 18 个引导方法（日志、版本、沙箱模式、能力检查及 ModBus 导入/导出）；其余 29 张领域表（含 `v2.1` 新增的 `ArkHostJsonAPI` / `ark:json` 与 `ArkShadowVTableAPI` v1.1 `canonical_vtable_of`）通过 `host->import_mod_api(mod_id, api_name, min_version, &export_out)` 按需获取。
3. **结构体版本探测**：每张接口表起始字段为 `uint32_t struct_size` 与 `uint32_t api_version`，调用方可用 `ARK_API_HAS_FIELD(api, Type, field)` 检查可选字段；仓库内由 `sdk/c_api/abi_v2.0.lock.json` 与 `ark_abi_assertions.h` 辅助校验追加式向后兼容性。

---

## 二、原生插件的 3 个导出符号

使用 `-fvisibility=hidden` 编译，仅通过 `ARK_SDK_PLUGIN_EXPORT` 导出以下 3 个 C 函数（可用 `tools/patcher/ark_patcher.py verify-extension` 检查）：

```c
uint32_t ark_mod_min_api_version(void);
bool     ark_mod_init(const ArkHostAPI* host, ArkModContext* ctx, const ArkModMetadata** out_meta);
void     ark_mod_shutdown(void);
```

- `ark_mod_min_api_version()` 返回插件要求的最低 C-ABI 版本，并与 `mod.json` 的 `abi_min` 对齐。依赖 `ark:json` 或 `canonical_vtable_of` 时声明 `2.1`，依赖 Around 或 `subscribe_scene_init` 时声明 `2.2`。
- `ark_mod_init(...)`：保存 `host` 与 `ctx`、输出静态 `ArkModMetadata` 指针、导入所需 ModBus 服务表并注册回调；返回 `false` 时宿主尝试清理已注册资源。
- `ark_mod_shutdown()`：按相反顺序释放订阅、回调与状态。

---

## 三、C++20 `ark_sdk_cpp` 示例

```cpp
#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_ui_tree_api.h"

namespace {
ark::sdk::HostClient g_host;
ark::sdk::ScopedSceneEnterSub g_scene_sub;
ark::sdk::ScopedBinaryEventSub g_judge_sub;
const ArkGameplayAPI* g_gameplay = nullptr;

const ArkModMetadata kMeta{
    "example.native_telemetry",
    "Native Telemetry Sample",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY,
    0,
};
} // namespace

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version() {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkHostAPI* host,
                                        ArkModContext* ctx,
                                        const ArkModMetadata** out_meta) {
    if (!host || !ctx || !out_meta) return false;
    *out_meta = &kMeta;
    g_host.bind(host, ctx);

    g_gameplay = ark::sdk::import_api<ArkGameplayAPI>(
        host, ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME, ARK_GAMEPLAY_API_VERSION);

    g_scene_sub = g_host.on_scene_enter([](const char* scene_name, ArkSceneHandle) {
        if (scene_name && std::string_view(scene_name) == "GameScene") {
            g_host.log(ARK_LOG_INFO, "Entering GameScene!");
        }
    });

    g_judge_sub = g_host.subscribe_binary(
        ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
        [](const ArkModBinaryEvent* ev) {
            const auto* judged = ark::sdk::decode_binary_event<
                ArkGameplayNoteJudgedEvent, ARK_GAMEPLAY_TAG_NOTE_JUDGED>(ev);
            if (!judged) return;
            // 在 GL 主线程读取 judged->delta_ms / judged->judge_type ...
        });

    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown() {
    g_judge_sub.reset();
    g_scene_sub.reset();
    g_gameplay = nullptr;
    g_host.reset();
}
```

---

## 四、向 Lua 暴露原生扩展函数 (`ark:lua_bridge`)

原生扩展无需直接引入 `lua.h`，可通过导入 `ArkHostLuaBridgeAPI`（`"ark"`, `"lua_bridge"`）并注册 `ArkNativeLuaNamespaceSpec` / `ArkNativeLuaFunctionSpec` 数组，将原生函数暴露给 Lua Mod，参数与返回值通过 `ArkValue` 跨 ABI 传递。

---

## 五、C-ABI 接口表参考

- [宿主内核接口表（12 表）](/api/c-abi-host)：`ArkHostAPI`、`ArkShadowVTableAPI`、`ArkDispatchAPI`、`ArkEventV2API`、`ArkHostVfsAPI`、`ArkHostLifecycleAPI`、`ArkHostHookAPI`、`ArkHostBindingAPI`、`ArkHostBindingMetaAPI`、`ArkHostLuaBridgeAPI`、`ArkHostJsonAPI`、`ArkCapabilitiesAPI`
- [运行时服务接口表（12 表）](/api/c-abi-runtime)：玩法、3D 几何、谱面管线、曲库、输入管线、UI 树、图形媒体、平台桥接、离线 WebView UI（`ArkWebViewAPI`）、I18n/主题、运行时综合服务、沙箱网络
- [第一方扩展接口表（7 表）](/api/c-abi-extensions)：动态立绘、搭档技能、剧情/VN、段位/修饰符、回放/Ghost、崩溃诊断、社区自更新
- [领域事件目录（23 事件）](/api/events-catalog)：所有 ModBus 二进制主题、结构标签与线程要求
