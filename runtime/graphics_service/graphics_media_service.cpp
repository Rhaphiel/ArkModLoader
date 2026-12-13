#include "ark/core/trampoline_slot_pool.hpp"
#include "host/generated/ark_graphics_media_api.generated.hpp"
#include "graphics_service/graphics_media_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

static_assert(sizeof(ArkQuadVertex3D) == 24, "ArkQuadVertex3D must match Cocos2d-x V3F_C4B_T2F (24B)");

namespace {

using ShaderCreateFn     = void* (*)(void* cache, const char* fsh_src, bool with_vsh, bool flag);
using ShaderCacheInstFn  = void* (*)();
using ShaderCacheFindFn  = void* (*)(void* cache, const bindings::GameStdString* key);
using NodeShaderStateFn  = void* (*)(void* node);
using ShaderSetFloatFn   = void (*)(void* state, const bindings::GameStdString* name, float val);
using ShaderSetVec2Fn    = void (*)(void* state, const bindings::GameStdString* name, const float* v2);
using ShaderSetVec4Fn    = void (*)(void* state, const bindings::GameStdString* name, const float* v4);
using ShaderSetTexFn     = void (*)(void* state, const bindings::GameStdString* name, void* tex);
using ShaderRefreshFn    = void (*)(void* program);
using DirectorInstFn     = void* (*)();
using TexCacheGetFn      = void* (*)(void* director);
using TexCacheLoadFn     = void* (*)(void* cache, const bindings::GameStdString* path);
using ScreenFxCreateFn   = void* (*)(uint32_t kind, uint32_t flags);
using RefRetainFn        = void (*)(void* ref);
using RefReleaseFn       = void (*)(void* ref);
using VideoFactoryFn     = void* (*)(const bindings::GameStdString* resource_id, int32_t offset_ms);
using TrackDisplayHideFn = void (*)(void* track_layer);
using TrackDisplayShowFn = void (*)(void* track_layer, int32_t mode);
using TrackInfoMaskFn    = void (*)(void* ui_layer, bool masked);
using UiGroupOpacityFn   = void (*)(void* node, uint8_t opacity);
using GameplayFxRootFn   = void* (*)(void* game_scene);

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

} // namespace

GraphicsMediaService::GraphicsMediaService(IUiBridgePort* ui,
                                           IGameplayPort* gameplay,
                                           core::ILogger* logger)
    : ui_(ui), gameplay_(gameplay), logger_(logger) {
    init_exported_api_table();
}

GraphicsMediaService::~GraphicsMediaService() {
    unbind();
}

void GraphicsMediaService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "GraphicsMedia", msg);
}

GraphicsMediaSignatureStatus GraphicsMediaService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::GraphicsMediaSignatures;
    using R = bindings::GameplayRewindSignatures;
    core::SignatureResolver sig(image);

    GraphicsMediaSignatureStatus st{};
    st.shader_core_ok = sig.verify_entry(S::kGLProgramCreate).has_value() &&
                        sig.verify_entry(S::kShaderCacheInstance).has_value() &&
                        sig.verify_entry(S::kShaderCacheFind).has_value() &&
                        sig.verify_entry(S::kNodeShaderState).has_value() &&
                        sig.verify_entry(S::kShaderRefresh).has_value();
    st.shader_uniforms_ok = sig.verify_entry(S::kShaderSetFloat).has_value() &&
                            sig.verify_entry(S::kShaderSetVec2).has_value() &&
                            sig.verify_entry(S::kShaderSetVec4).has_value() &&
                            sig.verify_entry(S::kShaderSetTexture).has_value();
    st.texture_cache_ok = sig.verify_entry(R::kDirectorGetInstance).has_value() &&
                          sig.verify_entry(S::kTextureCacheGet).has_value() &&
                          sig.verify_entry(S::kTextureCacheLoad).has_value();
    st.screen_fx_host_ok = sig.verify_entry(S::kScreenFxHostCreate).has_value();
    st.video_factory_ok = sig.verify_entry(S::kVideoFactory).has_value();
    st.presentation_controls_ok = sig.verify_entry(S::kTrackDisplayHide).has_value() &&
                                  sig.verify_entry(S::kTrackDisplayShow).has_value() &&
                                  sig.verify_entry(S::kTrackInfoMask).has_value() &&
                                  sig.verify_entry(S::kUiGroupOpacity).has_value() &&
                                  sig.verify_entry(S::kGameplayEffectRoot).has_value();
    return st;
}

void GraphicsMediaService::init_exported_api_table() {
    const auto graphics_media_is_ready = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->is_ready();
    };
    const auto graphics_media_compile_shader_source = [](const char* key, const char* src) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && src && svc->compile_shader_source(key, src);
    };
    const auto graphics_media_apply_shader_to_node = [](void* node, const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && key && svc->apply_shader_to_raw_node(node, key);
    };
    const auto graphics_media_apply_screen_shader = [](const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && svc->apply_screen_shader(key);
    };
    const auto graphics_media_clear_screen_shader = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->clear_screen_shader();
    };
    const auto graphics_media_set_node_uniform_float = [](void* node, const char* u, float v) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_float(node, u, v);
    };
    const auto graphics_media_set_node_uniform_vec2 = [](void* node, const char* u, float x, float y) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_vec2(node, u, x, y);
    };
    const auto graphics_media_set_node_uniform_vec4 = [](void* node, const char* u,
                                             float x, float y, float z, float w) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_vec4(node, u, x, y, z, w);
    };
    const auto graphics_media_set_node_uniform_texture = [](void* node, const char* u, const char* path) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && path && svc->set_node_uniform_texture(node, u, path);
    };
    const auto graphics_media_set_screen_uniform_float = [](const char* u, float v) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_float(u, v);
    };
    const auto graphics_media_set_screen_uniform_vec2 = [](const char* u, float x, float y) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_vec2(u, x, y);
    };
    const auto graphics_media_set_screen_uniform_vec4 = [](const char* u, float x, float y, float z, float w) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_vec4(u, x, y, z, w);
    };
    const auto graphics_media_set_screen_uniform_texture = [](const char* u, const char* path) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && path && svc->set_screen_uniform_texture(u, path);
    };
    const auto graphics_media_set_sprite_quad_vertices = [](void* sp, const ArkQuadVertex3D verts[4]) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && sp && verts && svc->set_sprite_quad_vertices(sp, verts);
    };
    const auto graphics_media_get_sprite_quad_vertices = [](void* sp, ArkQuadVertex3D out[4]) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && sp && out && svc->get_sprite_quad_vertices(sp, out);
    };
    const auto graphics_media_play_video = [](const char* res_id, int32_t offset_ms) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && res_id && svc->play_video(res_id, offset_ms);
    };
    const auto graphics_media_set_track_display = [](bool vis) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->set_track_display(vis);
    };
    const auto graphics_media_mask_song_info = [](bool masked) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->mask_song_info(masked);
    };
    const auto graphics_media_set_ui_group_opacity = [](void* node, uint8_t op) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && svc->set_ui_group_opacity_raw(node, op);
    };
    const auto graphics_media_register_render_pass = [](const char* mod, ArkRenderPassStage st,
                                            int32_t prio, ArkRenderPassFn fn, void* ud) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return (svc && mod) ? svc->register_render_pass(mod, st, prio, fn, ud) : 0;
    };
    const auto graphics_media_unregister_render_pass = [](const char* mod, uint64_t h) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && mod && svc->unregister_render_pass(mod, h);
    };
    const auto graphics_media_unregister_mod = [](const char* mod) {
        if (auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get(); svc && mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto graphics_media_play_video_on_node = [](const char* mod_id, uint64_t parent_handle,
                                          const char* resource_id, int32_t offset_ms,
                                          int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        if (!svc || !mod_id || !mod_id[0] || !resource_id || !resource_id[0]) return kInvalidNodeHandle;
        return svc->play_video_on_node(mod_id, parent_handle, resource_id, offset_ms, z_order);
    };
    const auto graphics_media_apply_shader_to_handle = [](uint64_t node_handle, const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && node_handle != kInvalidNodeHandle && svc->apply_shader_to_handle(node_handle, key);
    };
    const auto graphics_media_get_capabilities_status = [](bool* out_video_ready, bool* out_shader_ready) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        if (!svc) return false;
        const auto st = svc->status();
        if (out_video_ready) *out_video_ready = st.video_ready;
        if (out_shader_ready) *out_shader_ready = st.shader_ready;
        return true;
    };

    exported_api_ = idl::make_ArkGraphicsMediaAPI(
        graphics_media_is_ready,
        graphics_media_compile_shader_source,
        graphics_media_apply_shader_to_node,
        graphics_media_apply_screen_shader,
        graphics_media_clear_screen_shader,
        graphics_media_set_node_uniform_float,
        graphics_media_set_node_uniform_vec2,
        graphics_media_set_node_uniform_vec4,
        graphics_media_set_node_uniform_texture,
        graphics_media_set_screen_uniform_float,
        graphics_media_set_screen_uniform_vec2,
        graphics_media_set_screen_uniform_vec4,
        graphics_media_set_screen_uniform_texture,
        graphics_media_set_sprite_quad_vertices,
        graphics_media_get_sprite_quad_vertices,
        graphics_media_play_video,
        graphics_media_set_track_display,
        graphics_media_mask_song_info,
        graphics_media_set_ui_group_opacity,
        graphics_media_register_render_pass,
        graphics_media_unregister_render_pass,
        graphics_media_unregister_mod,
        graphics_media_play_video_on_node,
        graphics_media_apply_shader_to_handle,
        graphics_media_get_capabilities_status);
}

bool GraphicsMediaService::bind_host(const core::IBinaryImage& image,
                                     core::ModBus* mod_bus,
                                     const core::RttiResolver* rtti) {
    bindings_.set_from_image(image);
    using S = bindings::GraphicsMediaSignatures;
    using R = bindings::GameplayRewindSignatures;
    using H = bindings::GameplayHotRebuildSignatures;
    core::SignatureResolver sig(image);
    auto v = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    shader_create_addr_        = v(S::kGLProgramCreate);
    shader_cache_inst_addr_    = v(S::kShaderCacheInstance);
    shader_cache_find_addr_    = v(S::kShaderCacheFind);
    node_shader_state_addr_    = v(S::kNodeShaderState);
    shader_set_float_addr_     = v(S::kShaderSetFloat);
    shader_set_vec2_addr_      = v(S::kShaderSetVec2);
    shader_set_vec4_addr_      = v(S::kShaderSetVec4);
    shader_set_tex_addr_       = v(S::kShaderSetTexture);
    shader_refresh_addr_       = v(S::kShaderRefresh);
    director_inst_addr_        = v(R::kDirectorGetInstance);
    tex_cache_get_addr_        = v(S::kTextureCacheGet);
    tex_cache_load_addr_       = v(S::kTextureCacheLoad);
    screen_fx_host_create_addr_= v(S::kScreenFxHostCreate);
    ref_retain_addr_           = v(H::kRefRetain);
    ref_release_addr_          = v(H::kRefRelease);
    video_factory_addr_        = v(S::kVideoFactory);
    track_display_hide_addr_   = v(S::kTrackDisplayHide);
    track_display_show_addr_   = v(S::kTrackDisplayShow);
    track_info_mask_addr_      = v(S::kTrackInfoMask);
    ui_group_opacity_addr_     = v(S::kUiGroupOpacity);
    gameplay_effect_root_addr_ = v(S::kGameplayEffectRoot);
    if (rtti) {
        if (const auto* sp = rtti->find_class("N7cocos2d6SpriteE")) sprite_vt_ = sp->vtable_vaddr;
        if (const auto* ds = rtti->find_class("DeformableSprite")) deformable_sprite_vt_ = ds->vtable_vaddr;
    }

    bound_ = (shader_create_addr_ != 0 && node_shader_state_addr_ != 0) ||
             (video_factory_addr_ != 0) || (ui_group_opacity_addr_ != 0);

    active_guard_.bind(this);
    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }

    log(ARK_LOG_INFO,
        "Bound GraphicsMediaService: shaders=" +
            std::string(shader_create_addr_ ? "1" : "0") +
            " screen_fx=" + (screen_fx_host_create_addr_ ? "1" : "0") +
            " video=" + (video_factory_addr_ ? "1" : "0") +
            " presentation=" + (ui_group_opacity_addr_ ? "1" : "0"));
    return bound_;
}

void GraphicsMediaService::unbind() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
    bound_ = false;
    std::vector<void*> to_release;
    {
        std::lock_guard lock(mutex_);
        if (ref_release_addr_) {
            for (const auto& [_, prog] : compiled_programs_) {
                if (prog) to_release.push_back(prog);
            }
        }
        compiled_programs_.clear();
        shader_sources_.clear();
        active_screen_shader_key_.clear();
        render_passes_.clear();
    }
    if (ref_release_addr_) {
        for (void* prog : to_release) {
            reinterpret_cast<RefReleaseFn>(ref_release_addr_)(prog);
        }
    }
}

GraphicsMediaStatus GraphicsMediaService::status() const {
    std::lock_guard lock(mutex_);
    GraphicsMediaStatus st{};
    st.bound = bound_;
    st.shader_ready = (shader_create_addr_ != 0 && shader_cache_inst_addr_ != 0 && node_shader_state_addr_ != 0);
    st.screen_fx_ready = st.shader_ready && screen_fx_host_create_addr_ != 0;
    st.video_ready = (video_factory_addr_ != 0);
    st.presentation_ready = (ui_group_opacity_addr_ != 0 && track_info_mask_addr_ != 0);
    st.compiled_shader_count = shader_sources_.size();
    st.render_pass_count = render_passes_.size();
    return st;
}

void GraphicsMediaService::set_asset_reader(AssetReader reader) {
    std::lock_guard lock(mutex_);
    asset_reader_ = std::move(reader);
}

bool GraphicsMediaService::compile_shader_source(std::string_view key, std::string_view fragment_source) {
    if (key.empty() || fragment_source.empty()) return false;
    {
        std::lock_guard lock(mutex_);
        shader_sources_[std::string(key)] = std::string(fragment_source);
    }
    if (!shader_create_addr_ || !shader_cache_inst_addr_) {
        // Record source on host/non-native environments cleanly
        return true;
    }

    void* cache = reinterpret_cast<ShaderCacheInstFn>(shader_cache_inst_addr_)();
    if (!cache) return false;
    std::string src_owned(fragment_source);
    void* program = reinterpret_cast<ShaderCreateFn>(shader_create_addr_)(
        cache, src_owned.c_str(), true, false);
    if (!program) {
        log(ARK_LOG_WARN, "Dynamic GLSL shader compile failed for key '" + std::string(key) + "'");
        return false;
    }
    if (ref_retain_addr_) {
        reinterpret_cast<RefRetainFn>(ref_retain_addr_)(program);
    }
    void* prev_program = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto it = compiled_programs_.find(std::string(key));
        if (it != compiled_programs_.end() && it->second != program) {
            prev_program = it->second;
        }
        compiled_programs_[std::string(key)] = program;
    }
    if (prev_program && ref_release_addr_) {
        reinterpret_cast<RefReleaseFn>(ref_release_addr_)(prev_program);
    }
    return true;
}

bool GraphicsMediaService::compile_shader_file(std::string_view key, std::string_view vfs_path) {
    if (key.empty() || vfs_path.empty()) return false;
    AssetReader reader;
    {
        std::lock_guard lock(mutex_);
        reader = asset_reader_;
    }
    if (!reader) return false;
    auto src = reader(vfs_path);
    if (!src || src->empty()) return false;
    return compile_shader_source(key, *src);
}

void* GraphicsMediaService::resolve_shader_program(std::string_view key) {
    if (key.empty()) return nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = compiled_programs_.find(std::string(key)); it != compiled_programs_.end()) {
            return it->second;
        }
    }
    if (shader_cache_inst_addr_ && shader_cache_find_addr_) {
        void* cache = reinterpret_cast<ShaderCacheInstFn>(shader_cache_inst_addr_)();
        if (cache) {
            StackGameString gs(key);
            return reinterpret_cast<ShaderCacheFindFn>(shader_cache_find_addr_)(cache, gs.ptr());
        }
    }
    return nullptr;
}

void* GraphicsMediaService::load_texture_2d(std::string_view vfs_path) {
    if (vfs_path.empty() || !director_inst_addr_ || !tex_cache_get_addr_ || !tex_cache_load_addr_) {
        return nullptr;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return nullptr;
    void* tex_cache = reinterpret_cast<TexCacheGetFn>(tex_cache_get_addr_)(director);
    if (!tex_cache) return nullptr;
    StackGameString gs(vfs_path);
    return reinterpret_cast<TexCacheLoadFn>(tex_cache_load_addr_)(tex_cache, gs.ptr());
}

bool GraphicsMediaService::apply_shader_to_raw_node(void* cocos_node, std::string_view key) {
    if (!cocos_node || key.empty()) return false;
    void* program = resolve_shader_program(key);
    if (!program) return false;
    if (!bindings::CocosNodeView(cocos_node, bindings_.get()).try_set_gl_program(program)) return false;
    if (shader_refresh_addr_) {
        reinterpret_cast<ShaderRefreshFn>(shader_refresh_addr_)(program);
    }
    return true;
}

bool GraphicsMediaService::apply_shader_to_handle(ArkNodeHandle handle, std::string_view key) {
    if (!ui_ || handle == kInvalidNodeHandle) return false;
    void* raw = ui_->raw_node_of(handle);
    return raw ? apply_shader_to_raw_node(raw, key) : false;
}

void* GraphicsMediaService::ensure_active_screen_fx_host() {
    if (!gameplay_ || !gameplay_->is_active()) return nullptr;
    void* scene = gameplay_->active_scene();
    if (!scene) return nullptr;
    const bindings::GameSceneView sv(scene, bindings_.get());
    void* host = sv.screen_fx_host().raw();
    if (!host && screen_fx_host_create_addr_) {
        host = reinterpret_cast<ScreenFxCreateFn>(screen_fx_host_create_addr_)(3u, 35056u);
        if (host) {
            sv.set_screen_fx_host(host);
            if (ref_retain_addr_) {
                reinterpret_cast<RefRetainFn>(ref_retain_addr_)(host);
            }
        }
    }
    return host;
}

bool GraphicsMediaService::apply_screen_shader(std::string_view key) {
    if (key.empty()) return false;
    void* host = ensure_active_screen_fx_host();
    if (!host) return false;
    if (!apply_shader_to_raw_node(host, key)) return false;
    std::lock_guard lock(mutex_);
    active_screen_shader_key_ = std::string(key);
    return true;
}

bool GraphicsMediaService::clear_screen_shader() {
    {
        std::lock_guard lock(mutex_);
        active_screen_shader_key_.clear();
    }
    if (!gameplay_ || !gameplay_->is_active()) return true;
    void* scene = gameplay_->active_scene();
    if (!scene) return true;
    const auto& b = bindings_.get();
    const auto host = bindings::GameSceneView(scene, b).screen_fx_host();
    if (!host) return true;
    // Restore Cocos2d-x default position-texture-color shader if cached
    if (void* def = resolve_shader_program("ShaderPositionTextureColor_noMVP")) {
        host.set_gl_program(def);
    }
    return true;
}

bool GraphicsMediaService::set_node_uniform_float(void* cocos_node, std::string_view uniform_name, float value) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(value) ||
        !node_shader_state_addr_ || !shader_set_float_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(state, gs.ptr(), value);
    return true;
}

bool GraphicsMediaService::set_node_uniform_vec2(void* cocos_node, std::string_view uniform_name, float x, float y) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(x) || !std::isfinite(y) ||
        !node_shader_state_addr_ || !shader_set_vec2_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    const float v[2]{x, y};
    reinterpret_cast<ShaderSetVec2Fn>(shader_set_vec2_addr_)(state, gs.ptr(), v);
    return true;
}

bool GraphicsMediaService::set_node_uniform_vec4(void* cocos_node, std::string_view uniform_name,
                                                 float x, float y, float z, float w) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(w) ||
        !node_shader_state_addr_ || !shader_set_vec4_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    const float v[4]{x, y, z, w};
    reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, gs.ptr(), v);
    return true;
}

bool GraphicsMediaService::set_node_uniform_texture(void* cocos_node, std::string_view uniform_name,
                                                    std::string_view vfs_path) {
    if (!cocos_node || uniform_name.empty() || vfs_path.empty() ||
        !node_shader_state_addr_ || !shader_set_tex_addr_) {
        return false;
    }
    void* tex = load_texture_2d(vfs_path);
    if (!tex) return false;
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    reinterpret_cast<ShaderSetTexFn>(shader_set_tex_addr_)(state, gs.ptr(), tex);
    return true;
}

bool GraphicsMediaService::set_handle_uniform_float(ArkNodeHandle h, std::string_view u, float v) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_float(raw, u, v);
}
bool GraphicsMediaService::set_handle_uniform_vec2(ArkNodeHandle h, std::string_view u, float x, float y) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_vec2(raw, u, x, y);
}
bool GraphicsMediaService::set_handle_uniform_vec4(ArkNodeHandle h, std::string_view u,
                                                   float x, float y, float z, float w) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_vec4(raw, u, x, y, z, w);
}
bool GraphicsMediaService::set_handle_uniform_texture(ArkNodeHandle h, std::string_view u, std::string_view p) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_texture(raw, u, p);
}

bool GraphicsMediaService::set_screen_uniform_float(std::string_view u, float v) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_float(host, u, v);
}
bool GraphicsMediaService::set_screen_uniform_vec2(std::string_view u, float x, float y) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_vec2(host, u, x, y);
}
bool GraphicsMediaService::set_screen_uniform_vec4(std::string_view u, float x, float y, float z, float w) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_vec4(host, u, x, y, z, w);
}
bool GraphicsMediaService::set_screen_uniform_texture(std::string_view u, std::string_view p) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_texture(host, u, p);
}

bool GraphicsMediaService::set_sprite_quad_vertices(void* cocos_sprite, const ArkQuadVertex3D verts[4]) const {
    if (!cocos_sprite || !verts || (sprite_vt_ == 0 && deformable_sprite_vt_ == 0)) return false;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(cocos_sprite));
    if ((sprite_vt_ == 0 || vt != sprite_vt_) &&
        (deformable_sprite_vt_ == 0 || vt != deformable_sprite_vt_)) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(verts[i].x) || !std::isfinite(verts[i].y) || !std::isfinite(verts[i].z) ||
            !std::isfinite(verts[i].u) || !std::isfinite(verts[i].v)) {
            return false;
        }
    }
    std::memcpy(bindings::CocosSpriteView(cocos_sprite, bindings_.get()).quad_ptr(),
                verts, sizeof(ArkQuadVertex3D) * 4u);
    return true;
}

bool GraphicsMediaService::get_sprite_quad_vertices(void* cocos_sprite, ArkQuadVertex3D out_verts[4]) const {
    if (!cocos_sprite || !out_verts || (sprite_vt_ == 0 && deformable_sprite_vt_ == 0)) return false;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(cocos_sprite));
    if ((sprite_vt_ == 0 || vt != sprite_vt_) &&
        (deformable_sprite_vt_ == 0 || vt != deformable_sprite_vt_)) {
        return false;
    }
    std::memcpy(out_verts,
                bindings::CocosSpriteView(cocos_sprite, bindings_.get()).quad_ptr(),
                sizeof(ArkQuadVertex3D) * 4u);
    return true;
}

bool GraphicsMediaService::set_handle_quad_vertices(ArkNodeHandle sprite_handle,
                                                    const ArkQuadVertex3D verts[4]) const {
    void* raw = (ui_ && sprite_handle != kInvalidNodeHandle) ? ui_->raw_node_of(sprite_handle) : nullptr;
    return raw && set_sprite_quad_vertices(raw, verts);
}

bool GraphicsMediaService::get_handle_quad_vertices(ArkNodeHandle sprite_handle,
                                                    ArkQuadVertex3D out_verts[4]) const {
    void* raw = (ui_ && sprite_handle != kInvalidNodeHandle) ? ui_->raw_node_of(sprite_handle) : nullptr;
    return raw && get_sprite_quad_vertices(raw, out_verts);
}

bool GraphicsMediaService::play_video(std::string_view resource_id, int32_t offset_ms) {
    if (resource_id.empty() || !video_factory_addr_ || !gameplay_ || !gameplay_->is_active()) {
        return false;
    }
    void* scene = gameplay_->active_scene();
    if (!scene) return false;
    StackGameString gs(resource_id);
    void* video_node = reinterpret_cast<VideoFactoryFn>(video_factory_addr_)(gs.ptr(), offset_ms);
    if (!video_node) return false;

    const auto& b = bindings_.get();
    void* fx_root = gameplay_effect_root_addr_
        ? reinterpret_cast<GameplayFxRootFn>(gameplay_effect_root_addr_)(scene)
        : bindings::GameSceneView(scene, b).background_layer().raw();
    void* parent = fx_root ? fx_root : scene;
    auto** pvt = *reinterpret_cast<void***>(parent);
    if (!pvt) return false;
    bindings::CocosNodeView(parent, b).add_child(video_node, 1);
    return true;
}

ArkNodeHandle GraphicsMediaService::play_video_on_node(std::string_view mod_id, ArkNodeHandle parent,
                                                        std::string_view resource_id, int32_t offset_ms,
                                                        int z_order) {
    if (resource_id.empty() || !video_factory_addr_ || !ui_) return kInvalidNodeHandle;
    void* node = ui_->raw_node_of(parent);
    void* scene = ui_->owner_scene_of(parent);
    if (!node || !scene) return kInvalidNodeHandle;
    const auto& b = bindings_.get();
    auto** vtable = *reinterpret_cast<void***>(node);
    const size_t add_child_slot = b.cocos_node.add_child_z_order_slot;
    if (!vtable || !vtable[add_child_slot]) return kInvalidNodeHandle;

    bindings::GameStdString id{};
    if ((resource_id.size() > bindings::GameStdString::kMaxShortLen &&
         !bindings::GameStdStringBridge::bound_delete_fn()) ||
        !bindings::GameStdStringBridge::init_from_view(&id, resource_id)) return kInvalidNodeHandle;
    void* video = reinterpret_cast<VideoFactoryFn>(video_factory_addr_)(&id, offset_ms);
    bindings::GameStdStringBridge::destroy(&id);
    if (!video) return kInvalidNodeHandle;
    const auto handle = ui_->wrap_mod_node(mod_id, video, scene, parent);
    if (handle == kInvalidNodeHandle) return handle;
    bindings::CocosNodeView(node, b).add_child(video, z_order);
    return handle;
}

bool GraphicsMediaService::set_hud_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hud = gameplay_->ui_layer_handle();
    return hud != kInvalidNodeHandle && ui_->set_visible(hud, visible);
}

bool GraphicsMediaService::set_health_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hp = gameplay_->hp_bar_handle();
    return hp != kInvalidNodeHandle && ui_->set_visible(hp, visible);
}

bool GraphicsMediaService::set_track_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle track = gameplay_->track_layer_handle();
    return track != kInvalidNodeHandle && ui_->set_visible(track, visible);
}

bool GraphicsMediaService::set_track_display(bool visible) {
    if (!gameplay_ || !gameplay_->is_active()) return false;
    void* scene = gameplay_->active_scene();
    void* track = scene ? bindings::GameSceneView(scene, bindings_.get()).track_layer().raw() : nullptr;
    if (!track) return false;
    if (!visible && track_display_hide_addr_) {
        reinterpret_cast<TrackDisplayHideFn>(track_display_hide_addr_)(track);
        return true;
    }
    if (visible && track_display_show_addr_) {
        reinterpret_cast<TrackDisplayShowFn>(track_display_show_addr_)(track, 0);
        return true;
    }
    return set_track_visible(visible);
}

bool GraphicsMediaService::set_jacket_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hud = gameplay_->ui_layer_handle();
    if (hud == kInvalidNodeHandle) return false;
    const ArkNodeHandle jacket = ui_->find_child_recursive(hud, "jacket");
    return jacket != kInvalidNodeHandle && ui_->set_visible(jacket, visible);
}

bool GraphicsMediaService::mask_song_info(bool masked) {
    if (!track_info_mask_addr_ || !gameplay_ || !gameplay_->is_active()) return false;
    void* scene = gameplay_->active_scene();
    void* ui_layer = scene ? bindings::GameSceneView(scene, bindings_.get()).ui_layer().raw() : nullptr;
    if (!ui_layer) return false;
    reinterpret_cast<TrackInfoMaskFn>(track_info_mask_addr_)(ui_layer, masked);
    return true;
}

bool GraphicsMediaService::set_ui_group_opacity_raw(void* cocos_node, uint8_t opacity) {
    if (!cocos_node || !ui_group_opacity_addr_) return false;
    reinterpret_cast<UiGroupOpacityFn>(ui_group_opacity_addr_)(cocos_node, opacity);
    return true;
}

bool GraphicsMediaService::set_ui_group_opacity(ArkNodeHandle handle, uint8_t opacity) {
    void* raw = (ui_ && handle != kInvalidNodeHandle) ? ui_->raw_node_of(handle) : nullptr;
    return raw && set_ui_group_opacity_raw(raw, opacity);
}

uint64_t GraphicsMediaService::register_render_pass(std::string_view mod_id,
                                                    ArkRenderPassStage stage,
                                                    int32_t priority,
                                                    ArkRenderPassFn fn,
                                                    void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_pass_handle_++;
    render_passes_.push_back({h, std::string(mod_id), stage, priority, fn, user_data});
    std::stable_sort(render_passes_.begin(), render_passes_.end(),
                     [](const RenderPassEntry& a, const RenderPassEntry& b) { return a.priority > b.priority; });
    return h;
}

bool GraphicsMediaService::unregister_render_pass(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = render_passes_.size();
    std::erase_if(render_passes_, [&](const RenderPassEntry& e) {
        return e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
    });
    return render_passes_.size() != before;
}

size_t GraphicsMediaService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = render_passes_.size();
    std::erase_if(render_passes_, [&](const RenderPassEntry& e) { return e.owner_mod_id == mod_id; });
    return before - render_passes_.size();
}

void GraphicsMediaService::dispatch_render_passes(ArkRenderPassStage stage, float dt) {
    std::vector<RenderPassEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : render_passes_) {
            if (e.stage == stage) snap.push_back(e);
        }
    }
    for (const auto& e : snap) {
        if (e.fn) e.fn(stage, dt, e.user_data);
    }
}

void GraphicsMediaService::on_gameplay_exit() {
    std::lock_guard lock(mutex_);
    active_screen_shader_key_.clear();
}

} // namespace ark::runtime
