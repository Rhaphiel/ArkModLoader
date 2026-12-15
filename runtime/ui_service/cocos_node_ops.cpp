#include "ui_service/cocos_bridge.hpp"
#include "ui_service/ui_font_fallback.hpp"
#include "ui_service/ui_tree_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/vfs.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

/**
 * Helper to pass a read-only GameStdString on the stack without heap allocation.
 * Matches Clang libc++ long-string layout (capacity|1, size, const char* data)
 * verified in practice_ui.h::RawString.
 */
bindings::GameStdString make_borrowed_game_string(std::string_view sv) noexcept {
    return bindings::GameStdString::make_borrowed(sv);
}

/**
 * ABI-exact mirror of libc++ `std::function<void(cocos2d::Ref*)>`
 * verified directly against `ui::Widget::addClickEventListener` on both:
 *  - Android ARM64 (NDK libc++, alignof(long double)==16 -> 32B SBO, f_ptr at +0x20)
 *  - Apple iOS ARM64 (Apple libc++, alignof(long double)==8 -> 24B SBO, f_ptr at +0x18)
 * Zero dependency on host/NDK STL internal headers.
 */
struct NativeClickFuncObj {
    void* const* vtable;
    uint64_t callback_id;
    void (*dispatch_fn)(uint64_t);
};

#if defined(__APPLE__) && defined(__MACH__)
static_assert(sizeof(NativeClickFuncObj) <= 0x18, "Must fit inside Apple libc++ SBO storage");

struct NativeStdFunctionBuf {
    alignas(8) uint8_t storage[0x18];
    void* f_ptr;
};

static_assert(offsetof(NativeStdFunctionBuf, f_ptr) == 0x18, "Apple libc++ f_ptr must be at +0x18");
#else
static_assert(sizeof(NativeClickFuncObj) <= 0x20, "Must fit inside libc++ SBO storage");

struct NativeStdFunctionBuf {
    alignas(16) uint8_t storage[0x20];
    void* f_ptr;
};

static_assert(offsetof(NativeStdFunctionBuf, f_ptr) == 0x20, "f_ptr must be at +0x20");
#endif

void click_fn_dtor_complete(NativeClickFuncObj*) {}
void click_fn_dtor_deleting(NativeClickFuncObj* self) { delete self; }
NativeClickFuncObj* click_fn_clone_heap(const NativeClickFuncObj* self) {
    return new NativeClickFuncObj(*self);
}
void click_fn_clone_inplace(const NativeClickFuncObj* self, void* dst) {
    std::memcpy(dst, self, sizeof(NativeClickFuncObj));
}
void click_fn_destroy(NativeClickFuncObj*) {}
void click_fn_destroy_dealloc(NativeClickFuncObj* self) { delete self; }
void click_fn_invoke(NativeClickFuncObj* self, void* /*ref_ptr_ref*/) {
    if (self && self->dispatch_fn) {
        self->dispatch_fn(self->callback_id);
    }
}
const void* click_fn_target(const NativeClickFuncObj*, const void*) { return nullptr; }
const void* click_fn_target_type(const NativeClickFuncObj*) { return nullptr; }

void* const kNativeClickVtable[9] = {
    reinterpret_cast<void*>(&click_fn_dtor_complete),
    reinterpret_cast<void*>(&click_fn_dtor_deleting),
    reinterpret_cast<void*>(&click_fn_clone_heap),
    reinterpret_cast<void*>(&click_fn_clone_inplace),
    reinterpret_cast<void*>(&click_fn_destroy),
    reinterpret_cast<void*>(&click_fn_destroy_dealloc),
    reinterpret_cast<void*>(&click_fn_invoke),
    reinterpret_cast<void*>(&click_fn_target),
    reinterpret_cast<void*>(&click_fn_target_type),
};

class NativeCocosNodeOps final : public INodeOps {
public:
    [[nodiscard]] bool is_native_cocos_node_ops() const noexcept override { return true; }

    NativeCocosNodeOps(const core::IBinaryImage& image, core::ILogger* logger,
                       const core::RttiResolver* rtti, const core::VirtualFileSystem* vfs)
        : logger_(logger), vfs_(vfs), image_base_(image.base_address()),
          bindings_(bindings::ResolvedBindings::from_image(image)),
          transform_3d_supported_(bindings_ && bindings_->verified_layout) {
        core::SignatureResolver sig(image);
        auto bind = [&](const core::VerifiedEntry& entry, auto& fn_out) {
            if (auto addr = sig.verify_entry(entry)) {
                fn_out = reinterpret_cast<std::decay_t<decltype(fn_out)>>(*addr);
            } else if (logger_) {
                logger_->log(ARK_LOG_WARN, "CocosBridge",
                             "Factory signature mismatch (graceful degradation): " + std::string(entry.name));
            }
        };

        bind(bindings::CocosFactorySignatures::kCSLoaderCreateNode, csb_create_);
        bind(bindings::CocosFactorySignatures::kSpriteCreateFile, sprite_create_file_);
        bind(bindings::CocosFactorySignatures::kSpriteCreate, sprite_create_);
        bind(bindings::CocosFactorySignatures::kSpriteSetTexture, sprite_set_texture_);
        bind(bindings::CocosFactorySignatures::kImageViewLoadTexture, image_view_load_texture_);
        bind(bindings::CocosFactorySignatures::kShaderSetFloat, shader_set_float_);
        bind(bindings::CocosFactorySignatures::kTextSetString, text_set_string_);
        bind(bindings::CocosFactorySignatures::kTextGetString, text_get_string_);
        bind(bindings::CocosFactorySignatures::kTextSetFontName, text_set_font_name_);
        bind(bindings::CocosFactorySignatures::kRefRetain, ref_retain_);
        bind(bindings::CocosFactorySignatures::kRefRelease, ref_release_);
        bind(bindings::CocosFactorySignatures::kDirectorGetInstance, director_get_instance_);
        bind(bindings::CocosFactorySignatures::kUiButtonCreate, ui_button_create_);
        bind(bindings::CocosFactorySignatures::kWidgetAddClickListener, widget_add_click_);
        bind(bindings::CocosFactorySignatures::kAudioPlaySfx, audio_play_sfx_);
        bind(bindings::CocosFactorySignatures::kDrawNodeCreate, draw_node_create_);
        if (transform_3d_supported_) bind(bindings::CocosFactorySignatures::kMat4Invert, mat4_invert_);
        if (rtti) {
            if (const auto* sprite = rtti->find_class("N7cocos2d6SpriteE")) sprite_vt_ = sprite->vtable_vaddr;
            if (const auto* def_sprite = rtti->find_class("DeformableSprite")) deformable_sprite_vt_ = def_sprite->vtable_vaddr;
            if (const auto* image_view = rtti->find_class("N7cocos2d2ui9ImageViewE")) image_view_vt_ = image_view->vtable_vaddr;
            if (const auto* text = rtti->find_class("N7cocos2d2ui4TextE")) text_vt_ = text->vtable_vaddr;
            if (const auto* mm = rtti->find_class("MainMenuScene")) main_menu_scene_vt_ = mm->vtable_vaddr;
        }
    }

    void* create_sprite(std::string_view texture_path) override {
        if (texture_path.empty()) return nullptr;
        std::string owned(texture_path);
        auto gs = make_borrowed_game_string(owned);
        // Prefer standard cocos2d::Sprite::create (0x096F664): returns nullptr on missing textures,
        // keeps N7cocos2d6SpriteE vtable (compatible with set_sprite_texture), and uses center anchor (0.5, 0.5).
        // 0x102F8C8 is DeformableSprite::create which forces anchor (0, 0) and ignores initWithFile failures.
        if (sprite_create_) {
            void* sp = sprite_create_(&gs);
            if (sp) set_anchor(sp, 0.5f, 0.5f);
            return sp;
        }
        if (sprite_create_file_) {
            void* sp = sprite_create_file_(&gs, 0);
            if (!sp) return nullptr;
            const Vec2f sz = get_content_size(sp);
            if (sz.x <= 0.5f || sz.y <= 0.5f) return nullptr;
            set_anchor(sp, 0.5f, 0.5f);
            return sp;
        }
        return nullptr;
    }

    void* load_csb(std::string_view csb_path) override {
        if (!csb_create_ || csb_path.empty()) return nullptr;
        std::string owned(csb_path);
        auto gs = make_borrowed_game_string(owned);
        return csb_create_(&gs);
    }

    static uintptr_t canonical_vptr(const void* node) noexcept {
        return reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(node));
    }

    bool is_main_menu_scene(const void* node) const override {
        if (!node) return false;
        if (main_menu_scene_vt_ == 0) return false;
        return canonical_vptr(node) == main_menu_scene_vt_;
    }

    void* create_label(std::string_view text) override {
        if (!csb_create_ || !text_set_string_ || !ref_retain_ || !ref_release_) return nullptr;
        // Donor-CSB pattern: harvests native ui::Text template from Dialog.csb and upgrades
        // its TTF font to a full-glyph system CJK font on Android so subsetted game fonts
        // never drop mod UI characters.
        // Bypass UiTreeService CSB hooks so internal label creation never fires mod callbacks or deadlocks.
        void* donor = nullptr;
        {
            UiTreeService::ScopedCsbBypass bypass;
            donor = load_csb("layouts/dialog/Dialog.csb");
        }
        if (!donor) return nullptr;
        void* label = get_child_by_name(donor, "title");
        if (!label) {
            void* base = get_child_by_name(donor, "base");
            if (base) label = get_child_by_name(base, "title");
        }
        if (!label) return nullptr;
        ref_retain_(label);
        remove_from_parent(label);
        apply_cjk_font_if_needed(label, true);
        set_position(label, 0.0f, 0.0f);
        set_anchor(label, 0.5f, 0.5f);
        set_scale(label, 1.0f, 1.0f);
        set_visible(label, true);
        set_opacity(label, 255);
        set_text(label, text);
        // Caller's add_child() retains `label`, then calls release_ref(label) to balance ref_retain_.
        return label;
    }

    bool set_text(void* node, std::string_view text) override {
        if (!node || !text_set_string_) return false;
        if (text_vt_ && canonical_vptr(node) != text_vt_) return false;
        if (contains_non_ascii_utf8(text)) {
            apply_cjk_font_if_needed(node, false);
        }
        std::string owned(text);
        auto gs = make_borrowed_game_string(owned);
        text_set_string_(node, &gs);
        return true;
    }

    bool set_font(void* node, std::string_view font_path) override {
        if (!node || !text_set_font_name_ || font_path.empty()) return false;
        if (text_vt_ && canonical_vptr(node) != text_vt_) return false;
        // Confine to clean relative VFS/game asset paths (reject absolute paths & traversal).
        if (font_path.front() == '/' || font_path.front() == '\\' ||
            font_path.find("..") != std::string_view::npos ||
            font_path.find(':') != std::string_view::npos) {
            return false;
        }
        std::string resolved(font_path);
        if (vfs_) {
            if (const auto hit = vfs_->resolve(font_path); hit && !hit->host_path.empty()) {
                resolved = hit->host_path;
            }
        }
        auto gs = make_borrowed_game_string(resolved);
        text_set_font_name_(node, &gs);
        return true;
    }

    std::optional<std::string> get_text(void* node) override {
        if (!node || !text_get_string_ || !text_vt_ || canonical_vptr(node) != text_vt_) {
            return std::nullopt;
        }
        const auto* value = text_get_string_(node);
        return value ? std::optional<std::string>(value->view()) : std::nullopt;
    }

    bool set_sprite_texture(void* node, std::string_view texture_path) override {
        if (!node || texture_path.empty()) return false;
        const auto vtable = canonical_vptr(node);
        const bool is_sprite =
            sprite_set_texture_ &&
            ((sprite_vt_ && vtable == sprite_vt_) ||
             (deformable_sprite_vt_ && vtable == deformable_sprite_vt_));
        const bool is_image_view = image_view_vt_ && vtable == image_view_vt_ && image_view_load_texture_;
        if (!is_sprite && !is_image_view) return false;
        // Load once through Cocos to validate the file before an in-place change,
        // and capture the standalone texture's natural dimensions for quad reset.
        void* probe = create_sprite(texture_path);
        if (!probe) return false;
        const Vec2f tex_sz = get_content_size(probe);
        std::string owned(texture_path);
        auto gs = make_borrowed_game_string(owned);
        if (is_sprite) {
            sprite_set_texture_(node, &gs);
            // If `node` previously had apply_sprite_atlas_frame() write custom sub-UVs
            // directly into Sprite::_quad without updating Sprite::_rect, Cocos's
            // setTexture(filename) may leave stale UVs/bounds when dimensions match.
            // Explicitly restore full [0, 1] UVs and natural texture dimensions.
            if (bindings_ && bindings_->gameplay.sprite_quad_offset != 0 &&
                tex_sz.x > 0.5f && tex_sz.y > 0.5f) {
                if (void* quad_ptr = bindings::CocosSpriteView(node, *bindings_).quad_ptr()) {
                    struct SpriteQuadVertex {
                        float x, y, z;
                        uint8_t r, g, b, a;
                        float u, v;
                    };
                    static_assert(sizeof(SpriteQuadVertex) == 24, "Cocos2d-x V3F_C4B_T2F must be 24 bytes");
                    SpriteQuadVertex quad[4]{};
                    std::memcpy(quad, quad_ptr, sizeof(quad));
                    quad[0].x = 0.0f;     quad[0].y = tex_sz.y; quad[0].u = 0.0f; quad[0].v = 0.0f;
                    quad[1].x = 0.0f;     quad[1].y = 0.0f;     quad[1].u = 0.0f; quad[1].v = 1.0f;
                    quad[2].x = tex_sz.x; quad[2].y = tex_sz.y; quad[2].u = 1.0f; quad[2].v = 0.0f;
                    quad[3].x = tex_sz.x; quad[3].y = 0.0f;     quad[3].u = 1.0f; quad[3].v = 1.0f;
                    std::memcpy(quad_ptr, quad, sizeof(quad));
                }
                set_content_size(node, tex_sz.x, tex_sz.y);
            }
        } else {
            image_view_load_texture_(node, &gs, 0);  // Widget::TextureResType::LOCAL
        }
        return true;
    }

    bool apply_sprite_atlas_frame(void* node, const SpriteAtlasFrame& frame) override {
        if (!node || !bindings_ || bindings_->gameplay.sprite_quad_offset == 0 ||
            frame.atlas_width <= 0.0f || frame.atlas_height <= 0.0f ||
            frame.w <= 0.0f || frame.h <= 0.0f) {
            return false;
        }
        const auto vtable = canonical_vptr(node);
        const bool is_sprite =
            (sprite_vt_ && vtable == sprite_vt_) ||
            (deformable_sprite_vt_ && vtable == deformable_sprite_vt_);
        if (!is_sprite) return false;

        struct SpriteQuadVertex {
            float x, y, z;
            uint8_t r, g, b, a;
            float u, v;
        };
        static_assert(sizeof(SpriteQuadVertex) == 24, "Cocos2d-x V3F_C4B_T2F must be 24 bytes");

        void* quad_ptr = bindings::CocosSpriteView(node, *bindings_).quad_ptr();
        if (!quad_ptr) return false;

        SpriteQuadVertex quad[4]{};
        std::memcpy(quad, quad_ptr, sizeof(quad));
        const float u0 = frame.x / frame.atlas_width;
        const float v0 = frame.y / frame.atlas_height;
        const float u1 = (frame.x + frame.w) / frame.atlas_width;
        const float v1 = (frame.y + frame.h) / frame.atlas_height;

        // Cocos2d-x V3F_C4B_T2F_Quad order: tl (0), bl (1), tr (2), br (3).
        quad[0].x = 0.0f;    quad[0].y = frame.h; quad[0].u = u0; quad[0].v = v0;
        quad[1].x = 0.0f;    quad[1].y = 0.0f;    quad[1].u = u0; quad[1].v = v1;
        quad[2].x = frame.w; quad[2].y = frame.h; quad[2].u = u1; quad[2].v = v0;
        quad[3].x = frame.w; quad[3].y = 0.0f;    quad[3].u = u1; quad[3].v = v1;
        std::memcpy(quad_ptr, quad, sizeof(quad));
        set_content_size(node, frame.w, frame.h);
        return true;
    }

    void* create_ui_button(std::string_view normal_tex, std::string_view pressed_tex) override {
        if (!ui_button_create_ || normal_tex.empty()) return nullptr;
        std::string norm(normal_tex);
        std::string prs(pressed_tex);
        std::string dis;
        auto gs_norm = make_borrowed_game_string(norm);
        auto gs_prs  = make_borrowed_game_string(prs);
        auto gs_dis  = make_borrowed_game_string(dis);
        return ui_button_create_(&gs_norm, &gs_prs, &gs_dis, 0);
    }

    bool set_ui_button_click_callback(void* btn, uint64_t callback_id,
                                      void (*dispatch_fn)(uint64_t)) override {
        if (!btn || !widget_add_click_ || !dispatch_fn) return false;
        NativeStdFunctionBuf fn_buf{};
        std::memset(&fn_buf, 0, sizeof(fn_buf));
        NativeClickFuncObj obj{kNativeClickVtable, callback_id, dispatch_fn};
        std::memcpy(fn_buf.storage, &obj, sizeof(obj));
        fn_buf.f_ptr = fn_buf.storage; // SBO pointer inside fn_buf
        widget_add_click_(btn, &fn_buf);
        return true;
    }

    void* get_child_by_name(void* parent, std::string_view name) override {
        if (!parent || name.empty()) return nullptr;
        std::string owned(name);
        auto gs = make_borrowed_game_string(owned);
        return bindings::CocosNodeView(parent, *bindings_).get_child_by_name(&gs);
    }

    void* get_parent(void* node) override {
        if (!node) return nullptr;
        return bindings::CocosNodeView(node, *bindings_).parent();
    }

    std::vector<void*> get_children(void* parent) override {
        std::vector<void*> out;
        if (!parent) return out;
        void* vec_ptr = bindings::CocosNodeView(parent, *bindings_).children_vector();
        if (!vec_ptr) return out;
        struct RawVec { void** begin; void** end; };
        RawVec rv{};
        std::memcpy(&rv, vec_ptr, sizeof(rv));
        if (!rv.begin || !rv.end || rv.end < rv.begin) return out;
        const size_t count = static_cast<size_t>(rv.end - rv.begin);
        if (count == 0 || count > 4096) return out;
        out.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (rv.begin[i]) out.push_back(rv.begin[i]);
        }
        return out;
    }

    void* get_dialog_v2_content_node(void* dialog_root) override {
        if (!dialog_root || !transform_3d_supported_) return nullptr;
        void* candidate = bindings::PauseOverlayView(dialog_root, *bindings_).pause_layer_overlay_root().raw();
        if (!candidate) return nullptr;
        const auto children = get_children(dialog_root);
        for (void* ch : children) {
            if (ch == candidate) return candidate;
        }
        return nullptr;
    }

    std::string get_name(void* node) override {
        if (!node) return {};
        const auto sv = bindings::CocosNodeView(node, *bindings_).name_view();
        return (sv && !sv->empty()) ? std::string(*sv) : std::string{};
    }

    Vec2f get_win_size() override {
        if (director_get_instance_) {
            if (void* dir = director_get_instance_()) {
                const auto gv = bindings::DirectorView(dir, *bindings_).open_gl_view();
                if (gv) {
                    const float dw = gv.design_width();
                    const float dh = gv.design_height();
                    if (dw > 100.0f && dw < 10000.0f && dh > 100.0f && dh < 10000.0f) {
                        return Vec2f{dw, dh};
                    }
                }
            }
        }
        return get_visible_size();
    }

    VisibleRect get_visible_rect() override {
        // Exact binary-verified Cocos2d-x GLView::getVisibleSize (0x10D1234) + getVisibleOrigin (0xB5D8CC).
        // Avoids X8 sret ABI calls and works across EVERY resolution & ResolutionPolicy!
        if (director_get_instance_) {
            if (void* dir = director_get_instance_()) {
                const auto gv = bindings::DirectorView(dir, *bindings_).open_gl_view();
                if (gv) {
                    const float screen_w = gv.surface_width();
                    const float screen_h = gv.surface_height();
                    float design_w = gv.design_width();
                    float design_h = gv.design_height();
                    const float scale_x = gv.scale_x();
                    const float scale_y = gv.scale_y();
                    const int32_t policy = gv.resolution_policy();

                    if (!(design_w > 100.0f && design_w < 10000.0f && design_h > 100.0f && design_h < 10000.0f)) {
                        if (const auto* sz = gv.get_design_resolution_size()) {
                            design_w = sz->x;
                            design_h = sz->y;
                        }
                    }

                    if (design_w > 100.0f && design_w < 10000.0f && design_h > 100.0f && design_h < 10000.0f) {
                        // Policy 1 == ResolutionPolicy::NO_BORDER (verified 0x10D1234 & 0xB5D8CC)
                        if (policy == 1 && screen_w > 100.0f && screen_h > 100.0f &&
                            scale_x > 0.01f && scale_y > 0.01f) {
                            const float vw = screen_w / scale_x;
                            const float vh = screen_h / scale_y;
                            const float ox = (design_w - vw) * 0.5f;
                            const float oy = (design_h - vh) * 0.5f;
                            if (vw > 100.0f && vh > 100.0f) {
                                return VisibleRect{ox, oy, vw, vh};
                            }
                        }
                        return VisibleRect{0.0f, 0.0f, design_w, design_h};
                    }
                }
            }
        }
        return VisibleRect{0.0f, 0.0f, 1280.0f, 720.0f};
    }

    Vec2f get_visible_size() override {
        const VisibleRect vr = get_visible_rect();
        return {vr.width, vr.height};
    }

    bool play_sfx(int sfx_id) override {
        if (!audio_play_sfx_ || image_base_ == 0 || sfx_id <= 0) return false;
        void* audio_mgr = bindings::GameManagerView::from_audio_global(image_base_, *bindings_).audio_manager().raw();
        if (!audio_mgr) return false;
        audio_play_sfx_(audio_mgr, sfx_id, 1, 0, 0);
        return true;
    }

    void add_child(void* parent, void* child, int z_order) override {
        if (!parent || !child) return;
        void* vptr = nullptr;
        std::memcpy(&vptr, parent, sizeof(vptr));
        if (!vptr) return;
        bindings::CocosNodeView(parent, *bindings_).add_child(child, z_order);
    }

    void remove_from_parent(void* node) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).remove_from_parent();
    }

    void set_position(void* node, float x, float y) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_position(x, y);
    }

    Vec2f get_position(void* node) override {
        if (!node) return {};
        const auto pt = bindings::CocosNodeView(node, *bindings_).position();
        return {pt.x, pt.y};
    }

    void set_scale(void* node, float sx, float sy) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_scale_xy(sx, sy);
    }

    Vec2f get_scale(void* node) override {
        if (!node) return {1.0f, 1.0f};
        const bindings::CocosNodeView nv(node, *bindings_);
        return {nv.scale_x(), nv.scale_y()};
    }

    void set_rotation(void* node, float degrees) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_rotation(degrees);
    }

    bool set_transform_3d(void* node, ArkNodeTransform3D transform, const ArkVec3& value) override {
        if (!node || !transform_3d_supported_) return false;
        const bindings::CocosNodeView nv(node, *bindings_);
        const bindings::RawVec3 xyz{value.x, value.y, value.z};
        switch (transform) {
            case ARK_NODE_POSITION_3D:
                nv.set_position_3d(xyz);
                return true;
            case ARK_NODE_ROTATION_3D:
                nv.set_rotation_3d(xyz);
                return true;
            case ARK_NODE_SCALE_3D:
                nv.set_scale_xy(value.x, value.y);
                nv.set_scale_z(value.z);
                return true;
        }
        return false;
    }

    void set_anchor(void* node, float ax, float ay) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_anchor_point({ax, ay});
    }

    Vec2f get_anchor(void* node) override {
        if (!node) return {0.5f, 0.5f};
        const auto a = bindings::CocosNodeView(node, *bindings_).anchor_point_field();
        return {a.x, a.y};
    }

    bool is_ignore_anchor_point(void* node) override {
        if (!node) return false;
        return bindings::CocosNodeView(node, *bindings_).is_ignore_anchor();
    }

    bool retain_ref(void* node) override {
        if (!node || !ref_retain_ || !ref_release_) return false;
        ref_retain_(node);
        return true;
    }

    void release_ref(void* node) override {
        if (node && ref_release_) {
            ref_release_(node);
        }
    }

    void set_content_size(void* node, float w, float h) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_content_size({w, h});
    }

    Vec2f get_content_size(void* node) override {
        if (!node) return {};
        const auto sz = bindings::CocosNodeView(node, *bindings_).content_size_field();
        return {sz.x, sz.y};
    }

    void set_visible(void* node, bool visible) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_visible(visible);
    }

    bool is_visible(void* node) override {
        if (!node) return false;
        return bindings::CocosNodeView(node, *bindings_).is_visible();
    }

    void set_opacity(void* node, uint8_t opacity) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_opacity(opacity);
    }

    void set_cascade_opacity(void* node, bool enabled) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_cascade_opacity(enabled);
    }

    void set_color(void* node, Color3u8 color) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_color({color.r, color.g, color.b});
    }

    void set_local_z_order(void* node, int z_order) override {
        if (!node) return;
        bindings::CocosNodeView(node, *bindings_).set_local_z_order(z_order);
    }

    int get_local_z_order(void* node) override {
        if (!node) return 0;
        return bindings::CocosNodeView(node, *bindings_).get_local_z_order();
    }

    bool set_camera_mask(void* node, uint16_t mask, bool apply_children) override {
        if (!node || !transform_3d_supported_ || mask == 0) return false;
        bindings::CocosNodeView(node, *bindings_).set_camera_mask(mask, apply_children);
        return true;
    }

    uint16_t get_camera_mask(void* node) override {
        if (!node || !transform_3d_supported_) return 1;
        return bindings::CocosNodeView(node, *bindings_).camera_mask_field();
    }

    bool set_shader_float(void* node, std::string_view uniform_name, float value) override {
        if (!node || !shader_set_float_ || uniform_name.empty()) return false;
        void* gl_state = bindings::CocosNodeView(node, *bindings_).gl_program_state();
        if (!gl_state) return false;
        std::string owned(uniform_name);
        auto gs = make_borrowed_game_string(owned);
        shader_set_float_(gl_state, &gs, value);
        return true;
    }

    bool supports_draw_node() const noexcept override {
        return draw_node_create_ != nullptr;
    }

    void* create_draw_node(int default_line_width) override {
        if (!draw_node_create_) return nullptr;
        return draw_node_create_(default_line_width > 0 ? default_line_width : 2);
    }

    bool draw_node_append_triangles(void* draw_node, const DrawVertex* verts, size_t count) override {
        return verts && write_draw_node_triangles(draw_node, {verts, count}, true, *bindings_);
    }

    bool draw_node_replace_triangles(void* draw_node, std::span<const DrawVertex> vertices) override {
        return write_draw_node_triangles(draw_node, vertices, false, *bindings_);
    }

    bool place_draw_node_in_world(void* draw_node, void* parent, void* camera,
                                  const std::array<float, 16>& world) override {
        if (!mat4_invert_ || !camera) return false;
        const uint16_t mask = bindings::CocosCameraView(camera, *bindings_).camera_flag();
        if (!mask) return false;

        bindings::RawMat4 parent_inverse = bindings::CocosNodeView(parent, *bindings_).get_node_to_world_transform();
        if (!mat4_invert_(&parent_inverse)) return false;
        bindings::RawMat4 local{};
        for (size_t col = 0; col < 4; ++col) {
            for (size_t row = 0; row < 4; ++row) {
                const auto& inv = parent_inverse.values;
                const float value = inv[row] * world[col * 4] + inv[4 + row] * world[col * 4 + 1] +
                                    inv[8 + row] * world[col * 4 + 2] + inv[12 + row] * world[col * 4 + 3];
                if (!std::isfinite(value)) return false;
                local.values[col * 4 + row] = value;
            }
        }
        const bindings::CocosNodeView dnv(draw_node, *bindings_);
        dnv.set_node_to_parent_transform(local);
        dnv.set_camera_mask(mask, false);
        return true;
    }

private:
    void apply_system_font_with_size(void* label,
                                     const bindings::CocosWidgetView& widget,
                                     float font_size) {
#if defined(__APPLE__) && defined(__MACH__)
        static const std::string kSystemFontName = "PingFangSC-Regular";
#else
        static const std::string kSystemFontName = "sans-serif";
#endif
        auto gs_sys = make_borrowed_game_string(kSystemFontName);
        text_set_font_name_(label, &gs_sys);
        widget.set_text_type_field(0);  // ui::Text::Type::SYSTEM
        if (void* renderer = widget.text_label_renderer()) {
            const bindings::CocosLabelView lbl(renderer, *bindings_);
            lbl.set_system_font_size(font_size);
            lbl.request_system_font_refresh();
        }
    }

    void apply_cjk_font_if_needed(void* label, bool force) {
        if (!label || !text_set_font_name_ || !bindings_) return;
        const bindings::CocosWidgetView widget(label, *bindings_);
        if (vfs_) {
            // Respect skin/theme mod VFS font overrides and explicit CJK fonts when updating existing labels.
            if (!force) {
                if (const auto current = widget.text_font_name_view(); current && !current->empty()) {
                    if (current->find("NotoSansCJK") != std::string_view::npos ||
                        current->find("NanumBarunGothic") != std::string_view::npos) {
                        return;
                    }
                    if (const auto existing = vfs_->resolve(*current);
                        existing && existing->owner_mod_id != "ark.mod_manager") {
                        return;
                    }
                }
            }
            // The game ships subsetted CJK fonts under Fonts/. Resolve the manager's own
            // bundled SemiBold CJK font first so external game assets cannot shadow it.
            static constexpr std::string_view kManagerFonts[] = {
                "ark.mod_manager/Fonts/L2-Semibold.ttf",
                "ark.mod_manager/Fonts/NotoSansCJKtc-Regular.otf",
            };
            for (const auto vpath : kManagerFonts) {
                const auto font = vfs_->resolve(vpath);
                if (font && font->owner_mod_id == "ark.mod_manager" && !font->is_virtual_alias) {
                    if (force || widget.text_font_name_view() != font->host_path) {
                        auto gs = make_borrowed_game_string(font->host_path);
                        text_set_font_name_(label, &gs);
                    }
                    return;
                }
            }
        }

#if defined(__APPLE__) && defined(__MACH__)
        static constexpr std::string_view kSystemFontView = "PingFangSC-Regular";
        static constexpr const char* kSystemFontLogLabel = "iOS PingFangSC-Regular";
#else
        static constexpr std::string_view kSystemFontView = "sans-serif";
        static constexpr const char* kSystemFontLogLabel = "Android sans-serif";
#endif
        if (!force && widget.text_type_field() == 0) {
            if (const auto current = widget.text_font_name_view();
                current && *current == kSystemFontView) {
                return;
            }
        }
        float orig_font_size = widget.text_font_size_field();
        if (!(orig_font_size > 1.0f && orig_font_size <= 256.0f)) {
            orig_font_size = 30.0f;
        }
        apply_system_font_with_size(label, widget, orig_font_size);
        if (!logged_system_font_fallback_ && logger_) {
            logged_system_font_fallback_ = true;
            logger_->log(ARK_LOG_INFO, "CocosBridge",
                         std::string("System CJK font fallback active: ") + kSystemFontLogLabel +
                             " (preserved font size " +
                             std::to_string(static_cast<int>(orig_font_size)) + ")");
        }
    }

    static bool write_draw_node_triangles(void* draw_node,
                                          std::span<const DrawVertex> vertices,
                                          bool append,
                                          const bindings::ResolvedBindings& b) {
        if (!draw_node) return false;
        const bindings::CocosDrawNodeView dn(draw_node, b);
        if (vertices.empty()) {
            if (append) return false;
            dn.set_buffer_count(0);
            dn.set_dirty(1);
            return true;
        }
        constexpr size_t kMaxDrawNodeVerts = 131072; // ~2.6 MB ceiling per DrawNode

        int32_t cap = dn.buffer_capacity();
        int32_t cur = append ? dn.buffer_count() : 0;
        auto* buf = static_cast<DrawVertex*>(dn.buffer_ptr());

        if (cap < 0 || cur < 0 || cur > cap || vertices.size() > kMaxDrawNodeVerts ||
            static_cast<size_t>(cur) + vertices.size() > kMaxDrawNodeVerts) {
            return false;
        }
        const size_t needed = static_cast<size_t>(cur) + vertices.size();
        if (needed > static_cast<size_t>(cap) || !buf) {
            size_t new_cap = std::max<size_t>(static_cast<size_t>(cap), 512);
            while (new_cap < needed) {
                new_cap = std::min(kMaxDrawNodeVerts, new_cap * 2);
            }
            if (new_cap < needed) return false;
            void* resized = std::realloc(buf, new_cap * sizeof(DrawVertex));
            if (!resized) return false;
            buf = static_cast<DrawVertex*>(resized);
            cap = static_cast<int32_t>(new_cap);
            dn.set_buffer_capacity(cap);
            dn.set_buffer_ptr(buf);
        }

        std::memcpy(buf + cur, vertices.data(), vertices.size_bytes());
        dn.set_buffer_count(static_cast<int32_t>(needed));
        dn.set_dirty(1);
        return true;
    }

    bool draw_node_clear(void* draw_node) override {
        if (!draw_node) return false;
        const bindings::CocosDrawNodeView dn(draw_node, *bindings_);
        dn.set_buffer_count(0);
        dn.set_dirty(1);
        return true;
    }

    size_t draw_node_vertex_count(void* draw_node) const override {
        if (!draw_node) return 0;
        const int32_t cur = bindings::CocosDrawNodeView(draw_node, *bindings_).buffer_count();
        return cur > 0 ? static_cast<size_t>(cur) : 0;
    }

private:
    core::ILogger* logger_ = nullptr;
    const core::VirtualFileSystem* vfs_ = nullptr;
    uintptr_t image_base_ = 0;
    std::shared_ptr<const bindings::ResolvedBindings> bindings_;
    bool transform_3d_supported_ = false;
    void* (*csb_create_)(const bindings::GameStdString*) = nullptr;
    void* (*sprite_create_file_)(const bindings::GameStdString*, int) = nullptr;
    void* (*sprite_create_)(const bindings::GameStdString*) = nullptr;
    uintptr_t sprite_vt_ = 0;
    uintptr_t deformable_sprite_vt_ = 0;
    uintptr_t image_view_vt_ = 0;
    uintptr_t text_vt_ = 0;
    uintptr_t main_menu_scene_vt_ = 0;
    void (*sprite_set_texture_)(void*, const bindings::GameStdString*) = nullptr;
    void (*image_view_load_texture_)(void*, const bindings::GameStdString*, int) = nullptr;
    void (*shader_set_float_)(void*, const bindings::GameStdString*, float) = nullptr;
    void (*text_set_string_)(void*, const bindings::GameStdString*) = nullptr;
    const bindings::GameStdString* (*text_get_string_)(const void*) = nullptr;
    void (*text_set_font_name_)(void*, const bindings::GameStdString*) = nullptr;
    void (*ref_retain_)(void*) = nullptr;
    void (*ref_release_)(void*) = nullptr;
    void* (*director_get_instance_)() = nullptr;
    void* (*ui_button_create_)(const bindings::GameStdString*,
                               const bindings::GameStdString*,
                               const bindings::GameStdString*,
                               int) = nullptr;
    void (*widget_add_click_)(void*, const NativeStdFunctionBuf*) = nullptr;
    void (*audio_play_sfx_)(void*, int, int, int, int) = nullptr;
    void* (*draw_node_create_)(int) = nullptr;
    bool (*mat4_invert_)(bindings::RawMat4*) = nullptr;
    bool logged_system_font_fallback_ = false;
};

} // namespace

std::unique_ptr<INodeOps> create_native_cocos_node_ops(const core::IBinaryImage& image,
                                                       core::ILogger* logger,
                                                       const core::RttiResolver* rtti,
                                                       const core::VirtualFileSystem* vfs) {
    return std::make_unique<NativeCocosNodeOps>(image, logger, rtti, vfs);
}
} // namespace ark::runtime
